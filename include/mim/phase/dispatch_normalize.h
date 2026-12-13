#pragma once

#include "mim/phase.h"
#include "mim/tuple.h"

namespace mim {

/// Gives every target of a `(t_0, ..., t_n)#index` jump table and every return continuation of a call a mutable Lam
/// of its own, which the backends need as a block with this jump as its only predecessor.
/// Since hash-consing merges identical blocks and makes var-free ones immutable, a target that is no mutable Lam or
/// that is reached from elsewhere too gets a kept wrapper per occurrence. Its wrappers are η-redexes, so it runs after
/// the last mim::EtaConv, which would reduce them again.
class DispatchNormalize : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    bool analyze() final;
    void count(const Def* body);
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    /// Rewrites the *old* @p sw with its targets normalized, recursively.
    const Def* normalize(Switch sw);
    const Def* target(const Def* old_target);
    const Def* wrap(const Def* new_target);

    LamMap<size_t> preds_; ///< Number of jumps to each Lam, return continuations included.
    LamSet nested_;        ///< Branch targets and return continuations with a single predecessor.
};

} // namespace mim
