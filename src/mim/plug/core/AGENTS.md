# core

- Sum types lower in `opt.mim` as `nom_erasure → single_erasure → core.lower_dyn_extract → core.lower_variant → core.legalize_idx`.
- `core.lower_dyn_extract` turns a dynamic Extract type `(Ts)#i` into an untagged `core.Union` of `Ts`.
- `core.lower_variant` picks a layout per Variant: *Finite* `Idx Σsᵢ` when all cases are `Idx`/unit, *Word* `I64` pointer tagging when the pointee alignment leaves enough low bits, else *Tagged* `[Idx n, payload]` with an opaque `core.Union` payload.
  It needs literal `trait` values and falls back to Tagged otherwise.
- Recursive (mutable) Variants like `List` are not lowered yet; they need a boxed payload.
- `core.legalize_idx` widens every literal `Idx s` that is no `Bool`/`I8`/`I16`/`I32`/`I64`; `core::isa_odd_idx_op` is the one definition of "depends on the odd modulus".
- `core.legalize_dyn_idx` (same class, other annex) turns a dynamic `Idx n` into `I64` and nothing else: rerunning the odd-size logic would take `legalize_idx`'s own conversions back to `Idx s` for real ones and add modulos.
  It cannot run where `legalize_idx` does, since the final `optimize` still specializes dependent functions (`f (n: Nat): Idx n` called with `i32`), so `opt.mim` runs it for the native backends `x86` and `arm` only, after `ll.emit`.
- `core.trait` takes the pointer size from `Driver::isa_target`, else a 64-bit host (`ll`); a `Nat` is 8 bytes everywhere, since every backend lowers it to `I64`.
  It normalizes on construction, so the backend plugin must be loaded before the code that asks, e.g. via `-p x86`.
- `core.idx2nat` is the always-safe `Idx`→`Nat` conversion; a nonzero literal of `Idx n` with symbolic `n` is `core.conv.u n 1I64`.
- `bit2.and`/`or` of two `icmp`s of one value against literals folds into one range check `x - lo ≤ᵤ w` (`e` for a single value): a lower and an upper bound, two ranges that touch, or two of equal width whose starts differ in one bit no member sets (the case fold `(c & 0xdf) - 'A' ≤ᵤ 25`); a disjunction folds the complements.
  It only sees the two operands of one `and`/`or`, so a chain of three tests folds only where the matching pair is adjacent; `lit/core/range_fold.mim`.
- `core.sat` clamps where `core.wrap` wraps; it is a separate axiom rather than a mode bit, so that a consumer that knows only `core.wrap` treats it as an opaque operation instead of miscompiling it.
  Its signedness is a `Bool`, spelled `core.sign.s`/`core.sign.u` in Mim; `core::wrapping`/`core::saturating` map between the two by subtag, and `normalize_sat` shares the identities of `normalize_wrap` (`trivial`) but neither reassociates nor fuses.
  `ll` lowers it to `llvm.{s,u}{add,sub,shl}.sat` and `llvm.{s,u}mul.fix.sat`, `legalize_idx` clamps an odd size in `I64`, and `mach.legalize` expands what a native backend has no instruction for.
- `normalize_wrap` fuses `umin(x, ~y) + y` into an unsigned `core.sat.add` and `umax(x, y) - y` into an unsigned `core.sat.sub`, and `normalize_conv` a clamp to the range of `Idx d` of `a op b` computed exactly in a wider `Idx D` on extended operands into `core.sat` (`lit/core/sat.mim`).
- `normalize_wrap` turns `a << k` by a literal into `a * 2^k` (unless `2^k` is negative under `nsw`), `normalize_bitcast` an `Idx`→`Idx` cast into `conv.u`, and `normalize_conv` a `conv.s` into a divisor of the source size into `conv.u`; the native backends pick the shift, so their rules match only the product.
- `normalize_bit2` keeps only `and`, `or`, and `xor` with literal-free operands: `nand`/`nor`/`nxor`/`iff`/`niff` and `xor` with all ones become them around `bit1.neg`, which `normalize_bit1` cancels and pushes into a comparison as its negated predicate; `normalize_div` turns `udiv`/`urem` by a power of two into `shr.l`/`and`.
