#pragma once

#include <array>
#include <memory>

#include <fe/cast.h>
#include <fe/term.h>
#include <fe/worklist.h>

#include "mim/def.h"
#include "mim/nest.h"
#include "mim/rewrite.h"
#include "mim/tuple.h"
#include "mim/world.h"

namespace mim {

class Phase;
class PhaseMan;

using Phases = std::deque<std::unique_ptr<Phase>>;

/// A Phase performs one self-contained task over the whole World.
/// Phases are intended to run in a classical sequence, one after another.
/// @see @ref phases_phase
class Phase : public fe::RuntimeCast {
public:
    /// @name Construction & Destruction
    ///@{
    Phase(World& world, std::string name)
        : world_(world)
        , name_(std::move(name)) {}
    Phase(World& world, flags_t annex);

    virtual ~Phase() = default;

    virtual std::unique_ptr<Phase> recreate(); ///< Creates a new instance; needed by a fixed-point PhaseMan.
    virtual void apply(const App*) {}          ///< Invoked if your Phase has additional args.
    virtual void release() {}                  ///< Frees what only start() needs; PhaseMan invokes it after run().

    /// Creates the Phase of the stage @p def; `nullptr` means *elide*.
    static std::unique_ptr<Phase> create(const Def* def);

    template<class A, class P>
    static void hook(Flags2Phases& phases) {
        fe::assert_emplace(phases, Annex::base<A>(), [](World& w, const App* app) {
            std::unique_ptr<Phase> phase = std::make_unique<P>(w, Annex::base<A>());
            if (app) phase->apply(app);
            return phase;
        });
    }
    ///@}

    /// @name Getters
    ///@{
    World& world() { return world_; }
    Driver& driver() { return world().driver(); }
    const fe::Log& log() const { return world_.log(); }
    std::string_view name() const { return name_; }
    flags_t annex() const { return annex_; }

    /// Command-line arguments passed to this Phase's plugin via `-X <plugin>:<arg>`.
    /// Derived from Phase::annex; yields an empty fe::Vector for name-constructed Phase%s.
    fe::View<std::string> args();
    ///@}

    /// @name Fixed-Point Handling
    ///@{
    bool todo() const { return todo_; }

    /// Signals that another round of fixed-point iteration is required, either
    /// as part of
    /// - a pipeline managed by PhaseMan, or
    /// - the optional pre-analysis of an RWPhase.
    ///
    /// Calling `invalidate(todo)` bitwise-ORs @p todo into the internal `todo_` flag.
    void invalidate(bool todo = true) { todo_ |= todo; }
    ///@}

    /// @name run
    ///@{
    virtual void run();       ///< Entry point and generates some debug output; invokes Phase::start.
    virtual void start() = 0; ///< Actual entry.

    /// Runs a single Phase.
    template<class P, class... Args>
    static void run(Args&&... args) {
        P p(std::forward<Args>(args)...);
        p.run();
    }

    /// Adds @p n to the custom fe::Profiler counter @p key of the current run; no-op unless profiling is enabled.
    void profile_count(std::string_view key, uint64_t n = 1);
    ///@}

private:
    World& world_;
    flags_t annex_ = 0;

protected:
    std::string name_;
    bool todo_ = false;
};

/// Traverses the current World using Rewriter infrastructure while staying in the same world.
///
/// It recursively rewrites all World::externals() but treats World::Annexes::opaque() annexes as opaque.
///
/// Analysis provides a reusable lattice() mapping old Def%s to abstract values, represented as ordinary MimIR Def%s.
///
/// Fixed-point iteration is *sparse* by default:
/// whenever a lattice write changes observable information, the mutable currently being drained is recorded as *dirty*.
/// The next round then re-drains only those dirty mutables - plus everything reachable from them - instead of walking
/// the whole World. At the start of such a round, the accumulated lattice() is replayed into the rewriter map, so a
/// dirty mutable's body sees the substitutions its (non-revisited) producers installed in earlier rounds. Since dirt
/// tracks *writers* - not readers - a sparse round may miss affected mutables; hence, once sparse rounds quiesce, one
/// final **full** round certifies the fixed point.
/// That replay only *prunes* the walk; what the lattice means is applied by rewrite() through repr(), in every kind of
/// round alike - see repr() for why an analysis whose values are expressions needs that.
/// @note You can override
/// - Rewriter::rewrite(),
/// - Rewriter::rewrite_imm(),
/// - Rewriter::rewrite_mut(), etc.
/// @see @ref phases_analysis
/// @see @ref ssa-without-dominance for how an Analysis substitutes Def::nests for the classical SSA dominance check.
class Analysis : public Phase, public Rewriter {
public:
    /// @name Construction & Destruction
    ///@{
    /// @p id is a Phase::name or a Phase::annex.
    Analysis(World& world, auto id)
        : Phase(world, std::move(id))
        , Rewriter(world) {}

