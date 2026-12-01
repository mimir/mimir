#pragma once

#include <mim/phase.h>
#include <mim/schedule.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Makes each continuation's `mem.M 0` chain total over the instructions of the Target, in a topological order.
/// Memory instructions are rethreaded onto the chain; all others are wrapped in `mach.sched`.
/// Scheduler::smart picks the continuation of an instruction; a closed one is rematerialized right before each use.
/// Every use of a memory token outside an instruction receives the end of the chain.
/// No type changes, so each Nest is rewritten in place.
class Schedule : public NestPhase<Nest::Place::Late, Lam>, private Rewriter {
public:
    Schedule(World& world, flags_t annex, const Target& target)
        : NestPhase(world, annex, true)
        , Rewriter(world)
        , target_(target) {}

    using NestPhase::world;

private:
    void visit(const Nest&) final;
    const Def* rewrite(const Def*) final;
    const Def* rewrite_imm_App(const App*) final;
    void thread(Lam*);
    /// Rewrites the body @p term of a continuation, which leaves the condition of a branch unscheduled.
    const Def* rewrite_term(const Def* term);
    /// Maps the instructions of @p lam onto the chain that starts at its `i`th Var.
    void chain(Lam* lam, size_t i);

    /// Places the instructions and memory tokens @p def depends on, stopping at mutables.
    /// @p curr is the continuation of the user of @p def.
    void place(Lam* curr, const Def* def);

    /// A condition is one too, except where a branch tests it (see Target::is_cond).
    bool is_insn(const Def* def) const {
        auto app = def->isa<App>();
        return app && (target_.is_insn(app) || target_.is_cond(app));
    }
    /// An instruction without a place of its own, such as a condition: a fresh copy goes right before each use.
    bool is_remat(const Def* def) const {
        auto app = def->isa<App>();
        return is_insn(def) && (Scheduler::is_remat(def) || target_.is_cond(app));
    }
    /// An instruction that sets the flags goes right before its first user in each continuation that uses it.
    bool sets_flags(const Def* def) const { return is_insn(def) && target_.cls(def) == Target::Flags; }

    const Target& target_;
    Scheduler* scheduler_ = nullptr;
    DefSet placed_;
    LamSet threaded_;
    LamMap<DefSet> visited_;
    LamMap<DefVec> insns_; ///< Per continuation in a topological order; a closed instruction once per use.
    LamMap<DefVec> mems_;
};

} // namespace mim::plug::mach
