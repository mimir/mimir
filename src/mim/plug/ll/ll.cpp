#include "mim/plug/ll/ll.h"

#include <ranges>
#include <string>

#include <mim/config.h>
#include <mim/phase.h>
#include <mim/plugin.h>

#include <mim/plug/core/core.h>
#include <mim/plug/core/phase/guard_div.h>
#include <mim/plug/vec/contiguous.h>
#include <mim/plug/vec/phase/branch_lanes.h>

#include "mim/plug/ll/phase/abi.h"

namespace mim::plug::ll {

using namespace std::string_literals;

namespace clos = mim::plug::clos;
namespace core = mim::plug::core;
namespace vecp = mim::plug::vec;

/// Pipeline phase for `ll.drop_hints`.
class DropHints : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    const Def* rewrite_imm_App(const App* app) final {
        if (Axm::isa<vec>(app) || Axm::isa<novec>(app)) return rewrite(app->arg());
        return RWPhase::rewrite_imm_App(app);
    }
};

/// Does LLVM compute @p f, an operation without its last argument, on vectors as it does on scalars?
static bool is_elementwise(const Def* f) {
    if (auto bit1 = Axm::isa<core::bit1, 1>(f)) return bit1.id() == core::bit1::neg;
    if (auto rt = Axm::isa<math::rt, 1>(f)) return rt.id() == math::rt::sq;
    if (auto tri = Axm::isa<math::tri, 1>(f)) return tri.id() == math::tri::sin || tri.id() == math::tri::cos;
    return Axm::isa<core::nat, 1>(f) || Axm::isa<core::ncmp, 1>(f) || Axm::isa<core::idx, 1>(f)
        || Axm::isa<core::bit2, 1>(f) || Axm::isa<core::shr, 1>(f) || Axm::isa<core::wrap, 1>(f)
        || Axm::isa<core::sat, 1>(f) || Axm::isa<core::icmp, 1>(f) || Axm::isa<core::extrema, 1>(f)
        || Axm::isa<core::abs, 1>(f) || Axm::isa<core::conv, 1>(f) || Axm::isa<core::idx2nat, 1>(f)
        || Axm::isa<math::arith, 1>(f) || Axm::isa<math::extrema, 1>(f) || Axm::isa<math::pow, 1>(f)
        || Axm::isa<math::exp, 1>(f) || Axm::isa<math::cmp, 1>(f) || Axm::isa<math::is_finite, 1>(f)
        || Axm::isa<math::conv, 1>(f) || Axm::isa<math::abs, 1>(f) || Axm::isa<math::round, 1>(f);
}

/// Is @p z a gather or scatter of values for which LLVM has a masked intrinsic?
static bool is_gather_scatter(const vecp::PMZip& z) {
    if (!Axm::isa<mem::load, 2>(z.f) && !Axm::isa<mem::store, 2>(z.f)) return false;
    auto [pointee, _] = Axm::as<mem::Ptr>(z.vecs[0]->type()->as<Arr>()->elem())->args<2>();
    return z.n && is_simd(z.f->world().arr(u64(*z.n), pointee));
}

/// Pipeline phase for `ll.branch_lanes`.
class BranchLanes : public vecp::BranchLanes {
public:
    using vecp::BranchLanes::BranchLanes;

    /// For an Emitter without LLVM vectors unless @p simd.
    BranchLanes(World& world, bool simd)
        : vecp::BranchLanes(world, "branch_lanes")
        , simd_(simd)
        , forced_(true) {}

private:
    void start() final {
        // A native backend, which wins over this one, does so itself.
        if (!forced_ && driver().isa_target()) return;
        auto is_zip = [](const Def* def) { return bool(Axm::isa<vecp::pmzip>(def)); };
        if (mentions(old_world().externals().muts(), is_zip)) vecp::BranchLanes::start();
    }

    const Def* rewrite_imm_App(const App* app) final {
        if (auto zip = Axm::isa<vecp::pmzip>(app); zip && liftable())
            if (auto z = vecp::PMZip(zip); z.n && !(simd_ && is_gather_scatter(z)) && !z.is_known()) return branch(z);
        return vecp::BranchLanes::rewrite_imm_App(app);
    }

    bool simd_   = true;
    bool forced_ = false;
};

/// Does a memory operation below @p def take a ⊥ memory but nothing else that is bound?
/// Skips the mutables up to gid @p old.
static bool lost_mem(const Def* def, u32 old, DefSet& seen) {
    if ((def->isa_mut() && def->gid() <= old) || !seen.emplace(def).second) return false;
    if (auto app = def->isa<App>(); app && app->axm() && !app->type()->isa<Pi>() && app->is_closed())
        for (; app; app = app->callee()->isa<App>())
            if (std::ranges::any_of(app->args(), [](const Def* arg) { return arg->isa<Bot>() && mem::isa_mem(arg); }))
                return true;
    return std::ranges::any_of(def->deps(), [&](const Def* d) { return lost_mem(d, old, seen); });
}

/// Computes each `vec.pzip`, `vec.pmzip`, and `vec.select` lane by lane that LLVM has no vector instruction for.
/// Closes each function that captures nothing but memory, which LLVM does not pass anyway.
class Legalize : public core::phase::GuardDiv {
public:
    /// For an Emitter without LLVM vectors unless @p simd.
    Legalize(World& world, bool simd = true)
        : GuardDiv(world)
        , simd_(simd) {}

private:
    /// The closed version of the old_world() function @p lam, or `nullptr` if it captures more than memory.
    static Lam* close(Lam* lam) {
        auto& w = lam->world();
        auto rw = VarRewriter(w);
        for (auto var : lam->free_vars())
            rw.add(var, w.tuple(DefVec(var->num_projs(), [&](size_t i) {
                auto p = var->proj(var->num_projs(), i);
                return mem::isa_mem(p) ? w.bot(p->type()) : p;
            })));
        auto old  = w.curr_gid();
        auto res  = rw.rewrite(lam)->as_mut<Lam>();
        auto seen = DefSet();
        return res->is_closed() && !lost_mem(res, old, seen) ? res : nullptr;
    }

    const Def* rewrite_mut_Lam(Lam* lam) final {
        if (Lam::isa_returning(lam) && lam->is_set() && !lam->is_closed())
            if (auto closed = close(lam)) return map(lam, rewrite(closed));
        return GuardDiv::rewrite_mut_Lam(lam);
    }

    /// The Emitter cannot emit a body that depends on the index.
    const Def* rewrite_mut_Pack(Pack* pack) final {
        auto n = Lit::isa(pack->arity());
        if (!n || !pack->is_set()) return GuardDiv::rewrite_mut_Pack(pack);
        auto lanes = DefVec(size_t(*n), [&](size_t i) { return pack->proj(*n, i); });
        return map(pack, rewrite(old_world().tuple(lanes)));
    }

    const Def* rewrite_imm_App(const App* app) final {
        auto& w   = old_world();
        auto simd = [this](const Def* def) { return simd_ && is_simd(def->type()); };
        if (auto zip = Axm::isa<vecp::pzip>(app)) {
            auto f    = vecp::fn(zip);
            auto vecs = zip->arg()->projs(vecp::num_vecs(zip));
            auto n    = Lit::isa(vecp::shape(zip)->proj(2, 1));
            if (n && !(is_elementwise(f) && simd(app) && std::ranges::all_of(vecs, simd)))
                return rewrite(vecp::unroll(zip, u64(*n)));
        } else if (auto zip = Axm::isa<vecp::pmzip>(app)) {
            auto z = vecp::PMZip(zip);
            if (Axm::isa<core::div, 2>(z.f) && std::ranges::all_of(z.vecs, simd)) {
                if (z.all()) return GuardDiv::rewrite_imm_App(app);
                auto one = w.pack(u64(*z.n), w.lit(z.vecs[1]->type()->as<Arr>()->body(), 1));
                auto b   = w.call<vecp::select>(Defs{z.pred, one, z.vecs[1]});
                return rewrite(w.call<vecp::pmzip>(z.f, w.pack(u64(*z.n), w.lit_tt()), z.mem, Defs{z.vecs[0], b}));
            }
            if (auto res = vecp::unroll(z)) return rewrite(res);
            if (simd_ && is_gather_scatter(z)) {
                // The Emitter needs the first pointer on its own.
                if (Axm::isa<vecp::pzip>(z.vecs[0]))
                    if (auto ps = vecp::contiguous(z.vecs[0], u64(*z.n)); !ps.empty()) {
                        z.vecs[0] = w.tuple(ps);
                        return rewrite(w.call<vecp::pmzip>(z.f, z.pred, z.mem, w.tuple(z.vecs)));
                    }
                return GuardDiv::rewrite_imm_App(app);
            }
            app->blame(MIM_LL_BE "cannot tell which lanes of `{}` run", app).bail();
        } else if (auto sel = Axm::isa<vecp::select>(app)) {
            auto [c, x, y] = sel->args<3>();
            if (auto n = Lit::isa(c->type()->arity()); n && !(simd(app) && simd(c)))
                return rewrite(w.tuple(DefVec(
                    size_t(*n), [&](size_t i) { return w.select(c->proj(*n, i), y->proj(*n, i), x->proj(*n, i)); })));
        }
        return GuardDiv::rewrite_imm_App(app);
    }

    bool simd_;
};

/// Pipeline phase for `ll.emit`.
/// Writes the LLVM IR of the fully lowered world to `<world>.ll` (or `a.ll` if the world is unnamed).
/// The output path can be overridden via [`-X ll:o=<file>`](@ref xarg_ll) or `-X ll:output=<file>`.
/// `<file>` may be `-` for stdout.
/// The runtime-wrapper linking mode is selected via `-X ll:rt=embed` (default) or `-X ll:rt=extern`.
/// The C ABI of the output is selected via `-X ll:abi=sysv|aapcs64|win64|winarm64|none|native` (default `native`).
class Emit : public Phase {
public:
    using Phase::Phase;

