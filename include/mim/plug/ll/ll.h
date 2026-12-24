#pragma once

#include <bit>
#include <deque>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <ostream>
#include <ranges>
#include <set>
#include <string>
#include <string_view>

#include <fe/term.h>

#include <mim/driver.h>
#include <mim/phase.h>
#include <mim/schedule.h>

#include <mim/plug/clos/clos.h>
#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>
#include <mim/plug/vec/vec.h>

#include "mim/plug/ll/autogen.h"

// Lessons learned:
// * **Always** follow all ops - even if you actually want to ignore one.
//   Otherwise, you might end up with an incorrect schedule.
//   This was the case for an Extract of type Mem.
//   While we want to ignore the value obtained from that, since there is no Mem value in LLVM,
//   we still want to **first** recursively emit code for its operands and **then** ignore the Extract itself.
// * i1 has a different meaning in LLVM then in Mim:
//      * Mim: {0,  1} = i1
//      * LLVM:   {0, -1} = i1
//   This is a problem when, e.g., using an index of type i1 as LLVM thinks like this:
//   getelementptr ..., i1 1 == getelementptr .., i1 -1
namespace mim {

class World;

namespace plug::ll {

/// Prefix for this backend's diagnostics; concatenate it with the format literal.
/// @note Not usable with the Def::expect family: those take the *inner* "what was expected" description.
#define MIM_LL_BE "ll backend: "

namespace math = mim::plug::math;
namespace mem  = mim::plug::mem;

namespace detail {
inline const char* math_suffix(const Def* type) {
    if (auto w = math::isa_f(type)) {
        switch (*w) {
            case 32: return "f";
            case 64: return "";
        }
    }
    type->blame(MIM_LL_BE "unsupported floating-point type `{}`", type).bail();
}

inline const char* llvm_suffix(const Def* type) {
    if (auto w = math::isa_f(type)) {
        switch (*w) {
            case 16: return ".f16";
            case 32: return ".f32";
            case 64: return ".f64";
        }
    }
    type->blame(MIM_LL_BE "unsupported floating-point type `{}`", type).bail();
}

// [mem.M 0, T] => T
// TODO there may be more instances where we have to deal with this trickery
inline const Def* isa_mem_sigma_2(const Def* type) {
    if (auto sigma = type->isa<Sigma>())
        if (sigma->num_ops() == 2 && Axm::isa<mem::M>(sigma->op(0))) return sigma->op(1);
    return {};
}
} // namespace detail

struct BB {
    BB()                    = default;
    BB(const BB&)           = delete;
    BB(BB&& other) noexcept = default;
    BB& operator=(BB other) noexcept { return swap(*this, other), *this; }

    std::deque<std::ostringstream>& head() { return parts[0]; }
    std::deque<std::ostringstream>& body() { return parts[1]; }
    std::deque<std::ostringstream>& tail() { return parts[2]; }

    template<class... Args>
    inline std::string assign(std::string_view name, std::format_string<Args...> s, Args&&... args) {
        auto& os = body().emplace_back();
        std::print(os, "{} = ", name);
        std::print(os, s, std::forward<Args>(args)...);
        return std::string(name);
    }

    template<class... Args>
    inline void tail(std::format_string<Args...> s, Args&&... args) {
        std::print(tail().emplace_back(), s, std::forward<Args>(args)...);
    }

    friend inline void swap(BB& a, BB& b) noexcept {
        using std::swap;
        swap(a.phis, b.phis);
        swap(a.parts, b.parts);
    }

