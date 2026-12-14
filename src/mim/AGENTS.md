# libmim

Plugin-specific notes live in `plug/AGENTS.md` and below; phase-specific ones in `phase/AGENTS.md`.

## Core IR

- A `Var` has no ops: its binder sits in the `Def` union (`binder_`), so `Def::equal` needs its explicit Var branch and `Var::rebuild_` is unreachable.
  A rewriter that bypasses `Rewriter` must short-circuit Vars before falling back to `def->rebuild(...)`.
- `Def::nests` is the lg26 nesting relation and is strict: `f->nests(def)` is false for a `def` that only uses `f`'s own Var.
  Use it for scope questions instead of hand-rolled visibility checks.
- A *failing* `mim::alpha` is load-bearing: its first act is `rewire()`, which sets the ops of mutables anew in place.
  Only a ground `Def` (`Def::is_ground()`) may be rejected early.
- `Sealer::canon` returns a Def that is not stale inline and builds a `Canonicalizer` only out of line (`Sealer::rebuild`): its frame in every call cost 5% of `vgg16`.
- `Nest` computes everything eagerly in its ctor; don't reintroduce lazy or `mutable` caches.
- `Nest::Place::Late` sinks each mutable to the least common ancestor of its users already in `populate`; the late tree is the dominator tree of the reference graph, so `Nest::lca` is a plain tree walk and there is no separate dominance.
  Its `loop_depth` counts the natural loops (or sibling SCCs) that contain a Node, so a loop exit below its header is not inside the loop; the early `loop_depth` only counts recursive ancestors.
  `Scheduler` asserts a late Nest; `--output-late-nest` dumps one.
