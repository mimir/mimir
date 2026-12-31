# Native AArch64 Backend

This is the design and the living status of the `arm` plugin; update *Status* and *Known gaps* with every backend change.
It is the AArch64 sibling of `../x86/` and shares everything target-independent with it; see *Shared with x86*.

## Goal

A native AArch64 backend for integers, `f32`/`f64` floats, and NEON vectors of them, enough to run the programs that `x86` runs.
Everything stays in MimIR, libFirm style: no separate machine IR.

## Decisions

### Everything stays in MimIR

- Legalize, isel, scheduling, spilling, coloring, and emission are all phases on the World; only `core.legalize_dyn_idx`, `mach.legalize`, and `arm.isel` change types.
  The phases after isel are `RWPhase`s that change no types.
- Dumping, `-o` round-trip, lit tests, and the type checker work at every backend stage.

### Instruction types

- The instructions are axioms typed over `Idx s` or `math.F pe`; AArch64 is three-address, so no operand is tied to a result and `Target::constraint` stays empty.
- `mach.in r v` is `v` living in register `r` of the module `arm.reg`; it is no instruction and never on the chain.
- Constants are explicit, as on `x86`: `arm.mov c` puts a literal into a register, at a cost isel sees, also where a rule's rhs builds the literal itself (a literal divisor, the `1` that complements a `Bool`).
  `emit` writes it as a `movz`, or a `movn` if more of its 16-bit chunks are all ones than zero, and a `movk` for each further chunk, into a `w` register if it fits 32 bits, since that clears the upper half; a bitmask that would need a `movk` is one `orr` from the zero register.
  The markers `reg_imm` (the 12-bit immediate of `add`, `sub`, `cmp`, `Target::fits_imm`), `reg_mask` (the bitmask immediate of `and`, `orr`, `eor`, `Target::fits_mask`), and `reg_sh` (a shift count) let a literal operand stay an immediate; `gen` derives where from the forms `rr` and `ri` and the kind of the immediate (`facts.imm_kinds`), so the rules leave them bare; the guard `imm` lets a narrow comparison keep a literal that fits (`icmp_zx_imm`, `icmp_sx_imm`).
- A `Zx` is a register whose bits above its size are zero, which the no-instruction view `mach.zext d v` reads at a wider size: a load yields one (`ldrb`/`ldrh`/`ldr w` clear the rest of the register), `arm.zero` (`ubfx`, or `mov w, w`) makes one, and it is a register for free (`lit/arm/emit_zx.mim`).
  A literal becomes a `Zx` by `mov`, since every `mov` sequence writes the whole register.
- `arm.trunc` leaves the upper bits undefined, but `select` compares a `Bool`'s whole register, so `trunc1` masks a truncation to `Bool` with `and #1` (`lit/mach/emit_fused_extract.mim`), which yields a `Zx` (`lit/arm/emit_zx.mim`).
- `mach.slot n` reserves `n` frame bytes on the chain and yields their address; `mem.mslot` of a literal size becomes it in `mach.legalize`.
- `load`, `store`, `fload`, and `fstore` take a `mach.Addr`, shared with x86, in the forms `[p]`, `[p, #c]`, `[p, i]`, and `[p, i, lsl #s]` (`lit/arm/emit_addr.mim`).
  What AArch64 encodes depends on the access size (`#c` a multiple of it below 4096 times it for `ldr`, or −256 to 255 for `ldur`; `s` its logarithm), so unlike x86 an address is no non-terminal: each load and store rule matches its address, `mem_scaled` lists the scaled index per size, and the runtime guard `arm.disp (T, c)` checks the offset on the matched literal (see `../mach/AGENTS.md`).
  An address or scaled index that several accesses share folds into each anyway, as isel looks through it and leaves it dead (`Alt::dead`).
  The extended 32-bit index (`[p, w, sxtw]`) and pre/post-index writeback have no rules.

### The schedule is the `mem.M 0` chain

- Scheduling makes the `mem.M 0` chain total over a block's instructions; memory instructions sit on it and pure ones join it via `mach.sched`.
- Every block and function takes an `M`, and every jump and call passes the current one.

### Condition codes