    DefMap<std::deque<std::pair<std::string, std::string>>> phis;
    std::array<std::deque<std::ostringstream>, 3> parts;
};

class Emitter;

/// The heavy, target-independent emitter methods are compiled once into `libmim_ll` (see ll.cpp).
/// `libmim_nvptx` reaches them through these `extern "C"` shims instead of recompiling the bodies;
/// Emitter caches the pointers via `GET_FUN_PTR` in its constructor.
extern "C" {
MIM_EXPORT void mim_ll_convert(Emitter&, const Def*, bool simd, std::string& res);
MIM_EXPORT void mim_ll_legalize(World&, bool simd);
MIM_EXPORT void mim_ll_finalize(Emitter&);
MIM_EXPORT void mim_ll_emit_epilogue(Emitter&, Lam*);
MIM_EXPORT void mim_ll_emit_bb(Emitter&, BB&, const Def*, std::string& res);
}

/// Loads `ll` so that its shims resolve, which merely registers `ll.emit` but does not run it.
inline Driver& load(World& world) {
    auto& driver = world.driver();
    if (!driver.is_loaded("ll") && !driver.load("ll")) driver.error().ack();
    return driver;
}

/// Prepares @p world for an Emitter that derives from the one below, without LLVM vectors unless @p simd.
inline void legalize(World& world, bool simd = true) { load(world).GET_FUN_PTR("ll", mim_ll_legalize)(world, simd); }

class Emitter : public NestPhase<Nest::Place::Late, Lam> {
public:
    using Super = NestPhase<Nest::Place::Late, Lam>;

    Emitter(World& world, std::string name, std::ostream& ostream)
        : Super(world, std::move(name), false)
        , ostream_(ostream) {
        auto& driver   = load(world);
        convert_       = driver.GET_FUN_PTR("ll", mim_ll_convert);
        finalize_      = driver.GET_FUN_PTR("ll", mim_ll_finalize);
        emit_epilogue_ = driver.GET_FUN_PTR("ll", mim_ll_emit_epilogue);
        emit_bb_       = driver.GET_FUN_PTR("ll", mim_ll_emit_bb);
    }

    fe::Tab tab = fe::Tab::spaces();

    void start() override;
    void visit(const Nest&) override;
    void emit_imported(Lam*);
    virtual std::string prepare();

    // Thin forwarders into `libmim_ll`; the real bodies (`*_impl`) live in ll.cpp.
    virtual void emit_epilogue(Lam* lam) { emit_epilogue_(*this, lam); }
    void finalize() { finalize_(*this); }
    std::string emit_bb(BB& bb, const Def* def) {
        std::string res;
        emit_bb_(*this, bb, def, res);
        return res;
    }

    virtual inline std::optional<std::string> isa_targetspecific_intrinsic(BB&, const Def*) { return std::nullopt; }

    template<class... Args>
    void declare(std::format_string<Args...> s, Args&&... args) {
        decls_.emplace("declare " + std::format(s, std::forward<Args>(args)...));
    }

    /// How the C runtime wrappers (compiled to a `<name>.ll` via `add_mim_runtime`) reach the output.
    enum class Rt {
        embed, ///< Splice the wrapper IR into the emitted module so it is self-contained.
        ext,   ///< Only `declare` the wrappers; the runtime is linked in externally.
    };

    void rt_mode(Rt rt) { rt_ = rt; }

    /// The C ABI that the output follows, which includes the C runtime's `_setjmp`.
    enum class Abi {
        none,     ///< Passes aggregates as LLVM does, which is no C ABI; `_setjmp` is the one of native_abi().
        sysv,     ///< x86-64 but Windows.
        aapcs64,  ///< AArch64 but Windows.
        win64,    ///< x86-64 Windows.
        winarm64, ///< AArch64 Windows.
    };

    /// The ABI of the machine `mim` was built for.
    static constexpr Abi native_abi() {
#if defined(__aarch64__) || defined(_M_ARM64)
        return native_windows() ? Abi::winarm64 : Abi::aapcs64;
#elif defined(__x86_64__) || defined(_M_X64)
        return native_windows() ? Abi::win64 : Abi::sysv;
#else
        return Abi::none;
#endif
    }

    void abi(Abi abi) { abi_ = abi; }

    /// Does the output use the Microsoft C runtime?
    bool is_windows() const {
        return abi_ == Abi::none ? native_windows() : abi_ == Abi::win64 || abi_ == Abi::winarm64;
    }

    /// Locates the runtime module `rt/<filename>` (produced by `add_mim_runtime`) in the driver's
    /// search paths, reads it, and stores it for `Rt::embed` splicing.
    /// Backends share this instead of duplicating the lookup: `ll` loads `ll_rt.ll`, `nvptx`
    /// loads `nvptx_rt.ll`, and so on — one merged module per plugin.
    /// @returns whether the module was found.
    bool load_rt_module(std::string_view filename);

