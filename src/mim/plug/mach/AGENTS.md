# mach

- The plugin `mach` is everything target-independent of the native backends `x86` and `arm`: the axioms `Flags`, `Mask`, `Spill`, `in`, `zext`, `view`, `sched`, `flagged`, `slot`, `load`, `store`, `spill`, `reload`, the float format checks `fpe`/`fok`, the float rule types and the families `farith`/`funary`, the addresses `Addr`/`addr`/`index`, the isel guard `lit`, and the phases `libcall`, `legalize`, `schedule`, `close`, `regalloc`, `peephole`, `spilling`, `constrain`, and `live`; besides `Liveness`, `ISel`, the bases `Emitter`/`AsmEmit`, `mach::Gen`, and `mach::Target`.
- Its code sees `core`, `mem`, and `mach` directly; there is no flag table of annexes in the Target.
  A backend's Target only adds its instructions (`is_machine_insn`, `is_mem_insn`, `is_removable`), the negation of its condition codes (`negate_cc`), its register file, ABI, `constraint`, `untie`, `fits_imm`, and `fits_mask`.
- Plugins never link each other, so whatever a backend derives from or instantiates is header-only, and the longer parts are compiled once into `libmim_mach` and reached via `GET_FUN_PTR`, as `ll::Emitter` does: `mim_mach_emit` (the control flow behind `Emitter::emit`, which owns the `Liveness`), `mim_mach_isel` (the factory behind `hook_isel`), and `mim_mach_gen` (behind `<backend>_isel.gen`, which needs `core`/`math`/`refly`; it also writes the backend's machine facts from its isel plugin's family `facts` to `insn_table.h`, see `facts.h`).
  Keep `Liveness` out of the `Emitter` class: its constructor lives in `libmim_mach`, which a backend cannot link.
- `hook` constructs a phase with `Target::of(driver)`, the one loaded backend's Target, including the backends' `emit`; the phases read their `-X` arguments as the backend's (`-X x86:k=3`).
- `Target::arch` reads `-X <backend>:arch=` from the Driver on first use, not when `Plugin::target` creates it, so an argument added after loading the plugin (from Python, say) counts; a phase before isel such as `legalize` already depends on it through `vec_bits`.
- `LibCall` (`mach.libcall`) is a `mim::DS2CPS` before `mem.add_mem`: it lifts an operation without an instruction into a call of a bodyless `Cn` named after its C function, typed by the operation's own arguments and result.
  A `math` operation becomes a memory-free `Cn [F…, Cn F]` of libm, to which `mem.add_mem` adds the `M` like to every Lam; `mem.strlen` already takes and yields its `M`, which `mem.add_mem` leaves alone.
  It needs a real memory, which only `mem.add_mem` threads; `mach.schedule` maps a token to its chain end only in the Lam that defines it, so a placeholder or the enclosing Lam's `M` leaves a stale one in later continuations.
- `LibCall` also lifts `mem.malloc`/`mem.free`, which carry their `M` like `mem.strlen`; since their types depend on `T`, it keeps one bodyless declaration per type, all named and called as the same symbol.
  `mach.legalize` then rejects a call of such a declaration whose argument stays a type-level `Nat` (`lit/btensor/init.mim`).
- `Legalize` short-circuits a branch on `core.bit2.or`/`and` into one branch per operand, so isel branches on each comparison's flags instead of `setcc`/`or`/`test`; every duplicated edge gets its own wrapper.
  It also sets every filter to `ff`: a later rewrite would otherwise inline a `tt`-filtered block into such a wrapper and give that block's targets a second predecessor.
- `zext d v` is a view like `in`: no instruction, no register of its own, a use of `v`; `Target::strip`/`unview` see through it, `Constraint::ops` are its `v`, and `Emitter::use_reg` reads `v`'s register.
  It is sound only where every register copy, spill, and reload moves all 64 bits, which the emitters do; a backend that moves less must not produce it.
- `view T v` is the same for a register of class `Vec`: lane 0 of a vector as a scalar, or a scalar as a vector whose other lanes are undefined, so a lane rule needs no move; `Target::is_view` covers both.
- A rule whose lhs applies no axiom has a `rules::Other` as its root: an Extract at a dynamic index (a select) or a literal one (a lane), a Tuple, or a Pack.
  `gen` keeps a meta variable of several float lanes whole, except where the lhs is the Var itself, which is the tuple of the lanes η-collapsed (`vtuple4`).
- An address `mach.addr (disp, base)` or `mach.index a (i, scale)` is the union of the forms that x86 and AArch64 encode, like LLVM's `AddrMode`; a backend's rules build only the forms its instructions take, and its emitter rejects the rest.
  It is no instruction (`Target::is_machine_insn`), and liveness, spilling, and coloring see its registers as uses of the instruction that takes it.
  x86 covers it as the non-terminals `Base`/`Index`/`Addr` independently of its consumer; `arm` matches it inside each load and store rule, since what AArch64 encodes depends on the access size.
