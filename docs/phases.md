# Phases {#phases}

[TOC]

At a high level, a phase is a self-contained compiler transformation or analysis step.
Phases are intended to do one thing at a time and compose in a straightforward sequence.
See also the [Rewriting Guide](@ref rewriting), since several phase families are built directly on top of [`Rewriter`](@ref mim::Rewriter).

## Overview {#phases_overview}

### Choosing a Base Class

- [`Phase`](@ref mim::Phase) is the minimal base class for a custom one-off action.
- [`Analysis`](@ref mim::Analysis) is a graph-aware traversal that computes facts on the current world to a fixed point and records them in its [`lattice()`](@ref mim::Analysis::lattice).
- [`RWPhase`](@ref mim::RWPhase) rebuilds the current world into a transformed new one, optionally reading the facts of an [associated `Analysis`](@ref phases_pre_analysis) through [`RWPhase::lattice()`](@ref mim::RWPhase::lattice).
  It [coerces](@ref phases_coercion) reshaped values wherever they meet a fixed shape.
- [`SigPhase`](@ref mim::SigPhase) is an [`RWPhase`](@ref mim::RWPhase) that [changes the signatures](@ref phases_sig_phase) of `Lam`s and adapts their calls; [`DropParams`](@ref mim::DropParams) covers the case that only drops parameters.
- [`PhaseMan`](@ref mim::PhaseMan) sequences phases, optionally to a fixed point.
- [`ClosedMutPhase`](@ref mim::ClosedMutPhase) visits all reachable closed mutables, and [`NestPhase`](@ref mim::NestPhase) additionally computes a [`Nest`](@ref mim::Nest) for each.

### Hooks at a Glance {#phases_hooks}

[`Analysis`](@ref mim::Analysis) and [`RWPhase`](@ref mim::RWPhase) are [`Rewriter`](@ref mim::Rewriter)s with many virtual methods, but a phase usually overrides only two or three of them.
The graphs show who calls whom; blue boxes are hooks to override, white ones are helpers to call, and gray ones are internals.
The sections below explain each piece.

@dot
digraph rwphase {
rankdir=LR;
node [shape=box, fontname="Helvetica", fontsize=10, style=filled, fillcolor="#dbeafe"];
edge [color="#555555"];

    run [label="run()", fillcolor="#e5e7eb", URL="\ref mim::Phase::run"];
    start [label="start()", fillcolor="#e5e7eb", URL="\ref mim::RWPhase::start"];
    prepare [label="prepare()", URL="\ref mim::RWPhase::prepare"];
    ext [label="rewrite_external()", URL="\ref mim::RWPhase::rewrite_external"];
    finalize [label="finalize()", URL="\ref mim::RWPhase::finalize"];
    rewrite [label="rewrite()", URL="\ref mim::Rewriter::rewrite"];
    lookup [label="lookup()", URL="\ref mim::RWPhase::lookup"];
    retype [label="retype()", URL="\ref mim::RWPhase::retype"];
    imm [label="rewrite_imm()", URL="\ref mim::Rewriter::rewrite_imm"];
    immN [label="rewrite_imm_App()\nrewrite_imm_Tuple()\nrewrite_imm_*()"];
    mut [label="rewrite_mut()", URL="\ref mim::Rewriter::rewrite_mut"];
    mutN [label="rewrite_mut_Lam()\nrewrite_mut_*()"];
    stub [label="rewrite_stub()", URL="\ref mim::RWPhase::rewrite_stub"];
    ops [label="rewrite_filter_body()", URL="\ref mim::RWPhase::rewrite_filter_body"];
    coerce [label="coerce()", fillcolor="white", URL="\ref mim::RWPhase::coerce"];
    leaf [label="coerce_leaf()", URL="\ref mim::RWPhase::coerce_leaf"];
    lift [label="DS2CPS::lift()", fillcolor="white", URL="\ref mim::DS2CPS::lift"];
    analysis [label="Analysis::run()\n(see below)", fillcolor="#e5e7eb"];

    run -> start;
    start -> analysis;
    start -> prepare;
    start -> ext -> rewrite;
    start -> finalize;
    rewrite -> lookup -> retype;
    rewrite -> imm -> immN;
    rewrite -> mut -> mutN -> stub -> ops;
    mutN -> ops;
    stub -> coerce;
    immN -> coerce -> leaf;
    immN -> lift [style=dashed];

}
@enddot

@dot
digraph analysis {
rankdir=LR;
node [shape=box, fontname="Helvetica", fontsize=10, style=filled, fillcolor="#dbeafe"];
edge [color="#555555"];

    run [label="run()", fillcolor="#e5e7eb", URL="\ref mim::Phase::run"];
    start [label="start()", fillcolor="#e5e7eb", URL="\ref mim::Analysis::start"];
    reset [label="reset()", URL="\ref mim::Analysis::reset"];
    prepare [label="prepare()", URL="\ref mim::Analysis::prepare"];
    ext [label="rewrite_external()", URL="\ref mim::Analysis::rewrite_external"];
    drain [label="drain()", fillcolor="#e5e7eb"];
    leave [label="leave()", URL="\ref mim::Analysis::leave"];
    finalize [label="finalize()", URL="\ref mim::Analysis::finalize"];
    rewrite [label="rewrite()", URL="\ref mim::Analysis::rewrite"];
    mut [label="rewrite_mut()\nschedules", fillcolor="#e5e7eb", URL="\ref mim::Analysis::rewrite_mut"];
    mutN [label="rewrite_mut_*()\nobserves"];
    immN [label="rewrite_imm_App()\nrewrite_imm_*()"];
    known [label="rewrite_known()", fillcolor="white", URL="\ref mim::Analysis::rewrite_known"];
    edge_ [label="known_edge()", fillcolor="white", URL="\ref mim::Analysis::known_edge"];
    join [label="join_args()", URL="\ref mim::Analysis::join_args"];
    aapp [label="abstract_app()", fillcolor="white", URL="\ref mim::Analysis::abstract_app"];
    lattice [label="lattice() / pin()\ntaint()", fillcolor="white", URL="\ref mim::Analysis::lattice"];
    unknowns [label="find_unknowns()", fillcolor="white", URL="\ref mim::Analysis::find_unknowns"];
    hooks [label="known_call()\nneeds_targ()\nunknown()\nreach()"];
    rwphase [label="RWPhase::start()", fillcolor="#e5e7eb", URL="\ref mim::RWPhase::start"];

    rwphase -> reset;
    rwphase -> run -> start;
    start -> prepare;
    start -> ext -> rewrite;
    start -> drain -> rewrite;
    drain -> leave;
    start -> finalize -> unknowns -> hooks;
    rewrite -> mut -> mutN;
    rewrite -> immN -> known -> edge_ -> join;
    edge_ -> aapp;
    join -> lattice;

}
@enddot

