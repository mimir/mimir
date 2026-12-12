#pragma once

#include <mim/phase.h>
#include <mim/tuple.h>
#include <mim/use.h>

namespace mim::plug::mem::phase {

/// Lets every Dispatch pass nothing but memory.
/// A Lam that occurs in this Dispatch only takes just the memory and the rest directly.
/// Any other target becomes a wrapper per Dispatch that takes the memory `m` and jumps to it with `m` and the other
/// arguments. A Dispatch without memory passes `()` until mem::phase::AddMem gives each target a `mem.M`. A wrapper
/// passes more than memory, so it is no η-redex and stays stable next to mim::EtaConv. mim::DispatchNormalize η-expands
/// the remaining non-Lam targets later.
class SinkArgs : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    void start() final {
        uses_ = UseMap(old_world());
        RWPhase::start();
    }
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    const Def* sink(const Dispatch&, const Sieve&);
    /// Does @p lam occur nowhere but among the targets of @p dispatch?
    bool is_private(const Lam* lam, const Dispatch& dispatch) const;

    UseMap uses_;
};

} // namespace mim::plug::mem::phase
