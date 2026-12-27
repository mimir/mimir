#pragma once

#include <optional>

#include <mim/nest.h>
#include <mim/phase.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Closes Lams over the values that they use of the Lams around them.
/// A continuation among these, which only the frame of its function can run, is passed on by its address.
class Lifter : public RWPhase {
public:
    Lifter(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

protected:
    using RWPhase::rewrite;
    void finalize() override;
    const Def* rewrite(const Def*) override;
    const Def* rewrite_imm_App(const App*) override;
    const Def* rewrite_mut_Lam(Lam*) override;

    /// Leaves the body of the closed @p new_lam to finalize(), as it must not depend on whoever refers to @p old_lam.
    const Def* defer(Lam* old_lam, Lam* new_lam) {
        deferred_.emplace_back(old_lam, new_lam);
        return map(old_lam, new_lam);
    }
    /// Maps what the lifted @p old_lam takes to the parameters of its new version @p new_lam.
    virtual void take(Lam* old_lam, Lam* new_lam);
    /// The new version of the lifted @p lam, whose body finalize() rewrites.
    Lam* lifted(Lam* lam);
    /// Its type, which takes the free values of @p lam in addition.
    virtual const Pi* lifted_type(Lam* lam);
    /// Where the additional parameters of @p lam go: before its return continuation.
    static size_t pos(Lam* lam) { return lam->num_vars() - (Pi::isa_returning(lam->type()) ? 1 : 0); }
    /// Calls the lifted version of @p lam with the rewritten @p args and what it takes in addition.
    const Def* call(Lam* lam, DefVec args);
    /// What a Lam gets for the free value or continuation @p def in the function at hand.
    const Def* pass(const Def* def) { return Pi::isa_cn(def->type()) ? address(def) : rewrite(def); }
    const Def* pass_type(const Def* def) {
        return Pi::isa_cn(def->type()) ? new_world().type_i64() : rewrite(def->type());
    }
    /// Makes @p val, which the Lam at hand got by pass(), its version of @p def.
    void receive(const Def* def, const Def* val) { Pi::isa_cn(def->type()) ? exits_[def] = val : map(def, val); }
    /// The address of the continuation @p k in the function at hand.
    const Def* address(const Def* k);

    const Target& target_;
    LamMap<DefVec> free_;      ///< Each Lam to lift ↦ what it uses but does not define.
    DefMap<const Def*> exits_; ///< A continuation of an enclosing function ↦ the parameter with its address.

private:
    LamMap<Lam*> lifted_;
    fe::Vector<std::pair<Lam*, Lam*>> deferred_; ///< Closed Lams whose stubs await their bodies.
    DefMap<const Def*> addrs_;                   ///< The address() of each other continuation in the function at hand.
};

/// Closes each called function that uses values of an enclosing one: it takes them as parameters (lambda lifting).
/// `compile.static_arg_opt` and `mem.seo` make a function use such values, so this runs after the last of them.
class Lift : public Lifter {
public:
    using Lifter::Lifter;

private:
    void start() final;

    /// What @p lam uses but does not define: values, and continuations of an enclosing function.
    DefVec collect(Lam* lam) const;
    /// Does only @p lam jump to its exit @p k, which never gets back to a lifted function?
    /// Then @p k becomes part of @p lam, which otherwise has to leave its frame to get to @p k.
    bool owns(Lam* lam, Lam* k) const;

    std::optional<const Nest> late_;
};

} // namespace mim::plug::mach
