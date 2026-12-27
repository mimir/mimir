#pragma once

#include <memory>
#include <optional>

#include <mim/driver.h>
#include <mim/nest.h>
#include <mim/phase.h>
#include <mim/use.h>
#include <mim/world.h>

#include "mim/plug/mach/cfg.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Registers the Phase @p P for the annex @p A, constructed with the Target of the one loaded backend.
template<class A, class P>
void hook(Flags2Phases& phases) {
    fe::assert_emplace(phases, Annex::base<A>(), [](World& world, const App*) {
        return std::make_unique<P>(world, Annex::base<A>(), Target::of(world.driver()));
    });
}

/// The closed `Cn`s with a body of a scheduled World, each before the ones that call or jump to it, but no block that
/// for_each_cont() finds or that Target::is_landing().
class Funs {
public:
    explicit Funs(World& world) {
        auto uses     = UseMap(world);
        auto nest     = Nest(world, Nest::Place::Early);
        auto blocks   = LamSet();
        auto forwards = LamSet();       // pass their return continuation on or are passed one
        auto parents  = LamMap<Lam*>(); // of each closed block, one that mentions it
        auto landers  = LamSet();
        auto top      = [&](Lam* lam) {
            auto node = nest[lam];
            while (!node->inest()->is_root())
                node = node->inest();
            return node->mut()->as<Lam>();
        };
        for (auto mut : nest.muts()) {
            auto lam  = mut->isa<Lam>();
            auto term = lam && lam->is_set() ? lam->body()->isa<App>() : nullptr;
            if (!term) continue;
            auto block = [&](Lam* k) {
                blocks.emplace(k);
                if (!k->is_closed()) return;
                if (auto t = top(lam); t != k) parents.emplace(k, t);
            };
            for_each_cont(term, block);
            for (auto m : term->local_muts())
                if (auto k = Lam::isa_mut_basicblock(m); k && Target::is_landing(k)) block(k), landers.emplace(lam);
            if (!Pi::isa_returning(term->callee_type())) continue;
            auto n = term->num_args();
            auto k = term->arg(n, n - 1);
            if (Lam::isa_mut_basicblock(k)) continue;
            if (auto callee = term->callee()->isa_mut<Lam>()) forwards.emplace(callee);
            if (auto var = Var::isa_tproj(k).first)
                if (auto caller = var->binder()->isa_mut<Lam>()) forwards.emplace(caller);
        }
        // Whoever calls a function with a landing block may get back from anywhere, with any register clobbered.
        auto lands = LamSet();
        for (auto lam : landers) {
            auto fun = top(lam);
            while (blocks.contains(fun))
                fun = fe::assert_lookup(parents, fun);
            lands.emplace(fun);
        }
        for (const auto& scc : nest.root()->rev_topo())
            for (auto node : *scc)
                if (auto lam = Lam::isa_mut_cn(node->mut()); lam && lam->is_set() && !blocks.contains(lam)) {
                    funs_.emplace_back(lam);
                    if (lam->is_rewritable() && !lam->ret_pi() && uses.is_known(lam)) pops_.emplace(lam);
                    if (!lam->is_rewritable() || node->is_recursive() || !uses.is_known(lam) || lands.contains(lam))
                        continue;
                    known_.emplace(lam);
                    if (lam->ret_pi() && !forwards.contains(lam)) own_results_.emplace(lam);
                }
    }

    const auto& funs() const { return funs_; }
    /// The functions with a convention of their own: neither external nor recursive, only ever called or jumped to, and
    /// without a CFG::Block::landing.
    const LamSet& known() const { return known_; }
    /// The known() functions that return in registers of their own: no call passes a return continuation on to them,
    /// and they pass on none of their own, whose caller would expect its results elsewhere.
    const LamSet& own_results() const { return own_results_; }
    /// The functions that never return and whose address nobody takes, which pop their own arguments off the stack.
    /// So they can jump to each other with any number of arguments without growing the stack.
    const LamSet& pops() const { return pops_; }

private:
    fe::Vector<Lam*> funs_;
    LamSet known_;
    LamSet own_results_;
    LamSet pops_;
};

/// What FunWalk and FunPhase share: the Target and the Funs of the World, once start() computed them.
template<class P>
class FunBase : public P {
public:
    FunBase(World& world, flags_t annex, const Target& target)
        : P(world, annex)
        , target_(target) {}

    const Target& target() const { return target_; }
    /// The arguments `-X <backend>:<arg>` of the Target's backend plugin.
    fe::View<std::string> target_args() { return this->driver().args(target_.name()); }
    const LamSet& known() const { return funs_->known(); }
    const LamSet& own_results() const { return funs_->own_results(); }
    const LamSet& pops() const { return funs_->pops(); }

protected:
    const Funs& funs(World& world) { return funs_.emplace(world); }

private:
    const Target& target_;
    std::optional<Funs> funs_;
};

/// Visits the Funs of a scheduled World without changing it.
class FunWalk : public FunBase<Phase> {
public:
    using FunBase::FunBase;

protected:
    virtual void visit(Lam*) = 0;
    void start() override {
        for (auto fun : funs(world()).funs())
            visit(fun);
    }
};

/// Builds a new version of each of the Funs in old_world(), which the rewrite then puts in place of the function.
class FunPhase : public FunBase<RWPhase> {
public:
    using FunBase::FunBase;

protected:
    /// The new version of @p fun, or @p fun itself; a callee's version already exists, but calls still name @p fun.
    virtual Lam* visit(Lam* fun) = 0;
    void start() override {
        for (auto fun : funs(old_world()).funs())
            if (auto version = visit(fun); version != fun) versions_[fun] = version;
        RWPhase::start();
    }

    const Def* rewrite_mut_Lam(Lam* lam) override {
        if (auto version = fe::lookup(versions_, lam)) return map(lam, rewrite(version));
        return RWPhase::rewrite_mut_Lam(lam);
    }

private:
    LamMap<Lam*> versions_;
};

} // namespace mim::plug::mach
