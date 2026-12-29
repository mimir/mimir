#pragma once

#include "mim/phase.h"
#include "mim/tuple.h"

namespace mim {

/// An RWPhase that gives some Lam%s a new signature and adapts their calls.
///
/// Such a Lam has exactly one *version* in new_world().
/// If it were also rebuilt as is, both would share the memoized Def%s of its body, which mention the Var of only one.
/// So its calls, any other mention, its Var, and a callee that only folds to it in new_world() all lead to its version.
/// A Lam among Analysis::unknowns() must keep its signature, since not all of its calls are known.
class SigPhase : public RWPhase {
public:
    using RWPhase::RWPhase;

protected:
    /// Does @p old_lam get a new signature?
    virtual bool has_version(Lam* old_lam) = 0;
    /// Fills a stub() for @p old_lam; invoked once by version().
    virtual Lam* build_lam(Lam* old_lam) = 0;
    /// The new args for the call @p old_app of @p old_lam with @p old_targs, one per tvar.
    virtual DefVec build_args(const App* old_app, Lam* old_lam, Defs old_targs) = 0;
    /// The new spelling of @p old_lam%'s Var, even if build_lam() did not map() it yet.
    virtual const Def* var_of(Lam* old_lam) = 0;

    /// The version of @p old_lam, which it builds on first use.
    Lam* version(Lam* old_lam);
    /// Creates the still empty version of @p old_lam with the domain @p new_doms.
    Lam* stub(Lam* old_lam, Defs new_doms);
    /// Calls the version of @p old_lam in place of @p old_app.
    const Def* call(const App* old_app, Lam* old_lam, Defs old_targs);

    const Def* rewrite_imm_App(const App*) override;
    const Def* rewrite_imm_Var(const Var*) final;
    const Def* rewrite_mut_Lam(Lam*) final;

private:
    LamBiMap old2new_;
};

/// A SigPhase that drops params.
class DropParams : public SigPhase {
public:
    using SigPhase::SigPhase;

protected:
    /// The tvars that @p old_lam keeps; a Sieve that keeps *all* of them means: leave @p old_lam alone.
    virtual Sieve keep(Lam* old_lam) = 0;
    /// The *new* value of the @p i%-th tvar of @p old_lam, which keep() drops.
    virtual const Def* dropped(Lam* old_lam, size_t i) = 0;

private:
    bool has_version(Lam* old_lam) final { return !sieve(old_lam).all(); }
    Lam* build_lam(Lam*) final;
    DefVec build_args(const App*, Lam*, Defs) final;
    const Def* var_of(Lam*) final;

    const Sieve& sieve(Lam*); ///< Memoizes keep().

    GIDNodeMap<Lam*, Sieve> lam2sieve_; // a Sieve& outlives nested rewrites
};

} // namespace mim