    /// Declares a runtime wrapper @p sig (implemented in a C runtime, see `add_mim_runtime`) and
    /// records that the runtime is required by this module.
    /// In `Rt::ext` mode the declaration is emitted like any other `declare`.
    /// In `Rt::embed` mode the wrapper's *definition* is spliced into the output, so emitting a
    /// `declare` as well would be a redefinition — hence it is suppressed here.
    template<class... Args>
    void declare_rt(std::format_string<Args...> sig, Args&&... args) {
        rt_used_ = true;
        if (rt_ == Rt::ext) declare(sig, std::forward<Args>(args)...);
    }

protected:
    std::ostream& ostream() const { return ostream_; }

    /// Recursively emits code.
    /// `mem`-typed @p def%s yield an empty string, which this variant asserts against.
    std::string emit(const Def* def) {
        auto res = emit_unsafe(def);
        assert(!res.empty());
        return res;
    }

    /// As above but yielding an empty string is permitted.
    std::string emit_unsafe(const Def* def) {
        if (auto s = fe::lookup(locals_, def)) return *s;

        // locals_ holds one name per Def, so a closed Def goes to the entry instead of being rematerialized.
        auto place          = def->is_closed() ? scheduler_.nest().root() : scheduler_.smart(curr_lam_, def);
        auto& bb            = lam2bb_[place->mut()->as<Lam>()];
        auto val            = emit_bb(bb, def);
        return locals_[def] = val;
    }

    /// The Lam%s of the function currently being emitted, entry first; see Emitter::visit.
    auto schedule() const {
        return pre_order_ | std::views::transform([](const Nest::Node* node) { return node->mut()->isa<Lam>(); })
             | std::views::filter([](Lam* lam) { return lam != nullptr; });
    }

    std::string id(const Def*, bool force_bb = false) const;

    /// Is @p lam an LLVM function and not a basic block of one?
    static bool is_fun(Lam* lam) { return Pi::isa_cn(lam->type()) && (lam->ret_pi() || lam->is_closed()); }
    /// @p def as a basic block.
    static Lam* isa_bb(const Def* def) {
        auto lam = def->isa_mut<Lam>();
        return lam && !is_fun(lam) ? lam : nullptr;
    }
    /// Drops the return continuation - if any - from the @p defs that belong to the domain of @p pi.
    static fe::View<const Def*> params(const Pi* pi, const DefVec& defs) {
        return defs.view().rsubspan(pi->ret_pi() ? 1 : 0);
    }

    /// The `T` of an `ll.ByRef T` that a continuation of type @p pi takes as its only value besides memory, or
    /// `nullptr`.
    static const Def* isa_sret(const Pi* pi) {
        for (auto dom : pi->doms())
            if (auto ref = Axm::isa<ByRef>(dom)) return ref->arg();
        return nullptr;
    }
    /// The `T` of an `ll.ByVal T` or `ll.ByRef T`, whose values a function passes by pointer, or `nullptr`.
    static const Def* isa_indirect(const Def* type) {
        if (auto val = Axm::isa<ByVal>(type)) return val->arg();
        if (auto ref = Axm::isa<ByRef>(type)) return ref->arg();
        return nullptr;
    }
    /// The LLVM parameter that passes a value of @p type.
    std::string convert_param(const Def* type) {
        auto t = convert(type);
        if (Axm::isa<ByVal>(type)) return std::format("{}* byval({}) align 8", t, t);
        return Axm::isa<ByRef>(type) ? t + "*" : t;
    }
    /// The LLVM parameter for the hidden pointer to a result of @p type.
    std::string convert_sret(const Def* type) {
        auto t = convert(type, false);
        auto a = Lit::expect<u64>(core::op(core::trait::align, type), "a statically-aligned aggregate");
        return std::format("{}* sret({}) align {}", t, t, a);
    }

    /// Converts @p type to its LLVM representation as a value (@p simd) or in memory (`!simd`).
    /// Only values use LLVM vectors; memory keeps the plain array layout C expects.
    virtual std::string convert(const Def* type, bool simd = true) {
        std::string res;
        convert_(*this, type, simd, res);
        return res;
    }
    std::string convert_ret_pi(const Pi*);