    void start() override {
        world().log().d("ll backend args: {}", fe::Join(args()));

        auto name = world().name() ? world().name().str() : "a"s;
        auto path = name + ".ll"s;
        if (auto o = arg_value(args(), "o", "output")) path = *o;
        auto rt  = arg_rt(args());
        auto abi = arg_abi(args());

        Legalize(world()).run();
        auto out     = Out(path);
        auto emitter = Emitter(world(), "llvm_emitter", *out.os());
        emitter.rt_mode(rt);
        emitter.abi(abi);
        if (rt == Emitter::Rt::embed) emitter.load_rt_module("ll_rt.ll");
        emitter.run();
    }
};

/*
 * Heavy, target-independent emitter methods.
 * These live here (compiled once into libmim_ll) instead of the header so that
 * libmim_nvptx does not recompile them; nvptx reaches them via the
 * `extern "C"` shims below, looked up with GET_FUN_PTR (see ll.h).
 */

static u64 idx_bitwidth(const Def* type) { return Idx::size2bitwidth(Idx::isa(type)); }

static std::string fmath_flags(math::Mode mode) {
    if (mode == math::Mode::fast) return " fast";
    std::string flags;
    // clang-format off
    if (fe::has_flag(mode, math::Mode::nnan    )) flags += " nnan";
    if (fe::has_flag(mode, math::Mode::ninf    )) flags += " ninf";
    if (fe::has_flag(mode, math::Mode::nsz     )) flags += " nsz";
    if (fe::has_flag(mode, math::Mode::arcp    )) flags += " arcp";
    if (fe::has_flag(mode, math::Mode::contract)) flags += " contract";
    if (fe::has_flag(mode, math::Mode::afn     )) flags += " afn";
    if (fe::has_flag(mode, math::Mode::reassoc )) flags += " reassoc";
    // clang-format on
    return flags;
}

static const char* ncmp_pred(core::ncmp id) {
    switch (id) {
            // clang-format off
        case core::ncmp::e:  return "eq";
        case core::ncmp::ne: return "ne";
        case core::ncmp::g:  return "ugt";
        case core::ncmp::ge: return "uge";
        case core::ncmp::l:  return "ult";
        case core::ncmp::le: return "ule";
        // clang-format on
        default: return nullptr;
    }
}

static const char* wrap_insn(core::wrap id) {
    switch (id) {
        case core::wrap::add: return "add";
        case core::wrap::sub: return "sub";
        case core::wrap::mul: return "mul";
        case core::wrap::shl: return "shl";
    }
    std::unreachable();
}

static const char* div_insn(core::div id) {
    switch (id) {
        case core::div::sdiv: return "sdiv";
        case core::div::udiv: return "udiv";
        case core::div::srem: return "srem";
        case core::div::urem: return "urem";
    }
    std::unreachable();
}

static const char* icmp_pred(core::icmp id) {
    switch (id) {
            // clang-format off
        case core::icmp::e:   return "eq";
        case core::icmp::ne:  return "ne";
        case core::icmp::sg:  return "sgt";
        case core::icmp::sge: return "sge";
        case core::icmp::sl:  return "slt";
        case core::icmp::sle: return "sle";
        case core::icmp::ug:  return "ugt";
        case core::icmp::uge: return "uge";
        case core::icmp::ul:  return "ult";
        case core::icmp::ule: return "ule";
        // clang-format on
        default: return nullptr;
    }
}

static const char* fcmp_pred(math::cmp id) {
    switch (id) {
            // clang-format off
        case math::cmp::  e: return "oeq";
        case math::cmp::  l: return "olt";
        case math::cmp:: le: return "ole";
        case math::cmp::  g: return "ogt";
        case math::cmp:: ge: return "oge";
        case math::cmp:: ne: return "one";
        case math::cmp::  o: return "ord";
        case math::cmp::  u: return "uno";
        case math::cmp:: ue: return "ueq";
        case math::cmp:: ul: return "ult";
        case math::cmp::ule: return "ule";
        case math::cmp:: ug: return "ugt";
        case math::cmp::uge: return "uge";
        case math::cmp::une: return "une";
        // clang-format on
        default: return nullptr;
    }
}

std::string Emitter::convert_impl(const Def* type, bool simd) {
    if (auto s = fe::lookup(types_[simd], type)) return *s;
    if (simd && !has_vec(type)) return types_[simd][type] = convert_impl(type, false);

    if (Axm::isa<mem::M>(type)) type->blame(MIM_LL_BE "cannot convert a `mem.M` type").bail();
    // A `clos.JmpBuf` only occurs behind a pointer; `mim_jmpbuf_size` provides its size.
    if (auto flags = world().annexes().flags(type); flags && *flags == Annex::base<clos::JmpBuf>())
        return types_[simd][type] = "i8";
    std::ostringstream s;
    std::string name;

    if (type->isa<Nat>()) {
        return types_[simd][type] = "i64";
    } else if (Idx::isa(type)) {
        // `Idx 1` is zero bits wide information-theoretically, but LLVM has no i0: clamp to i1
        // (its only value is 0, so any i1 zext/trunc of it stays correct).
        auto w                    = idx_bitwidth(type);
        return types_[simd][type] = "i" + std::to_string(std::max<u64>(1, w));
    } else if (auto w = math::isa_f(type)) {
        switch (*w) {
            case 16: return types_[simd][type] = "half";
            case 32: return types_[simd][type] = "float";
            case 64: return types_[simd][type] = "double";
            default: type->blame(MIM_LL_BE "unsupported floating-point width {}", *w).bail();
        }
    } else if (auto ptr = Axm::isa<mem::Ptr>(type)) {
        auto [pointee, addr_space] = ptr->args<2>();
        std::print(s, "{} addrspace({})*", convert(pointee, false), addr_space);
    } else if (auto arr = type->isa<Arr>()) {
        if (auto se = simd ? vectorize(arr) : std::nullopt) {
            auto [size, elem] = *se;
            std::print(s, "<{} x {}>", size, convert(elem));
        } else {
            u64 size = 0;
            if (auto arity = Lit::isa<u64>(arr->arity())) size = *arity;
            // One LLVM array level per axis, so a fused Arr nests: `«3, 4; i32»` is `[3 x [4 x i32]]`.
            std::print(s, "[{} x {}]", size, convert(arr->elem(), simd));
        }
    } else if (auto array = Axm::isa<Array>(type)) {
        auto [n, elem] = array->args<2>();
        std::print(s, "[{} x {}]", Lit::expect(n, "a static number of elements"), convert(elem, false));
    } else if (auto held = isa_indirect(type)) {
        return convert(held, false);
    } else if (auto u = Axm::isa<core::Union>(type)) {
        auto size  = Lit::expect(core::op(core::trait::size, u), "a statically-sized union");
        auto align = Lit::expect(core::op(core::trait::align, u), "a statically-aligned union");
        std::print(s, "[{} x i{}]", size / align, 8 * align);
    } else if (auto pi = type->isa<Pi>()) {
        if (!Pi::isa_cn(pi)) pi->blame(MIM_LL_BE "cannot convert the type of a direct-style function").bail();
        std::print(s, "{} (", convert_ret_pi(pi->ret_pi()));

        if (auto t = detail::isa_mem_sigma_2(pi->dom()))
            std::print(s, "{}", convert(t));
        else {
            auto doms = pi->doms();
            for (auto sep = ""; auto dom : params(pi, doms)) {
                if (Axm::isa<mem::M>(dom)) continue;
                std::print(s, "{}{}", sep, convert(dom));
                sep = ", ";
            }
        }
        std::print(s, ")*");
    } else if (auto t = detail::isa_mem_sigma_2(type)) {
        return convert(t, simd);
    } else if (auto sigma = type->isa<Sigma>()) {
        if (sigma->isa_mut()) {
            name                = simd ? id(sigma) + ".simd" : id(sigma);
            types_[simd][sigma] = name;
            std::print(s, "{} = type", name);
        }

        std::print(s, "{{");
        for (auto sep = ""; auto t : sigma->ops()) {
            if (Axm::isa<mem::M>(t)) continue;
            std::print(s, "{}{}", sep, convert(t, simd));
            sep = ", ";
        }
        std::print(s, "}}");
    } else {
        type->blame(MIM_LL_BE "cannot convert this type to LLVM").bail();
    }

    if (name.empty()) return types_[simd][type] = s.str();

    if (s.str().empty()) type->blame(MIM_LL_BE "empty type declaration").bail();
    std::println(type_decls_, "{}", s.str());
    return types_[simd][type] = name;
}

void Emitter::finalize_impl() {
    for (auto& [lam, bb] : lam2bb_) {
        for (const auto& [phi, args] : bb.phis) {
            std::print(bb.head().emplace_back(), "{} = phi {} ", id(phi), convert(phi->type()));
            for (auto sep = ""; const auto& [arg, pred] : args) {
                std::print(bb.head().back(), "{}[ {}, {} ]", sep, arg, pred);
                sep = ", ";
            }
        }
    }

    for (auto sep = ""; auto lam : schedule()) {
        if (!lam2bb_.contains(lam)) lam->blame(MIM_LL_BE "no basic block was emitted").bail();
        auto& bb = lam2bb_[lam];
        std::println(func_impls_, "{}{}:", sep, lam->unique_name());
        sep = "\n";

        ++tab;
        for (const auto& part : bb.parts)
            for (const auto& line : part)
                std::println(func_impls_, "{}{}", tab, line.str());
        --tab;
    }

    std::println(func_impls_, "}}\n"); // the blank line separates this function from the next
}

