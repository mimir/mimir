# mach

- The plugin `mach` is everything target-independent of the native backends `x86` and `arm`: the axioms `Flags`, `Spill`, `in`, `sched`, `slot`, `load`, `store`, `spill`, `reload`, the float format checks `fpe`/`fok`, the float rule types and the families `float.arith`/`float.unary`, the isel guard `lit`, and the phases `libm`, `legalize`, `schedule`, `close`, `spilling`, `constrain`, `color`, and `live`; besides `Liveness`, `ISel`, the bases `Emitter`/`AsmEmit`, `mach::Gen`, and `mach::Target`.
- Its code sees `core`, `mem`, and `mach` directly; there is no flag table of annexes in the Target.
  A backend's Target only adds its instructions (`is_machine_insn`, `is_mem_insn`, `is_removable`), its condition codes (`is_flags`, `is_sched_cc`), its register file, ABI, `constraint`, and `fits_imm`.
- Plugins never link each other, so whatever a backend derives from or instantiates is header-only, and the longer parts are compiled once into `libmim_mach` and reached via `GET_FUN_PTR`, as `ll::Emitter` does: `mim_mach_emit` (the control flow behind `Emitter::emit`, which owns the `Liveness`), `mim_mach_isel` (the factory behind `hook_isel`), and `mim_mach_gen` (behind `<backend>_isel.gen`, which needs `core`/`math`/`refly`).
  Keep `Liveness` out of the `Emitter` class: its constructor lives in `libmim_mach`, which a backend cannot link.
- `hook` constructs a phase with `Target::of(driver)`, the one loaded backend's Target; the phases read their `-X` arguments as the backend's (`-X x86:k=3`).
- `Libm` is a `mim::DS2CPS` before `mem.add_mem`: it lifts a `math` operation without an instruction into a call of a bodyless, memory-free `Cn [F…, Cn F]` named after its libm function, and `mem.add_mem` adds the `M` to it like to every Lam.
  It needs a real memory, which only `mem.add_mem` threads; `mach.schedule` maps a token to its chain end only in the Lam that defines it, so a placeholder or the enclosing Lam's `M` leaves a stale one in later continuations.
- `Legalize` is a `mim::DS2CPS`: `mem.malloc`/`mem.free` become CPS calls of bodyless `Cn`s named `malloc`/`free`, which the emitters call by symbol.
- After `legalize`, no `core.Ptr` is left: pointers are `I64` and memory goes through `load`/`store`, which isel must replace (`Target::is_lowered`).
- After `mach.close`, every join is closed over its values, and every other block has a single predecessor and is nested in it, so liveness is one sweep over each tree of nested blocks; don't build analyses that propagate values across jumps.
  `mach.close` is the one place that computes liveness to a fixed point; a later phase that adds blocks must keep them closed or give them a single predecessor.
- The unit of compilation is not a function but a root child of `Nest(world, funs, true, Nest::Place::Late)` (`units()`): the closed functions are pinned there, and a closed `Cn` without a return continuation sinks into the only unit that jumps to it or stays at the root as a unit of its own.
  `FunPhase` visits the units bottom-up along the root's `Nest::Node::topo`; `AsmEmit` emits them as their symbols are first used; `Liveness` stops at another unit's entry.
  A jump to another unit or to a bodyless `Cn` passes its arguments like a call, drops the frame (`Emitter::leave`), and jumps to the symbol.
- Inside a class derived from `Emitter` or `FunPhase`, a bare `target()` is the base's accessor; pass `Target::of(driver)` to the base constructor explicitly.
