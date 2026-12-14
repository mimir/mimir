#pragma once

#include <mim/phase.h>

#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Rewrites short instruction sequences of a register-allocated World where the Target allows it.
/// A flag setter goes if Target::shares_flags lets its readers read the flags that the instruction right before it
/// leaves; that instruction becomes a `sched (flagged f) m x`.
class Peephole : public RWPhase {
public:
    Peephole(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

private:
    bool analyze() final;
    void fuse(const Liveness&);
    /// The value that @p def copies: without `in` and views, and a parameter of a block with one predecessor as what
    /// its jump passes.
    const Def* origin(const Liveness&, const Def* def) const;
    DefVec origins(const Liveness& live, const App* insn) const;
    const Def* rewrite_imm_App(const App*) final;
    /// The new `sched (flagged f) m x` of the old @p producer `sched f m x`.
    const App* flagged(const App* producer);

    const Target& target_;
    DefMap<const App*> setter2producer_;
    DefSet producers_;
    DefMap<const App*> flagged_;
};

} // namespace mim::plug::mach