- `mach.vwiden` is `uxtl`/`uxtl2` or `sxtl`/`sxtl2`, i.e. `arm.vushll`/`vsshll` by 0.
- `arm.tst` sets `NZCV` from `a & b` (`itest`, `itest_imm`), and an instruction on `w` registers yields a `Zx` at 32 bits (`alu_zx`, `shift_zx`, `madd_zx`); a fused form needs such a rule as well, or it loses to its parts.
- `arm.cmp` sets `NZCV` (a `mach.Flags`) from `a - b`; `arm.cc.<c>: mach.Flags → Bool` tests it and is `b<c>` as a branch condition and `cset` as a value.
- `arm.csel.<c> (flags, x, y)` yields `x` if `<c>` holds, else `y`, i.e. `(y, x)#cond`, as `csel Rd, Rn, Rm` does.
- `arm.cc` and `arm.csel` are families in hardware encoding order (`eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv`), so a condition is a subtag rather than an operand.
- `core.icmp` maps `e ne sl sle sg sge ul ule ug uge` onto `eq ne lt le gt ge cc ls hi cs`; the remaining predicates are rejected.
- `cmp` reads whole `w` registers, but arithmetic leaves the upper bits of an `i8`/`i16` result undefined (only `ldrb`/`ldrh` zero-extend), so `icmp_zx` reads both operands of such a comparison as a `Zx` (`e`, `ne`, unsigned) and `icmp_sx` sign-extends them (signed); `sext`/`trunc` fold a literal (`lit/arm/emit_cmp_narrow.mim`).
- A select `(x, y)#c` is `csel.ne (cmp (c, 0), y, x)`; `arm.csel`'s normalizer turns it into `csel.<c> (f, y, x)` if `c` is `cc.<c> f`.

### Register assignment

- `x0`–`x7` and `d0`–`d7` are the argument registers and, outside the C ABI (`x0`/`x1`, `d0`–`d3`), the result registers; `x19`–`x28` callee-saved, `x29`/`x30` the frame and link register.
  `x16`, `x17`, and `x18` are reserved: `x17` holds a literal operand that isel did not put into a register, `x16` a second one, the save that breaks a copy cycle, or a spill slot in transit.
- A spill slot is 8 bytes and holds a whole `x` register; a memory φ is a parallel copy between slots through `x16` (`ldr`, `str`).

### Floating point

- `math.F pe` values live in `d0`–`d31` as `Target::Vec`; the format picks the `s` or `d` name of a register, and a scalar register always holds a whole 64-bit lane.
- A vector of 128 bits (`vec_bits`, `«4; F32»` or `«2; F64»`) is the whole `v`/`q` register, and a `mach.Pred` of either width lives in one too (no `Mask` registers until SVE); `mach.legalize` splits anything wider or narrower.
- `d0`–`d7` are the floating-point argument registers and `d0` the result, `d8`–`d15` callee-saved (only their low 64 bits under AAPCS64, which is all a `d` save holds), and `d31` the reserved copy-cycle scratch.
- Only `math.f32` and `math.f64` are supported, checked by `mach.fpe`/`mach.fok`, which `x86` shares.
- `Target::pieces` classifies a C aggregate by AAPCS64: up to four floats of one format each in a `d` register, anything else of at most 16 bytes in 8-byte pieces in `x` registers, and a larger argument by reference; a larger result goes through the address in `x8`, which the callee neither preserves nor returns (`lit/mach/emit_sret.mim`).
  Results come back in `x0`/`x1` and `d0`–`d3`.
- An operand is always a register: a float literal becomes one with `fmov dD, xzr` for `+0.0`, `fmov dD, #imm` for an 8-bit immediate, and `mov` of its bits into `x17` and `fmov dD, x17` (or the `w17`/`sD` form) otherwise.
- AArch64 scalar FP has no memory operand, so no rule folds a load, and `mem.load`/`mem.store` of a float are `arm.fload`/`arm.fstore`.
- `arm.fcmp` sets `NZCV` like `arm.cmp`, and each `math.cmp` predicate is an isel rule onto one `arm.cc` (`l` is `mi`, `ug` is `hi`, …); only `ne` (`mi` or `gt`) and `ue` (`eq` or `vs`) take two and an `orr`.
- A float select `(x, y)#c` is `fcsel.ne (cmp (c, 0), y, x)`, which shares `arm.csel`'s normalizer, so a select on an integer or float comparison is one compare and one `fcsel`, and a branch on one is a `b.<c>`.
- `arm.i2f`/`arm.u2f`/`arm.f2i`/`arm.f2u` take `i32` and `i64`; `i8` and `i16` go through a `w` register as a `Zx`, with `sbfx`, or by a truncation.

