#pragma once

#include <mim/phase.h>

namespace mim::plug::mem::phase {

/// Hoists every `mem.mslot` to the entry of its function, so that a loop takes its slots once.
/// This is sound since a slot's continuation delimits its lifetime.
/// A slot stays if its type or size depends on a Var of a nested Lam.
/// It also stays if its function has no `mem.M` of the slot's address space.
class HoistSlots : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    bool analyze() final;
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    const Def* rewrite_imm_App(const App*) final;

    /// Function ↦ the slots to hoist into its entry, in pre-order.
    LamMap<fe::Vector<const App*>> fun2slots_;
    /// Hoisted slot ↦ its pointer, taken in the new entry.
    DefMap<const Def*> slot2ptr_;
};

} // namespace mim::plug::mem::phase
