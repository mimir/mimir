# mem

- SEO keeps `lam2callers_` across rounds and taints every recorded caller when a Lam's abstract vars change, so a sparse round re-joins a var from all sites; suppressing the `first_` restart instead leaves stale joins.
- SEO's cost is size × call-graph depth, not quadratic; wide, shallow programs scale fine.
- `mem.add_mem` places a memory operation with `Scheduler::late`, so sibling continuations share it.
- `mem.sink_args` runs in `optimize`'s β/η loop, before SEO: a dispatch passes nothing but memory, its targets become wrappers that `compile.beta_red` fills with a target that occurs once, so SEO sees the arguments of a split.
  It lives in `mem`, since libmim cannot tell a `mem.M`; after `mem.add_mem`, every dispatch passes exactly its `m`, which `mach.close` relies on.
- Gap: `mem.add_mem` projects the Var of a bodyless Lam with a dependent domain (btensor's `extern con print_int_matrix [mm: mem.M 0, k l: Nat, m: buffer.Buf (2, (k, l), I32), …]`) before its rebuilt domain is set, which fails with `a tuple element projects out of a mutable that is not set yet`; the `lit/btensor/print_*` tests and `test_write.mim` hit it under `-p x86`.
- `core::mem_def` only looks at a value and its direct projections: a memory is never nested deeper, and descending further would unfold a recursive type forever.
- C interop: C `T*` parameters are element pointers `mem.Ptr0 T` (pass `mem.decay p`), and memory of unknown length is `mem.assume (p, n)`.
- `mem.scalarize` (`Scalarize`) is type-directed: it flattens per immutable `Cn` Pi, so every producer and consumer of a type is reshaped in one sweep; only a Lam whose every use is a call or a jump (`find_unknowns`) decides for itself, and its calls are coerced.
  An external or bodyless `Cn` with a memory token is a C function: it only loses the one peel that puts the token flat (a `fun`'s parameter list), so its aggregates stay whole for `mach.abi`; one without a memory token flattens as before, since it cannot be called from C.
  Interface signatures go through the nested `Scalarize::Keep` rewriter; a mutable with a Cn (a dependent Pi like `{m n: Nat} → …`) must be rebuilt there, or curried externs flatten.
  `keep_opaque` is needed for correctness (a `Cn` behind a pointer or a Variant, which coerce() cannot take apart); the other keeps are for code quality: a dynamically indexed param, an `«n; T»` param that an Axm consumes whole as a component of its argument (a vector of `vec.zip` or `mem.store`, not the operand pair of `core.nat.sub`), and a param passed to a kept one.
  The analysis is optimistic: a cycle of jumps keeps nothing by itself, so a loop-carried vector read lane by lane still splits (`lit/tuple/scalarize_vec.mim`).
  An interface's other params are spread and reassembled where used whole (`mem.store`, `core.bitcast`).
  It lives in `mem` to recognize a memory token, like `mem.sink_args`.
- `Scheduler` stays in libmim, since `ll`, `mem.add_mem`, and `mach.schedule` use it and plugins never link each other.
- Gap: `mem.free_locals` was seen to `free` an allocation too early; there is no reproducer yet.
  Ruled out so far: the Nest placement (Late moves the `free` in `lit/mem/free_locals.mim` later, not earlier) and a closed join receiving the pointer (escape analysis treats the hand-over as escaping).