    /// Clears the rewriter map and resets Phase::todo() for the next fixed-point iteration.
    /// lattice() is **preserved** across iterations so that abstract values accumulated in earlier
    /// rounds remain available - this is what makes fixed-point convergence possible.
    /// The dirty set survives as well; start() consumes it to decide whether the round can be sparse.
    /// @see RWPhase
    virtual void reset();
    ///@}

    /// @name Getters
    ///@{
    using Phase::world; ///< Disambiguates the Phase/Rewriter double base; for an Analysis both denote the same World.
    ///@}

    /// @name Sparse Fixed-Point Iteration
    ///@{
    void make_dense() { dense_ = true; } ///< Forces whole-World rounds unconditionally.
    /// Bumped on every observable lattice change; snapshot it around a code region to detect changes.
    size_t version() const { return version_; }
    /// The Lam%s find_unknowns() found so far.
    const LamSet& unknowns() const { return unknowns_; }
    ///@}

    /// @name lattice
    /// Conventions: *absent* = ⊥ (nothing known); `def ↦ def` = ⊤ (keep as is).
    /// Subclasses may store their own sentinels in between as ordinary Def%s (e.g. SEO's GVN-bundle Proxy%s).
    ///@{
    const auto& lattice() const { return lattice_; } ///< The whole map; used e.g. to diff two fixed-point runs.

    /// @returns the abstract value recorded for @p def, or `nullptr` if unknown.
    const Def* lattice(const Def* def) const {
        if (auto abstr = fe::lookup(lattice_, def)) return abstr;
        return is_singleton(def) ? def : nullptr;
    }

    /// The representative of @p def: follows `def ↦ lattice(def)` to the end of its chain.
    ///
    /// The lattice records *expressions*, so one and the same abstract value can be spelled at several depths
    /// of a chain (a var, and the value it was propagated to).
    /// repr() collapses those spellings to one def, so that comparing two of them answers whether they mean the same
    /// value - not whether they were derived by the same route. This is union-find's *find* without the path
    /// compression: the chain is what the lattice means, and its links keep changing between rounds - see
    /// Analysis::lattice_force.
    const Def* repr(const Def* def) const {
        assert(!is_cyclic(def) && "lattice chain must not loop");
        for (auto next = follow(def); next != def; def = next, next = follow(def)) {}
        return def;
    }

    /// @returns whether @p def is pinned to ⊤ (`def ↦ def`).
    bool is_top(const Def* def) const { return fe::lookup(lattice_, def) == def; }
    ///@}

protected:
    /// @name lattice
    ///@{

    /// The sole inhabitant of a singleton type is ⊤ and shared by all binders of that type, so it is never recorded.
    static bool is_singleton(const Def* def) { return def->world().inhabitant(def->type()) == def; }

    /// **Non-monotone** write of `concr ↦ abstr` into lattice() and map().
    /// This is the escape hatch for analyses that must overwrite an earlier round's value (descending from ⊤ is fine).
    /// invalidate()s iff the stored value changed; an *absent* entry counts as changed - even for ⊤ -
    /// since a non-monotone lattice's consumers may well distinguish ⊥ from ⊤.
    /// Every change also touch()es curr_mut() - the seed set of the next sparse round.
    /// @returns `true` iff this changed the entry - i.e. iff it invalidate()d.
    bool lattice_force(const Def* concr, const Def* abstr) { return write(concr, abstr, true); }

