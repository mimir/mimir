#pragma once

#include "mim/plug/mach/phase.h"

namespace mim::plug::mach {

/// Closes every join of a scheduled function over its values, i.e., every block that a jump passes control to.
/// The values that a join uses but does not define become parameters, and every jump to it passes them.
/// A parameter that nobody reads is dropped.
/// A join's parameters come sorted by Target::Class with the `mem.M 0` first, and by definition within a class.
/// A branch target or a return continuation has a single predecessor and stays nested in it.
/// A branch passes nothing but its memory (see mem::phase::SinkArgs).
/// A CFG::Block::landing keeps its parameters: the block with its `mach.cont` stores the values that it uses into the
/// frame, and it loads them at its entry.
class Close : public FunPhase {
public:
    using FunPhase::FunPhase;

private:
    Lam* visit(Lam*) final;
};

} // namespace mim::plug::mach
