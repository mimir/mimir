#pragma once

#include <utility>

#include <fe/bitset.h>

#include <mim/phase.h>
#include <mim/schedule.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Makes each continuation's `mem.M 0` chain total over the instructions of the Target, in a topological order.
/// Memory instructions are rethreaded onto the chain; all others are wrapped in `mach.sched`.
/// Scheduler::smart picks the continuation of an instruction; a closed one is rematerialized right before each use.
/// Every use of a memory token outside an instruction receives the end of the chain.
/// A Nest is scheduled in the old World; rewriting its Lams then builds the chain in the new one.
class Schedule : public RWPhase {
public:
    Schedule(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

private:
    void start() final;
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    const Def* rewrite_imm_App(const App*) final;
    const Def* rewrite_mut_Lam(Lam*) final;
    void finalize() final;

    /// Schedules @p nest into insns_ and mems_ before any of its Lams is rewritten.
    void plan(const Nest& nest);
    /// Loads a literal that Target::holds once for all its uses, in their common dominator outside of loops, if a use
    /// is in a loop or there are at least three; `mach.spilling` keeps it in a register only where one is spare.
    void hold(const Nest& nest);
    /// The literal that @p def loads by Target::load_lit or reads from the pool, if Target::holds it.
    const Def* held_lit(const Def* def) const;
    /// Returns the index of the `mem.M` Var of @p lam, or `num_vars()` if it has none.
    /// Rejects a body that cannot hold a chain.
    size_t mem_index(Lam* lam);
    /// The rewritten branch target or return continuation @p def.
    /// A bodyless Lam gets a block that jumps to it; `compile.eta_conv` did so for any other function.
    const Def* rewrite_cont(const Def* def);
    /// Rewrites the body @p term of a continuation, which leaves the condition of a branch unscheduled.
    const Def* rewrite_term(const Def* term);
    /// Maps the instructions of @p old_lam onto the chain that starts at the `i`th Var of @p new_lam.
    void chain(Lam* old_lam, Lam* new_lam, size_t i);
    /// The new version of the landing block @p old_k without a body, which takes a `mach.Env`.
    Lam* land(Lam* old_k);
    /// The rewritten argument of @p app, which takes the register of its held literal instead of a pool operand.
    const Def* args(const App* app);

    /// Places the instructions and memory tokens @p def depends on, stopping at mutables.
    /// @p curr is the continuation of the user of @p def.
    void place(Lam* curr, const Def* def);

    /// The operands of the terminator @p app of @p curr in the order to place them.
    /// Its arguments go by their Sethi–Ullman number, but one that is the next value of a parameter of the callee goes
    /// after the others that read that parameter, so that both need not live at once.
    DefVec terminator_ops(Lam* curr, const App* app);
    /// The set that records @p def once placed: a closed instruction is placed once, anything else per continuation.
    DefSet& home(Lam* curr, const Def* def) { return is_insn(def) && !sets_flags(def) ? placed_ : visited_[curr]; }
    /// Is @p def placed in @p curr already?
    bool placed(Lam* curr, const Def* def) { return !is_remat(def) && home(curr, def).contains(def); }
    /// Was the rematerialized @p def used in @p curr at most Target::remat_reuse() instructions ago?
    /// Then the use at hand shares its copy; records this use either way.
    bool recent(Lam* curr, const Def* def) {
        auto now        = insns_[curr].size();
        auto [i, fresh] = last_use_[curr].emplace(def, now);
        return !fresh && now - std::exchange(i->second, now) <= target_.remat_reuse();
    }
    /// The Sethi–Ullman number of @p def: how many registers placing it in @p curr needs at once.
    size_t need(Lam* curr, const Def* def, DefMap<size_t>& memo);
    /// The indices in @p vars of those that placing @p def in @p curr reads.
    fe::Bitset reads(Lam* curr, const Def* def, const DefMap<size_t>& vars, DefMap<fe::Bitset>& memo);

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
    bool sets_flags(const Def* def) const {
        return is_insn(def) && (target_.cls(def) == Target::Flags || Target::isa_flagged(def));
    }
    /// Wrap @p app, which yields @p res, into `flagged`?
    bool clobbers(const App* app, const Def* res) const {
        return target_.cls(res) != Target::Flags && target_.constraint(app).clobbers_flags;
    }
    /// The `k` of a `mach.cont` @p def that is a block of the function around it, as it is not closed.
    static Lam* isa_landing(const Def* def) {
        auto k = Axm::isa<cont>(def);
        return k && !k->arg()->is_closed() ? k->arg()->as_mut<Lam>() : nullptr;
    }
    /// The `f x` of @p flagged that the program computes in @p curr, where its flags are those of @p flagged.
    const App* fuse(Lam* curr, const App* flagged);

    const Target& target_;
    Scheduler* scheduler_ = nullptr;
    DefSet placed_;
    LamMap<size_t> mem_;                         ///< mem_index() of each planned Lam.
    fe::Vector<std::pair<Lam*, Lam*>> deferred_; ///< Closed Lams whose stubs await their bodies.
    LamMap<DefSet> visited_;
    LamMap<DefVec> insns_; ///< Per continuation in a topological order; a closed instruction once per use.
    LamMap<DefVec> mems_;
    LamMap<DefMap<size_t>> last_use_; ///< Where in insns_ a rematerialized instruction was used last.
    DefMap<const Def*> held_;         ///< An instruction that reads a held literal from the pool ↦ its load.
    DefMap<const App*> fused_;        ///< `f x` ↦ the `flagged f x` whose flags it leaves.
};

} // namespace mim::plug::mach