    /// **Non-monotone** removal of @p concr from lattice(), so no later sparse round replays it.
    /// Like lattice_force, a removal invalidate()s and touch()es curr_mut().
    /// @returns `true` iff @p concr had an entry.
    bool lattice_erase(const Def* concr) {
        if (!lattice_.erase(concr)) return false;
        return touch(), true;
    }

    /// Forgets all of lattice(), so that the next round starts from scratch as a full one.
    /// Call it from reset() - i.e. between two rounds.
    void restart() {
        lattice_.clear();
        dirty_.clear();
        nonlocal_ = true;
    }

    /// Writes `concr ↦ abstr` into lattice() and map().
    /// invalidate()s - and thereby triggers another fixed-point round - iff this changes observable information:
    /// an existing entry was overwritten, or a fresh fact other than ⊤ was inserted.
    /// Freshly inserting ⊤ (`concr ↦ concr`) stays silent, as it is indistinguishable from *absent* for consumers.
    /// Every change also touch()es curr_mut() - the seed set of the next sparse round.
    /// @returns `true` iff this changed observable information - i.e. iff it invalidate()d.
    bool lattice(const Def* concr, const Def* abstr) { return write(concr, abstr, false); }

    /// Monotonically forces @p def to ⊤ (keep as is).
    /// @returns `true` iff this changed observable information - i.e. iff it invalidate()d.
    bool pin(const Def* def) { return lattice(def, def); }
    /// pin()s all tvars of @p lam and returns them.
    DefVec pin_tvars(Lam* lam);

    /// Additionally schedules @p mut for the next sparse round.
    /// Use this when a lattice change must re-visit *other* mutables than curr_mut() -
    /// e.g. all call sites of a Lam whose var's abstract value changed.
    void taint(Def* mut) { dirty_.emplace(mut); }

    /// Observable analysis information changed: records curr_mut() as *dirty* - the seed set of the next sparse
    /// round - and invalidate()s. Outside of any mutable (e.g. in finalize()) the change cannot be
    /// attributed to a mutable; then the next round falls back to a full one.
    /// The lattice writes above do this for you; call it directly when a subclass keeps facts of its own.
    void touch() {
        ++version_;
        if (auto mut = curr_mut())
            dirty_.emplace(mut);
        else
            nonlocal_ = true;
        invalidate();
    }
    ///@}

    /// @name Rewrite
    ///@{
    void start() override;
    virtual void prepare() {} ///< Run **before** the main analysis.
    /// Run **after** the main analysis - only in **full** rounds, so it always sees the complete abstract World.
    virtual void finalize() {}
    virtual void rewrite_external(Def*);
    const Def* lookup(const Def*) override;
    const Def* rewrite_imm_Proxy(const Proxy* proxy) override { return proxy; } ///< By default: ignore Proxy%s.

    /// Rewrites @p def and then maps the result to its repr().
    ///
    /// This is how the lattice is applied: at the *point of use*, and only after the structural rewrite - so an
    /// Analysis's hooks always see the program itself. Pre-installing the substitutions into map() instead
    /// would skip those hooks, and only a sparse round would do so - putting the two kinds of round in
    /// different regimes, where they spell one and the same abstract value differently.
    const Def* rewrite(const Def*) override;

    /// Schedules @p mut for a breadth-first visit of its dependencies and records `mut -> mut`.
    /// Mutables are enqueued instead of recursed into; Analysis::drain then walks them in BFS order.
    /// The `mut -> mut` entry doubles as the per-round "already scheduled" marker (Rewriter::scopes_ are
    /// cleared by reset()), so each mutable's deps are visited at most once per fixed-point round.
    /// Then dispatches to the rewrite_mut_* hook, which merely observes @p mut.
    const Def* rewrite_mut(Def*) final;

#define CODE_MUT(N) \
    const Def* rewrite_mut_##N(N* mut) override { return mut; }
    MIM_MUT_NODE(CODE_MUT)
#undef CODE_MUT
    virtual void leave() {} ///< Called after curr_mut() has been completely dealt with.
    ///@}

