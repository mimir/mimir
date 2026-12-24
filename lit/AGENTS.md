# lit tests

- lit runs the copies staged into `build/lit/`; build `mim_lit_tests` after editing a `lit/*.mim`, or you test a stale file.
- Run the suite with `scripts/lit.sh [FILTER...]`: it re-stages and caps memory, so a runaway `mim` dies with `std::bad_alloc` instead of taking the machine down.
- A normalizer test asserts with `let _ = refly.equiv.struc_eq (lhs, rhs);` (or `struc_ne`, `refly.check_bot`) and a plain `// RUN: %mim %s`; FileCheck is only for phase results, diagnostics, and codegen.
  Spell the expected side without the axioms under test, or it re-normalizes and the check passes vacuously.
- Top-level Lams dump in no portable order: use `CHECK-DAG` across Lams and tie a body to its header with a captured name, not `CHECK-NEXT`.
  The `eta_` prefix exists only in Debug builds: match it as `{{(eta_)?}}`.
  Likewise, names that phases or normalizers give generated Defs (e.g. regex's `take_state_*`) are Debug-only; capture such labels in assembly checks instead of matching them by name.
- `(! %mim …)` inverts valgrind's exit code too; a diagnostic test that must exit 0 follows `lit/error/warn_decl_arg.mim`.
- Never write output to `/dev/null` (hangs Windows CI); use `-` as in `lit/annex.mim`.
- A test's `main` returns at most 255 (mask a hash with `and 255`): Windows keeps all 32 bits of an exit code, and MSYS bash reports one that looks like an NTSTATUS error as 127.
- `lit.cfg.py` names the operating-system feature after Python's `sys.platform`: `system-linux`, `system-darwin`, `system-win32` (not `system-windows`).
- lit's internal shell knows neither `$?` nor `VAR=value`, so don't add more RUN lines that need the external one.
- The `ll` backend cannot emit runtime-size packs: leave `-p ll` off such tests.
- A test that also runs `-p opt -p ll` must not load `x86` or `arm` itself, as `opt` then emits for that target and `-X ll:o=%t.ll` stays unwritten.
  Outputs in `build/lit/out` outlive a run and hide such a bug locally; remove the directory to test as CI does.
- Backend-independent runs are guarded by `%if native %{ … %}` with `-p %native -X %native:o=%t.s`; `native` / `%native` select `x86` or `arm` from the host (`lit/lit.cfg.py`).
  `--param qemu=arm` (opt-in) makes them `arm` on any host: it rewrites `clang %t.s … -o %t.native` into a static cross link against `lit/qemu_rt.c` and `%t.native` into a run under `qemu-aarch64`, so keep those spellings; a leg that needs libm is `%if native-libm`.
  Keep `-p %native -X %native:o=` adjacent, since `--param x86_k=<n>`/`arm_k=<n>` (`scripts/mach_ksweep.sh`) hooks into that spelling on the matching host; `lit/x86/` uses the same pattern with the literal `x86` and `// REQUIRES: x86_64-linux`.
  `x86` emits AVX2 by default (`x86-64-v3`); a native leg of AVX-512 code (`-X x86:arch=znver4`) is `%if avx512`, a feature that `lit.cfg.py` reads from `/proc/cpuinfo` like `avx2`.
- `scripts/mach_ksweep.sh` at `k = 2` has known failures, all "needs more than 2 registers" (it skips tests that take more register arguments than `k`); compare a sweep against HEAD's failure set, not against zero.
- A FileCheck of code shape that spilling perturbs pins `-X x86:k=14` between `-p x86` and `-X x86:o=`, which keeps the sweep's k out of that run; the run lines compile again with the adjacent spelling (`lit/x86/emit_rotate.mim`).
- Assembly checks spell external symbols `[[SYM]]main` and local labels `[[LBL]]` and pass `%asmdefs` to FileCheck, which defines both for the host's object format.
  This also holds for a `%native` leg, since macOS CI emits Mach-O for `arm`; an internal function such as `rot_42` keeps its bare name (`AsmEmit::symbol`).
- `mem.mslot (T, a) $ (m, size)` takes its size in bytes; `ll` allocates a `T` and ignores it, so a size too small only breaks the native legs.
- New `main`s take a dependent `argv: mem.Ptr0 «core.idx2nat argc; mem.Ptr0 I8»`; read memory of unknown length from C through `mem.assume (p, n)` and pass C element pointers as `mem.decay p`.

Mim surface gotchas:

- `ret` and `rec` are reserved; don't use them as binder names.
- `lam` needs a name; a local function is `lm (x: T): R = e` or `λ`.
- `(a: T, b: T)` in a parameter list is a group that flattens into the domain; nest with `ab: [T, T]`.
- Don't convert `[]` to `()` mechanically: `ccon` lists, annotations, and groups with unnamed components stay `[]`.
- Testing mutually recursive `lam`s needs `@ff`, or a call with a non-literal argument unfolds forever.
- `f -3` is a subtraction and `f *` a multiplication: write `f (-3)` and `f (*)`.
- A C driver (`*_aux.c`) spells an `I64` as `long long`: `long` has 32 bits on Windows.