    /// Lane count and element type if a value of @p type is an LLVM vector.
    std::optional<std::pair<nat_t, const Def*>> vectorize(const Def* type) const;
    /// Whether @p type's value representation contains an LLVM vector and hence differs from its memory one.
    bool has_vec(const Def* type) const;

    /// Registers @p arg as an incoming phi value for @p phi in @p callee, coming from the block @p pred.
    void emit_phi(Lam* callee, const Def* phi, std::string arg, std::string_view pred) {
        // Inserting here would invalidate the `BB&` our caller holds.
        auto i = lam2bb_.find(callee);
        if (i == lam2bb_.end())
            callee->blame(MIM_LL_BE "`{}` jumps to `{}`, which is not a basic block of `{}`", pred, callee, root())
                .bail();
        i->second.phis[phi].emplace_back(std::move(arg), pred);
        locals_[phi] = id(phi);
    }

    /// Wires all non-`mem.M` arguments of @p app into @p callee's phis, coming from predecessor @p pred.
    void emit_phi_args(Lam* callee, const App* app, Lam* pred) {
        size_t n   = callee->num_tvars();
        auto label = id(pred, true);
        for (size_t i = 0; i != n; ++i)
            if (auto arg = emit_unsafe(app->arg(n, i)); !arg.empty()) {
                auto phi = callee->var(n, i);
                if (Axm::isa<mem::M>(phi->type())) continue;
                emit_phi(callee, phi, std::move(arg), label);
            }
    }

    /// Emits the storage backing a `mem.slot` of type @p pointee and yields the pointer value.
    /// The generic backend allocates on the stack; targets may override (e.g. a global in a specific address space).
    /// Kept inline on purpose so `Emitter` retains no vtable key function (else its vtable would live in a single
    /// module and break derived backends loaded from a separate plugin).
    virtual std::string emit_slot(BB& bb, const App* app, const Def* pointee, const Def* /*addr_space*/) {
        auto v_ptr = "%" + app->unique_name() + ".slot";
        std::print(bb.body().emplace_back(), "{} = alloca {}", v_ptr, convert(pointee, false));
        return v_ptr;
    }

    Lam* curr_lam_ = nullptr;
    std::ostream& ostream_;
    Scheduler scheduler_;
    fe::Vector<const Nest::Node*> pre_order_;
    DefMap<std::string> locals_;
    std::array<DefMap<std::string>, 2> types_; ///< Indexed by the `simd` flag of Emitter::convert.
    LamMap<BB> lam2bb_;

    std::set<std::string> decls_;
    std::ostringstream type_decls_;
    std::ostringstream vars_decls_;
    std::ostringstream func_decls_;
    std::ostringstream func_impls_;
    LamMap<const Def*> simd_phi_;

    /// Loop-metadata node id per `ll.vec`/`ll.novec`-annotated loop header, and whether it may vectorize;
    /// `LoopMdBase` and `LoopMdBase + 1` hold the shared enable/disable hints, the per-loop nodes follow,
    /// clear of the ids the embedded runtime module brings along.
    static constexpr u64 LoopMdBase = 1000;
    LamMap<std::pair<u64, bool>> loop_md_;

    bool simd_    = true;
    Rt rt_        = Rt::embed;
    Abi abi_      = native_abi();
    bool rt_used_ = false;
    std::string rt_file_;
    std::string rt_module_;

private:
    static constexpr bool native_windows() {
#ifdef _WIN32
        return true;
#else
        return false;
#endif
    }

    // Real implementations; defined in ll.cpp and exported via the `mim_ll_*` shims above.
    std::string convert_impl(const Def*, bool simd);
    void finalize_impl();
    void emit_epilogue_impl(Lam*);
    std::string emit_bb_impl(BB&, const Def*);

    /// Calls @p callee with the arguments of @p app at the end of the block @p label and goes on at its continuation.
    void emit_call(BB&, std::string_view label, const Def* callee, const App* app);

