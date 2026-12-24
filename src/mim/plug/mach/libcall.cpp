#include "mim/plug/mach/libcall.h"

#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>
#include <mim/plug/vec/vec.h>

#include "mim/plug/mach/mach.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

namespace {

/// The @p Id of @p axm if it is one.
template<class Id>
std::optional<Id> isa_op(const Axm* axm) {
    if (axm && axm->base() == Annex::base<Id>()) return Annex::id<Id>(axm->flags());
    return {};
}

/// The libm name of @p axm without the format suffix and its arity, or an empty name.
std::pair<std::string, size_t> libm(const Axm* axm) {
    if (auto exp = isa_op<math::exp>(axm)) {
        if (*exp == math::exp::lBB || *exp == math::exp::LBB) return {};
        auto name = std::string(axm->sub() & sub_t(math::exp::log) ? "log" : "exp");
        if (axm->sub() & sub_t(math::exp::bin)) name += "2";
        if (axm->sub() & sub_t(math::exp::dec)) name += "10";
        return {name, 1};
    }
    if (auto tri = isa_op<math::tri>(axm)) {
        auto name = std::string(axm->sub() & sub_t(math::tri::a) ? "a" : "");
        switch (Annex::id<math::tri>(Annex::Base<math::tri> | (axm->sub() & 0x3))) {
            case math::tri::sin: name += "sin"; break;
            case math::tri::cos: name += "cos"; break;
            case math::tri::tan: name += "tan"; break;
            default: return {};
        }
        if (axm->sub() & sub_t(math::tri::h)) name += "h";
        return {name, 1};
    }
    if (isa_op<math::pow>(axm)) return {"pow", 2};
    if (auto rt = isa_op<math::rt>(axm); rt && *rt == math::rt::cb) return {"cbrt", 1};
    if (auto er = isa_op<math::er>(axm)) return {*er == math::er::f ? "erf" : "erfc", 1};
    if (auto gamma = isa_op<math::gamma>(axm)) return {*gamma == math::gamma::t ? "tgamma" : "lgamma", 1};
    if (auto round = isa_op<math::round>(axm)) {
        switch (*round) {
            case math::round::f: return {"floor", 1};
            case math::round::c: return {"ceil", 1};
            case math::round::r: return {"round", 1};
            case math::round::t: return {"trunc", 1};
        }
    }
    if (auto arith = isa_op<math::arith>(axm); arith && *arith == math::arith::rem) return {"fmod", 2};
    if (auto extrema = isa_op<math::extrema>(axm)) {
        if (*extrema == math::extrema::fmin) return {"fmin", 2};
        if (*extrema == math::extrema::fmax) return {"fmax", 2};
    }
    return {};
}

} // namespace

std::pair<std::string, size_t> LibCall::libm(const App* op, const Def* type) {
    auto width = math::isa_f(type);
    if (width != 32 && width != 64) return {};
    if (isa_op<math::extrema>(op->axm()))
        if (auto target = static_cast<const Target*>(driver().isa_target()); target && target->has_extrema()) return {};
    auto res = mach::libm(op->axm());
    if (!res.first.empty() && width == 32) res.first += "f";
    return res;
}

const Def* LibCall::call(Sym name, const App* app, Defs args) {
    auto& w   = new_world();
    auto type = rewrite(app->type());
    auto doms = DefVec(args.size(), [&](size_t i) { return args[i]->type(); });
    doms.emplace_back(w.cn(type));
    // One declaration per type: `malloc` of a `Ptr (T, 0)` for each `T`; all call the same symbol.
    auto& decl = decls_[name][w.cn(doms)];
    if (!decl) decl = w.mut_con(doms)->set(name);
    return lift(decl, args, type);
}

