# Native x86-64 Backend

This is the design and the living status of the `x86` plugin; update *Status* and *Known gaps* with every backend change.
Never propose a separate machine IR: everything stays in the World (see *Decisions*).

## Goal

An SSA-based native x86-64 backend for MimIR.
Instruction selection and register allocation both use the PBQP solver in `src/pbqp` (`libpbqp`).
SSA destruction happens only very late, during register allocation (Hack style).
Everything stays in MimIR, libFirm style: no separate machine IR.

## Decisions

### Everything stays in MimIR

- Isel, scheduling, spilling, register allocation, and SSA destruction are all phases on the World.
  Isel changes types and is an `RWPhase`; scheduling and the register phases are `RWPhase`s too but change no types; each step of the register phases builds a new version of the function.
- Dumping, `-o` round-trip, lit tests, and the type checker work at every backend stage.
- The schedule becomes an explicit edge in the graph (libFirm keeps it as a side list in the node info instead, which would not survive `-o`).

### Instruction types are plain integers

- x86 instructions are axioms typed over `Idx s`, e.g. `x86.add: {s: Nat} → «2; Idx s» → Idx (gpr s)`.
- For two-address instructions the tied value operand comes first; the tie is only a register-assignment constraint (`x86.add (a, b)` computes `a + b`), and `x86.emit` reverses the value operands for its AT&T output.
- Registers and the schedule are no concern of these types.
- Constants are explicit: a literal operand of an instruction is an immediate and must fit its encoding (a sign-extended `i32`, any shift count), and `x86.mov c` (`mov r, imm`) puts any other constant into a register.
  Isel decides this per use, as part of the cover (Buchwald & Zwinkau, *Instruction Selection by Graph Transformation*, CASES 2010: `Add+Const` versus atomic `Const`).
  A literal is no PBQP node: it is hash-consed across the whole world and free to rematerialize, so each using option prices it locally (immediate 0, `mov` 2) and scheduling rematerializes a closed instruction right before each use.
- An address is an operand of type `mach.Addr i`, built by `mach.addr (disp, base)` and `mach.index a (index, scale)`, which `mach` shares with `arm`; it is no value, so it is not scheduled and occupies no register of its own.
  Isel folds address arithmetic into it; RA may still unfold it into `x86.lea` under pressure.
- `x86.lea: Addr i → I64` materializes an address that is used as a value; `mem.Ptr` becomes `I64` during isel.

### The schedule is the `mem.M 0` chain

- Scheduling makes the `mem.M 0` chain total over all instructions; x86 has one address space, and `mach.legalize` rejects any other.
- Memory instructions already sit on the chain; pure ones join it via `mach.sched: {D C: *} → (D → C) → mem.M 0 → D → [mem.M 0, C]`, e.g. `let (m, x) = mach.sched x86.add m (a, b)`.
- After scheduling, no x86 instruction is applied outside `sched` or the chain; `mach.schedule` rejects an instruction it did not place.
- The token makes each placement a distinct Def: copies, spills, reloads, and rematerializations at different points never merge under hash-consing.
- Every block and function takes an `M`, and every jump and call passes the current one; the backend assumes this on entry and rejects a continuation without one.
- A post-RA rescheduler would have to recompute memory dependencies; anything but loads, stores, and calls commutes with memory.

### Operand sizes are side conditions

- The supported sizes are stated with `refly.check` in the codomain, so implicit inference of `s` keeps working and a literal `s` folds the check away.
- `gpr`: `i8`, `i16`, `i32`, `i64` — `add`, `sub`, shifts, `load`.
- `gpr16`: `i16`, `i32`, `i64` — `imul`, `cmovcc` (no 8-bit forms).
- `logic`: `Bool` or a `gpr` size — `and`, `or`, `xor`.
- Not yet checked: `store`, `cmp`/`test` (their codomain does not mention `s`; `refly.check` cannot guard a type) and the conversions (`movzx`/`movsx`).

### Floating point lives in XMM registers

- A `math.F pe` value is a whole XMM register, like an `Idx s` is a general-purpose one; the format `pe` is a family parameter of every float instruction and rule, since neither an operand nor a result names it.
- The register classes never mix: `Ty::FReg`/`Want::FReg` are separate non-terminals, `rules::Chains` only converts within a class (`rules::same_class`), and `x86.fmov` is the only conversion of a float literal into a register.
- `x86.fsel.<c>` is a branch on the flags around a `movaps`: the then-value lives in the result register, so its operand is tied like a two-address instruction's.
- Every XMM register is caller-saved, so a float value alive across a call is spilled; the rules `u2f` and `f2u` convert an unsigned `i32` as a zero-extended `i64` by `i2f`/`f2i`, and `u2f64` and `f2u64` build the `i64` conversions from them, as LLVM does without AVX-512.
- A vector `«n; math.F pe»` whose width the Target has registers for (`mach::Target::vec_bits`; on x86 the widest vector of the ISA of `-X x86:arch=`, 512 bits on `sapphirerapids`, `znver4`, and `znver5` and 256 otherwise, or `-X x86:vec=` if narrower) is one value of the same class `Vec`, so `xmm`/`ymm`/`zmm` share one register file; `mach::Target::num_values` keeps it whole wherever liveness, `mach.close`, coloring, and the emitter split tuples into values.
- The AVX-512 mask registers are a class of their own, `Mask` (`mach.Pred 1 n`, the module `x86.kreg`, `k0` reserved as no writemask), all caller-saved; the emitter moves, swaps, and spills them with `kmovq` and `kxorq`.

### Condition codes

- `x86.cc` and `x86.cmovcc` are families in hardware encoding order (`x86.cc.o` = 0, …, `x86.cc.g` = 15), so a code is a subtag rather than an operand: C++ compares `Axm::base()` and reads `Axm::sub()`.
- `x86.cc.l: Flags → Bool` is `setcc` as a value and `jcc` as a branch condition.
- `core.icmp` maps onto `x86.cc.<c> (x86.cmp (a, b))` for `e`, `ne`, `sl`, `sle`, `sg`, `sge`, `ul`, `ule`, `ug`, `uge`, and `mach.legalize` turns `core.ncmp` into the unsigned `core.icmp`: the rule family `icmp` of `x86_isel` takes the predicate and its condition code, and a literal is the immediate, as the `core.icmp` normalizer puts it right under the converse predicate; the other predicates have no instance and are rejected for now.

## Status

The target-independent phases live in the plugin `mach` (`src/mim/plug/mach/`), shared with `../arm/`: isel, spilling, constrain, color, live, and the emitter's control flow (`mach::Emitter`).
The plugin `mach` holds the machine-independent axioms (`Flags`, `Spill`, `in`, `slot`, `spill`, `reload`, `fpe`/`fok`, `lbits`, and the guards `contracts` and `nnan`) and the phases `mach.spilling`, `mach.constrain`, `mach.regalloc`, and `mach.live`, which take `x86::Target` from `Driver::target` and read `-X x86:<arg>`; so loading `x86` together with `arm` is an error.
The build-only plugin `mach_isel` holds what `x86_isel` and `arm_isel` share: the operand markers, the rule types and families, and the rule generator `mach_isel::Gen`.
`mach::Target` implements what `mach` determines (classes, `in`, the spill instructions); this plugin supplies `x86::Target` (`include/mim/plug/x86/target.h`: memory instructions, register file, ABI, constraints) and its instruction printing.
Their diagnostics read `<backend> backend: …`.

Done (on `feature/x86`):

- `x86` plugin (`src/mim/plug/x86/`), with `mem.add_mem`, `core.legalize_dyn_idx`, and `mach.legalize` (each if `x86` is loaded), `x86.isel`, `mach.schedule`, `mach.close`, `mach.regalloc`, `mach.peephole`, and `x86.emit` at the end of the default pipeline in `opt.mim`; by then no axiom pins a continuation's type, so every continuation has its `mem.M`.
- `x86.mim`: `Addr` (`Base`, `Index`), `addr`, `scale_1`/`_2`/`_4`/`_8`, `index`, `lea`, `mov`, `rm`, `rrm`, `rm1`, `mr`, `load`, `store`, `add`, `add3` (an untied `add` emitted as `leal`/`leaq`, which isel picks where `add` would need a copy), `rsub` (`a - b` tied to `b`) and `imul3` (`imul $b, a, r`), which only `mach.constrain` introduces, `sub`, `and`, `or`, `xor`, `imul`, `inc`, `dec`, `neg`, `adc` (`a + b` plus the carry flag of its `mach.Flags` operand), `shl`, `shr`, `sar`, `movzx`, `movsx`, `cmp`, `test`, the condition-code families `cc` and `cmovcc`, `spill`, `reload`, `in` with the module `reg` of the register lets `x86.reg.rax` … `x86.reg.r15`, plus the size predicates.
  For floating point it adds the module `xmm` of `x86.xmm.xmm0` … `xmm15`, `fmov` (a literal from the constant pool), `fload`/`fstore`, `fadd`/`fsub`/`fmul`/`fdiv`, `fmin`/`fmax` (`minss`/`maxss`, which return their second operand on a NaN), `fsqrt`, the family `fcmp` in the order of `math.cmp`, `fsel`, and `i2f`/`f2i`/`f2f`.
  `funpckl` (`unpcklps`/`unpcklpd`), `fmovlh` (`movlhps`), `pshufd`, and `pshufb` move lanes; `fcmpp`, `pand`/`por`/`pxor`/`pandn`, `movmsk`, `blendv`, `pmovsx`, `shufps`, and `permpd` work on predicates in vector registers (`mach.Pred`), and `kcmp`, `kand`/`kor`/`kxor`/`kandn`, `kmovr`/`kmovk`, `kshr`, `kunpck`, `blendm`, the masked moves `kfload`/`kfloadz`/`kfstore` and `kvload`/`kvloadz`/`kvstore`, and the wrappers `mask`/`maskz` on `k` masks (`mach.Pred 1 n`).
  `fload`/`fstore`, `fadd`/`fsub`/`fmul`/`fdiv`, and the lane instructions are generic in the lane count `n` (`{n: Nat} → {pe: «2; Nat»} → «2; «n; math.F pe»» → «vec (n, pe); math.F (mach.fpe pe)»`); `«1; F pe»` collapses to `F pe`, so the frontend and `World::implicit_app` infer `n = 1` from a scalar, and `x86.vec`/`x86.vok` admit one lane or 128, 256, or 512 bits.
  The module `kreg` holds the mask registers `x86.kreg.k0` … `k7`.
- `core.legalize_dyn_idx` turns each `Idx n` with a dynamic `n` into `I64`, ignoring the modulus as `ll` does; it must run after the last specialization, which is why it sits here and not in `core.legalize_idx`.
- `mach.legalize` (`src/mim/plug/mach/legalize.cpp`) runs after `ll.emit`, right before `x86.isel`, and turns every `Nat` value and every pointer into an `I64`, so isel only sees register types.
  `mem.lea` becomes a `core.wrap.add` of its byte offset with x86's layout: a literal, or `core.wrap.mul (conv.u i64 i, size)` for a dynamic index; `mem.assume` vanishes.
  An index `conv.u m n y` that `core.legalize_idx` or `core.legalize_dyn_idx` kept for the type of `lea` becomes `y` for a dynamic `n` or under `nuw`, and `core.divnz.urem (y, n)` for a literal odd `n` otherwise (an `and` for a power of two).
  `mem.load`/`mem.store` become `mach.load T`/`mach.store` on an `I64` address, so no `core.Ptr` is left and no rule mentions a pointer; only address space 0 is supported.
  An aggregate is loaded and stored by its scalars and vectors at the offsets of its layout (`mach::load_leaves`/`store_leaves`, shared with `mach.abi`).
  A vector of floats wider than `Target::vec_bits` becomes a tuple of the widest vectors that fit and the remaining lanes (`«8; F32»` is `«2, 4; F32»`, `«3; F64»` is `[«2; F64», F64]`), and `vec.zip` over it one `vec.zip` per chunk; a width of no register, such as `«3; F64»` at 256 bits, is split as well.
  A domain of lanes stays whole, as it is a list of parameters, each one value (a direct-style `lam` of eight floats).
  A dynamic index into an array of more than two scalars or lanes becomes a tree of selects on the bits of the index, and an `Insert` into a vector or, at a dynamic index, into an array of scalars the tuple of its lanes, with a select per lane for a dynamic index (`lit/x86/emit_vec_split.mim`, `lit/x86/emit_vec_loop.mim`).
  A dynamic index into an array or tuple of aggregates selects each of their components, so no aggregate needs a register (`lit/core/lower_dyn_extract_ll.mim`).
  `Nat` literals stay `Nat` so they still work as type-level arguments, and become `I64` only as values.
  `core.nat.add`/`mul` become `core.wrap`, `core.nat.sub` a select of `core.wrap.sub` and `0` on `core.icmp.ul`, `core.nat.div`/`rem` a guarded `core.divnz.udiv`/`urem` that yields `0`/`a` for a zero divisor, `core.ncmp` the unsigned `core.icmp`, `core.idx` and `core.idx2nat` a `core.conv.u`, and a `core.bitcast` between types that became equal its operand.
  A `core.Union` of scalars becomes its widest member as an integer of a register's size, so a `core.bitcast` into or out of it zero-extends or truncates, a float through its bits; a `core.bitcast` of an array of integers to an integer packs the lanes little-endian and keeps the low bits (`lit/mach/bitcast.mim`).
  `math.is_finite` becomes `math.cmp.l` of `math.abs` and `∞` in mode `none`, false on `±∞` and NaN (`lit/mach/is_finite.mim`).
  `mem.mslot` of a literal size becomes `mach.slot`; a dynamic size is an error.
- `x86.isel` (`mach::ISel` in `src/mim/plug/mach/isel.cpp` over the rules of `x86_isel`) covers `core.wrap`, `core.bit2` (and/or/xor), `core.shr`, `core.icmp`, `core.conv`, `mach.load`/`mach.store` of integers, `core.div` and `core.divnz` (a quotient by a power of two as `shr`), integer `core.bitcast`, and a select `(x, y)#c` (as `cmovcc`); `mach.legalize` turns a scalar `core.extrema` or `core.abs` into such a select, and `iabs` selects that of `core.abs` as `neg` and `cmovs`, whose `test` `mach.peephole` drops for `neg`'s flags.
  `mach.mulh` is the upper half of `wmul`/`iwmul` (`mul`/`imul` with one operand), for a 64-bit division by a literal (`lit/x86/emit_div_const.mim`).
  Of `math` it covers `arith.add`/`sub`/`mul`/`div` in `f32` and `f64`, `abs`, `rt.sq`, `cmp` for the fourteen ordered and unordered predicates (not `f` and `t`, which normalize to constant booleans), a float select, `mach.load`/`mach.store` of a float, `conv.s2f`/`u2f`/`f2s`/`f2u` at every integer size (an `i8` or `i16` through `i32`, `u2f`/`f2u` of `i64` by `u2f64`/`f2u64`, `lit/mach/conv_unsigned.mim`) and `conv.f2f`, and `core.bitcast` between a float and an integer of its size as `movd`/`movq` (`fbits`/`bitsf` via `vlane0`/`vmovd`, `f64` as lane 0 of `«4; I64»`); a float literal becomes `fmov`.
  Of `math.extrema` it covers all six subtags in any mode: `ieee754min`/`ieee754max` select the `s = a + b` NaN case and a zero tie (where `s * a * b` or `s` decides the sign) around `minss`/`maxss` (`fieee754`/`vfieee754`), and `fmin`/`fmax` blend in the non-NaN operand around `minss`/`maxss`, which return their second operand on a NaN, by `cmpss $3` and `vblendvps` or `andps`/`andnps`/`orps` on a `mach.Pred 32 1`, also for a scalar (`fextrema_avx`/`fextrema_sse`/`vfextrema`), with a bare `minss`/`maxss` under `math.mode.nnan`; `ieee754minnumber`/`ieee754maxnumber` add the non-NaN selects to `fieee754`/`vfieee754` (`prop`), so they keep the zero tie fix.
  Of `vec` it covers `vec.pzip` (and so `vec.zip`) of `math.arith.add`/`sub`/`mul`/`div`, `math.rt.sq`, and `math.extrema` over `f32` and `f64` vectors of 128, 256, and 512 bits (`addps`, `vaddps %ymm`, `vaddpd %zmm`, `sqrtps`, …), and of `math.abs` (`andps` with a mask from the pool, `fabs`/`vfabs`, also for a scalar, `lit/x86/emit_fabs_vec.mim`); `a * b + c` becomes `vfmadd231ss`/`ps` at every width where both modes allow `math.mode.contract` (x86-64-v3 has FMA, a VEX instruction also next to legacy SSE at `-X x86:vec=128`), whatever its mask, since a lane outside it is undefined, and `mach.load`/`mach.store` of these (`movups`, `vmovups`).
  Of gathers and scatters it covers `mach.gather` as `vgather` (AVX2, `vpgatherdd`, …, mask in `xmm1`) or `kgather`, and `mach.scatter` as `kscatter` (AVX-512, mask in `k1`), for lanes of 32 and 64 bits; a float vector goes through the integer opcode of its width.
  A gather is tied to its pass-through, a zero vector, so it depends on no earlier value; `facts.gathers` turns them on for `alderlake` and `sapphirerapids` always, for `znver4` and `znver5` only under an unknown predicate, and for no other µarch, and `-X x86:vec=128` turns them off (`lit/x86/emit_gather.mim`).
  On Zen 5, they beat a branch per lane 9–16× under a random predicate and are never slower under a predictable one, except a scatter of 4 lanes (3.5 against 2.7 cycles).
  Of masked moves it covers `mach.mload` and `mach.mstore` as `kfloadz`/`kfload`/`kfstore` (`vmovups` with `{%k1}`, merging into the other side of a `mach.pselect` around it) and for integers of 8 to 64 bits as `kvloadz`/`kvload`/`kvstore` (`vmovdqu8`, …), or, with AVX, for lanes of 32 and 64 bits as `fmaskload`/`fmaskstore` (`vmaskmovps`), integers viewed as floats of their width (`lit/x86/emit_mask_move.mim`).
  On Zen 5, eight lanes take 1.6 cycles either way, against 4–5 (predictable) and 42–50 (random) for a branch per lane (for the store on older Zens, see *Known gaps*).
  With AVX-512, 16 lanes of 8 bits take 1.6–2.0 cycles, against 10–18 and 90–99.
  Of predicates it covers `mach.pcmp` of `math.cmp` (`vcmpps`), `mach.pmap` of `core.bit2.and`/`or`/`xor`/`nciff` (`vandps`, …, `vandnps`), `mach.pbits` (`vmovmskps`), `mach.punbits`, `mach.pwiden`/`pnarrow` (`vpmovsxdq`, `shufps`), and `mach.pselect` (`vblendvps`, or `andps`/`andnps`/`orps` without VEX); with AVX-512, all of them on `k` masks at 128, 256, and 512 bits, where a `mach.pselect` around a `vec.pzip` of arithmetic or a sole load is one masked instruction, as is a store of a `mach.pselect` into the lanes it loaded; see *AVX-512 masks*.
  A guard `mach.has_vec b` is decided at run time: `vblendvps` only with VEX.
  The rules of `flanes` read lane 0 of such a vector as the view `mach.view`, another lane of the low 128 bits as a view of a `pshufd`, and a higher one after `vextractf128`/`vextractf32x4` (`lanex`); they broadcast a scalar with `pshufd` (`vpack`) or `vbroadcastss`/`vbroadcastsd` (`vbcast`), and build a vector from its lanes with `unpcklps`/`unpcklpd` and `movlhps` (`vtuple2`/`vtuple4`) and halves joined by `vinsertf128`/`vinsertf64x4` (`vtuple4d` to `vtuple16`), whose scalar operands `mach.view` reads as vectors.
  The 256- and 512-bit rules carry no guard on the Target, since `mach.legalize` leaves no wider vector than `vec_bits`.
  Their roots are an Extract at a literal index, a Tuple, and a Pack (`rules::Other`); a vector that is only the operand list of axioms (`(a, b)` of a scalar `fadd`) is no node, and the lanes of a vector that is one (`b#0 + b#1` η-collapses to `fadd b`) or that a select indexes (`(v#0, v#1)#c` is `v#c`) are.
  The World fuses the lane of a chunk, `(v#c)#j`, into `v#(c, j)`, and the vector of a nested Pack into `‹2, 4; x›`, so `mach::unfuse` splits such an index for the generated matchers and `root_of`, and isel selects the inner vector of a fused Pack.
  `ll.drop_hints` removes the loop hints `ll.vec`/`ll.novec` before (`opt.mim`).
  Any other `core`/`mem`/`math` operation or `mach.load`/`mach.store` left in the selected world is an error naming the axiom.