/*
 Block           type              return
BB:
          Cn [M, a, A]         →    2 phi
          Cn «2;A»             →    2 phi
          Cn [M, «2;A»]        →    1 phi
Ret:
          Cn[M,A,A]            →    1 phi
          Cn «2;A»             →    1 phi
          Cn[M, «2;A»]         →    1 phi

Fun:
          Cn[A, A, Cn R]       →    2 args + ret
          Cn[«2; A», Cn R]     →    1 args + ret
          Cn[M, A, A, Cn R]    →    2 args + ret
          Cn[M, «2; A», Cn R]  →    1 args + ret
*/
void Emitter::emit_epilogue_impl(Lam* lam) {
    auto app = lam->body()->expect<App>("an application in tail position");
    auto& bb = lam2bb_[lam];
    // A target-specific intrinsic in tail position (e.g. gpu.launch) emits its own code and
    // yields the continuation to branch to.
    if (auto ret = isa_targetspecific_intrinsic(bb, app)) return bb.tail("br label {}", *ret);
    if (app->callee() == root()->ret_var()) { // return
        // Decide this before emitting the args: their lane Extracts would all be dead.
        if (auto common_src = find_common_simd_src(app)) {
            for (auto arg : app->args())
                if (Axm::isa<mem::M>(arg->type())) emit_unsafe(arg);
            return bb.tail("ret {} {}", convert(common_src->type()), emit(common_src));
        }

        fe::Vector<std::string> values;
        DefVec types;
        for (auto arg : app->args()) {
            if (auto val = emit_unsafe(arg); !val.empty()) {
                values.emplace_back(val);
                types.emplace_back(arg->type());
            }
        }

        switch (values.size()) {
            case 0: return bb.tail("ret void");
            case 1:
                if (Axm::isa<ByRef>(types[0])) {
                    auto t = convert(types[0]);
                    bb.tail("store {} {}, {}* %sret", t, values[0], t);
                    return bb.tail("ret void");
                }
                return Axm::isa<mem::M>(types[0]) ? bb.tail("ret void")
                                                  : bb.tail("ret {} {}", convert(types[0]), values[0]);
            default: {
                std::string type;
                std::string prev;

                if (auto se = vectorize(world().sigma(types))) {
                    auto [size, elem] = *se;
                    auto val_t        = convert(elem);

                    type = std::format("<{} x {}>", size, val_t);
                    bool all_const
                        = std::ranges::all_of(values, [](std::string_view v) { return !v.starts_with('%'); });
                    if (all_const) {
                        for (auto val : values) {
                            if (prev.empty())
                                prev = "<";
                            else
                                prev += ", ";
                            prev += std::format("{} {}", val_t, val);
                        }
                        prev += ">";
                    } else {
                        prev = "undef";
                        for (size_t i = 0, n = values.size(); i != n; ++i) {
                            auto namei = id(lam, true) + ".ret_val." + std::to_string(i);
                            bb.tail("{} = insertelement {} {}, {} {}, i32 {}", namei, type, prev, val_t, values[i], i);
                            prev = namei;
                        }
                    }
                } else {
                    prev = "undef";
                    type = convert(world().sigma(types));
                    for (size_t i = 0, n = values.size(); i != n; ++i) {
                        if (Axm::isa<mem::M>(types[i])) continue;
                        auto v_elem = values[i];
                        auto t_elem = convert(types[i]);
                        auto namei  = id(lam, true) + ".ret_val." + std::to_string(i);
                        bb.tail("{} = insertvalue {} {}, {} {}, {}", namei, type, prev, t_elem, v_elem, i);
                        prev = namei;
                    }
                }
                bb.tail("ret {} {}", type, prev);
            }
        }

    } else if (auto dispatch = Dispatch(app)) {
        for (auto target : dispatch.tuple()->projs())
            if (auto callee = isa_bb(target)) {
                if (size_t n = callee->num_tvars(); n == 1 && vectorize(callee->var(n, 0)->type()))
                    emit_phi(callee, callee->var(n, 0), emit(app->arg(n, 0)), id(lam, true));
                else
                    emit_phi_args(callee, app, lam);
            }

        auto v_index = emit(dispatch.index());
        size_t n     = dispatch.num_targets();
        auto bbs     = fe::Vector<std::string>(n);
        auto calls   = fe::Vector<size_t>(); // the targets that are functions, each called in a block of its own
        for (size_t i = 0; i != n; ++i) {
            if (auto callee = isa_bb(dispatch.target(i))) {
                bbs[i] = id(callee);
            } else {
                bbs[i] = std::format("{}.call{}", id(lam, true), i);
                calls.emplace_back(i);
            }
        }

        auto t_index = convert(dispatch.index()->type());
        if (n == 2) {
            bb.tail("br i1 {}, label {}, label {}", v_index, bbs[1], bbs[0]);
        } else {
            bb.tail("switch {} {}, label {} [ ", t_index, v_index, bbs[0]);
            for (size_t i = 1; i != n; ++i)
                std::print(bb.tail().back(), "{} {}, label {} ", t_index, std::to_string(i), bbs[i]);
            std::print(bb.tail().back(), "]");
        }
        for (auto i : calls) {
            bb.tail("{}:", std::string_view(bbs[i]).substr(1));
            emit_call(bb, bbs[i], dispatch.target(i), app);
        }
    } else if (app->callee()->isa<Bot>()) {
        return bb.tail("unreachable");
    } else if (auto callee = isa_bb(app->callee())) { // ordinary jump
        if (auto common_src = find_common_simd_src(app)) {
            auto v_src      = emit(common_src);
            auto callee_var = callee->var();
            auto key        = simd_phi_.try_emplace(callee, callee_var).first->second;
            emit_phi(callee, key, v_src, id(lam, true));
            for (auto var : callee->vars())
                locals_[var] = id(key);
            locals_[callee_var] = id(key);
        } else {
            emit_phi_args(callee, app, lam);
        }
        // A loop header whose exit condition is wrapped in `ll.vec` or `ll.novec` (see affine's LowerFor)
        // carries this loop's `!llvm.loop` vectorize hint on every branch into it; on the latch
        // `ll.vec` lifts LLVM's tiny-trip-count bailout.
        if (callee->is_set()) {
            if (auto head = callee->body()->isa<App>()) {
                if (auto dispatch = Dispatch(head)) {
                    auto vec   = Axm::isa<ll::vec>(dispatch.index());
                    auto novec = Axm::isa<ll::novec>(dispatch.index());
                    if (vec || novec) {
                        auto [it, _] = loop_md_.emplace(callee, std::pair{LoopMdBase + 2 + loop_md_.size(), bool(vec)});
                        return bb.tail("br label {}, !llvm.loop !{}", id(callee), it->second.first);
                    }
                }
            }
        }
        return bb.tail("br label {}", id(callee));

    } else if (Axm::isa<clos::longjmp>(app)) {
        declare("void @longjmp(i8*, i32) noreturn");

        auto [mem, jbuf, tag] = app->args<3>();
        emit_unsafe(mem);
        auto v_jb  = emit(jbuf);
        auto v_tag = emit(tag);
        bb.tail("call void @longjmp(i8* {}, i32 {})", v_jb, v_tag);
        return bb.tail("unreachable");
    } else if (auto mslot = Axm::isa<mem::mslot>(app)) {
        // Continuation-based stack slot: allocate and jump to the passed continuation with the fresh pointer.
        auto [Ta, rest]            = mslot->uncurry_args<2>();
        auto [pointee, addr_space] = Ta->projs<2>();
        auto [msize, ret]          = rest->projs<2>();
        emit_unsafe(msize->proj(2, 0)); // mem
        // TODO array with size
        auto ret_lam = ret->expect_mut<Lam>("a mem.slot continuation");
        auto ptr     = ret_lam->var(2, 1);
        auto v_ptr   = emit_slot(bb, app, pointee, addr_space);
        emit_phi(ret_lam, ptr, v_ptr, id(lam, true));
        return bb.tail("br label {}", id(ret_lam));
    } else if (Pi::isa_cn(app->callee_type())) {
        emit_call(bb, id(lam, true), app->callee(), app);
    }
}

/// Moves the @p n lanes of type @p t of @p v from a @p t_src to a @p t_dst, each an LLVM vector or aggregate.
static std::string relane(std::deque<std::ostringstream>& os,
                          std::string_view name,
                          u64 n,
                          std::string_view t,
                          std::string_view t_src,
                          std::string_view v,
                          std::string_view t_dst) {
    bool src = t_src.starts_with('<'), dst = t_dst.starts_with('<');
    auto res = "undef"s;
    for (u64 i = 0; i != n; ++i) {
        auto l = std::format("{}.l{}", name, i);
        auto r = std::format("{}.v{}", name, i);
        std::print(os.emplace_back(), "{} = {} {} {}, {}{}", l, src ? "extractelement" : "extractvalue", t_src, v,
                   src ? "i32 " : "", i);
        std::print(os.emplace_back(), "{} = {} {} {}, {} {}, {}{}", r, dst ? "insertelement" : "insertvalue", t_dst,
                   res, t, l, dst ? "i32 " : "", i);
        res = r;
    }
    return res;
}

