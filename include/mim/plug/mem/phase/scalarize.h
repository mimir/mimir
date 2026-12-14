#pragma once

#include <fe/bitset.h>

#include <mim/phase.h>

#include <mim/util/gid.h>

namespace mim::plug::mem::phase {

/// Scalarization (= argument simplification):
/// ```
/// f := λ (x_1: [T_1, T_2], .., x_n: T_n).E
/// ```
/// becomes
/// ```
/// f' := λ (y_1: T_1, y_2: T_2, .. y_n: T_n).E[x_1 \ (y_1, y_2); ..; x_n \ y_n]
/// ```
/// It is type-directed: an immutable `Cn` is flattened along with all its Lam%s and App%s, even escaping ones.
/// A flattened value is coerce()d where it meets an unflattened shape, e.g. an Axm's signature.
/// An Axm handed a bare function (`autodiff.ad f`) is instantiated with the old shape, as its type may rely on it.
/// A Pi is pinned where a coercion would be observable or costly:
/// * a `Cn` an interface Lam's signature reaches through a type coerce() cannot take apart (`mem.Ptr0 K`),
/// * a parameter indexed non-constantly - only this parameter is kept, or
/// * an `«n; T»` parameter that an Axm consumes whole, like `vec.zip` or `mem.store`, so that a loop-carried vector
/// stays one value, or
/// * a parameter passed to a kept one.
///
/// Passing a parameter around a loop pins nothing by itself.
///
/// An extern that takes a memory token calls or is called from C: its signature only loses the one peel that puts the
/// token flat. The decision is per Lam for a Lam whose every use is a call or a jump, and per Pi for all others.
///
/// Each run flattens one level; the fixed-point pipeline repeats it.
/// Flags::scalarize_threshold bounds which Arr%s are expanded.
class Scalarize : public RWPhase {
private:
    /// Optimistic: every immutable `Cn` is flattenable until pinned.
    class Analysis : public mim::Analysis {
    public:
        Analysis(World& world)
            : mim::Analysis(world, "Scalarize::Analysis") {}

        /// The parameters of @p type to flatten one level; empty means leave it untouched.
        fe::Bitset plan(const Def* type) const { return plan(type, type); }
        /// The parameters of @p lam to flatten one level, decided for @p lam alone if it is known.
        fe::Bitset plan(Lam* lam) const { return plan(lam->type(), key(lam)); }

    private:
        fe::Bitset plan(const Def* type, const Def* key) const;
        /// What a keep of @p lam's parameters applies to: @p lam itself if all its uses are calls or jumps, else its
        /// Pi, which every unknown Lam of this type shares.
        const Def* key(Lam* lam) const {
            return lam->is_rewritable() && !unknown_.contains(lam) ? static_cast<const Def*>(lam) : lam->type();
        }

        void prepare() final;
        void unknown(Lam* lam) final { unknown_.emplace(lam); }
        const Def* rewrite_mut_Lam(Lam*) final;
        const Def* rewrite_imm_App(const App*) final;
        const Def* rewrite_imm_Extract(const Extract*) final;
        const Def* rewrite_imm_Insert(const Insert*) final;

        /// Keeps @p tuple whole unless the outermost part of @p idx is constant.
        void keep_indexed(const Def* tuple, const Def* idx);
        /// Keeps each `«n; T»` parameter whole that @p arg, a component of an Axm's argument, passes on as a whole.
        void keep_whole(const Def* arg);
        /// Keeps the parameters @p mask of @p key, a known Lam or a Pi, whole.
        void keep(const Def* key, const fe::Bitset& mask);
        /// Keeps @p def whole if it is a Lam's Var or one of its parameters.
        void keep_var(const Def* def);
        bool kept(const Def* key, size_t dom) const; ///< Is parameter @p dom of @p key kept whole?
        /// Does coerce() see through @p type, i.e. split it or η-wrap it?
        /// The shape of whatever lies below any other type must be kept.
        static bool transparent(const Def* type) { return type->isa<Pi>() || splittable(type); }
        /// Keeps the `Cn`%s below the parts of @p type that coerce() cannot take apart.
        void keep_opaque(DefSet& structural, DefSet& opaque, const Def* type);
        /// Keeps every `Cn` in the immutable subgraph of @p def whole.
        void keep_cns(DefSet& visited, const Def* def);
        /// Keeps every `Cn` in the immutable subgraph of @p def whole, except for a parameter that one peel turns into
        /// a flat memory token, like the parameter list `[mem.M 0, …]` of a `fun`.
        void keep_abi(DefSet& visited, const Def* def);
        /// Does @p type start with a memory token, possibly after one peel?
        static bool has_mem(const Def* type, bool peel);

        /// Not in lattice(), as its map() of the Pi would break type arguments like `mem.slot (H, 0)`.
        GIDMap<const Def*, fe::Bitset> keeps_;
        LamSet interfaces_;        ///< Interface Lam%s whose signature keep_opaque() has seen.
        LamSet unknown_;           ///< Lam%s with a use other than as a callee.
        const Def* mem_ = nullptr; ///< `core.M`, if loaded.
    };

public:
    Scalarize(World& world, flags_t annex)
        : RWPhase(world, annex, &analysis_)
        , analysis_(world) {}

private:
    /// Rebuilds what an interface Lam's signature mentions in its old shape and leaves everything else to Scalarize.
    class Keep : public Rewriter {
    public:
        Keep(Scalarize& sca)
            : Rewriter(sca.new_world())
            , sca_(sca) {}

        const Def* rewrite(const Def*) final;

    private:
        bool has_cn(const Def*);

        Scalarize& sca_;
        DefMap<bool> has_cn_;
    };

    const Def* rewrite_imm_Pi(const Pi*) final;
    const Def* rewrite_imm_App(const App*) final;
    /// The new Lam for @p old; the old Var maps to its reassembly from the new one.
    Lam* stub(Lam* old, const fe::Bitset& mask);
    /// Flattens @p pi%'s domain one level according to @p mask and rewrites its components with @p rw.
    const Def* flatten(Rewriter& rw, const Pi* pi, const fe::Bitset& mask);
    const Def* rewrite_mut_Lam(Lam*) final;

    Analysis analysis_;
    Keep keep_{*this};
};

} // namespace mim::plug::mem::phase
