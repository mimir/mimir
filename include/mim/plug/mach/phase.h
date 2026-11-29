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

/// The Node%s of @p scc in a deterministic order.
inline fe::Vector<const Nest::Node*> sorted(const Nest::Node::SCC& scc) {
    auto res = fe::Vector<const Nest::Node*>(scc.begin(), scc.end());
    std::ranges::sort(res, {}, &Nest::Node::gid);
    return res;
}

/// The units that get a convention of their own instead of the ABI.
/// Such a unit is neither external nor recursive, and only ever called or jumped to.
inline LamSet known(World& world, const Units& units) {
    struct Unknowns : Analysis {
        Unknowns(World& world)
            : Analysis(world, "unknowns") {
            find_unknowns();
        }
        void unknown(Lam* lam) final { lams.emplace(lam); }
        LamSet lams;
    } unknowns(world);
    auto res = LamSet();
    for (auto lam : units.order())
        if (!unknowns.lams.contains(lam) && !units.nest()[lam]->is_recursive()) res.emplace(lam);
    return res;
}

/// A Phase over the units() of a scheduled world for one Target.
class UnitPhase : public Phase {
public:
    UnitPhase(World& world, flags_t annex, const Target& target)
        : Phase(world, annex)
        , target_(target) {}

    const Target& target() const { return target_; }
    /// The arguments `-X <backend>:<arg>` of the Target's backend plugin.
    const fe::Vector<std::string>& target_args() { return driver().args(target_.name()); }
    /// The units of the World; a jump to another one leaves the current unit.
    const Units& units() const { return *units_; }
    /// The units with a convention of their own, see mach::known.
    const LamSet& known() const { return known_; }

protected:
    /// Handles the units @p order, each before the units that call or jump to it.
    virtual void compile(fe::View<Lam*> order) = 0;

private:
    void start() final {
        auto units = Units(world());
        units_     = &units;
        known_     = mach::known(world(), units);
        compile(units.order());
        units_ = nullptr;
    }

    const Target& target_;
    const Units* units_ = nullptr;
    LamSet known_;
};

/// A UnitPhase that visits the units bottom-up.
class FunPhase : public UnitPhase {
public:
    using UnitPhase::UnitPhase;

protected:
    virtual void visit(Lam*) = 0;

private:
    void compile(fe::View<Lam*> order) final {
        for (auto lam : order)
            visit(lam);
    }
};

} // namespace mim::plug::mach