| Class                                | Override to                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      | Call to                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| :----------------------------------- | :----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | :-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| [`Phase`](@ref mim::Phase)           | do anything: [`start()`](@ref mim::Phase::start)<br>take [`Phase`](@ref mim::Phase) arguments: [`apply()`](@ref mim::Phase::apply)                                                                                                                                                                                                                                                                                                                                                               | request another round: [`invalidate()`](@ref mim::Phase::invalidate)                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| [`Rewriter`](@ref mim::Rewriter)     | rewrite a node: `rewrite_imm_*()` / `rewrite_mut_*()`<br>intercept every Def: [`rewrite()`](@ref mim::Rewriter::rewrite)                                                                                                                                                                                                                                                                                                                                                                         | substitute: [`map()`](@ref mim::Rewriter::map)<br>scope substitutions to Vars: [`scoped()`](@ref mim::Rewriter::scoped), [`bind_old()`](@ref mim::Rewriter::bind_old) / [`bind_new()`](@ref mim::Rewriter::bind_new) ([Scopes](@ref rewriter_scopes))<br>rewrite one Def differently by position: a [nested Rewriter](@ref rewriter_nested)<br>track the current mutable: [`enter()`](@ref mim::Rewriter::enter) / [`curr_mut()`](@ref mim::Rewriter::curr_mut)<br>finish a hand-filled stub: [`seal()`](@ref mim::Rewriter::seal)<br>drop or reorder a mutable's ops: [`rewrite_stub(old, new, new2old)`](@ref rewriter_reshaping)                                               |
| [`Analysis`](@ref mim::Analysis)     | join at a known call: [`join_args()`](@ref mim::Analysis::join_args)<br>per-round setup: [`prepare()`](@ref mim::Analysis::prepare)<br>post-pass in full rounds: [`finalize()`](@ref mim::Analysis::finalize)<br>after a mutable's body: [`leave()`](@ref mim::Analysis::leave)<br>walk for unknown Lams: [`known_call()`](@ref mim::Analysis::known_call), [`needs_targ()`](@ref mim::Analysis::needs_targ), [`unknown()`](@ref mim::Analysis::unknown), [`reach()`](@ref mim::Analysis::reach) | record facts: [`lattice()`](@ref mim::Analysis::lattice), [`pin()`](@ref mim::Analysis::pin), [`lattice_force()`](@ref mim::Analysis::lattice_force), [`lattice_erase()`](@ref mim::Analysis::lattice_erase)<br>revisit other mutables: [`taint()`](@ref mim::Analysis::taint), [`touch()`](@ref mim::Analysis::touch)<br>known calls: [`rewrite_known()`](@ref mim::Analysis::rewrite_known), [`known_edge()`](@ref mim::Analysis::known_edge), [`abstract_app()`](@ref mim::Analysis::abstract_app)<br>unknown Lams: [`find_unknowns()`](@ref mim::Analysis::find_unknowns), [`unknowns()`](@ref mim::Analysis::unknowns)<br>a sentinel: [`proxy()`](@ref mim::Analysis::proxy) |
| [`RWPhase`](@ref mim::RWPhase)       | gather facts once: [`prepare()`](@ref mim::RWPhase::prepare)<br>post-process a Lam's filter or body: [`rewrite_filter_body()`](@ref mim::RWPhase::rewrite_filter_body)<br>convert a reshaped leaf: [`coerce_leaf()`](@ref mim::RWPhase::coerce_leaf)<br>rebuild an opaque Axm: [`retype()`](@ref mim::RWPhase::retype)<br>exempt the externals: [`rewrite_external()`](@ref mim::RWPhase::rewrite_external)<br>drain deferred work: [`finalize()`](@ref mim::RWPhase::finalize)                  | read the analysis: [`lattice()`](@ref mim::RWPhase::lattice), [`abstracted()`](@ref mim::RWPhase::abstracted)<br>fill a reshaped Lam: `new_lam->set(rewrite_filter_body(old_lam, new_lam))`<br>bridge representations: [`coerce()`](@ref mim::RWPhase::coerce)                                                                                                                                                                                                                                                                                                                                                                                                                    |
| [`SigPhase`](@ref mim::SigPhase)     | select the Lams with a new signature: [`has_version()`](@ref mim::SigPhase::has_version)<br>build such a Lam: [`build_lam()`](@ref mim::SigPhase::build_lam)<br>adapt its calls: [`build_args()`](@ref mim::SigPhase::build_args)<br>replace its Var: [`var_of()`](@ref mim::SigPhase::var_of)                                                                                                                                                                                                   | create the empty Lam in `build_lam()`: [`stub()`](@ref mim::SigPhase::stub)<br>get the new Lam: [`version()`](@ref mim::SigPhase::version)<br>call it: [`call()`](@ref mim::SigPhase::call)                                                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| [`DropParams`](@ref mim::DropParams) | select the params to keep: [`keep()`](@ref mim::DropParams::keep)<br>replace the others: [`dropped()`](@ref mim::DropParams::dropped)                                                                                                                                                                                                                                                                                                                                                            | —                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| [`DS2CPS`](@ref mim::DS2CPS)         | —                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                | lift a direct-style call: [`lift()`](@ref mim::DS2CPS::lift), if [`liftable()`](@ref mim::DS2CPS::liftable)                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| [`Repl`](@ref mim::Repl)             | replace a pattern: [`replace()`](@ref mim::Repl::replace)                                                                                                                                                                                                                                                                                                                                                                                                                                        | —                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |

The rule of thumb: override the most specific hook that sees what you need.
A phase that rewrites one kind of node overrides its `rewrite_imm_*()`, one that post-processes a Lam's filter or body overrides [`rewrite_filter_body()`](@ref mim::RWPhase::rewrite_filter_body), and only one that builds a differently typed Lam overrides `rewrite_mut_Lam()` - and then fills it with `new_lam->set(rewrite_filter_body(old_lam, new_lam))`.

### Invariants {#phases_invariants}

Phases rebuild immutable, hash-consed graphs instead of editing them in place, so there are no use lists to keep consistent.
What takes their place are the invariants below; a phase that breaks one usually still compiles and silently goes wrong.

| Invariant                                                                           | Why                                                                                                                                                                                | Enforced by                                                                                                   |
| :---------------------------------------------------------------------------------- | :--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | :------------------------------------------------------------------------------------------------------------ |
| An [`Analysis`](@ref mim::Analysis) observes a mutable but never rebuilds it.       | Its `mut ↦ mut` entry is the per-round "already scheduled" marker, and the breadth-first drain relies on mutables staying in place.                                                | assertion in [`rewrite_mut()`](@ref mim::Analysis::rewrite_mut)                                               |
| A sentinel in the lattice tracks its Vars.                                          | [`find_unknowns()`](@ref mim::Analysis::find_unknowns) skips ground Defs, so an untracked [`Proxy`](@ref mim::Proxy) would never reach [`reach()`](@ref mim::Analysis::reach).     | [`proxy()`](@ref mim::Analysis::proxy); assertion in [`lattice()`](@ref mim::Analysis::lattice)               |
| A known call has one abstract argument and one abstract var per tvar.               | [`known_edge()`](@ref mim::Analysis::known_edge) records `var ↦ (v₀, …, vₙ)` and the call from them.                                                                               | assertions in [`known_edge()`](@ref mim::Analysis::known_edge)                                                |
| The parameters of an [unknown](@ref phases_unknown_lams) Lam are ⊤.                 | The join only sees the call sites of a known Lam.                                                                                                                                  | [`find_unknowns()`](@ref mim::Analysis::find_unknowns) from [`finalize()`](@ref mim::Analysis::finalize)      |
| Analysis rounds may build ill-typed terms; the final rewrite may not.               | Optimistic substitution reaches dependent types before the fixed point; the strict [`RWPhase`](@ref mim::RWPhase) rewrite is the soundness check.                                  | [`Analysis::start()`](@ref mim::Analysis::start) runs under `World::lenient()`                                |
| Only full rounds run [`finalize()`](@ref mim::Analysis::finalize).                  | A sparse round sees part of the World, so a post-pass would miss facts.                                                                                                            | [`Analysis::start()`](@ref mim::Analysis::start)                                                              |
| A scope opened by [`scoped()`](@ref mim::Rewriter::scoped) is the one it pops.      | A mapping that mentions a scope's Vars lives in that scope; popping another one leaks or loses mappings.                                                                           | assertion in [`Rewriter::Pop`](@ref mim::Rewriter::Pop)                                                       |
| A mapping that mentions a scope's Vars is visible in nested scopes, too.            | Lookup searches from the innermost scope outward, so a value built in a Lam is reused in the Lams it nests. A rewrite that must not be shared with nested Lams needs its own memo. | [`Rewriter::map()`](@ref mim::Rewriter::map); e.g. `tensor.lower_to_mem`'s per-Lam memo of buffer allocations |
| Every call [`DS2CPS`](@ref mim::DS2CPS) lifts is wired into the Lam that lifted it. | A pending call outside of any Lam would silently vanish.                                                                                                                           | assertions in `DS2CPS::Scope` and `~DS2CPS()`                                                                 |
| A phase [`invalidate`s](@ref mim::Phase::invalidate) if it changes the program.     | A fixed-point [`PhaseMan`](@ref mim::PhaseMan) stops, or skips the phase, although another round would help.                                                                       | the phase itself; [`SigPhase`](@ref mim::SigPhase) for each new signature                                     |
| A Lam with a new signature has one version in the new world.                        | Two of them share the memoized Defs of one body, which mention the Var of only one.                                                                                                | [`SigPhase`](@ref mim::SigPhase)                                                                              |
| A phase's output depends on the World's content only.                               | [`PhaseMan`](@ref mim::PhaseMan) skips quiet phases, and the output oracles compare gids byte by byte.                                                                             | iteration in gid order (e.g. `GIDLt` for dirty mutables); `scripts/oracle.sh`                                 |

