#pragma once

#include <mim/rewrite.h>
#include <mim/world.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Rewrites a value of a block under reconstruction: memory becomes @p m; @p map and @p lams replace values and blocks.
/// `mach.spilling` and `mach.constrain` rebuild a block, which neither Rewriter nor VarRewriter can do:
/// - The keys are no Var%s: @p map holds the current version of each value, instructions and projections alike.
///   After reloads, splits, and SSA reconstruction, a value has several definitions.
/// - Every `mem.M` becomes @p m, the block's current chain end.
/// - It never builds an instruction itself, since the chain places them one by one; reaching an unmapped one bails.
///   Closed Def%s and mutables pass through as they are, except that @p lams replaces blocks.
/// - The substitution changes after every instruction, as @p map and @p m move on.
///   A memo shared across instructions would be wrong, so each instruction gets a Subst of its own.
class Subst : public Rewriter {
public:
    Subst(const Target& target, World& world, const Def2Def& map, const Def* m, const LamMap<Lam*>& lams)
        : Rewriter(world)
        , target_(target)
        , map_(map)
        , lams_(lams)
        , m_(m) {}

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
    const Target& target_;
    const Def2Def& map_;
    const LamMap<Lam*>& lams_;
    const Def* m_;
};

} // namespace mim::plug::mach
