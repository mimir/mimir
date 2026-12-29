# libmim

Plugin-specific notes live in `plug/AGENTS.md` and below; phase-specific ones in `phase/AGENTS.md`.

## Core IR

- A `Var` has no ops: its binder sits in the `Def` union (`binder_`), so `Def::equal` needs its explicit Var branch and `Var::rebuild_` is unreachable.
  A rewriter that bypasses `Rewriter` must short-circuit Vars before falling back to `def->rebuild(...)`.
- `Def::nests` is the lg26 nesting relation and is strict: `f->nests(def)` is false for a `def` that only uses `f`'s own Var.
  Use it for scope questions instead of hand-rolled visibility checks.
- A *failing* `Checker::alpha` is load-bearing: its first act is `zonk_mut()`, which rewires mutables in place.
  Only a ground `Def` (`Def::is_ground()`) may be rejected early.
- `Def::repr` is a union-find that only `Check` and zonking read: a solved Hole joins its solution's class, and `Check::commit` unites the pairs it proved outside binders.
  All members of a class must be interchangeable in any scope, since zonking resolves a solved Hole to its class's root: so the Vars of united binders stay apart.
  Two distinct free Vars never unify, so a Lam body is checked against its codomain instantiated with the Lam's own Var (`Def::check`).
  Nothing else may forward to a representative; forwarding everywhere measured 8–16% slower.
- `Check::is_uniform` runs on every `World::tuple`/`sigma` and mostly fails: it rejects with the structural `differ` before the full `alpha`, which saved 6% of `vgg16`, and the `Mode::T` reject in `try_alpha_` only demands `!needs_zonk()` (`is_ground()` cost 4%).
- `Zonker::lookup` hits iff `new == old || new->isa_mut() || !new->needs_zonk()`; dropping the `new == old` clause made `hlo` 3.7× slower.
- `Nest` computes everything eagerly in its ctor; don't reintroduce lazy or `mutable` caches.
- `Nest::Place::Late` sinks each mutable to the least common ancestor of its users already in `populate`; the late tree is the dominator tree of the reference graph, so `Nest::lca` is a plain tree walk and there is no separate dominance.
  Its `loop_depth` counts the natural loops (or sibling SCCs) that contain a Node, so a loop exit below its header is not inside the loop; the early `loop_depth` only counts recursive ancestors.
  `Scheduler` asserts a late Nest; `--output-late-nest` dumps one.