    // Case groups of emit_bb_impl, split so one recursion level only pays the frame of the group it hits.
    MIM_NOINLINE std::string emit_lit(const Def*);
    MIM_NOINLINE std::string emit_tuple(BB&, std::string_view name, const Def* tuple);
    /// The typed GEP operands of @p index; a multi-index yields one per axis.
    MIM_NOINLINE std::string emit_gep_index(BB&, std::string_view name, const Def* index);
    /// Allocates the stack slot @p slot of @p type in the entry block, so that a loop does not allocate it again.
    /// A non-zero @p align overrides the ABI alignment of @p type.
    void entry_alloca(std::string_view slot, std::string_view type, nat_t align = 0) {
        auto& os = lam2bb_[root()].body().emplace_front();
        std::print(os, "{} = alloca {}", slot, type);
        if (align != 0) std::print(os, ", align {}", align);
    }
    /// Stores the tuple @p v of type @p t in `name.alloca` and points `name.gep` at its element @p index.
    void emit_slot_gep(BB&, std::string_view name, std::string_view t, std::string_view v, const Def* index);
    MIM_NOINLINE std::optional<std::string> emit_builtin(BB&, std::string_view name, const Def*);
    MIM_NOINLINE std::optional<std::string> emit_core(BB&, std::string_view name, const Def*);
    MIM_NOINLINE std::optional<std::string> emit_mem(BB&, std::string_view name, const Def*);
    MIM_NOINLINE std::optional<std::string> emit_math(BB&, std::string_view name, const Def*);
    MIM_NOINLINE std::optional<std::string> emit_vec(BB&, std::string_view name, const Def*);
    MIM_NOINLINE std::string elem_suffix(const Def* type);
    MIM_NOINLINE std::string emit_div(BB&, std::string_view name, core::div, const Def* x, const Def* y);
    MIM_NOINLINE std::string emit_gather_scatter(BB&, std::string_view name, const mim::plug::vec::PMZip&);

    /// The operation @p f of the @p n operands @p arg, scalars or LLVM vectors, with a result of type @p dst.
    MIM_NOINLINE std::string
    emit_elementwise(BB&, std::string_view name, const Def* f, const Def* arg, size_t n, const Def* dst);
    /// An `extractelement`/`insertelement` lane index; LLVM wants a plain `i32`, not the `Idx` carrier.
    std::string emit_simd_index(BB&, std::string_view name, const Def* index);
    /// Converts the value @p v of @p type into its value (@p simd) or memory (`!simd`) representation.
    std::string repack(BB&, std::string_view name, const Def* type, std::string_view v, bool simd);
    const Def* find_common_simd_src(const App*) const;

    decltype(&mim_ll_convert) convert_             = nullptr;
    decltype(&mim_ll_finalize) finalize_           = nullptr;
    decltype(&mim_ll_emit_epilogue) emit_epilogue_ = nullptr;
    decltype(&mim_ll_emit_bb) emit_bb_             = nullptr;