void Emitter::emit_call(BB& bb, std::string_view label, const Def* callee, const App* app) {
    auto v_callee = emit(callee);
    auto app_args = app->args();
    auto args     = fe::Vector<std::string>();
    auto name     = "%" + app->unique_name() + "ret";
    if (Dispatch(app)) name = std::format("{}.ret", label);

    auto ret    = Pi::isa_returning(callee->type()) ? app_args.back() : nullptr;
    auto ret_pi = ret ? ret->type()->as<Pi>() : nullptr; // the callee's own type may depend on its arguments
    bool tail   = ret && ret == root()->ret_var();
    auto sret   = ret ? isa_sret(ret_pi) : nullptr;
    auto ptr    = tail ? "%sret"s : name + ".ptr";
    if (sret) {
        if (!tail) entry_alloca(ptr, convert(sret, false));
        args.emplace_back(convert_sret(sret) + " " + ptr);
    }
    for (size_t i = 0; auto arg : params(callee->type()->as<Pi>(), app_args)) {
        auto v_arg = emit_unsafe(arg);
        if (v_arg.empty()) continue;
        auto type = arg->type();
        if (isa_indirect(type)) {
            auto slot = std::format("{}.arg{}", name, i++);
            auto t    = convert(type);
            entry_alloca(slot, t, 8);
            bb.tail("store {} {}, {}* {}", t, v_arg, t, slot);
            v_arg = slot;
        }
        args.emplace_back(convert_param(type) + " " + v_arg);
    }

    auto t_ret = convert_ret_pi(ret_pi);
    // TODO: Perhaps it'd be better to simply η-wrap this prior to the BE...
    if (ret && ret->isa<Bot>() && t_ret != "void")
        app->blame(MIM_LL_BE "call with a ⊥ return continuation must return void").bail();
    if (t_ret == "void") {
        bb.tail("call void {}({})", v_callee, fe::Join(args));
        if (!sret) name.clear();
    } else {
        bb.tail("{} = call {} {}({})", name, t_ret, v_callee, fe::Join(args));
    }

    // A C function without a return continuation may still return, and then does so for a caller without one.
    if (!ret) return bb.tail("{}", root()->ret_var() ? "unreachable" : "ret void");
    if (ret->isa<Bot>()) return bb.tail("unreachable");
    if (tail) return t_ret == "void" ? bb.tail("ret void") : bb.tail("ret {} {}", t_ret, name);
    if (sret) {
        t_ret = convert(sret, false);
        bb.tail("{} = load {}, {}* {}", name, t_ret, t_ret, ptr);
    }

    auto ret_lam = ret->expect_mut<Lam>("a return continuation");
    if (!is_fun(ret_lam)) {
        if (!name.empty()) {
            // Several results of one type return as a vector or an array, but the parameters of a block are a struct.
            if (auto t_var = convert(ret_lam->var()->type()); t_var != t_ret) {
                auto arr = mem::strip_mem_ty(ret_lam->type()->dom())->as<Arr>();
                name = relane(bb.tail(), name, Lit::as<u64>(arr->arity()), convert(arr->elem()), t_ret, name, t_var);
            }
            emit_phi(ret_lam, ret_lam->var(), name, label);
        }
        return bb.tail("br label {}", id(ret_lam));
    }

    auto res = DefVec();
    for (auto var : ret_lam->vars())
        if (!Axm::isa<mem::M>(var->type())) res.emplace_back(var);
    auto vals = fe::Vector<std::string>(res.size(), [&](size_t i) {
        auto t = convert(res[i]->type());
        if (res.size() == 1) return std::format("{} {}", t, name);
        auto v = std::format("{}.{}", name, i);
        if (t_ret.starts_with('<'))
            bb.tail("{} = extractelement {} {}, i32 {}", v, t_ret, name, i);
        else
            bb.tail("{} = extractvalue {} {}, {}", v, t_ret, name, i);
        return std::format("{} {}", t, v);
    });
    bb.tail("call void {}({})", id(ret_lam), fe::Join(vals));
    bb.tail("{}", root()->ret_var() ? "unreachable" : "ret void");
}

std::string Emitter::emit_tuple(BB& bb, std::string_view name, const Def* tuple) {
    if (detail::isa_mem_sigma_2(tuple->type())) {
        emit_unsafe(tuple->proj(2, 0));
        return emit(tuple->proj(2, 1));
    }

    auto vec   = vectorize(tuple->type()).has_value();
    auto elems = fe::Vector<std::pair<std::string, std::string>>();
    for (size_t i = 0, n = tuple->num_projs(); i != n; ++i) {
        auto e = tuple->proj(n, i);
        if (auto v_elem = emit_unsafe(e); !v_elem.empty()) elems.emplace_back(convert(e->type()), v_elem);
    }

    // A closed element may still be computed by an instruction, e.g. a bitcast through a stack slot.
    if (tuple->is_closed() && std::ranges::none_of(elems, [](const auto& e) { return e.second.starts_with('%'); })) {
        bool is_array = tuple->type()->isa<Arr>();
        std::string s;
        s += vec ? "<" : is_array ? "[" : "{";
        auto sep = "";
        for (const auto& [t_elem, v_elem] : elems) {
            s += sep + t_elem + " " + v_elem;
            sep = ", ";
        }

        return s += vec ? ">" : is_array ? "]" : "}";
    }

    std::string prev = "undef";
    auto t           = convert(tuple->type());
    for (size_t dst = 0; const auto& [elem_t, elem] : elems) {
        auto namei = std::format("{}.{}", name, dst);
        if (vec)
            prev = bb.assign(namei, "insertelement {} {}, {} {}, i32 {}", t, prev, elem_t, elem, dst);
        else
            prev = bb.assign(namei, "insertvalue {} {}, {} {}, {}", t, prev, elem_t, elem, dst);
        dst++;
    }
    return prev;
}

std::string Emitter::repack(BB& bb, std::string_view name, const Def* type, std::string_view v, bool simd) {
    if (!has_vec(type)) return std::string(v);

    auto t_src    = convert(type, !simd);
    auto t_dst    = convert(type, simd);
    auto vec      = vectorize(type).has_value();
    auto src_vec  = vec && !simd;
    auto dst_vec  = vec && simd;
    auto n        = Lit::expect(type->arity(), "a statically-sized aggregate");
    std::string r = "undef";
    for (u64 i = 0, j = 0; i != n; ++i) {
        auto t_i = type->proj(n, i);
        if (Axm::isa<mem::M>(t_i)) continue;
        auto name_i = std::format("{}.r{}", name, j);
        auto v_i    = bb.assign(name_i, "{} {} {}, {}{}", src_vec ? "extractelement" : "extractvalue", t_src, v,
                                src_vec ? "i32 " : "", j);
        v_i         = repack(bb, name_i, t_i, v_i, simd);
        r = bb.assign(std::format("{}.r", name_i), "{} {} {}, {} {}, {}{}", dst_vec ? "insertelement" : "insertvalue",
                      t_dst, r, convert(t_i, simd), v_i, dst_vec ? "i32 " : "", j);
        ++j;
    }
    return r;
}

std::string Emitter::emit_gep_index(BB& bb, std::string_view name, const Def* index) {
    if (auto n = Lit::isa(index->type()->arity()); n && *n != 1 && !Idx::isa(index->type())) {
        auto res = std::string();
        for (size_t i = 0; i != *n; ++i)
            res += (i ? ", " : "") + emit_gep_index(bb, std::format("{}.{}", name, i), index->proj(*n, i));
        return res;
    }

    auto v_i = emit(index);
    auto t_i = convert(index->type());

    if (Idx::isa(index->type())) {
        if (auto w = idx_bitwidth(index->type()); w < 64) {
            v_i = bb.assign(std::format("{}.zext", name),
                            "zext {} {} to i{} ; add one more bit for gep index as it is treated as signed value", t_i,
                            v_i, w + 1);
            t_i = "i" + std::to_string(w + 1);
        }
    }

    return t_i + " " + v_i;
}

void Emitter::emit_slot_gep(BB& bb,
                            std::string_view name,
                            std::string_view t_tup,
                            std::string_view v_tup,
                            const Def* index) {
    auto gep_i = emit_gep_index(bb, name, index);
    entry_alloca(std::format("{}.alloca", name), t_tup);
    std::print(bb.body().emplace_back(), "store {} {}, {}* {}.alloca", t_tup, v_tup, t_tup, name);
    std::print(bb.body().emplace_back(), "{}.gep = getelementptr inbounds {}, {}* {}.alloca, i64 0, {}", name, t_tup,
               t_tup, name, gep_i);
}

