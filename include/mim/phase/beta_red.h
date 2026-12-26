#pragma once

#include "mim/phase.h"

namespace mim {

/// Inlines in post-order all Lam%s that occur exactly *once* in the program or are trivial forwarders.
class BetaRed : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    bool analyze() final;
    void visit(const Def*, bool candidate);
    void note(const Def*, bool candidate); // lattice: true -> false
    /// Is @p def new? If not, marks the Lam%s of a back edge as cyclic.
    bool enter(const Def* def);

    const Def* rewrite_imm_App(const App*) final;
    const Def* reduce(Lam*, const Def* old_arg);
    bool is_once(Lam* lam) const { return fe::assert_lookup(once_, lam); }
    bool is_candidate(Lam* lam) const { return !cyclic_.contains(lam) && (is_once(lam) || trivial_.contains(lam)); }

    DefMap<bool> on_stack_; ///< Every analyzed Def and whether BetaRed::visit is still below it.
    LamMap<bool> once_;
    LamSet trivial_;
    LamSet cyclic_;
};

} // namespace mim
