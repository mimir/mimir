#pragma once

#include "mim/phase.h"
#include "mim/tuple.h"

namespace mim {

/// Normalizes Dispatch%es: η-expands non-Lam targets so that every target of a `(t_0, ..., t_n)#index`
/// jump table is a Lam, as later phases and the backends expect.
/// Each occurrence of a target gets its own wrapper, so no target is reached twice from the same block.
/// It also η-expands a Switch that is the return continuation of a call, so that its Dispatch ends a Lam of its own.
/// Its wrappers are η-redexes, so it runs after the last mim::EtaConv, which would reduce them again.
class DispatchNormalize : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    /// η-expands the targets of @p sw to Lam%s, recursively.
    const Def* normalize(Switch sw);
    const Def* eta_expand(const Def*);
};

} // namespace mim
