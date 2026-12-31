# Native Backends {#backend}

[TOC]

MimIR has two native backends besides the LLVM-emitting [`ll`](@ref ll): [`x86`](@ref x86) for x86-64 and [`arm`](@ref arm) for AArch64.
Both translate a MimIR program directly into GNU assembler text, which `clang` or `as` assembles.
This page explains how they work; the living design notes and status of each backend are `src/mim/plug/x86/AGENTS.md` and `src/mim/plug/arm/AGENTS.md`.

## Motivation {#backend_motivation}

[`ll`](@ref ll) reaches every target that LLVM supports; the native backends exist for three other reasons:

- **One IR all the way down.**
  The native backends show that a single IR can take a program from a high-level DSL down to assembly.
- **Higher-order code.**
  LLVM is built around C-like functions, calls, and stack frames, so a language that works differently has to encode its continuations and calling conventions in these terms.
  In MimIR, a return point is a continuation like any other, and the backend decides how to pass its arguments.
  This part is young: the design aims at closures and continuations, but we have not measured yet how much they gain.
- **Vector code.**
  Masks, gathers, and scatters are typed operations down to instruction selection, so if a vectorized program ends up as poor assembly, we can fix the rule or phase at fault.

## Design in a Nutshell {#backend_design}

- **Everything stays in MimIR.**
  There is no separate machine IR: instruction selection, scheduling, spilling, register assignment, and SSA destruction are all [phases](@ref phases) on the [`World`](@ref mim::World), in the style of [libFirm](https://libfirm.github.io/).
  Machine instructions are ordinary axioms, so dumping, `-o` round-trips, lit tests, and the type checker work at every backend stage.
- **SSA until the very end.**
  Register allocation runs on SSA form (Hack and Braun style); SSA destruction happens only in the emitter, which turns each jump into a parallel copy.
- **PBQP twice.**
  Both instruction selection and register assignment are posed as partitioned boolean quadratic problems and solved by the in-tree solver `libpbqp` (`src/pbqp/`).
- **Rules are Mim, compiled to C++.**
  The instruction-selection rules are `rule`s in the plugins `x86_isel` and `arm_isel`.
  The build compiles them to C++: a function that matches each pattern, a function that builds each replacement, and tables that index these functions and hold the costs.
- **No CFG in the IR.**
  The schedule is an explicit edge in the graph: the `mem.M` chain.
  After `mach.close`, every join is closed over its values, so liveness is a local sweep; loops and nesting come from the [`Nest`](@ref mim::Nest).
  What the backend still needs to know about jumps between blocks is a view of the IR in one place, `mach::CFG`.
  Whatever a phase derives (liveness, next-use distances, conventions) is a side table within that phase; what a later phase needs is in the IR.

## Usage {#backend_usage}

Load the backend plugin and name the output file:

```sh
mim -p opt foo.mim -p x86 -X x86:o=foo.s && clang foo.s -o foo
mim -p opt foo.mim -p arm -X arm:o=foo.s && clang foo.s -o foo
```

Loading the plugin appends the backend's phases to the default pipeline (see `opt.mim`); without `-X <backend>:o=`, the output goes to `<world>.s`.
Since both backends register the same target-independent machinery, loading `x86` together with `arm` is an error.

| Argument                             | Meaning                                                                                                                                                                                                       |
| ------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `-X x86:o=<file>`, `-X arm:o=<file>` | Assembly output; `-` is stdout.                                                                                                                                                                               |
| `-X x86:k=<n>`, `-X arm:k=<n>`       | At most how many registers of each class the spiller may use (default: all allocatable ones, e.g. 15 general-purpose ones on x86 and 26 on AArch64); a small `k` stress-tests spilling.                       |
| `-X x86:vec=<bits>`                  | The widest vectors to use: 128, 256, or 512 bits; by default the widest that the µarch has, 512 on `sapphirerapids`, `znver4`, and `znver5` and 256 otherwise.                                                |
| `-X x86:arch=<µarch>`                | The µarch whose `llvm-mca` costs isel minimizes: `x86-64-v3` (default), `skylake`, `alderlake`, `sapphirerapids`, `znver4`, `znver5`, or `native`, which picks the closest of these to the host by `cpuid`.   |
| `-X arm:arch=<µarch>`                | Likewise on AArch64: `generic` (default), `cortex-a72`, `neoverse-n1`, `neoverse-n2`, `neoverse-v2`, `apple-m1`, or `native`, which picks Apple's cores or the closest by the part number in `/proc/cpuinfo`. |
| `-X <backend>:color-dot=<file>`      | The register-assignment PBQP of each function as Graphviz DOT; see @ref backend_testing.                                                                                                                      |
| `-X <backend>:isel-dot=<file>`       | The instruction-selection PBQP as Graphviz DOT; see @ref backend_testing.                                                                                                                                     |
| `-X <backend>:isel-in-dot=<file>`    | The program that instruction selection gets as Graphviz DOT.                                                                                                                                                  |
| `-X <backend>:color-in-dot=<file>`   | Each function right before register assignment as Graphviz DOT.                                                                                                                                               |

The full lists are generated from the plugins: [`-X x86:<arg>`](@ref xarg_x86) and [`-X arm:<arg>`](@ref xarg_arm).

The backends exist whenever the build has a `mim` that can compile the rules (`MIM_NATIVE_BACKENDS`): its own, or a native one given by `MIM_NATIVE_MIM`.
A native static build runs a dedicated `mim_aux` executable that links the build-only isel plugins without the backends they generate rules for; a cross build uses `MIM_NATIVE_MIM`.

### Example

\include "backend.mim"

`-p x86` yields (directives elided)

\include "backend-x86.s"

and `-p arm`

\include "backend-arm.s"

Right before emission, the x86 World reads (the function from `-o -`):

\include "backend-x86.mim"

Every instruction sits on the `mem.M` chain via `mach.sched`, and `mach.flagged` marks those that clobber the flags.
Every use of a value states its register with `mach.in`, as an index into the backend's registers: `0I4` is `rax` and `6I4` is `rsi`.
The entry parameter `a` arrives in `rdi` but lives in `rax`, so the emitter copies it there; the return is the copy `rax → rax`, which vanishes.

## Code Organization {#backend_code}

| Where                                                                                             | What                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| ------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `include/mim/target.h`                                                                            | `mim::Target`: the name and pointer size of the loaded backend, which is all that libmim (`Driver::target`, `core.trait`) needs.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `src/mim/plug/mach/`, `include/mim/plug/mach/`                                                    | Everything target-independent: the axioms (e.g. `mach.Flags`, `mach.Pred`, `mach.Spill`, `mach.in`, `mach.sched`, `mach.flagged`, `mach.code`, `mach.cont`, `mach.slot`, `mach.load`/`store`, `mach.spill`/`reload`); the phases of the [pipeline](#backend_pipeline) other than isel and emission, plus `mach::Spilling` and `mach::Constrain` as single steps of `mach::RegAlloc` and `mach::Live`; the selector `mach::ISel`; `mach::CFG` and `mach::Liveness`; the bases `mach::Emitter` and `mach::AsmEmit`; and `mach::Target`, the register classes, the register file and ABI per class, and fixed-register constraints. |
| `src/mim/plug/x86/`, `src/mim/plug/arm/`                                                          | Registers, instructions, and condition codes as axioms; the target description (`target.h`: memory instructions, register file, ABI, constraints); the phases `<backend>.isel` and `<backend>.emit`.                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `src/mim/plug/x86_isel/`, `src/mim/plug/arm_isel/`                                                | The instruction-selection rules and the [machine facts](#backend_facts) in Mim, and the phase `<backend>_isel.gen`, which compiles the rules to C++ code and tables (`build/include/mim/plug/<backend>/isel_rules.h`) and writes the facts as tables (`insn_table.h`).                                                                                                                                                                                                                                                                                                                                                           |
| `src/mim/plug/mach_isel/`, `include/mim/plug/mach_isel/`                                          | What the rules of both backends share: guards, operand markers, rule types, and rule families in Mim, and the generator `mach_isel::Gen` behind `<backend>_isel.gen`.                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| `include/mim/plug/x86_isel/catalog.h`, `include/mim/plug/arm_isel/catalog.h`, `scripts/td2cpp.py` | The [LLVM catalogs](#backend_catalog) of x86 and AArch64 opcodes with their costs per µarch, and the script that generates them.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `src/pbqp/`                                                                                       | The PBQP solver with the RM and RN heuristics and a `rn_priority` hook.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |

A backend plugin is thin: it registers its `Target` via `Plugin::target` and supplies its instructions, its rules, and the textual form of its instructions; the rest is shared.
Plugins never link each other, so what a backend derives from or instantiates is header-only, as with `ll::Emitter`: `mach::Emitter` reaches its control flow and `mach::hook_isel` the selector in `libmim_mach` via `GET_FUN_PTR`.

## Pipeline {#backend_pipeline}

The backend phases run at the end of the default pipeline, after the usual optimizations and, if the plugin `clos` is loaded, closure conversion:

| Phase                   | Kind      | Purpose                                                                                                                                                                                                                                                                                                                       |
| ----------------------- | --------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ll.drop_hints`         | rewrite   | Removes the loop hints `ll.vec`/`ll.novec`.                                                                                                                                                                                                                                                                                   |
| `mach.libcall`          | rewrite   | Turns operations without an instruction into calls of C functions (`math.exp` into `expf`, `mem.malloc` into `malloc`), and a `vec.pmzip` into a masked move, a gather or scatter, or its lanes.                                                                                                                              |
| `mem.add_mem`           | rewrite   | Gives every continuation a `mem.M`, so every block can carry the schedule.                                                                                                                                                                                                                                                    |
| `core.legalize_dyn_idx` | rewrite   | Turns each `Idx n` with a dynamic `n` into `I64`.                                                                                                                                                                                                                                                                             |
| `mach.legalize`         | rewrite   | Turns every `Nat` value, pointer, and function that is a value into `I64`, every `mem.lea` into a `core.wrap.add` of its byte offset, `mem.load`/`store` into `mach.load`/`store`, and every literal-sized `mem.mslot` into `mach.slot`, and splits vectors into those that the target has, so isel only sees register types. |
| `mach.abi`              | rewrite   | Lowers the structs and arrays that a C function takes or returns by value to the registers and stack slots of the C ABI.                                                                                                                                                                                                      |
| `mach.rescale`          | rewrite   | Replaces a loop parameter that is a scaled and shifted copy of another one by an address computation, which saves a register.                                                                                                                                                                                                 |
| `mach.reify`            | rewrite   | Turns a function whose return continuation outlives it into one that never returns and takes the continuation by its address.                                                                                                                                                                                                 |
| `mach.lift`             | rewrite   | Closes each called function over the values of enclosing functions, which become parameters.                                                                                                                                                                                                                                  |
| `mach.heap`             | rewrite   | Puts the record of a continuation that may outlive its frame on the heap and closes the continuation.                                                                                                                                                                                                                         |
| `mach.short_circuit`    | rewrite   | Turns a branch on `core.bit2.or`/`and` into one branch per operand, so each comparison's flags feed a branch directly.                                                                                                                                                                                                        |
| `<backend>.isel`        | `RWPhase` | Covers `core`/`mach`/`math`/`vec` operations with machine instructions by PBQP.                                                                                                                                                                                                                                               |
| `mach.schedule`         | rewrite   | Places every instruction and threads it onto its block's `mem.M` chain.                                                                                                                                                                                                                                                       |
| `mach.close`            | rewrite   | Closes every join over the values it uses, so liveness is local to a tree of nested blocks.                                                                                                                                                                                                                                   |
| `mach.regalloc`         | rewrite   | Per function, callees first: spills, splits live ranges, and assigns registers by PBQP.                                                                                                                                                                                                                                       |
| `mach.peephole`         | rewrite   | Rewrites short instruction sequences where the target allows it, e.g. drops a `cmp` whose flags an earlier instruction already left (x86 only so far).                                                                                                                                                                        |
| `<backend>.emit`        | output    | Writes the assembly.                                                                                                                                                                                                                                                                                                          |

The general optimizations run once more after `mach.abi`, since address arithmetic is explicit from there on.
The phases up to isel lower the types of values and functions; the later ones leave the types of values alone.
From register allocation on, a phase builds a new version of each function (see [Closed Blocks and Functions](#backend_funs)) and then rebuilds the whole World with it.

## Instructions as Axioms {#backend_insns}

A machine instruction is an axiom typed over plain integers and floats, e.g.

```mim
axm (add, sub): {s: Nat} → «2; Idx s» → Idx (gpr s); // in x86.mim
```

- Registers and the schedule are no concern of an instruction's type.
- The operand sizes an instruction supports are a `refly.check` in its codomain (`gpr`, `gpr16`, `logic`, `mach.fpe`), so a literal size folds the check away and an unsupported one is a type error.
- Condition codes are families in hardware encoding order (`x86.cc.l`, `arm.csel.ne`), so a condition is a subtag, not an operand.
  `x86.cc.l: mach.Flags → Bool` is `jl` as the condition of a branch, where it stays unscheduled and is no instruction, and `setl` everywhere else.
- A literal operand stays a literal.
  On x86 it is an immediate if it fits and otherwise goes through `x86.mov`, a choice isel makes per use; on AArch64 it goes through `arm.mov`, a `movz` or `movn` and `movk`s, where no immediate takes it.
- Addresses are operands of type `mach.Addr i`, built by `mach.addr (disp, base)` and `mach.index a (index, scale)`, as in LLVM's `AddrMode`; which forms a backend encodes is up to its rules.
  Whether an address has an index is part of its type (`Base = Addr ff`, `Index = Addr tt`), so "at most one index register" is a typing fact.
  On x86 an address is a non-terminal that isel covers independently of its consumer; AArch64 matches the address within each load or store rule, since what it encodes depends on the access size.
  An address is no value: it is not scheduled and occupies no register of its own; `x86.lea` turns it into one.
- An instruction with several results is tuple-valued: `x86.div` yields quotient and remainder as a pair, so a division and a remainder of the same operands share one instruction.

## Instruction Tables {#backend_tables}

Three sources describe the instructions, and the build joins them into two C++ headers that the backend compiles in:

@dot
digraph tables {
rankdir=LR;
node [shape=box, fontname="Helvetica", fontsize=10, style=filled, fillcolor="#dbeafe"];
edge [color="#555555", fontname="Helvetica", fontsize=9];

    td [label="X86.td\n(LLVM sources)", fillcolor="white"];
    td2cpp [label="scripts/td2cpp.py", fillcolor="#e5e7eb"];
    catalog [label="include/mim/plug/x86_isel/catalog.h\n(checked in: admitted opcodes\n+ llvm-mca costs)"];
    axioms [label="src/mim/plug/x86/x86.mim\n(axioms)"];
    rules [label="src/mim/plug/x86_isel/x86_isel.mim\n(rules + facts + opcodes)"];
    gen [label="x86_isel.gen (mach_isel::Gen)\nchecks, derives", fillcolor="#e5e7eb", URL="\ref mim::plug::mach_isel::Gen"];
    isel [label="build/include/mim/plug/x86/isel_rules.h\n(matchers, builders, rule tables)", fillcolor="white"];
    insn [label="build/include/mim/plug/x86/insn_table.h\n(facts, opcodes)", fillcolor="white"];

    td -> td2cpp -> catalog;
    catalog -> gen [label="looked up by name"];
    axioms -> gen;
    rules -> gen;
    gen -> isel;
    gen -> insn;
}
@enddot

- `x86.mim` declares the instructions as typed axioms (see [Instructions as Axioms](#backend_insns)).
- `x86_isel.mim` says how to select them (rules) and what the backend must know about them (facts), including the LLVM opcode that each one prints as.
- `catalog.h` says what LLVM knows about each opcode: operands, ties, implicit registers, asm template, encoding size, and costs.
- `x86_isel.gen` reads both, checks them against each other, and writes `isel_rules.h`, the compiled rules for `x86.isel`, and `insn_table.h`, the facts for legalization, the register allocator, and `x86.emit`.

`arm`/`arm_isel`/`AArch64.td` work the same way.

### The Isel Plugin {#backend_isel_plugin}

`x86_isel.mim` and `arm_isel.mim` are plugins of their own that only the build loads; the compiler never does, so they can import `x86` without loading its library, which is built from their output.
Both build on a third such plugin, `mach_isel.mim`: guards and operand markers (the module `mark`), rule types and families over the operations of `math`, `core`, and `vec` (`farith`, `vfarith`, `viarith`, …), and the operations whose patterns also match with their two operands swapped (`commutes`), so no rule needs a swapped twin.
They are declared `BOOTSTRAP`, so they are documented but neither installed nor linked into a static `mim`.
Each isel plugin is organized in the same sections:

| Section            | Contents                                                                                                                                                                                                                                                                                                                |
| ------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Dependencies       | `plugin core; plugin math; plugin mach; plugin mach_isel; import mem; import vec; import x86;` etc.: everything a rule's pattern or replacement mentions.                                                                                                                                                               |
| Guards and Markers | What `mach_isel.mark` means on this machine. A rule's `when` may use `lit` (any literal) and `imm` (one that fits an immediate); `mach.has_vec` (the width of the target's vectors), `mach.contracts` and `mach.nnan` (the mode of a `math` operation), and a backend atom such as `arm.disp` are checked at isel time. |
|                    | A marker turns a hole into a non-register want: `addr` (an address operand), `reg_imm`/`reg_sh`/`reg_mask` (a register, or an immediate if the literal fits), `log2` (a power of two as its shift count), `scaled` (an index with its scale), `zx` (a register that holds the value zero-extended).                     |
| Machine Facts      | The module `facts`, see [below](#backend_facts).                                                                                                                                                                                                                                                                        |
| Rules              | The `rule` families and the `anx let` tuples that instantiate them, e.g. `alu x86.gpr (core.wrap.add, x86.add)`; every annex of the plugin that is or contains a Rule is collected.                                                                                                                                     |
| Instances          | `formats`: the values of a family's implicit `{pe: «2; Nat»}` that `gen` tries, as `mach_isel.sizes` has those of `{s: Nat}`; the `refly.check`s in the instructions' types and the rule's guard keep the valid ones.                                                                                                   |
| Phases             | `gen`, which the build runs as `_compile` of a stub that loads the plugin, with `-X x86_isel:o=<isel_rules.h> -X x86_isel:facts=<insn_table.h>` (`mim_isel_rules` in `src/mim/plug/CMakeLists.txt`).                                                                                                                    |

### Machine Facts {#backend_facts}

What the backend needs to know about an instruction beyond its type sits in the module `facts` of the isel plugin:

```mim
pub mod facts
    anx let tied        = ((x86.fsel.o, 1), (x86.rsub, 1), (x86.kfload, 3), …);
    anx let commutes    = ();
    anx let noncommutes = (x86.fmin, x86.fmax);
    anx let keeps_flags = (mach.code, mach.cont, mach.spill, mach.reload, mach.slot, …);
    anx let operands    = ((x86.div, 0, x86.reg.rax), (x86.shl, 1, x86.reg.rcx), …);
    anx let results     = ((x86.div, 0, x86.reg.rax), (x86.div, 1, x86.reg.rdx), …);
    anx let clobbers    = ((x86.div, x86.reg.rdx), …);
    anx let opcodes     = ((x86.add, "rr", ("ADD32rr", "ADD32rr", "ADD32rr", "ADD64rr")), …);
    …
end
```

| Table         | Entries                 | Meaning                                                                                                                                             | Read by                                                          |
| ------------- | ----------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------- |
| `tied`        | `(insn, i)`             | Two-address: the result takes the register of operand `i`.                                                                                          | isel (the copy a live tied operand costs), constraints, coloring |
| `commutes`    | `insn`                  | A tied instruction computes the same with its operands swapped, so the other operand may be overwritten instead.                                    | constraints (`Target::untie`)                                    |
| `noncommutes` | `insn`                  | It does not commute, although LLVM marks its opcode so: `minss` returns its second operand on a NaN or a tie.                                       | constraints                                                      |
| `keeps_flags` | `insn`                  | It leaves the flags alone; every other instruction clobbers them, see [Flags](#backend_flags).                                                      | scheduling, spilling, emission                                   |
| `operands`    | `(insn, i, r)`          | Operand `i` must be in register `r`.                                                                                                                | constraints, coloring                                            |
| `results`     | `(insn, j, r)`          | Result `j` lands in register `r`.                                                                                                                   | constraints, coloring                                            |
| `clobbers`    | `(insn, r)`             | It writes `r` while its operands still occupy theirs.                                                                                               | coloring                                                         |
| `opcodes`     | `(insn, form, ops)`     | The LLVM opcodes that `emit` prints for `insn` in the form `form`.                                                                                  | isel (costs), emission                                           |
| `vopcodes`    | `(insn, form, pe, ops)` | The same for an instruction generic in the lane count, on lanes of the format `pe`; `ops` has an entry for one lane and for 128, 256, and 512 bits. | isel (costs), emission                                           |
| `copies`      | `(gpr, vec, mask)`      | The opcodes that copy a register of each class.                                                                                                     | isel (costs), emission                                           |
| `sized_by_op` | `insn`                  | Its opcode takes the width of operand 0 rather than that of its result.                                                                             | isel (costs), emission                                           |

The tables after these are about the backend as a whole, with one entry per register class `Gpr`, `Vec`, `Mask`, and `Flags` where they name registers: `num_regs`, `reserved`, `callee_saved`, `saved_bits`, `arg_regs`, `ret_regs`, `c_ret_regs`, and `scratch` give the register file and the C ABI; `vec_bits` the widest vector and `gathers` the use of gather and scatter instructions per µarch; `scales` and `traps_div` what one instruction does; `big_by_reference` and `sret_reg` how the C ABI passes a large aggregate; `untie` the twins of a two-address instruction that `mach.constrain` and spilling may take (`mach.untie`); `shares_flags` the flag setters that `mach.peephole` may drop (`mach.share`); and `imm_ops` the operands that take a marker such as `reg_imm` wherever a rule leaves them bare, beyond those that `gen` derives from the forms `rr` and `ri` (`mr` and `mi`) of one opcode, whose immediate kind picks the marker by `imm_kinds`.
`x86_isel.mim` documents each.

- An entry names an axiom, so a typo is an error; a member of a family (`x86.cc.o`) stands for the whole family.
  `gen` checks every entry against its axiom's type, e.g. that an operand index is below its arity.
- `ops` in `opcodes` has one entry per register width of 8, 16, 32, and 64 bits: `""` where the instruction has no such width, and `+` joins a sequence (`x86.rsub` ↦ `NEG64r+ADD64rr`, `x86.idiv` ↦ `CQO+IDIV64r`).
  Widening is a fact, too: x86 has no 8-bit `imul`, and an 8-bit `add` is `ADD32rr`, since the upper bits of a narrow value are undefined anyway.
- A form names the kinds of the operands, register `r`, memory `m`, immediate `i`, destination first: x86 has `rr`, `ri`, `rm`, `mr`, `mi`; a conversion indexes `ops` by its source width and appends its destination width (`rr32`); `ri64` is a `mov` of an immediate beyond 32 bits.
  AArch64 adds `u` (`ldur`/`stur`) and `x` (register index) to a memory form, `bf<w>` for a bitfield move, and `rn`/`rl`/`rk` for `movn`, a logical immediate, and `movz`+`movk`.
- `gen` derives `tied`, `commutes`, and `keeps_flags` for an instruction with `opcodes` from its catalog rows: the tie of a single opcode in a form `rr`/`ri`/`rm` (counting past `mach.Flags` operands, which LLVM keeps implicit, and not for a memory instruction, whose operands LLVM orders otherwise), `commutes` if the instruction is binary and tied and its `rr` opcodes commute, and `keeps_flags` if no opcode in any of its rows defines `EFLAGS`/`NZCV`.
  So the tables list only what no opcode tells: sequences (`x86.fsel`, `x86.rsub`), instructions without opcodes (`mach.spill`, `arm.trunc`), the ties of memory instructions (`x86.kfload`), and the fixed registers.
  Which register holds which operand or result is no fact of an LLVM opcode (`DIV64r` defines `RAX` and `RDX` but not which is the quotient, and the `rdx` clobber comes from the `cqo` in front of it), so `operands`, `results`, and `clobbers` stay explicit.
- `gen` checks every opcode against the catalog, and a single one also against the facts: the flags it defines, the input it ties, whether it commutes, its implicit registers (`CL` for `x86.shl`'s operand 1), whether a form's immediate and memory operands exist, the memory width, and that no register is narrower than the width.
  A sequence is only checked for existence.

### The LLVM Catalog {#backend_catalog}

`include/mim/plug/x86_isel/catalog.h` and `include/mim/plug/arm_isel/catalog.h` list the x86 and AArch64 opcodes as LLVM describes them.
They are checked in and generated by `scripts/td2cpp.py`, so the build needs neither the LLVM sources nor the LLVM tools.
Each holds these arrays in the namespace `mim::plug::<isel>::catalog`.

`opcodes` is a `mach::Opcode` per opcode (`include/mim/plug/mach/catalog.h`) that is no pseudo and whose `Has*` predicates are all admitted, sorted by name:

```cpp
{"ADD64rr"sv, "addq $src2, $src1"sv, "GR64:$dst"sv, "GR64:$src1 GR64:$src2"sv, 0, mach::OpcodeFlags::Commutes, "EFLAGS"sv, ""sv, "NoNDD"sv, ""sv, 3},
{"SHL64rCL"sv, "shlq %cl, $src1"sv, "GR64:$dst"sv, "GR64:$src1"sv, 0, mach::OpcodeFlags::None, "EFLAGS"sv, "CL"sv, "NoNDD"sv, ""sv, 3},
```

| Column         | TableGen source                                                          | Meaning                                                                                                                                            |
| -------------- | ------------------------------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| `name`         | the record                                                               | LLVM's opcode name, the key that `opcodes` in the facts uses.                                                                                      |
| `asm_string`   | `AsmString`                                                              | The GAS template (AT&T on x86) with `$name` placeholders; `emit` fills it via `mach::fill`.                                                        |
| `outs`, `ins`  | `OutOperandList`, `InOperandList`                                        | Space-separated `kind:$name`: the register class (`GR64`, `FR32`, `GPR64sp`) or operand kind (`i64mem`, `i32imm`, `uimm12s8`) and the placeholder. |
| `tied`         | `Constraints`                                                            | The input the first output is tied to (`$src1 = $dst`), or -1.                                                                                     |
| `flags`        | `isCommutable`, `mayLoad`, `mayStore`, `hasSideEffects`, `isCodeGenOnly` | `mach::OpcodeFlags`.                                                                                                                               |
| `defs`, `uses` | `Defs`, `Uses`                                                           | Implicitly written and read registers: `EFLAGS`/`NZCV`, `CL`, `RAX RDX`.                                                                           |
| `predicates`   | `Predicates`                                                             | What else the opcode needs, minus `TruePredicate` (`NoNDD`, `HasCMOV`).                                                                            |
| `assembles_to` | `llvm-mc --show-inst`                                                    | The opcode that the assembler picks for this text if another, as for a `CodeGenOnly` twin; empty otherwise.                                        |
| `size`         | `llvm-mc --show-encoding`                                                | The encoding size in bytes of an instance; 0 if the assembler rejected it.                                                                         |

`costs` holds a row of `mach::Cost` per opcode, in the order of `opcodes`, with one `{latency, µops, reciprocal throughput × 100}` per µarch of `archs`:

```cpp
inline constexpr std::array<std::string_view, 6> archs = {"x86-64-v3"sv, "skylake"sv, "alderlake"sv, "sapphirerapids"sv, "znver4"sv, "znver5"sv};
    {1, 1, 25}, {1, 1, 25}, {1, 1, 20}, {1, 1, 20}, {1, 1, 25}, {1, 1, 25}, // ADD64rr
```

`td2cpp.py` gets them from `llvm-mca --instruction-tables` on one concrete instance of each template (`addq %rdx, %rbx`); `{}` means `llvm-mca` has no model of the opcode on that µarch.

`aliases` (AArch64 only) holds the `mach::Alias`es with which LLVM's printer spells an opcode where some operands are fixed (`InstAlias` with a positive `EmitPriority`):

```cpp
{"MADDXrrr"sv, "mul $dst, $src1, $src2"sv, "GPR64:$dst GPR64:$src1 GPR64:$src2 =31"sv, 1},
```

Per operand of the opcode, `ops` is `kind:$name` for one the alias prints, `=r` for a register with the encoding `r` (`31` is `xzr`), or `#n` for an immediate; `mach::print` takes the alias of the highest priority whose fixed operands match and whose operands of one name are equal, so `arm.emit` prints `mul` for a `madd` with `xzr` and `mov v0.16b, v1.16b` for an `orr` of `v1` with itself, as LLVM does.

`reg_names` holds the distinct `mach::RegNames`, the name that LLVM's printer gives each register of a class by its encoding, and `kinds` classifies each operand kind of `opcodes` and `aliases` as a `mach::Kind`: the index of its names if it names a register, whether it is an immediate or a memory operand, and the bits of its register and of the memory it accesses:

```cpp
{"%rax"sv, "%rcx"sv, "%rdx"sv, "%rbx"sv, "%rsp"sv, "%rbp"sv, "%rsi"sv, "%rdi"sv, "%r8"sv, ...},
{"GR64"sv, 7, false, false, 64, 0},
{"i32mem"sv, 255, false, true, 0, 32},
```

The register bits are those of the class's first value type, and x86's memory operands take theirs from `X86MemOperand`; the rest is the target's: x86's immediates are `OPERAND_IMMEDIATE`, while AArch64's lane indices and shift counts count as immediates too, and the offset of `[xN, #off]` stands for its memory operand (`aarch64_kind`), so `mach` knows no operand kind by name.

A register operand kind is a register class, a `RegisterOperand` that prints its class plainly or, like AArch64's `V128`, by the alternative name `vreg`, or a shifted register such as `arith_shifted_reg64`; `mach::reg_name` looks a name up, so `GPR64` prints encoding 31 as `xzr` and `GPR64sp` as `sp`.
Where two registers of a class share an encoding, the target's `shadowed` drops one: x86's `ah` … `bh`, which a REX prefix turns into `spl` … `dil`, and `rip`.

To regenerate the catalogs, check out the LLVM release that matches the installed `llvm-tblgen`, `llvm-mc`, and `llvm-mca`, and run the script from the repository root:

```sh
git clone --depth 1 --branch llvmorg-<version> https://github.com/llvm/llvm-project.git <llvm-src>
scripts/td2cpp.py --llvm-src <llvm-src> -o include/mim/plug/x86_isel/catalog.h
scripts/td2cpp.py --llvm-src <llvm-src> --target AArch64 -o include/mim/plug/arm_isel/catalog.h
```

- It takes about half a minute and reports how many opcodes it wrote, how many have no asm instance, and how many lack costs per µarch.
- It warns if the version of the LLVM sources differs from that of the tools; the first line of `catalog.h` records both.
- `--llvm-bin <dir>` takes the tools from `<dir>` instead of `PATH`.
- `--arch <cpu>` (repeatable) replaces the default µarchs, those of `-X <backend>:arch=`; each is an `-mcpu` of `llvm-mca`.
- `--feature <Has…>` (repeatable) replaces the admitted feature predicates, which default to the x86-64-v3 level plus AVX-512 (F, DQ, BW, and VL) and to Armv8.2-A without SVE; APX is always left out, and so are the writemasked AVX-512 opcodes other than register and memory forms, gathers, and scatters.
- The output is clang-format clean as written; rerun the script rather than editing the header, and commit the script and the header together.

### Generated C++ {#backend_generated}

`<backend>_isel.gen` writes two headers into `build/include/mim/plug/<backend>/`, which are never checked in:

| Header         | Names                                                      | Contents                                                                                                                                                         |
| -------------- | ---------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `insn_table.h` | `facts`                                                    | A `mach::Facts` per instruction with any: `tied`, `commutes`, `keeps_flags`, keyed by the base of its axiom.                                                     |
|                | `fixed`                                                    | A `mach::Fixed` per entry of `operands`, `results`, and `clobbers`, with the register's hardware encoding.                                                       |
|                | `catalog`, `costs`, `archs`, `aliases`                     | The rows of the catalog that `opcodes` names, so the backend's library never compiles the whole catalog.                                                         |
|                | `opcodes`                                                  | A `mach::Opcodes` per entry of `opcodes` and `vopcodes`: base, form, and the opcode per width.                                                                   |
|                | `vops`                                                     | The vector operations that the rules cover, with their lanes and the vector width they need, by which `mach.legalize` decides what to unroll.                    |
|                | `reg_file`, `caps`, `vec_bits`, `untie`, `shares`, …       | The facts about the backend as a whole.                                                                                                                          |
| `isel_rules.h` | `match_<n>`, `build_<n>`, `check_<n>`                      | The rules as code: a function per distinct pattern, per distinct replacement, and per guard that isel has to evaluate, see [Compiled Rules](#backend_rules_cpp). |
|                | `matchers`, `rewrites`, `roots`, `conversions`, `wants`, … | The tables that index these functions: a row per rule with its name, root axiom, non-terminal, and wants.                                                        |
|                | `costs`, `conversion_costs`                                | A cost per rule and µarch, from `opcodes` and the catalog's `costs`.                                                                                             |

`mach::Target` reads `facts` and `fixed` for both backends (`Target::tables`, `Target::constraint`, and `untie`), and the tables about the backend as a whole for its register file, ABI, and capabilities; `x86.emit` looks up the opcode of an instruction by its form and width (`mach::Emitter::opcodes`) and prints the catalog row's template.
So the opcode in `opcodes` is both what isel pays for and what `emit` prints.

## Instruction Selection {#backend_isel}

Instruction selection follows Buchwald & Zwinkau, _Instruction Selection by Graph Transformation_ (CASES 2010): the program graph is covered by matches of rewrite rules, and the choice of cover is a PBQP.
MimIR generalizes the holes of a pattern from "a value in a register" to typed terms, which factors the grammar (Ebner et al., LCTES 2008).

### Rules

A rule rewrites a `core`/`mach`/`math` pattern into machine instructions:

```mim
rule load  {s: Nat} (m: mem.M 0, p: I64): mach.load (Idx s) (m, p) => let (mm, v) = x86.load s (m, addr p); (mm, zx v);
rule icmp  (p: …, c: mach.Flags → Bool) (s: Nat, a b: Idx s): p (a, b) => c (x86.cmp (a, b));
rule rm    … (k: Nat, a: Idx s, m: mem.M 0, p: I64):
    let (mm, v) = mach.load (Idx s) (m, p); (mm, op k (a, v)) when x86.is_gpr s => x86.rm insn (m, a, addr p);
rule lea   (i: Bool) (a: mach.Addr i): a => x86.lea a;
```

- The meta variables are the holes.
  Each hole has a _want_, derived from its type and markers: a register (`Reg`, `FReg`), a register whose upper bits are zero (`Zx`), an address (`Base`, `Index`, `Addr`), a scaled index, an immediate (`reg_imm`, `reg_sh`, and `reg_mask` let a literal that fits become `Imm`, `Sh`, or `Mask`, and the table `facts.imm_ops` puts an operand that a rule leaves bare under them, as `b` of `x86.cmp` above; `log2` takes a power of two as its logarithm), or a literal (`lit`).
  The type of the replacement, with its marker `zx` if any, is the rule's _non-terminal_: `load` above yields a `Zx`, so zero-extending a loaded value takes no instruction.
- A pattern may cover several nodes: `rm` folds a load into an arithmetic instruction (`addq (%rdi), %rax`), and `mr` folds a load-operate-store into one instruction.
  A covered memory operation must be _sole_, i.e., have no user outside the match, and have nothing in between.
  A pure inner node with other users is looked through: the match takes its operands and leaves the node itself to its own selection, so a shared address computation folds into each access.
- A rule whose pattern is a single hole is a _conversion_ between non-terminals: `lea` makes a register of an address, `base` an address of a register, `mov` a register of a literal.
  Isel chains them at compile time and prices each hole by the cheapest chain.
- Families are instantiated at every operand size (`mach_isel.sizes`) or float format (`x86_isel.formats`) that the `refly.check`s of the instructions admit; a `when` guard decides what the types cannot, such as whether a conversion narrows or widens.
  A guard atom that only isel can decide, such as `arm.disp` or `mach.has_vec`, makes its meta variables literals and becomes a function of its own: isel builds the atom on the literals it matched and keeps the match only if the normalizer yields `tt`.
- A rule costs the summed cost of the instructions of its replacement: each one's latency plus one, so of two equally fast covers the shorter one wins.
  The latency is that of the opcodes that `opcodes` names, from the [catalog](#backend_catalog), so a rule has a cost per µarch, which `-X <backend>:arch=` picks.
  `mach_isel::Gen::cost_by_form` takes the form that the emitter would print and the cheaper of `rr` and `ri` for an operand that may become an immediate; a backend's `Gen::cost` only prices what depends on more than the operands and the result.

### Compiled Rules {#backend_rules_cpp}

At build time, `<backend>_isel.gen` (`mach_isel::Gen`) instantiates the rules and compiles them to C++, so isel neither loads the isel plugin nor interprets a pattern.
Most of `isel_rules.h` is code:

- A _matcher_ per distinct pattern tests the structure of a term and binds the meta variables; `swap` says which commuting operations to match with their operands swapped.
- A _builder_ per distinct replacement constructs it from the rewritten and converted operands.
- A _check_ per rule with a guard that only isel can decide evaluates that guard.

For `core.wrap.add ↦ x86.add` on `I64`, they are (with symbolic constants and most type tests elided)

```cpp
inline bool match_345(const Def* def, u32 swap, const Def** m, const Def** r) {
    …
    m[0] = d2->arg();                       // the mode
    …
    auto d4 = d0->arg();
    if (Lit::isa(d4->arity()) != 2) return false;
    m[1] = d4->proj(2, swap >> 0 & 1);      // a
    …
    m[2] = d4->proj(2, ~swap >> 0 & 1);     // b
    …
    return true;
}

inline const Def* build_8844(World& w, const Def* const* h) {
    auto b0 = w.annex(/* x86.add */);
    auto b1 = w.tuple({h[1], h[2]});
    auto b2 = w.implicit_app(b0, b1);
    return b2;
}
```

What remains data is what isel iterates over (`include/mim/plug/mach/rule_table.h`): a `Rewrite` per rule points to its matcher, builder, and check, and holds its non-terminal, its wants, and which operands a two-address instruction overwrites; `roots` finds the rules by the axiom at the root of their pattern; a `Conversion` per conversion rule only needs a builder; and `costs` has a row per rule with its cost on each µarch.
Hence `mach::ISel` itself knows no rule: it is one algorithm over these tables, shared by both backends.

`gen` also checks the rule set for solvability and fails the build naming the offending rule:

- _Atomic completeness_: every operation has a rule without inner nodes whose holes every non-terminal converts into, which is always a valid fallback cover.
- _Total conversions_: every non-terminal converts to a register, and every hole type is reachable.

### The PBQP

`mach::ISel` builds one PBQP for the whole World:

- Every operation with a matching rule is a node; Vars and literals are not.
- A node's alternatives are one _root_ alternative per rule rooted at it and one _inner_ alternative per class of matches that cover it as an inner node; a node that matches look through may also be _dead_ if every user does so.
  A rule's cost sits on its root alternative.
- An edge from a user to an operand prices the conversion from the operand's chosen non-terminal to the user's want, ∞ if there is none; an inner alternative must agree with the match that covers it.
- Conversions live on edges, so each user converts for itself: one shared address can fold into a load and be materialized by `lea` for a call.
- A two-address instruction (x86) charges a copy for each overwritten operand that something else uses, so the solver prefers a `lea` where an `add` would need a copy.

After solving, the rewrite builds each root alternative's replacement with its holes substituted by the rewritten and converted operands; any `core`/`mem`/`math`/`vec` operation or `mach.load`/`store` left over is an error naming the axiom.

## Scheduling {#backend_sched}

There is no list of instructions per block.
Instead, the schedule is the `mem.M` chain: after `mach.schedule`, every instruction of a block sits on that block's chain, memory instructions directly and pure ones via

```mim
axm sched: {D C: *} → (D → C) → mem.M 0 → D → [mem.M 0, C]; // in mach.mim
```

e.g. `let (m, x) = mach.sched x86.add m (a, b)`.

- Each instruction is placed once, as late as possible but out of loops, and the chain follows a topological order.
- The chain token makes each placement a distinct Def, so copies, spills, reloads, and rematerializations at different program points never merge under hash-consing.
- A closed instruction (only literal operands) is rematerialized right before each use instead of being placed once, unless a use a few instructions earlier left a copy.
  A float or vector literal from the constant pool is loaded once for all its uses if one is in a loop or there are several.
- A pure instruction that clobbers the flags is wrapped in `mach.flagged`, which yields its flags as an additional result.
- A flag setter (`x86.cmp`, `x86.test`, `arm.cmp`, `arm.fcmp`) is placed once per block that reads its flags, right before the first reader; see [Flags](#backend_flags).
- A condition used as a value (`setcc`, `cset`) is rematerialized right before each use like a closed instruction.
- Every block and function takes an `M`, and every jump and call passes the current one; a continuation without one is an error.

## Closed Blocks and Functions {#backend_funs}

### Closed Blocks

`mach.close` turns the scheduled program into a form in the spirit of Appel's _Compiling with Continuations_, where no analysis needs to propagate values across jumps:

- A _join_, a block that several jumps reach or a loop header, takes every value it uses but does not define as a parameter, and every jump to it passes them.
- Every other block (a branch target, a return continuation, a split-off segment) has a single predecessor and stays nested in it, so its live-in values come from the end of that one block.
- A return continuation with live-ins forwards its parameters and live-ins to a closed block, so a value's life, and with it the restriction to registers that survive the call, ends at the call.
- A closed block takes no parameter that nothing reads, so a value that is ignored needs no register.
- A join's tuple parameters are split into values, and its parameters are sorted by register class, the `mem.M` first.

`mach.close` is the one place that computes liveness to a fixed point; afterwards, liveness is one backward sweep over each tree of nested blocks.

### Functions

The backend phases work per _function_: a closed `Cn` with a body, with or without a return continuation.

- A block that can still return refers to its function's return continuation, so it stays nested in its function; only a block that never returns, e.g. one that ends in `exit`, may be closed.
- A closed block that a branch targets or a call returns to still belongs to the function that jumps to it; any other closed `Cn` is a function of its own, like a `[[noreturn]]` function in C.
- If a branch targets or a call returns to a bodyless `Cn`, an external, the function itself, or an address, a block that jumps to it comes in between.
- `mach::FunPhase` visits the functions bottom-up, each before the functions that call or jump to it, in reverse [`Nest::pre_order`](@ref mim::Nest::pre_order); `mach::AsmEmit` emits them in the same order.
  Each visit builds a new version of the function in the old World, and the rewrite into the new World puts it in place of the function everywhere.
- A jump to another function, to a bodyless `Cn`, or back to the function itself passes its arguments like a call, drops the frame, and jumps to the symbol.
  So does a call that passes the function's own return continuation on, so a loop through functions that return does not grow the stack, either.
  If the address of a `mach.slot` escapes, the callee may still access the frame, so the jump becomes a call.
  A function that never returns and that is only ever jumped to pops its own arguments off the stack, so a loop through such functions does not grow it.
- A function that is a value is the address of its code, an `I64` like a pointer: `mach.code f` takes the address of `f`, and `mach.view (Cn T) p` as a callee goes to the address `p`.
  As nothing knows who calls such a function, it has the C ABI, so function pointers work between C and Mim in both directions.
  It must be closed; the plugin `clos` converts one that is not into a closure.
- A continuation that never returns is, as a value, the address of a record that starts with the address of its code.
  A jump to it loads the code and passes the address of the record as the first argument, so C takes it as a `void (**k)(void*, T…)` and jumps to it by `(*k)(k, x…)`.
  It need not be closed: `mach.cont` puts the record and the values that the continuation uses into the frame of its function, and the continuation restores the stack pointer from the address of the record.
  So an exception or an early exit out of a recursion is a load and a jump, however many frames it leaves; only the function with the handler has to save all callee-saved registers.
- If such a value may outlive the frame, e.g. as it is stored, its record lies on the heap instead, and the continuation becomes a closed function that loads what it uses from there; only these continuations are closure-converted.
  A function whose own return continuation outlives it takes that one as an address, too, and never returns (`mach.reify`), so generators, coroutines, and backtracking take neither `setjmp` nor a second stack.
  Such a continuation may run any number of times, so nothing frees its record.
- `mach.lift` passes what a function uses of an enclosing one as additional parameters, so every function is closed.
- A function that is neither external nor recursive, is only ever called or jumped to, and contains no continuation that is a value is _known_: it has no ABI but a convention of its own (`mach::Conv`).
  Its parameters arrive where it computes on them, in caller-saved registers, and a call of it clobbers only the registers it actually writes (interprocedural register allocation).
  Its callers, handled after it, pass its arguments in those registers and keep values across a call of it in any register outside its clobber set.
  If it neither passes its return continuation on nor gets one that a caller passes on, its results also stay where it computed them.
  The emitter reads the parameter registers back from the callee's `mach.in`s, so nothing but the IR crosses from register allocation to emission.

## Register Allocation {#backend_ra}

Allocation is SSA-based: spill until the register pressure fits, then assign registers to the still chordal interference graph, then destroy SSA while emitting.

`mach.regalloc` runs three steps for one function after the other, bottom-up: spilling, constraints, and coloring.
So when it reaches a caller, every known callee is already colored, and both the spiller and the colorer of the caller see the callee's actual clobber set.
The conventions of the known functions are a table within this one phase.
The steps replace and add blocks within the function, and each `mach::Liveness` orders them by the function's late Nest as it is now, `Nest(fun, Nest::Place::Late)`.
`mach.spilling` and `mach.constrain` run a single step on their own, with the ABI at every call, which is useful to inspect a step in a test.

### Control Flow

`mach::CFG` is the only place in the backend that derives control flow: the blocks of one function, what the jump at the end of each does, where control goes to and comes from, and which loops contain it.
The blocks come in pre-order of the function's late Nest as it is now, so a block comes after the block it is nested in; loop depths and loop headers come from that Nest, too.
A closed block that a jump names comes right after the block that jumps, with a Nest of its own.
A continuation that is a value and has its record in the frame is a _landing_ block: any call may end in a jump to it, so it has no predecessors and loads what it uses from its record.

### Liveness

`mach::Liveness` is a side table over the `mach::CFG` of one function: the chain of each block, live-in and live-out sets, and the maximal pressure (MaxLive) per register class.
One backward pass over the blocks is exact.
A value's class comes from its type: `math.F pe`, a vector, and a `mach.Pred` are `Vec`, an AVX-512 mask (`mach.Pred 1 n`) is `Mask`, `mach.Flags` is `Flags`, `mach.Spill T` is a stack slot, and everything else is `Gpr`.
A block parameter is defined at the block's entry and a jump uses its arguments, so parameters are the φs.

### Spilling

The first step of `mach.regalloc` (or `mach.spilling` alone, which assumes the ABI at every call) implements Braun & Hack, _Register Spilling and Live-Range Splitting for SSA-Form Programs_ (CC 2009), once per register class, starting with the flags:

- Next-use distances, summarized per block along the Nest with a large penalty across a loop exit, decide which values to evict.
- A nested block starts with what its one predecessor holds in registers.
  At a join, the parameters that all jumps seen so far pass in registers come first, then those that some do; at a loop header, the values used in the loop.
- Per instruction, missing operands are reloaded and values are evicted until the operands, the results, and the fixed-register copies of the instruction fit into `k`.
- A call keeps only as many values in registers across it as its callee leaves alone: the callee-saved registers for an ABI call, everything outside the clobber set for a call of a function with a convention of its own.
- A spilled block parameter becomes a _memory φ_ of type `mach.Spill T`.
- `mach.spill` and `mach.reload` are pure instructions on the chain; a closed instruction is recomputed instead of reloaded.
- The flags are a class with one register, which the spiller handles first and recomputes instead of reloading; see [Flags](#backend_flags).
- A reload is a new version of the value within its block, and a jump passes the current one, so no SSA reconstruction is needed; only a block that gets a memory φ is rebuilt.

### Constraints

The second step (or `mach.constrain` alone) isolates fixed registers and two-address forms by live-range splits; AArch64 has no fixed registers and only a few two-address forms, such as `fmla` and `bsl`:

- Right before an instruction with a fixed operand (`div`'s dividend in `rax`, a shift count in `cl`) or a tied operand that stays live, the block jumps to a fresh continuation that takes these operands.
- Right after an instruction with fixed results (`div`'s quotient in `rax` and remainder in `rdx`), the live ones go to a fresh continuation.

So a precolored live range ends at once and the interference graph stays chordal.
There is no copy instruction: a live-range split is a jump, and a jump is a parallel copy.

Chordality alone does not guarantee a register, however: a value defined where only `rax` and `rdx` are free could not live across a `div`.
So the jump right before an instruction that restricts the registers of a class, and one before each call that values live across, passes all live values of that class, and each of them may change its register there.

### Coloring

The last step builds one PBQP per function and register class, following Buchwald, Zwinkau, Bersch, _SSA-based Register Allocation with PBQP_ (CC 2011):

- Each value is a node with one option per register; reserved registers (`rsp` and `k0`; `x16`–`x18`, `x29`, `x30`, and `d31`) cost ∞, callee-saved ones a little.
- Interfering values get ∞ on the diagonal, a two-address result and its tied operand ∞ off it.
- A parameter that continues the argument of its first predecessor in the same callee-saved register gets the cost of that register back, so a live range pays it once, however often it is split.
- Fixed operands and results are precolored, clobbers and values live across a call cost ∞ on the affected registers.
- Copies are preferences: a jump argument and its parameter, an entry parameter and its ABI argument register (a known function has none), a call argument and its callee's parameter register, a returned value and the result register.
- A register that makes an instruction longer (`Target::extra_size`) costs one per byte, but at most 7 per value, less than a callee-saved register or a copy: on x86 `r8`–`r15` where nothing else needs a REX prefix, and any register but `rax` for an operation on a 32-bit immediate.
- The solver first merges the two ends of a copy (RM), the most expensive ones first, unless that would leave some value without a register or prevent better copies; so most splits cost nothing.
- The RN heuristic then eliminates nodes in definition order of a dominator-first block order, the reverse of a perfect elimination order of the chordal graph.
  It never fails, as every restriction starts where a value is defined, and RN decides the most restricted of the values defined there first.

The result lives in the graph: every use of a value `v` in register `r` becomes `mach.in r v`.
All uses of one value share one hash-consed `mach.in`, since each value is a distinct Def.
`mach.in` is no instruction and sits on no chain; literals, memory tokens, flags, and spill slots are not wrapped.

A checker then recomputes `Liveness` and verifies the result: every use is wrapped with one agreeing register, simultaneously live values differ, ties and fixed registers hold, nothing live across a call is in a register the callee clobbers, and no instruction is off the chain.
Then a known function gets its convention: its parameter registers and its clobber set, including what the functions it calls clobber.
Any violation is an error naming the values.

## Flags {#backend_flags}

The condition flags (`EFLAGS` on x86, `NZCV` on AArch64) are a value like any other: no phase has an implicit flags register in mind, and every reader of the flags names its setter as an operand.

### In the IR

- `mach.Flags` is a type.
  A flag setter yields it, a flag reader takes it:

  ```mim
  axm (cmp, test): {s: Nat} → «2; Idx s» → mach.Flags;                            // in x86.mim
  axm cc.(o, …, g): mach.Flags → Bool;                                              // setcc, or jcc as a branch condition
  axm cmovcc.(o, …, g): {s: Nat} → [mach.Flags, Idx s, Idx s] → Idx (gpr16 s);
  ```

  AArch64 has `arm.cmp`, `arm.tst`, and `arm.fcmp` as setters and `arm.cc`, `arm.csel`, `arm.cneg`, and `arm.fcsel` as readers.
  x86's `fsel` is a reader, too: it emits a `jcc` around a `movaps`.

- The condition code is a subtag of the reader, so `x86.cc.l (x86.cmp (a, b))` is `a < b`; `x86.cmovcc`'s normalizer fuses `cmovcc.ne (test (c, c), x, y)` of a condition `c = cc.l f` into `cmovcc.l (f, x, y)`.
- An instruction that merely clobbers the flags does not say so in its type; its one fact is `Constraint::clobbers_flags`, the negation of `keeps_flags`, which `gen` derives from the catalog's `Defs` (see [Machine Facts](#backend_facts)).
  From scheduling on, `mach.sched (mach.flagged f) m x` makes the flags of a pure instruction explicit: it yields `f x` and its flags, which are usually dead.
- A setter and reader that always come together are one instruction whose flags never surface: x86's `fcmp` is `ucomiss`+`setcc` and yields a `Bool`.

### Through the Pipeline

- **Legalization**: `mach.short_circuit` turns a branch on `core.bit2.or`/`and` into one branch per operand, so each comparison's flags feed a branch directly instead of going through `setcc`/`or`/`test`.
- **Isel**: a comparison rule yields the reader of a setter, `c (x86.cmp (a, b))`, where `c` is the family member of the predicate.
  A comparison of the operands of a subtraction may read the flags of that subtraction instead: `icmp_sub` yields `c ((mach.flagged x86.sub (a, b))#1_2)`, and `mach.schedule` falls back to a `cmp` where sharing does not work out.
- **Scheduling**: a reader that is the condition of a branch (`Target::is_cond`) is no instruction and stays unscheduled, like `mach.in`; the branch uses the flags directly, and `emit` prints the reader as `jcc`/`b.cc`.
  Every other reader (`setcc`, `cmovcc`, `cset`, `csel`) is scheduled like any instruction.
  A setter is placed once per continuation that reads its flags, right before the first reader, so a flags value never reaches a join, where `mach.close` would make it a parameter that no copy can move.
  The setter of a branch goes last in its block, so `cmp` and `jcc` stay adjacent and the CPU fuses them.
- **Spilling**: the flags are a register class with one register, which the spiller handles first.
  An instruction that clobbers the flags occupies that register, so where the flags are live across it, the spiller must evict them.
  Flags are never stored: a reload recomputes the setter from the current versions of its operands, whose longer lives the general-purpose pass then sees.
  Before evicting, it asks `Target::keep_flags` for an equivalent that leaves the flags alone: on x86, an `add` becomes `add3` and an `inc`/`dec` a `lea`; AArch64 needs none, since its arithmetic leaves the flags alone.
- **Calls**: every call clobbers the flags, a known callee's `mach::Conv` included.
- **Peephole**: after register allocation, `mach.peephole` drops a setter if its readers may read the flags that the instruction right before it left, as LLVM's `X86InstrInfo::optimizeCompareInstr` does.
  The readers then take the flags of that instruction's `mach.flagged`: `subq %rsi, %rax` + `cmpq %rsi, %rdi` lose the `cmpq` if `%rax` held a copy of `%rdi`, and `andq` + `testq` of its result lose the `testq`.
  Which readers may switch is the target's table `facts.shares_flags` (`Target::shares_flags`): after `and`/`or`/`xor` every condition (CF = OF = 0, as after `test`), after `add`/`sub`/`neg`/`inc`/`dec` only those on ZF, SF, and PF, and after `sub (a, b)` every condition of `cmp (a, b)`; an 8- or 16-bit instruction is emitted at 32 bits and never shares.
  The phase compares operands as the values they copy, through the parameters of a block with one predecessor, and keeps the setter if nothing else reads the producer's value, since that value then has no register.
- **Emission**: `mach::Emitter` tracks which setter the flags currently hold, keeps them into a block only if they are live into it, and rejects a reader whose flags something clobbered in between.
  It also lets x86 zero a register by `xorl` only where no flags are live and by `movl $0` otherwise.

### Not Yet

- `Target::shares_flags` on AArch64, with `subs`/`adds`/`ands`.
- Sharing across blocks or with a value only the setter reads: `x = a - b` used only in `x < 0` is `cmp a, b` and needs no `sub` at all.
- A target without flags, which would branch on a condition over registers (`blt (a, b)`) that `Target::is_cond` admits.

## Emission {#backend_emit}

`mach::Emitter` handles everything that is not an instruction, and `x86.emit`/`arm.emit` print the instructions:

- **Blocks** are laid out by chasing each block's last jump, so a block falls through to its successor where possible (`mach::layout`).
  A loop whose header tests for the exit is rotated, so that the test sits at its bottom.
- **Jumps, calls, returns, and the entry are parallel copies**, which is where SSA destruction happens: spill slots first, then register moves in dependency order, breaking cycles through a scratch register (AArch64) or a free one, else with `xchg` (x86), then immediates.
  A call copies its arguments into the ABI registers or a known callee's parameter registers, and its return continuation's parameter out of the result register.
- **The frame** holds the callee-saved registers in use, the spill slots, and the `mach.slot` areas, keeping the stack 16-byte aligned at calls.
  Spilled values that do not interfere share slots, and a vector of 16, 32, or 64 bytes gets a slot aligned to its size.
  x86 addresses the frame from `rsp` without a frame pointer, keeps a leaf's slots in the red zone, and realigns `rsp` with `andq` for a wider slot.
  AArch64 builds the frame record of `x29` and `x30` only in a function that calls.
- **Flags** are emitted where scheduling and spilling placed the comparison; see [Flags](#backend_flags).
- **Float literals** come from a `.rodata` constant pool (x86) or an `fmov` immediate or a general-purpose register (AArch64); vector literals come from the pool on both, except for idioms such as all zeros.

## x86-64 and AArch64 Compared {#backend_compare}

|                 | `x86`                                                                                                                    | `arm`                                                                                     |
| --------------- | ------------------------------------------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------- |
| ABI             | System V                                                                                                                 | AAPCS64; Mach-O syntax on Apple hosts, but not yet Apple's deviations from AAPCS64        |
| Assembly        | GAS, AT&T syntax                                                                                                         | GAS                                                                                       |
| Registers       | 15 general-purpose (`rsp` reserved), 16 vector and 7 mask registers (`k0` reserved), the latter two all caller-saved     | 26 general-purpose (`x16`–`x18`, `x29`, `x30` reserved), 31 vector (`d31` reserved)       |
| Vectors         | 128 and 256 bits, and 512 bits with masks on µarchs with AVX-512; VEX or EVEX encoded unless `-X x86:vec=128`            | 128 bits (NEON)                                                                           |
| Operand form    | two-address, so the constraint step ties results; three-address where VEX-encoded                                        | three-address but for a few, e.g. `fmla` and `bsl`                                        |
| Immediates      | chosen by isel per use (`Imm`, `x86.mov`)                                                                                | chosen by isel per use (`Imm`, `arm.mov` as `movz`/`movn`/`movk`)                         |
| Address modes   | `Base`/`Index` non-terminals, folded loads (`rm`, `mr`)                                                                  | `[x]`, `[x, #c]`, `[x, i]`, and `[x, i, lsl #s]`, matched within each load and store rule |
| Fixed registers | `div`/`idiv` and widening `mul`/`imul` (`rax`, `rdx`), shift counts (`cl`), masks of gathers and scatters (`xmm1`, `k1`) | none                                                                                      |
| Conditions      | `cmp`/`test` + `setcc`/`jcc`/`cmovcc`                                                                                    | `cmp`/`tst`/`fcmp` + `cset`/`b.cc`/`csel`/`cneg`/`fcsel`                                  |

Both support integers up to 64 bits, `f32`/`f64` floats, and vectors of them.
For what is not supported yet, see the _Known gaps_ in each backend's `AGENTS.md`.

## Testing and Debugging {#backend_testing}

- `lit/x86/` and `lit/arm/` test each stage, mostly with FileCheck over the assembly; the x86 tests also assemble and run the result on an x86-64 Linux host.
- `lit/mach/` tests what both backends share, such as calls, continuations as values, and the ABI, on the host's native backend.
- Programs elsewhere in `lit/` that run under `-p ll` mostly also run under the host's native backend, via `%if native %{ … -p %native … %}` RUN lines; see `lit/lit.cfg.py`.
- [`scripts/mach_ksweep.sh`](@ref mach_ksweep) reruns that allowlist at small register counts `k`, which exercises spilling, memory φs, and parallel-copy cycles.
- `--param qemu=arm` runs the native legs on `arm` under QEMU on any host; see @ref qemu.
- Each stage dumps and round-trips, so `-o -` shows the IR after the backend: `mach.sched` chains, `mach.spill`/`reload`, and `mach.in` registers.
  To stop after a stage, write a local `_compile` with just the phases you need.
- `-X <backend>:isel-dot=` and `-X <backend>:color-dot=` draw the PBQPs with Graphviz; `mach.live` prints liveness.
  - `--dot-dark` adapts them to a dark backdrop; the [playground](@ref playground) shows them as subtabs of **x86** and **ARM**.
  - `isel-dot` lists the matches of each operation: cost, instructions, rule, the non-terminal it yields, and the operands with what the rule wants of them.
    The chosen match is highlighted, and a frame groups the operations that one match covers.
    An edge leads from an operand to its user, labeled with the instructions that convert it; it is dotted if only other matches take it.
  - `color-dot` draws one graph per function and register class, so use `dot -O` to render them all.
    A value has the color of its register and lists all registers by their cost.
    A thin line is an interference and a thick one a tie; a copy is green if both ends share a register, red if it remains, and solid if they interfere, so nothing could save it.
    If the assignment fails, the edges it violates are labeled as conflicts.
  - `isel-in-dot` and `color-in-dot` draw the program that each of them works on, under the same names.
    `isel-in-dot` is the graph of `--output-dot` right before instruction selection.
    `color-in-dot` draws one graph per function, after spilling: its blocks with their parameters and instructions in execution order.
- `mim-pbqp-test` checks the solver against exhaustive search on small instances.

## References {#backend_refs}

- Buchwald, Zwinkau: _Instruction Selection by Graph Transformation_, CASES 2010.
- Ebner, Brandner, Scholz, Krall, Wiedermann, Kadlec: _Generalized Instruction Selection using SSA-Graphs_, LCTES 2008.
- Braun, Hack: _Register Spilling and Live-Range Splitting for SSA-Form Programs_, CC 2009.
- Buchwald, Zwinkau, Bersch: _SSA-based Register Allocation with PBQP_, CC 2011.
- Braun, Buchwald, Hack, Leißa, Mallon, Zwinkau: _Simple and Efficient Construction of Static Single Assignment Form_, CC 2013.
- Hack: _Register Allocation for Programs in SSA Form_, PhD thesis, 2007.

<div class="section_buttons">

| Previous              |                                     Next |
| :-------------------- | ---------------------------------------: |
| [Phases](@ref phases) | [Contributing \& Debugging](@ref coding) |

</div>