namespace {

/// The addresses `base + (index#i << shift)` of the lanes of a gather or scatter.
struct Addrs {
    const Def* base;
    u64 shift;
    const Def* index;
};

/// The Addrs of the pointers @p ps for vectors of @p m lanes that @p target has registers for, if any.
std::optional<Addrs> addrs(const Target& target, const Def* ps, size_t n, u64 m) {
    auto& w  = ps->world();
    auto fit = [&](u64 bits) { return target.is_vec(w.arr(m, w.type_idx(Idx::bitwidth2size(bits)))); };
    if (auto zip = Axm::isa<vec::pzip>(ps)) ps = vec::unroll(zip, n);

    // `mem.lea (base, i)` in each lane
    auto [base, shift, bound, src] = std::tuple<const Def*, u64, std::optional<nat_t>, const Def*>();
    auto is                        = DefVec();
    for (size_t j = 0; j != n; ++j) {
        auto lea = Axm::isa<mem::lea>(ps->proj(n, j));
        if (!lea || !mem::pointee(lea->arg(2, 0))->isa<Arr>()) break;
        auto [p, i] = lea->args<2>();
        auto size   = Lit::isa<u64>(w.call(core::trait::size, mem::pointee(lea)));
        if ((base && base != p) || !size || *size > 8 || !std::has_single_bit(*size)) break;
        base  = p;
        shift = u64(std::countr_zero(*size));
        bound = Idx::isa_lit(i->type());
        if (auto conv = Axm::isa(core::conv::u, i); conv && (!bound || core::conv_fits(conv, core::Mode::nuw, *bound)))
            i = conv->arg();
        if (src && src != i->type()) break;
        src = i->type();
        is.emplace_back(i);
    }
    if (is.size() == n && !std::ranges::all_of(is, [](const Def* i) { return Lit::isa(i).has_value(); })) {
        auto size = Idx::isa_lit(src);
        auto bits = size ? Idx::size2bitwidth(*size) : 64;
        // The addressing mode sign-extends the index.
        auto d = bits < 32 || (bits == 32 && bound && *bound <= nat_t(1) << 31) ? 32 : 64;
        if (fit(d)) {
            auto to    = w.type_idx(Idx::bitwidth2size(d));
            auto index = w.tuple(is);
            if (src != to) {
                auto D = to->as<App>()->arg();
                if (isa_ilane(src) && target.is_vec(w.arr(m, src))) {
                    auto conv = w.app(w.app(w.app(w.annex(core::conv::u), w.lit_nat_0()), src->as<App>()->arg()), D);
                    auto zip  = w.app(w.app(w.annex<vec::pzip>(), {w.lit_nat(1), w.lit_nat(m)}), {src, to});
                    zip       = w.app(w.app(zip, conv), w.pack(m, w.lit_tt()));
                    auto wide = DefVec();
                    for (size_t c = 0; c != n; c += m) {
                        auto x = w.app(zip, w.tuple(Defs(is).subspan(c, m)));
                        for (size_t j = 0; j != m; ++j)
                            wide.emplace_back(x->proj(m, j));
                    }
                    index = w.tuple(wide);
                } else {
                    index = w.tuple(
                        DefVec(n, [&](size_t j) { return w.call(core::conv::u, core::Mode::none, D, is[j]); }));
                }
            }
            return Addrs{w.call<core::bitcast>(w.type_i64(), base), shift, index};
        }
    }
    if (!fit(64)) return {};
    return Addrs{w.lit_i64(0), 0, w.call<core::bitcast>(w.arr(n, w.type_i64()), ps)};
}

} // namespace

const Def* LibCall::move(Axm::IsA<vec::pmzip, App> zip) {
    auto target = static_cast<const Target*>(driver().isa_target());
    auto z      = vec::PMZip(zip);
    auto load   = Axm::isa<mem::load, 2>(z.f);
    if (!target || (!load && !Axm::isa<mem::store, 2>(z.f))) return nullptr;

    auto& w = old_world();
    auto n  = size_t(*z.n);
    auto ps = z.vecs[0];
    if (auto lanes = Axm::isa<vec::pzip>(ps)) ps = vec::unroll(lanes, n);
    if (!mem::is_contiguous(ps->projs(n))) return nullptr;

    auto T    = mem::pointee(ps->proj(n, 0));
    auto bits = isa_ilane(T);
    if (auto f = math::isa_f(T)) bits = *f;
    auto all = z.pred == w.pack(n, w.lit_tt());
    auto op  = load ? Annex::base<mload>() : Annex::base<mstore>();
    if (!bits || (!all && (vec::unroll(zip) || !target->has_vop(op, *bits)))) return nullptr;

    auto mem = z.mem;
    auto res = DefVec();
    for (size_t c = 0, m; c != n; c += m) {
        m = target->vec_bits() / *bits;
        while (m > 1 && (m > n - c || !target->is_vec(w.arr(m, T))))
            m /= 2;
        if (m <= 1) return nullptr;
        auto part = [&](const Def* v) { return w.tuple(DefVec(m, [&](size_t j) { return v->proj(n, c + j); })); };
        auto p    = w.call<core::bitcast>(w.type_i64(), ps->proj(n, c));
        if (load) {
            auto V         = w.arr(m, T);
            auto app       = all ? w.call<mach::load>(V, Defs{mem, p}) : w.call<mload>(V, Defs{mem, p, part(z.pred)});
            auto [next, v] = app->projs<2>();
            mem            = next;
            for (size_t j = 0; j != m; ++j)
                res.emplace_back(v->proj(m, j));
        } else {
            auto x = part(z.vecs[1]);
            mem    = all ? w.call<mach::store>(Defs{mem, p, x}) : w.call<mstore>(Defs{mem, p, part(z.pred), x});
        }
    }
    return load ? w.tuple({mem, w.tuple(res)}) : mem;
}