- `mach.schedule` (`src/mim/plug/mach/schedule.cpp`) is an `RWPhase` that changes no types: it plans each continuation in the old World and threads the instructions onto its `mem.M 0` chain when rewriting that continuation into the new one.
  It places every instruction of a function once with `Scheduler::smart` (as late as possible, but out of loops) in topological order.
  Memory instructions are rethreaded, existing `sched`s re-placed (so the phase is idempotent), all others wrapped in `mach.sched`; every other use of a memory token gets the end of the chain.
  A closed instruction has no place of its own (`Scheduler::is_remat`): it gets a fresh copy right before each use.
  So does a `cc` used as a value; a branch's `cc` stays unscheduled (`mach::Target::is_cond`): it is no instruction, and the branch uses its flags.
  A `cmp`/`test` goes right before its first reader in each continuation that reads it, so its readers in one block share it; spilling recomputes it where something clobbers the flags in between (see *Plan: flags* in `../mach/AGENTS.md`).
  A comparison reads the flags of `mach.flagged x86.sub` (rule `icmp_sub`), which becomes the `sub` of the same operands where that lands in the reader's continuation at 32 or 64 bits, and a `cmp` otherwise (`lit/x86/emit_flags_sub.mim`).
  Instructions that `Scheduler::smart` hoists into a block are appended after that block's own ones, so `chain()` moves the `cmp` of the branch after them, keeping it next to the `jcc` for fusion, or appends a fresh one if other instructions read the old one.
  A continuation without a `mem.M`, a direct-style function with one, and a continuation whose body is no jump are errors.
- `mach.close` (`mach::Close`, `src/mim/plug/mach/close.cpp`) runs right after `mach.schedule`: every join, i.e., every block a jump passes control to, takes the values it uses but does not define as parameters, and every jump passes them.
  A branch target or a return continuation has a single predecessor (EtaConv removed critical edges) and stays nested in it, as in Appel's CPS; since `mem.sink_args`, a branch target takes nothing but memory, and `mach.close` rejects anything else.
  The parameters of a join are sorted by class, `mem.M` first, and a tuple parameter is split into its values, since the later phases handle parameters one position at a time; the signatures of the entry, externs, and return continuations stay as they are.
  A return continuation with live-in values forwards them, together with its own parameters, to a closed version of itself, so a value lives across a call, and is bound to a callee-saved register, only up to the return continuation; otherwise a value live across one call also had to be callee-saved where it is merely an argument of the next.
  It is the only place that iterates liveness to a fixed point.
- `Liveness` (`mach::Liveness`, `src/mim/plug/mach/liveness.cpp`) is a side table over one scheduled function: the blocks of its `mach::CFG` (`cfg.h`) with their chains, in pre-order of the function's late Nest (`Nest(fun, Nest::Place::Late)`) with siblings in `Nest::Node::topo` order, live-in and live-out sets by one backward pass in reverse, and MaxLive per register class (general-purpose, floating-point, flags; spill slots are class `Stack` and unbounded).
  After `mach.close`, only a block with a single predecessor (a branch target, a return continuation, a `mach.constrain` segment) has live-in values; a live-in that the pass cannot see is an error (`is not closed over`).
  A value's class comes from its type: `math.F pe` and a vector of `vec_bits` are `Vec`, `mach.Pred 1 n` is `Mask`, `mach.Spill T` is `Stack`, `mach.Flags` is `Flags` (`mach::Target::cls`), everything else `Gpr`.
  A value is a non-memory result of a chain instruction or a non-memory parameter; a parameter is defined at block entry and a jump uses its arguments, so a parameter is never live-in.
  A branch on an unscheduled `x86.cc` uses its flags; a scheduled `cc` (`setcc`) is a `Bool` value.
  `mach.live` prints it to stdout and is not part of the default pipeline.
- `mach.regalloc` (`mach::RegAlloc`, `src/mim/plug/mach/color.cpp`) runs the three steps below for one function after the other, callees first, so a caller is spilled and colored against the actual clobber set of a known callee.
  Each `Liveness` builds the `CFG` of the function as it is now, so the blocks the spiller replaced and the segments `constrain_fun` split off need no bookkeeping.
  `mach.spilling` and `mach.constrain` run one step alone (ABI at every call) and are testing aids.
