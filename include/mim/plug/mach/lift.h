#pragma once

#include <memory>

#include <mim/nest.h>
#include <mim/phase.h>
#include <mim/use.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Closes each called function that uses values of an enclosing one: it takes them as parameters (lambda lifting).
/// A continuation of the enclosing function, which only that one's frame can run, becomes a parameter by its address.
/// A loop is lifted, too, if a `mach.cont` within it reaches the next iteration, as there is one record per frame.
/// `compile.static_arg_opt` and `mem.seo` make a function use such values, so this runs after the last of them.
class Lift : public RWPhase {
public:
    Lift(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

private:
    void start() final;
    void finalize() final;
    using RWPhase::rewrite;
    const Def* rewrite(const Def*) final;
    const Def* rewrite_imm_App(const App*) final;
    const Def* rewrite_mut_Lam(Lam*) final;

    /// @name Analysis
    ///@{
    /// Finds the Lams to lift below the closed @p root.
    void find(Lam* root);
    /// The open continuations whose `mach.cont` the value @p def may be.
    LamSet conts(const Def* def) const;
    /// What @p lam uses but does not define: values, and continuations of an enclosing function.
    DefVec collect(Lam* lam) const;
    /// Does only @p lam jump to its exit @p k, which never gets back to a lifted function?
    /// Then @p k becomes part of @p lam, which otherwise has to leave its frame to get to @p k.
    bool owns(Lam* lam, Lam* k) const;
    /// Is @p def a value that a register holds?
    bool is_value(const Def* def) const {
        auto type = def->type();
        return type && (Idx::isa_lit(type) || has_vec_width(type));
    }
    ///@}

    /// @name Rewrite
    ///@{
    /// The lifted version of @p lam, whose body finalize() rewrites.
    Lam* lifted(Lam* lam);
    /// Where the additional parameters of @p lam go: before its return continuation.
    static size_t pos(Lam* lam) { return lam->num_vars() - (Pi::isa_returning(lam->type()) ? 1 : 0); }
    /// Calls the lifted version of @p lam with the rewritten @p args and what it takes in addition.
    const Def* call(Lam* lam, DefVec args);
    /// The address of the continuation @p k in the function at hand.
    const Def* address(const Def* k);
    ///@}

    const Target& target_;
    UseMap uses_;
    LamMap<DefVec> free_;                      ///< Each Lam to lift ↦ its collect().
    LamMap<std::shared_ptr<const Nest>> late_; ///< Each Lam to lift ↦ the Nest of the function around it.
    DefMap<LamSet> flows_;                     ///< A parameter ↦ the conts() of the arguments that it takes.
    LamMap<Lam*> lifted_;
    fe::Vector<std::pair<Lam*, Lam*>> deferred_; ///< Closed Lams whose stubs await their bodies.
    DefMap<const Def*> exits_; ///< A continuation of an enclosing function ↦ the parameter with its address.
    DefMap<const Def*> addrs_; ///< The address() of each other continuation in the function at hand.
};

} // namespace mim::plug::mach