### Frame

- Prologue: in a function that calls (`mach::Emitter::calls`, which x86 shares), the frame record `stp x29, x30, [sp, #-16]!`, `mov x29, sp`; then `sub sp, sp, #frame` for the outgoing stack arguments of calls at the bottom (`Emitter::out`), the callee-saved registers (the used `x` ones, then the used `d` ones, stored two of a class at a time with `stp`), spill slots and `mach.slot` areas from the next multiple of `slot_align` (16 bytes only for a `q` spill or an area of several words), the whole frame a multiple of 16 bytes, which are addressed positively from `sp`, as are the stack arguments.
  A leaf keeps its return address in `x30` and builds no frame record, which Apple's ABI also allows; `x29` stays reserved, since Apple requires it to address a valid frame record.
- Epilogue: reload the saved registers from `[sp, #off]` with `ldp`/`ldr`, `add sp, sp, #frame`, the `ldp x29, x30, [sp], #16` of the frame record, `ret`.
- Calls keep `sp` 16-byte aligned, as the frame does not move between them.

### Shared with x86

- The plugin `mach` holds `Flags`, `Spill`, `in`, `slot`, `spill`, `reload`, the float format checks `fpe`/`fok`, `lbits`, the guard `contracts`, and the phases `spilling`, `constrain`, `color`, and `live`, which take the target from the `Driver`; `arm.mim` only adds its registers, instructions, and condition codes, and `arm_isel.mim` takes its markers, rule types, and rule families from the build-only plugin `mach_isel`.
- `mach::Target` (`include/mim/plug/mach/target.h`) holds the register classes, the register file and ABI per class, and `constraint`, and implements what `mach` determines, so `arm::Target` (`include/mim/plug/arm/target.h`) is just the register file, ABI, and memory instructions; `Plugin::target` creates it, and the Driver owns it.
- `mach.legalize` and `mach.schedule` are `mach` phases; `mach.schedule` takes the target from the `Driver` via `mach::hook`.
- The plugin `mach` (`src/mim/plug/mach/`) holds the phases parametrized by a Target: `mach::ISel` (PBQP over a generated `rules::Table`), `mach::RegAlloc` (spilling, constrain, and PBQP coloring with its checker, per function), `mach::Spilling`, `mach::Constrain`, `mach::Live`, and `mach::Emitter` (blocks, jumps, calls, returns, parallel copies, `mach.slot`/`spill`/`reload` via hooks, frame bookkeeping), plus `mach::Liveness` and `AsmEmit`; `mach_isel::Gen` is the rule generator behind `arm_isel.gen`.
- Since `arm.isel` compiles in the table that the build generates, `arm` and `arm_isel` exist only if `MIM_NATIVE_BACKENDS`, like `x86`; a native static build runs `mim_aux`, and a cross build runs `MIM_NATIVE_MIM`.

## Status

Done:

