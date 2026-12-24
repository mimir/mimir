# ll

- Runtime-size packs and extracts with a non-literal arity are a known limitation, not a bug.
- `Idx n` with non-literal `n` is `i64` via the ll-local `idx_bitwidth`, not `Idx::size2bitwidth`, where `trait.size` would fold too early.
- `-X ll:abi` decides both how `ll.abi` passes aggregates and the signature of `_setjmp` (`Emitter::is_windows`): on Windows the latter takes the frame that `longjmp` unwinds to, which `ll` passes as null to disable unwinding.
  Windows' `_setjmp` saves xmm registers with `movdqa`, so the `jmp_buf` `alloca` is 16-byte aligned; at `-O2` clang turns it into a fixed frame slot, where alignment 1 broke.
- `-X ll:abi=native` (the default) is the machine `mim` was built for (`Emitter::native_abi`), and `-X ll:rt=embed` pastes that system's runtime, triple and `jmp_buf` size included; cross-compiling needs `-X ll:abi=` and `-X ll:rt=extern`.
- A crash under `-p opt -p ll` is first a wrong plugin set (the test needs `-p clos` or `-p cps`), not a missing backend case.
- `core.Union` prints as `[size/align x i(8·align)]` from `core.trait`; an aggregate `core.bitcast` goes through an entry-block stack slot.
- `ll` rejects whatever `core::isa_odd_idx_op` still matches after `core.legalize_idx`.
- `Emitter::emit_elementwise` emits an operation for scalars and, zipped, for LLVM vectors alike; `is_elementwise` lists what it covers, and both must agree.
  `math.extrema` uses the `llvm.minnum`, `llvm.minimum`, and `llvm.minimumnum` families for the six subtags.
- `Legalize` runs before the `Emitter`: it unrolls each `vec.pzip`, `vec.pmzip`, and `vec.select` without a vector instruction (a libm call, a `lam`, `core.divnz`, a lane count that is no power of two), divides by 1 in the inactive lanes of a `vec.pmzip` of `core.div`, which LLVM has vector instructions for, guards `core.divnz`, and closes a function that captures only `mem.M`s by a ⊥ memory.
  A gather or scatter of lanes that LLVM vectorizes stays whole and becomes `llvm.masked.gather`/`scatter`, or `llvm.masked.load`/`store` for consecutive pointers; any other `vec.pmzip` with an unknown predicate has become a branch per lane in `ll.branch_lanes`, which runs earlier, as `Legalize` can add no continuation.
  `nvptx` runs both by `ll::legalize` over its host and its device world, the latter without vectors, since `ll.branch_lanes` is not loaded when `opt` would run it (`lit/nvptx/zip_kernel.mim`).
  It refuses to close a function if a memory operation would then depend on nothing but that ⊥, as that operation belongs to the outer function.
  `mem.add_mem` would close them too, but breaks a `Cn` inside a Variant (`lit/tuple/scalarize_variant.mim`).
- `Emitter::is_fun` tells functions from basic blocks: a closed `Cn` without a return continuation is a function that returns `void`, since a C function of that type may return; a call of it ends in `unreachable` if the caller has a return continuation.
  A branch calls each target that is a function in a block of its own (`Emitter::emit_call`).
- `ll.abi` (`phase/abi.cpp`), right before `ll.emit`, gives a C function (an external or bodyless `Cn` with a memory token) that takes or returns an aggregate the signature to which clang coerces it, as `mach.abi` does for the native backends.
  It converts by `core.bitcast`, which `ll` emits through a stack slot in the memory layout, so no memory needs threading; the `Emitter` only prints `ll.Array`, `ll.ByVal`, and `ll.ByRef` (`convert_param`, `isa_sret`).
  A C function used as a value goes through a wrapper of its Mim type.
  An aggregate that contains a pointer stays an LLVM aggregate, since a curried group of tensors is one, whose C side takes the pointers one by one (`lit/tensor/mlp_dynamic.mim`); so does one among several results.
  A pipeline of its own must name `ll.abi`; `nvptx` does not run it.
- `opt` runs one target: `x86`, `arm`, or else `ll`. A program that loads `ll` for `ll.vec`/`ll.novec` hence compiles with `-p x86`, too, but emits no LLVM IR then.
- `Legalize` turns a pack whose body depends on the index into a tuple of its lanes: from `Flags::scalarize_threshold` lanes on it reaches `ll` as a mutable `Pack`, which the `Emitter` takes for a `Lam` (`lit/x86/emit_mask_move_wide.mim`).