- Spilling (`spill_fun`, `src/mim/plug/mach/spilling.cpp`) first keeps at most one flags value live, turning an `add` that would clobber live flags into an `add3` (`Target::keep_flags`) and recomputing a `cmp`/`test` after any other instruction that clobbers them (`Constraint::clobbers_flags`), and then brings MaxLive of the general-purpose class down to `k` (15 by default, `-X x86:k=<n>`) and then the floating-point class down to `k` (16 by default) in a second, independent pass over the function, per function (Braun & Hack, CC 2009):
  - Global next-use distances as a summary per block at its end, plus `2^20` across an edge into a smaller loop depth: a block follows the blocks nested in it and the joins it jumps to forward (reverse `Nest::Node::topo`), and only a recursive SCC repeats until stable; loop depths come from the late `Nest`.
  - `W_entry`: a block nested in the one block that jumps to it takes the candidates in a register at the end of that block; a join takes the candidates that all jumps to it pass in registers first, then those of some, by next use, as each jump counts what it passes in registers and all forward jumps come first in the walk; a loop header takes the candidates used in the loop first, then live-through ones only as far as the loop's MaxLive leaves room.
  - Per instruction: reload missing operands, `limit(W, k − extra)` (`div`/`idiv` need `rdx`), `limit(W, k − #defs)` after it; a call keeps at most `k − 9` general-purpose values across it (six callee-saved registers at `k = 15`) and no floating-point one, since every XMM register is caller-saved.
  - A parameter of the entry or a return continuation is always in a register, a dead one needs none; any other parameter outside `W_entry` becomes a memory φ of type `mach.Spill T`.
  - Next-use distances flow from a jump's argument to the target's parameter.
  - A value is spilled right after its definition (or at its block's entry), and only if it is reloaded or flows into a memory φ; a literal flowing into a memory φ is spilled before the jump, and so is a view, before the coupling reloads, which may take all registers (`lit/x86/spill_view.mim`).
  - A closed instruction is recomputed instead of reloaded.
  - Coupling reloads go right before the jump; a nested block starts with a subset of what is in a register at the end of the block it is nested in, so it needs none.
  - A reload is a new version within its block, and a jump passes the current one, so no SSA repair is needed; a nested block starts from the versions at the end of the block it is nested in.
    Each block whose signature changes is rebuilt as a new Lam exactly once with its memory φs.
  - `mach.spill`/`mach.reload` are pure instructions on the chain via `sched` for either class; `mach::Emitter` coalesces a memory φ with its argument into one stack slot unless their groups interfere, gives each group the lowest free slots in definition order (first fit along a PEO, so the fewest slots for single-slot values), and has `x86.emit` turn them into stores and loads.
- Constrain (`constrain_fun`, `src/mim/plug/mach/constrain.cpp`) runs after spilling: right before an instruction with a fixed operand (`div`'s dividend in `rax`, a shift count in `rcx`) or a two-address operand that stays live, the block jumps to a fresh continuation that takes these operands; the fixed copies are wrapped in `mach.in`.
  Likewise, right after an instruction with fixed results (`div`'s quotient in `rax` and remainder in `rdx`), the live ones go to a fresh continuation as `mach.in rax q`, `mach.in rdx r`, so a precolored live range ends at once; this costs no extra register, as the arguments die where the parameters are defined.
  Before copying a tied operand that stays live, constrain asks `Target::untie` for an equivalent: x86 swaps a commutative operation whose other operand dies there, turns such a `sub (a, b)` into `rsub` (`neg b; add a, b`, tied to `b`), an `imul` by a literal into `imul3` (`imul $b, a, r`), and any other `add`, `inc`, or `dec` into an `add3`; it also swaps one whose result replaces its other operand, a block parameter, at the block's jump (`lit/x86/emit_rotate.mim`).
  This recovers what isel's copy charge misses for parameters; the spiller still counts the copy as an `extra` register, which is conservative.
  The fixed operands, tied operands, and fixed results come from the tables `x86_isel.facts` via `insn_table.h` into `x86::Target::constraint` (`src/mim/plug/x86/target.cpp`), shared with the spiller, the colorer, and `emit`.
  Every operand of an instruction with clobbers is copied as well (`div`'s divisor, which must avoid `rdx`), so its restriction does not reach back to its definition, where the other values live then may hold every other register.
  `mach.spilling` counts these copies as `extra` registers, less the dying operands that no operand without a copy reads (`shl (x, x)` still reads `x`, `lit/x86/spill_dup.mim`); if an instruction would then need more than `k`, the operands to copy leave their registers at it instead and are reloaded at their next use.
  The jump before an instruction that restricts the registers of a class, and one before a call that values live across, passes all live values of that class; otherwise, one that is defined where only `rax` and `rdx` are free could not live across a `div` (`lit/x86/color_split.mim`).
  So every restriction starts at the parameters of a segment, where RN decides the value with the most ∞ options first, counting those that a neighbor with a single option takes (`Colorer::num_blocked`): what lives on also avoids the fixed results, so it comes before a dying operand, which may take one of their registers (`lit/x86/color_wmul.mim`).
  Hence RN never fails if at most `k` values are live, copies included, which `spill_fun` asserts.
  Splitting only where a value finds no register would save no copies: over lit, both cost the same on x86, and splitting everywhere is cheaper on arm.
- Coloring (`color_fun`, `src/mim/plug/mach/color.cpp`) assigns a register to every value of a function that `constrain_fun` has split:
  - It first drops chain instructions none of whose results is used (to a fixpoint), so a result without a use is one whose register its instruction implies (`div`'s remainder); and it sets every block's filter to `ff`, since rebuilding a jump must not inline its target (pruning can make both targets of a branch α-equal, and the World then folds the branch).
  - One PBQP per register class with 16 options: `rsp` is ∞ and callee-saved registers cost 8 in the general-purpose one, all XMM registers are caller-saved and reserved ones do not exist in the floating-point one.
    A dead parameter is no node.
    `-X x86:color-dot=<file>` writes each function's graph in Graphviz DOT format (`Colorer::dot`): a value lists its registers by cost, and as an edge matrix has one cost for any two different registers, an edge shows interference, a tie, or a copy instead of the matrix.
  - Interference edges (∞ on the diagonal) between a definition and every value live after it or defined along with it; tie edges (∞ off the diagonal) between a two-address result and its tied operand; fixed operands and results are precolored (general-purpose only); clobbers are ∞ on the operands (`rdx` at `div`); values live across a call are ∞ on the nine caller-saved general-purpose registers or on all 16 XMM registers, or only on the clobber set of a known callee.
  - `Target::extra_size` costs 1 per byte in the general-purpose one, capped at 7 per value (`Colorer::sizes`): a REX prefix that only `r8`–`r15` need, and the ModRM byte of `add`/`sub`/`and`/`or`/`xor`/`cmp`/`test` with a 32-bit immediate in any register but `rax`.
    It does not know the longer VEX prefix, the REX prefix of `sil`/`dil`, and the longer addresses with `r12`/`r13`/`rbp` as base.
  - Copies are preferences: a jump argument and its parameter get an edge that costs `Unit * copy_cost` off the diagonal; entry parameters prefer their SysV argument registers (`rdi`…`r9`, `xmm0`…`xmm7`), call arguments theirs, a return continuation's parameters and the returned values prefer `rax`/`rdx` and `xmm0`/`xmm1` in order of their class (`mach::ret_locs`), and beyond those, outside the C ABI, `rdi`, `rsi`, `rcx`, `r8`–`r11` and `xmm2`–`xmm7`; the results of a known callee with `own_results` prefer its `Conv::results`, and its own returns prefer nothing.
  - A parameter that continues the argument of its first predecessor pays nothing for a callee-saved register if both share it (a negative cost on the diagonal), so a live range pays once, however many splits and loop headers it passes.
    If each piece paid, a copy to a caller-saved register would be as cheap as staying in place for a few pieces.
  - Nodes are created in the block order of `Liveness` (a pre-order of the late Nest, which visits a dominator first) and within a block in definition order, the reverse of a PEO; `rn_priority` reverses it, so RN decides an earlier definition first, and among values defined together (a block's parameters, an instruction's results) the one with the most ∞ options first (`Colorer::num_blocked`).
    With the order the other way round, a long-lived value was decided after the short-lived values defined during its life and found every register taken.
  - The rewrite wraps every use in `mach.in r v`, with `r` an XMM register for a `math.F pe` value; a whole tuple of values (a block's variable, or an instruction passed whole after η-reduction) is rebuilt from its wrapped projections.
  - One `Assign` rewrites both classes at once; a checker then recomputes `Liveness` on the result once and verifies the invariants below; any violation is an error naming the values.
- `x86.load`/`x86.store` work on `mem.M 0`; `mach.legalize` rejects another address space.
- `x86.emit` (`src/mim/plug/x86/emit.cpp`) writes GAS text in AT&T syntax to `<world>.s` (`-X x86:o=<file>`) on the registers of `mach.regalloc`:
  - It walks each function's blocks with their chains from `Liveness` and reads "where does `v` live" off the `mach.in` nodes (plus the implied registers of fixed results); an operand that is no `mach.in` and no literal is an error.
  - Instructions use the registers directly; a two-address result is in the register of its tied operand, which `assert`s check.
  - A jump, a call (arguments into the SysV registers, then the results from `rax`/`rdx` and `xmm0`/`xmm1`, or more result registers, into the return continuation's parameters), a return (into the same registers), and the entry (from the SysV registers into the parameters) are parallel copies: spill slots first through a free register (see `../mach/AGENTS.md`), else through `rax`, which a save slot keeps meanwhile (memory φs, in dependency order with a slot that breaks cycles, `mach::Emitter::sequence`, `lit/x86/emit_slot_copy.mim`), then the stores that `mach::Emitter::fold_spills` folds an entry spill into, register moves in dependency order with three `movq`/`movaps` through a free register for a cycle, else an `xchg` (three `xorps` for XMM ones, `kxorq` for masks), then immediates; a dead parameter receives nothing.
  - A call or jump to an address is `call *%r` or `jmp *%r`, with `r11` as `addr_reg`; `mach.code` is `leaq f(%rip)`, or a load from the GOT for a bodyless function.
    A landing block starts with a `leaq` that computes `rsp` from the address of its record (`Emitter::restore_sp`).
  - Flags are emitted where `mach.schedule` placed the `cmp`/`test`; `mach.regalloc`'s checker has verified that nothing clobbers them before their last reader, also across a `mach.constrain` split between a `cmp` and its `cmov` (`lit/x86/emit_cmov_split.mim`, `lit/x86/emit_flags_clobber.mim`).
  - The frame is `rsp`-based and has no frame pointer, so `rbp` is an ordinary callee-saved register: the callee-saved general-purpose registers that hold values are pushed, and `subq` makes room for the outgoing stack arguments of calls at the bottom (`Emitter::out`) and the spill slots and `mach.slot` areas above them, so that `rsp` is a multiple of 16 at calls; a leaf without slots or saved registers has no prologue at all.
    A leaf keeps up to 128 bytes of slots in SysV's red zone below `rsp` without a `subq` (`Emitter::red_zone`), since nothing in the body pushes (`lit/x86/emit_red_zone.mim`).
    A spilled vector of 16, 32, or 64 bytes takes a slot aligned to its size and moves with `movaps`/`vmovaps`; beyond 16 bytes, the prologue realigns `rsp` with `andq` and keeps the caller's `rsp` in the slot after the others, through `rax`, which it pushes and restores, since no register is free there yet; the epilogue reloads `rsp` from that slot, and `load_slot` finds the stack arguments through it, borrowing `rax` for one of another class (`Emitter::realigns`, `lit/x86/emit_stack_args.mim`).
    A result beyond the result registers takes an incoming slot below the arguments, which a realigned frame reaches through the caller's `rsp` in `rax` (or `rcx`, if `rax` holds the value), kept in a save slot meanwhile; a call that returns to the caller copies its callee's ones there by `pushq`/`popq`.
    `mach::Emitter::run` lays out the whole frame before the body, since `leave` is emitted inline: spill slots and `mach.slot` areas by first fit (`lay_out`, an area interferes with everything), the cycle slot, and the save slots that `Emitter::saves` asks for.
  - A float literal is a 16-byte-aligned constant in one `.rodata` pool per output file (`f64` uses both halves, `f32` the low one), loaded RIP-relative by `fmov`, except `+0.0`, which `xorps` zeroes (`lit/x86/emit_float.mim`).
    A vector literal goes into the same pool (`mach::AsmEmit::pool`, keyed by its words and aligned to its width), which `fmov` loads with `movups`.
    A literal, possibly under `mach.view`, as the last operand of an instruction with a memory form `rm` or `rmx` is a memory operand into the pool (`Emitter::lit_mem`), padded to the 16 bytes that a packed legacy-SSE operand reads, a scalar with the words of its `fmov`.
    A rule writes such an operand itself, as the sign mask of `fabs`/`vfabs` (`pand`, form `rmx`, as a scalar reads 128 bits), the sign bits that `viflip`/`vinflip` `vxor` into both operands, the ones of `pnot` (`pxor`), and the byte selector and lane bits of `vpunbits` (`pshufb`, `vand`, `pcmpeq`).
    A literal of the program becomes one where `gen` gives a hole `FRegPool`: a float or vector meta variable that the rhs only uses as the last operand of instructions whose memory form is one opcode (`x86_isel::Gen::reads_pool`), so `addps` of `‹4; 1.5›` is `addps .Lpool0(%rip), %xmm1`; isel resolves the hole to the literal (`Want::Pool`), except for zeros and ones, whose idioms load nothing (`lit/x86/emit_pool_operand.mim`).
    `fcmp` takes one too, as `emit` prints `ucomiss` itself.
    A literal that a loop or at least three instructions read is held in a register instead, as far as one is spare (`Target::holds`, see `../mach/AGENTS.md`, `lit/x86/emit_hold.mim`).
    Legacy SSE may fold a packed operand only from aligned memory, which the pool is, so the packed `rm` rows serve only the pool: no rule folds a load into packed arithmetic.
  - A float comparison is `ucomiss`/`ucomisd` plus `setcc`; an unordered one sets ZF, PF, and CF, so `e`, `l`, `le`, `ug`, `uge`, and `une` need a `jnp` over a fixup, and `f`/`t` are a constant.
    Isel only produces `e` and `une` of these: `x86_isel` turns `l`/`le`/`ug`/`uge` into the converse `g`/`ge`/`ul`/`ule` of the swapped operands.
  - `fsel.<c>` branches around a `movaps`, and its normalizer fuses a condition code into it as that of `cmovcc` does.
  - `i2f`/`f2i` are `cvtsi2ss`/`cvttss2si` at the operand's size; `f2f` is `cvtss2sd`/`cvtsd2ss`.
  - `mach::layout` (`src/mim/plug/mach/layout.cpp`) is the one place that schedules the blocks; the emitter only encodes jumps and branches against the next block.
  - Blocks are laid out by chasing each block's last jump (a jump's target, a call's return continuation, a branch's else target) and fall through to the next block where possible.
  - A block without instructions whose jump needs no moves is skipped: every jump, branch, and fall-through to it goes to its final target (`Layout::forward`).
  - A branch whose then target comes next branches on the negated condition (`Target::negate_cc`, or `branch_if` with `unless`) to its else target.
  - A loop whose header branches out of it and has exactly one latch, which can fall through to it, is rotated: the chain enters at the header's in-loop target, the latch comes right before the header, and the exit follows it; the loop is entered by a copy of the header's test if that is all the header does (`Layout::dup`), as LLVM's guard, else by a `jmp` to its header (`lit/x86/emit_rotate.mim`).
  - Every function and every block whose loop depth exceeds that of the block before it is aligned to 16 bytes (`.p2align 4`), as LLVM aligns functions and loop tops.
  - Any other block that is only a test and a branch (`Layout::dup`) is emitted in place by each jump to it that cannot fall through, which saves a taken `jmp` per edge; a DFA state of `lit/regex/match_mail.mim` has one predecessor per edge, and rotating such states instead cost up to 45% (`lit/x86/emit_dup_test.mim`).
  - A truncation to `i8`, `i16`, or `i32` is the view `mach.view` (rule `truncv`), so it needs neither a copy nor a register of its own; one to `Bool` is an `and $1` of the source viewed as `i32` (rule `trunc1`).
  - A non-external callee is emitted as a local function `<name>_<gid>`; an external declaration is called by its symbol.
- `x86.cmovcc.l (f, x, y)` yields `y` if `l` holds, like `(x, y)#cond`.
- `x86.isel` follows *Instruction Selection with PBQP*: the rules are data, the `rules::Rewrite` rows of `x86_isel` (see *Staging*).
  An `Alt` points to its row directly, and a hole has the row's `rules::Want`, whose `Param`/`Lit` never convert; the row's `rules::Ty` is the non-terminal of the replacement.
  One instruction is one rule per operand form (`alu`, `rm`); a family that takes the operation names a row after the root of its lhs (`alu(core.wrap.add)`).
  The marker `reg_imm x` (`reg_sh` for a shift count, by the operand kind `u8imm` in `facts.imm_kinds`) makes a hole `RegImm` (`RegSh`): `append` resolves it to `Imm` (`Sh`) for a literal that fits and to `Reg` otherwise, so the register and the immediate form are one rule.
  `facts.imm_ops` states which operand of which instruction takes which marker, so a rule leaves it bare (`alu`, `shift`, `icmp`, `store`, `mr`); `pow2`/`upow2` put the count under `log2`.
  A swap whose operands differ only as `RegImm`/`RegSh` (`Rewrite::copy_swaps`) is kept only if it saves a copy, since the normalizers put a literal right already.
  A rule that maps a cover's memory (an `rm` rule) requires the availability of the root's holes at the load whose memory the replacement takes over (`holds`).
  `root_of` says which rules a Def is a root for: those of its axiom if some rule has it as root, those of a `rules::Other` for an Extract, a Tuple, or a Pack; every other Def is no node.
  The generator puts the rules of a root next to each other and indexes them in `rules::roots`; a matcher does not check the root's axiom again.
  Every rule is a rule of `x86_isel`.
  An Extract at a dynamic index has the root `rules::Other::Select`, which is how the rules for a select `(x, y)#c` apply.
  Which operand sizes an x86 instruction takes is stated by the `refly.check` in its codomain; `x86_isel.gen` instantiates a family only at sizes it accepts.
  `match` tries every rule with the Def's root; an operand of a node is a projection of its argument; an inner node must be `sole` (its value and its parent's operand tuple have no other user; under a select, the tuple or the index of the Extract).
  A match is an `Alt` with typed `Demand`s on the operands and the inner nodes it covers (`Cover`).
  `ISel::prepare()` builds the PBQP generically from that: every operation with a match is a node, inner alternatives are the classes of covers with equal demands (resolved bottom-up), edges price `conv` between rule type and hole type, and all-zero edges are left out.
  A `Zx` is a register whose bits above its size are zero, so the no-instruction view `mach.zext d v` reads it at a wider size: a load and `mov` yield one, as `emit` zero-extends them, as does `trunc1`, whose `andl $1` clears the rest of the register, and the views of `select8`/`select1` and `udiv8`, whose `i32` result of zero-extended operands stays below 256; `x86.zero` (`movzbl r, r`) makes one, and it is a register for free.
  A hole under the marker `zx` wants a `Zx` (`mul8`, `udiv8`, `select8`/`select1`, `zext`), so a load with several users serves each widening without a `movzx`; a `Zx` hole rides on edges like any conversion, unlike a fold, which needs a sole load (`lit/x86/emit_zx.mim`).
  Since conversion chains ignore sizes, a direct `Lit → Reg` `mov` stays next to `movz`: without it, `abs` then `lea` tie with it and win.
  Conversions are rules of `x86_isel` whose lhs is all of their meta variables (`rules::conversions`: `base` makes a register an `mach.Base`, `lea` an address a register, `scale1`/`unscale` a register a `Scaled` and back, under the guard `lit x` a literal `abs` an absolute address and `mov`/`movz` a register/`Zx`, and `zero`/`unzx` a register a `Zx` and back); `rules::Chains` takes the cheapest chain between any two non-terminals at compile time (`rules::chains`), `conv` prices a hole by it, and `convert` replays it.
  A literal operand or a literal replacement is `Ty::Lit` and fills `Imm`/`Sh` as it is; `key` lets the value projection of any memory operation stand for it.
  The conversion `abs` makes a literal an `x86.absolute`, whose normalizer makes it the displacement if it fits (else it moves it into a register), and the `x86.lea` normalizer reduces `addr (0, b)` to `b` and `addr (d, 0)` to `d`.
  The rewrite is generic too: a root alternative's rule builds the replacement, `hole` converts an operand's replacement from its rule's non-terminal to the hole's type, and an inner node defers to the root of its match.
  The fallback cover takes each node's first atomic alternative instead of trusting the table order, and `x86_isel.gen` verifies the rule set itself (see *Solvability*).
  `-X x86:isel-dot=<file>` writes the graph in Graphviz DOT format (`ISel::dot`): a node lists its matches with their `rules::Rewrite::insns`, and the nodes of a chosen match form a cluster; `isel-in-dot` is the World it covers.
- `Want::Sh` is a shift count: any literal, since x86 masks it, where `Want::Imm` must fit a sign-extended `i32`.
  `Want::Log2` is a literal power of two, which `hole` replaces by its logarithm; the marker `log2` makes a product a shift (`lit/x86/isel_pow2.mim`).
  `Want::Mask` (marker `reg_mask`, `Target::fits_mask`) is a logical immediate, which only `arm` has.
- `x86.emit` prints a literal operand as `$c` (it must fit a sign-extended `i32`) and rejects one where the instruction needs a register.
- Address rules: a pointer is an `I64`, so the address forms are rules of `core.wrap.add` (`index_disp`, `base_index`, `disp`, `index`), declared after `arithmetic` to lose a tie against its `add`.
  The `core.wrap.add` normalizer pulls a literal out of a nested sum, so a displacement sits outermost; `mach.legalize` leaves nested `lea`s left-nested, `(p + row) + col`.
  A literal summand that fits `i32` is the `disp`, `p + (x + i)` puts `p + x` into the base with an `x86.lea`, and any other summand is the index.
  Since a base and an offset commute, which of two equally cheap covers isel picks depends on the solver, e.g. `lea (r + c·4) + a` instead of `lea (a + r) + c·4` for a row-major access (`isel_addr.mim`).
  An index is the non-terminal `Scaled` (`[I64, I2]`, the hole marker `scaled i`): the `scale` family makes a `core.wrap.mul` by 2, 4, or 8 or a `core.wrap.shl` by 1, 2, or 3 one, any other register takes scale 1, so a product shared by several addresses is one node that each folds.
  `base_index` keeps `x` a register, so it and the scaled `i` differ and both orders of the `add` stay matches; with both `Scaled`, the generator drops the swap and `p + i * 4` can land in the `lea` of a loop.
  Of two matches that cost the same, the solver keeps the first, so the rules come larger first; within a root, the table follows the declaration order of `x86_isel`'s annexes, where a closed `rule` is an annex of its own and a family's instances sit in their tuple.
- `<op>_rm` folds a sole load into `add`/`sub`/`and`/`or`/`xor`/`imul` (and `frm`/`fcmp_rm` into the float arithmetic and comparisons) as `x86.rm f (m, a, addr)` (`op r, addr`), and `ffma_rm` a factor of a scalar fused multiply-add as `x86.rrm x86.fma (m, c, a, addr)` (`vfmadd231ss addr, a, c`): the user moves to the load's place in the memory order, so its other operand must be in scope of the load's block and must not depend on the load.
  `mr` folds a store right behind the load (the load's memory has no other user) of an operation on the loaded value to the same address into `x86.mr f (m, addr, b)` (`op addr, r/imm`; not `imul`).
  `cmp`/`test` do not fold since spilling may recompute them, and `div` does not since `cltd` clobbers the index register.
- `x86.div`/`idiv` yield quotient and remainder as a pair, so a quotient and a remainder of the same operands share one instruction; since `div` traps, the rules of `core.div` place it with `mach.sched` on its own `M`, which keeps it in the memory order and below any test of its divisor (`lit/x86/emit_div_order.mim`), and the normalizer of `mach.sched` merges such a placement right after the same one, so a quotient and a remainder side by side on the chain still share one (`lit/x86/emit_divrem.mim`); `mach.slot n` reserves `n` frame bytes on the `mem.M` chain.
- The rules `inc`, `dec`, and `dec_sub` turn `a + 1` and `a - 1` (as `a + ⊤`, or a `core.wrap.sub` with a mode) into `inc`/`dec`; they tie with `add $1` and come first, and `keep_flags` makes them an `add3` like `add` (`lit/x86/emit_inc.mim`).
  There is no memory form `incl (mem)` yet.
- The rules `mul8`, `udiv8`, `select8`, and `select1` widen `i8`/`Bool` operations to `i32` (a `Zx` view, the instruction, then `mach.view` back to `i8` or `Bool`), since `imul`, `div`, and `cmovcc` have no 8-bit form; `mach.legalize` widens every other narrow division, so `udiv8` is only the atomic rule of a quotient by a power of two.
- `movsx` reads a `Bool` as `1`, so `bsext8` … `bsext64` sign-extend one as `0 - zext b` (`lit/mach/emit_not.mim`).
- A select is `cmovcc.ne (test (c, c), x, y)`; `x86.cmovcc`'s normalizer turns it into `cmovcc.l (f, x, y)` if `c` is `cc.l f`, so a `cmp` feeding a `setcc` and a `cmov` stays one.
  `itest` tests `a & b` by `x86.test (a, b)`, unless something else needs the `and`, whose flags `mach.peephole` then shares (`lit/mach/test_bit.mim`).
- `mach.vwiden` is a `vpmovzx`/`vpmovsx` of the low lanes, to which `pshufd` (128 bits) or `x86.ihalf` (`vextracti128`, `vextracti64x4`) first moves an upper half.
- A 32-bit instruction clears the upper half of its register, so `alu_zx` and `shift_zx` yield a `Zx`, as do `vpbits` and `kpbits`, and a later zero extension is free.
- A 64-bit `div`/`idiv` tests `(a | b) >> 32` through `rdx`, which it clobbers anyway, and divides by `divl` if that is zero, which leaves `rdx` zero as `divl` needs it; LLVM does so on every µarch of the catalog, and on Zen 5 it measured neutral (`lit/x86/emit_div64.mim`).
- `core.nat.sub` saturates as `cmovcc.b` on the flags of `sub (a, b)`, `sub (a, b)`, and `mov 0` via the select rule and `icmp_sub`; `div`/`idiv` trap on a zero divisor and on the lowest value divided by `-1`, so `mach.legalize` guards a non-literal divisor of a `core.divnz` (`Target::traps_div`): an unsigned one as `umax (b, 1)`, which the rule `nonzero` selects as `cmp $1, b` and `adc $0, b` (`x86.adc`, `lit/x86/emit_divnz.mim`).
- Tests: `lit/x86/types.mim`, `lit/x86/isel.mim` (with `-o` round-trip), `lit/x86/isel_imul8.mim`, `lit/x86/isel_nlogic.mim`, `lit/x86/isel_mr_shared.mim`, `lit/x86/isel_index_shared.mim` (a shared scaled index), `lit/x86/isel_index_shl.mim`, `lit/x86/isel_disp_shared.mim` (look-through), `lit/x86/isel_abs.mim` (literal addresses), `lit/x86/isel_addr.mim` (merged offsets), `lit/x86/isel_rules.mim` (the generated C++), `lit/x86/isel_select.mim`, `lit/x86/isel_lea.mim` (an `add` that would need a copy), `lit/x86/isel_slot.mim`, `lit/x86/isel_slot_dyn.mim` (a dynamic size is an error), `lit/mach/legalize_index.mim`, `lit/mach/close_shared_target.mim` (a branch target that is also a jump target), `lit/x86/conv_fold.mim`, `lit/x86/addr_fold.mim`, `lit/x86/emit_run.mim`, `lit/x86/emit_nat.mim` (the `Nat` lowering of `mach.legalize`), `lit/x86/emit_cf.mim` (loop with a parameter swap, recursion), `lit/x86/emit_branch_or.mim` (short-circuited `or`/`and` branches), `lit/x86/emit_cmp_swap.mim` (a literal left operand under every converse predicate), `lit/x86/emit_test0.mim` (a comparison with 0 as `test`), `lit/x86/emit_flags_reuse.mim` (`mach.peephole`: a `cmp` after `sub` and a `test` after `and`/`inc` go, one after `add` for `<` stays), `lit/x86/emit_add3.mim` (an 8-bit `add` that would need a copy), `lit/x86/emit_inc.mim`, `lit/x86/emit_inc_loop.mim` (`i + 1` passed only to a loop header), `lit/x86/emit_divnz.mim` (the `cmp`/`adc` guard of a `core.divnz`, a division by zero that does not trap, against `ll`), `lit/x86/emit_div64.mim` (`divl` for 64-bit operands that fit 32 bits), `lit/mach/emit_abs.mim` (`core.abs` as `neg`/`cmovs` and `cmp`/`cneg`, an `i8` one as a select, against `ll` and on arm), `lit/x86/emit_rotate.mim` (a rotated loop entered by a copy of its test), `lit/x86/emit_dup_test.mim` (a test with two latches duplicated into each), `lit/x86/emit_rsub.mim` (a `sub` that overwrites its dying subtrahend), `lit/x86/emit_imul3.mim` (an `imul` by a literal whose operand stays live), `lit/x86/emit_narrow.mim` (8-bit arithmetic in 32-bit registers), `lit/x86/emit_zx.mim` (a load with several users widened without a `movzx`, a truncation to `Bool`, and a `movzbl` straight from a truncated register), `lit/x86/emit_cmov_split.mim` (flags across a constrain split), `lit/x86/emit_flags_clobber.mim` (flags shared by two `cmov`s and recomputed after an `xor` that clobbers them), `lit/x86/emit_flags_lea.mim` (an `add` between them as a `lea`), `lit/x86/emit_flags_sub.mim` (a comparison on the flags of a `sub`, which needs no copy of its tied operand, recomputed by a `cmp` after an `xor`, a `cmp` for a `sub` in another block and at 8 bits, and no `rsub` for a `sub` whose flags are read), `lit/x86/emit_addr.mim` (folded address modes), `lit/x86/emit_rmw.mim` (`rm`/`mr`), `lit/x86/emit_pbqp.mim` (competing folds), `lit/x86/sched.mim`, `lit/x86/sched_join.mim` (one placement in the dominator), `lit/x86/sched_loop.mim` (hoisting), `lit/x86/sched_remat.mim`, `lit/x86/sched_closed_tuple.mim`, `lit/x86/sched_no_mem.mim`, `lit/x86/sched_no_chain.mim`, `lit/x86/live_loop.mim`, `lit/x86/live_call.mim`, `lit/x86/size_imul8.mim`, `lit/x86/size_add5.mim`, `lit/x86/spill_loop.mim` (live-through values spilled outside the loop), `lit/x86/spill_phi.mim` (memory φ of branch targets), `lit/x86/spill_view.mim` (a view passed to a memory φ, spilled before the jump's reloads), `lit/x86/spill_dup.mim` (a dying operand read by two slots of a constrained instruction), `lit/x86/spill_ssa.mim` (a reloaded value passed on), `lit/x86/spill_unread_args.mim` (arguments that a known callee ignores), `lit/x86/spill_call.mim` (callee-saved limit), `lit/x86/spill_float.mim` (a float across a call), `lit/x86/constrain.mim` (also at `k = 3`), `lit/x86/color.mim` (fixed results, a value across a call; also at `k = 3`), `lit/x86/color_div.mim` (eight divisions at once), `lit/x86/color_split.mim`, `lit/x86/color_wmul.mim` (values that have to change registers at a `div`, also with a handler's own address among them), `lit/x86/constrain_closed.mim` (segments without a free variable), `lit/x86/emit_ipra.mim` (a known callee's own parameter register and clobber set), `lit/x86/emit_ipra_float.mim` (a double in a register across known calls), `lit/x86/emit_stack_args.mim` (incoming stack arguments of both classes, called from C, also in a realigned frame, whose tail jump with stack arguments calls and returns; outside the k sweep, as its entry needs eight registers), `lit/mach/emit_call_stack_args.mim` (outgoing stack arguments of both classes to C and to a Mim external, literals among them, and to a known callee out of free caller-saved registers, on both backends; outside the k sweep), `lit/mach/emit_put_split.mim` (stack arguments stored before the `div` that splits the calling block, to a callee with stack results; outside the k sweep), `lit/mach/emit_view_slot.mim` (a view spilled at a jump into the slot that a value has until then, both backends), `lit/mach/emit_vec_stack_args.mim` (vectors of 16 and 32 bytes on the stack of recursive and known functions, both backends), `lit/mach/emit_stack_args_forward.mim` (incoming stack arguments passed on from a block whose only parameter is its memory), `lit/mach/emit_mem_arg.mim` (structs that SysV passes in memory, in both directions, among scalar stack arguments, and by tail jumps), `lit/mach/emit_many_results.mim` (eight results of each class from a recursive function, four from a known one, both backends), `lit/mach/c_many_results.mim` (an external with more results than C returns in registers is an error), `lit/mach/emit_stack_results.mim` (results of both classes beyond the result registers, together with stack arguments, through a recursive, a known, and a forwarding function, both backends), `lit/x86/emit_stack_results_realign.mim` (stack results from a realigned frame, stored and forwarded through the caller's `rsp`), `lit/mach/spill_view_arg.mim` (a view as the argument of a loop parameter), `lit/x86/emit_red_zone.mim` (a leaf's memory φs in the red zone, run at `k = 4`), `lit/x86/emit_slot_copy.mim` (a cycle of memory φs that borrows `rax` at `k = 2`, run), `lit/tensor/fc_exec.mim`, `free_temps.mim`, `reduce_exec.mim`, `hlo.mim`, and `hlo_train.mim` (run natively against their drivers: tuple parameters, values across chains of libm calls, dead loop-carried values, `math.is_finite`), `lit/x86/isel_float.mim` (the float rules, with `-o` round-trip), `lit/x86/emit_float.mim` (float arguments and the pool), `lit/x86/emit_float_cmp.mim` (NaN semantics of every predicate kind, two fixups), `lit/x86/emit_float_unary.mim` (abs, sqrt, div, select, `f2f`), `lit/x86/emit_fabs_vec.mim` (`abs` of vectors of 128, 256, and 512 bits by a pool mask, run natively), `lit/x86/emit_pool_operand.mim` (program literals as pool operands of packed and scalar float and of integer arithmetic at all three widths, run natively), `lit/x86/emit_mask_move.mim` (masked loads and stores next to an inaccessible page with SSE, AVX2, AVX-512, and against `ll`), `lit/x86/emit_heap_mask.mim` (a continuation on the heap that keeps a mask of 16 or 64 lanes in its record), `lit/x86/emit_mask_move_wide.mim` and `emit_mask_move_64.mim` (32 and 64 lanes, whose masks `kunpck` joins, and vectors of that many lanes built from scalars; 64 lanes with SSE, AVX-512, and `ll`), `lit/x86/emit_mask_move_dyn.mim` (dynamic consecutive indices and a loop with a masked last iteration), `lit/x86/emit_gather.mim` (gathers and scatters under an unknown predicate with AVX2, AVX-512, and as branches, against `ll`), `lit/x86/emit_hold.mim` (constants of a loop held in registers, at `k = 3` only one of them, and a constant of a loop with a call as a pool operand, run natively), `lit/x86/emit_float_u2f.mim` (unsigned conversion through `i64`), `lit/mach/conv_unsigned.mim` (`i64` rounded once through the sticky bit, narrow integers, against `ll` and on arm), `lit/mach/bitcast.mim` (packed arrays and float bits, also on arm), `lit/mach/div_const.mim` (division by literals of every width and sign against a run-time divisor), `lit/x86/emit_div_const.mim` (no `div` by a literal), `lit/mach/isel_fold_call.mim` (no load folds into an FMA after a call that its memory precedes), `lit/x86/emit_float_spill.mim` (a float `mach.spill`/`mach.reload` pair in the assembly), `lit/x86/emit_float_rm.mim` (folded float loads into arithmetic, `ucomiss`, a conversion, and `sqrt`), `lit/mach/emit_fma.mim` (fused multiply-add on both backends), `lit/mach/emit_ivec.mim` (integer vectors at 128 and 256 bits, saturating and expanded, also with SSE and AVX-512 and on arm, against `ll`), `lit/mach/sat.mim` (scalar saturation on every backend), `lit/mach/emit_icmp.mim` (every integer predicate on lanes of each size, selects by them and by bits, against `ll` with SSE, AVX2, AVX-512, and on arm), `lit/mach/emit_vconst.mim` (pool constants shared by their uses, the zero and all-ones idioms, a literal vector passed to a loop), `lit/x86/emit_vec.mim` (packed `f32`/`f64` arithmetic through memory and 16-byte spill slots, run natively), `lit/x86/emit_lanes.mim` (lanes read, broadcast, and built), `lit/x86/emit_vec_split.mim` (`«8; F32»` and `«3; F64»` split at `-X x86:vec=128`, a dynamic lane index), `lit/x86/emit_avx.mim` (`«16; F32»` and `«8; F64»` in `ymm` by default, in `zmm` on `znver4`, and in `xmm` at `-X x86:vec=128`, run natively under the lit features `avx2`/`avx512`; no legacy SSE next to VEX, and `vzeroupper` before the return), `lit/x86/emit_pred.mim` (predicates of both widths from comparisons, an `or`, blends, and a predicate parameter, against `ll`), `lit/x86/emit_pred_conv.mim` (lanes, memory, widths that meet and convert directly, scalar `Bool`s, split comparisons, `vec.bits`/`vec.unbits`, scans, and a dynamic lane, with AVX, SSE, and AVX-512 against `ll`), `lit/x86/emit_mask.mim` (merge- and zero-masked arithmetic and `vblendmps` on `znver4`, against `ll`), `lit/x86/emit_mask_mem.mim` (masked arithmetic of 256 bits, masked loads and a masked store on `znver4`, against `ll`), `lit/vec/select_narrow.mim` (the masks that `vec.select` narrows), `lit/x86/emit_pzip.mim` (a dynamic mask, split at 128 bits, against `ll`), `lit/x86/emit_vec_loop.mim` (loop-carried vectors that `Scalarize` keeps, one indexed dynamically), `lit/x86/emit_vec_abi.mim` (vectors as C parameters and results under `vec.zip`; outside the k sweep), `lit/mach/emit_abi.mim` (structs of every SysV class by value between C and Mim in both directions, also on arm under QEMU; outside the k sweep), `lit/x86/emit_sret.mim` (a 24-byte result through the hidden pointer, both directions), `lit/mach/libcall.mim` (libm calls in both formats), `lit/mem/strlen.mim` (`mem.strlen` as a call of `strlen`), `lit/mach/emit_code.mim`, `lit/mach/emit_code_cont.mim`, and `lit/mach/emit_code_abi.mim` (functions as values), `lit/x86/emit_code_lit.mim` (a call of a literal address), `lit/mach/emit_code_open.mim` (the diagnostic for an open function as a value), `lit/mach/emit_cont.mim` and `lit/mach/emit_cont_fp.mim` (jumps out of calls to a landing block, whose values are in slots and registers of each class), `lit/mach/emit_cont_c.mim` (the same between C and Mim), `lit/mach/emit_cont_args.mim` (the diagnostic for a landing block with stack arguments), `lit/mach/emit_lift.mim` and `lit/mach/emit_lift_args.mim` (functions that use values of an enclosing one), `lit/mach/emit_dispatch.mim` (dispatches among more than two blocks, functions, or addresses), `lit/mach/emit_tail_slot.mim` (a jump that must keep the frame), `lit/mem/malloc_load_store.mim` and `lit/mem/alloc.mim` (`malloc`/`free`); `lit/x86/emit_cf.mim` also runs at `k = 3`.

Known gaps and bugs, as of 2026-12-31.

- Masked moves: without AVX-512, lanes of 8 and 16 bits branch, as AVX2 has no masked move for them, and on AVX2, a load, select, and store of the same address blends and stores all lanes.
  AVX2 masked stores are unmeasured on Zen 2 and Zen 3, where `vmaskmovps` to memory is known to be slow (microcoded).
  On such a machine, compare them with a branch per lane, under a predictable and a random predicate; if they lose, turn them off per µarch, as `facts.gathers` does for gathers.
- Gathers and scatters: 16 lanes with 64-bit addresses and 2 lanes of 64 bits take no instruction but branch, or unroll under a literal predicate.

- No native backend handles an integer wider than 64 bits: `mach.legalize` splits no 128-bit `core.wrap`, `core.icmp`, or shift into halves, which an `adc`/`sbb` chain (`adds`/`adcs` on arm) would then join through the flags.

- Integer vectors: no 8-bit shift or multiply, no shift by a vector without AVX2 (32 and 64 bits) or AVX-512 (16 bits), no 64-bit `pmull`, `pmin`/`pmax`, or `psra` without AVX-512; each is an isel error, which `mach.legalize` could avoid by unrolling.
  An unsigned comparison of lanes without AVX-512 flips both operands with a `pxor` from the pool, or for `ule`/`uge` tests `pmaxu`/`pminu`; a complemented predicate takes another `pxor` from the pool.

- Code size: `.text` is about `llc -O2`'s (`hlo` 9435 against 9204 bytes, `hlo_exec` 1346 against 1456, `attn` 5231 against 6211), of which the alignment of loop tops pads 5–15 % and `mach.rescale` saves induction variables that differ by a constant; the remaining spill code, 1.6× (`hlo`) to 1.8× (`hlo_exec`) as many stack accesses as `llc`, holds values of outer loops across libm calls beyond the six callee-saved registers, where cycles are even.
- `mail_short` takes 1.14× the cycles of `llc` (Zen 5), with 44 against 33 taken branches and 6.9 against 1.9 op-cache misses per call: `llc` tests `-` and `_` branch-free with `setcc`/`test`, where `mach.short_circuit` branches on each, and the layout is frequency-blind (see `../mach/AGENTS.md`).
  Before loop tops were aligned, it moved between 1.07× and 1.3× with the function's offset alone; it still moves by ±5 %.
- Closures run natively, also those that capture a return continuation: `clos` leaves every `Cn` that never returns to `mach`, so it is a `mach.cont` as without `clos` (see `../mach/AGENTS.md` and `../clos/AGENTS.md`).
  A `Cn` whose domain has a type that depends on an argument does not (`Legalize::fun_type`).

Open bugs and risks (wrong code or a crash is possible, or only a later check catches it):

- A two-address instruction whose tied operand is a literal (`sub (5, x)`) has no tie (`Target::constraint` drops it), so nothing keeps the result out of the other operand's register; `emit` rejects the literal ("needs an `x86.mov`"), and isel must never produce it.
- `emit` checks two-address results only with `assert`s, so a release build relies on `mach.regalloc`'s checker.
- A dynamic index into a vector selects among its lanes with a tree of `fsel`s, each a branch; a store to a slot and an indexed load, as LLVM does, would be cheaper.
- A vector of a non-literal lane count reaches isel unsplit; `mach.legalize` would have to lower it to a loop.
- An instruction in a direct-style function without a `mem.M` is an error (`is not on the mem.M chain`); one without instructions emits nothing, as for `lit/sigma.mim`.
- A vector reaches the stack only between Mim functions, since C sees an array (`mach.abi`): from a known function out of registers or a recursive one beyond the eighth `Vec` argument; its slots are aligned to its size like SysV's, but it moves with `vmovups`, so no frame realigns for it (`lit/mach/emit_vec_stack_args.mim`).
- Nothing checks the flags after `mach.peephole` or in the sequences that `emit` prints for one instruction; such a sequence must clobber the flags only if its instruction does.
- `prune` in `mach.regalloc` drops a dead `load`, which removes a possible fault; volatile accesses are not modeled.
- `prune` sets every block's filter to `ff` for good, so backend dumps show η-wrappers without their `tt` filter.

Scheduling:

- Placement ignores register pressure: hoisting lengthens live ranges; within a block only a jump's arguments are ordered (see `../mach/AGENTS.md`).
- A closed instruction below a shared non-instruction Def (a tuple, an `mach.addr`) is rematerialized once per continuation only, and a copy can end up unused on the chain.
- Recomputing the flags keeps the operands of a `cmp`/`test` live up to its last reader.
  Only an `add` has a flag-preserving twin (`add3`); any other instruction that clobbers live flags forces a recomputation.
- The memory forms (`rm`, `rrm`, `rm1`, `mr`) sit on the chain without `mach.flagged`, so `Constraint::clobbers_flags` alone says that they clobber the flags: where live flags cross one, the spiller recomputes their setter, and no twin, nor APX's NF, can keep them.
  None does over lit at default `k` or `k = 3` (2026-12-22); wrapping them needs a `flagged` of an instruction that yields `[M, C]`.
- In a target `t_k` of a dispatch `(t_0, …, t_n)#c`, `c` is `k`, but nothing propagates that, so a `select` on `c` that several targets share is placed before the branch as a `cmovcc`.
  On a loop index this makes the next load's address depend on the loaded data (`lit/regex/match_mail.mim` ran 2.2× slower); `dfa2matcher` now jumps through a per-edge `take` continuation, but the general fix is open.
- `mem.add_mem` places a memory operation with `Scheduler::late`, so sibling continuations share it; a closed one (a placeholder memory and constant operands) has no registered uses and still goes to its first user only.
  Run before `affine.For` is lowered, a continuation that an unpinned caller passes to a pinned function gains a `mem.M` the callee's type does not have.

Spilling:

- Spill placement is "right after the definition", so a value defined in a loop and reloaded after it is spilled on every iteration.
- Rematerialization covers closed instructions only; a `reload` is never folded into a memory operand (`x86.rm`).
- Calls are modeled only as "at most `k − 9` values live across"; all arguments must be in registers at the call, and nothing reloads an argument directly into its argument register.
- A call keeps no floating-point value in a register, since every XMM register is caller-saved: a float alive across a call costs a slot even at `k = 16`.
- A function's parameters beyond the argument registers arrive on the stack (right above the return address, one 8-byte slot each in parameter order across both classes); `Emitter::load_slot` loads them at the entry, or a `mach.arg` where they are used.
  A call's arguments beyond the argument registers go to the bottom of the frame: `spill_fun` stores each by a `mach.put` right after its definition in the calling block, or at its entry (`store_args`), and a literal's right before the call, which passes `⊥` in its place, so it needs a register only at its `put`.
  A tail jump copies them into its incoming slots by `pushq`/`popq`, which need no register, and so keeps a frame below `rsp` instead of the red zone (`locals`); with more than it received, it calls and returns instead (`lit/mach/emit_tail_stack_args.mim`).
  To a function that pops its own arguments, it jumps with any number of them: `Emitter::move_ret` moves the return address by `pushq`/`popq` first, and such a function returns by `ret $n` (`lit/mach/emit_pops.mim`); a realigned frame calls.
- More register arguments or operands than `k` at a function entry, a return continuation, a call, or an instruction is an error, not a fallback: at `k < 6`, a function or call with six arguments fails, and at `k = 2` a `div` (three registers) fails; three allowlist programs hit the latter, and `lit/tensor/fc_exec.mim`, `free_temps.mim`, and `reduce_exec.mim` fail at `k = 2` for their parameters or a `div`.
  Arguments on the stack are the exception: at a call, they need no register (`mach.put`), and at the entry, `spill_fun` replaces the last parameters beyond `k` that arrive on the stack (any of a known function's) by `mach.arg`, a load of the incoming argument that the spiller never keeps in a register but rematerializes at each use.
- A dead parameter takes neither a register nor a slot, and a jump passes it a literal `0`, so its argument does not stay live for it; a value that a loop only carries around is such a parameter.
  Likewise, a call passes `⊥` for a parameter that a known function ignores (`lit/x86/spill_unread_args.mim`), and `mach.close` drops one of a closed block altogether.
- A literal flowing into a memory φ is spilled as an immediate store, a 64-bit one beyond `i32` as two `movl`s, as is a stack argument.
- Loop exits are detected by comparing loop depths, so an edge between two sibling loops of equal depth gets no penalty.
- An irreducible loop takes the MaxLive of all its blocks, as its headers form one SCC of siblings in the late `Nest`.
- Admitting live-through values at a loop header uses the loop's MaxLive before spilling, which can still force a reload at the end of the latch.
- The spiller iterates nothing over the `CFG`: it walks the blocks in the order of `Liveness`, asks each `CFG::Block` for loop headers, depths, membership, and the block it is nested in, and summarizes next uses backward and registers passed forward per jump target.
- A closed `Cn` without a return continuation is a function of its own and builds its own frame, unless it is a branch target or the return continuation of a call.
- At a call, the spiller keeps `k` minus the clobbered allocatable registers of a class: the caller-saved ones at an ABI call (`k − 9` general-purpose values, no float), only the clobber set of a known callee (`lit/x86/emit_ipra_float.mim` keeps a double in an XMM register across two calls).
  A known callee still returns in `rax`/`xmm0`.
- Efficiency: one `Rewriter` per instruction, a linear scan per eviction, and loop bodies as vectors with linear membership tests.
- Re-running the spiller on its own output is untested.

Coloring:

- The callee-saved penalty is paid per live range instead of once per register and function.
- The weighted copies that coloring minimizes say little about cycles, so measure with `scripts/backend_ab.sh` before tuning them: 71 % fewer over lit left 14 of its 16 workloads within noise, made `fc_odd` 27 % faster, and `tiling_dyn` 6 % slower.
- An entry parameter prefers its SysV register and its jump target's parameter with the same cost, so which copy remains is arbitrary.
- Entry parameters of an ABI function and a return continuation's parameter are not precolored but only prefer their ABI register, so `emit` copies them from the ABI registers (a parallel copy, like a jump).
- Coloring builds a `Liveness` after each step that changed the function (constrain, `prune`) and one for the checker, which always runs.

Emission:

- Memory φs are coalesced greedily in block order before slots are assigned; a PBQP that trades slots for slot moves gained nothing over lit, where only two functions keep any slot move.
- Block layout greedily chains each block's last jump and only picks a branch's polarity afterwards; only functions and loop tops are aligned.
- Rotation needs the header itself to end in the exit branch and exactly one latch; a header split by `mach.constrain` (a `div` or a shift by `cl` in the test) is neither rotated nor duplicated, and such a loop still pays a `jmp` on each entry.
- Loop inversion of a loop that provably runs at least once (a do-while without a guard) is open: it would save a rotated loop's first test, which only matters for short loops re-entered often; `ll` gets it from LLVM's `LoopRotate`, and a DFA state's end-of-input test is never provable.
  The cheap version is the `affine.For` lowering emitting a do-while where `begin < end` folds; a general phase pays off only with propagation of dominating branch conditions (see *Scheduling*), which would also cover guarded loops.
  On the branch-dense loop of `lit/regex/match_mail.mim`, cycle counts swing by ±25% with code placement alone (Zen 5): aligning every label to 16 bytes made the fastest variant, aligning only backward-jump targets did not help.
- `setcc`, `shr`/`sar`, and an 8- or 16-bit `rm` still write partial registers and merge with the stale upper bits; only a load, `mov`, `trunc1`, the unsigned 8-bit selects and divisions, and `x86.zero` yield a `Zx`.
- There is no frame pointer and no CFI, so debuggers and profilers cannot unwind through native code.
- C variadic functions are not supported: a call never sets `al` to the number of vector registers that pass arguments, which a variadic callee such as `printf` reads.
- A known function still returns in the ABI's return register.
- `mach.abi` passes a C aggregate of more than 16 bytes as a result through the hidden pointer and as an argument on the stack, as a `mach.Stk` (see `../mach/AGENTS.md`); the call copies it through a `mach.slot` word by word, also where its fields are whole words (`lit/mach/emit_mem_arg.mim`).
- `mach.abi` stores and loads an aggregate lane by lane through its slot, since `«2; F64»` is also a struct whose fields are used one by one; a vector parameter used whole thus costs four loads and a build where one `movups` would do (`lit/x86/emit_vec_abi.mim`).
- Lane insertion has no instruction: an `Insert` becomes a tuple of extracts and the new lane, which the `vtuple` rules rebuild.
- Costs come from the legacy opcodes also where `emit` prints the VEX twin; the catalog has the same latencies for both on every µarch.
- AVX-512 masks (see *AVX-512 masks*): only `vaddps`/`vsubps`/`vmulps`/`vdivps`, `vmovups`, and `vblendmps` are masked, by a `mach.pselect` around them; the mask of a `vec.pzip` itself is dropped by `mach.legalize`, and no load folds into masked arithmetic, as no load folds into packed arithmetic at all.
- Predicates (see *Predicates*): `Legalize::repred` converts every chunking that `Legalize::chunks` yields directly, but two `Bool` lanes become a two-lane `f64` predicate through `mach.punbits`, and a lane read costs a `movmskps` and a shift.
  A predicate from scalar `Bool`s gathers their bits in a general-purpose register first.
  A block parameter takes the width of the first jump to it, not of all of them.
  `vblendvps` and a merge-masked `vaddps` read three registers, so `lit/x86/emit_pred.mim`, `emit_pred_conv.mim`, `emit_mask.mim`, and `emit_mask_mem.mim` fail at `k = 2`.
- A vector of more than 16 bytes as a C parameter or result is a struct for `mach.abi`, as `«2; F64»` is, since `«n; F pe»` is both an array and a vector; a `__m256`/`__m512` in a `ymm`/`zmm` register would need a C type that `extern` declarations can name.
- The `ll` backend passes an aggregate that contains a pointer as an LLVM aggregate (`{i32, ptr}`), which is not the C ABI; it coerces any other as clang does (see `../ll/AGENTS.md`).
- A dispatch with more than two targets is a tree of branches, never a jump table (`lit/mach/emit_dispatch.mim`).
- `x86.emit` does not handle `movsx` to a non-power-of-two `Idx` size and does not prefix symbols for Mach-O.

Instruction selection:

- A looked-through inner node keeps the cost of its own selection in the PBQP even if no chosen alternative uses its value; the rewrite then never builds it.
- A swap that only exchanges two holes of the same want gives an alternative of the same PBQP cost, so the generator drops it; but the cost model does not see loop invariance, so which operand lands in a `lea` is the program's order (see `base_index`).
- `mach.legalize` rejects a memory operation in another address space than 0.
- `isel` still emits size-check failures for non-register sizes (e.g. `core.wrap.add` on `Idx 5`); these need masking or a clear rejection.
- `bitcast` of unions or floats and `core.mulrem` are not selected.
- Floating point is `f32` and `f64` only: `math.F` of another format (`f16`, `bf16`, `nvtf32`, …) and vector types have no rule, and `fmov` rejects another format.
  `mach.libcall` turns the transcendentals, `pow`, `rt.cb`, `er`, `gamma`, `round`, and `arith.rem` into libm calls; `math.is_finite` is neither selected nor called, and `math.extrema` needs no libm in any mode.
- `mach.legalize` turns a `Nat` into an `I64` only where it is a value: a size computed at the type level, like `core.nat.mul s` for `s: «2; Nat»`, stays a `Nat`, so a `mem.malloc` of it is rejected as an argument of `malloc` that is no value (`lit/btensor/init.mim`), and a dependent type over a `Nat` parameter fails with `expected a shape but got a value of type I64` (`lit/nominal.mim`).
- A function with a dependent codomain keeps the nested domain `Cn [[M, …], Cn …]`, so `mach.schedule` finds no `M` in it (`lit/core/trait_dyn_arr.mim`).
- `x86.rm` takes any operand type and is tied only if its operation is; `frm` folds a load into `fadd`/`fsub`/`fmul`/`fdiv` and `fcmp_rm`/`fswap_rm` into `ucomiss`, as its source: the second operand of a direct predicate, or the first of `l`/`le`/`ug`/`uge` and the symmetric ones via the converse; `x < y` with `y` loaded stays a load, since `seta` needs `y` in the register.
- `x86.rm1 f (m, addr)` is a unary operation on a loaded value: `s2f`, `f2s`/`f2u`, `f2f`, `sqrt`, and `core.conv.s` (`sext_rm`, a `movs` from memory) fold a sole load, `u2f` does not; so `x86.f2i`/`f2f` take their source format and `x86.movzx`/`movsx` their source size explicitly, since a builder drops implicit arguments and nothing would determine it.
  A zero-extension of a load needs no fold: the load is a `Zx`.
- SSE has no `op addr, r` form, so there is no float `mr`.
- A literal of the program is a pool operand only as the last operand: a literal first operand of `subps`, a literal that `ucomiss` compares under `l`, `le`, `ug`, or `uge` (whose converse puts it first, since `setb` errs on an unordered result), and one in a masked instruction still cost an `fmov`, as does a literal a hole takes in several places.
- A scalar float select is `fsel`, which branches and materializes both sides; only `vec.select` blends.
- The operand markers `mach_isel.mark` are a hack: opaque axioms that only the generator understands, so a rule applied by `▷` leaves them stuck and the rules are no executable specification.
  `addr` and `scaled` cast a meta variable from its lhs type `I64` to an x86 operand type so the rhs type-checks, and double as its `Want`; since `mach.legalize` lowers `Nat` and pointers to `I64`, only these two remain, and they mark an address and a scaled index, not a change of representation.

Frontend bugs that `x86_isel` hits (libmim, not fixed):

- Unification has no occurs check: `x86.mr x86.add (…)` in a rule solves `?s := gpr ?s`, and `Def::zonk` recurses until the stack overflows; the `mr` rules pass `x86.add @ s` explicitly instead.

Testing and tooling:

- Only `emit_cf.mim`, `constrain.mim`, and `color.mim` run at a small `k` by default; `scripts/mach_ksweep.sh` runs the whole allowlist at `k = 2`, `3`, `4`, and `6` via `--param x86_k=<n>` against each test's expected exit codes, but no CI job runs it yet.
  `k` only limits the spiller, and the colorer always has all allocatable registers, so a small `k` does not test the latter.
  At `k = 2`, sixteen tests stop with "needs more than 2 registers" or "takes more than 2 register arguments", the error without fallback described under *Spilling*.
- No lit test pins the parallel-copy cases directly (an `xchg` cycle, which needs every caller-saved register busy, callee-saved saves, a division); only the manual sweep exercises them, at small `k`.
  `lit/x86/emit_cf.mim` pins a register cycle through a free register, and `lit/x86/emit_slot_copy.mim` a cycle of memory φs through a borrowed `rax`.
  `lit/x86/emit_fold_spill.mim` pins the store that `Emitter::fold_spills` puts at the jump of a parameter that its block only spills on entry.
- The emit tests match registers by pattern now; they check the chosen instructions and address modes, not the assignment.
- Re-running the full pipeline on backend output is not meaningful (`core.legalize_idx` η-wraps a backend axiom of a narrow `Idx`); round-trip backend dumps with `--no-opt`.
- Loading `plugin x86` in a source file pulls `x86.emit` into the default pipeline; tests of isel or scheduling alone use a local `_compile` with just those phases, starting with `mach.legalize` (and `core.legalize_dyn_idx` before it for dynamic `Idx` sizes), and load `plugin mach` to name the `mach` phases.
- A user-file `axm` with a checked codomain dumped as `… → Idx _1` with `_1` unbound; likely a dumper round-trip bug.

Pitfalls already hit (fixed, but each is a rule for any new backend phase):

- A tail jump released the frame although the callee, such as a known block that never returns, still read a `mach.slot` in it; `Emitter::run` calls instead once the address of a slot escapes (`lit/mach/emit_tail_slot.mim`).
- `App::axm()` stays set past the axiom's arity, so a jump `view (Cn T) p (m, x)` looked like a memory instruction; `Target::isa_axm_app` excludes it.
- An instruction that reads and clobbers the flags (`adc`) needs only one flags register: the spiller counted its dying `mach.Flags` operand and its clobber as two and bailed at `k = 1` of the class.
- A type that applies a `mach` axiom (`mach.Pred 32 4`) is no instruction; `Target::is_machine_insn` had put it on the chain.
- `mach.view` of a `mach.view` collapses in its normalizer: `Emitter::use_reg` strips one view, so a lane read of a viewed vector named a value without a register.
- `scripts/td2cpp.py` read a brace inside a variant of an asm string as a nested variant, which turned `{${mask}} {z}` and `{1to8}` into `${mask} z` and `1to8`; variants do not nest in TableGen.
- A legacy SSE move (`movaps`, `xorps`) keeps the upper bits of its destination, so it copies only the low 128 bits of a `ymm`/`zmm` value; a parallel copy passes each move the width of its value.
- A jump whose argument is a whole instruction (η-reduced `k i` for `k (i#0, i#1)`) has to be rewritten per projection (`Subst::rewrite`), or its memory skips what was placed before the jump; this put the reload of a branch condition off the chain at `k = 2`.
- Rebuilding a block must not let `World::app` inline a `tt`-filtered target or fold a branch whose targets became α-equal; a fresh block gets the filter `ff`.
- A callee that is a known block is a jump only if it is a basic block: the function itself is block 0 of its `Liveness`, so a self-recursive call looked like a jump to the spiller and escaped the caller-saved limit.
- An instruction off the chain is invisible to `Liveness`; `mach.regalloc`'s checker now rejects any it reaches.
- A builder of `x86_isel.gen` drops an implicit argument for `World::implicit_app`, so `(x86.f2i @ pe) s` lost `pe` where no operand determines it; write such a parameter explicitly in the axiom.
- `Reg` equality includes the register class; a `Reg` built from a bare number is general-purpose, which emitted a `movq %rax, %rax` for a float return.
- A `Lit` meta's type is not checked when matching, so the format-generic `fmov` matched `math.F16` although its rule instances name only `f32`/`f64`; `emit` rejects another format.
- A load into a partial register merges with its stale upper bits, which chained every iteration of `lit/regex/match_mail.mim`'s loop to the previous one; `emit` loads 8- and 16-bit values with `movzbl`/`movzwl` and writes 8- and 16-bit `add`/`sub`/`and`/`or`/`xor`/`imul`/`shl`/`cmov` results 32 bits wide (`lit/x86/emit_narrow.mim`), as no value's upper bits are defined and only `cmp`/`test` set flags that something reads.
- `use_reg` must accept the `in` of every register class, or every XMM operand fails as "not in a register".
- A unary instruction on a vector had its lanes as operands (`Target::operands`), so the tie of a unary instruction such as `fsqrt` without VEX named lane 0; now the argument of an instruction with one operand is that operand, whatever its type (`Facts::num_ops`).
- `Target::untie` swaps a commutative instruction onto a dying operand; a vector literal is no `Lit`, so it swapped `vxor`'s pool operand into the tied position until it asked `mach::is_lit` (`lit/mach/emit_icmp.mim`).
- A vector's projections are lanes, not values: a phase that splits a tuple into values asks `mach::Target::num_values`, and `Target::result` treats lanes of floats as one result; `def->num_projs()` had colored each lane of an `addps` result separately.
- `Arr::body` of a fused `«2, 4; F32»` is `F32`; one axis down is `Seq::elem`, which `mach::lane` and isel's Pack matchers had to use, or a 16-lane matrix was one 4-lane vector.
- `mach::layout` assumed that every instruction yields `[M, x]`; a store yields `M` alone, which a duplicated test block first showed once aggregate stores were selected (`lit/regex/match_test10.mim`).
- An operand list of lanes η-collapses into their vector (`b#0 + b#1` is `fadd b`), so a scalar instruction may take a whole `Vec` value as its operands; isel makes the lanes of such a vector nodes, and the views of the lane rules keep the rebuilt operands from collapsing again.
- A pass that rebuilds blocks must map a live-in of the other register class to the def the earlier pass built for it; after `mach.close`, only a return continuation has live-ins, which come from the end of its caller.
- A load folded into an instruction is replaced at the load, so every operand of every node the match covers must be available there, not only the root's (`ISel::holds`): `ffma_rm` had folded a load before a libm call into an FMA with the call's result, which left the return continuation's parameter free (`lit/mach/isel_fold_call.mim`).

## Next Steps

1. **PBQP instruction selection**: rules are data and the solvability checks run over the rule set now (see *Solvability*); next is rules in bulk (`cc` for flags consumed by branches and `cmov`).
2. **Register allocation**: `mach.regalloc` (spilling, constrain, and coloring per function, callees first) and `emit` on the colored registers (SSA destruction by parallel copies) are done; next are custom return registers for known functions and pressure-aware list scheduling (see *Register Assignment*); each piece is checked against the allowlist, also at small `k`.
3. **Floating point**: `f32`/`f64` run through every phase; next are callee-saved XMM registers, and `f16`/`bf16` (with the VEX zeroing of the upper halves).
4. **Machine facts and flags** (see *Pattern Database* and *Plan: flags* in `../mach/AGENTS.md`): the constraints in `x86_isel.facts` with `insn_table.h` are done, byte-identical in isel and assembly, as are flags steps 1–4 and `catalog.h`; as are the opcode mapping per axiom, checked against the catalog, from which `emit` prints, and isel's costs from `llvm-mca` with `-X x86:arch=`; `arm` has the same (see `../arm/AGENTS.md`).
5. **SIMD**: see *Plan: SIMD*.
6. **C variadic calls**: an `extern` declaration would have to mark a callee as variadic, and only a call of such a callee would set `al` (`movl $n, %eax`, after the argument moves, since `rax` is no argument register).

Possible direction: a base pointer in a realigned frame.
A frame that a spilled `ymm`/`zmm` realigns now keeps the caller's `rsp` in a slot through a borrowed `rax`, and a float stack argument goes through a save slot (`Emitter::realigns`).
With `rbp` reserved in exactly these functions, the prologue would be `push %rbp; mov %rsp, %rbp; and $-A, %rsp`, the epilogue `leave`, every stack argument one load from `16(%rbp)`, and debuggers would get a frame chain there.
Whether a function realigns is known only after spilling, though, so `spill_fun` would spill `Vec` before `Gpr` and then the `Gpr` class with `k − 1` where a wide vector was spilled, and `Target::reserved` would become per function for coloring and the emitter.
Not worth it while about 7 of 441 lit/extra functions realign; revisit with CFI or frame-pointer unwinding.

## Plan: SIMD

The source is `vec.zip` over `«n; T»` (`lit/vec/normalize.mim`), e.g. `vec.zip (math.arith.add k) (a, b)`.

### Instructions

- One axiom per operation, generic in the lane count `n` and the format `pe` or size `s`: `fadd: {n: Nat, pe: «2; Nat»} → «2; «n; math.F pe»» → «vec n pe; math.F (mach.fpe pe)»`, with `vec` checking `n · bits pe` ∈ {`bits pe`, 128, 256, 512}.
  `addss`, `addsd`, `addps`, `addpd`, and their VEX/EVEX forms are one axiom; `«1; F pe»` collapses to `F pe`, so today's scalar instructions are `n = 1`, which keeps `ss` and thus no FP exceptions or denormal stalls from garbage upper lanes.
  Check first whether the collapse lets `n` be inferred from a scalar operand; if not, `n` becomes explicit (`[n: Nat] → {pe: «2; Nat»}`), like the conversions.
- Integer SIMD gets axioms of its own (`vadd: {n s: Nat} → «2; «n; Idx s»» → «vint n s; Idx s»`), not more sizes on `add`: the class, the flags (`padd*` keeps them), the ties, and the sizes differ (no `pmullb`, `pmulld` needs SSE4.1, `pmullq` AVX-512DQ, no 8-bit shifts).
- Broadcast, insert, extract, and shuffles are instructions; lane 0 of a vector as a scalar, and a scalar as a vector with undefined upper lanes, is the view `mach.view`.
- Opcodes go into a second table indexed by format and total width rather than by GPR width, e.g. `(x86.fadd, "rr", math.f32, ("ADDSSrr", "ADDPSrr", "VADDPSYrr", "VADDPSZrr"))`, plus a VEX column for scalar and 128 bits (`VADDSSrr`, `VADDPSrr`).

### ISA level

SSE, AVX, and AVX-512 are a property of the Target (`-X x86:arch=`, capped by `-X x86:vec=`), not of the axioms, whose check admits the widest encoding.
AVX-512 means 512-bit vectors and `k` masks together: `-X x86:vec=256` on an AVX-512 µarch is AVX2, masks included, although AVX-512VL would keep them; revisit only for a workload that needs masks without `zmm`.

- Done: `mach.legalize` splits vectors wider than `Target::vec_bits`, so isel needs no guard on the Target for the rules of 256 and 512 bits.
- Done: with AVX (`Target::vex`, `vec_bits` above 128), everything in a `Vec` register is VEX-encoded, scalars included, so no legacy SSE instruction mixes with VEX-256 or EVEX: `emit` prints the twin `V<opcode>` that `x86_isel::Gen::twin` puts into `insn_table.h`, a unary twin such as `vsqrtss` reuses the result register as its extra source, and the glue uses `vmovaps`/`vmovss`/`vxorps`.
  `Target::untied` drops the tie of an instruction whose tied legacy SSE opcodes all have an untied VEX twin in `insn_table.h` (merge-masked forms and sequences excepted; also under `rm`), so `Target::constraint` and isel's copy charge (`Rewrite::tie`) see them three-address; `-X x86:vec=128` emits legacy SSE as before.
  A move or swap copies the width of its value (`mach::Src::bits`), which a VEX `vmovaps %xmm` zero-extends.
  `vzeroupper` precedes every ABI call, the return of an ABI function, and a tail jump to one in a function that holds a value wider than 128 bits (`Emitter::to_abi`), since C may run legacy SSE.
  A value that a known callee leaves behind counts, too (`Conv::widest_vec`, `lit/x86/emit_sibling_avx.mim`).
  So does a call of a known function that holds no such value itself but calls C (`Conv::runs_abi`, `lit/x86/emit_avx_known.mim`).
- Done: `catalog.h` keeps the EVEX opcodes of AVX-512F, DQ, BW, and VL without a writemask and the register and memory forms with one (`Z128rrk`, `Zrrkz`, `Z256rmk`, `Zmrk`, …).

### Registers

- `xmm`/`ymm`/`zmm` nest like `al`/`ax`/`eax`/`rax`: one value per register, so it stays one class of 16 and `emit` names the register by the type; there is no S/D-pair aliasing as on ARM32 that would need weighted coloring.
- Done: `Target::cls` puts `«n; F pe»` and `«n; Idx s»` (`mach::is_ilanes`) of up to `vec_bits` into `Vec`.
- Done: a spilled value takes `mach::num_slots` adjacent 8-byte slots, aligned to its size for 16, 32, or 64 bytes, and is moved with `movaps`; a memory φ moves each slot.
- The swap is three `vxorps`/`vpxorq` at the width of the wider value; SysV keeps all of them caller-saved.
- 16 registers until everything is EVEX; `xmm16`–`31` are EVEX only.

### Memory

- A legacy-SSE packed memory operand (`addps xmm, m128`) faults when unaligned, VEX does not: without AVX, `rm` folds a packed load only at known alignment, or not at all.
- Loads are `movups`/`vmovups`, which cost nothing over `movaps` on aligned data on current cores.

### Predicates

- An `«n; Bool»` has no width in the IR; `mach.legalize` turns a vector comparison of floats into `mach.pcmp w f (a, b)` of type `mach.Pred w n`, an opaque predicate of `n` lanes of `w` bits (`w` is the width of the compared lanes), so `4 × f32 < 4 × f32` is a `Pred 32 4` in one XMM register and `4 × f64 < 4 × f64` a `Pred 64 4` in one YMM register.
  A comparison that `mach.legalize` splits (wider than `vec_bits`, or `4 × f64` at 128 bits) yields a tuple of one `Pred` per chunk, or a `Bool` for a single lane.
  A `bit2` of predicates becomes `mach.pmap`, and a `vec.select` of floats by any `«n; Bool»` a `mach.pselect`, which isel blends with `vblendvps` only if `mach.has_vec 256`: without VEX, SSE4.1's `blendvps` reads its predicate from `xmm0`, which no operand can be fixed to, so `vselect_sse` computes `(p ∧ y) ∨ (¬p ∧ x)` (`andps`, `andnps`, `orps`).
  A block parameter takes the predicate type of the first jump to it; coercion converts a predicate to its `Bool` lanes by `mach.pbits` and a shift each, and `Bool` lanes to a predicate by `mach.punbits` of their bits, which rules build from the pool (`kmovw` with AVX-512): at 128 bits, `movd` and a `pshufb` put the byte of the bits that holds the bit of lane `i` into each byte of lane `i`, whose bit `pand` and `pcmpeqb` test, so every lane width takes four instructions (`vpunbits`); at 256 bits, bytes first broadcast `x` into each 128 bits (`vpunbitsy`), and wider lanes broadcast it into lanes of up to 32 bits and test the bit of their lane with `vpand` and `vpcmpeqw`/`vpcmpeqd`, a 64-bit lane as two dwords (`vpunbitsb`).
  The pool constants are packs of dwords (`pdwords`), which expand into literals for any lane count, as a pack does only below the scalarize threshold.
  Between widths, `Legalize::repred` converts a chunk directly where it lies in one chunk of the other width or is two of them: `pwiden` is `vpmovsxdq` (after `pshufd` or `vextractf128` for an upper half), `vpmovd2m` into a mask, or `kshiftrw`, and `pnarrow` is `shufps $0x88` (with `vpermpd $0xd8` at 256 bits), `vpmovm2d` out of a mask, or `kunpckbw`.
  `vec.bits`, `vec.unbits`, a dynamic lane, and an `or` or `and` of lanes of one predicate (what `vec.scan` unrolls into) become integer arithmetic on its `mach.pbits`, so `vec.scan.exists` is `movmskps` and `test` (`lit/x86/emit_pred_conv.mim`).
- A comparison of integer lanes yields a `mach.Pred` of their width too, so predicates of 8 and 16 bits exist, whose instructions take the integer format `(0, w)` (`mach::lane_format`): `pand` is `pand`, `movmsk` is `pmovmskb`, and `packss` packs words into bytes for `pbits` of words.
- A `Pred` of 128 or 256 bits, or of one lane like a scalar float, is class `Vec` (`Target::is_vec`, `mach::vec_width`), and its instructions take their opcodes from the float format of its width (`mach::lane_format`): `fcmpp` (`cmpps`/`cmppd` with the predicate as immediate; `g`, `ge`, `ul`, and `ule` swap their operands, so only `ne` and `ue` need VEX), `pand`/`por`/`pxor`/`pandn` (`andps`, …, `andnps`), `movmsk` (`movmskps`), and `blendv` (`vblendvps`/`vblendvpd`).
- With AVX-512 (`Target::mask_preds`, which holds if `vec_bits` is 512), every predicate is a `mach.Pred 1 n`, class `Mask` (`mach::is_mask_pred`), so a type decides between the rules of vector and of mask predicates; see *AVX-512 masks*.
- The ABI and the memory of `«n; Bool»` are its layout, one byte of 0 or 1 per lane (`aggregate.h` loads and stores a `Bool` as an `I8`); a bitmask is the explicit `vec.bits`/`vec.unbits`.

### AVX-512 masks

- Done: `vec.pzip f mask vs` is `vec.zip f vs` in the lanes where `mask` holds, and undefined in the others; `vec.zip` is an `anx lam` that passes `‹n; tt›`, so the IR has one axiom, and `ll`, `mach.legalize` (which splits the mask with the vectors), and the x86 rules ignore the mask, as `f` is pure (`lit/vec/normalize.mim`, `lit/x86/emit_pzip.mim`).
  `mach.legalize` drops the mask, so that zips that differ only in it stay one instruction; the `vec.select` normalizer narrows the mask of a zip it selects lanes from, which a masked rule would read.
- Done: masked instructions are higher-order wrappers like `rm`/`mr`, not one axiom per operation: `mask f (p, c, (a, b))` (merge, tied to the pass-through `c`, `facts.tied`) and `maskz f (p, (a, b))` (zeroing), whose opcodes are the forms `rrk` and `rrkz` of the rows of `f` (`VADDPSZrrk`); isel matches `mach.pselect (p, c, vec.pzip f mask (a, b))` and a zero `c` (`vmask`, `vmaskz`, `lit/x86/emit_mask.mim`).
  The converse `mach.pselect (p, vec.pzip …, c)` costs the same as an unmasked instruction and `vblendmps`, so it has no rule with `knotw`.
- Done: with AVX-512, every comparison yields a `mach.Pred 1 n` from `kcmp` (`vcmpps %xmm, …, %k`, also of 256 and 512 bits), which `kand`/`kor`/`kxor`/`kandn` combine at the width of their lane count (`kandb`, `kandw`), `kmovr`/`kmovk` read and write (`kmovb`), and `kselect` blends (`vblendmps %xmm`); the masks of all widths share these rules, so no conversion to or from a vector predicate is left.
  The bits of a mask above its lane count are zero below 8 lanes, which `kcmp` and `kmovk` guarantee and the logic keeps, and unread at 8 or more, so `kmovr` needs no `and` and `Legalize::repred` converts only chunks of at least 8 lanes (`kshiftrw`, `kunpckbw`, …), joining four or eight pairwise.
- Done: `kload`/`kloadz` (`kiload`/`kiloadz` for integers) fold a sole load into a `mach.pselect` (`vmovups (mem), %ymm {%k1} {z}`, merging into a tied pass-through), and `kstore` stores a `mach.pselect` between the loaded lanes and new ones into the loaded address as `vmovups %ymm, (mem) {%k1}` (`lit/x86/emit_mask_mem.mim`); as in the program, every lane is loaded, so fault suppression does not matter.

### Scalarization

There is no vector type: `«n; T»` is the vector, and whether it lives in one register or in `n` is decided by use, not by the Target.
`normalize_zip` unrolls a `vec.zip` with a literal `n` below `Flags::scalarize_threshold` (32) only if every lane folds to a closed term (`vec.zip `- (a, a)`, not `vec.zip `+ ((x, 1), (2, 3))`), so isel sees `vec.zip op (a, b)` itself.
`Scalarize` splits a parameter optimistically and keeps it whole if an Axm consumes it whole as a component of its argument (`vec.zip f (a, b)`, `mem.store m (p, v)`), if it is indexed non-constantly, or if it is passed to a kept parameter; passing it around a loop keeps nothing, so a loop-carried vector read lane by lane still splits (`lit/tuple/scalarize_vec.mim`).
A kept `«n; T»` wider than the Target's registers is split by `mach.legalize` into Target-wide chunks; one of a non-literal `n` would need a loop.
A Lam that only ever is called or jumped to decides for itself, so the decision is per function there and per Pi elsewhere.
A C function, an external or bodyless `Cn` with a memory token, only loses the one peel that puts the token flat, so its vector parameter stays whole for `mach.abi`, which passes it like a struct.

### Order

1. Done: `Scalarize` keeps a vector by use (see *Scalarization*), isel extracts lanes, broadcasts, and builds a vector from lanes (`lit/x86/emit_lanes.mim`), and `mach.legalize` splits a vector wider than `vec_bits` and lowers a dynamic index (`lit/x86/emit_vec_split.mim`, `lit/x86/emit_vec_loop.mim`).
2. Done: `fadd`/`fsub`/`fmul`/`fdiv` and `fload`/`fstore` over `{n}` and `{pe}` at SSE and 128 bits, the class `Vec` (and `Mask`), spill slots by type, and the second opcode table `vopcodes` (`lit/x86/emit_vec.mim`).
3. Done: integer SIMD (`lit/mach/emit_ivec.mim`): `vload`/`vstore` (`movdqu`), `padd`/`psub`/`pmull`, `padds`/`paddus`/`psubs`/`psubus`, `pand`/`por`/`pxor`/`pandn`, `pmin`/`pmax` signed and unsigned, shifts by an immediate or an XMM count (`mach.vshl` & co.) and by a vector (`vpsllv` & co.), lane reads (`movd`, `pextr`, `vextracti128`), vectors from lanes (`movd`, `pinsr`, `vinserti128`, up to 64 lanes), and broadcasts (`vpbroadcast`, `pinsr` without AVX2), at 128, 256, and 512 bits; their opcodes are the `vopcodes` rows of format `(0, w)`.
   Next: `insertps` and general shuffles.
7. Done: integer comparisons into a `mach.Pred` of the lane width (`pcmpeq`/`pcmpgt`, unsigned by flipped sign bits or `pminu`/`pmaxu`), or into a `k` mask (`vpcmp`/`vpcmpu`), `vec.select` of integers (`vpblendvb`, bitwise without VEX, `vpblendm`), `pbits` of bytes (`pmovmskb`) and words (`packsswb` first), `punbits` of both (`pshufb` or a broadcast), and vectors of literals from the pool (`lit/mach/emit_icmp.mim`, `lit/mach/emit_vconst.mim`).
4. Done: 256 and 512 bits for the operations of step 2 and the lanes of step 1, VEX for scalars and 128 bits, untied VEX, and `vzeroupper` (`lit/x86/emit_avx.mim`).
5. Done: `mach.Pred` from comparisons, split or in one register, their logic, `vec.select` as `blendv` or `andps`/`andnps`/`orps`, their propagation through block parameters, direct conversions between widths, conversions through `Bool` lanes and memory as bytes, and `vec.bits`/`vec.unbits` and scans by `movmskps` (`lit/x86/emit_pred.mim`, `lit/x86/emit_pred_conv.mim`).
6. Done: AVX-512 `vec.pzip`, comparisons into `Mask` registers at 128, 256, and 512 bits, `vblendmps`, masked arithmetic, masked loads and stores (`lit/x86/emit_mask.mim`, `lit/x86/emit_mask_mem.mim`).

## Plan: APX

APX (Intel's Advanced Performance Extensions) adds 16 general-purpose registers, a form without a tie (NDD) and one that leaves the flags alone (NF) for most ALU instructions, conditional compares, and `setcc` that zeroes its register; none of this needs new axioms, as each is an encoding of one that exists or a rule.
Each step below stands on its own once the catalog has the opcodes:

1. Catalog: `scripts/td2cpp.py` drops every EVEX opcode without an AVX-512 predicate, which are the promoted APX forms (LLVM's `ADD32rr_ND`, `ADD32rr_NF`, `ADD32rr_NF_ND`, `CCMP32rr`, …), and admits no APX feature; an `arch` with APX needs costs from `llvm-mca`, and native lit legs need hardware or an emulator, like `arm` under QEMU.
2. Registers: `r16`–`r31` raise `num_regs` of `Gpr` to 32, so the register of `mach.in` becomes an `I5` (*Register Assignment*); they are caller-saved, and a legacy instruction reaches them by REX2.
3. NF: the `flagged` wrapper is the clobber of a `sched` (*Plan: flags* in `../mach/AGENTS.md`, step 7.1), so keeping the flags across an instruction means dropping its wrapper, where `Target::keep_flags` now takes a twin (`add3`).
   First, `Target::constraint` must decide `clobbers_flags` of a `sched` by the wrapper alone; today an unwrapped `sched` of a clobbering instruction counts as clobbering by `keeps_flags`.
   Then `keep_flags` drops the wrapper where the instruction has an NF opcode, before it tries an `untie` twin, and the emitter prints that opcode for an unwrapped `sched` whose instruction clobbers the flags otherwise.
   The EVEX prefix costs bytes, so isel keeps picking the legacy form, and the spiller takes NF only where flags stay live; the memory forms stay unwrapped (see *Known gaps*, *Scheduling*).
4. NDD: unlike VEX, which `Target::untied` takes everywhere, an NDD form is longer than the legacy one, so it is a twin where a tie would copy, in `facts.untie` (`mach.untie.live`), as `add3` is for `add`; isel's copy charge (`Rewrite::tie`) does not see it, like `add3` today.
5. CCMP/CTEST read flags and define them, so `cmp; ccmp` is a rule over `core.bit2.and`/`or` of comparisons whose `ccmp` reads `cmp`'s flags.
   `mach.short_circuit` splits exactly such branches before isel, so it must ask the Target whether it has conditional compares.
   AArch64 has `ccmp`/`ccmn` since v8 and the `arm` backend uses neither, so the rule shape can be tried there first.
6. `SETcc.zu` makes the `movzbl` after a `setcc` unnecessary; a rule.

## Instruction Selection with PBQP

The base is Buchwald & Zwinkau, *Instruction Selection by Graph Transformation* (CASES 2010): selection is a cover of the program graph by matches of rewrite rules, found as a PBQP.
The one generalization is that the holes of a pattern are typed MimIR terms instead of always meaning "a value in a register".
This keeps their rule shape and solvability argument and adds the factoring of a grammar (Ebner et al., LCTES 2008).

### Rules

- A rule is `pattern ↦ replacement` plus a cost.
  Both sides are Mim terms over the same holes: the pattern over `core`/`mem`, the replacement over `x86`.
- A hole is a variable whose type is an x86 operand type: `Idx s` (a register), `Addr i`, a scaled index `[I64, I2]`, or `mach.Flags`.
- `Addr: Bool → *` states in its type whether the address has an index, with the aliases `Base = Addr ff` and `Index = Addr tt`: `mach.addr (disp, base): Base` and `mach.index a (index, scale): Index` for `a: Base`.
  So "at most one index" is a typing fact: the dynamic-index rule has a hole of type `Base`, the constant-offset rule is polymorphic in `i`, and a second index converts `Index` to `I64` (`x86.lea`) and on to `Base`.
- The `mem.M` token is order only: it is neither a hole nor a result of a pattern and no PBQP edge; the replacement rewires it.
- An instruction with several results is tuple-valued, with one single-root rule per result: `udiv (a, b) ↦ (x86.div (a, b))#0` and `urem (a, b) ↦ (x86.div (a, b))#1`.
  Hash-consing merges the replacements into one instruction; the paper's patterns have one root, and this needs neither proxy nodes nor rules with two roots.
  The solver prices such an instruction once per result, which is harmless as long as no cheaper alternative competes.
  The type of a rule is the type of its replacement.
- A literal in a pattern is a pattern node, not a hole, like `Const` in the paper's `Add+Const`; it carries a range condition.
  Literals are no PBQP nodes (see *Instruction types are plain integers*), so they may overlap freely, and a register hole that lands on one costs an `x86.mov`.
- Operand forms are rules of their own, written once: `core.wrap.mul (i, 4) ↦ (i, scale_4)` has type `[I64, I2]`, and `core.wrap.add (p, i: [I64, I2]) ↦ mach.index (mach.addr (0, p)) i` has type `Index`.
  Instruction rules only mention the hole: `mach.load T (m, p: Addr i) ↦ x86.load (m, p)`.
  So the rule count is instructions plus operand forms.
- A multi-node instruction is a graph pattern with typed inner nodes, as in the paper: `add (a, (mach.load T (m, p: Addr i))#1) ↦ x86.rm x86.add (m, a, p)`.
- A conversion is a rule whose pattern is a single hole: `a: Addr i ↦ x86.lea a`, `c ↦ x86.mov c` for a literal `c`.

### PBQP construction

- Every operation of the program is a node, also those with only one rule.
  Vars and literals are no nodes; a Var is a register.
- The alternatives of a node `v` are, as in the paper, the equivalence classes of the matches covering `v`:
  one *root* alternative per rule matching with its root at `v`, and one *inner* alternative per class of matches that cover `v` with an inner pattern node.
- The cost of a rule sits on its root alternative; inner alternatives cost nothing.
- An edge from a user `u` to its operand `v` has, for an alternative of `u` that stems from the match `(P, ι)`, the entry (generalizing the paper's Eq. 5):
  - `P` has a hole of type `T` at `v`: the alternative of `v` must be a root alternative of some type `T'`; the entry is the cost of converting `T'` to `T`, or ∞ if there is no conversion.
  - `P` has an inner node at `v`: the alternative of `v` must be the equivalent inner one; the entry is 0, else ∞.
- Conversions live on edges, so each user converts for itself: one load folds an address that a call takes as a value.
  The conversion closure between types is computed once.
  A conversion is priced once per converting user although hash-consing materializes it only once.
- An operand that is no node adds its cost to the alternative's vector entry.
- A node whose value a non-node uses (a jump, a call, a return) adds the conversion of each alternative's type into a register to its vector entry; without it, `i + 1` passed to a loop header was a free `disp` plus an unpriced `lea`.

### Side conditions

Conditions come from a small fixed vocabulary instead of arbitrary predicates per rule (the paper's negative application conditions):

- *sole*: an inner node's value has no user outside the match, so the match does not duplicate it; required for loads.
- *range*: a literal fits its encoding.
- *size*: the operand size is one the instruction supports; this is the `refly.check` in the instruction's codomain, at which alone `x86_isel.gen` instantiates a family.
- *memory order*: nothing may lie between the memory operations a match covers; the matcher rejects such a match before the PBQP is built.
- *availability*: if the replacement sits at an inner node's place in the memory order (`x86.rm` sits at its load), the other holes must be available there.

### Solvability

- *Atomic completeness*: every operation has a rule with no inner nodes, an operand form, and only holes that every non-terminal converts into (`Reg`, `Base`, `Addr`, `Scaled`); it is the fallback cover, and *total conversions* ensures its type is usable as a value.
- *Total conversions*: every type a rule may have converts to a register (`Addr` via the conversion rule `lea`, a literal via the conversion rule `mov`), and every hole type is reachable from some rule type.
- *Composability* (the paper's Def. 12) is not checked since the inner nodes moved to generated rules, whose inner axioms are only known per match; each root needs an atomic rule, since the inner node must be coverable on its own.
  The general successor cut of a multi-node pattern is not checked either; a cut at a typed hole is a rule boundary already.
- `x86_isel.gen` checks these over the whole rule set with the `rules::Chains` that isel uses and fails the build naming the offending rule.
- The solver forbids options by `Cost::inf` and propagates that to the neighbours, which is the paper's infinity propagation.
- The paper's proof covers untyped holes only; typed holes are a factored presentation of such a rule set, but recursive operand rules make that expansion infinite.
  So selection keeps the fallback: the atomic rules everywhere are always a valid cover.

### Replacement

- Selection runs in `ISel::prepare()`; the rewrite then applies the chosen alternatives.
- A root alternative builds its replacement with each hole substituted by the rewritten operand, converted where the edge said so.
- A node with an inner alternative is not rewritten on its own; its match's root builds it.

### Staging

- `isel.cpp` has no rules of its own; `ISel::build` is the only builder.
  The PBQP construction, the rewrite, and the solvability checks are generic over the tables.
- The rules move to Mim: the plugin `x86_isel` (`src/mim/plug/x86_isel/x86_isel.mim`) holds rule families, their instance tuples, and the phase `x86_isel.gen`, which writes every closed rule reachable from its annexes to `build/include/mim/plug/x86/isel_rules.h` (types in `include/mim/plug/mach/rule_table.h`; the generator is `mach_isel::Gen` in `src/mim/plug/mach_isel/gen.cpp`, which `x86_isel::Gen` gives the cost, tied operands, and address classification of `x86`): one C++ matcher per distinct lhs, one builder per distinct rhs, and a `Rewrite` row per rule with its cost, root axiom, non-terminal, and the `Want` of each meta.
  The non-terminal of a rule and the want of a meta come from one classification of their types: `mach.Addr ff`/`tt` is `Base`/`Index` (`Addr` for a meta of a dynamic `i`), `[I64, I2]` is `Scaled`, a rhs under the marker `zx` is `Zx`, anything else a register; a memory operation's rhs counts by its value, and an rhs of a dynamic address form is an error.
  A meta of type `Idx s` takes its want from a marker (`scaled`), else it is a register.
  An atomic rule has only holes that every non-terminal converts into, which `conv` decides.
  A matcher checks the lhs structurally, binds the metas (a hole also matches its type, which checks the size), and matches a tuple pattern by projections.
  A saturated axiom inside an lhs is an inner node (a cover), unless it is a type such as the implicit `core.Ptr (I8, 0)` of a `mem.load`; the matcher records each reference to one (`Ref::Value` as an operand, `Ref::Mem` by its memory), and the generator numbers the covers in preorder of their Value refs.
  Each node of an axiom listed in `mach_isel.commutes` gets a swap bit, also if its operand pair is the rule's meta variables as a whole (`(a, b)` η-collapses into the Var), and a rule's `swaps` keeps the bits whose two operand patterns differ under its wants.
  An lhs `(m, e)` replaces `e` and, by the memory of the rhs, the memory `m` of an inner node of `e` (`maps`); this is how `x86.rm` takes over a load.
  `isel.cpp` uses each row as it is: every subset of `swaps` yields a match whose Value refs must be `sole`, whose Mem refs must have no other user, and whose operand metas become `Demand`s of their owner; `ISel::build` converts each operand meta with `hole`, calls the builder, and maps the cover whose memory it replaces.
  Builders drop implicit arguments for `World::implicit_app`, so the holes determine them, e.g. the `i` of the `mach.Addr i` that the marker `addr p` stands for; this strips every curried implicit level below an explicit application, but none of an implicit application written out, such as `x86.rm (insn @1 @pe)`.
  A pure inner node whose value something else uses is looked through (`Cover::through`): the match takes its operands but leaves the node to its own selection, so a shared inner node of an address still folds into each; a memory operation never is.
  Such a node also gets a dead alternative (`Alt::dead`) of cost 0, which every alternative of a user that needs its value excludes, so a node that all its users look through costs nothing; since RN can do worse with it, isel solves again without the dead alternatives and keeps the cheaper cover.
  Rules apply by their exact root axiom, so a member of an annex without a rule is no node.
  The float rules are top-level and `f`-prefixed: `frm`/`fswap`/`fcmp`/`fselect`/`fload`/`fstore`, with the type aliases of their family parameters, the families `mach_isel.farith`/`mach_isel.vfarith` (a `math` operation at one lane and its `vec.zip` over `n`, under the guard `simd`, and the lane rules under `mach_isel.fills b`) and `mach_isel.funary`/`mach_isel.vfunary` and `mach_isel.ffma`/`vffma`/`vffma_r`, and each instance tuple sits right after its rules; a rule's name is its own sym, so rows read `frm(math.arith.add)`.
  The ALU forms (reg, imm, widened `mul8`, `Bool` logic, `nand`/`nor`/`nxor`), the comparisons, the selects, the conversions, `core.nat`, `core.div`, loads and stores, the memory forms (`rm`, `mr`), the address forms, and the float arithmetic, comparisons, select, conversions, and memory forms are generated now, with selection byte-identical up to gids; `x86.movzx`/`movsx` fold a literal, so a widened immediate stays one.
  The generator derives what a rule wants of each meta variable: a meta the rhs does not use, another meta's type mentions, or of type `mem.M` or a continuation is a `Param`, otherwise its type gives `Reg` (`Idx s`) or `FReg` (`math.F pe`), its marker `Addr` (`I64` under `addr`; a `Nat` is a `Param`) or `Base`/`Index`/`Addr` (`mach.Addr`), and the guard atom `imm` gives `Imm` and `lit` makes a `Param` a `Lit`, which must match a literal (and a conversion one from a literal); any other guard is an error, and a guard of `ff` drops the instance.
  A rule costs per µarch the summed cost of the instructions of its rhs: the `llvm-mca` latency plus one of each opcode that `opcodes` names for the instruction's form and width (`mach_isel::Gen::opcode_cost`), so of two equally fast covers the shorter wins; `mach_isel::Gen::cost_by_form` picks the form as `print_insn` does, and `x86_isel::Gen::cost` only prices `rm`/`rrm`/`rm1`/`mr` and `mask`/`maskz` by the opcodes of the instruction they wrap, and a `movzx`/`movsx` that does not widen as a `Copy`; an address costs nothing.
  A `reg_imm`/`reg_sh` operand takes the cheaper of the register and the immediate form, since isel decides per use; the pure `rr` form had priced every shift as `shl %cl`.
  `isel_rules.h` holds one cost row per rule and per conversion and one `Chains` per µarch (`rules::Table::archs`), and `ISel` takes the column of `mach::Target::arch`, which `-X x86:arch=` picks (default the first, `x86-64-v3`) and which also sets `vec_bits`; `native` asks `Target::host_arch`, which maps `cpuid`'s vendor, family, and model (`fe::sys::cpuid`) to the closest catalog µarch and any other x86-64 to `x86-64-v3`.
  The switch from the hand-written latencies (`insn.h`, gone) changed no instruction over lit at the default µarch, nor on `skylake`, `alderlake`, or `sapphirerapids`; `znver4`/`znver5` fold float loads into `addss` in four tests, so `native_ab.sh` (`match_mail`, unchanged on every µarch) had nothing to measure.
  `Rewrite::tied` marks the meta variables a two-address instruction of the rhs overwrites (`x86_isel.facts.tied`, which `Target::constraint` shares, and for `rm`/`rrm` that of their operation, `x86::mem_tied`); an alternative adds `Target::copy_cost` for each that something else uses (`ISel::overwritten`), and a swap of a commuting node that saves such a copy is kept.
  An address form converted by `lea` adds 64-bit values without overwriting either, at the cost of an `add`, so it wins exactly where the `add` needs such a copy.
  Without liveness, a parameter or loop φ never counts as overwritten, since its other uses are mostly in other continuations (`lit/mem/seo/dont_prop_old.mim` regresses otherwise).
  The frontend rejects a rule whose type mentions one of its meta variables, so a size or format the type names is an implicit family parameter, `{s: Nat}` or `{pe: «2; Nat»}`.
  `Table::family` instantiates it at each of `mach_isel.sizes` or `x86_isel.formats` that the `refly.check`s in the rule's type and rhs admit, if those or the guard mention it, and lets the guard decide once every parameter of nested families (`{s: Nat} {d: Nat}`; one `{s d: Nat}` would be a `«2; Nat»`) is instantiated.
  The guards say what no instruction type can: a conversion narrows or widens (`narrows`, `widens`) and `rm`/`mr` take what `x86.load` takes (`x86.is_gpr`), since their folded load is not in their rhs.
  An implicit family parameter that neither a check nor the guard mentions becomes the first meta variable of the rule instead (`Table::add`'s `param`), which normalizer rules generic in their sizes will need.
  Every float instruction checks its format in its codomain, with `mach.fpe pe` where the codomain names it and `mach.fok pe n` on a `Nat` inside it otherwise (`Idx (fok pe 2)` for `fcmp`, `mem.M (fok pe 0)` for `fstore`); so every float family takes `{pe}` but `f2f`, whose two explicit pairs leave out the same-format ones.
- The build runs `x86_isel.gen` with the plugin loaded, so `x86` and `x86_isel` exist only if `MIM_NATIVE_BACKENDS`: a native static build runs a dedicated `mim_aux` executable that links `x86_isel` without `x86`, and a cross build runs `MIM_NATIVE_MIM`.
  Without a native backend, lit excludes `lit/x86/` and drops the `x86_64-linux` feature.
  Generating needs `x86.mim` but not `libmim_x86`.

### Open points

- A multi-result pattern that should win only because it is shared is underpriced by the one-rule-per-result scheme; `sub` and `cmp` of the same operands avoid it, since `icmp_sub` costs what the `cmp` does and `mach.schedule` decides the sharing (see *Plan: flags* in `../mach/AGENTS.md`).
- Flags: `cmp` + `cc` as a rule of type `Flags` consumed by branches and `cmovcc`; keeping the flags alive until then is the scheduler's job.
- The cost unit is latency plus one per instruction, per µarch; alternatives were measured over lit at `x86-64-v3`, `znver5`, and `alderlake`:
  - Latency plus `llvm-mca`'s µops unfolds read-modify-writes and folded loads in 19 tests, since Intel's models count a micro-fused `addl %edi, (mem)` as 2–4 µops; µops need fused-domain counts first.
  - Reciprocal throughput as the per-instruction term changes nothing.
  - Doubled latency only flips a tie in five tests from `imulq $2` to `leaq (,%r,2)`.
  - The store latency of 12 in the `alderlake`/`sapphirerapids` models is in `mov`, `mr`, and `mi` stores alike, so the choices agree with the other µarchs; pricing plain stores by throughput alone would make load, `add`, and store beat `addl %edi, (mem)` there.
    The catalog cannot tell them apart anyway: `MayStore` misses stores whose flag TableGen infers from a pattern (`MOV32mr`).
- A `core.wrap.mul` by a power of two is a `shl` under `log2`, or for 2, 4, or 8 a `lea`, whichever is cheaper with the copy that the tied `shl` needs; the rule lives in isel, since `core` normalizes `a + a` to `2 * a`.
- A two-address form ties with `lea` where its value goes to a return or call, so `return x + c` for a parameter `x` costs `mov` and `add` instead of one `lea` (`lit/arm/emit_imm.mim` on x86); isel does not see the ABI copy.
- The copy charge only sees use counts, not liveness: an operand whose other uses all come earlier is charged anyway, and a parameter used again in the same block is not; `Target::untie` repairs the latter for commutative operations and `add` after scheduling.

## Register Allocation

SSA-based allocation (Hack/Braun) with PBQP coloring, each step a phase on the World:

- Pressure-aware list scheduling.
- Spill first until MaxLive ≤ k (Braun & Hack, *Register Spilling and Live-Range Splitting for SSA-Form Programs*, CC 2009): done as `mach.spilling`, see *Status*.
- PBQP coloring with `rn_priority` set to PEO positions, so RN never fails on chordal SSA graphs (Buchwald, Zwinkau, Bersch, *SSA-based Register Allocation with PBQP*, CC 2011); `pbqp::solve` already supports this.
- Fixed-register instructions (`div` with rax/rdx, shifts by `cl`) are isolated by live-range splits right before and after them, so the graph stays chordal; calls, returns, and the entry are parallel copies instead.
  Chordality alone is not enough with fixed and clobbered registers, so every live value is split at all these instructions and at calls (Hack).
- Two-address forms: if operand 0 is still live after the instruction, split it first, then add a tied edge between result and operand.
- φ copies become affinity edges (a move's cost off the diagonal) in the same PBQP instead of a separate coalescer.
- SSA destruction: block params stay as the φs; every jump is a parallel copy from its argument registers to the parameter registers, which `emit` sequentializes (through a free register for cycles, else `xchg`).

Copies, spills, and reloads at different program points stay distinct Defs because each takes its chain token (see *The schedule is the `mem.M 0` chain*).

### Register Assignment

The result of coloring lives in the graph: every use of a value is wrapped in

```
axm in: {n: Nat} → [r: Idx n] → {T: *} → T → T; // mach.in
```

- `mach.in r v` is `v`, which lives in register `r` of its class in hardware encoding order (rax = 0, rcx = 1, rdx = 2, rbx = 3, rsp = 4, rbp = 5, rsi = 6, rdi = 7, r8 = 8, …, r15 = 15), or in XMM register `r` for a `math.F pe` value.
  The lets `x86.reg.rax = 0I4` etc. form the module `x86.reg` and the lets `x86.xmm.xmm0 = 0I4` etc. the module `x86.xmm`, whose subtags are in that order; C++ takes a register's encoding from them (`encoding(reg::rax)`), and `x86_isel.facts` names them in the register file and ABI (`num_regs`, `arg_regs`, …).
- Both register files have 16 registers, so `r` is an `I4`, and the type of `v` gives the class; the width comes from the type, so al/ax/eax/rax need no names, and since one value occupies a whole physical register, subregisters cannot alias.
- `in` is no instruction: they are not scheduled and sit on no chain, like `mach.addr`.
- Not wrapped: literals (immediates), `mem.M`, `mach.Flags` (one flags register), `mach.Spill T` (a stack slot each, in `emit`), `Addr` itself (its base and index are wrapped inside it), and a branch's unscheduled `cc`.
- `Liveness::values` already looks through non-instruction Defs, so `in r v` counts as a use of `v` without changes.

Use-wrapping is def-annotation:

- A value has one register for its whole live range; live ranges split only at jumps.
- Each value is a distinct Def (its chain token), so all its uses share one hash-consed `in r v`; wrapping the uses is the substitution `v ↦ in r v` over the function body, per block and without type changes.
- The output register of an instruction is recorded only there, as is the register of a block parameter; "where does `v` live" is a per-function map collected from the `in` nodes, and the graph stays the source of truth.
- A result nobody uses has no record of its register, so dead pure instructions are dropped before coloring; a dead result of a fixed-register instruction (`div`'s remainder) is a clobber known from the instruction itself.

Parallel copies are jumps:

- A jump `k (m, a, b)` to a block `k (m, a', b')` is the parallel copy `reg(a) → reg(a')`, `reg(b) → reg(b')`, as a call already does when it passes its arguments and receives its result in the return continuation's parameter.
- So there is no copy instruction: every live-range split is a fresh continuation whose parameters are the copies; a `mach.constrain` segment has a single predecessor, so it only takes the values that may change their registers, and all others stay free in it.
- SSA destruction needs no graph rewrite; `emit` sequentializes each jump's moves.
- A branch moves nothing, since its targets take nothing but memory; a shuffle goes at the end of a block that jumps to a join.
- A split continuation has one predecessor and follows it directly, so `emit` falls through to it and prints no label.

Example (SysV: `a` in rdi, `b` in rsi, the result in rax):

```
con f (m: mem.M 0, a b: I64, ret: Cn [mem.M 0, I64]) =
    let (m, x) = mach.sched x86.add m (mach.in 7I4 a, mach.in 6I4 b);
    let (m, y) = mach.sched x86.imul m (mach.in 7I4 x, 3I64);
    ret (m, mach.in 7I4 y)
```

`add` writes `x` into rdi, which only `mach.in 7I4 x` states; the jump to `ret` is the copy rdi → rax.
A `div` is isolated as `pre (m, a)` into `con pre (m: mem.M 0, a: I64)`, which divides `mach.in 0I4 a`.

Invariants after coloring, checked by `mach.regalloc` over a fresh `Liveness`:

1. Every use of a value of a register class is `in r v` (general-purpose) or `fin r v` (floating-point), and all of them agree on `r`.
2. Values live at the same point have distinct registers.
3. Two-address: `reg(result) = reg(operand 0)`.
4. Fixed registers: operands and results of `div`/`idiv`, shifts by `cl`; clobbered registers are not those of operands.
5. Every result whose register its instruction does not imply has a use.
6. No value live across a call is in a caller-saved register.
7. No instruction is off the chain.
8. No two flags values and no flags value and a clobber of the flags (an instruction with `Constraint::clobbers_flags` or a call) are live at the same point.

Call arguments and results, entry parameters, and returned values are no invariant: they are parallel copies that `emit` performs.
`mach.regalloc` checks all of these after every function (there is no separate `x86.check_ra` phase).

Phases:

- `mach.constrain` splits live ranges right before fixed-register operands and two-address operands that stay live, and right after fixed results that stay live, and at every restriction (see *Status*); it emits `in` for the precolored values only.
  A fixed *definition* does need a split after it: precolored for its whole live range, a quotient live across another `div` or a call would need two registers at once.
  Entry parameters and a return continuation's parameter are treated the same way without a graph change: they only prefer their ABI register, and `emit` copies them out of it.
  Call arguments and returned values need no split either: the jump is the parallel copy into the callee's parameter registers.
  An operand that is split off and stays live occupies two registers at the jump, so `mach.spilling` has to count it in `extra`; shifts by `cl` need it, too.
- `mach.regalloc` builds one PBQP per function and register class (16 options, rsp ∞ in the general-purpose one and none reserved in the floating-point one): fixed operands and results (`constraint()`) are precolored; interference edges are ∞ on the diagonal, tie edges ∞ off it, jump-argument–parameter affinities cost a move off it; clobbers go into the cost vectors (`rdx` on `div`'s operands, caller-saved registers across a call); `rn_priority` is the position of the definition in an order that visits dominators first (see *Status*).
- `x86.emit` reads the registers from the `in` map, sequentializes each jump's moves, saves the callee-saved general-purpose registers it uses, and falls through where its layout allows (see *Status*).

Each stage dumps and round-trips, so lit tests check `mach.in` directly.

## Pattern Database

Don't scrape patterns; factor the database as semantics × forms × costs.
The explosion is in forms (widths, register/memory/immediate operands, VEX/EVEX), not in meaning.

- **Machine facts in Mim**: the module `facts` of `x86_isel.mim` states each instruction's constraints in its own operand order: `tied` as `(insn, i)`, `commutes`, `noncommutes`, `keeps_flags`, and fixed `operands`, `results`, and `clobbers` as `(insn, index, x86.reg.r)`; a member of a family (`x86.cc.o`) stands for the family.
  They sit in `x86_isel`, not `x86.mim`, since `World::annex` registers annexes only for loaded plugins and the generator loads `x86` merely as an import, as its library depends on the output; the plugin page of `x86_isel` shows them.
  `mach_isel::Gen` reads them (`Gen::table`), checks each entry against its axiom's type (an axiom of `x86` or `mach`, an operand or result index below its arity) and answers `Gen::tied` from them; it writes them to `insn_table.h` (`-X x86_isel:facts=<file>`, `mach::Facts`/`mach::Fixed`), which `mach::Target` reads for `Target::constraint` and `untie` (`Target::tables`).
  The tables after `sized_by_op` are about the backend as a whole: the register file and System V ABI, the capabilities, `untie`, `shares_flags`, and `imm_ops`; see the plugin page of `x86_isel`.
  The table `vopcodes` does the same per float format for an instruction generic in the lane count (`mach::is_vinsn`), with the columns one lane, 128, 256, and 512 bits (`mach::Format`, `mach::column`), where a row takes one format or a tuple of formats with the same opcodes; a packed `rm` form takes only a pool operand, as a packed legacy-SSE memory operand faults when unaligned.
  The table `opcodes` names per form (`rr`, `ri`, `rm`, `mr`, `mi`; a conversion appends its destination width) and register width the LLVM opcode that `emit` prints, so widening is a Mim fact (`x86.add` at 8 bits ↦ `ADD32rr`); a sequence is `+`-joined (`x86.rsub` ↦ `NEG32r+ADD32rr`), costed as a sum later and not checked against the facts.
  `mach_isel::Gen` derives `tied` (from a single opcode's tie in a form `rr`/`ri`/`rm`, past `mach.Flags` operands, but not for a memory instruction, whose operands LLVM orders otherwise, so `kfload` lists its tie to the pass-through), `commutes` (a tied binary instruction whose `rr` opcodes commute; `TEST` and `CMOV` commute in LLVM but are untied or ternary here), and `keeps_flags` (no opcode of any row defines `EFLAGS`) from `opcodes`, so the tables list only sequences (`fsel`, `rsub`) and opcode-less instructions (`mach.spill`); deriving them left `insn_table.h` byte-identical.
  `facts.noncommutes` cancels the derivation for an instruction whose `isCommutable` lies: `fmin`/`fmax` are not commuted, since the `ieee754` and extrema select sequences and the second-operand rule of `minss` depend on the operand order.
  `operands`, `results`, and `clobbers` stay explicit: the catalog's implicit `Defs` is a set, and `div`'s quotient/remainder roles live in `X86ISelDAGToDAG.cpp`, not TableGen; the `rdx` clobber comes from the `xor`/`cqo` of the sequence.
  `check` in `gen.cpp` holds a single opcode against the facts: `keeps_flags` but defines `EFLAGS`, a tie LLVM has and the facts lack, `commutes` without `isCommutable`, a fixed operand that is no implicit use (`is_reg`), a form's immediate or memory operand, the memory width, and a register narrower than the width; each was mutation-tested.
  A tie the facts have and LLVM lacks passes (`imul` `ri` is `IMUL32rri`), as does a clobber LLVM lacks; zeroing by `xorl` is `x86.xor` `rr` at 32 bits, since `mov` keeps the flags and `emit` only zeroes while none are live.
  The conditions valid after each flag producer are the table `facts.shares_flags`, which `mach.peephole` asks through `Target::shares_flags` (see *Plan: flags* in `../mach/AGENTS.md`); the 32- and 64-bit restriction comes from the `rr` opcodes.
  Axioms in bulk (vector instructions) would be generated as `.mim` together with their constraints, so Mim stays the one place.
- **Catalog (generated C++)**: `scripts/td2cpp.py --llvm-src <llvm-project>` writes the checked-in `include/mim/plug/x86_isel/catalog.h` (`mach::Opcode`, `include/mim/plug/mach/catalog.h`) from `llvm-tblgen --dump-json` over `X86.td`: every opcode that is no pseudo, with operands, the input tied to its first output, `isCommutable`, implicit defs and uses (`EFLAGS`), predicates, its AT&T asm template, its encoding size, and its costs per µarch (`--arch`, default `x86-64-v3`, `skylake`, `alderlake`, `sapphirerapids`, `znver4`, `znver5`).
  It keeps the opcodes whose `Has*` predicates are all at the x86-64-v3 level or AVX-512F, DQ, BW, and VL (`--feature`), and of EVEX only those that predicate on one of these and take no writemask or are a register or memory form (`Zrrk`, `Z128rmkz`, `Z256mrk`, …) or a gather or scatter, which drops APX, whose promoted twins predicate on `In64BitMode` alone: about 10k opcodes; µarchs without AVX-512 have no costs for the EVEX ones.
  The script instantiates each asm template with fixed operands per operand type, `llvm-mc --show-inst` checks the line and names the opcode it assembles to (`assembles_to`, e.g. a CodeGenOnly twin's `_Int` form), and `llvm-mca --instruction-tables` costs it; mca's pipeline simulation (`--instruction-info`) hangs on `dpps`, `aeskeygenassist`, and `xsave` on Intel models, and mca 23 crashes on 16-bit and segment `push`/`pop`, which the script bisects away and leaves without costs.
  It is pure data keyed by opcode, where Mim buys nothing; it is complete even where no axiom exists yet, since only `x86_isel.gen` compiles it.
  The `.td` files come from an LLVM source tree, which only the script needs, not the build; the header names the versions of the `.td` files and of `llvm-mca`, which may differ.
  The costs come from `llvm-mca` alone, one source per µarch table; uops.info would only be a later cross-check, and it has per-flag read/write, which `EFLAGS` as a whole lacks.
- **`x86_isel.gen` joins both**: it fails the build on a mismatch between `opcodes` and the catalog (`Gen::catalog`) and writes the named opcodes' rows and cost rows per µarch to `insn_table.h` (`insn::catalog`, `insn::costs`, `insn::opcodes`, and the catalog's register names `insn::reg_names`/`kinds`), which is all `libmim_x86` sees.
  `emit` prints every instruction of an axiom from these templates (`mach::Emitter::print` fills `$name` by operand kind, so `GR32` prints `%eax` by `mach::reg_name`, and a `ccode` by `x86.cc`'s subtag, `cc_subs` in `autogen.h`), most of them through `mach::Emitter::print_insn` (see `../mach/AGENTS.md`); only sequences, wrapped instructions (`mask`, `maskz`), and the glue (moves, spills, slot copies, prologue, branches, calls, the `jnp` fixup of `fcmp`) stay hand-written.
  This was byte-identical in machine code over lit at the default k and k=4; the text changed to LLVM's spelling (`imull $3, %eax, %eax`, `cmovel`, `cvtsi2ss` without `l`).
  The cost formula stays latency plus one (see *Open points* under *Instruction Selection with PBQP*); the default µarch waits for a workload that `native_ab.sh` can tell apart.
- **Semantics (hand-written, small)**: one Mim `lam` per iclass, written over `core`/`math`/`mem` and parametric in width.
  About 100–150 iclasses cover what a compiler emits.
- **The pattern database is these semantic terms read backwards**: isel compiles them into a rule table.
  The same source also gives a reference interpreter for x86 worlds.
- **Verification**: differential tests per generated form, running the real instruction against the normalized Mim semantics on random inputs.
- Rejected as primary sources: Ghidra SLEIGH (decoder-oriented), K-x86-64 (huge, K-specific), Strata (partial).
- Long-term option: synthesize the rule library from semantics (Buchwald, Fried, Hack, *Synthesizing an Instruction Selection Rule Library from Semantic Specifications*, CGO 2018).
- Hand-written regardless: the condition-code mapping, address modes, and the ABI.

## Verification

- Integer-only lit tests that run under `-p ll` should also run under `-p %native` with the same expected output.
  The allowlist is a set of `%if native %{ … %}` RUN lines in those tests (feature set in `lit/lit.cfg.py`): every test that `-p opt … -p %native` compiles and runs correctly, 144 in `lit/` besides `lit/x86/`.
  On an AArch64 host the same lines run the `arm` backend, which is verified less far; see `../arm/AGENTS.md`.
  The others need aggregate memory operations, a `mem.malloc` of a size that is no value, escapes, or hit the spilling gaps above.
- `scripts/backend_ab.sh` compares the cycles per call of the `lit/tensor` kernels with `-p ll` and a bare `llc -O2`, LLVM's codegen without its middle end.
- `mim-pbqp-test` checks `solve` against `solve_exhaustive` on small instances; there is no `mim-x86-test` yet, and the register-allocation invariants are checked by `mach.regalloc` on every compiled function instead.
- The optimizer-dump oracle for any change to the pre-isel pipeline.