    /// @name Known Calls
    ///@{
    /// known_edge() of @p app if its abstract callee is a rewritable Lam; rewrites @p app as usual otherwise.
    const Def* rewrite_known(const App* app);
    /// The known call @p site of @p lam with @p abstr_targs (one per tvar): join_args() them and return the call.
    /// A dependent signature pins all vars to ⊤ instead.
    const Def* known_edge(const App* site, Lam* lam, DefVec abstr_targs);
    /// Joins @p abstr_targs of the call @p site into the vars of the non-dependent @p lam and returns their abstract
    /// values. It may canonicalize @p abstr_targs, which known_edge() then records the call with. By default, it pins
    /// all vars to ⊤.
    virtual DefVec join_args(const App* site, Lam* lam, DefVec& abstr_targs);
    /// An App that merely records "@p callee applied to these abstract args"; never emitted code.
    const Def* abstract_app(const Def* callee, const Def* arg);
    ///@}

    /// @name Unknown Lams
    /// A Lam is *unknown* if it occurs other than as the callee of an App, and *known* otherwise.
    /// An escaping Lam is unknown, but an unknown Lam need not escape.
    ///@{
    /// Walks the abstract World from its externals and calls unknown() for every unknown Lam.
    /// It skips ground Def%s, so a Proxy that reach() cares for must come from proxy().
    void find_unknowns();
    /// The known Lam that @p app calls and the args it passes to its tvars, `nullptr` for one it does not pass.
    virtual std::pair<Lam*, DefVec> known_call(const App* app);
    /// Does the walk need the @p i-th arg of a known call of @p lam?
    virtual bool needs_targ(Lam*, size_t) { return true; }
    /// @p lam is unknown; by default, records it in unknowns() and pins its var and tvars to ⊤.
    virtual void unknown(Lam* lam);
    /// The walk reached @p proxy, whose deps it never walks.
    virtual void reach(const Proxy*) {}
    /// A sentinel of this analysis that tracks the Var%s in @p ops, so find_unknowns() does not skip it.
    const Proxy* proxy(const Def* type, Defs ops, u32 tag) { return world().proxy(type, ops, tag, true); }
    ///@}

private:
    bool write(const Def* concr, const Def* abstr, bool force);
    void find_unknowns(DefSet& visited, const Def* def);

    /// The next def on @p def's chain, or @p def itself if it ends it (⊥ or ⊤).
    const Def* follow(const Def* def) const {
        auto next = fe::lookup(lattice_, def);
        return next ? next : def;
    }

    bool is_cyclic(const Def* def) const;

    /// Walks all enqueued mutables' dependencies - in BFS order - under each mutable's curr_mut() scope.
    void drain();

    Def2Def lattice_;
    LamSet unknowns_;
    fe::VectorQueue<Def*> worklist_;
    MutSet dirty_;               ///< Muts whose drain changed the lattice this round; seeds the next sparse round.
    size_t version_     = 0;     ///< @see version()
    bool nonlocal_      = false; ///< The lattice changed outside of any mut; the next round must be a full one.
    bool dense_         = false; ///< @see make_dense()
    size_t num_drained_ = 0;     ///< muts drained this round; flushed into the fe::Profiler
};

/// Rebuilds old_world() into new_world() and then swaps them.
///
/// It is a Phase *and* a Rewriter that runs its Analysis - if any - to a fixed point.
/// Then, it rewrites all old World::externals() between prepare() and finalize().
/// An World::Annexes::opaque() annex is not rewritten but resolved to the annex of the same flags in new_world().
///
/// If an associated Analysis is provided, the rewrite can query its abstract results through lattice().
///
/// @note You can override
/// - Rewriter::rewrite(),
/// - Rewriter::rewrite_imm(),
/// - Rewriter::rewrite_mut(), etc.
/// @see @ref phases_rwphase
class RWPhase : public Phase, public Rewriter {
public:
    /// @name Construction
    ///@{
    /// @p id is a Phase::name or a Phase::annex.
    RWPhase(World& world, auto id, Analysis* analysis = nullptr)
        : RWPhase(world, std::move(id), analysis, world.inherit()) {}

