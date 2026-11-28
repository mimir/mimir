#pragma once

#include "mim/plug/mach/phase.h"

namespace mim::plug::mach {

/// Closes every join of a scheduled function over its values, i.e., every block that a jump passes control to.
/// The values that a join uses but does not define become parameters, and every jump to it passes them.
/// The parameters of a join come sorted by Target::Class with the `mem.M 0` first, in order within a class.
/// A branch target or a return continuation has a single predecessor and stays nested in it.
/// A branch target takes nothing but memory (see mem::phase::SinkArgs).
class Close : public FunPhase {
public:
    using FunPhase::FunPhase;

private:
    void visit(Lam*) final;
};

} // namespace mim::plug::mach