    friend void mim_ll_convert(Emitter&, const Def*, bool, std::string&);
    friend void mim_ll_finalize(Emitter&);
    friend void mim_ll_emit_epilogue(Emitter&, Lam*);
    friend void mim_ll_emit_bb(Emitter&, BB&, const Def*, std::string&);
};

/// Parses `-X <backend>:rt=extern|embed`; Emitter::Rt::embed is the default.
inline Emitter::Rt arg_rt(fe::View<std::string> args) {
    return arg_value(args, "rt") == "extern" ? Emitter::Rt::ext : Emitter::Rt::embed;
}

/// Parses `-X ll:abi=sysv|aapcs64|win64|winarm64|none|native`; Emitter::native_abi is the default.
inline Emitter::Abi arg_abi(fe::View<std::string> args) {
    auto abi = arg_value(args, "abi");
    if (!abi || abi == "native") return Emitter::native_abi();
    if (abi == "sysv") return Emitter::Abi::sysv;
    if (abi == "aapcs64") return Emitter::Abi::aapcs64;
    if (abi == "win64") return Emitter::Abi::win64;
    if (abi == "winarm64") return Emitter::Abi::winarm64;
    if (abi == "none") return Emitter::Abi::none;
    fe::throwf("ll: unknown abi `{}`; `-X ll:abi=` takes sysv, aapcs64, win64, winarm64, none, native", *abi);
}

/*
 * convert
 */

inline static std::optional<std::pair<nat_t, const Def*>> is_simd(const Def* type) {
    if (auto arr = type->isa<Arr>(); arr && !arr->shape().is_fused()) {
        // LLVM rounds a vector's store size up to a power of two, so only then does `<n x T>` occupy the
        // `n * sizeof(T)` bytes that `mem`'s size arithmetic assumes.
        if (auto l = Lit::isa(arr->arity()); l && fe::has_single_bit(*l)) {
            if (arr->body()->isa<Nat>() || Idx::isa(arr->body()) || Axm::isa<math::F>(arr->body()))
                return std::pair{*l, arr->body()};
        }
    }
    return {};
}

inline std::optional<std::pair<nat_t, const Def*>> Emitter::vectorize(const Def* type) const {
    return simd_ ? is_simd(type) : std::nullopt;
}

inline bool Emitter::has_vec(const Def* type) const {
    if (!simd_) return false;
    if (is_simd(type)) return true;
    if (auto arr = type->isa<Arr>()) return has_vec(arr->elem());
    if (auto sigma = type->isa<Sigma>())
        return std::ranges::any_of(sigma->ops(), [this](auto t) { return has_vec(t); });
    return false;
}

inline const Def* Emitter::find_common_simd_src(const App* app) const {
    const Def* common_src = nullptr;
    size_t lane           = 0;
    for (auto arg : app->args()) {
        if (Axm::isa<mem::M>(arg->type())) continue;
        auto extract = arg->isa<Extract>();
        if (!extract || !vectorize(extract->tuple()->type())) return nullptr;
        // Only devectorized args - lane i in position i - may forward the whole vector;
        // anything else (e.g. a Select with a non-literal index) must stay scalar.
        if (auto index = Lit::isa(extract->index()); !index || *index != lane++) return nullptr;
        if (!common_src)
            common_src = extract->tuple();
        else if (common_src != extract->tuple())
            return nullptr;
    }
    if (common_src && vectorize(common_src->type())->first != lane) return nullptr;
    return common_src;
}

inline std::string Emitter::id(const Def* def, bool force_bb /*= false*/) const {
    if (auto lam = def->isa_mut<Lam>(); lam && !force_bb) {
        if (is_fun(lam)) {
            if (lam->is_external() || !lam->is_set()) // TODO or use is_internal or sth like that?
                return std::string("@") + lam->sym().str();
            return std::string("@") + lam->unique_name();
        }
    }

    return std::string("%") + def->unique_name();
}

inline std::string Emitter::convert_ret_pi(const Pi* pi) {
    if (!pi || isa_sret(pi)) return "void";
    auto dom = mem::strip_mem_ty(pi->dom());
    if (dom == world().sigma()) return "void";
    return convert(dom);
}

/*
 * emit
 */

inline void Emitter::start() {
    Super::start();

    auto sep     = "";
    auto section = [this, &sep](std::string_view s) {
        while (s.ends_with('\n'))
            s.remove_suffix(1);
        if (s.empty()) return;
        std::println(ostream(), "{}{}", sep, s);
        sep = "\n";
    };

    // Splice the runtime wrapper module first (it carries the module's target triple/datalayout).
    if (rt_used_ && rt_ == Rt::embed) {
        if (rt_module_.empty())
            fe::throwf(MIM_LL_BE
                       "`-X ll:rt=embed` needs the runtime module `{}`, but it "
                       "was not found (build with clang / `MIM_BUILD_LL_RUNTIME=ON`, or use `-X ll:rt=extern`)",
                       rt_file_);
        section(rt_module_);
    }

    section(type_decls_.str());

    std::ostringstream decls;
    for (auto&& decl : decls_)
        std::println(decls, "{}", decl);
    section(decls.str());

    section(func_decls_.str());
    section(vars_decls_.str());
    section(func_impls_.str());

    // One distinct `!llvm.loop` node per hinted loop header, sharing the vectorize-enable or -disable hint.
    if (!loop_md_.empty()) {
        std::ostringstream md_decls;
        std::println(md_decls, "!{} = !{{!\"llvm.loop.vectorize.enable\", i1 true}}", LoopMdBase);
        std::println(md_decls, "!{} = !{{!\"llvm.loop.vectorize.enable\", i1 false}}", LoopMdBase + 1);
        for (const auto& [_, md] : loop_md_)
            std::println(md_decls, "!{} = distinct !{{!{}, !{}}}", md.first, md.first,
                         md.second ? LoopMdBase : LoopMdBase + 1);
        section(md_decls.str());
    }
}

inline void Emitter::visit(const Nest& nest) {
    if (!root()->is_set()) return emit_imported(root());

    pre_order_ = nest.pre_order(); // cached; finalize needs the very same schedule

    // make sure that we don't need to rehash later on
    for (auto lam : schedule())
        lam2bb_.try_emplace(lam, BB());
    auto old_size = lam2bb_.size();

    if (!Lam::isa_cn(root())) root()->blame(MIM_LL_BE "top-level function is not a continuation").bail();

    prepare();

    Scheduler new_scheduler(nest);
    swap(scheduler_, new_scheduler);

    for (auto lam : schedule()) {
        curr_lam_ = lam;
        if (lam != root() && !Lam::isa_basicblock(lam))
            lam->blame(MIM_LL_BE "neither the entry nor a basic block of `{}`; it needs a phase that "
                                 "removes higher-order functions first",
                       root())
                .bail();
        emit_epilogue(lam);
    }

    finalize();
    locals_.clear();
    assert_unused(lam2bb_.size() == old_size && "really make sure we didn't trigger a rehash");
    // A BB never crosses a function boundary: Nest::contains is `def->has_free_vars_in(vars())`,
    // so a *closed* Lam is never a member of another Lam's Nest - and it cannot belong to two Nests either,
    // since a Lam free in the vars of two closed Lams would make the outer one open.
    // Every `BB&` handed out by emit_unsafe died with the calls above, so clearing here is safe.
    // Without it, finalize re-walks the BBs of all previously emitted functions - O(n²) in program size.
    lam2bb_.clear();
}

inline bool Emitter::load_rt_module(std::string_view filename) {
    rt_file_ = filename;
    for (const auto& dir : world().driver().rt_paths()) {
        auto path = dir / std::string(filename);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec) || ec) continue;
        if (auto ifs = std::ifstream(path)) {
            world().log().d("ll backend: load runtime module `{}`", path.string());
            rt_module_.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            return true;
        }
    }
    return false;
}

