#pragma once

#include <algorithm>
#include <ranges>

#include <mim/driver.h>
#include <mim/nest.h>
#include <mim/phase.h>
#include <mim/world.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Registers the Phase @p P for the annex @p A, constructed with the Target of the one loaded backend.
template<class A, class P>
void hook(Flags2Phases& phases) {
    fe::assert_emplace(phases, Annex::base<A>(), [](World& world) {
        return std::make_unique<P>(world, Annex::base<A>(), Target::of(world.driver()));
    });
}

/// The closed functions of @p world; with all they reach, they span its units().
inline fe::Vector<Def*> funs(World& world) {
    auto res = fe::Vector<Def*>();
    world.for_each<Lam>(true, [&](Lam* lam) {
        if (Lam::isa_mut_returning(lam)) res.emplace_back(lam);
    });
    return res;
}

/// The units of compilation in the Nest::Place::Late @p nest of all funs(), each before the units that call or jump to
/// it. A unit is a closed function or a closed `Cn` without a return continuation that several units jump to. Any other
/// closed `Cn` sinks into the only unit that jumps to it and is part of it.
inline fe::Vector<Lam*> units(const Nest& nest) {
    auto res = fe::Vector<Lam*>();
    for (const auto& scc : nest.root()->topo() | std::views::reverse) {
        auto lams = fe::Vector<Lam*>();
        for (auto node : *scc)
            if (auto lam = Lam::isa_mut_cn(node->mut()); lam && lam->is_set()) lams.emplace_back(lam);
        std::ranges::sort(lams, {}, &Def::gid);
        res.insert(res.end(), lams.begin(), lams.end());
    }
    return res;
}

/// A Phase over the units() of a scheduled world for one Target.
class FunPhase : public Phase {
public:
    FunPhase(World& world, flags_t annex, const Target& target)
        : Phase(world, annex)
        , target_(target) {}

    const Target& target() const { return target_; }
    /// The arguments `-X <backend>:<arg>` of the Target's backend plugin.
    const fe::Vector<std::string>& target_args() { return driver().args(target_.name()); }
    /// The entries of all units; a jump to one of them leaves the current unit.
    const LamSet& units() const { return units_; }
    /// The Nest whose root children are the units; a visited unit is still as it was at the start.
    const Nest& nest() const { return *nest_; }

protected:
    virtual void visit(Lam*) = 0;

private:
    void start() final {
        auto nest  = Nest(world(), funs(world()), true, Nest::Place::Late);
        auto order = mach::units(nest);
        nest_      = &nest;
        units_     = LamSet(order.begin(), order.end());
        for (auto lam : order)
            visit(lam);
        nest_ = nullptr;
    }

    const Target& target_;
    LamSet units_;
    const Nest* nest_ = nullptr;
};

} // namespace mim::plug::mach
