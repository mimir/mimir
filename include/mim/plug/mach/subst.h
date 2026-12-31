#pragma once

#include <mim/world.h>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

/// Rebuilds the blocks of `mach.spilling` and `mach.constrain` instruction by instruction.
/// - After reloads, splits, and SSA reconstruction, a value has several definitions; it is rewritten to its version().
/// - A block has one chain, so every `mem.M` is rewritten to mem(), its current end.
/// - A whole Var or instruction is rewritten to the tuple of its projections, each of which has a version of its own.
/// - It never builds an instruction itself, since the chain places them one by one; reaching one without a version
/// bails.
class Subst : public BlockRewriter {
public:
    using BlockRewriter::BlockRewriter;

    /// @name Current Versions
    /// A change invalidates what has been rewritten so far.
    ///@{
    const Def* mem() const { return mem_; }
    void set_mem(const Def* mem) {
        reset();
        mem_ = mem;
    }
    /// The current version of @p v, a value or a return continuation, or `nullptr`.
    const Def* version(const Def* v) const { return fe::lookup(versions_, v); }
    /// Makes @p new_def the version of @p def or, if @p def consists of several values, of each of them.
    /// With `nullptr`, the value @p def no longer has a version.
    void set_version(const Def* def, const Def* new_def);
    /// Starts the new version of @p block with its memory and its live-in values, which come from the end of the one
    /// block that jumps to it.
    void enter(const Liveness::Block& block);
    /// Ends the new version of @p block, from where the blocks nested in it take their live-in values.
    void leave(const Liveness::Block& block);
    ///@}

    const Def* rewrite(const Def* def) final;
    /// The instruction or jump @p app on the current versions.
    const Def* rebuild(const App* app) { return world().app(rewrite(app->callee()), rewrite(app->arg())); }

private:
    Def2Def versions_;
    LamMap<Def2Def> exits_; ///< The version of each live value at the end of a block.
    const Def* mem_ = nullptr;
};

} // namespace mim::plug::mach
