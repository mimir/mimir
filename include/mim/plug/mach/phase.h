#pragma once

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

/// The closed `Cn`s with a body that get a convention of their own instead of the ABI.
/// Such a function is neither external nor recursive, and only ever called or jumped to.
/// Recursion also counts through other closed functions, so it takes the Nest of all of them.
inline LamSet known(World& world, fe::View<Def*> funs, const Nest& nest) {
    struct Unknowns : Analysis {
        Unknowns(World& world)
            : Analysis(world, "unknowns") {
            find_unknowns();
        }
        void unknown(Lam* lam) final { lams.emplace(lam); }
        LamSet lams;
    } unknowns(world);
    auto res = LamSet();
    for (auto fun : funs)
        if (auto lam = fun->as<Lam>(); !unknowns.lams.contains(lam) && !nest[lam]->is_recursive()) res.emplace(lam);
    return res;
}

/// Visits the closed `Cn`s with a body of a scheduled World for one Target, each before the ones that call or jump to
/// it.
class FunPhase : public Phase {
public:
    FunPhase(World& world, flags_t annex, const Target& target)
        : Phase(world, annex)
        , target_(target) {}

    const Target& target() const { return target_; }
    /// The arguments `-X <backend>:<arg>` of the Target's backend plugin.
    const fe::Vector<std::string>& target_args() { return driver().args(target_.name()); }
    /// The functions with a convention of their own, see mach::known.
    const LamSet& known() const { return known_; }

protected:
    virtual void visit(Lam*) = 0;
    void start() override {
        auto funs = fe::Vector<Def*>();
        world().for_each<Lam>(true, [&](Lam* lam) {
            if (Lam::isa_mut_cn(lam)) funs.emplace_back(lam);
        });
        auto nest = Nest(world(), funs, false, Nest::Place::Late);
        known_    = mach::known(world(), funs, nest);
        for (auto node : nest.pre_order() | std::views::reverse)
            if (auto lam = node->mut()->isa<Lam>(); lam && lam->is_closed() && lam->is_set() && Lam::isa_mut_cn(lam))
                visit(lam);
    }

private:
    const Target& target_;
    LamSet known_;
};

} // namespace mim::plug::mach