- `arm` plugin (`src/mim/plug/arm/`), with `ll.drop_hints`, `mem.add_mem`, `core.legalize_dyn_idx`, `mach.legalize`, `arm.isel`, `mach.schedule`, `mach.close`, `mach.regalloc`, and `arm.emit` at the end of the default pipeline in `opt.mim`; `mach.live` prints `Liveness` (`-X arm:live=<file>`).
- `arm.mim`: the modules `reg` (`x0`…`x30`) and `fpr` (`d0`…`d31`), `load`, `store`, the guard `disp`, `add`/`sub`/`and`/`or`/`xor`/`mul`, `mvn`, `eon`, `bic`, `orn`, `madd`, `shl`/`shr`/`sar`, `udiv`/`sdiv`, `umulh`/`smulh` (`mach.mulh`), `umull`/`smull` (a product of two `w` registers zero- or sign-extended alike, or of one and a literal that the guard `fits32` admits, `lit/arm/emit_mull.mim`), `zero`, `sext`/`trunc`, `cmp`, the families `cc`, `csel`, `cneg`, and `fcsel`, `fmov`, `fload`/`fstore` and `fadd`/`fsub`/`fmul`/`fdiv`/`fmin`/`fmax`/`ieee754min`/`ieee754max` generic in the lane count (`vec`/`vok`), the lane instructions `vdup`/`vzip1`, the predicates `vfcmp.(e, g, ge)`, `pand`/`por`/`pxor`/`pbic`/`pnot`, `vblend`, and their conversions `pbits`/`pfrombits`/`psxtl`/`puzp1`, `fsqrt`/`fabs`, `fcmp`, `i2f`/`u2f`/`f2i`/`f2u`/`f2f`, `fbits`/`bitsf` (`fmov` between a float and a general-purpose register, for `core.bitcast`), and the phases `isel` and `emit`.
- `arm_isel.mim` (`src/mim/plug/arm_isel/`) holds the rules: `core.wrap` (add/sub/mul/shl), `core.bit2` (and/or/xor with a bitmask immediate), `core.bit1.neg` as an `mvn`, or around `xor` an `eon` and inside `and`/`or` a `bic`/`orn`, and on a `Bool` an `eor` of `#1`, which keeps it `0` or `1`, a product with a power of two as a left shift (the marker `log2`, `Want::Log2`), `core.shr`, `madd` for a sum with a sole product, `core.divnz` (quotient and remainder via a `mul` and a `sub`; `mach.legalize` widens an `i8`/`i16` to `i32`, as `udiv`/`sdiv` read the whole register, but for an unsigned quotient by a power of two, whose atomic rule `uquot_zx` divides its `Zx`), which `mach.legalize` makes of `core.div` too, since neither instruction traps (`traps_div` is false), a quotient by a power of two as a right shift (`upow2`, `udiv_zx_pow2`), the select of `0` or `a` for a zero divisor that `mach.legalize` makes of `core.nat.div`/`rem` as a bare `udiv` (`uquot0`, `urem0`, `lit/arm/emit_nat_div.mim`), the select that it makes of `core.abs` as `cmp` and `cneg` (`iabs`), `core.icmp`, `core.conv`, an integer `core.bitcast`, `mem.load`/`mem.store` of integers with their address modes, and a select `(x, y)#c`.
  The `f`-prefixed float rules convert `math`'s arithmetic, unary operations, extrema, comparisons, loads/stores, selects, and integer↔float conversions into the `arm` axioms, and `fmov` turns a float literal into a register.
  All six extrema subtags are unguarded: `fmin`/`fmax` and `ieee754minnumber`/`ieee754maxnumber` are `fminnm`/`fmaxnm` (IEEE maxNum/minNum and minimumNumber/maximumNumber) and `ieee754min`/`ieee754max` are `fmin`/`fmax` (IEEE 754-2019 minimum/maximum), so `arm` needs no libm fallback.
  NEON: `vec.pzip` of `math.arith.add`/`sub`/`mul`/`div` (`mach_isel.vfarith`) and of `math.abs`/`math.rt.sq` (`mach_isel.vfunary`, `fabs`/`fsqrt`) at 128 bits, `a * b + c` as `fmadd` and, at 128 bits, `fmla` where both modes allow `math.mode.contract` (`mach_isel.ffma`/`vffma`), vector loads and stores with `[p]`, `[p, #c]`, and `[p, i]` (`ldr q`, `ldur q`), lane 0 as a view and lane `i` by `mov s, v.s[i]` (`vlane`), a broadcast by `dup`, a vector from its lanes by `zip1` (three for four lanes), the fourteen predicates of `math.cmp` under `mach.pcmp` from `fcmeq`/`fcmgt`/`fcmge` (swapped, complemented by `not`, or two joined by `orr` for `o`, `ne`, `u`, `ue`), `mach.pmap` of `and`/`or`/`xor`/`nciff` (`and`, `orr`, `eor`, `bic`), `mach.pselect` as `bsl`, which overwrites its predicate, `mach.pbits` by `ushr`, `usra`, `xtn`, `usra`, and `fmov` in `v31`, `mach.punbits` by a `dup` and a `cmtst` against the lane bits built in `v31` through `x17`, and `mach.pwiden`/`pnarrow` by `sxtl`/`sxtl2` and `uzp1`.
  The table `vopcodes` names their opcodes per format, for one lane and for 128 bits (`mach::is_vinsn`); `vfcmp` has a form per predicate (`arm::vfcmp_form`), as a family member stands for its whole family.
  Integer NEON on lanes of 8, 16, and 32 bits (`lit/mach/emit_ivec.mim`): `add`, `sub`, `mul`, `sqadd`/`uqadd`/`sqsub`/`uqsub` (so `mach.legalize` expands no saturating add or sub of these lanes), `and`/`orr`/`eor`/`bic`, `smin`/`umin`/`smax`/`umax`, `shl`/`ushr`/`sshr` by an immediate, `ushl`/`sshl` by a vector or a `dup` of the count (negated by `neg` for a right shift), `ldr q`/`str q` with the float vectors' addresses, `umov`, `dup`, and `ins`; their rows have the format `(0, w)`.
  A right shift of an `i8` or `i16` shifts it as a `Zx` or sign-extended (`shr_zx`, `sar_sx`); before, `lsr`/`asr` shifted the undefined upper bits in.
  A comparison of integer lanes is `cmeq`, `cmgt`, `cmge`, `cmhi`, or `cmhs`, with swapped operands or a `not` for the other predicates (`vicmp`, `arm::vicmp_form`), and `vec.select` of integers is `bsl` (`vbsl`, `lit/mach/emit_icmp.mim`).
  `arm.isel` is `mach::ISel` over them; anything else in `core`/`mem`/`math` is an error naming the axiom.
  A rule costs per µarch the summed cost of the instructions of its rhs: the `llvm-mca` latency plus one of each opcode that the table `arm_isel.facts.opcodes` names for the instruction's form and width, as in `x86` (*Pattern Database* in `../x86/AGENTS.md`); `arm_isel::Gen::cost` only prices `trunc`, `sext`, the loads and stores by their address, `vfcmp`/`vicmp` by their predicate, and `psxtl` by its half.
  `td2cpp.py` drops LLVM's Apple NEON aliases (`sxtl.2d v0, v1`), which put the arrangement on the mnemonic and which GNU as rejects.
  `gen` checks each opcode against `include/mim/plug/arm_isel/catalog.h`, which `scripts/td2cpp.py --target AArch64` writes from `AArch64.td` at Armv8.2-A without SVE, about 2.7k opcodes, the 244 aliases that LLVM's printer prefers (`mach::Alias`), and the register names by operand kind (`mach::reg_name`), which `mach::Emitter::print` shares with `x86`; `arm.emit` adds only the text of immediates (`imm_text`).
  `gen` derives `keeps_flags` from `NZCV` for every instruction with `opcodes` (all but `cmp`/`fcmp`), and the table lists only `trunc` and `mach.spill`/`reload`/`slot`; `Target::constraint` reads it; `tied` has `(trunc, 0)`, so its result takes its operand's register and costs only isel's copy where the operand stays live (it emitted a `mov` wherever coloring happened to split them).
  The forms are `rr`, `ri`, `rm`/`mr` with the suffix `u` for `ldur`/`stur` and `x` for a register index, `bf` for a bitfield move (`sbfx`, `ubfx`), `rr<w>` for a conversion to `w` bits, `ri`/`rn`/`rk`/`rl` for `mov` (`movz`, `movn`, `movz`+`movk`, `orr`), and `ri`/`rz` for `fmov`; a `reg_imm`/`reg_sh`/`reg_mask` operand takes the cheaper of `rr` and `ri`, and `mov`/`fmov` are priced by their immediate form.
  `-X arm:arch=` picks the µarch (`generic` by default, `cortex-a72`, `neoverse-n1`, `neoverse-n2`, `neoverse-v2`, `apple-m1`); `native` takes `apple-m1` on Apple and otherwise the part number in `/proc/cpuinfo` (`Target::host_arch`), untested, since no AArch64 host ran it yet.
  The switch from the hand-written latencies (`insn.h`, gone) changed no instruction over lit and extra at the default `k` and at `k = 4` on any of these µarchs; explicit constants then cut the corpus from 14205 to 14087 instructions at the default `k`, and on 2026-12-01 address modes from 13829 to 13066 and logical immediates to 12632.
