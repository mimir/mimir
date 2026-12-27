# clos

Typed closure conversion for MimIR, written from scratch.
Read the root `AGENTS.md`, `src/mim/AGENTS.md` and `src/mim/plug/AGENTS.md` first; this file only adds what is specific to clos.

## Goals

1. Be type preserving wherever possible.
2. Make as few restrictions on the input as possible.
3. Enable the closure optimizations of FCC ([Geller et al., OOPSLA'25](https://doi.org/10.1145/3720437)).

Correctness comes before optimal output: the current milestone is to make as many `lit/clos` tests pass end to end as possible.

## Ground rules

- Never copy code or ideas wholesale from the old `clos` plugin this one replaced; it was wrong in several places.
  Reading it in the git history for comparison is fine (e.g. its `FreeDefAna`), reusing its phases (`clos_conv`, `lower_typed_clos`, `clos2sjlj`, `branch_clos`) is not.
- `include/mim/plug/clos/fv.h` (`FVAnalysis`) and `ex.h` (`EXAnalysis`) are generic helpers that other MimIR code is meant to reuse.
  Keep clos-specific policy out of them; customize them from the outside, e.g. through the `IsAtom` predicate.
- Discuss design changes before implementing them; prefer small, focused patches.

## Pipeline

clos is part of the default pipeline: `_default_compile` in `src/mim/plug/opt/opt.mim` runs it inside `compile.cond "clos"`, i.e. only if the plugin is loaded.
There is no separate reference pipeline; change the clos block in `opt.mim` instead.

```text
optimize → … → cps.conv → affine.lower_for
         → compile.eta_conv → compile.ret_wrap → mem.add_mem
         → clos.hoist_up → clos.absclos_to_sjlj → clos.absclos_elim → (FCC optimizations) → clos.lowering
         → compile.lam_spec → nom_erasure … → optimize → … → ll.emit
```

- The general-purpose optimizer runs at the start of the default pipeline, before clos: a lam that is used only once is inlined, so a closure passed to a known helper often never reaches `hoist_up`.
- `compile.ret_wrap` must run after the last `compile.eta_conv` before clos, which η-reduces its wrappers back.
- `mem.add_mem` must run before `hoist_up`: every lam is assumed to have a memory as its first parameter.
- The three conversion phases run consecutively, in this order, with nothing in between: later phases rely on the exact annotation shapes earlier ones produce.
- Optimizations on the closure representation (FCC) belong between `absclos_elim` and `lowering`, where environments are still values.
- The clos block sits after `cps.conv`/`affine.lower_for` and before `compile.lam_spec` and type legalization.

## Assumptions

| # | Assumption | Established by | Consequence if violated |
|---|---|---|---|
| 1 | The program is in CPS; a returning function takes its return continuation last | `cps.conv` | phases misclassify lams |
| 2 | All reachable lams are mutable | | `hoist_up`, `absclos_elim` blame |
| 3 | No lam is both a return continuation and first class | `compile.eta_conv` | `hoist_up` blames |
| 4 | Return continuations are only called; other uses go through a wrapper | `compile.ret_wrap` | raw `Cn` in a closure position is ill-typed |
| 5 | Every lam has a `mem.M` as its first parameter | `mem.add_mem` | `hoist_up` blames a captured memory without one; sjlj and lowering cannot sequence memory |
| 6 | A captured return continuation is used at most once and only while its binder's frame is live | not checked | `longjmp` into a dead frame |
| 7 | No polymorphic closures: environments live in `*` | `hoist_up` blames a captured type | `restrict_*.mim` expect the diagnostic; `bug/dep_poly.mim` is `XFAIL` |
| 8 | Externals are not used as first-class values | not checked | `absclos_elim` changes extern ABIs; `call.mim` (`call_eta_wrapper`, `call_extern_first_class`) and `shape.mim` check extern signatures |
| 9 | `clos.anno` only comes from `hoist_up` | phase order | `absclos_to_sjlj`/`absclos_elim` blame |
| 10 | No function returns a block, i.e. a `Cn` that never returns, such as `Cn [mem.M 0]` | not checked | the function counts as never returning; `ll` rejects the call |

`clos.mim` documents these with the phases that rely on each; keep both in sync.

## Phases and representations

### `hoist_up`: abstract closures

- A lam's uses are classified as `Known` (callee), `Ret` (return position) or `Fst` (first class); only `Fst` lams are hoisted.
  `Known` lams are copied into each procedure that calls them (lambda lifting is open).
- A branch `(a, b)#i x` is transparent: its targets count as callees, also in nested branches, so a block that is only reached through branches stays a basic block.
- A hoisted lam `f` becomes `clos.anno.absclos (f' env)`, where `f' = λ env. λ x. body` is closed and top level (Bowman & Ahmed's abstract closure conversion).
- Externals are never hoisted.
- One procedure per lam, reused at every creation site (`outerlams_`).
- Environment selection uses `FVAnalysis` with `is_memop_res` as atom predicate:
  - free vars and var extractions, following types, minimized by `EXAnalysis` covering (all extractions of a var promote to the var);
  - results of memory operations (an extract of a non-var-rooted value whose type contains `mem.M`) are captured *as values*, never recomputed inside the closure, because recomputing would repeat their effect;
  - an atom that depends on the analyzed binder's own var is expanded into what it is computed from;
  - the free vars of an atom's type are captured too.
- A `mem.M` is never captured: a captured var that contains a memory or belongs to a returning lam is unpeeled into its components, memory components are dropped, and inside the procedure they map to the procedure's own memory.
  A memory nested deeper, or a closure without its own memory, is blamed.
- A captured return continuation gets its own environment slot and is wrapped in `clos.anno.captured_ret`.
- The environment is a telescope in the order of `FVAnalysis::sorted_free_vars`: a post-order walk of the lam, so each free var comes after those its type mentions.
- An environment whose type is not in `*` (a captured type) is blamed (assumption 7).
- `HoistUp::lookup` shadows: a scope that binds a var hides all outer mappings of defs depending on it.
  Without this, a copied `Known` lam reads the procedure's environment instead of its own parameters.

### `absclos_to_sjlj`: captured return continuations

- A captured return continuation `k: Cn [M, T]` becomes `RetCont T = [JmpBufPtr, Ptr0 T]` (just `JmpBufPtr` if `T = []`, i.e. for `Cn M` and `Cn [M, []]`; `sjlj_payload_none`, `sjlj_payload_unit`).
- Its binder allocates a payload slot and a `jmp_buf`, exposes the slot (see [Workaround: `clos.expose`](#workaround-closexpose)), calls `setjmp`, and on a non-zero tag loads and frees the payload and returns through `k`.
- Inside a procedure the slot is replaced by a wrapper of the original type that stores the payload and `longjmp`s, so other uses keep working.
- The slot holds the payload as one value: several payload parameters (`Cn [M, A, B]`) are stored as the tuple `[A, B]` and split again after the load, while a single tuple-typed parameter (`Cn [M, [A, B]]`) stays whole (`sjlj_payload_two`, `sjlj_payload_tuple` in `sjlj.mim`).
- This is an escape continuation (one-shot, downward only); escaping uses are not checked (assumption 6).

### `absclos_elim`: typed closures

- Closure type: `rec α. [Cn [α, A'], clos.Env]`.
- Procedure: `Cn (rec δ. [[Cn δ, E], A'])` with the concrete environment type `E`.
- Creation: `(unsafe_cast f'', unsafe_cast env)`; application `c a` ⇝ `c#0 (c, a)`.
- A branch only jumps to blocks: every closure among its targets, also in nested branches, is replaced by a fresh block `λx. c#0 (c, x)`.
  A callee `bs#i` over a variable has no tuple to wrap and is applied as a closure.
- The return continuation of a returning callee (extern, lam or closure) stays a raw `Cn`, so a closure passed there is wrapped in such a block, too (`closure2block`).
  Only the types decide: a lam in `Ret` position and a binder's own return continuation are raw already.
  The callee then returns into a block that calls the closure, which costs one stack frame per such return.
- `A'` converts every `Cn` to a closure type except the trailing return continuation, which stays a raw `Cn`.
  Every place that converts a lam's domain must use `conv_dom` so this rule is applied identically (procedure, lam type, `Pi` rewrites).
- `closure_pack` and `closure_apply` check that procedure, closure type and argument agree (`Check::alpha<Check::T>`, `Check::coerce`) instead of trusting the casts.
- A self-recursive call reuses the incoming closure.
- `unsafe_cast` is declared over `*`; closures over types are out of scope (assumption 7).

### `lowering`: fat pointers for `ll`

- Closure = `(code, env: Ptr0 I8)`.
- Code signature: `[lifted free vars…, env: Ptr0 I8, arguments…]`, plus a dummy `Cn [mem.M 0]` return continuation if the closure never returns.
  The free vars of the argument type are lambda-lifted because the casts hide the environment that types could refer to; closure type, procedure and call site must lift the same vars in the same order.
  Closure type and call site take `sorted_free_vars` of the closure type's domain, the procedure of its own argument type (`clos#1#i` instead of context vars); the walk pairs them by position, as `absclos_elim` checks both types to be α-equivalent after substituting the environment.
- `lifted_dom` maps the lifted free vars to its own Vars and binds their roots in its scope; while it runs, `Lowering::lookup` shadows exactly like `HoistUp::lookup`.
  Otherwise a def such as `Idx n` that the enclosing lam had rewritten already would be found in an outer scope and keep the concrete `n` (`dep_shape.mim`, `dep_codomain.mim`).
  Shadowing costs a `has_free_vars_in` per scope on every miss, so outside `lifted_dom` lowering uses `RWPhase::lookup`.
- `lifted_dom` builds each lifted telescope once and returns an α-equivalent one it already built (`lifted_doms_`).
  `absclos_elim` creates a fresh closure type per occurrence and a procedure gets its own signature, but `Check` binds a mutable with a Var to a single partner per comparison, so a `mem.store` whose type argument, pointer and value each had their own copy failed.
  `mem.scalarize` later gives an extern's signature its own copy again, which is harmless while at most two copies meet.
- Environments are `mem.alloc`ed at creation and never freed (a GC is planned).
  An empty environment is not allocated: the pointer is `⊥` and the procedure loads nothing.
- A closure creation is sequenced into the memory of the app that uses the closure; that app then receives the memory after the stores.
  Never hoist creations to the lam's entry: environment values may depend on memory operations in the body.
- The procedure loads its environment at entry; the environment type is the immutabilized form when it is not dependent, so that pointer cast, load and the creation's store have the same type.
  For a dependent environment, a lifted free var takes precedence over its copy in the environment.
- A single captured value is the environment itself (singleton tuples collapse), so `num_projs()` of the environment is not the number of captured values: a single captured closure has 2.
  `rewrite_procedure` therefore loads a closure-typed environment as one value; split, its parts `Cn [α, A']` and `clos.Env` would not be lowered, because only the whole closure type is (case `env_captured_closure` in `env.mim`).
- A call to a closure that never returns passes `⊥ : Cn [mem.M 0]`; `ll` emits `call void` followed by `unreachable`.
- `ll` lowers `clos.JmpBuf` (to `i8`), `alloc_jmpbuf`, `setjmp`, `longjmp` and `expose` itself; `clos.Env` and `clos.unsafe_cast` must not reach `ll`.
- `JmpBuf` is an opaque `anx nom`; as a non-Lam annex it survives `nom_erasure`.

## Known limitations

- No escape check for captured return continuations.
- Every iteration of a loop through closures is a nested `call`, so the stack grows linearly.
- Environments are leaked on purpose: `mem.heap2stack` and `mem.free_locals` catch some, and a `gc_malloc`-like axiom is meant to hand the rest to the runtime.
- A payload slot is freed only on the `longjmp` path of its binder; a normal return through the original return continuation leaks it.
- Pairing lifted free vars by position assumes that substituting the environment does not normalize the procedure's argument type into a different shape, e.g. `clos#1#0 + clos#1#1` with the environment `(n, 0)`; then the two sides lift different numbers of vars.
- The load of a payload after `clos.setjmp` is sequenced on the memory of `setjmp`, not on the `store` before `longjmp`: MimIR's memory model has no edge for the second return of `setjmp` either, just like LLVM's.
  It is only safe because the slot escapes (into the environment and `clos.expose`); a phase that turns the slot into a non-escaping one (`mem.heap2stack`, `mem.seo`, or the TODO to make it a slot) may fold the load just like LLVM's DSE.
- Lifting does not commute with substitution: `Two (a, b)` lifts `a` and `b`, but its instance `Two (n, n)` only `n`, and an instance with a literal lifts nothing for it.
  If a closure, or a pointer to one, meets an expected type that lifts other vars, `Lowering::coerce_leaf` reports "closure types lift different free variables" (`restrict_lifted_vars.mim`, `restrict_lifted_vars_mem.mim`, `bug/nested_types.mim`, `bug/existential.mim`).
  The same happens to a pair: `Two (q#0, q#1)` lifts `q` once, but a parameter of type `Two (a, b)` two vars.
  A workaround is to bind the var in the closure type itself, e.g. `Cn [mem.M 0, n: Nat, mem.Ptr0 «n; I32», …]`.
- `Known` lams are duplicated instead of lifted.
- Externals used first class and closures taking type arguments are unsupported.
- Raw continuations whose *type* still gets converted to a closure type (implicit axiom arguments, pointees) are not audited yet.

## Workaround: `clos.expose`

TODO: `clos.expose` only works around an LLVM bug (llvm/llvm-project#57110) that miscompiles an escape with a payload at `-O2`.

- LLVM's CFG has no edge for the second return of `setjmp`.
  If the payload slot has not escaped and only `longjmp` follows its store, DSE deletes the store and InstCombine folds the load after `setjmp` to `undef`.
  clang 20 and 22 are affected, gcc is not.
  LLVM 20 (`5b0f4f2`, "[BasicAA] Treat returns_twice functions as clobbering unescaped objects") fixed only the load side.
- Reproducer without MimIR, wrong at `-O2` (`opt -passes='inferattrs,dse,instcombine'` on its IR shows the passes):

  ```c
  #include <setjmp.h>
  #include <stdlib.h>

  int main(void) {
      int* p = malloc(sizeof *p);
      jmp_buf jb;
      if (setjmp(jb) == 0) {
          *p = 42;
          longjmp(jb, 1);
      }
      return *p; // must be 42
  }
  ```

- `absclos_to_sjlj` exposes the payload slot right before `clos.setjmp`, and `ll` emits `call void asm sideeffect "", "r,~{memory}"(ptr)`, which produces no instruction.
  Once the slot has escaped, LLVM must assume that `_setjmp` and `longjmp` access it.
  An escape without a payload has no slot and needs nothing.
- The pieces: the axiom in `clos.mim`, its call in `AbsClosSjLj::rewrite_body2setjmp`, its case in `Emitter::emit_mem` (`ll.cpp`), each code site marked with a `TODO(clos)` that points here.
  `sjlj.mim` runs every case in an `-O2` build too, and its `LL` lines check that the `asm` comes right before `_setjmp`.
- Replace it once `mem` has volatile memory operations: load the payload volatile (a `load volatile` alone fixed the reproducer with clang 20 and 22), then delete the axiom, its call, its `ll` case and the `LL` lines.
- Remove it once every LLVM version MimIR supports is fixed, i.e. the reproducer returns 42 at `-O2`; keep the `-O2` build of `sjlj.mim`.

## Open: dynamic `Idx` in environments and payload slots

Undecided, to be settled with the main developer: which dependent types an environment (and a payload) may have, and which phase legalizes them.

- A dynamic `Idx` is not expected to reach clos, but nothing enforces that yet.
  So the cases `dep_env_telescope`, `dep_implicit` (`dep.mim`) and `sjlj_dependent_payload` (`sjlj.mim`) depend on `n` only through packs (`mem.Ptr0 «n; I32»`); with an `Idx n` they failed in `ll` with "unhandled def of type `Nat`".
  `bug/dep_dependent_pair.mim` captures an `Idx n` and fails that way.
- `lowering` allocates an environment with the creator's type (`rewrite_packing`: `w.call<mem::alloc>(Defs{env->type(), …}, …)`), e.g. `[Nat, Ptr «n; I32», Idx n]` with a runtime `n`.
  `absclos_to_sjlj` allocates the payload slot of a `return: Cn [mem.M 0, Idx n]` as `Idx n`.
- `core.trait.size` (`normalize_trait` in `src/mim/plug/core/normalizers.cpp`) sizes `Nat` as 8 but an `Idx` only with a literal size (`Idx::isa_lit`), so the size of `Idx n`, and of every Sigma containing it, stays unevaluated.
  This is not specific to clos: `mem.malloc (Idx n, 0) m (core.trait.size (Idx n))` fails the same way without closures.
- Everything else already treats a dynamic `Idx` as 64 bits: `Idx::size2bitwidth` of a non-literal size is 64, `ll` emits `i64`, `core.legalize_dyn_idx` (only in the native `x86` and `arm` pipelines) turns it into `I64`, and `ll` emits the procedure's environment telescope as a struct.
  Only the byte count is missing.
- Latent hazard: the creation stores with the creator's type while the procedure loads its own environment telescope, and both have the same layout only while `n` stays dynamic.
  If a phase after `lowering` inlined or specialized the creator with a literal `n`, store and load would disagree (`Idx 9` is `i4`); a non-dependent environment uses identical types on both sides for this reason (see `lowering` above).
- Options, none chosen yet:
  1. core: `core.trait.size` and `core.trait.align` of a dynamic `Idx` are 8, like `Nat`, e.g. `Idx::isa` with `Idx::size2bitwidth(const Def*)` instead of `Idx::isa_lit` in `normalize_trait`.
     Consistent with `size2bitwidth` and both backends, small, and it also fixes the closure-free case; it leaves the hazard, and it has not been tried yet.
  2. clos: a fixed layout: replace each dynamic `Idx` in an environment or payload type by `I64`, convert with `core.conv.u` at the store and back after the load.
     Robust against later specialization and no core change; it touches the creation, the procedure's load (including the precedence of lifted vars), and the sjlj slot and its wrapper.
  3. pipeline: run `core.legalize_dyn_idx` before `ll`.
     `dep_env_telescope` then passes (a `malloc` of 24 bytes, expected exit codes), but `legalize_dyn_idx` itself fails on `dep_implicit` and `sjlj_dependent_payload` ("cannot coerce `[eta_return, _]` to `I64`" in `RWPhase::reshape`, also under `-p x86`), and it changes the `ll` output of every dynamic `Idx`.
     A prototype that runs it before `clos.hoist_up` and lets `LegalizeIdx::coerce_leaf` convert between two literal sizes fixes `bug/existential.mim` and `bug/nested_types.mim`, but `dep_codomain.mim` then recurses endlessly in `ll`.
  4. a legalization phase before clos, like the monomorphization clos already requires, that removes dynamic `Idx` (or whatever dependent types environments must not have) from captured values; it would add an assumption to the table above.

## Tests

- lit: `lit/clos/`; every test runs the default pipeline (`// RUN: %mim -p opt %s …`) and loads the plugin with `plugin clos;`.
  One file per topic: `env`, `call`, `branch` (blocks that stay basic blocks), `branch_values` (closures among branch targets), `sjlj`, `dep`, `memory`, `rec`,
  and `shape` (only compiled, not run); `dep_shape` and `dep_codomain` are compiled only, because they capture an `Idx n` with a runtime `n` (see *Open: dynamic `Idx`*), and so is `dep_returned_closure`; `restrict_*.mim` expect a diagnostic for input that breaks an assumption or hits a limitation above, not a crash or a silent miscompile.
  `examples/` holds whole programs (`adder`, `compose`, `counter`, `early_exit`, `map`) with their own `main`, checked by their exit code.
  Run them with `scripts/lit.sh clos/` or one file with `cd lit && ../scripts/probe.sh clos/<file>.mim`.
  Do not name a test file after a plugin: a `mem.mim` next to the test shadows `plugin mem;` when `mim` runs in that directory.
- Each case of a runtime test is an `extern` named `<file>_<case>` with the signature of `main` without `argv`.
  Its helpers need no prefix, only a descriptive name that is unique in the file, because every test file is its own program and several cases may share a helper.
  The C driver `<file>.c` calls every case with the `argc` values of its `// OUT:` line through `RUN` from `driver.h` and prints `<case> <result>…`,
  which FileCheck matches with `--match-full-lines`. Only C calls the cases, so the optimizer cannot inline one case into another,
  and cases that need data MimIR must not see (a runtime `n`, arrays) get it from a C wrapper of the same name.
  IR checks are `CHECK-DAG` lines, one per expected procedure; the RUN line forbids leftovers with `--implicit-check-not` (`clos.anno`, `clos.Env`, `clos.unsafe_cast`, and `clos.setjmp` where no case escapes).
- `bug/` holds one reproducer per open bug, marked `// XFAIL: !roundtrip` (roundtrip modes ignore RUN lines), so a fix shows up as an unexpected pass.
  A `// TODO(clos):` line below the description says what goes wrong, and says so when the culprit is another phase; move the test back into a topic file together with the fix.
  The type checker rejects the dumped `mem.store` of `dep_codomain` and `bug/dep_nested`, so both fail in `roundtrip=mim` and are `UNSUPPORTED: roundtrip`, `bug/dep_nested` also `XFAIL: *`.
  Only deterministic failures are marked `XFAIL`.
- The optimizer runs before clos, so build each input such that the closure under test survives it (e.g. pass it to an `extern` helper or through memory; a trivial `extern` is still inlined).
  Check positively that a closure was built, e.g. a procedure whose first parameters are `core.Ptr (I8, 0)` and `core.M 0`; `CHECK-NOT: clos.anno` alone also passes when clos had nothing to convert.
  Lam names often get lost in the pipeline (`bug/lost_names.mim`); anchor checks on a parameter name that is unique in the file instead.
- Unit tests: `test/clos_internals.cpp` (`mim-clos-internals-test`), doctest over `FVAnalysis`/`EXAnalysis`.
  Use `clos::is_memop_res` from `hoist_up.h`, not a copy.
- MimIR η-normalizes a tuple of all projections of a value in order back to that value, and collapses singleton tuples.
  Build test inputs so that the shape under test survives normalization, or the check passes vacuously.
- For a regression, add the smallest reproducer as a unit test before fixing.

## Debugging

- Error locations can be misleading: hash-consed literals and types keep the location of their first creation (e.g. an index error reported at `anx nom JmpBuf`).
- `World::var` returns the inhabitant for a var whose type has a single value (`[]`, `Idx 1`); use `isa<Var>()`, not `as<Var>()`, on a fresh mutable's var.
- `-VVVV` logs every phase launch; dump the input of the failing phase first.
- `bail()` throws: under gdb, `catch throw` and `bt` show which phase built the offending def.
