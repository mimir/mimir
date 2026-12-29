#pragma once

#include "mim/phase/sig_phase.h"

namespace mim {

/// Aggressive Dead Code Elimination.
/// Removes Lam params nobody needs - including those that are merely forwarded to other dead params,
/// like a loop-carried value that never leaves its loop.
///
/// DCE is a backward problem, but an Analysis runs forward.
/// So we optimistically assume every param of a known Lam to be dead and propagate a Proxy for it.
/// Afterwards, Analysis::find_unknowns walks the abstract World and pins each param whose Proxy survived in a live
/// position. Then, we redo.
///
/// Lattice per Lam::var:
/// ```
///  ⊤      ← Live
///  |
/// Dead    ← Proxy
///  |
///  ⊥
/// ```
class ADCE : public DropParams {
private:
    class Analysis : public mim::Analysis {
    public:
        Analysis(World& world)
            : mim::Analysis(world, "ADCE::Analysis") {}

        bool is_dead(const Def* var) const;

    private:
        const Def* rewrite_imm_App(const App* app) final { return rewrite_known(app); }
        DefVec join_args(const App*, Lam*, DefVec&) final;

        void finalize() final { find_unknowns(); }
        bool needs_targ(Lam* lam, size_t i) final { return !is_dead(lam->tvar(i)); }
        void reach(const Proxy*) final;
    };

public:
    ADCE(World& world, flags_t annex)
        : DropParams(world, annex, &analysis_)
        , analysis_(world) {}

private:
    Sieve keep(Lam*) final;
    const Def* dropped(Lam*, size_t) final;

    Analysis analysis_;
};

} // namespace mim