- `mach.regalloc` brings each function down to `k` registers of each class (26 integer and 31 float by default, `-X arm:k=<n>`), assigns them by PBQP, and checks the result; its constrain step finds nothing to split on AArch64, unless a value finds no register, which splits all live values at the calls they cross; see `../x86/AGENTS.md`.
- `arm.emit` (`emit.cpp`) writes GAS AArch64 syntax to `<world>.s` (`-X arm:o=<file>`) on top of `mach::Emitter`, whose flag tracking makes a clobbered condition an error.
  A 128-bit value moves by `mov v.16b`, and spills to two frame slots aligned to 16 bytes as a `q` register: `str q`, or through `x17` beyond its offset range.
  It prints every instruction of an axiom from the catalog template of the opcode that `opcodes` names, through the alias of the highest priority whose fixed operands match (`mach::print`: `mul` is `madd` with `wzr`, `cset` `csinc` under the negated condition), as LLVM's printer does; `lsl #n` and `ubfx` of a width other than 8 or 16 bits stay `ubfm`, which LLVM prints by custom code.
  A call or jump to an address is `blr` or `br`, with `x9` as `addr_reg`; `mach.code` is `adrp` and `add`, or `adrp` and a load from the GOT for a bodyless function, whose Mach-O spelling (`@PAGE`, `@GOTPAGE`) only assembles so far.
  A landing block computes `sp` and `x29` from the address of its record (`Emitter::restore_sp`).
  Most instructions go through `mach::Emitter::print_insn`; a literal in a register operand goes into `x17`, a second one into `x16` (`lit_reg`).
  This was byte-identical in machine code over lit and extra at the default `k` and at `k = 4`; only its glue (moves, spills, the frame, branches, calls) stays hand-written.
  A float literal is an `fmov` immediate or goes through a general-purpose register; another float format than `f32`/`f64` is an error.
