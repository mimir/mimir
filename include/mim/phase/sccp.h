#pragma once

#include "mim/phase/sig_phase.h"

namespace mim {

/// SCCP - Sparse Conditional Constant Propagation - but propagates **arbitrary expressions**.
/// @see [Constant propagation with conditional branches](https://dl.acm.org/doi/pdf/10.1145/103135.103136)
///
/// Lattice per Lam::var:
/// ```
///  ⊤      ← Keep as is
///  |
/// Expr    ← Whole expression is propagated (vertically) through var
///  |
///  ⊥
/// ```
/// The vars of an unknown Lam are ⊤; EtaConv beforehand confines that to a wrapper.
class SCCP : public DropParams {
private:
    class Analysis : public mim::Analysis {
    public:
        Analysis(World& world)
            : mim::Analysis(world, "SCCP::Analyzer") {}

    private:
        const Def* propagate(Lam* lam, const Def* var, const Def* def);
        const Def* rewrite_imm_App(const App* app) final { return rewrite_known(app); }
        DefVec join_args(const App*, Lam*, DefVec&) final;
        void finalize() final { find_unknowns(); }
    };

public:
    SCCP(World& world, flags_t annex)
        : DropParams(world, annex, &analysis_)
        , analysis_(world) {}

private:
    Sieve keep(Lam*) final;
    const Def* dropped(Lam*, size_t) final;

    Analysis analysis_;
};

} // namespace mim
