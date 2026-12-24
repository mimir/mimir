# core

- Sum types lower in `opt.mim` as `nom_erasure → single_erasure → core.lower_dyn_extract → core.lower_variant → core.legalize_idx`.
- `core.lower_dyn_extract` turns a dynamic Extract type `(Ts)#i` into an untagged `core.Union` of `Ts`.
- `core.lower_variant` picks a layout per Variant: *Finite* `Idx Σsᵢ` when all cases are `Idx`/unit, *Word* `I64` pointer tagging when the pointee alignment leaves enough low bits, else *Tagged* `[Idx n, payload]` with an opaque `core.Union` payload.
  It needs literal `trait` values and falls back to Tagged otherwise.
- Recursive (mutable) Variants like `List` are not lowered yet; they need a boxed payload.
- `core.legalize_idx` widens every literal `Idx s` that is no `Bool`/`I8`/`I16`/`I32`/`I64`; `core::isa_odd_idx_op` is the one definition of "depends on the odd modulus".
  It legalizes an operation at its application, so it η-expands one that is unapplied anywhere but as a callee, such as the function of a `vec.zip`, and η-reduces the result where only the size changed, since a backend has vector instructions for `core.shr.l @i8` but not for a Lam (`lit/vec/zip_unroll.mim`).
- `core.legalize_dyn_idx` (same class, other annex) turns a dynamic `Idx n` into `I64` and nothing else: rerunning the odd-size logic would take `legalize_idx`'s own conversions back to `Idx s` for real ones and add modulos.
  It cannot run where `legalize_idx` does, since the final `optimize` still specializes dependent functions (`f (n: Nat): Idx n` called with `i32`), so `opt.mim` runs it for the native backends `x86` and `arm` only, after `ll.emit`.
- `core.trait` takes the pointer size from `Driver::isa_target`, else a 64-bit host (`ll`); a `Nat` is 8 bytes everywhere, since every backend lowers it to `I64`.
  It normalizes on construction, so the backend plugin must be loaded before the code that asks, e.g. via `-p x86`.
- `core.idx2nat` is the always-safe `Idx`→`Nat` conversion; a nonzero literal of `Idx n` with symbolic `n` is `core.conv.u 0 n 1I64`.
- `bit2.and`/`or` of two `icmp`s of one value against literals folds into one range check `x - lo ≤ᵤ w` (`e` for a single value): a lower and an upper bound, two ranges that touch, or two of equal width whose starts differ in one bit no member sets (the case fold `(c & 0xdf) - 'A' ≤ᵤ 25`); a disjunction folds the complements.
  It only sees the two operands of one `and`/`or`, so a chain of three tests folds only where the matching pair is adjacent; `lit/core/range_fold.mim`.
- `core.sat` clamps where `core.wrap` wraps; it is a separate axiom rather than a mode bit, so that a consumer that knows only `core.wrap` treats it as an opaque operation instead of miscompiling it.
  Its signedness is a `Bool`, spelled `core.sign.s`/`core.sign.u` in Mim; `core::wrapping`/`core::saturating` map between the two by subtag, and `normalize_sat` shares the identities of `normalize_wrap` (`trivial`) but neither reassociates nor fuses.
  `ll` lowers it to `llvm.{s,u}{add,sub,shl}.sat` and `llvm.{s,u}mul.fix.sat`, `legalize_idx` clamps an odd size in `I64`, and `mach.legalize` expands what a native backend has no instruction for.
- `normalize_wrap` fuses `umin(x, ~y) + y` into an unsigned `core.sat.add` and `umax(x, y) - y` into an unsigned `core.sat.sub`, and `normalize_conv` a clamp to the range of `Idx d` of `a op b` computed exactly in a wider `Idx D` on extended operands into `core.sat` (`lit/core/sat.mim`).
- `normalize_wrap` turns `a << k` by a literal into `a * 2^k` (unless `2^k` is negative under `nsw`) and `normalize_shr` `a >> k` (logical) into `a / 2^k`; the native backends pick the shift, so their rules match only the product and the quotient (x86 `shift (core.divnz.udiv, x86.shr) log2`, arm `upow2`/`udiv_zx_pow2`).
  `shr.a` stays a shift, since it rounds toward −∞ and `sdiv` toward zero.
- `normalize_bitcast` turns an `Idx`→`Idx` cast into `conv.u` under `nuw`, and `normalize_conv` a wrapping `conv.s` into a divisor of the source size into `conv.u`; a widening `conv` drops its mode, since every value fits.
- `normalize_bit2` keeps only `and`, `or`, and `xor` with literal-free operands: `nand`/`nor`/`nxor`/`iff`/`niff` and `xor` with all ones become them around `bit1.neg`, which `normalize_bit1` cancels and pushes into a comparison as its negated predicate; `normalize_divnz` turns `urem` by a power of two into `and`.
- ⊥ from an operation without an `M` is poison, never a trap: `nsw`/`nuw` overflow, a `conv` whose mode rules out the value, `abs` of the lowest value under `nsw`, and a `divnz` by zero or of the lowest value by `-1`.
- `core.div` takes an `M`, curried before its operands so that `vec.mzip` lifts it, since it may trap, and maps to a bare hardware division; `core.divnz` is pure, so it may be speculated, but costs a guard where the division traps.
  `core::guard_div` guards a non-literal divisor (`umax (b, 1)`; signed `0` and `-1` → `1` with `0 - a` as the quotient): `mach.legalize` applies it where `Target::traps_div` (x86 selects the `umax` as `cmp $1`/`adc $0`), and `ll` and `nvptx` do so over each world right before emitting it (`core::phase::GuardDiv`, the base of `ll`'s `Legalize`), since LLVM's division is immediate UB there.
  `normalize_div` turns a `div` by a non-zero literal into a `divnz`, and `normalize_divnz` folds `-1`, so no literal divisor needs a guard.
- `core.legalize_idx` emits a remainder only where the program asked for one: `wrap` without `nuw`, `idx` with mode `0`, and a narrowing `conv` without `nuw` (`conv.u`) or `nsw` (`conv.s`) into an odd size.
  A signed operation on an odd size (`shr.a`, `smin`/`smax`, `abs`, `sdiv`/`srem`, a clamped `sat`, a `conv.s` that fits) yields a result in the signed range, which only needs `v < 0 ? v + s : v` (`from_signed`).
