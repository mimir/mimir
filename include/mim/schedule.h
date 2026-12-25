#pragma once

#include "mim/nest.h"
#include "mim/use.h"

namespace mim {

class Scheduler {
public:
    /// @name Construction
    ///@{
    Scheduler() = default;
    explicit Scheduler(const Nest&);
    Scheduler(Scheduler&&) noexcept            = default;
    Scheduler& operator=(Scheduler&&) noexcept = default;
    ///@}

    /// @name Getters
    ///@{
    World& world() { return nest().world(); }
    const Nest& nest() const { return *nest_; }
    Def* root() const { return nest_->root()->mut(); }
    fe::View<Use> uses(const Def* def) const { return uses_.uses(def); }
    ///@}

    /// @name Compute Schedules
    ///@{
    /// A closed immutable has no place of its own.
    /// Scheduler::late and Scheduler::smart yield `nullptr` for it, so the caller decides.
    static bool is_remat(const Def* def) { return !def->isa_mut() && def->is_closed(); }
    const Nest::Node* early(const Def*);
    const Nest::Node* late(Def* curr, const Def*);
    const Nest::Node* smart(Def* curr, const Def*);
    ///@}

private:
    const Nest* nest_ = nullptr;
    UseMap uses_;
    DefMap<const Nest::Node*> early_, late_, smart_;
};

} // namespace mim
