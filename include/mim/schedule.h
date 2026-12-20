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
    Scheduler(const Scheduler&) = delete;
    Scheduler(Scheduler&& other) noexcept
        : Scheduler() {
        swap(*this, other);
    }
    Scheduler& operator=(Scheduler other) noexcept { return swap(*this, other), *this; }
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

    friend void swap(Scheduler& s1, Scheduler& s2) noexcept {
        using std::swap;
        swap(s1.nest_, s2.nest_);
        swap(s1.early_, s2.early_);
        swap(s1.late_, s2.late_);
        swap(s1.smart_, s2.smart_);
        swap(s1.uses_, s2.uses_);
    }

private:
    const Nest* nest_ = nullptr;
    UseMap uses_;
    DefMap<const Nest::Node*> early_, late_, smart_;
};

} // namespace mim
