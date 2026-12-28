# clos

Typed closure conversion for MimIR.
Read the root `AGENTS.md`, `src/mim/AGENTS.md`, and `src/mim/plug/AGENTS.md` first, and `lit/AGENTS.md` before you touch a test.

`clos.mim` is the authoritative public documentation; this file repeats what it says in short and adds the implementation, the reasons, and the open problems.
If the two disagree, check the code, then fix both.
A change to a phase usually touches: the code, the phase's section in `clos.mim`, its assumption there, this file, and a case in `lit/clos`.

## Goals and ground rules

1. Be type preserving wherever possible.
2. Restrict the input as little as possible.
3. Enable the closure optimizations of FCC ([Geller et al., OOPSLA'25](https://doi.org/10.1145/3720437)); the design notes in `clos.mim` compare clos with its seven requirements.

- Correctness comes before optimal output: rather reject a program with `blame(…).bail()` than miscompile it.
- Never copy from the old `clos` plugin in the git history (`clos_conv`, `lower_typed_clos`, `clos2sjlj`, `branch_clos`); it was wrong in several places.
- `fv.h` builds on libmim's `mim::captures` (`capture.h`), which `mach` uses, too: keep clos-specific policy out of both and pass it in through `IsAtom`.
- Discuss a design change before implementing it, and prefer small, focused patches.

## Map

| Where | What |
|---|---|
| `clos.mim` | axioms (`anno`, `JmpBuf`, `RetCont`, `setjmp`, `expose`, `longjmp`, `Env`, `unsafe_cast`), the four phases, public docs |
| `src/mim/plug/opt/opt.mim`, between the `[clos_pipeline]` markers | the only pipeline; `clos.mim` shows it as a snippet |
| `phase/hoist_up.{h,cpp}` | `HoistUp`: `analyze` classifies uses, `hoist` makes the procedure's stub, `finalize` fills the bodies from a worklist |
| `phase/absclos_to_sjlj.{h,cpp}` | `AbsClosSjLj`: `rewrite_body2setjmp` for the binder, `rewrite_hoist` for the procedure |
| `phase/absclos_elim.{h,cpp}` | `AbsClosElim`, and the shape helpers `closure_type`, `closure_pack`, `closure_apply`, `isa_closure_type`, `isa_closure_packing`, `isa_closure_call` |
| `phase/lowering.{h,cpp}` | `Lowering`: `lifted_dom`, `rewrite_procedure`, `rewrite_packing`, `rewrite_clos_call`, `coerce_leaf` |
| `fv.h` | `FVAnalysis`: what to capture and lift, `sorted_free_vars` |
| `clos.h` | what the phases share: `needs_closure`, `rewrite_slots` |
| `src/mim/plug/ll/ll.cpp` | lowers `JmpBuf`, `alloc_jmpbuf`, `setjmp`, `expose`, `longjmp` |
| `lit/clos/`, `test/clos_internals.cpp` | tests, see [Tests](#tests) |

Headers are in `include/mim/plug/clos/`, sources in `src/mim/plug/clos/`.

## Pipeline

```text
optimize → … → cps.conv → affine.lower_for
         → compile.eta_conv → compile.ret_wrap → mem.add_mem
         → clos.hoist_up → [clos.absclos_to_sjlj] → clos.absclos_elim → (FCC optimizations) → clos.lowering
         → compile.lam_spec → nom_erasure … → optimize → … → ll.emit, or mach.reify, mach.lift, mach.heap, … and x86/arm.emit
```

- The block runs inside `compile.cond "clos"`, i.e. only if the plugin is loaded; without it, the backends see first-class `Cn`s directly.
- A native backend (`Driver::isa_target`) implements a `Cn` that never returns as a first-class value itself, so clos only converts functions that return; `needs_closure` (`clos.h`) alone decides this.
  `hoist_up` leaves such a lam where it is, like a `Known` one, and marks no `captured_ret`, so `absclos_to_sjlj` finds nothing to do; `absclos_elim` leaves its type alone.
  `ll` cannot jump to a `Cn` that lives in memory, so there every first-class `Cn` becomes a closure.
  If both kinds are loaded, `opt` emits only for the native one.
- `clos.lowering` is needed by all backends: none of them knows `clos.Env` or `clos.unsafe_cast`.
- `optimize` runs before clos and inlines a lam that is used once, so a closure passed to a known helper often never reaches `hoist_up`.
- `compile.ret_wrap` must run after the last `compile.eta_conv` before clos, which η-reduces its wrappers back.
- `mem.add_mem` must run before `hoist_up`, as every lam needs a memory as its first parameter.
- The three conversion phases run back to back, since `clos.anno` only comes from `hoist_up`, and later phases rely on its exact shape: every `absclos` wraps a procedure applied to its environment (or a self-recursive repack), and every `captured_ret` is a top-level slot of such an environment.
- Optimizations on the closure representation belong between `absclos_elim` and `lowering`, where environments are still values.

## Assumptions

The numbers are those of `clos.mim`, and code and tests cite them.

| # | Assumption | Established by | If violated |
|---|---|---|---|
| 1 | The program is in CPS; a returning function takes its return continuation last | `cps.conv` | `absclos_elim` blames a lam that is no `Cn` (`restrict_not_cps.mim`) |
| 2 | No lam is both a return continuation and first class | `compile.eta_conv` | `hoist_up` blames ("either Fst OR Ret"); a native backend does not need it |
| 3 | Return continuations are only called; other uses go through a wrapper | `compile.ret_wrap` | a raw `Cn` in a closure position is ill-typed |
| 4 | Every lam has a `mem.M` as its first parameter | `mem.add_mem` | `hoist_up` blames a captured memory without one; later phases assert or blame |
| 5 | A captured return continuation is used at most once and only while its binder's frame is live | not checked | see [Captured return continuations](#captured-return-continuations) |
| 6 | No polymorphic closures: environments live in `*` | `hoist_up` blames a captured type | `restrict_captured_type.mim`, `restrict_type_argument.mim`, `restrict_poly_type_only.mim`; `bug/dep_poly.mim` wants more |
| 7 | Externals are not used as first-class values | `compile.eta_conv` wraps them, except for a C function whose only use is as a value | `HoistUp::finalize` crashes on such a C function |
| 8 | No function returns a block, i.e. a `Cn` that never returns, such as `Cn [mem.M 0]` | not checked, as a callback without a result has the same type | the function counts as one that never returns, so its `return` becomes a closure |

- On 2 and 3: `ret_wrap` makes one wrapper per return continuation, so a function that both passes its `return` to a call and uses it as a value violates 2 and is rejected for `ll`.
- On 7: the signature of an external is converted like any other, so a `Cn` parameter other than the return continuation becomes a closure in its ABI; `shape.mim` and `call.mim` check such signatures.
  With a native backend, one that never returns is a pointer to its record instead (`lit/mach/emit_cont_c.mim`).

## What each phase does

Notation as in `clos.mim`: `f'` is the procedure after `hoist_up`, `f''` after `absclos_elim`, and `f'''` after `lowering`; `A'` is `A` with every `Cn` converted except the trailing return continuation.

### `hoist_up`: abstract closures

`f` with the free vars `y` becomes `clos.anno.absclos (f' (y₀, …, yₙ))`, where `f' = λ env. λ x. body` is closed and at the top level (abstract closure conversion of [Bowman and Ahmed, PLDI'18](https://doi.org/10.1145/3192366.3192372)).

- `analyze` classifies each use of a lam as `Known` (callee), `Ret` (last argument of a returning callee), or `Fst` (everything else); only `Fst` lams that are no externals are hoisted.
  A `Known` lam is copied into each procedure that calls it.
- A branch `(a, b)#i x` is transparent, also a nested one: its targets are callees, so a block that is only reached through branches stays a block.
- There is one procedure per lam, reused at every creation site (`outerlams_`).
  Inside the procedure, a site that passes on the whole environment β-reduces to the inner lam, so its `absclos` wraps no `App`: later phases recognize the self-recursive repack by that.
- What is captured is decided by `FVAnalysis` with `is_memop_res` as atom predicate:
  - free vars and extractions of vars, also those in types; if all extractions of a var are used, they are promoted to the var;
  - the result of a memory operation, as a value, because recomputing it in the closure would repeat its effect;
  - an atom that depends on the lam's own var is not free, so it is expanded into what it is computed from.
- A captured var that belongs to a returning lam or contains a memory is unpeeled into its components (`Stub::unpeeled`), so a captured return continuation always has a slot of its own, marked `clos.anno.captured_ret`.
- A `mem.M` is never captured: it maps to the procedure's own memory (`Stub::mems`); one that is nested deeper, or a procedure without a memory, is blamed.
- The environment is ordered by `sorted_free_vars`, a post-order walk of the lam, so each value comes after those its type mentions; it is a telescope if one does.

### `absclos_to_sjlj`: captured return continuations for `ll`

- `k: Cn [M, T]` becomes `RetCont T = [JmpBufPtr, Ptr0 T]`, or just `JmpBufPtr` if there is no payload (`Cn M`, `Cn [M, []]`).
- The binder allocates the payload slot and the `jmp_buf`, exposes the slot, and calls `setjmp`; tag 0 runs the original body, any other loads and frees the payload and returns through `k`.
- Inside a procedure, a wrapper of the original type stores the payload and calls `longjmp`, so all other uses of the slot keep working.
- The payload is one value: the parameters of `Cn [M, A, B]` are stored as the tuple `[A, B]` and split again, whereas the one parameter of `Cn [M, [A, B]]` stays whole.
- The phase does nothing if there is no `captured_ret`.

### `absclos_elim`: typed closures

```text
closure type   rec α. [Cn [α, A'], clos.Env]
procedure      Cn (rec δ. [[Cn δ, E], A'])                       // E: the concrete environment type
creation       (unsafe_cast f'', unsafe_cast env)
application    c a  ⇝  c#0 (c, a)
block          c as a branch target or return continuation  ⇝  λ x. c#0 (c, x)
```

- `conv_dom` is the one place that keeps the trailing return continuation raw; a lam, a `Pi`, and a procedure must all use it, or one side ends up with a closure where the other has a raw `Cn`.
- A returning callee expects a raw `Cn`, and a branch jumps to blocks, so `closure2block` wraps a closure in such a position; only the types decide.
  A callee `bs#i` over a var has no tuple to wrap and is applied as a closure.
  `rewrite_callee` rebuilds the tuple of a branch, since hash-consing may share it with a first-class use whose closures must stay.
- A self-recursive repack reuses the incoming closure (`selfclos_`); mutually recursive closures are rebuilt.
- `closure_pack` and `closure_apply` compare procedure, closure type, and argument (`Check::alpha<Check::T>`, `Check::coerce`), because `unsafe_cast` hides every mistake from the type checker.

### `lowering`: code and environment pointer

```text
closure        [Cn [l₀, …, lₖ₋₁, Ptr0 I8, A'], Ptr0 I8]          // lᵢ: the lifted free vars of A'
never returns  one more parameter Cn [mem.M 0]; callers pass ⊥   // only for ll
creation       alloc and store the environment, bitcast to Ptr0 I8; ⊥ if it is empty
procedure      loads the environment at its entry
```

- The free vars of `A'` are lifted because the void pointer hides the environment that types could refer to.
  Closure type and call site take those of the closure type's domain, the procedure those of its own argument type (`clos#1#i`); they are paired by position, so all must use `sorted_free_vars`.
- `lifted_dom` returns an α-equivalent telescope it built before (`lifted_doms_`): `Check` binds a mutable to one partner per comparison, so a `mem.store` whose type argument, pointer, and value each have their own copy is rejected.
- A creation is sequenced into the memory of the app that uses the closure (`curr_mem_`, `collect_packings`); never move it to the entry of the lam, as the captured values may come from memory operations in the body.
- The type the procedure loads is immutabilized if it is not dependent, so that load and store have the same type.
  In a dependent environment, a lifted free var takes precedence over its copy in the environment.
- An environment that is a single closure is loaded whole; split, its parts would not be lowered, because only the complete closure type is (`env_captured_closure`).

## Captured return continuations

Assumption 5 is not checked, and what happens depends on the backend.

- `ll`: an escape continuation, one-shot and downward only.
  A later use is a `longjmp` into a dead frame, which may even seem to work.
- `x86` and `arm`: a `Cn` as a value is the address of a record, and a jump to it restores the stack pointer and the callee-saved registers, so leaving any number of frames, also of a recursion, needs no `setjmp` (see `../mach/AGENTS.md`).
  If the return continuation may outlive its frame, `mach.reify` and `mach.heap` move the record to the heap, and it can even run several times.
  They need to know all callers of the binder: if it is an external or a closure itself, a late use crashes or silently gives a wrong result.
- `bug/escaping_return.mim` asks for a diagnostic of the obvious cases.

## Pitfalls

- The type of a procedure cannot carry `captured_ret`, so `AbsClosSjLj` records the slots per procedure (`retslots_`).
- An environment type has four shapes: a single value is the environment itself, several are a Sigma, a mutable Sigma if dependent, or an `Arr` if all types are equal (two captured returns of one type!).
  Whatever rebuilds such a type goes through `rewrite_slots`, which handles all four.
- So `num_projs()` of an environment is not the number of captures: a single captured closure has 2.
- `HoistUp::lookup` and, inside `lifted_dom`, `Lowering::lookup` shadow (`RWPhase::lookup_shadowed`): a scope that binds a var hides all outer mappings of defs that depend on it.
  Without this, a copied `Known` lam reads the procedure's environment instead of its own parameters, and an `Idx n` that an outer scope has rewritten keeps the wrong `n`.
  It costs a `has_free_vars_in` per scope on every miss, so `Lowering` only does it while `lifting_`.
- A def of the old world, also a type such as `sig->type()`, must go through `rewrite` before it becomes part of a new def; otherwise, it crashes much later.
- `World::var` returns the inhabitant if a type has only one (`[]`, `Idx 1`): use `isa<Var>()`, not `as<Var>()`, on the var of a new mutable.
- `core::strip_mem_ty` also drops every `[]`; use `AbsClosSjLj::payload_type` for the payload of a return continuation.
- MimIR η-reduces a tuple of all projections of a value to that value and collapses 1-tuples, so do not expect a tuple you built to still be one.

## Reading a failure

| Message or symptom | Look at |
|---|---|
| "should have made sure that every lam is either Fst OR Ret" | assumption 2: `return` both passed on and used as a value |
| "only the `clos.anno.absclos` annotation should have survived" | `captured_ret` reached `absclos_elim`, i.e. sjlj was skipped |
| "does not accept the passed environment" | value and type of the environment disagree: `rewrite_procedure`, `conv_dom` |
| "does not match the argument type … of closure type" | the domain was converted in two different ways |
| "closure types lift different free variables" | see lifting in [Open problems](#open-problems) |
| `ll`: "unhandled def of type `Nat`"; native: "cannot coerce … to `I64`" | [dynamic `Idx`](#open-dynamic-idx-in-environments-and-payload-slots) |
| `ll`: "neither the entry nor a basic block of …" | a function uses values of an enclosing one: `compile.static_arg_opt`, see [Open problems](#open-problems) |
| segfault in `HoistUp::finalize` | a C function used as a value |
| `clang`: "expected type" in a `.ll` | the clang is too old for `trunc nuw` (18 is), no bug of clos |
| right at `-O0`, wrong at `-O2` | [`clos.expose`](#workaround-closexpose) |

- `-VVVV` logs every phase, so the last launched one is the culprit; dump its input first.
- `bail()` throws: under gdb, `catch throw` and `bt` show which phase built the offending def.
- Locations can mislead: a hash-consed literal or type keeps the location of its first creation.

## Workaround: `clos.expose`

TODO: `clos.expose` only works around an LLVM bug (llvm/llvm-project#57110) that miscompiles an escape with a payload at `-O2`.

- LLVM's CFG has no edge for the second return of `setjmp`; neither has MimIR's memory model.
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
- For the same reason, no MimIR phase may turn the slot into one that does not escape (`mem.heap2stack`, `mem.seo`, or the TODO to make it a stack slot), or the load after `setjmp` may be folded.
- Replace it once `mem` has volatile memory operations: load the payload volatile (a `load volatile` alone fixed the reproducer with clang 20 and 22), then delete the axiom, its call, its `ll` case and the `LL` lines.
- Remove it once every LLVM version MimIR supports is fixed, i.e. the reproducer returns 42 at `-O2`; keep the `-O2` build of `sjlj.mim`.

## Open: dynamic `Idx` in environments and payload slots

Undecided, to be settled with the main developer: which dependent types an environment (and a payload) may have, and which phase legalizes them.

- A dynamic `Idx` is not expected to reach clos, but nothing enforces that yet.
  So the cases `dep_env_telescope`, `dep_implicit` (`dep.mim`) and `sjlj_dependent_payload` (`sjlj.mim`) depend on `n` only through packs (`mem.Ptr0 «n; I32»`); with an `Idx n` they failed in `ll` with "unhandled def of type `Nat`".
  `bug/dep_dependent_pair.mim` captures an `Idx n` and fails that way.
- The native backends run `core.legalize_dyn_idx`, which rejects `bug/dep_dependent_pair.mim` and the cases `dep_arg_dependent_result` and `dep_telescope_arg` of `dep.mim` with "cannot coerce"; `dep_returned_dependent` fails likewise in `mach.legalize`.
  So `dep.mim` has no native legs.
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

## Open problems

`bug/` holds a reproducer for most of them, with its cause in a `TODO(clos)` line.

- **Dead frames:** see [Captured return continuations](#captured-return-continuations).
- **C function as a value:** if the only use of an `extern` without a body is as a value, also inside its own η-wrapper, `compile.eta_conv` leaves it bare, and `hoist_up` tries to hoist a lam without a body.
  With a second use, it gets a wrapper and works.
- **Unchanged closure argument:** a recursive function that passes a closure argument on unchanged compiles on no backend.
  `compile.static_arg_opt`, which runs in `optimize`, drops the parameter, so the function uses a var of an enclosing one; without that phase, all backends compile it.
- **Lifting does not commute with substitution:** `Two (a, b)` lifts two vars, `Two (n, n)` one, `Two (n, 8)` one, and `Two (q#0, q#1)` the pair `q`.
  If a closure, or a pointer to one, meets a type that lifts other vars, `Lowering::coerce_leaf` rejects it (`restrict_lifted_vars*.mim`, `bug/nested_types.mim`, `bug/existential.mim`).
  This also hits valid programs, e.g. a closure that captures only `n` and `k` and takes a `mem.Ptr0 (Two (n, k))`.
  A workaround is to bind the var in the closure type itself: `Cn [mem.M 0, n: Nat, mem.Ptr0 «n; I32», …]`.
- **Pairing by position** also assumes that substituting the environment does not normalize the argument type into another shape, e.g. `clos#1#0 + clos#1#1` with the environment `(n, 0)`.
- **Leaks:** nothing frees an environment unless `mem.heap2stack` or `mem.free_locals` catches it; a `gc_malloc`-like axiom is meant to hand the rest to a runtime.
  A payload slot is freed only on the `longjmp` path.
- **Stack:** each return through a wrapped closure is a nested call, and with `ll` so is each iteration of a loop through closures, unless clang turns it into a jump, which it does from `-O1` on.
  On a native backend, a call that passes its own `return` on is a jump, so such a loop runs in constant stack (`native_closure_loop`), as does one through a `Cn` that never returns (`native_cont_loop`).
  It still nests if the callee may access the frame, e.g. an environment that `mem.heap2stack` put there.
- **Lambda lifting:** `Known` lams are copied instead of lifted, and `eta_conv` gives each first-class use its own wrapper, so the reuse of one procedure per lam rarely applies (`bug/one_procedure.mim`).
- `isa_closure_type` only looks at the second component.
- Raw continuations whose *type* still becomes a closure type (implicit axiom arguments, pointees) are not audited.
- Not caused by clos: `bug/direct_style.mim` (`cps.conv`), `bug/dep_nested.mim` (`mem.scalarize`, the type checker), `bug/extern_signatures.mim` (`mem.scalarize`).

## Tests

Run `scripts/lit.sh clos/`, or one file with `cd lit && ../scripts/probe.sh clos/<file>.mim`; the unit tests of `fv.h` are `mim-clos-internals-test`.

| File in `lit/clos/` | Covers |
|---|---|
| `env`, `call`, `memory`, `rec` | captures, calling conventions and externals, closures in memory, recursion and loops |
| `branch`, `branch_values` | blocks that stay blocks, closures among branch targets |
| `sjlj` | captured return continuations with `ll`, also at `-O2` |
| `native` | the same on `x86` and `arm`, which also handle every other `Cn` that never returns; checks that no `setjmp` is left |
| `dep`, `dep_shape`, `dep_codomain`, `dep_returned_closure` | dependent types; the last three are only compiled |
| `shape` | signatures, only compiled |
| `restrict_*` | input that breaks an assumption or limitation must give a diagnostic |
| `examples/` | whole programs with a `main`, checked by their exit code |
| `bug/` | open bugs, `XFAIL: !roundtrip`, so a fix shows up as an unexpected pass; then move the test to a topic file (`escape` and `escape_over_mem` pass by now) |

- A change to captured returns or environment types needs both `sjlj.mim` and `native.mim`, with one case per environment shape.
- The native legs only run on the host's backend; `--param qemu=arm` runs them on `arm`, but skips legs that need libm.
- A runtime case is an `extern` named `<file>_<case>` with the signature of `main` without `argv`; its helpers need no prefix.
  `<file>.c` calls it with the `argc` values of its `// OUT:` line through `RUN` from `driver.h`.
  Only C calls the cases, so the optimizer cannot inline one into another; data that MimIR must not see comes from C, too.
- Make sure the closure survives `optimize`: pass it to an `extern` helper or through memory, and note that a trivial or once-used local function is inlined, which may silently remove the capture under test.
- Check positively that a closure was built, e.g. a procedure whose first parameters are `core.Ptr (I8, 0)` and `core.M 0`; `CHECK-NOT: clos.anno` alone also passes if there was nothing to convert.
- Lam names often get lost (`bug/lost_names.mim`), so anchor a check on a parameter name that is unique in the file.
- `%if native` legs do not run on every host; keep something in the file that does, or the test passes without testing anything.
- The type checker rejects the dumped `mem.store` of `dep_codomain` and `bug/dep_nested`, so both are `UNSUPPORTED: roundtrip`.
- Do not name a test after a plugin: a `mem.mim` next to it shadows `plugin mem;`.
- For a regression, confirm that the new test fails without the fix.