- On an Apple host the output is Mach-O (`Target::format`): external symbols take the `_` prefix, local labels the `L` prefix, and `mach::Emitter`/`AsmEmit` omit the ELF `.type`, `.size`, and `.note.GNU-stack` directives.
- Tests: `lit/arm/emit_arith.mim` (arithmetic, literals, shifts, remainder, bitcast), `lit/arm/emit_cf.mim` (a loop with a parameter swap, a branch condition, a select, a call), `lit/arm/emit_mem.mim` (slot, store, load, a pointer argument), `lit/arm/emit_float.mim` (float arithmetic on both formats, the three literal forms, conversions including `i8`/`i16`, a load/store, `fcsel` on a `Bool` and fused with an integer or float comparison), `lit/arm/emit_float_cmp.mim` (the condition code of each `math.cmp` predicate, including NaN), `lit/arm/emit_float_call.mim` (float and mixed arguments across a call, the swap through `d31`, a float in a saved `d8`–`d15` across a call), `lit/arm/isel_fold.mim` (`madd`, a shared product, `nand`), `lit/arm/emit_imm.mim` (`movz`/`movn`/`movk`, bitmask immediates and an `orr` `mov`, a product with a power of two, `eon`, a `Bool` `nand`, a literal divisor), `lit/arm/emit_addr.mim` (a scaled and an unscaled index, a field offset), `lit/arm/disp.mim` (`arm.disp`), `lit/arm/emit_cmp_narrow.mim` (an `i8` comparison widened per signedness), `lit/arm/emit_zx.mim` (a load with several users widened without a `ubfx`), `lit/arm/spill.mim` (spills and memory φs at `k = 2`), `lit/arm/spill_eta.mim` (a spill between an `add` and the `load` whose argument η-collapsed into it, at `k = 4`), `lit/arm/emit_neon.mim` (vector arithmetic, `zip1`, `dup`, lane reads, `q` loads and stores), `lit/mach/emit_fma.mim` (`fmadd`/`fmla` and x86's `vfmadd231` in either order of the addition, none without `contract`, against `ll`), `lit/arm/emit_neon_unary.mim` (vector `fabs`/`fsqrt` of both formats and lane reads, also on x86, against `ll`), `lit/arm/emit_neon_cmp.mim` (each `math.cmp` predicate on `f32` and `f64` vectors with NaN lanes, through `bsl`), `lit/arm/emit_neon_pred.mim` (`pbits`, `pfrombits`, `sxtl`/`sxtl2`, `uzp1`, scans, and predicates across a block parameter, from `lit/x86/emit_pred_conv.mim`), `lit/mach/emit_icmp.mim` (integer comparisons and selects, also on x86), `lit/mach/emit_extrema.mim` (all six extrema subtags with a NaN in either operand, scalar and vector, including x86's 128-, 256-, and 512-bit rules, against `ll` and under `%native`), `lit/mach/emit_vconst.mim` (vectors of literals from the pool and by `movi`), `lit/arm/emit_neon_call.mim` (vectors spilled as `q` around a call while a scalar stays in `d8`).
  They check the emitted assembly with FileCheck; the NEON ones also run their `ll` and `%native` legs.
  The shared `%if native` RUN lines in `lit/` compile, assemble, and run the same backend on an AArch64 host.
  By hand, all 48 programs of the `x86` allowlist that link without libc (plus `atoi`) give the same exit code under `qemu-aarch64` as natively on `x86`, also at `k = 3` and `k = 2`; the float tests were run the same way under `qemu-aarch64` with a hand-written `_start`, but not yet since `fcsel`, the flag-based `fcmp`, the `fmov` immediates, the `i8`/`i16` conversions, and the callee-saved `d` registers.
  On 2026-11-29, every `%t.native` run of `lit/` that links against a freestanding `_start` and `strlen` (90 of 102, all of `lit/regex/`) gave the expected exit code under `qemu-aarch64`.

