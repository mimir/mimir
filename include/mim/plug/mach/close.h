#pragma once

#include "mim/plug/mach/phase.h"

namespace mim::plug::mach {

/// Closes every block of a scheduled function over its values, except for the entry and the return continuations.
/// The values that a block uses but does not define become parameters, and every jump to it passes them.
/// The two targets of a branch share one argument, so both take the union of their values.
/// The parameters of a closed block come sorted by Target::Class with the `mem.M 0` first, in order within a class.
/// A return continuation stays nested in the block that calls with it, so its values are live across the call.
class Close : public FunPhase {
public:
    using FunPhase::FunPhase;

private:
    void visit(Lam*) final;
};

} // namespace mim::plug::mach
