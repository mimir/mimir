#pragma once

#include <mim/world.h>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

/// Rewrites the values of the blocks that `mach.spilling` and `mach.constrain` rebuild instruction by instruction.
/// - The keys are no Var%s: at() holds the current version of each value, instructions and projections alike.
///   After reloads, splits, and SSA reconstruction, a value has several definitions.
/// - Every `mem.M` becomes the block's current chain end.
/// - It never builds an instruction itself, since the chain places them one by one; reaching an unmapped one bails.
/// - The substitution changes after every instruction, so at() starts a new memo.
class Subst : public BlockRewriter {
public:
    using BlockRewriter::BlockRewriter;

    /// Substitutes @p map and the memory @p m from now on.
    Subst& at(const Def2Def& map, const Def* m) {
        reset();
        map_ = &map;
        m_   = m;
        return *this;
    }

    const Def* rewrite(const Def* def) final;

    /// Rewrites @p app per argument, so an instruction passed as the whole argument gets the new memory.
    /// This covers a jump and an instruction whose argument `(m, v)` η-collapsed into the instruction before it, as in
    /// `load (add (a, b))`, where a spill after the `add` must come before the `load`.
    const Def* rewrite_args(const App* app) {
        auto n    = app->num_args();
        auto args = DefVec(n, [&](size_t i) { return rewrite(app->arg(n, i)); });
        return world().app(rewrite(app->callee()), args);
    }

private:
    const Def2Def* map_ = nullptr;
    const Def* m_       = nullptr;
};

} // namespace mim::plug::mach
