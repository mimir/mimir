#pragma once

#include <mim/phase.h>
#include <mim/tuple.h>

namespace mim::plug::mem::phase {

/// Lets every Dispatch pass nothing but memory.
/// After mim::EtaConv, a Lam in a Dispatch occurs nowhere else, so it is rebuilt to take only the memory and uses the
/// other arguments directly. Any other target becomes a wrapper that takes the memory `m` and jumps to it with `m` and
/// the other arguments. A Dispatch without memory passes `()` until mem::phase::AddMem gives each target a `mem.M`. A
/// wrapper passes at least one argument besides memory, so it is no η-redex and stays stable next to mim::EtaConv;
/// mim::DispatchNormalize η-expands the remaining non-Lam targets later.
class SinkArgs : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    const Def* sink(const Dispatch&, const Sieve&);
};

} // namespace mim::plug::mem::phase