const Def* LibCall::gather(Axm::IsA<vec::pmzip, App> zip) {
    auto target = static_cast<const Target*>(driver().isa_target());
    auto z      = vec::PMZip(zip);
    auto load   = Axm::isa<mem::load, 2>(z.f);
    if (!target || (!load && !Axm::isa<mem::store, 2>(z.f))) return nullptr;

    auto& w  = old_world();
    auto n   = size_t(*z.n);
    auto all = z.pred == w.pack(n, w.lit_tt());
    if (!all && vec::unroll(zip)) return nullptr;
    if (target->gathers() < (all ? Target::Gathers::All : Target::Gathers::Unknown)) return nullptr;
    if (!load && (all || !target->mask_preds())) return nullptr;

    auto T    = mem::pointee(z.vecs[0]->proj(n, 0));
    auto bits = isa_ilane(T);
    if (auto f = math::isa_f(T)) bits = *f;
    if (bits != 32 && bits != 64) return nullptr;
    auto I = w.type_idx(Idx::bitwidth2size(*bits));
    auto m = std::min(u64(n), target->vec_bits() / *bits);
    if (n % m != 0 || !target->is_vec(w.arr(m, I))) return nullptr;
    auto as = addrs(*target, z.vecs[0], n, m);
    if (!as) return nullptr;

    auto s     = I->as<App>()->arg();
    auto shift = w.lit_nat(as->shift);
    auto mem   = z.mem;
    auto res   = DefVec();
    for (size_t c = 0; c != n; c += m) {
        auto part  = [&](const Def* v) { return w.tuple(DefVec(m, [&](size_t j) { return v->proj(n, c + j); })); };
        auto index = part(as->index);
        auto pred  = part(z.pred);
        if (load) {
            auto [next, v] = w.call<mach::gather>(s, shift, Defs{mem, as->base, index, pred})->projs<2>();
            mem            = next;
            if (T != I) v = w.call<view>(w.arr(m, T), v);
            for (size_t j = 0; j != m; ++j)
                res.emplace_back(v->proj(m, j));
        } else {
            auto x = part(z.vecs[1]);
            if (T != I) x = w.call<view>(w.arr(m, I), x);
            mem = w.call<mach::scatter>(shift, Defs{mem, as->base, index, pred, x});
        }
    }
    return load ? w.tuple({mem, w.tuple(res)}) : mem;
}

const Def* LibCall::rewrite_imm_App(const App* app) {
    if (liftable()) {
        auto& w   = new_world();
        auto args = [&] { return rewrite(Defs{core::op_mem(app), app->arg()}); };
        if (Axm::isa<mem::strlen>(app)) return call(w.sym("strlen"), app, args());
        if (auto malloc = Axm::isa<mem::malloc>(app); malloc || Axm::isa<mem::free>(app)) {
            check_addr_space(app, app->decurry()->decurry()->arg(2, 1));
            return call(w.sym(malloc ? "malloc" : "free"), app, args());
        }

        // The lanes of a zipped C function are calls, also if a Lam hides it.
        if (auto zip = Axm::isa<vec::pmzip>(app); zip && vec::PMZip(zip).n) {
            if (auto res = move(zip)) return rewrite(res);
            if (auto res = gather(zip)) return rewrite(res);
            if (auto lanes = vec::unroll(zip)) return rewrite(lanes);
            return branch(zip);
        }
        if (auto zip = Axm::isa<vec::pzip>(app))
            if (auto lanes = Lit::isa<u64>(app->type()->arity())) {
                auto f = vec::fn(zip);
                if (f->isa<Lam>() || (f->isa<App>() && !libm(f->as<App>(), lane(app->type())).first.empty()))
                    return rewrite(vec::unroll(zip, *lanes));
            }

        if (auto [name, n] = libm(app, app->type()); !name.empty()) {
            auto args = DefVec(n, [&](size_t i) { return rewrite(app->arg(n, i)); });
            return call(w.sym(name), app, args);
        }
    }
    return BranchLanes::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