std::string
Emitter::emit_elementwise(BB& bb, std::string_view name, const Def* f, const Def* arg, size_t n, const Def* dst) {
    auto x     = fe::Vector<std::string>(n, [&](size_t i) { return emit(arg->proj(n, i)); });
    auto src   = arg->proj(n, 0)->type();
    auto vec   = vectorize(src);
    auto t     = convert(dst);
    auto t_src = convert(src);
    auto lane  = [this](const Def* type) {
        auto v = vectorize(type);
        return v ? v->second : type;
    };
    auto l_src = lane(src);
    auto l_dst = lane(dst);

    // The literal `v` in every lane of an operand.
    auto splat = [&](std::string_view v) {
        if (!vec) return std::string(v);
        auto lanes = fe::Vector<std::string>(size_t(vec->first), std::format("{} {}", convert(l_src), v));
        return std::format("<{}>", fe::Join(lanes));
    };
    auto tmp    = [&](std::string_view suffix) { return std::format("{}.{}", name, suffix); };
    auto t_cond = vec ? std::format("<{} x i1>", vec->first) : "i1"s;
    // Whether each lane of `a` compares to the one of `b`.
    auto cond = [&](std::string_view suffix, std::string_view pred, std::string_view a, std::string_view b) {
        return bb.assign(tmp(suffix), "icmp {} {} {}, {}", pred, t_src, a, b);
    };
    auto select = [&](std::string_view name, std::string_view c, std::string_view a, std::string_view b) {
        return bb.assign(name, "select {} {}, {} {}, {} {}", t_cond, c, t, a, t, b);
    };
    auto neg = [&](std::string_view name, std::string_view a) {
        return bb.assign(name, "xor {} {}, {}", t, splat("-1"), a);
    };
    auto binary = [&](std::string_view op) { return bb.assign(name, "{} {} {}, {}", op, t_src, x[0], x[1]); };
    auto cast   = [&](std::string_view op) { return bb.assign(name, "{} {} {} to {}", op, t_src, x[0], t); };
    // Calls the intrinsic `fn` for the type of the operands, with the further operand `v_extra` of type `t_extra`.
    auto call = [&](std::string_view fn, std::string_view flags = "", std::string_view t_extra = "",
                    std::string_view v_extra = "") {
        auto suffix = elem_suffix(l_src);
        auto fun   = vec ? std::format("llvm.{}.v{}{}", fn, vec->first, suffix) : std::format("llvm.{}.{}", fn, suffix);
        auto types = fe::Vector<std::string>(n, t_src);
        auto args  = fe::Vector<std::string>(n, [&](size_t i) { return std::format("{} {}", t_src, x[i]); });
        if (!t_extra.empty()) {
            types.emplace_back(t_extra);
            args.emplace_back(std::format("{} {}", t_extra, v_extra));
        }
        declare("{} @{}({})", t, fun, fe::Join(types));
        return bb.assign(name, "tail call{} {} @{}({})", flags, t, fun, fe::Join(args));
    };
    auto mode = [&]() { return f->expect<App>("an operation with a mode")->decurry()->arg(); };

    if (auto nat = Axm::isa<core::nat, 1>(f)) {
        switch (nat.id()) {
            case core::nat::add: return binary("add nsw nuw");
            case core::nat::mul: return binary("mul nsw nuw");
            case core::nat::sub: {
                // nat subtraction saturates at 0: cap result when b > a
                auto ugt = cond("ugt", "ugt", x[1], x[0]);
                auto raw = bb.assign(tmp("raw"), "sub {} {}, {}", t, x[0], x[1]);
                return select(name, ugt, splat("0"), raw);
            }
            // core.nat.div/rem define division/modulo by zero as `a / 0 = 0` and `a % 0 = a`.
            // replace a zero divisor by 1 to keep udiv/urem well-defined, then select the
            // defined result for the zero case (0 for div, a for rem).
            case core::nat::div:
            case core::nat::rem: {
                bool div = nat.id() == core::nat::div;
                auto bz  = cond("bz", "eq", x[1], splat("0"));
                auto b   = select(tmp("bsafe"), bz, splat("1"), x[1]);
                auto r   = bb.assign(tmp("r"), "{} {} {}, {}", div ? "udiv" : "urem", t, x[0], b);
                return select(name, bz, div ? splat("0") : x[0], r);
            }
        }
    } else if (auto ncmp = Axm::isa<core::ncmp, 1>(f)) {
        auto pred = ncmp_pred(ncmp.id());
        if (!pred) f->blame(MIM_LL_BE "unhandled `core.ncmp` id").bail();
        return binary("icmp "s + pred);
    } else if (Axm::isa<core::idx, 1>(f)) {
        return idx_bitwidth(l_dst) < 64 ? cast("trunc") : x[0];
    } else if (Axm::isa<core::bit1, 1>(f)) {
        return neg(name, x[0]);
    } else if (auto bit2 = Axm::isa<core::bit2, 1>(f)) {
        auto op = [&](std::string_view name, std::string_view op, std::string_view a, std::string_view b) {
            return bb.assign(name, "{} {} {}, {}", op, t, a, b);
        };
        auto not_ = [&](std::string_view a) { return neg(tmp("neg"), a); };
        switch (bit2.id()) {
                // clang-format off
            case core::bit2::and_:  return op(name, "and", x[0], x[1]);
            case core::bit2:: or_:  return op(name, "or ", x[0], x[1]);
            case core::bit2::xor_:  return op(name, "xor", x[0], x[1]);
            case core::bit2::nand:  return neg(name, op(tmp("pos"), "and", x[0], x[1]));
            case core::bit2:: nor:  return neg(name, op(tmp("pos"), "or ", x[0], x[1]));
            case core::bit2::nxor:  return neg(name, op(tmp("pos"), "xor", x[0], x[1]));
            case core::bit2:: iff:  return op(name, "or ", not_(x[0]), x[1]);
            case core::bit2::niff:  return op(name, "and", x[0], not_(x[1]));
            case core::bit2::ciff:  return op(name, "or ", x[0], not_(x[1]));
            case core::bit2::nciff: return op(name, "and", not_(x[0]), x[1]);
            case core::bit2::fst:   return x[0];
            case core::bit2::snd:   return x[1];
            case core::bit2::nfst:  return neg(name, x[0]);
            case core::bit2::nsnd:  return neg(name, x[1]);
            // clang-format on
            default: f->blame(MIM_LL_BE "unhandled `core.bit2` id").bail();
        }
    } else if (auto shr = Axm::isa<core::shr, 1>(f)) {
        return binary(shr.id() == core::shr::a ? "ashr" : "lshr");
    } else if (auto wrap = Axm::isa<core::wrap, 1>(f)) {
        auto m  = Lit::expect<core::Mode>(mode(), "a `core.wrap` mode");
        auto op = std::string(wrap_insn(wrap.id()));
        if (fe::has_flag(m, core::Mode::nuw)) op += " nuw";
        if (fe::has_flag(m, core::Mode::nsw)) op += " nsw";
        return binary(op);
    } else if (auto sat = Axm::isa<core::sat, 1>(f)) {
        auto fn = Lit::expect<bool>(mode(), "a `core.sat` signedness") ? "s"s : "u"s;
        switch (sat.id()) {
            case core::sat::add: return call(fn + "add.sat");
            case core::sat::sub: return call(fn + "sub.sat");
            case core::sat::shl: return call(fn + "shl.sat");
            case core::sat::mul: return call(fn + "mul.fix.sat", "", "i32", "0");
        }
    } else if (auto icmp = Axm::isa<core::icmp, 1>(f)) {
        auto pred = icmp_pred(icmp.id());
        if (!pred) f->blame(MIM_LL_BE "unhandled `core.icmp` id").bail();
        return binary("icmp "s + pred);
    } else if (auto extrema = Axm::isa<core::extrema, 1>(f)) {
        switch (extrema.id()) {
            case core::extrema::Sm: return call("smin");
            case core::extrema::SM: return call("smax");
            case core::extrema::sm: return call("umin");
            case core::extrema::sM: return call("umax");
        }
    } else if (Axm::isa<core::abs, 1>(f)) {
        return call("abs", "", "i1", core::has_flag(mode(), core::Mode::nsw) ? "1" : "0");
    } else if (auto conv = Axm::isa<core::conv, 1>(f)) {
        auto w_src = idx_bitwidth(l_src);
        auto w_dst = idx_bitwidth(l_dst);
        if (w_src == w_dst) return x[0];
        if (w_src < w_dst) return cast(conv.id() == core::conv::s ? "sext" : "zext");
        auto m  = f->as<App>()->decurry()->decurry()->arg();
        auto op = "trunc"s;
        if (core::has_flag(m, core::Mode::nuw)) op += " nuw";
        if (core::has_flag(m, core::Mode::nsw)) op += " nsw";
        return cast(op);
    } else if (Axm::isa<core::idx2nat, 1>(f)) {
        return idx_bitwidth(l_src) == 64 ? x[0] : cast("zext");
    } else if (auto arith = Axm::isa<math::arith, 1>(f)) {
        auto flags = fmath_flags(Lit::expect<math::Mode>(mode(), "a `math.arith` mode"));
        switch (arith.id()) {
            case math::arith::add: return binary("fadd" + flags);
            case math::arith::sub: return binary("fsub" + flags);
            case math::arith::mul: return binary("fmul" + flags);
            case math::arith::div: return binary("fdiv" + flags);
            case math::arith::rem: return binary("frem" + flags);
        }
    } else if (auto extrema = Axm::isa<math::extrema, 1>(f)) {
        auto flags = fmath_flags(Lit::expect<math::Mode>(mode(), "a `math.extrema` mode"));
        switch (extrema.id()) {
            case math::extrema::fmin: return call("minnum", flags);
            case math::extrema::fmax: return call("maxnum", flags);
            case math::extrema::ieee754min: return call("minimum", flags);
            case math::extrema::ieee754max: return call("maximum", flags);
            case math::extrema::ieee754minnumber: return call("minimumnum", flags);
            case math::extrema::ieee754maxnumber: return call("maximumnum", flags);
        }
    } else if (auto tri = Axm::isa<math::tri, 1>(f)) {
        return call(tri.id() == math::tri::sin ? "sin" : "cos");
    } else if (Axm::isa<math::pow, 1>(f)) {
        return call("pow");
    } else if (Axm::isa<math::rt, 1>(f)) {
        return call("sqrt");
    } else if (auto exp = Axm::isa<math::exp, 1>(f)) {
        auto fn = (exp.sub() & sub_t(math::exp::log)) ? "log"s : "exp"s;
        fn += (exp.sub() & sub_t(math::exp::bin)) ? "2" : (exp.sub() & sub_t(math::exp::dec)) ? "10" : "";
        return call(fn);
    } else if (auto cmp = Axm::isa<math::cmp, 1>(f)) {
        auto pred = fcmp_pred(cmp.id());
        if (!pred) f->blame(MIM_LL_BE "unhandled `math.cmp` id").bail();
        return binary("fcmp "s + pred);
    } else if (Axm::isa<math::is_finite, 1>(f)) {
        // https://llvm.org/docs/LangRef.html#llvm-is-fpclass-intrinsic
        return call("is.fpclass", "", "i32", "504");
    } else if (auto conv = Axm::isa<math::conv, 1>(f)) {
        switch (conv.id()) {
            case math::conv::f2f: return cast(math::isa_f(l_src) < math::isa_f(l_dst) ? "fpext" : "fptrunc");
            case math::conv::s2f: return cast("sitofp");
            case math::conv::u2f: return cast("uitofp");
            case math::conv::f2s: return cast("fptosi");
            case math::conv::f2u: return cast("fptoui");
        }
    } else if (Axm::isa<math::abs, 1>(f)) {
        return call("fabs");
    } else if (auto round = Axm::isa<math::round, 1>(f)) {
        switch (round.id()) {
            case math::round::f: return call("floor");
            case math::round::c: return call("ceil");
            case math::round::r: return call("round");
            case math::round::t: return call("trunc");
        }
    }
    f->blame(MIM_LL_BE "unhandled elementwise operation").bail();
}

std::string Emitter::emit_simd_index(BB& bb, std::string_view name, const Def* index) {
    auto v_i = emit(index);
    if (Lit::isa(index)) return v_i;

    auto t_i = convert(index->type());
    if (t_i == "i32") return v_i;
    auto w = idx_bitwidth(index->type());
    return bb.assign(std::format("{}.idx", name), "{} {} {} to i32", w < 32 ? "zext" : "trunc", t_i, v_i);
}