    void release() final { new_world_.reset(); } ///< After start(), this is the World as it was before.
    ///@}

    /// @name Analysis
    ///@{
    /// Returns the abstract value computed by the associated Analysis for the given old-world Def, or `nullptr` if no
    /// value is available.
    const Def* lattice(const Def* old_def) const { return analysis_ ? analysis_->lattice(old_def) : nullptr; }

    /// Returns lattice(@p old_def) if it differs from @p old_def (i.e. we learned something), otherwise `nullptr`.
    const Def* abstracted(const Def* old_def) const {
        auto l = lattice(old_def);
        return l && l != old_def ? l : nullptr;
    }

    bool is_top(const Def* old_def) const { return analysis_->is_top(old_def); }
    ///@}

    /// @name Rewrite
    ///@{
    virtual void rewrite_external(Def*);
    const Def* lookup(const Def*) override;
    /// Like RWPhase::lookup, but a scope hides the mappings further out for everything that depends on its old Var%s.
    const Def* lookup_shadowed(const Def*);
    /// Does this phase rewrite the type of the World::Annexes::opaque() Axm @p axm?
    /// Then @p axm is rebuilt under the same flags with its rewritten type, not resolved to the new_world() annex.
    virtual bool retype([[maybe_unused]] const Axm* axm) { return false; }
    /// Does @p def reach a Def that satisfies @p pred?
    static bool mentions(const Def* def, auto pred) { return mentions(std::views::single(def), pred); }
    /// Does one of the @p defs?
    static bool mentions(std::ranges::range auto&& defs, auto pred) {
        auto queue = fe::BFSWorklist<DefSet>();
        queue.push(defs);
        while (!queue.empty()) {
            auto d = queue.pop();
            if (pred(d)) return true;
            queue.push(d->deps());
        }
        return false;
    }

    /// Visits every Def that the externals of old_world() reach through Def::deps once, breadth-first.
    void visit_old(std::invocable<const Def*> auto f) {
        mentions(old_world().externals().muts(), [&](const Def* def) { return f(def), false; });
    }
    ///@}

    /// @name World
    /// * Phase::world is the **old** one.
    /// * Rewriter::world is the **new** one.
    /// * RWPhase::world is deleted to not confuse this.
    ///@{
    using Phase::world;
    using Rewriter::world;
    World& world() = delete;                         ///< Hides both and forbids direct access.
    World& old_world() { return Phase::world(); }    ///< Get **old** Def%s from here.
    World& new_world() { return Rewriter::world(); } ///< Create **new** Def%s into this.
    ///@}

protected:
    void start() override;

    /// @name Coercion
    /// Every checking position - an App's argument, a Tuple's ops, a Lam's body - coerce()s its value.
    /// This reconciles a representation the phase changed with one it did not, e.g. an Axm's signature.
    ///@{
    const Def* rewrite_imm_App(const App*) override;
    const Def* rewrite_imm_Tuple(const Tuple*) override;
    const Def* rewrite_stub(Def*, Def*, fe::View<size_t> new2old = {}) override;
    /// The rewritten filter and body of @p old_lam for its stub @p new_lam, before the body is coerce()d.
    /// A stub of another signature is set with `new_lam->set(rewrite_filter_body(old_lam, new_lam))`.
    virtual std::array<const Def*, 2> rewrite_filter_body(Lam* old_lam, Lam* /*new_lam*/) {
        auto filter = rewrite(old_lam->filter());
        auto body   = rewrite(old_lam->body());
        return {filter, body};
    }

    /// Converts the *new* @p new_val into a value of the *new* @p new_type, where a checking position demands it.
    /// Both are matched leaf by leaf: tuples are exploded and reassembled, Pi%s are η-wrapped, and
    /// information-free components are dropped or filled in with their sole inhabitant.
    const Def* coerce(const Def* new_type, const Def* new_val);
    /// Does coerce() explode and reassemble values of @p type?
    static bool splittable(const Def* type) {
        return (type->isa<Sigma>() || type->isa_imm<Arr>()) && type->num_tprojs() != 1;
    }
    /// Converts the *new* leaf @p new_val into the *new* @p new_type, whose representation this phase changed.
    /// @returns `nullptr` if this phase has no such conversion.
    virtual const Def* coerce_leaf([[maybe_unused]] const Def* new_type, [[maybe_unused]] const Def* new_val) {
        return nullptr;
    }
    ///@}

