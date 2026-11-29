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

namespace detail {
inline void find_unknowns(const Def* def, DefSet& done, LamSet& unknowns) {
    if (def->isa<Var>() || def->is_ground() || !done.emplace(def).second) return;
    if (auto app = def->isa<App>())
        if (auto lam = app->callee()->isa_mut<Lam>()) {
            find_unknowns(app->type(), done, unknowns);
            find_unknowns(app->arg(), done, unknowns);
            for (auto d : lam->deps())
                find_unknowns(d, done, unknowns);
            return;
        }
    if (auto lam = def->isa_mut<Lam>()) unknowns.emplace(lam);
    for (auto d : def->deps())
        find_unknowns(d, done, unknowns);
}
} // namespace detail

/// The units of @p order that get a convention of their own instead of the ABI: neither external nor recursive, and
/// only ever called or jumped to.
inline LamSet known(World& world, const Nest& nest, fe::View<Lam*> order) {
    auto done     = DefSet();
    auto unknowns = LamSet();
    for (auto mut : world.externals().muts())
        detail::find_unknowns(mut, done, unknowns);
    auto res = LamSet();
    for (auto lam : order)
        if (!lam->is_external() && !unknowns.contains(lam) && !nest[lam]->is_recursive()) res.emplace(lam);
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
    /// The entries of all units; a jump to one of them leaves the current unit.
    const LamSet& units() const { return units_; }
    /// The units with a convention of their own, see mach::known.
    const LamSet& known() const { return known_; }
    /// The Nest whose root children are the units; a visited unit is still as it was at the start.
    const Nest& nest() const { return *nest_; }

protected:
    /// Handles the units @p order, each before the units that call or jump to it.
    virtual void compile(fe::View<Lam*> order) = 0;

private:
    void start() final {
        auto nest  = Nest(world(), funs(world()), true, Nest::Place::Late);
        auto order = mach::units(nest);
        nest_      = &nest;
        units_     = LamSet(order.begin(), order.end());
        known_     = mach::known(world(), nest, order);
        compile(order);
        nest_ = nullptr;
    }

    const Target& target_;
    LamSet units_;
    LamSet known_;
    const Nest* nest_ = nullptr;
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