- Every `Nest` and `NestPhase` names its placement, since Late does more work and answers other questions; `Nest::Place::Early` serves the scope users: `--output-nest`, `mem.free_locals` (its "a recursive node reaches itself" puts all code after a loop, which the header dominates, inside the loop), `mem.heap2stack` (on a whole world, a closed function sinks below its only caller, so its loop depths mix in the caller's), `mem.hoist_slots` (so that a value sits at the root unless it depends on a nested binder), and `LamSpec`, whose `is_recursive` does not depend on the placement.
  `World::is_recursive` cannot replace the latter, since it also follows the closed mutables outside of the Nest (`lit/clos/rec.mim`).
- `mim::captures` (`capture.h`) is the one walk for "what does this Def use but not define"; `clos::FVAnalysis`, `mach::Lift`, and `mach::Escape` only differ in which Defs they take.
- `GIDHash`/`SeaHash` are measured to be good and marked `is_avalanching`; never swap in a bare multiply mix (low bits become a permutation of the gid's).
- `World::inhabitant` is about 0.13% of `vgg16`; caching singleton-ness in a `Def` bit measured as a net loss.
- The one-argument `proj(i)`/`var(i)`/`arg(i)` are deleted on purpose (a collapsed Pack makes `proj(0)` silently wrong); the `t`-variants keep theirs, since peeling a 1-tuple is the calling convention.
- `World::annex(flags)` throws when the plugin is not loaded; `World::reduce(var, arg, i)` must not guard on the whole mutable being set, since the frontend projects out of a mutable it is still filling.
- Don't mutate a mutable in place (`unset()`, re-`set()`): set it once while building it, to tie the knot for its Var and recursion, and build a new one for a changed body.
  This keeps the door open for hash-consing mutables; a phase rewrites with `RWPhase`, and a per-function step builds a new version (see `plug/mach/AGENTS.md`).
  The frontend, `Hole`s (zonking), and the core library still mutate in place; don't add more.

## `World::call`

- `ast/implicits.cpp` writes a `mim::Implicits<Id>` per axiom family into `autogen.h`, whose `solve` composes the accessors of `infer.h`; it only sees the AST, as bootstrap builds no World.
  An implicit without a path, or one behind an axiom with a normalizer or a `let`, leaves the whole axiom to the Holes, as does an accessor that yields `nullptr` at run time.
  A path through an arity is the last choice, since `«1; T»` is `T` and a fused `Arr` has several axes.
- It saved 3.5 % (`hlo`) and 7.0 % (`vgg16`) of the instructions; most of it is `core.conv` and `mem.lea`.
- The frontend finds the same paths in the AST and takes them at once (`ast::Implicits`, `emit_app` in `emit.cpp`), so it needs no library: for each implicit group on its own, and also for a `lam`.
  `--no-fast-infer` turns this off, which must only change names, shared Lams, and the wording of errors, or reject a program that needs it (`lit/clos/dep_returned_closure.mim`): compare both by `scripts/oracle.sh`.
  Most of the gain (12 % of `plugin tensor;`, 5 % of `hlo`) comes from `lam`s: applied to a Hole, one is reduced first and rebuilt once the Hole is solved, whereas axioms alone gained nothing.
  Paths through a `nom` constructor (`Tensor r s T`) or through the lanes of `«i: n; T (Rs#i)»` exist only here, as C++ cannot name them.
  Only outside of an array does a type that is no array mean `n = 1` for `«n; T»`: `«4; I8»` against `«i: ni; «n; Is#i»»` is ambiguous (`vec.zip f v`).
  An argument with a Hole is applied before the next one is emitted, so such a call falls back.
- `w.call(def, …)` and Python infer by unification.

## Rules (`rule.h`, `rule.cpp`)

- An outer level of a curried chain with filter `tt` waits until the chain is fully applied (`World::defers`) if a lower level's filter depends on the arguments and `World::is_recursive` finds a cycle; the innermost filter, with all arguments substituted, then decides before any level is copied, as otherwise the copies' recursive calls unfold in turn (#620, `lit/bug/curried_lam_self_rec.mim`).
  `World::is_recursive` caches only final answers: a cycle, or a search that met no unset mutable; a bodyless `extern` declaration stays unset, so such a search keeps unfolding level by level.
  A consumer that needs the Lam of such a partial application calls `World::force` (`mach::Table::collect`).
- `core.pe.is_rec` asks `World::is_recursive` and stays undecided until its answer is final.
  The frontend gives the type constructor of `rec I (T: *) = e` a Hole as filter and solves it once its declaration group is emitted (`LamDecl::emit_filter`): `tt` unless `e` mentions `I` other than as the self-application that `World::beta` folds into `e`, since unfolding `Nest «2; T»` within `Nest T` would not terminate.
- Gap: a type constructor that stays applied, such as the non-regular `Nest` in `lit/rec_filter.mim`, keeps the unsolved universe level of its codomain (`-o` prints `Type ?`), so it is not ground and `-p opt` reaches it; there, `App::targs` splits the type argument `«2; T»` by its own arity 2, while the callee has a single tvar, and `Def::proj` asserts.
- `Rho`/`Rule`/`Fire` mirror `Pi`/`Lam`/`App`; a Rule's Var binds its meta variables (`Rule::meta`), which matching determines.
  `rule I (dom)* (meta): …` is sugar for `anx lam I (dom)* = rl (meta): …`: the curried Lams make a family that whoever uses it instantiates; their parameters are never matched.
- Meta variables never occur in a `Rho`, so the type of `r ▷ x` does not depend on the match; the frontend rejects a rule whose type mentions one, which importing it would otherwise recurse on.
- Patterns are normalized like any term (`a + a` becomes `2 * a`), which is also how they match normalized programs.
- A tuple pattern matches a non-tuple term by its projections, since a tuple of metas is often η-collapsed in the term (`core.wrap.add m x` for a Var `x`).
- The Rule of `rule I …` carries the sym `I`, so every instance of the family keeps that name.

## Analysis and RWPhase (`phase.cpp`)

- `Analysis` iterates sparsely: `touch()` records `curr_mut()` as dirty; a sparse round replays the lattice (skipping mutable keys) and drains the dirty muts in `GIDLt` order; only a quiet *full* round certifies the fixed point, and `finalize()` runs only in full rounds.
- A Lam is *unknown* if it occurs other than as an App's callee, else *known*; an escaping Lam is unknown, but not vice versa (branch targets).
  Say "unknown", not "escaping", for what `Analysis::find_unknowns` finds.
- `Analysis::unknown` pins an unknown Lam's whole var besides its projections, because `known_edge` writes `var ↦ tuple` too.
- `lattice()` silently creates a fresh ⊤; without that, every `pin()` would force dense rounds.
- `lattice_force` deliberately seeds `map()` too.
- Analysis rounds run under `World::lenient()`, so optimistic substitutions may build ill-typed dependent terms; the final `RWPhase` rewrite stays strict and is the soundness check.
  If a phase throws "not assignable" only under `-p opt`, suspect analysis-time partial substitution.
- Every `RWPhase` coerces at checking positions (App argument, Tuple ops, Lam body); Variants stay opaque to coercion on purpose.
  Its η-wrapper of a direct-style function has the filter `tt`, since no backend calls such a function.
- Annexes are imported lazily from `Driver::library()`; an Axm or a non-Lam mutable annex is opaque to phases, and annex Lams become ordinary program Lams.
  A phase never alters an opaque annex; an opaque `Axm` whose type mentions what a phase rewrites gets `RWPhase::retype`.
- `PhaseMan` calls `Phase::release()` after `run()` to free the `RWPhase`'s other `World`, which halves `vgg16`'s peak memory; a phase run by hand keeps it, as `split_apply.cpp` and `nvptx.cpp` read `new_world()` afterwards.
- Never test "is new" with `&def->world() == &X`.
- Gap: `Rewriter::rewrite` recurses along operands and into Lam bodies, so a long memory chain overflows the stack: with 8 MiB, a Release build's `-p opt` dies in `mem::EscapeAnalysis` on one Lam with 2500 pairs of `mem.load` and `mem.store`, but not on one with 2000.
  The chains of Lams that nest by their first mention add up: 200 nested `yield`s, whose records `mach.heap` fills, overflow it in `mach.short_circuit` although each Lam is short.
  `ulimit -s unlimited` helps.
- An immutable annex is not opaque: `btensor.Sched = [vdim unroll: Nat]` is hash-consed with every `«2; Nat»`, which no phase rewrote while it was.

## Dumper (`dump.cpp`)

- It stays one file; a split into `dump/` was tried and cost about 290 lines for nothing.
  "Simplify" is measured in net lines.
- It is a single demand-driven pass that returns strings: the first mention of a Def declares it, and a declaration joins its block once its text is complete, so all it needs precedes it.
  Don't bring back a schedule: a second pass has to predict what the printer will mention, and most state then only keeps the two in agreement.
- Everything in the scope of a binder is spelled before the binder itself, so only what is mentioned gets a name or an `as`; hence an inner binder may take the plain name and leave `x_1` to the outer one.
- Spelling an operand has side effects (names, declarations), and C++ leaves the order of function arguments open: never spell two operands in one call or `std::format`, use `cat({…})`.
- A `let` goes to the outermost block that sees all it mentions, which `Scope::used` records while its text is built; a mention of a declaration that is still pending keeps it inside of that one.
  All other declarations go to the binder of their free Vars, where Tarjan's algorithm finds the `mutual` groups.
- `Dumper::prepare` only bounds the recursion depth (`dump: long chain of lets`); the output must not depend on it for correctness.
- A Nom is just `(key, op)`: don't add arguments or provenance to simplify the dumper.
- Rejected after analysis, don't re-propose: one exclusive `DefMap<Place>`, a binder-shape pre-pass, or a dry-run printer.
- `-o` and `--output-ast` are byte fixpoints over lit (`test-roundtrip`): plain names are picked in the order of mention, and traversal is structural (never pointer- or loc-ordered).
- The dumper runs on a frozen World by design: frozen queries return `nullptr`, and it must degrade gracefully.
- `extern` forward declarations are deliberately no World externals.
- Verify any change with the 5-mode byte oracle (`-o -`, `--no-opt -o -`, `--mim-typed-let -o -`, `--no-opt -a -o -`, `--no-opt --output-dot -` over all lit/extra `.mim`; stdout, stderr, and exit code) plus `test-roundtrip`.

## Native backends (`target.h`)

- `mim::Target` is all that libmim knows of a native backend: its name and `ptr_size` (`core.trait`).
  The factory `Plugin::target` creates it and the `Driver` owns it, so there is no global instance; `Driver::target` fails unless exactly one is loaded, since the docs build loads every plugin at once.
- Everything else lives in the plugin `mach`, see `plug/mach/AGENTS.md`.

## Frontend (`ast/`)

- `+ - * / %` have no built-in meaning: `a op b` desugars to `` `op (a, b) ``, and the escaped Sym includes the backtick (needed for the `--output-ast` round trip).
- Literal signs are parsed, not lexed (`f -3` subtracts); don't reintroduce sign lexing, it makes `a-1` a silent application.
- An `axm F` and a `mod F` in one scope are a redeclaration error, so an axiom cannot have child annexes under its own name.
- An `anx let` may shadow a plain declaration (`priv nom Tensor …; pub anx let Tensor = Tensor;`) but not another annex, whose flags would collide in `World::Annexes::attach`.
- Verify parser refactors by diffing `mim --output-ast -` over all lit/extra `.mim`; no lit test covers the AST stream.
