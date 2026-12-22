#pragma once

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

/// The block schedule of one function: the order of its blocks and where each jump really goes.
struct Layout {
    fe::Vector<const Liveness::Block*> order;
    LamMap<Lam*> forward; ///< A block that is only a jump without moves, to its final target.
    /// A block that only tests and branches; a jump to it that cannot fall through emits it in place.
    LamSet dup;

    /// Where a jump to @p lam goes once the blocks in #forward are skipped.
    Lam* target(Lam* lam) const {
        if (auto to = fe::lookup(forward, lam)) return to;
        return lam;
    }
};

/// Schedules the blocks of @p live.
/// A block in @p skip is only a jump without moves; it is not placed unless it is part of a cycle of such blocks.
/// Each block is followed by the one it falls through to, where possible: at a select, an unplaced target that
/// does not end its chain and lies in the deeper loop, else the select's ff target; a block that ends its chain
/// without a successor is scheduled last.
/// A loop whose header tests for its exit is rotated: its header follows the latch and falls through to the exit.
/// A header that is only a test is a Layout::dup as well, so a jump that enters the loop takes a copy of the test.
Layout layout(const Liveness& live, const LamSet& skip);

} // namespace mim::plug::mach
