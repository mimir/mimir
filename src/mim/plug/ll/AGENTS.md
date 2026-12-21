# ll

- Runtime-size packs and extracts with a non-literal arity are a known limitation, not a bug.
- `Idx n` with non-literal `n` is `i64` via the ll-local `idx_bitwidth`, not `Idx::size2bitwidth`, where `trait.size` would fold too early.
- `-X ll:os` decides the signature of `_setjmp`: on Windows it takes the frame that `longjmp` unwinds to, which `ll` passes as null to disable unwinding.
  Windows' `_setjmp` saves xmm registers with `movdqa`, so the `jmp_buf` `alloca` is 16-byte aligned; at `-O2` clang turns it into a fixed frame slot, where alignment 1 broke.
- `-X ll:os=native` (the default) is the system `mim` was built for (`Emitter::native_os`), and `-X ll:rt=embed` pastes that system's runtime, triple and `jmp_buf` size included; cross-compiling needs `-X ll:os=` and `-X ll:rt=extern`.
- A crash under `-p opt -p ll` is first a wrong plugin set (the test needs `-p clos` or `-p cps`), not a missing backend case.
- `core.Union` prints as `[size/align x i(8·align)]` from `core.trait`; an aggregate `core.bitcast` goes through an entry-block stack slot.
- `ll` rejects whatever `core::isa_odd_idx_op` still matches after `core.legalize_idx`.
- `vec.zip` of `core.wrap`, `core.sat`, `core.extrema`, `core.shr`, and `math.extrema` lowers to the vector instructions and intrinsics of the scalar ones (`Emitter::emit_sat`).
  `math.extrema` uses the `llvm.minnum`, `llvm.minimum`, and `llvm.minimumnum` families for the six subtags.
- `attr.on` is the identity as a value; `attr.hits` on the index of a jump becomes its `!prof` branch weights, the `true` successor first for a `br`.
- The loop hints `ll.vec`/`ll.novec` are attributes on a loop's exit condition, where `affine.lower_for` puts whatever the `For`'s body carried; there is no `ll.drop_hints` any more, `attr.drop` does that.
