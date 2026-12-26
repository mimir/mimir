#pragma once

#include <mim/phase.h>
#include <mim/tuple.h>

namespace mim::plug::mem::phase {

/// Lets every Dispatch pass nothing but memory.
/// After mim::EtaConv, a Lam in a Dispatch occurs nowhere else, so it takes only the memory and the rest directly.
/// Any other target becomes a wrapper that takes the memory `m` and jumps to it with `m` and the other arguments.
/// A Dispatch without memory passes `()` until mem::phase::AddMem gives each target a `mem.M`.
/// A Switch that is the return continuation of a call becomes a continuation that ends in such a Dispatch.
/// A wrapper passes more than memory, so it is no η-redex and stays stable next to mim::EtaConv.
/// mim::DispatchNormalize η-expands the remaining non-Lam targets later.
class SinkArgs : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    /// Jumps to @p sw with the rewritten @p args, of which only those in @p sieve pass through the Dispatch.
    const Def* sink(const Switch& sw, const Sieve& sieve, Defs args);
};

} // namespace mim::plug::mem::phase