    /// Run once **after** the Analysis reached its fixed point but still **before** the rewrite.
    /// This is where you gather from old_world() what your hooks need.
    virtual void prepare() {}
    /// Run **after** all roots have been walked but still **before** the two worlds are swapped.
    /// This is where you drain a worklist of rewrites your hooks deferred (see e.g. clos::HoistUp).
    virtual void finalize() {}

private:
    void analyze(); ///< Runs the Analysis to a fixed point.

    RWPhase(World& world, auto id, Analysis* analysis, std::unique_ptr<World>&& new_world)
        : Phase(world, std::move(id))
        , Rewriter(*new_world)
        , analysis_(analysis)
        , new_world_(std::move(new_world)) {}

    /// The new_world() counterpart of the World::Annexes::opaque() @p old_def, unless this phase retype()s it.
    /// @returns `nullptr` if there is none.
    const Def* lookup_opaque(const Def* old_def);

    /// η-wraps @p val into a Lam of @p type, coerce()ing its Var to @p val%'s domain and its result to the codomain.
    /// @returns `nullptr` unless both @p val%'s type and @p type are Pi%s.
    const Def* eta_coerce(const Def* type, const Def* val);
    /// Builds a value of @p type from the top of the stack @p todo.
    /// Greedy matching is sound as assignable types share their leaves.
    const Def* reshape(DefVec& todo, const Def* type);

    DefMap<Def2Def> etas_; ///< type ↦ val ↦ eta_coerce(type, val)

    Analysis* analysis_;
    std::unique_ptr<World> new_world_; ///< Owns Rewriter::world.
};

/// An RWPhase that searches for a pattern and replaces it.
/// Implement the replace() hook - or use the MIM_REPL macro for an inline definition.
class Repl : public RWPhase {
public:
    using RWPhase::RWPhase;

    /// replace() inspects and builds Def%s of the **old** world; the RWPhase machinery carries the result over.
    World& world() { return old_world(); }

    /// @returns the replacement or `nullptr` if the pattern does not match.
    virtual const Def* replace(const Def* def) = 0;

private:
    const Def* rewrite(const Def* def) final {
        while (auto subst = replace(def))
            def = subst;

        return Rewriter::rewrite(def);
    }
};

#define MIM_CONCAT_INNER(a, b) a##b
#define MIM_CONCAT(a, b)       MIM_CONCAT_INNER(a, b)

#define MIM_REPL(__phases, __annex, ...) MIM_REPL_IMPL(__phases, __annex, __LINE__, __VA_ARGS__)

// clang-format off
#define MIM_REPL_IMPL(__phases, __annex, __id, ...)                         \
    struct MIM_CONCAT(Repl_, __id) : ::mim::Repl {                          \
        using Repl::Repl;                                                   \
                                                                            \
        const ::mim::Def* replace(const ::mim::Def* def) final __VA_ARGS__  \
    };                                                                      \
    ::mim::Phase::hook<__annex, MIM_CONCAT(Repl_, __id)>(__phases)
// clang-format on

/// Removes unreachable and dead code by rebuilding the whole World into a new one and `swap`ping them afterwards.
/// @see @ref phases_rwphase
class Cleanup : public RWPhase {
public:
    using RWPhase::RWPhase;
};

/// An RWPhase that gives some Lam%s a new signature and adapts their calls.
///
/// Such a Lam has exactly one *version* in new_world().
/// If it were also rebuilt as is, both would share the memoized Def%s of its body, which mention the Var of only one.
/// So its calls, any other mention, its Var, and a callee that only folds to it in new_world() all lead to its version.
/// A Lam among Analysis::unknowns() must keep its signature, since not all of its calls are known.
class SigPhase : public RWPhase {
public:
    using RWPhase::RWPhase;

protected:
    /// Does @p old_lam get a new signature?
    virtual bool has_version(Lam* old_lam) = 0;
    /// Fills a stub() for @p old_lam; invoked once by version().
    virtual Lam* build_lam(Lam* old_lam) = 0;
    /// The new args for the call @p old_app of @p old_lam with @p old_targs, one per tvar.
    virtual DefVec build_args(const App* old_app, Lam* old_lam, Defs old_targs) = 0;
    /// The new spelling of @p old_lam%'s Var, even if build_lam() did not map() it yet.
    virtual const Def* var_of(Lam* old_lam) = 0;