- Every `Nest` and `NestPhase` names its placement, since Late does more work and answers other questions; `Nest::Place::Early` serves the scope users: the dumper (it prints a nom inside the binders of its free variables), closure conversion, `--output-nest`, `mem.free_locals` (its "a recursive node reaches itself" puts all code after a loop, which the header dominates, inside the loop), `mem.heap2stack` (on a whole world, a closed function sinks below its only caller, so its loop depths mix in the caller's), `mem.hoist_slots` (likewise, so that a level-1 Node is a function), and `LamSpec`, whose `is_recursive` does not depend on the placement.
- `GIDHash`/`SeaHash` are measured to be good and marked `is_avalanching`; never swap in a bare multiply mix (low bits become a permutation of the gid's).
- `World::inhabitant` is about 0.13% of `vgg16`; caching singleton-ness in a `Def` bit measured as a net loss.
- The one-argument `proj(i)`/`var(i)`/`arg(i)` are deleted on purpose (a collapsed Pack makes `proj(0)` silently wrong); the `t`-variants keep theirs, since peeling a 1-tuple is the calling convention.
- `World::annex(flags)` throws when the plugin is not loaded; `World::reduce(var, arg, i)` must not guard on the whole mutable being set, since the frontend projects out of a mutable it is still filling.
- Don't mutate a mutable in place (`unset()`, re-`set()`): set it once while building it, to tie the knot for its Var and recursion, and build a new one for a changed body.
  This keeps the door open for hash-consing mutables; a phase rewrites with `RWPhase`, and a per-function step builds a new version (see `plug/mach/AGENTS.md`).
  The `Sealer` (`seal.h`) groups unsealed mutables that reference each other and, once each member `Def::is_complete()` (set, no dep with a Hole), seals the group SCC by SCC; Debug builds assert that a `Def::is_sealed()` mutable stays final.
  The frontend seals eagerly; it keeps field and constructor names per `Def::find` and moves them onto a representative once sealing forwards a type, via `CanonMap`, which re-keys after a forward; a phase keys a map by new-world mutables with it too.
  Only rewiring (`Def::rewire`, `Check::check(Seq*, …)`) and hole rewriting in `LamDecl::emit_body` still mutate in place, all before sealing; don't add more.
  `Sealer::seal_extern` declares a never-set mutable final: an `extern` declaration without body, and every copy `rewrite_stub` makes of an unset mutable.
  A dep with a Hole, even a solved one, keeps its group unsealed until `Def::rewire` sets its ops anew, which `mim::alpha` and `Check::unify` do on demand.
  Gap: nothing rewires such a mutable otherwise, so it never meets its twins, whereas the dump has canonicalized it and the re-parse merges them (`lit/hole.mim`); rewiring every unsealed mutable at the end of `File::emit` failed on the ragged `Arr` in `tensor.mim:193`.
  A solved Hole forwards to its solution like a sealed twin (`Sealer::forward`), so `Def::canon` resolves it and `Def::set` substitutes solved Holes in its ops.
  `Def::canon` hence also forwards to twins and their Vars: test its result against `Def::find` of a Var, as `World::fuse` does.
- The `Sealer` counts a Var as a reference to its binder, so an SCC is closed under the binders of its free Vars and a lower SCC is an atom.
  Each sealed SCC of type formers is hash-consed (`Sealer::dedup`): an α-invariant hash, confirmed by an isomorphism check, forwards its members and their Vars to an earlier twin via `Def::find`; kept and unset mutables are skipped.
  `Sealer::identity` decides what sealing may do: an external or annex absorbs an unnamed twin even if it came first, two named twins stay apart, and an unset or kept mutable stays out entirely.
  Only `extern let a = b;` gives one external several names (`World::Externals::alias`): hash-consing misses twins whose solved Holes nothing rewires, and the dump re-parses some types more uniformly, so merging externals automatically broke `test-roundtrip`.
  The frontend externalizes an `extern` Lam before its body completes it (`LamDecl::emit_external`), and `Externals::externalize` undoes a forward the mutable picked up before.
  Each member of a larger SCC is also a canon on its own, since a lone mutable that reaches the other members from outside is its twin (`List (Rose Nat)` in `lit/nom_sugar.mim`).
  Once complete, a mutable is hash-consed right away (`Sealer::eager`) together with the unsealed, complete mutables it reaches, without waiting for the rest of its group: a dependent type like `«i: n; Ts#i»` inside a Lam under construction would otherwise stay unsealed, and every check while building the body would compare two open copies.
  There, a Var of a Lam or of an incomplete binder is an atom, since neither refers back by an op; an op that reaches an incomplete mutable blocks, and the blocked one retries once that completes (`Sealer::blocked_`).
  A Lam is never eager and waits for its group: eager Lams re-walked the open canons of a whole program on each completion, which made `vgg16` 7.7× slower than without hash-consing.
  Continuations are no exception: identical blocks merge and var-free ones become immutable λs, so a backend splits what needs a block of its own (`DispatchNormalize`).
  A canon SCC without twin stays unsealed, since a binder whose Var it uses may complete later and pull it into a larger SCC; `eager` skips an SCC of canons, and `dedup` chains candidates by SCC and member hash, since re-registering big loop nests made `vgg16` 100× slower.
  Treating such a canon as an atom in `eager_succs` unless it uses the Var of an unsealed, non-canon binder was tried and broke 132 lit tests.
  Replacing `eager` by grouping without Var edges, sealing a complete mutable as soon as it references no unsealed one, and matching non-members that use an SCC's Vars structurally was tried and broke 287 lit tests.
  A user of a binder's Var that sealed on its own outlives the binder's forward or immutabilization: the `Importer` then meets a Var whose binder became immutable (`Rewriter::rewrite_imm_Var`), so such a user must stay re-forwardable, which is what an unsealed `eager_` canon is.
  `Sealer::hash_cons` marks every mutable on a cycle of ops (`Def::cyclic_`), which `Sealer::is_recursive` reports; for a mutable not hash-consed yet it searches the unsealed mutables, which no sealed one reaches, and is unknown if it hits an unset one.
  Within an SCC, a member on no cycle of ops is only there since Vars refer back to it, so it becomes immutable first and the rest splits again (`Sealer::hash_cons`); a mutable 1-Sigma never does, since it is a genuine 1-tuple.
  So a forward may change the node (a dependent `Arr` unrolls into a `Sigma`), `Check::coerce` compares types via `Def::find`, and a scan over refs looks through representatives (`for_each_canonical_ref`).
  A mutable may belong to the canonical SCC it was hash-consed with eagerly and to the one it was sealed with (`Sealer::scc_members_`).
  An annex is a representative too: a twin forwards to it, never the other way.
- `mim::alpha` updates a `const Def*` lvalue in place via `Def::rewire` and `Def::find`, compares by pointer, and never solves a Hole; its `Alpha` tells a settled `different()` from an `unknown()` that may still merge (`Check::is_uniform` then keeps the Sigma or Tuple).
  Sealing an SCC sets the type and ops of each member it keeps to their `Def::canon` right before they become final (`Sealer::canon_ops`), since a member may still mention a twin that this or an earlier SCC of its group forwarded; without it, about 5000 sealed mutables across lit kept stale ops after the frontend.
  Together with `World::unify` and `Def::set`, this makes `==` sound on Defs read off the graph; only a Def held in a local, member, or map across a `set` needs `mim::alpha`, `Def::find`, or a `CanonMap`.
- `Check::unify` solves Holes; it canonicalizes its operands as well and decides two `Sealer::is_settled` Defs by pointer: they reach neither a Hole nor a mutable that may still be forwarded, unless a Var of a binder that the check pairs occurs.
  Everything else (Holes, unsealed mutables) unifies structurally; a binder may meet several partners there (`Check::is_paired`), which a forward within the check re-keys.
  A Lam body is checked against its codomain instantiated with the Lam's own Var (`Def::check`); two distinct free Vars never unify, and a Hole never takes a solution that mentions the Var of a paired binder, which would escape into the other side.
  A Lam that ignores its Var becomes an immutable `World::lam` once sealed.
  `DispatchNormalize` gives each dispatch target and each return continuation of a call a kept mutable Lam with that jump as its only predecessor: it keeps one that has a single predecessor and wraps any other per occurrence, so a later RWPhase neither merges nor immutabilizes it (`Rewriter::map_stub`).
  An analysis sees the body of an immutable Lam as part of `curr_mut()`; SEO finds the old callee of a rebuilt Lam via the lattice, since the rebuilt one may be immutable already.
  Only the Sealer and `Def::rewire` immutabilize: a copy that `Rewriter` makes is a mutable like any other, so a mutable 1-Sigma stays a genuine 1-tuple in every copy (`lit/nary_index.mim`, `lit/sigma.mim`).
  `Def::rewire` must, since inference needs the immutable form of a mutable whose Hole is still open and that hence never seals (`«i: 1; «?#i; Nat»»` in `lit/type_infer_arity1.mim`).
  β commutes with substitution: `World::unfold` records each mutable that unfolding `f a` creates, and `VarRewriter` re-derives it as `(σ f) (σ a)`, which hits the cached reduct; copying it instead made `List (Rose T)` within `Rose T` and `List R` bisimilar but not isomorphic.
  Rewiring the users of a Hole as soon as it is solved surfaced type errors from intermediate inference states and gained nothing.
  `World::check_index` and `World::extract1` canonicalize the type of the index: merged mutables now compare by pointer, which skips the in-place rewire that a structural walk used to do.
  Terms (Lam, Pack, Rule) merge too, and merged binders merge their Vars (`λz.x` and `λw.y` are α-equal once `λx.x` and `λy.y` merge).
  So identical copies cannot stay apart: EtaConv η-splits a Lam with one wrapper (`EtaSplit`), and a phase that builds a fresh copy continues from its representative (`mach::BlockRewriter::fun`, `Rewriter::seal`).
  An external keeps its identity: a twin that became external or an annex after it was sealed is skipped, and a copy of an external, or of such a copy, stays out of the hash-consing (`Rewriter::map_stub`; `mach::BlockRewriter` calls `Sealer::keep_copy` itself), since `RWPhase` externalizes it only after it is sealed.
  A Var forwards with its binder, since terms outside a dependent Pi use its Var (`lit/bug/cps_dep_codom_proj.mim`); `Check::unify` compares free Vars and sealed mutables via `Def::find`.
  New Defs hold canonical ops: `World::unify` first replaces each stale op (a forwarded one, or one that reaches a forwarded mutable or Var) via `Sealer::canon`, and `Def::set` does the same.
  `Sealer::is_stale` is an inline check of `repr_`, `Def::settled_` (reaches only sealed, canonical mutables, which no later forward can change), and `Def::fresh_` (the forward epoch in which it was last found clean; it sits in padding).
  Without the epoch, rescans of unsettled ops cost about 6% instructions on `vgg16`; canonicalizing in the Def ctor instead cost about 1.5%.
  `Sealer::canon` unites each rebuilt Def with its twin, which memoizes across the nested canonicalizations, and rebuilds an App raw, since renormalizing a large regex DAG ran out of memory.
  An `Axm` is never rebuilt, since its flags identify it; a stale type of an Axm (a forwarded implicit Pi) stays and settles its users once their rebuild is a fixpoint.
  Every setter that sets the last op is `[[nodiscard]]` and yields the representative (`Def::set`, `Lam::app`, `Pi::set_codom`, …), whereas a partial one (`Def::set_op`, `Lam::set_filter`, `Pi::set_dom`) yields the mutable; hand on the result, not the mutable, whose ops still mention its own Var.
  Discard it (`std::ignore`) only where the stub already occurs in other Defs, as in a block graph built front to back, since a later `set` may still forward it; a holder that outlives the `set` reads it via `Def::find`: the AST (`LamDecl::Dom::lam_`, `PiExpr::Dom::pi_`), `Rewriter::seal`, and `BlockRewriter::fun`.
  `Decl::def()` stays the declared mutable, since diagnostics name it; `World::unify` canonicalizes it once it becomes an op.
  Merging binders makes the representative's Var names show up everywhere, so dumps show the other twin's names (`SchedT` vs. `TSched`); this is accepted, and `test-roundtrip` compares `-o` up to a consistent renaming.
  `Def::immutabilize` only detects direct self-recursion, so `alpha` on mutually recursive Sigmas `[Nat, t]`/`[s, Nat]` recurses forever.
- `Def::find` is the one union-find for all equivalences (solved Holes now; deduplicated mutables and e-classes later): it follows and path-compresses `Def::repr_`, never an op.
  A Hole still keeps its solution as its op, set once, so that `deps()`, `free_vars`, and the dumper see it.
  `repr_` costs 8 bytes per Def (≈9% peak RSS on `vgg16`/`hlo`), accepted since e-classes need it on immutables too.

## Rules (`rule.h`, `rule.cpp`)

- `World::beta` unfolds a Lam whose filter yields `tt`, even within a recursion; `core.pe.is_rec` lets a filter ask about recursion.
  Applying a Lam to its own Var yields its body only if that is a mutable or a Nom: the knot of `rec I (T: *) = e`, where `I T` is `e` itself; a function body would unroll one step per rebuild.
  The frontend gives such a type constructor a Hole as filter and solves it once its declaration group is emitted (`LamDecl::emit_filter`): `tt` unless `e` mentions `I` other than as that self-application, since unfolding `Nest [T, T]` within `Nest T` would not terminate.
  An outer level of a curried chain with filter `tt` that may be recursive waits until the chain is fully applied (`World::defers`), and the innermost filter, with all arguments substituted, decides before any level is copied; otherwise the copies' recursive calls unfold in turn (#620, `lit/bug/curried_lam_self_rec.mim`).
  A consumer that needs the Lam of such a partial application calls `World::force` (`mach::Table::collect`).
- Gap: `-p opt` on `lit/rec_filter.mim` fails the assertion of `Def::proj` that the only inhabitant of `Idx 2` is `0_1`, probably over the non-regular `Nest`; the test only runs without optimization.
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
- Annexes are imported lazily from `Driver::library()`; an Axm or a non-Lam mutable annex is opaque to phases, and annex Lams become ordinary program Lams.
  A phase never alters an opaque annex; an opaque `Axm` whose type mentions what a phase rewrites gets `RWPhase::retype`.
- Never test "is new" with `&def->world() == &X`.
- An immutable annex is not opaque: `btensor.Sched = [vdim unroll: Nat]` is hash-consed with every `«2; Nat»`, which no phase rewrote while it was.

## Dumper (`dump.cpp`)

- It stays one file; a split into `dump/` was tried and cost about 290 lines for nothing.
  "Simplify" is measured in net lines.
- A Nom is just `(key, op)`: don't add arguments or provenance to simplify the dumper.
- Rejected after analysis, don't re-propose: one exclusive `DefMap<Place>`, a binder-shape pre-pass, a `printed_deps` assertion or dry-run printer.
- `--output-ast` is a byte fixpoint over lit (`test-roundtrip`), `-o` one up to a consistent renaming of plain names: plain names are picked in output order, traversal is structural (never pointer- or loc-ordered), and only `printed_deps` are walked.
- Lams may share one Pi, so each Lam header rebinds the alias of the Pi's Var, and names through such an alias are not memoized.
- The dumper runs on a frozen World by design: frozen queries return `nullptr`, and it must degrade gracefully.
- `extern` forward declarations are deliberately no World externals.
- A mutable 1-Sigma is a genuine 1-tuple, so it is a `rec` declaration (`is_sigma1`) and a pattern keeps a Var of its type whole: inline `[T]` or a `let` of it reads back as `T` (`lit/nary_index.mim`, `lit/sigma.mim`).
- An immutable λ's body is a tail like a block's (`schedule_tail`), so its operands get `let`s in the enclosing block but the body itself is spelled out; scheduling it like any operand left a dead `let`, and inlining its operands as well could blow up exponentially on a DAG.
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
