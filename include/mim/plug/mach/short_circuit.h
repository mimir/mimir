#pragma once

#include <mim/phase.h>

namespace mim::plug::mach {

/// Short-circuits a branch on `a ∨ b` or `a ∧ b` into branches on `a` and `b`, so isel branches on their flags.
/// Branches and selects on the lowest bit of `x >> k` by the flags of `x & 2^k`.
class ShortCircuit : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    const Def* rewrite_imm_Extract(const Extract*) final;
    const Def* split(const Def* cond, const Def* ff, const Def* tt, const Def* arg);
};

} // namespace mim::plug::mach