std::string Emitter::emit_lit(const Def* def) {
    if (auto lit = def->isa<Lit>()) {
        if (lit->type()->isa<Nat>()) {
            return std::to_string(lit->get<u64>()); // a Nat lowers to an i64
        } else if (Idx::isa(lit->type())) {
            return std::format("{}", lit->get());
        } else if (auto w = math::isa_f(lit->type())) {
            u64 hex;

            switch (*w) {
                case 16: return std::format("0xH{:04x}", lit->get<u16>());
                case 32: hex = std::bit_cast<u64>(f64(lit->get<f32>())); break;
                case 64: hex = lit->get<u64>(); break;
                default: def->blame(MIM_LL_BE "unsupported floating-point width {} for a literal", *w).bail();
            }

            return std::format("0x{:016x}", hex);
        }
        def->blame(MIM_LL_BE "cannot emit a literal of type `{}`", def->type()).bail();
    }
    std::unreachable();
}

std::optional<std::string> Emitter::emit_builtin(BB& bb, std::string_view name, const Def* def) {
    if (def->isa<Var>()) {
        if (vectorize(def->type())) return id(def);
        if (mem::has_mem_ty(def->type())) return std::string();
        return emit_tuple(bb, name, def);
    }

    if (def->isa<Lit>()) {
        return emit_lit(def);
    } else if (def->isa<Ext>() && Axm::isa<mem::M>(def->type())) {
        return std::string();
    } else if (def->isa<Bot>()) {
        return "undef";
    } else if (auto tuple = def->isa<Tuple>()) {
        return emit_tuple(bb, name, tuple);
    } else if (auto pack = def->isa<Pack>()) {
        if (auto lit = Lit::isa(pack->body()); lit && *lit == 0) return "zeroinitializer";
        return emit_tuple(bb, name, pack);
    } else if (auto sel = Select(def)) {
        auto t                = convert(sel.extract()->type());
        auto [elem_a, elem_b] = sel.pair()->projs<2>([&](auto e) { return emit_unsafe(e); });
        auto cond_t           = convert(sel.cond()->type());
        auto cond             = emit(sel.cond());
        return bb.assign(name, "select {} {}, {} {}, {} {}", cond_t, cond, t, elem_b, t, elem_a);
    } else if (auto extract = def->isa<Extract>()) {
        auto tuple = extract->tuple();
        auto index = extract->index();
        auto v_tup = emit_unsafe(tuple);

        // this exact location is important: after emitting the tuple -> ordering of mem ops
        // before emitting the index, as it might be a weird value for mem vars.
        if (Axm::isa<mem::M>(extract->type())) return std::string();
        if (auto sigma = extract->type()->isa<Sigma>(); sigma && sigma->num_ops() == 0) return std::string();

        auto t_tup = convert(tuple->type());
        if (vectorize(tuple->type()))
            return bb.assign(name, "extractelement {} {}, i32 {}", t_tup, v_tup, emit_simd_index(bb, name, index));

        if (auto li = Lit::isa(index)) {
            if (detail::isa_mem_sigma_2(tuple->type())) return v_tup;
            // Adjust index: convert() drops mem.M elements from sigmas,
            // so subtract the number of mem elements preceding the index.
            auto v_i = *li;
            if (auto sigma = tuple->type()->isa<Sigma>())
                for (u64 i = 0; i < *li; ++i)
                    if (Axm::isa<mem::M>(sigma->op(i))) --v_i;

            return bb.assign(name, "extractvalue {} {}, {}", t_tup, v_tup, v_i);
        }

        auto t_elem = convert(extract->type());
        emit_slot_gep(bb, name, t_tup, v_tup, index);
        return bb.assign(name, "load {}, {}* {}.gep", t_elem, t_elem, name);
    } else if (auto insert = def->isa<Insert>()) {
        if (Axm::isa<mem::M>(insert->tuple()->proj(insert->tuple()->num_projs(), 0)->type()))
            insert->blame(MIM_LL_BE "cannot insert into a tuple with a `mem.M` element").bail();
        auto t_tup = convert(insert->tuple()->type());
        auto t_val = convert(insert->value()->type());
        auto v_tup = emit(insert->tuple());
        auto v_val = emit(insert->value());
        if (vectorize(insert->tuple()->type()))
            return bb.assign(name, "insertelement {} {}, {} {}, i32 {}", t_tup, v_tup, t_val, v_val,
                             emit_simd_index(bb, name, insert->index()));

        if (auto idx = Lit::isa(insert->index()))
            return bb.assign(name, "insertvalue {} {}, {} {}, {}", t_tup, v_tup, t_val, v_val, *idx);

        emit_slot_gep(bb, name, t_tup, v_tup, insert->index());
        std::print(bb.body().emplace_back(), "store {} {}, {}* {}.gep", t_val, v_val, t_val, name);
        return bb.assign(name, "load {}, {}* {}.alloca", t_tup, t_tup, name);
    }
    return std::nullopt;
}

/// The suffix of an intrinsic for @p type.
std::string Emitter::elem_suffix(const Def* type) {
    return math::isa_f(type) ? std::string(detail::llvm_suffix(type)).substr(1) : convert(type);
}

std::string Emitter::emit_div(BB& bb, std::string_view name, core::div id, const Def* x, const Def* y) {
    auto t = convert(x->type());
    auto a = emit(x);
    auto b = emit(y);
    return bb.assign(name, "{} {} {}, {}", div_insn(id), t, a, b);
}

std::optional<std::string> Emitter::emit_core(BB& bb, std::string_view name, const Def* def) {
    if (auto s = core::isa_odd_idx_op(def))
        def->blame(MIM_LL_BE "`Idx {}` arithmetic is computed modulo its bit width; run `core.legalize_idx` first", *s)
            .bail();
    if (auto app = def->isa<App>(); app && is_elementwise(app->callee()))
        return emit_elementwise(bb, name, app->callee(), app->arg(), app->arg()->num_projs(), app->type());

    if (auto div = Axm::isa<core::div>(def)) {
        auto [x, y] = div->args<2>();
        emit_unsafe(mem::op_mem(div));
        return emit_div(bb, name, div.id(), x, y);
    } else if (auto div = Axm::isa<core::divnz>(def)) {
        auto [x, y] = div->args<2>();
        return emit_div(bb, name, core::trapping(div.id()), x, y);
    } else if (auto mulrem = Axm::isa<core::mulrem>(def)) {
        auto d      = Lit::expect(mulrem->decurry()->arg(), "a literal `core.mulrem` modulus");
        auto [a, b] = mulrem->args<2>([this](auto def) { return emit(def); });
        auto t      = convert(mulrem->type());
        auto w      = std::max<nat_t>(1, idx_bitwidth(mulrem->type()));
        auto wide   = 2 * w <= 64 ? 64_n : 128_n;
        auto ext    = [&](std::string_view x, std::string_view suffix) {
            return w == wide ? std::string(x)
                             : bb.assign(std::format("{}{}", name, suffix), "zext {} {} to i{}", t, x, wide);
        };
        auto p = bb.assign(std::format("{}.mul", name), "mul i{} {}, {}", wide, ext(a, ".a"), ext(b, ".b"));
        auto r = bb.assign(std::format("{}.rem", name), "urem i{} {}, {}", wide, p, d);
        return w == wide ? r : bb.assign(name, "trunc i{} {} to {}", wide, r, t);
    } else if (auto bitcast = Axm::isa<core::bitcast>(def)) {
        auto dst_type_ptr = Axm::isa<mem::Ptr>(bitcast->type());
        auto src_type_ptr = Axm::isa<mem::Ptr>(bitcast->arg()->type());
        auto v_src        = emit(bitcast->arg());
        auto t_src        = convert(bitcast->arg()->type());
        auto t_dst        = convert(bitcast->type());

        if (auto lit = Lit::isa(bitcast->arg()); lit && *lit == 0) return "zeroinitializer";
        auto aggregate
            = [](const Def* type) { return type->isa<Sigma>() || type->isa<Arr>() || Axm::isa<core::Union>(type); };
        // What a type that only says how C passes it holds.
        auto strip = [this](const Def* type) {
            if (auto held = isa_indirect(type)) return held;
            if (auto array = Axm::isa<Array>(type)) return world().arr(array->arg(2, 0), array->arg(2, 1));
            return type;
        };
        auto src_t = strip(bitcast->arg()->type());
        auto dst_t = strip(bitcast->type());
        if (aggregate(src_t) || aggregate(dst_t)) {
            // A vector has another layout than the array in memory.
            t_src = convert(src_t, false);
            t_dst = convert(dst_t, false);
            if (src_t == bitcast->arg()->type()) v_src = repack(bb, std::format("{}.mem", name), src_t, v_src, false);
            auto unpack
                = [&](std::string v) { return dst_t == bitcast->type() ? repack(bb, name, dst_t, v, true) : v; };
            if (t_src == t_dst) return unpack(v_src);
            // LLVM cannot bitcast aggregates, so the bits go through a stack slot that holds and aligns either.
            auto layout = [](core::trait t, const Def* type) {
                return Lit::expect(core::op(t, type), "a statically laid out bitcast operand");
            };
            auto t_slot = layout(core::trait::size, dst_t) >= layout(core::trait::size, src_t) ? t_dst : t_src;
            entry_alloca(std::format("{}.slot", name), t_slot,
                         std::max(layout(core::trait::align, src_t), layout(core::trait::align, dst_t)));
            bb.assign(std::format("{}.src", name), "bitcast {}* {}.slot to {}*", t_slot, name, t_src);
            std::print(bb.body().emplace_back(), "store {} {}, {}* {}.src", t_src, v_src, t_src, name);
            bb.assign(std::format("{}.dst", name), "bitcast {}* {}.slot to {}*", t_slot, name, t_dst);
            return unpack(bb.assign(name, "load {}, {}* {}.dst", t_dst, t_dst, name));
        }

        // clang-format off
        if (src_type_ptr && dst_type_ptr) return bb.assign(name,  "bitcast {} {} to {}", t_src, v_src, t_dst);
        if (src_type_ptr)                 return bb.assign(name, "ptrtoint {} {} to {}", t_src, v_src, t_dst);
        if (dst_type_ptr)                 return bb.assign(name, "inttoptr {} {} to {}", t_src, v_src, t_dst);
        // clang-format on

        auto size2width = [&](const Def* type) {
            if (type->isa<Nat>()) return u64(64);
            if (Idx::isa(type)) return idx_bitwidth(type);
            return u64(0);
        };

        auto src_size = size2width(bitcast->arg()->type());
        auto dst_size = size2width(bitcast->type());

        auto op = "bitcast";
        if (src_size && dst_size) {
            if (src_size == dst_size) return v_src;
            op = (src_size < dst_size) ? "zext" : "trunc";
        }
        return bb.assign(name, "{} {} {} to {}", op, t_src, v_src, t_dst);
    }
    return std::nullopt;
}