Known gaps and bugs, as of 2026-12-19:

- No vector stays in a register across a call: AAPCS64 preserves only the low 64 bits of `v8`–`v15` (`Target::saves_part`), and every other `v` register is caller-saved.
- `pbits` takes five instructions and `pfrombits` six to eight on lanes of 32 and 64 bits, as NEON has no `movmsk`; on lanes of 8 and 16 bits, both `and` or `cmtst` the lane bits from the pool, which an `addv` of lane bits could also do for the wider ones.
- `bsl` reads three registers, so a `vec.select` needs `k ≥ 3` (`lit/arm/emit_neon_cmp.mim` stops at `k = 2`, as `vblendvps` does on x86).
- No `fmsub`/`fmls`/`fnmadd` for `c - a * b` and its negations; no vector rule for an `Insert` other than the lane tuple or a `[p, i, lsl #4]` index, which `mach.index` cannot scale.
- No 64-bit integer lanes, since `«2; I64»` is no vector (see `../mach/AGENTS.md`); a vector from lanes takes a `dup` and an `ins` per lane, unless all of them are literals, which come from the pool (`adrp x17` and `ldr q`).
- A vector from four lanes takes three `zip1`.
- The calls of `mach.libcall` and of `malloc`/`free` (`lit/mach/libcall.mim`, `lit/mem/strlen.mim`, `lit/mem/malloc_load_store.mim`) are verified on x86 hosts only; on an AArch64 host they run the same native legs, but no one has yet.
- Only `math.f32`/`math.f64` floats; no `f16`, no `bf16`. A float always occupies a whole `d` register, frame slot, and spill slot, whatever its format.
- `ne` and `ue` rematerialize the `fcmp` per condition code, so they cost five instructions; a branch or select on them goes through a register.
- Of `math`, only `arith` without `rem`, `abs`, `rt.sq`, `extrema`, `cmp`, and `conv` have rules; `arith.rem`, `round`, `exp`, `tri`, `pow`, and the rest are isel errors.
- `i1` has no conversion to or from a float.
- No lit test reaches `ldur`/`stur`, since Mim lays out fields aligned; `arm.disp` admits them and `lit/arm/disp.mim` checks the guard.
- A frame larger than 4095 bytes materializes a `mach.slot` offset in `x17`, but the prologue and epilogue, saved registers, spill slots, loads/stores, and the `x29` of a landing block still assume an encodable offset.
- Incoming stack arguments are read as 8-byte slots above the frame and the frame record (`Emitter::load_slot`), as AAPCS64 lays them out, and a call stores its outgoing ones in such slots at the bottom of the frame (`mach.put`, `store_slot`); `lit/mach/emit_call_stack_args.mim` covers both under QEMU, also at `k = 8`, only integer ones incoming; `lit/mach/emit_vec_stack_args.mim` covers `q` registers both ways, and a `ldr`/`str` of one reaches an offset it cannot encode through `qmem`.
  A tail jump copies its outgoing ones into its incoming slots through `x16` (`lit/mach/emit_tail_stack_args.mim`), or below them for a callee that pops its arguments (`lit/mach/emit_pops.mim`); a function that pops its own adds to `sp` before the `ret`.
  Results beyond `x0`–`x7` and `d0`–`d7` take the stack slots before the arguments, stored by `str` into the incoming ones and loaded by `ldr` from the outgoing ones (`lit/mach/emit_stack_results.mim`, under QEMU).
