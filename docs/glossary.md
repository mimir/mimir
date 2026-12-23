# Glossary {#glossary}

[TOC]

MimIR's vocabulary in one place; each entry links to where the concept is explained in depth.

## Analysis {#gloss_analysis}

A [phase](#gloss_phase) that iterates to a fixed point over the World without rewriting it.
See [Analysis](@ref phases_analysis).

## Annex {#gloss_annex}

Any entity a [plugin](#gloss_plugin) exports, referenced with the `plugin.path` syntax, such as `core.wrap.add`.
See [Annexes](@ref annex) and [Plugins](@ref mimir_plugins).

## App {#gloss_app}

An application `f a`; β-reduced while it is built if `f`'s [filter](#gloss_filter) says so.
See mim::App.

## Axiom (`axm`) {#gloss_axiom}

An opaque [annex](#gloss_annex) with a type, and optionally a [normalizer](#gloss_normalizer): the building block of every plugin operation.
See mim::Axm.

## Binder {#gloss_binder}

A [mutable](#gloss_mutable) that introduces a [variable](#gloss_var), such as a `Lam` or a `Pi`.
Scope is not marked by the binder; it emerges from the [nesting tree](#gloss_nest).

## Cleanup {#gloss_cleanup}

The [RWPhase](#gloss_phase) that drops whatever is unreachable from the [roots](#gloss_root).
See mim::Cleanup.

## CPS / direct style {#gloss_cps}

A `con`/`cn` never returns but calls a continuation; a `lam`/`fun` returns a value.
MimIR mixes both freely, even within one curried function.
See [SSA via CPS](@ref mimir_cps).

## Curry / trip {#gloss_curry}

The counters that decide when an [axiom](#gloss_axiom)'s [normalizer](#gloss_normalizer) fires: each application decrements `curry`, the normalizer runs at `0`, and the counter resets to `trip`.
See @ref curry_trip "Axm::curry".

## Def {#gloss_def}

A node of the graph, be it a term, a type, or a kind.
See mim::Def and the [Developer Guide](@ref dev).

## Driver {#gloss_driver}

The state that outlives any single [World](#gloss_world): flags, the log, symbols, debug info, loaded plugins, and search paths.
See mim::Driver.

## Extern {#gloss_extern}

A [mutable](#gloss_mutable) visible outside the program and therefore a [root](#gloss_root).
See mim::Def::externalize.

## Filter {#gloss_filter}

The partial-evaluation condition of a `Lam`: an application is β-reduced on construction whenever the filter evaluates to `tt`.
It defaults to `tt` for direct-style functions and to `ff` for the last domain of a `con`, `cn`, `fun`, or `fn`.
See [Declarations](@ref decl) and mim::Lam::filter.

## Free variables {#gloss_free}

The [variables](#gloss_var) a Def uses but does not bind; MimIR's replacement for dominance.
They are computed lazily, memoized, and invalidated only where needed.
See [Free Variables](@ref free_vars).

## gid {#gloss_gid}

The global id of a Def: a dense number its [World](#gloss_world) hands out in creation order.
It makes iteration deterministic, shows up in dumps, and lets `mim -b <gid>` break when that Def is created.

## Hash-consing {#gloss_hash}

Building an [immutable](#gloss_mutable) twice yields the same node, so structural equality is pointer equality.
See [Immutables vs. Mutables](@ref mut).

## Hole {#gloss_hole}

A placeholder that type inference fills in later, written `?` in Mim.
See mim::Hole and [zonk](#gloss_zonk).

## Lam / Pi / Sigma {#gloss_lam}

A function, a function type, and a tuple type.
Terms and types are both Defs and live in the same graph.
See [Products](@ref prod) and the [Language Reference](@ref langref).

## `mem.M` {#gloss_mem}

The effect token that sequences side effects, threaded through every operation that touches memory.
See [mem.M](@ref memM).

## Mim {#gloss_mim}

The textual surface syntax of MimIR, used for plugin interfaces and tests; MimIR itself is the graph and its C++ API.
See the [Language Reference](@ref langref).

## Mutable / immutable {#gloss_mutable}

Immutables are [hash-consed](#gloss_hash) and normalized on construction.
Mutables are created first and filled in later, which allows recursion and variables.
See [Immutables vs. Mutables](@ref mut).

## Nest {#gloss_nest}

The nesting tree of [binders](#gloss_binder), computed from [free variables](#gloss_free); it takes the role of the dominator tree.
See [Scopeless Binders](@ref mimir_scopeless) and mim::Nest.

## Normalizer {#gloss_normalizer}

The C++ function of an [axiom](#gloss_axiom) that simplifies a fully applied instance of it while it is built, e.g. constant folding.
See [Normalizations](@ref normalization) and [Writing Plugins](@ref plugins).

## Phase {#gloss_phase}

One step of the optimization pipeline.
`RWPhase` rebuilds the World into a fresh one, `Analysis` computes a fixed point, and `PhaseMan` runs phases until nothing changes.
See [Phases](@ref phases).

## Plugin {#gloss_plugin}

A `.mim` file of [annexes](#gloss_annex) paired with a shared library of normalizers, phases, and backends.
See [Writing Plugins](@ref plugins) and the [Plugin Overview](@ref plugin_overview).

## Rewriter {#gloss_rewriter}

Rebuilds a graph, usually into another World, while preserving sharing and handling mutables.
See [Rewriting](@ref rewriting).

## Root {#gloss_root}

The annexes and [extern](#gloss_extern) mutables of a World; analyses and `RWPhase`s traverse from them, and [Cleanup](#gloss_cleanup) removes the rest.

## Sea of nodes {#gloss_sea}

A program graph without instruction order: operations float, connected only by their data and effect dependencies, and a scheduler places them during code generation.
See [Sea of Nodes](https://github.com/SeaOfNodes) and mim::Scheduler.

## Var {#gloss_var}

The variable of a [binder](#gloss_binder); a binder has at most one, and its components are projections of it.
See mim::Var.

## World {#gloss_world}

The container of a program's Defs: it owns their memory, hash-conses immutables, and holds the [roots](#gloss_root).
See mim::World.

## Zonk {#gloss_zonk}

Rebuilding a Def with every solved [Hole](#gloss_hole) replaced by its solution.
See mim::Def::zonk.

<div class="section_buttons">

| Previous                       |                            Next |
| :----------------------------- | ------------------------------: |
| [Python Bindings](@ref python) | [Writing Plugins](@ref plugins) |

</div>