## Phase {#phases_phase}

[`Phase`](@ref mim::Phase) is the minimal base class.

A phase provides:

- a name or annex,
- access to the current [`World`](@ref mim::World),
- a [`run()`](@ref mim::Phase::run) wrapper for logging and verification,
- a [`todo()`](@ref mim::Phase::todo) accessor backed by the internal `todo_` flag for fixed-point iteration.

@note A phase requests another round by calling [`invalidate()`](@ref mim::Phase::invalidate).

- [`PhaseMan`](@ref mim::PhaseMan) uses this to drive fixed-point pipelines.
- [`RWPhase`](@ref mim::RWPhase) uses this to drive its optional pre-analysis to a fixed point.

### Typical Shape

A custom phase usually derives from [`Phase`](@ref mim::Phase) and implements [`start()`](@ref mim::Phase::start):

```cpp
class MyPhase : public mim::Phase {
public:
    MyPhase(World& world)
        : Phase(world, "my_phase") {}

private:
    void start() override {
        // do work here
    }
};
```

Run it with:

```cpp
mim::Phase::run<MyPhase>(world);
```

## Analysis {#phases_analysis}

[`Analysis`](@ref mim::Analysis) is the base class for phases that **inspect** the current world using the [`Rewriter`](@ref mim::Rewriter) traversal machinery.
It inherits from both [`Phase`](@ref mim::Phase) and [`Rewriter`](@ref mim::Rewriter), but unlike [`RWPhase`](@ref mim::RWPhase), it rewrites **into the same world**.
In practice, this means [`Rewriter`](@ref mim::Rewriter) is used as a structured, graph-aware traversal over ordinary MimIR [`Def`s](@ref mim::Def).

@note An [`Analysis`](@ref mim::Analysis) based on [`Rewriter`](@ref mim::Rewriter) has an abstract domain of ordinary [`Def`s](@ref mim::Def).

A central feature of [`Analysis`](@ref mim::Analysis) is its [`lattice()`](@ref mim::Analysis::lattice), a `Def2Def` map that stores abstract information about old-world [`Def`s](@ref mim::Def).

This is often convenient because analysis information can itself be represented as ordinary MimIR [`Def`s](@ref mim::Def).
As a result, existing IR machinery applies automatically, including:

- hash-consing / canonical sharing,
- built-in normalizations,
- and other simplifications already provided by the [`World`](@ref mim::World).

So if your abstract domain fits naturally into MimIR, you can often encode it directly as [`Def`s](@ref mim::Def) and store it in the analysis lattice.

An [`Analysis`](@ref mim::Analysis) visits everything reachable from the external mutables.
Axioms and mutable annexes other than `Lam`s are opaque; see [Annexes](@ref phases_annexes).
The `rewrite_imm_*()` hooks do not see a [ground](@ref mim::Def::is_ground) `Def`, as it would only rewrite to itself.

Typical usage:

- override [`rewrite()`](@ref mim::Rewriter::rewrite), [`rewrite_imm()`](@ref mim::Rewriter::rewrite_imm), [`rewrite_mut()`](@ref mim::Rewriter::rewrite_mut), or node-specific rewrite hooks,
- compute abstract information while traversing reachable IR,
- store that information in the lattice (see below) and/or in side tables,
- rely on [`lattice(concr, abstr)`](@ref mim::Analysis::lattice) to request another iteration automatically, or call [`invalidate()`](@ref mim::Phase::invalidate) manually where needed.

### Lattice API

The lattice follows these conventions:

- An _absent_ entry means ⊥ - nothing is known yet.
- An entry mapping a definition **to itself** (`def ↦ def`) means ⊤ - "no useful information, keep as-is".
- Any other entry is a discovered abstract value. Analyses may also introduce intermediate sentinels as ordinary `Def`s (for example, SEO's GVN-bundle and pending-⊤ proxies).

[`Analysis`](@ref mim::Analysis) provides the following accessors and mutators:

- [`lattice()`](@ref mim::Analysis::lattice) returns the full lattice map.
- [`lattice(def)`](@ref mim::Analysis::lattice) returns the recorded abstract value for `def`, or `nullptr` if nothing is known.
- [`lattice(concr, abstr)`](@ref mim::Analysis::lattice) writes `concr ↦ abstr` into both the lattice and the rewriter map (so future rewrites of `concr` short-circuit to `abstr`) and **automatically** [`invalidate`s](@ref mim::Phase::invalidate) iff this changes observable information: an existing entry was overwritten, or a fresh fact other than ⊤ was inserted.
  Freshly inserting ⊤ (`def ↦ def`) stays silent, as it is indistinguishable from an _absent_ entry for consumers.
  It returns `true` iff it changed observable information - i.e. iff it invalidated - so the caller can still react, e.g. log.
  Besides recording a lattice fact, it also seeds the rewriter map, so a later [`rewrite()`](@ref mim::Rewriter::rewrite) of `concr` immediately returns `abstr`.
  It `assert`s if you descend from ⊤.
- [`lattice_force(concr, abstr)`](@ref mim::Analysis::lattice_force) is the non-asserting variant.
- [`pin(def)`](@ref mim::Analysis::pin) monotonically forces `def` to ⊤.
  Being built on [`lattice(concr, abstr)`](@ref mim::Analysis::lattice), it invalidates iff it overwrote previous information.
- [`is_top(def)`](@ref mim::Analysis::is_top) checks for `def ↦ def`.

Analysis-specific sentinels should be ordinary `Def`s - e.g. a dedicated [`Proxy`](@ref mim::Proxy) tag, as SEO uses for its GVN and pending-⊤ markers - never `nullptr`, which is reserved for _absent_.

### Handling of Mutables

Unlike [`RWPhase`](@ref mim::RWPhase), an [`Analysis`](@ref mim::Analysis) must traverse the entire reachable program without rebuilding it.
For this reason, [`Analysis`](@ref mim::Analysis) overrides [`rewrite_mut()`](@ref mim::Analysis::rewrite_mut) to keep mutables in place and use the rewriter machinery as a graph-aware traversal over the existing world.

Immutables are still visited **depth-first** through the inherited [`Rewriter`](@ref mim::Rewriter) recursion, but mutables are visited **breadth-first** via an internal worklist.
This matters because abstract values typically flow _between_ mutables — e.g. from an `App` call site into the callee's binder vars.
A breadth-first order tends to seed a mutable from **all** of its predecessors _before_ its body is walked, so information propagates further per fixed-point round and convergence needs fewer rounds.
Breadth-first traversal is safe here precisely because an [`Analysis`](@ref mim::Analysis) never rebuilds a mutable: it maps every mutable to itself, so nothing depends on a mutable being fully rewritten before it is used (contrast the strict depth-first ordering an [`RWPhase`](@ref mim::RWPhase) needs, where a rebuilt binder's type/identity is consumed as it is constructed).

[`rewrite_mut()`](@ref mim::Analysis::rewrite_mut):

1. returns immediately if the mutable was already scheduled this round (see below),
2. records the mutable as visited via `mut -> mut`, and
3. **enqueues** it on the worklist — it does _not_ recurse into the body itself.

Once a batch of roots has been scheduled, [`Analysis::drain()`](@ref mim::Analysis) pops mutables from the worklist and, for each, enters it for [`curr_mut()`](@ref mim::Rewriter::curr_mut) tracking and rewrites its [dependencies](@ref mim::Def::deps).
Rewriting those dependencies schedules any further mutables it reaches, so the worklist drains in breadth-first order.

The `mut -> mut` entry recorded in step 2 doubles as the per-round _"already scheduled"_ marker: it lives in the rewriter map (see [`lookup()`](@ref mim::Rewriter::lookup)), which [`reset()`](@ref mim::Analysis::reset) clears at the start of every round.
Hence each mutable's dependencies are walked **at most once per fixed-point round**, which also prevents cyclic (recursive) CFGs from recursing forever.

@note [`rewrite_mut()`](@ref mim::Analysis::rewrite_mut) still dispatches to the node-specific `rewrite_mut_*` hooks (e.g. `rewrite_mut_Lam`) when it schedules a mutable, but they only _observe_ it: its body is walked later, during the drain.

When a `rewrite_imm_App` override propagates abstract values from call arguments into a callee's binder vars, it should seed those lattice entries first and then [`rewrite()`](@ref mim::Rewriter::rewrite) the callee.
This schedules the callee (or does nothing if it is already scheduled), so its body is walked later during the drain, after the seeded facts — and any joins from sibling call sites — are in place.
[`lattice(concr, abstr)`](@ref mim::Analysis::lattice) conveniently pairs the two writes (lattice and rewriter map) that arise in this seeding pattern.

### Sparse Fixed-Point Iteration

A **full** round traverses the whole [`World`](@ref mim::World): [`start()`](@ref mim::Analysis) first runs [`prepare()`](@ref mim::Analysis::prepare), then rewrites all external mutables, drains the worklist, and finally runs [`finalize()`](@ref mim::Analysis::finalize).
Whenever [`lattice(concr, abstr)`](@ref mim::Analysis::lattice) changes an entry it [`invalidate`s](@ref mim::Phase::invalidate), requesting another round, and records [`curr_mut()`](@ref mim::Rewriter::curr_mut) as _dirty_.

The first round, and each certification round described below, is full.
A follow-up round is **sparse**: it re-drains only dirty mutables — plus everything reachable from them — instead of walking the whole World.
At the start of a sparse round the accumulated lattice is replayed into the rewriter map, so a dirty mutable's body sees the substitutions its (non-revisited) producers installed in earlier rounds.
An analysis can [`taint()`](@ref mim::Analysis::taint) additional mutables when a change must re-visit more than the writer — e.g. SEO taints all call sites of a `Lam` whose abstract vars changed, which keeps its per-round join restart sound.
A change that cannot be attributed to any mutable (e.g. in [`finalize()`](@ref mim::Analysis::finalize)) forces the next round to be full.

Since dirt tracks _writers_ — not readers — a sparse round may miss affected mutables.
Hence, once sparse rounds quiesce, one final **full** round certifies the fixed point; if it discovers new facts, iteration continues sparsely from its dirt.
Only full rounds run [`finalize()`](@ref mim::Analysis::finalize), so post-passes always see the complete abstract World.
Use [`make_dense()`](@ref mim::Analysis::make_dense) to force whole-World rounds unconditionally.
See [Nested Fixed Points](@ref phases_nested_fixed_points) for how these rounds play together with a pipeline.

### Reset Between Iterations

If an analysis participates in a fixed-point loop, it should be ready to run multiple times.
The base [`reset()`](@ref mim::Analysis::reset) clears the rewriter map (and hence the per-round _"already scheduled"_ markers) and the worklist, and resets [`Phase::todo()`](@ref mim::Phase::todo) for the next round, but **preserves** [`lattice()`](@ref mim::Analysis::lattice) so that abstract values accumulated in earlier iterations remain available — this is what makes fixed-point convergence possible.

### Known Calls {#phases_known_calls}

Most analyses of MimIR's CPS programs treat a call of a [`Lam`](@ref mim::Lam) as the edge into a basic block: each argument flows into its parameter.
[`known_edge(site, lam, abstr_targs)`](@ref mim::Analysis::known_edge) is that edge's skeleton.
For a dependent signature it pins every parameter to ⊤; otherwise it asks the hook [`join_args()`](@ref mim::Analysis::join_args) for the parameters' new abstract values and records `lam->var() ↦ (v₀, …, vₙ)`.
It returns the call in the abstract domain via [`abstract_app()`](@ref mim::Analysis::abstract_app), which keeps the checked, normalizing [`World::app`](@ref mim::World::app) only for an [`Axm`](@ref mim::Axm) and uses a raw App otherwise, since abstract operands need not match the domain.

A subclass detects the call in `rewrite_imm_App` - typically [`Lam::isa_rewritable`](@ref mim::Lam::isa_rewritable) on the _abstract_ callee, so a branch that folds to one target counts as known - and overrides [`join_args()`](@ref mim::Analysis::join_args) with its own lattice:
SCCP propagates each argument, ADCE assumes a parameter dead until proven live, and `mem.seo` adds GVN, the φs of promoted slots, and the steps of induction variables for operator strength reduction.
[`join_args()`](@ref mim::Analysis::join_args) may also canonicalize the arguments, e.g. `mem.seo` strips EtaConv's per-occurrence wrappers.

### Unknown Lams {#phases_unknown_lams}

A [`Lam`](@ref mim::Lam) is _known_ if it only occurs as the callee of an [`App`](@ref mim::App), and _unknown_ otherwise, i.e. if it is also used as a value.
An escaping `Lam` is unknown, but an unknown `Lam` need not escape: the targets of a branch `(f, t)#c ()` are unknown, since the callee is the Extract, not `f` or `t`.
The join of [Known Calls](#phases_known_calls) only sees the call sites of a known `Lam`, so the parameters of an unknown one must be ⊤.

[`find_unknowns()`](@ref mim::Analysis::find_unknowns) walks the abstract World from its externals and calls [`unknown()`](@ref mim::Analysis::unknown) - which pins the `Lam`'s var and parameters by default - for every `Lam` it reaches as a value.
Call it from [`finalize()`](@ref mim::Analysis::finalize), so it sees the complete abstract World of a full round; a newly pinned parameter triggers another round.
The walk takes four hooks:

- [`known_call()`](@ref mim::Analysis::known_call) says which `Lam` an App calls and with which arguments; `mem.seo` also counts the jump of a `mem.slot` into its continuation,
- [`needs_targ()`](@ref mim::Analysis::needs_targ) skips the arguments of parameters the rewrite drops, so their values are not used,
- [`unknown()`](@ref mim::Analysis::unknown) may record the `Lam`, e.g. so that the rewrite keeps its signature,
- [`reach()`](@ref mim::Analysis::reach) handles a surviving [`Proxy`](@ref mim::Proxy), whose dependencies are meta information and never walked.

### Typical Shape

```cpp
class CountMutLams : public mim::Analysis {
public:
    CountMutLams(mim::World& world)
        : Analysis(world, "count_lams") {}

    size_t num_lams = 0;

private:
    // Called once per round, when the Lam is first scheduled (see "Handling of Mutables").
    const mim::Def* rewrite_mut_Lam(mim::Lam* lam) override {
        ++num_lams;
        return mim::Analysis::rewrite_mut_Lam(lam);
    }
};
```

Run it with:

```cpp
CountMutLams analysis(world);
analysis.run();
```

## RWPhase {#phases_rwphase}

[`RWPhase`](@ref mim::RWPhase) is the base class for phases that **rebuild the current world into a new one**, thereby removing garbage.
This is the standard base class for optimization phases that structurally transform IR.
It is both a [`Phase`](@ref mim::Phase) _and_ a [`Rewriter`](@ref mim::Rewriter):

- [`Phase::world`](@ref mim::Phase::world) is the **old** world,
- [`Rewriter::world`](@ref mim::Rewriter::world) is the **new** world.

@note To avoid confusion, direct `world()` access is deleted.
Use:

- [`old_world()`](@ref mim::RWPhase::old_world) to inspect existing IR,
- [`new_world()`](@ref mim::RWPhase::new_world) to build rewritten IR.

### Execution Model

1. run the associated [`Analysis`](@ref mim::Analysis) - if any - to a fixed point;
2. run [`prepare()`](@ref mim::RWPhase::prepare);
3. rewrite the external mutables of the old world;
4. run [`finalize()`](@ref mim::RWPhase::finalize);
5. swap the **old** and the **new** world.

After the final swap, the rewritten world becomes the current one.

### Optional Pre-Analysis {#phases_pre_analysis}

An [`RWPhase`](@ref mim::RWPhase) may be given an associated [`Analysis`](@ref mim::Analysis).
If so, that analysis runs to a fixed point before rewriting begins.
The rewrite then queries the facts through [`RWPhase::lattice()`](@ref mim::RWPhase::lattice), which returns the abstract value the analysis computed for an **old-world** [`Def`](@ref mim::Def), or `nullptr` if there is none.
Facts kept in auxiliary side tables of the analysis are read directly.

Whatever takes a single look at the old world belongs into [`prepare()`](@ref mim::RWPhase::prepare), which runs once in between:
facts that need no fixed point at all, as in [`BetaRed`](@ref mim::BetaRed), or a digest of the finished analysis, as in [`Heap2Stack`](@ref mim::plug::mem::phase::Heap2Stack).
[`visit_old()`](@ref mim::RWPhase::visit_old) visits everything that is reachable, and [`mentions()`](@ref mim::RWPhase::mentions) searches it.

Splitting a nontrivial optimization this way keeps both parts simple:

- the analysis never mutates or partially rewrites the program,
- the rewrite does not need to discover facts on the fly,
- fixed-point logic stays in the analysis stage where it belongs,
- the handoff from analysis to rewrite is explicit through [`Analysis::lattice()`](@ref mim::Analysis::lattice) and [`RWPhase::lattice()`](@ref mim::RWPhase::lattice).

[SCCP](@ref phases_sccp) is the worked example of this pattern.

### Annexes {#phases_annexes}

[`optimize()`](@ref mim::optimize) moves all annexes into the [`Driver::library()`](@ref mim::Driver::library); a [`World`](@ref mim::World) imports an annex on first use.
An [`RWPhase`](@ref mim::RWPhase) does not rewrite an axiom or a mutable annex but resolves it to the annex with the same flags in the new world, which imports it unchanged on demand.
So a phase never alters such an annex - its shape is what normalizers and backends rely on.
An immutable annex is just its value and is rewritten like any other immutable.

The exception is an annex `Lam`: it is code, so it passes through the phase like the rest of the program - as an ordinary `Lam`.
A phase that wants to process a `Lam` it fetches itself - e.g. a `priv` `*_impl` it instantiates - builds the instance in [`old_world()`](@ref mim::RWPhase::old_world) and rewrites it (see [`tensor::phase::Lower`](@ref mim::plug::tensor::phase::Lower)).

### Externals

[`rewrite_external()`](@ref mim::RWPhase::rewrite_external) is the hook for rewrites that must exempt the externals.
An external is the program's interface to the outside, so a phase that reshapes definitions usually has to leave the externals themselves alone;
[`EtaConv`](@ref mim::EtaConv) uses it so that an external keeps its η-shape.

### Deferred Rewrites

A rewrite hook may not be able to finish its work immediately.
For example, a closure-converting phase must create a function stub eagerly so callers can refer to it, but can rewrite its body only after completing the enclosing scope.
Push such work onto your own worklist and drain it in [`finalize()`](@ref mim::RWPhase::finalize), which runs after all roots have been walked but still before the two worlds are swapped
(see [`clos::HoistUp`](@ref mim::plug::clos::HoistUp)).

### Filling a Lam

[`rewrite_stub()`](@ref mim::RWPhase::rewrite_stub) fills the stub of a rewritten [`Lam`](@ref mim::Lam) with the results of [`rewrite_filter_body()`](@ref mim::RWPhase::rewrite_filter_body) and [coerces](@ref phases_coercion) the body to the codomain.
A phase that post-processes a `Lam`'s filter or body overrides [`rewrite_filter_body()`](@ref mim::RWPhase::rewrite_filter_body) instead of re-implementing the stub logic in `rewrite_mut_Lam`; [`DispatchNormalize`](@ref mim::DispatchNormalize) is a small example.

### Lifting Direct-Style Calls {#phases_ds2cps}

A call is CPS in MimIR, so a phase that lowers an operation to a call must split the continuation it occurs in.
[`DS2CPS`](@ref mim::DS2CPS) does that: within the body of a continuation, [`lift(k, args, T)`](@ref mim::DS2CPS::lift) turns the direct-style call `k args` into the pending call `k (args, cont)` with a fresh `cont: Cn T` and returns `cont`, whose var replaces the call.
When the body is done, [`rewrite_filter_body()`](@ref mim::RWPhase::rewrite_filter_body) wires the pending calls in front of it, in encounter order, which respects data dependencies.
`cps.conv` lifts calls of converted functions, `mach.libcall` lowers operations such as `math.exp`, `mem.strlen`, and `mem.malloc`/`mem.free` to calls of the C functions, and `tensor.lower_to_mem` lifts `mem.fresh` to obtain a distinct memory for each buffer it allocates.

### Cleanup

[`Cleanup`](@ref mim::Cleanup) is simply an [`RWPhase`](@ref mim::RWPhase) with no custom rewrites.
Because an [`RWPhase`](@ref mim::RWPhase) reconstructs only what is reachable from the world roots, rebuilding automatically eliminates dead and unreachable code.

### Reshaping Aggregates

A phase that drops or reorders the components of a mutable [`Sigma`](@ref mim::Sigma) changes its number of ops, so it needs the index-mapping overload of [`rewrite_stub`](@ref mim::Rewriter::rewrite_stub) together with [`Sieve`](@ref mim::Sieve) - see [Reshaping Aggregates](@ref rewriter_reshaping) in the Rewriting Guide.
[`SingleErasure`](@ref mim::SingleErasure) is the canonical user.

[`Sieve`](@ref mim::Sieve) is useful on its own, though: dropping the parameters of a [`Lam`](@ref mim::Lam) changes its _type_ rather than its ops, which is up to a [`SigPhase`](@ref phases_sig_phase).

### Changing Signatures {#phases_sig_phase}

A phase that gives a [`Lam`](@ref mim::Lam) a new signature has to adapt all of its calls.
[`SigPhase`](@ref mim::SigPhase) takes care that each such `Lam` has exactly one _version_ in the new world, no matter how the rewrite gets there:
through a call, any other mention, its [`Var`](@ref mim::Var), or a callee such as `(f, g)#c` that only folds to it in the new world.
Rebuilding the `Lam` a second time would yield two `Lam`s that share the memoized [`Def`](@ref mim::Def)s of one body, which mention the [`Var`](@ref mim::Var) of only one of them.

[`DropParams`](@ref mim::DropParams) is a [`SigPhase`](@ref mim::SigPhase) that only drops parameters.
A subclass states which ones it [keeps](@ref mim::DropParams::keep) and what [replaces](@ref mim::DropParams::dropped) the others:
SCCP inserts the propagated value and ADCE ⊥.
[`mem::SEO`](@ref mim::plug::mem::phase::SEO) also appends parameters and derives from [`SigPhase`](@ref mim::SigPhase) directly.

### Coercion {#phases_coercion}

An [`RWPhase`](@ref mim::RWPhase) may change how values are _represented_ - [`Scalarize`](@ref mim::plug::mem::phase::Scalarize) flattens tuple parameters, [`SingleErasure`](@ref mim::SingleErasure) drops information-free components.
Such a phase cannot reshape everything: an [`Axm`](@ref mim::Axm)'s signature is fixed, since normalizers and backends match on it, and an interface `Lam` (an external, an annex, or a foreign declaration) has callers outside the phase's reach.

So wherever a type is _checked_, every [`RWPhase`](@ref mim::RWPhase) [`coerce()`s](@ref mim::RWPhase::coerce) the rewritten value to the rewritten expected type:

- an [`App`](@ref mim::App)'s argument to the callee's domain, and its result to the `App`'s type,
- a [`Tuple`](@ref mim::Tuple)'s ops to the components of its annotated type - an inferred one just follows the rewritten ops,
- a [`Lam`](@ref mim::Lam)'s body to its codomain.

Coercion matches value and type leaf by leaf: it explodes and reassembles tuples, η-wraps a function whose `Pi` differs, and drops or fills in components that have a sole [`inhabitant`](@ref mim::World::inhabitant).
Where nothing was reshaped, value and type are already [assignable](@ref mim::Check::coerce) and coercion is the identity.

This lets the phase decide its representation _per type_ instead of first pinning every shape that could meet a fixed one in an [`Analysis`](@ref mim::Analysis).
To keep a shape fixed by its _position_, rewrite it with a [nested Rewriter](@ref rewriter_nested):
[`Scalarize`](@ref mim::plug::mem::phase::Scalarize) rewrites everything an interface `Lam`'s signature mentions with its `Keep` rewriter, where no `Pi` gets flattened.
The very same `Pi` elsewhere is flattened in context `0`, and coercion bridges both wherever they meet.

### Typical Shape

```cpp
class MyRWPhase : public mim::RWPhase {
public:
    MyRWPhase(World& world)
        : RWPhase(world, "my_rw_phase") {}

private:
    const Def* rewrite_imm_App(const App* app) override {
        // customize rebuilding here
        return RWPhase::rewrite_imm_App(app);
    }
};
```

Run it with:

```cpp
mim::Phase::run<MyRWPhase>(world);
```

## PhaseMan {#phases_phase_man}

[`PhaseMan`](@ref mim::PhaseMan) organizes several phases into a pipeline.

It can run them:

- once, in sequence, or
- repeatedly to a fixed point.

A fixed-point [`PhaseMan`](@ref mim::PhaseMan) reruns the pipeline as long as at least one phase [`invalidate`s](@ref mim::Phase::invalidate).
So a phase that changes the program has to say so; only a lowering that never runs in a fixed point can do without.
Because a phase's run is a deterministic function of the [`World`](@ref mim::World)'s content, [`PhaseMan`](@ref mim::PhaseMan) **skips** a phase when its last run was quiet and no later phase has changed the world.
Consequently, tail iterations rerun only phases that may still make progress; the pipeline terminates without a final round that reruns every phase.

Before a rerun, the phase is recreated from its original configuration.
This prevents phase-local state from leaking across rounds unless the phase explicitly reconstructs it.

@note [`PhaseMan`](@ref mim::PhaseMan) is the orchestration layer for classical phase pipelines.

### Typical Shape

```cpp
auto phases = mim::Phases();
phases.emplace_back(std::make_unique<PhaseA>(world));
phases.emplace_back(std::make_unique<PhaseB>(world));

mim::PhaseMan man(world, mim::Annex::base<mim::plug::compile::phases>());
man.apply(/*fixed_point=*/true, std::move(phases));
man.run();
```

Use a fixed-point pipeline when phases expose new optimization opportunities for one another.

<!-- Keep the invisible separator in `M⁠im` so Doxygen does not link this heading to the `mim` namespace in the TOC. -->

### Compilation Pipelines in M⁠im

You can also expose your custom phases as axioms in Mim via the [compile plugin](@ref compile) and build your own compilation pipeline.
Mim's default compilation pipeline is defined in the [opt plugin](@ref opt).

### Nested Fixed Points {#phases_nested_fixed_points}

A pipeline may nest three fixed points, from the outside in:

1. a fixed-point `compile.phases tt` - a [`PhaseMan`](@ref mim::PhaseMan) - reruns its phases until none of them [`invalidate`s](@ref mim::Phase::invalidate),
2. an [`RWPhase`](@ref mim::RWPhase) reruns its [`Analysis`](@ref mim::Analysis) until it is quiet, and only then rewrites,
3. that [`Analysis`](@ref mim::Analysis) alternates [full and sparse rounds](@ref phases_analysis).

Each level has its own [`todo()`](@ref mim::Phase::todo), since the [`Analysis`](@ref mim::Analysis) is a [`Phase`](@ref mim::Phase) object of its own.
So the [`invalidate()`](@ref mim::Phase::invalidate) of a lattice change or of a forced certification round only drives the analysis loop of its [`RWPhase`](@ref mim::RWPhase); it never reaches the [`PhaseMan`](@ref mim::PhaseMan).
The [`PhaseMan`](@ref mim::PhaseMan) only sees whether the [`RWPhase`](@ref mim::RWPhase) itself [`invalidate`s](@ref mim::Phase::invalidate), i.e. whether its rewrite changed the program - as SCCP's transformation does.
A [`PhaseMan`](@ref mim::PhaseMan) in turn [`invalidate`s](@ref mim::Phase::invalidate) iff one of its phases did, so a `compile.phases ff` within a `compile.phases tt` reports the changes of its phases.
`--max-fp-iters` bounds the iterations of the first two levels independently.

Sparsity does not carry over from one run of a phase to the next.
[`PhaseMan`](@ref mim::PhaseMan) recreates a phase before it reruns it, and the previous run's swap has replaced every old-world [`Def`](@ref mim::Def) anyway, so the lattice and the dirty set start out empty.
Hence, each run of an [`RWPhase`](@ref mim::RWPhase) begins with a full round, and - unless that very round is already quiet - ends with the quiet full round that certifies the fixed point; sparse rounds only pay off in between.

This has two consequences for pipeline design:

- Propagation that can happen inside the [`Analysis`](@ref mim::Analysis) should happen there.
  Another round of the analysis is sparse and only re-drains the dirty mutables, whereas another pipeline iteration costs at least one full round per analysis plus a complete rebuild of the World.
- An outer fixed point is cheaper than it looks.
  [`PhaseMan`](@ref mim::PhaseMan) skips every phase whose last run was quiet as long as no later phase changed the World, so a converged phase pays neither its rewrite nor its full rounds again.

The default pipeline in the [opt plugin](@ref opt) iterates only β-reduction and η-conversion to a fixed point and runs the optimizer pipeline around `mem.seo` once; `-X compile:aggr` makes that outer pipeline a fixed point, too.
`--profile` reports the `rounds.full`, `rounds.sparse`, and `phases.skipped` counters to see where the rounds go.

## ClosedMutPhase {#phases_closed_mut_phase}

[`ClosedMutPhase`](@ref mim::ClosedMutPhase) is a traversal helper for phases that visit all reachable, **closed** mutables in the world.

A mutable is relevant here if it is:

- reachable,
- closed, i.e. it has no free variables,
- optionally non-empty, depending on `elide_empty`.

This is useful for local analyses or transformations naturally phrased as:

@note For every reachable closed mutable, inspect or process it.

You override `visit(M*)`, where `M` defaults to [`Def`](@ref mim::Def) but may be restricted to a particular mutable subtype.

### Typical Shape

```cpp
class MyClosedPhase : public mim::ClosedMutPhase<Lam> {
public:
    MyClosedPhase(World& world)
        : ClosedMutPhase(world, "my_closed_phase", /*elide_empty=*/true) {}

private:
    void visit(Lam* lam) override {
        // process each reachable closed Lam
    }
};
```

### NestPhase {#phases_nest_phase}

[`NestPhase`](@ref mim::NestPhase) builds on [`ClosedMutPhase`](@ref mim::ClosedMutPhase) and computes a [`Nest`](@ref mim::Nest) for each visited mutable.

Use it when your phase needs a structured view of nested control or binding structure rather than just the raw mutable.

Instead of overriding `visit(M*)`, override:

```cpp
visit(const Nest&)
```

This is convenient for analyses that reason about nesting, dominance-like structure, or hierarchical regions.
Its first template parameter picks the placement, and there is no default: `Nest::Place::Late` sinks each mutable as deep as its users allow, while [`Nest::Place::Early`](@ref mim::Nest::Place) nests it directly below the binders of its free variables.
A [`Scheduler`](@ref mim::Scheduler) needs the late Nest, since its least common ancestors are then the right place for code.

A Nest has one of two scopes:

- `Nest(mut, place)` is one mutable with everything nested in it; a closed mutable it reaches is not part of it.
- `Nest(world, place)` puts all externals and every closed mutable they reach below a _virtual root_.

## Example: SCCP {#phases_sccp}

\include "mim/phase/sccp.h"

The provided [Sparse Conditional Constant Propagation (SCCP)](https://en.wikipedia.org/wiki/Sparse_conditional_constant_propagation) implementation is a good example of the intended phase structure.
Its architecture is:

- an inner [`Analysis`](@ref mim::Analysis) computes propagation facts on the old world,
- an outer [`RWPhase`](@ref mim::RWPhase) - a [`DropParams`](@ref mim::DropParams) - uses those facts to rebuild a simplified new world.

@note The implementation propagates not only constants but also arbitrary expressions.

@note
The complete SCCP example is less than 100 lines of C++ source code.
Most of the usual compiler boilerplate is absorbed by the existing [`Analysis`](@ref mim::Analysis), [`RWPhase`](@ref mim::RWPhase), and [`Rewriter`](@ref mim::Rewriter) infrastructure, so the implementation can focus on the optimization itself.

### Analysis

\include "mim/phase/sccp_analysis.cpp"

The SCCP analysis associates each lambda variable with a lattice value:

- bottom: no useful information yet (an _absent_ entry),
- a concrete expression: this value can be propagated,
- top: keep the variable as-is (a `Def` maps to itself).

In the implementation, this lattice is stored in [`Analysis::lattice()`](@ref mim::Analysis::lattice) as a `Def2Def` map.
A nice aspect here is that the propagated value is itself a regular [`Def`](@ref mim::Def).
This illustrates the benefit of building analysis on top of [`Rewriter`](@ref mim::Rewriter): the abstract domain can live directly inside MimIR, so canonicalization and normalization come for free.

The join in `propagate()` is expressed entirely through the lattice API:
[`lattice(var)`](@ref mim::Analysis::lattice) reads the current abstract value,
[`lattice(concr, abstr)`](@ref mim::Analysis::lattice) overwrites it, and
[`pin()`](@ref mim::Analysis::pin) resolves conflicting values to ⊤.
No manual [`invalidate()`](@ref mim::Phase::invalidate) bookkeeping is needed: every join step that gains information - including the ⊥ → value insert - triggers the next fixed-point round automatically via [`lattice(concr, abstr)`](@ref mim::Analysis::lattice).

The analysis traverses the old world and updates the lattice when it sees applications of optimizable lambdas:
its `join_args()` is the per-parameter `propagate()`, and [`known_edge()`](@ref mim::Analysis::known_edge) does the [rest](#phases_known_calls).
Its `finalize()` pins the parameters of [unknown lambdas](#phases_unknown_lams), whose call sites the join does not see.
Whenever this changes the lattice, the analysis reruns until stable - sparsely, re-draining only the dirty mutables in between full rounds.
This is a textbook use of [`Analysis`](@ref mim::Analysis):

- walk the old IR,
- collect facts,
- store them in [`Analysis::lattice()`](@ref mim::Analysis::lattice),
- iterate to a fixed point.

The _conditional_ part of SCCP needs no code of its own.
Wegman and Zadeck track which CFG edges are executable, so that an unreachable predecessor does not spoil a join.
Here, the analysis rewrites each body into the abstract domain, and building that abstract body normalizes it.
Once the condition of a branch `(f, t)#c` is abstracted to a literal, the extract folds to the taken target, and [`rewrite_imm_Extract`](@ref mim::Rewriter::rewrite_imm_Extract) only rewrites that op.
The untaken target is never scheduled, so its call sites never contribute to a join.
This works for any condition that normalizes to a literal - including one computed from a propagated expression rather than a plain constant.

### Transformation

\include "mim/phase/sccp_transform.cpp"

Once the lattice is stable, the outer SCCP phase starts rewriting.
During rewriting, it can query abstract values for old-world definitions through [`RWPhase::lattice()`](@ref mim::RWPhase::lattice).

[`DropParams`](@ref phases_sig_phase) rebuilds each lambda whose parameters have propagated values:

- parameters with known propagated expressions are removed,
- remaining parameters are kept,
- the lambda body is rewritten with the propagated values substituted,
- the call sites are rebuilt with only the remaining arguments.

SCCP itself only answers two questions: which parameters it [keeps](@ref mim::DropParams::keep), and what [replaces](@ref mim::DropParams::dropped) the others.
The former is a [`Sieve`](@ref mim::Sieve) over the old [`Var`s](@ref mim::Var), and all rebuilds read it back:
[`gather`](@ref mim::Sieve::gather) picks the surviving domains and arguments, while [`operator[]`](@ref mim::Sieve::operator[]) maps each old parameter either to its new [`Var`](@ref mim::Var) or - on [`Gone`](@ref mim::Sieve::Gone) - to its propagated value.

The [`invalidate()`](@ref mim::Phase::invalidate) in the transformation is unrelated to the analysis' fixed point.
It tells an enclosing fixed-point [`PhaseMan`](@ref phases_phase_man) that this phase changed the program, so the other phases get another round.

So SCCP follows the standard [`RWPhase`](@ref mim::RWPhase) pattern:

1. analyze the old world,
2. rewrite into a new world using the computed facts,
3. swap worlds.

### SSA without Dominance {#ssa-without-dominance}

The very first line of `propagate()` is a guard that has no counterpart in the lattice algebra; a [second one](#sccp-bot-site) guards the ⊥ case of the join:

```cpp
if (lam->nests(def)) return pin(var), var;
```

It is the MimIR analogue of the _dominance_ side condition that a classical SSA-based SCCP has to enforce, so it is worth spelling out what it replaces.

#### Why the guard exists at all

Textbook SCCP only ever propagates **constants**.
A constant is a literal: it has no operands and is available at _every_ program point by construction.
This is what makes classical SCCP so comfortable — specializing a call site to a constant is _always_ valid, and there is simply no availability question to ask.

MimIR's SCCP is more ambitious: it propagates **arbitrary expressions**, not just constants (this is essentially copy/expression propagation folded into the same fixed point).
The moment you propagate a whole expression, you inherit an obligation constants let you ignore: the expression you substitute must actually be _available_ at the point where it lands.
The guard is exactly that availability check.

#### The classical picture

Textbook SCCP runs on a CFG in SSA form.
Every value has exactly one definition, control flow is made explicit by basic blocks and edges, and φ-nodes reconcile the values that arrive along the different predecessor edges of a join block.
SCCP assigns each SSA value a lattice cell (⊥ / a constant / ⊤) and, once the fixed point is reached, substitutes the discovered constant at _every_ use of that value.

That substitution is only sound because SSA comes with a **dominator tree**:

- a definition dominates all of its uses, and
- a φ-operand must be available along its associated predecessor edge, i.e. its definition dominates the end of that predecessor block.

Dominance is exactly the structural guarantee _"the value already exists at the program point where I want to use it"_.
Without it, folding a value into a use could move a computation to a place where its operands are not yet defined.

#### The MimIR picture

MimIR has no CFG, no basic blocks, and no separate φ instructions.
Control flow is expressed in CPS: a [`Lam`](@ref mim::Lam) _is_ a basic block, its parameters _are_ the φ-nodes, and every [`App`](@ref mim::App) of that `Lam` is one _predecessor edge_ supplying the corresponding operands.
So the SCCP analysis joins, per parameter, all the arguments flowing in from the call sites — precisely the φ-semantics — and stores the result in the [`lattice()`](@ref mim::Analysis::lattice).

What is missing is the dominator tree.
Its role — deciding whether a candidate value is _available_ at the point where it would be substituted — is taken over by the scope/nesting relation [`Def::nests`](@ref mim::Def::nests), computed structurally from free variables rather than from a precomputed CFG analysis.
`L->nests(def)` holds iff `def` lives _strictly inside_ `L`, i.e. it transitively depends on binders introduced below `L`; a `def` that only mentions things visible at `L`'s level or further out is **not** nested.

Now the guard reads directly:

- `L` is the `lam` passed to `propagate()`, `var` is one of its parameters, and the joined value replaces `var` throughout `L`'s body.
- If `L->nests(def)`, the joined value refers to binders that only come into existence _within_ `L`'s own body, so only a call site inside `L` — a recursive jump — can pass it.
  Substituting it for `var` would use those binders before they exist: on entry to `L`, nothing below `L` has been bound yet.
  This is the exact situation dominance forbids, so the analysis pins `var` to ⊤ ([`pin`](@ref mim::Analysis::pin)) instead.
- A call site _outside_ `L` cannot pass such a value: it passes ⊥, which the [⊥-site check](#sccp-bot-site) handles, or a different value, which joins to ⊤ anyway.
  And when `L` is entered through a value instead, `L` is [unknown](#phases_unknown_lams), so its parameters end up ⊤ as well.

In other words, where classical SCCP walks a dominator tree to certify availability, MimIR asks scope questions: _is this value visible at the binder it would replace, and at every caller?_
[`Def::nests`](@ref mim::Def::nests) and [`Def::in_scope`](@ref mim::Def::in_scope) are those availability oracles, and they fall straight out of the free-variable structure that MimIR maintains anyway — no auxiliary dominance computation required.

#### ⊥-sites {#sccp-bot-site}

`L->nests(def)` only rules out values from _below_ `L`.
A value from a _sibling_ scope passes it, and the join alone never notices when that is wrong:

```mim
(init, early)#c () where
    con early () = exit ⊥:Nat;
    con init () =
        ret y = get $ ();
        exit y;
    con exit (v: Nat) = ...;
end;
```

`y` is bound by `init`'s continuation, which does not nest `exit`, so `exit` happily joins `v ↦ y`.
`early` passes ⊥, and `y ⊔ ⊥ = y` — but ⊥ is a contribution that says nothing, not a promise to be compatible with whatever the other sites send.
Once `y` replaces `v`, `exit`'s body mentions `y`, so `exit` now _lives inside_ `init`'s continuation — and `early`, outside of it, can no longer jump there.

So `propagate()` checks a ⊥-site, too: the joined value must be in scope at the calling mutable,
i.e. [`cur->in_scope(caller)`](@ref mim::Def::in_scope) — every free Var of `cur` is bound by `caller` itself or by a mutable that [nests](@ref mim::Def::nests) `caller`.
Otherwise `var` is pinned to ⊤.
In dominance terms: the definition must dominate _every_ predecessor edge, including the ones that carry no information.

The check needs no ordering: if the ⊥-site happens to be visited before `cur` arrives, the lattice change triggers another round, and the [full round](#phases_analysis) that certifies the fixed point revisits the ⊥-site with the final `cur`.
`mem.seo` performs the very same ⊥-site check; there, it also catches a φ of an unrelated loop header flowing into a block that a ⊥-site jumps to as well.

#### Why this is hard elsewhere

The availability obligation is cheap to _state_ but awkward to _discharge_ in most IRs, and this is where MimIR's structural answer stands out.

- **CFG + SSA** answers it with the dominator tree, as sketched above.
  This works, but only because the CFG has already fixed _where_ every value lives; the whole machinery presupposes a schedule - which may overapproximate actual data dependencies.
- **Sea-of-nodes** deliberately refuses that commitment: data nodes float, and only control, φ, and memory nodes are pinned.
  That freedom is the entire point — it is what lets the optimizer move computations around without fighting a premature schedule.
  But it makes availability ill-posed: a floating expression has no location, so _"is it available here?"_ is not even a well-formed question until the node is anchored.
  To answer it you must reason about where the expression's transitively control-pinned inputs would sit — that is, run (at least partial) global code motion and consult the CFG dominator relation.
  So copy/expression propagation drags the schedule — precisely what sea-of-nodes set out to avoid — back into the picture.

MimIR sidesteps the dilemma without introducing syntactic scope: it is a _scopeless_ IR.
There are no lexical scoping brackets that a `Lam` opens over its body; instead, scope is _implicit_, emerging from how free variables nest.
[`Def::nests`](@ref mim::Def::nests) reads availability straight off that implicit nesting — `L` nests `def` iff `def` transitively depends on a variable bound below `L` — so the containment a lexical language would spell out with explicit brackets is recovered purely from the free-variable structure MimIR maintains anyway.
The query is structural and commits to no schedule, so MimIR gets a compelling, schedule-free answer to the availability question that dominance-based and sea-of-nodes IRs can only reconstruct by (partially) scheduling first.

#### A second dominance: contification

The availability guard is not the only place where a classical dominance computation fails to materialize.

[Contification](https://dl.acm.org/doi/10.1145/507635.507639) turns a function that always returns to the same place into a continuation.
Here is the canonical example of Fluet & Weeks, transcribed into Mim with their original in the comment.

```mim
plugin core;
plugin mem;

use core.ops.n;

// fun g y = y - 1
// fun f b = (if b then g 13 else g 15) + 1
extern fun f (b: Bool): Nat =
    (l2, l1)#b () where
        con l1 () = g (13, k);
        con l2 () = g (15, k);
        fun g (y: Nat): Nat = return (y - 1);
        con k (x: Nat) = return (x + 1);
    end;
```

Both calls to `g` return to the same continuation `k`, so `g` can become a continuation inside `f`.
Their algorithm computes _where_ the contified function goes from the dominator tree of the program's call graph, and proves that choice optimal within their framework.
That placement is a real decision with a wrong answer: a continuation may only be jumped to from within its scope, so putting `g` too far in hides it from some of its call sites, and too far out is not expressible at all.

MimIR never makes the decision.
A return continuation is an ordinary parameter, so the join described above already covers it: once every call site passes the same continuation, that parameter is propagated away and `g`'s body transfers control straight to it.
Contification is not a separate transformation here — it is what expression propagation looks like when the propagated expression happens to be a [`Cn`](@ref mim::Pi::isa_cn).

Placement then takes care of itself, because where a [`Lam`](@ref mim::Lam) sits is a function of its free variables and not of anything a phase decides.
Before propagation `g` is closed, so it belongs to the top level even when it was written inside `f`.
After propagation `g` mentions `f`'s continuation, so it belongs inside `f`.
Neither move is carried out by anything; both are readings of the very free-variable structure that [`Def::nests`](@ref mim::Def::nests) already queries for availability.

The contrast with a scoped compiler is sharp.
MLton runs contification _after_ closure conversion, and Fluet & Weeks describe their own loop example as moving `loop` back inside `sum` after closure conversion took it out — a dominator analysis reconstructing a nesting that an earlier phase destroyed.
A scopeless IR never loses that nesting, so there is no hoisting-versus-contification phase ordering to get right and no oracle to consult.

<div class="section_buttons">

| Previous                    |                            Next |
| :-------------------------- | ------------------------------: |
| [Rewriting](@ref rewriting) | [Native Backends](@ref backend) |

</div>