inline void Emitter::emit_imported(Lam* lam) {
    // TODO merge with declare method
    auto ret  = lam->ret_pi();
    auto doms = lam->doms();
    auto ps   = fe::Vector<std::string>();
    if (auto sret = ret ? isa_sret(ret) : nullptr) ps.emplace_back(convert_sret(sret));
    for (auto dom : params(lam->type(), doms))
        if (!Axm::isa<mem::M>(dom)) ps.emplace_back(convert_param(dom));
    std::println(func_decls_, "declare {} {}({})", convert_ret_pi(ret), id(lam), fe::Join(ps));
}

inline std::string Emitter::prepare() {
    auto internal = root()->is_external() ? "" : "internal ";
    auto ret      = root()->ret_pi();
    auto vars     = root()->vars();
    auto ps       = fe::Vector<std::string>();
    if (auto sret = ret ? isa_sret(ret) : nullptr) ps.emplace_back(convert_sret(sret) + " %sret");
    for (auto var : params(root()->type(), vars)) {
        if (Axm::isa<mem::M>(var->type())) continue;
        if (auto sigma = var->type()->isa<Sigma>(); sigma && sigma->num_ops() == 0) continue;
        auto name    = id(var);
        locals_[var] = name;
        if (isa_indirect(var->type())) {
            auto t = convert(var->type());
            lam2bb_[root()].assign(name, "load {}, {}* {}.ptr", t, t, name);
            name += ".ptr";
        }
        ps.emplace_back(convert_param(var->type()) + " " + name);
    }

    std::println(func_impls_, "define {}{} {}({}) {{", internal, convert_ret_pi(ret), id(root()), fe::Join(ps));
    return root()->unique_name();
}

} // namespace plug::ll
} // namespace mim
