#pragma once

#include <algorithm>
#include <memory>

#include <mim/driver.h>
#include <mim/nest.h>
#include <mim/phase.h>
#include <mim/use.h>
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

/// Visits the closed `Cn`s with a body of a scheduled World, each before the ones that call or jump to it.
class FunPhase : public Phase {
public:
    FunPhase(World& world, flags_t annex, const Target& target)
        : Phase(world, annex)
        , target_(target) {}

    const Target& target() const { return target_; }
    /// The arguments `-X <backend>:<arg>` of the Target's backend plugin.
    const fe::Vector<std::string>& target_args() { return driver().args(target_.name()); }
    /// The functions with a convention of their own: neither external nor recursive, and only ever called or jumped to.
    const LamSet& known() const { return known_; }
    const Uses& uses(const Def* def) const { return uses_[def]; }
    const Nest& nest() const { return *nest_.get(); }
    const auto& funs() const { return funs_; }

protected:
    virtual void visit(Lam*) = 0;
    void start() override {
        nest_ = std::make_unique<Nest>(world(), Nest::Place::Early);
        uses_ = UseMap(world());
        for (const auto& scc : nest().root()->rev_topo()) {
            for (auto node : *scc) {
                if (auto lam = Lam::isa_mut_cn(node->mut()); lam && lam->is_set()) {
                    funs_.emplace_back(lam);
                    if (lam->is_rewritable() && !node->is_recursive()
                        && std::ranges::all_of(uses(lam), [](Use u) { return u->isa<App>() && u.index() == 0; }))
                        known_.emplace(lam);
                }
            }
        }
        for (auto fun : funs())
            visit(fun);
    }

private:
    const Target& target_;
    UseMap uses_;
    std::unique_ptr<Nest> nest_;
    fe::Vector<Lam*> funs_;
    LamSet known_;
};

} // namespace mim::plug::mach