    /// The version of @p old_lam, which it builds on first use.
    Lam* version(Lam* old_lam);
    /// Creates the still empty version of @p old_lam with the domain @p new_doms.
    Lam* stub(Lam* old_lam, Defs new_doms);
    /// Calls the version of @p old_lam in place of @p old_app.
    const Def* call(const App* old_app, Lam* old_lam, Defs old_targs);

    const Def* rewrite_imm_App(const App*) override;
    const Def* rewrite_imm_Var(const Var*) final;
    const Def* rewrite_mut_Lam(Lam*) final;

private:
    LamBiMap old2new_;
};

/// A SigPhase that drops params.
class DropParams : public SigPhase {
public:
    using SigPhase::SigPhase;

protected:
    /// The tvars that @p old_lam keeps; a Sieve that keeps *all* of them means: leave @p old_lam alone.
    virtual Sieve keep(Lam* old_lam) = 0;
    /// The *new* value of the @p i%-th tvar of @p old_lam, which keep() drops.
    virtual const Def* dropped(Lam* old_lam, size_t i) = 0;

private:
    bool has_version(Lam* old_lam) final { return !sieve(old_lam).all(); }
    Lam* build_lam(Lam*) final;
    DefVec build_args(const App*, Lam*, Defs) final;
    const Def* var_of(Lam*) final;

    const Sieve& sieve(Lam*); ///< Memoizes keep().

    GIDNodeMap<Lam*, Sieve> lam2sieve_; // a Sieve& outlives nested rewrites
};

/// Organizes several Phase%s into a pipeline.
/// If fixed_point() is `true`, rerun the whole pipeline until all Phase::todo()%s flags remain `false`.
/// @see @ref phases_phase_man
class PhaseMan : public Phase {
public:
    /// @name Construction
    ///@{
    PhaseMan(World& world, flags_t annex)
        : Phase(world, annex) {}

    std::unique_ptr<Phase> recreate() final;
    void apply(bool, Phases&&);
    void apply(const App*) final;
    ///@}

    /// @name Getters
    ///@{
    bool fixed_point() const { return fixed_point_; }
    auto& phases() { return phases_; }
    ///@}

private:
    void start() final;

    Phases phases_;
    bool fixed_point_;
};

/// Transitively visits all *reachable*, [*closed*](@ref Def::is_closed) mutables in the World.
/// * Select with `elide_empty` whether you want to visit trivial mutables without body.
/// * If you are only interested in specific mutables, you can pass this to @p M.
/// @see @ref phases_closed_mut_phase
template<class M = Def>
class ClosedMutPhase : public Phase {
public:
    /// @p id is a Phase::name or a Phase::annex.
    ClosedMutPhase(World& world, auto id, bool elide_empty)
        : Phase(world, std::move(id))
        , elide_empty_(elide_empty) {}

protected:
    void start() override {
        world().template for_each<M>(elide_empty_, [this](M* mut) { root_ = mut, visit(mut); });
    }
    virtual void visit(M*) = 0;
    M* root() const { return root_; }

private:
    const bool elide_empty_;
    M* root_;
};

/// Like ClosedMutPhase but computes a Nest with placement @p P for each NestPhase::visit.
/// @see @ref phases_nest_phase
template<Nest::Place P, class M = Def>
class NestPhase : public ClosedMutPhase<M> {
public:
    using ClosedMutPhase<M>::ClosedMutPhase;

    virtual void visit(const Nest&) = 0;

private:
    void visit(M* mut) final { visit(Nest(mut, P)); }
};

} // namespace mim