std::optional<std::string> Emitter::emit_mem(BB& bb, std::string_view name, const Def* def) {
    if (auto lea = Axm::isa<mem::lea>(def)) {
        auto [ptr, i]  = lea->args<2>();
        auto pointee   = Axm::expect<mem::Ptr>(ptr->type(), "a `mem.Ptr`")->arg(2, 0);
        auto v_ptr     = emit(ptr);
        auto t_pointee = convert(pointee, false);
        auto t_ptr     = convert(ptr->type());
        if (pointee->isa<Sigma>())
            return bb.assign(name, "getelementptr inbounds {}, {} {}, i64 0, i32 {}", t_pointee, t_ptr, v_ptr,
                             Lit::expect(i, "a struct-field index"));

        auto leaf = pointee->expect<Arr>("an array as `mem.lea` pointee")->elem();
        DefVec dims;
        while (auto dim = leaf->isa<Arr>()) {
            dims.push_back(dim->arity());
            leaf = dim->elem();
        }
        if (std::ranges::any_of(dims, [](const Def* n) { return !Lit::isa(n); })) {
            auto offset = emit(i);
            if (auto width = idx_bitwidth(i->type()); width < 64)
                offset = bb.assign(std::format("{}.index", name), "zext {} {} to i64", convert(i->type()), offset);
            for (size_t axis = 0; auto dim : dims)
                offset = bb.assign(std::format("{}.offset{}", name, axis++), "mul i64 {}, {}", offset, emit(dim));
            auto t_leaf     = convert(leaf, false);
            auto space      = Axm::isa<mem::Ptr>(ptr->type())->arg(2, 1);
            auto t_leaf_ptr = std::format("{} addrspace({})*", t_leaf, space);
            auto base       = bb.assign(std::format("{}.base", name), "bitcast {} {} to {}", t_ptr, v_ptr, t_leaf_ptr);
            auto address    = bb.assign(std::format("{}.address", name), "getelementptr inbounds {}, {} {}, i64 {}",
                                        t_leaf, t_leaf_ptr, base, offset);
            return bb.assign(name, "bitcast {} {} to {}", t_leaf_ptr, address, convert(def->type()));
        }
        auto gep_i = emit_gep_index(bb, name, i);

        return bb.assign(name, "getelementptr inbounds {}, {} {}, i64 0, {}", t_pointee, t_ptr, v_ptr, gep_i);
    } else if (auto assume = Axm::isa<mem::assume>(def)) {
        auto p = assume->arg(2, 0);
        return bb.assign(name, "bitcast {} {} to {}", convert(p->type()), emit(p), convert(def->type()));
    } else if (auto strlen = Axm::isa<mem::strlen>(def)) {
        declare("i64 @strlen(i8*)");
        emit_unsafe(mem::op_mem(strlen));
        return bb.assign(name, "call i64 @strlen(i8* {})", emit(strlen->arg()));
    } else if (auto malloc = Axm::isa<mem::malloc>(def)) {
        auto address_space = mem::op_addr_space(malloc);
        declare("i8* @malloc(i64)");

        emit_unsafe(mem::op_mem(malloc));
        auto size           = emit(malloc->arg());
        auto ptr_t          = convert(Axm::expect<mem::Ptr>(def->proj(2, 1)->type(), "a `mem.Ptr`"));
        auto i8ptr          = bb.assign(std::format("{}i8", name), "call i8* @malloc(i64 {})", size);
        std::string i8ptr_t = "i8*";
        if (Lit::expect(address_space, "an address space") != 0) {
            i8ptr_t = std::format("i8 addrspace({})*", address_space);
            i8ptr   = bb.assign(std::format("{}i8conv", name), "addrspacecast i8* {} to {}", i8ptr, i8ptr_t);
        }
        return bb.assign(name, "bitcast {} {} to {}", i8ptr_t, i8ptr, ptr_t);
    } else if (auto free = Axm::isa<mem::free>(def)) {
        auto address_space = mem::op_addr_space(free);
        declare("void @free(i8*)");
        auto p = free->arg();
        emit_unsafe(mem::op_mem(free));
        auto ptr   = emit(p);
        auto ptr_t = convert(Axm::expect<mem::Ptr>(p->type(), "a `mem.Ptr`"));

        auto i8ptr
            = bb.assign(std::format("{}i8", name), "bitcast {} {} to i8 addrspace({})*", ptr_t, ptr, address_space);
        if (Lit::expect(address_space, "an address space") != 0)
            i8ptr = bb.assign(std::format("{}i8conv", name), "addrspacecast i8 addrspace({})* {} to i8*", address_space,
                              i8ptr);
        bb.tail("call void @free(i8* {})", i8ptr);
        return std::string();
    } else if (auto load = Axm::isa<mem::load>(def)) {
        auto ptr = load->arg();
        emit_unsafe(mem::op_mem(load));
        auto v_ptr     = emit(ptr);
        auto t_ptr     = convert(ptr->type());
        auto pointee   = Axm::expect<mem::Ptr>(ptr->type(), "a `mem.Ptr`")->arg(2, 0);
        auto t_pointee = convert(pointee, false);
        return repack(bb, name, pointee, bb.assign(name, "load {}, {} {}", t_pointee, t_ptr, v_ptr), true);
    } else if (auto store = Axm::isa<mem::store>(def)) {
        auto [ptr, val] = store->args<2>();
        emit_unsafe(mem::op_mem(store));
        auto v_ptr = emit(ptr);
        auto v_val = repack(bb, name, val->type(), emit(val), false);
        auto t_ptr = convert(ptr->type());
        auto t_val = convert(val->type(), false);
        std::print(bb.body().emplace_back(), "store {} {}, {} {}", t_val, v_val, t_ptr, v_ptr);
        return std::string();
    } else if (Axm::isa<clos::alloc_jmpbuf>(def)) {
        // The size of a `jmp_buf` is platform/libc-dependent, so it is computed by a C runtime
        // wrapper (`rt/mim_rt.c`) rather than hard-coded here; see issue #486.
        declare_rt("i64 @mim_jmpbuf_size()");

        emit_unsafe(def->as<App>()->arg());
        auto size = std::format("{}.size", name);
        bb.assign(size, "call i64 @mim_jmpbuf_size()");
        // Windows' `_setjmp` saves xmm registers with `movdqa`, which needs 16-byte alignment.
        return bb.assign(name, "alloca i8, i64 {}, align 16", size);
    } else if (auto setjmp = Axm::isa<clos::setjmp>(def)) {
        emit_unsafe(mem::op_mem(setjmp));
        auto v_jb = emit(setjmp->arg());
        if (is_windows()) {
            // A null frame disables unwinding in Windows' `longjmp`; TODO should we enable unwinding?
            declare("i32 @_setjmp(i8*, i8*) returns_twice");
            return bb.assign(name, "call i32 @_setjmp(i8* {}, i8* null)", v_jb);
        }
        declare("i32 @_setjmp(i8*) returns_twice");
        return bb.assign(name, "call i32 @_setjmp(i8* {})", v_jb);
    } else if (auto expose = Axm::isa<clos::expose>(def)) {
        // TODO(clos): workaround for llvm/llvm-project#57110, see "Workaround: `clos.expose`" in clos/AGENTS.md.
        auto ptr = expose->arg();
        emit_unsafe(mem::op_mem(expose));
        auto v_ptr = emit(ptr);
        auto t_ptr = convert(ptr->type());
        std::print(bb.body().emplace_back(), "call void asm sideeffect \"\", \"r,~{{memory}}\"({} {})", t_ptr, v_ptr);
        return std::string();
    }
    return std::nullopt;
}

std::optional<std::string> Emitter::emit_math(BB& bb, std::string_view name, const Def* def) {
    auto app = def->isa<App>();
    auto f   = std::string();
    if (auto tri = Axm::isa<math::tri>(def)) {
        if (tri.sub() & sub_t(math::tri::a)) f += "a";

        switch (Annex::id<math::tri>(Annex::Base<math::tri> | (tri.sub() & 0x3))) {
            case math::tri::sin: f += "sin"; break;
            case math::tri::cos: f += "cos"; break;
            case math::tri::tan: f += "tan"; break;
            case math::tri::ahFF: def->blame(MIM_LL_BE "this axm is not supposed to occur").bail();
            default: def->blame(MIM_LL_BE "unhandled `math.tri` id").bail();
        }

        if (tri.sub() & sub_t(math::tri::h)) f += "h";
    } else if (Axm::isa<math::rt>(def)) {
        f = "cbrt";
    } else if (auto er = Axm::isa<math::er>(def)) {
        f = er.id() == math::er::f ? "erf" : "erfc";
    } else if (auto gamma = Axm::isa<math::gamma>(def)) {
        f = gamma.id() == math::gamma::t ? "tgamma" : "lgamma";
    } else {
        return std::nullopt;
    }

    auto a = emit(app->arg());
    auto t = convert(def->type());
    f += detail::math_suffix(def->type());
    declare("{} @{}({})", t, f, t);
    return bb.assign(name, "tail call {} @{}({} {})", t, f, t, a);
}