- Apple's arm64 ABI is not implemented beyond the Mach-O syntax: Apple packs stack arguments by their size, which `load_slot` does not know; a call to C does not sign- or zero-extend an `i1`/`i8`/`i16` argument to 32 bits, and variadic arguments go in registers instead of on the stack.
  The packing gives an argument narrower than 8 bytes its natural alignment instead of a slot of its own, so the offsets of `arg_locs` (read by `load_slot`, written by `mach.put`/`store_slot`) are wrong from the first such argument on that is not the last; this concerns a C function or external on either side of the call, since a call between Mim functions uses the same layout on both sides, and stack results never reach C.
  The extension needs the C parameter's signedness, which an `Idx` does not carry, so an `extern` declaration would have to record it.
  No allowlist test passes either to C yet: `mixed` in `lit/mach/emit_call_stack_args.mim` takes an `F32` on the stack, but as the last argument, at the same offset under both ABIs.
  macOS CI runs the native legs on Apple silicon, so a test that hits the gap fails there only; the run legs follow FileCheck, so a failing check hides them.
- A `csel` with both operands literal uses both scratch registers.
- A conversion or bitcast only has rules between the register sizes `i1`, `i8`, `i16`, `i32`, `i64`.
- A load, `arm.zero`, `trunc1`, and 32-bit arithmetic yield a `Zx`; a `cset` writes `0`/`1` to a whole `w` register but still gets a `ubfx` before a widening.
- `lit/arm/` checks assembly with FileCheck; the shared allowlist's `%if native` runs need an AArch64 host or the opt-in `--param qemu=arm` (`scripts/mach_ksweep.sh --qemu`), which links them against the freestanding `lit/qemu_rt.c` and runs them under `qemu-aarch64`, without the legs that need libm.
  On 2026-12-01, all of lit passed that way, and every such program at `k = 4` and `k = 3`; at `k = 2`, three stop with "needs more than 2 registers", since a literal now occupies a register of its own; the same holds after address modes and logical immediates.
- `arm.mov` is priced as one `movz`, whatever its literal needs; only a literal that no immediate takes needs more, so no cover competes with it.
- `mach.schedule` rematerializes a `mov` before each use more than `Target::remat_reuse` instructions after the last one, so a literal beyond 16 bits that two distant instructions read takes two `movz`/`movk` pairs.
- No `tbz`/`tbnz`, `bic` or `orn` with an immediate, or shifted register operands (`add x, y, z, lsl #2`).

## Next Steps

1. Shifted-register operands (`add x, y, z, lsl #s`) and the extended index (`[p, w, sxtw]`).
2. `stp`/`ldp` for adjacent accesses.