- A guard atom of the backend's plugin (`arm.disp`) is a runtime guard: `gen` turns the meta variables it mentions into `Want::Lit` and writes it as `rules::Rewrite::check`, which `ISel::append` builds on the matched literals and keeps the match only if the backend's normalizer yields `tt`.
  `imm` and `lit` stay compile-time wants, since `fits_imm` needs no term.
- `Liveness::readers(v)` is the backend's use list: every instruction or terminator of the function that reads the value `v`, through `in`, views, argument tuples, and conditions; `UseMap` (`use.h`) answers the same one level lower, per operand.
  Ask it instead of scanning `uses`/`term_uses`.
- `Legalize` splits a vector of floats that is no `Target::is_vec` into a tuple of the widest vectors that fit and the remaining lanes, turns an `Insert` into a vector into the tuple of its lanes, splits the mask of a `vec.mzip` with its vectors, splits aggregate loads and stores into their scalars and vectors (`aggregate.h`), and lowers a dynamic index into an array of more than two scalars or lanes to a tree of selects; without a loaded backend, nothing is a vector.
  A Pi's domain of lanes stays whole, since it is a list of parameters: only a component of a domain is one value.
- A parallel copy passes each move the width of its value (`Src::bits`), since a register of class `Vec` may hold a scalar or a vector up to `vec_bits`; a swap takes the wider of its two.
  `Emitter::widest_vec` is the widest value of class `Vec` in a register of the function, and `Emitter::to_abi` runs before an ABI call, the return of an ABI function, and a tail jump to one (x86's `vzeroupper`).
- `Target::untied` says that the encoding the Target picks for a two-address instruction needs no tie (x86's VEX); `Rewrite::tie` names the instruction behind `Rewrite::tied` (`Gen::tie`), so isel charges no copy for it then.
  `Gen::twin` names another encoding of an opcode that `insn_table.h` carries along for the emitter (x86's VEX form of an SSE opcode).
- `mach.abi` (`Abi`) runs right after `legalize` and lowers the structs and arrays that a C function, an external or bodyless `Cn` with a memory token, takes or returns by value to the pieces of `Target::pieces` (SysV eightbytes, AAPCS64 homogeneous float aggregates or 8-byte chunks).
  An external rebuilds an aggregate from its pieces through a `slot` and returns through its continuation's split; a call does the converse, and a large result goes through a hidden pointer (`Target::sret_first_arg`), a large argument by reference on AArch64 (`Target::big_by_reference`).
  The register phases thus only see scalars; a return passes several values per class (`Target::num_ret_regs`, `ret_locs`).
  A direct call of an external's return continuation is lowered in place: a wrapper continuation would be a join with an aggregate parameter, and a vector parameter there is one value that nothing built from its lanes.
- After `legalize`, no `core.Ptr` is left: pointers are `I64` and memory goes through `load`/`store`, which isel must replace (`Target::is_lowered`).
- After `mach.close`, every join is closed over its values, and every other block has a single predecessor and is nested in it, so liveness is one sweep over each tree of nested blocks; don't build analyses that propagate values across jumps.
  `mach.close` is the one place that computes liveness to a fixed point; a later phase that adds blocks must keep them closed or give them a single predecessor.
  It also splits a join's tuple parameters into values and lets a return continuation forward its live-ins to a closed block, so a value's life, and with it the restriction to callee-saved registers, ends at the call.
- The backend compiles function by function, where a function is a closed `Cn` with a body; a block that can still return refers to the return continuation and stays nested in its function, so only a block that never returns may be closed and thus a function of its own, like a `[[noreturn]]` function in C.
  `FunPhase` takes one `Nest(world, Nest::Place::Early)`, whose root has exactly the closed mutables as children, and visits the functions in reverse `reverse_topo()` order, so callees come first; `AsmEmit` emits them in that order too, so a caller finds the `param_regs` of a known callee already emitted.
  A function's sibling SCC in that Nest also decides `known()`, since recursion through another closed function also disqualifies a function; a `UseMap` of the World finds the uses other than as a callee.
  `Liveness` stops at any other closed block and orders the blocks by `Nest(fun, Nest::Place::Late)`, the function as it is now, so a phase that replaces or adds blocks inside a function needs no bookkeeping.
  A jump to another function or to a bodyless `Cn` passes its arguments like a call, drops the frame (`Emitter::leave`), and jumps to the symbol.
- A function that is neither external nor recursive and is only ever called or jumped to (`known()`) has no ABI but a `Conv`: `mach.regalloc` colors it without argument-register preferences, and its callers, spilled and colored after it, pass its arguments in its `param_regs` and keep values across a call of it in any register outside its clobber set.
  `param_regs` moves a parameter colored callee-saved to a free caller-saved register, so the clobber set is caller-saved and the spiller's ABI cap at calls stays sound.
  The clobber set lives in `RegAlloc` only, which is why spilling, constrain, and coloring are one phase that handles a function at a time; whereas `Emitter` reads `param_regs` back from the callee's `in`s: what one phase tells a later one is in the IR, a table within one phase is fine.
- Inside a class derived from `Emitter` or `FunPhase`, a bare `target()` is the base's accessor; pass the Target to the base constructor explicitly (`Target::of(driver)`, or `AsmEmit::target` for an `Emitter`).

## Plan: flags

`Flags` is a register class with one register on x86 and arm, which the spiller handles like the other classes, except that it recomputes the flags instead of reloading them.
Each step below stands on its own:

1. Done: `mach::Emitter::insn` tracks the flags for every backend; a `mach.Flags` operand is a use and a `mach.Flags` result a definition, so the one per-instruction fact is `Constraint::clobbers_flags`.
   `gen` derives it from the catalog's `EFLAGS`/`NZCV` for an instruction with `opcodes`; the tables `x86_isel.facts.keeps_flags` and `arm_isel.facts.keeps_flags` add the rest (see *Pattern Database* in `../x86/AGENTS.md`).
2. Done: an unscheduled condition (`Target::is_cond`, an App of the backend on a `mach.Flags`) is the condition of a branch and no instruction, like `in`/`zext`.
   `mach.schedule` leaves a branch's condition unscheduled and puts only its other uses on the chain (`setcc`/`cset`), so liveness, spilling, coloring, layout, and `emit` see the branch use its flags without special cases.
   `negate_cc` stays virtual, since `^1` is no rule (SPARC negates with `^8`); `is_flags` is structural in `mach`.
   A target without flags would branch on a condition over registers (`blt (a, b)`), which `is_cond` would then have to admit.
3. Done: `num_regs(Flags)` is 1 on x86/arm (0 would suit a target without flags, 8 PowerPC), and a known callee's `Conv` clobbers it.
   `spill_fun` spills `Flags` before `Gpr`: an instruction with `Constraint::clobbers_flags` occupies the register, and a reload recomputes the flag setter from the current versions of its operands, whose longer lives the `Gpr` pass then sees.
   `schedule` places a flag setter once per continuation that reads it, right before the first reader, so a flags value never reaches a join, where `mach.close` would make it a parameter that no copy can move; readers in one block share it unless something clobbers it in between (`lit/x86/emit_flags_clobber.mim`, the former shared-`cmp` gap).
   The flag setter of a branch goes last, after the instructions hoisted into its block, so `cmp` and `jcc` stay adjacent and fuse; a fresh one, if other instructions of the block read the old one.
   A condition used as a value stays rematerialized per use: shared and hoisted, its `Bool` lived longer and cost spills at small `k` (`lit/tensor/pool.mim`).
   `mach::Emitter` keeps the flags into a block only if they live into it (`enter`), which replaced `fell_`; its dynamic check stays the only one, as the coloring checker does not verify flags.
4. Done: where the flags stay live across an instruction that clobbers them, the flags pass of spilling takes `Target::keep_flags`, an equivalent that leaves them alone (x86: `add` as `add3`, a `lea`), while isel keeps picking the clobbering form (`lit/x86/emit_flags_lea.mim`).
   It is a hook of its own rather than part of `untie`, which only `mach.constrain` calls, after the flags pass decided; a twin only drops constraints, so the later phases need not know; without one, step 3 recomputes the flag setter.
   arm needs none, since its arithmetic leaves the flags alone.
5. Done for x86: `mach.peephole`, an `RWPhase` after `regalloc`, drops a flag setter whose readers may read the flags of the clobbering instruction right before it (`Target::shares_flags`) and turns that instruction into `sched (flagged f) m x`, which yields `[C, Flags]`; LLVM does the same late (`X86InstrInfo::optimizeCompareInstr`).
   It only fuses within a block, compares operands through the parameters of a block with one predecessor (`Peephole::origin`), and keeps a setter whose producer's value nothing else reads, as that value has no register; `Target::sched_insn`/`sched_res` see through `flagged`, so the emitters print `f`.
   With `shares_flags` false, it leaves the assembly of all lit/extra `.mim` byte-identical up to gid-suffixed labels.
   Typing every instruction as `[Flags, Idx s]` from isel on is rejected: nearly every x86 ALU instruction would carry an unread `Flags`, and isel, scheduling, and spilling would all have to handle it for a gain of one µop per fused pair.
   Giving the flags per-flag Boolean semantics is rejected too: normalizing a reader would turn `cc.l (sub (a, b))` back into `icmp.sl (a, b)` and undo isel.