std::string Emitter::emit_gather_scatter(BB& bb, std::string_view name, const vecp::PMZip& z) {
    emit_unsafe(z.mem);
    auto& w     = z.f->world();
    auto n      = u64(*z.n);
    auto ptr    = z.vecs[0]->type()->as<Arr>()->elem();
    auto [T, a] = Axm::as<mem::Ptr>(ptr)->args<2>();
    auto lanes  = vecp::contiguous(z.vecs[0], n);
    auto dense  = !lanes.empty();
    auto t_ptr  = convert(ptr);
    auto t_ps   = dense ? t_ptr : std::format("<{} x {}>", n, t_ptr);
    std::string ps;
    if (dense) {
        // Not `inbounds`, since an inactive first lane may lie outside of the array.
        auto [base, index] = Axm::as<mem::lea>(lanes[0])->args<2>();
        auto t_arr         = convert(mem::pointee(base), false);
        auto v_base        = emit(base);
        auto gep_i         = emit_gep_index(bb, std::format("{}.ps", name), index);
        ps = bb.assign(std::format("{}.ps", name), "getelementptr {}, {} {}, i64 0, {}", t_arr, convert(base->type()),
                       v_base, gep_i);
    } else {
        ps = relane(bb.body(), std::format("{}.ps", name), n, t_ptr, convert(z.vecs[0]->type()), emit(z.vecs[0]), t_ps);
    }
    auto t_pred = std::format("<{} x i1>", n);
    auto pred   = emit(z.pred);
    if (!vectorize(z.pred->type()))
        pred = relane(bb.body(), std::format("{}.pred", name), n, "i1", convert(z.pred->type()), pred, t_pred);
    auto t          = convert(w.arr(n, T));
    auto align      = Lit::expect(w.call(core::trait::align, T), "a statically-aligned element");
    auto elem       = elem_suffix(T);
    auto space      = Lit::expect(a, "an address space");
    auto suffix     = dense ? std::format("v{}{}.p{}", n, elem, space) : std::format("v{}{}.v{}p{}", n, elem, n, space);
    auto [get, put] = dense ? std::pair("load", "store") : std::pair("gather", "scatter");
    if (z.vecs.size() == 1) {
        declare("{} @llvm.masked.{}.{}({}, i32, {}, {})", t, get, suffix, t_ps, t_pred, t);
        return bb.assign(name, "call {} @llvm.masked.{}.{}({} {}, i32 {}, {} {}, {} undef)", t, get, suffix, t_ps, ps,
                         align, t_pred, pred, t);
    }
    declare("void @llvm.masked.{}.{}({}, {}, i32, {})", put, suffix, t, t_ps, t_pred);
    auto vals = emit(z.vecs[1]);
    std::print(bb.body().emplace_back(), "call void @llvm.masked.{}.{}({} {}, {} {}, i32 {}, {} {})", put, suffix, t,
               vals, t_ps, ps, align, t_pred, pred);
    return {};
}

std::optional<std::string> Emitter::emit_vec(BB& bb, std::string_view name, const Def* def) {
    // `ll.vec` annotates a loop's exit condition; as a value it is the identity — the
    // metadata it requests is attached at the branches into the loop's header.
    if (auto v = Axm::isa<ll::vec>(def)) {
        return emit(v->arg());
    } else if (auto nv = Axm::isa<ll::novec>(def)) {
        return emit(nv->arg());
    } else if (auto zip = Axm::isa<vecp::pzip>(def)) {
        // The lanes outside the mask are undefined, so they compute anyway.
        auto f = vecp::fn(zip);
        if (!is_elementwise(f)) f->blame(MIM_LL_BE "unhandled `vec.zip` operation").bail();
        return emit_elementwise(bb, name, f, zip->arg(), vecp::num_vecs(zip), def->type());
    } else if (auto zip = Axm::isa<vecp::pmzip>(def)) {
        auto z   = vecp::PMZip(zip);
        auto div = Axm::isa<core::div, 2>(z.f);
        if (is_gather_scatter(z)) return emit_gather_scatter(bb, name, z);
        if (!div) z.f->blame(MIM_LL_BE "unhandled `vec.pmzip` operation").bail();
        emit_unsafe(z.mem);
        return emit_div(bb, name, div.id(), z.vecs[0], z.vecs[1]);
    } else if (auto sel = Axm::isa<vecp::select>(def)) {
        auto [c, x, y] = sel->args<3>();
        auto t         = convert(def->type());
        return bb.assign(name, "select {} {}, {} {}, {} {}", convert(c->type()), emit(c), t, emit(y), t, emit(x));
    } else if (auto bits = Axm::isa<vecp::bits>(def)) {
        auto v   = bits->arg();
        auto n   = Lit::expect(v->type()->arity(), "the `vec.bits` lane count");
        auto t   = convert(def->type());
        auto iN  = std::format("i{}", n);
        auto t_v = convert(v->type());
        auto x   = emit(v);
        // An array of a number of lanes that is no power of two.
        if (n != 1 && !vectorize(v->type())) {
            auto t_vec = std::format("<{} x i1>", n);
            x          = relane(bb.body(), name, u64(n), "i1", t_v, x, t_vec);
            t_v        = t_vec;
        }
        auto raw = bb.assign(std::format("{}.raw", name), "bitcast {} {} to {}", t_v, x, iN);
        if (iN == t) return raw;
        return bb.assign(name, "{} {} {} to {}", n < idx_bitwidth(def->type()) ? "zext" : "trunc", iN, raw, t);
    } else if (auto un = Axm::isa<vecp::unbits>(def)) {
        auto x  = un->arg();
        auto n  = Lit::expect(def->type()->arity(), "the `vec.unbits` lane count");
        auto t  = convert(x->type());
        auto iN = std::format("i{}", n);
        auto v  = emit(x);
        if (iN != t)
            v = bb.assign(std::format("{}.raw", name), "{} {} {} to {}", n < idx_bitwidth(x->type()) ? "trunc" : "zext",
                          t, v, iN);
        auto t_v = convert(def->type());
        if (n == 1 || vectorize(def->type())) return bb.assign(name, "bitcast {} {} to {}", iN, v, t_v);
        auto t_vec = std::format("<{} x i1>", n);
        auto lanes = bb.assign(std::format("{}.lanes", name), "bitcast {} {} to {}", iN, v, t_vec);
        return relane(bb.body(), name, u64(n), "i1", t_vec, lanes, t_v);
    }
    return std::nullopt;
}

std::string Emitter::emit_bb_impl(BB& bb, const Def* def) {
    if (auto lam = def->isa_mut<Lam>()) {
        if (!is_fun(lam))
            lam->blame(MIM_LL_BE "`{}` captures variables of `{}` and hence is no value", lam, root()).bail();
        return id(lam);
    }

    auto name = id(def);
    if (auto res = isa_targetspecific_intrinsic(bb, def)) return *std::move(res);
    if (auto res = emit_builtin(bb, name, def)) return *std::move(res);
    if (auto res = emit_core(bb, name, def)) return *std::move(res);
    if (auto res = emit_mem(bb, name, def)) return *std::move(res);
    if (auto res = emit_math(bb, name, def)) return *std::move(res);
    if (auto res = emit_vec(bb, name, def)) return *std::move(res);
    def->blame(MIM_LL_BE "unhandled def of type `{}`", def->type()).bail();
}

extern "C" {
MIM_EXPORT void mim_ll_convert(Emitter& e, const Def* type, bool simd, std::string& res) {
    res = e.convert_impl(type, simd);
}
MIM_EXPORT void mim_ll_legalize(World& world, bool simd) {
    BranchLanes(world, simd).run();
    Legalize(world, simd).run();
}
MIM_EXPORT void mim_ll_finalize(Emitter& e) { e.finalize_impl(); }
MIM_EXPORT void mim_ll_emit_epilogue(Emitter& e, Lam* lam) { e.emit_epilogue_impl(lam); }
MIM_EXPORT void mim_ll_emit_bb(Emitter& e, BB& bb, const Def* def, std::string& res) { res = e.emit_bb_impl(bb, def); }
}

} // namespace mim::plug::ll

using namespace mim;

static void reg_phases(Flags2Phases& phases) {
    Phase::hook<plug::ll::abi, plug::ll::phase::Abi>(phases);
    Phase::hook<plug::ll::emit, plug::ll::Emit>(phases);
    Phase::hook<plug::ll::branch_lanes, plug::ll::BranchLanes>(phases);
    Phase::hook<plug::ll::drop_hints, plug::ll::DropHints>(phases);
}

// clang-format off
static constexpr PluginArg known_args[] = {
    {"o=<file>, output=<file>", "Writes the LLVM IR to `<file>` instead of the default `<world>.ll`/`a.ll`; `<file>` may be `-` for stdout."},
    {"rt=embed, rt=extern",     "How the C runtime wrappers reach the output: `embed` (default) splices their LLVM IR into the module; `extern` only `declare`s them and leaves linking to you."},
    {"abi=sysv, abi=aapcs64, abi=win64, abi=winarm64, abi=none, abi=native", "The C ABI that the output follows: the one of x86-64 (`sysv`, on Windows `win64`), of AArch64 (`aapcs64`, on Windows `winarm64`), or of the machine that `mim` runs on (`native`, default). It decides how a C function, external or merely declared, takes and returns a struct or an array by value, and how to call `_setjmp`. `none` keeps LLVM aggregates and calls `_setjmp` as `native` does."},
};
// clang-format on

// MIM_PLUGIN_SYM stringifies its argument, so these names must stay unqualified.
using namespace mim::plug::ll;
static const PluginSym known_syms[] = {
    MIM_PLUGIN_SYM(mim_ll_convert),       MIM_PLUGIN_SYM(mim_ll_legalize), MIM_PLUGIN_SYM(mim_ll_finalize),
    MIM_PLUGIN_SYM(mim_ll_emit_epilogue), MIM_PLUGIN_SYM(mim_ll_emit_bb),
};

MIM_PLUGIN_ENTRY(ll) {
    plugin.register_phases = reg_phases;
    plugin.args            = known_args;
    plugin.num_args        = std::size(known_args);
    plugin.syms            = known_syms;
    plugin.num_syms        = std::size(known_syms);
}
