# mem

- SEO keeps `lam2callers_` across rounds and taints every recorded caller when a Lam's abstract vars change, so a sparse round re-joins a var from all sites; suppressing the `first_` restart instead leaves stale joins.
- SEO's OSR replaces a product `x * c`, with `x` affine in a Lam's induction variables, by a new parameter; a product with a loaded value gets a mulxy, a virtual slot whose first appearance restarts the analysis, as earlier rounds lacked its φs.
  `dead_mulxies_` survives restarts, so a mulxy that ends up unused is never re-added and restarts cannot oscillate.
- A Lam that is a value may run at any time and any number of times, so SEO promotes no slot whose address it uses (`Analysis::pin_captured`): one that is stored, passed to an unknown function, or passed for a parameter that stays (`lit/mem/seo/slot_captured_value.mim`).
  A return continuation starts with what the slots hold before the call, so a slot that the callee writes is pinned if the callee's return parameter stays (`lit/mem/seo/slot_captured.mim`).
  A function that keeps its own return continuation as a value is in `retains_`: its callers' return continuations may run again later.
  An unknown Lam keeps its signature and takes no φ, so `Analysis::finalize` pins a slot that would need one there (`choose` in `lit/mem/seo/slot_captured_run.mim`).
  Gap: `pin_captured` walks all that a captured Lam mentions, also the captured Lams nested in it, and `captured_` only remembers where a walk started, so `n` nested stored continuations take quadratic time as long as some slot is not pinned: the `SEO::Analyzer`s took 9, 31, and 145 ms for 100, 200, and 400 of them.
  A walk could stop at a Lam that an earlier walk covered, but what counts as captured depends on the binders the walk has entered (`bound`), so it would have to keep the free slots per Lam.
- A parameter that SEO adds goes before the return continuation (`Sig::var`), as a function whose last parameter is none does not count as returning (`Pi::isa_returning`), which `ll` and the native backends reject (`lit/mem/seo/osr_ret.mim`).
- OSR may look through a `core.conv` only where it commutes with the source's arithmetic: always if the destination size divides the source size, and for a widening one only on a bare var whose every step has the matching no-wrap mode (`nuw` for `conv.u`, `nsw` for `conv.s`), as a wrap is then ⊥.
- SEO's cost is size × call-graph depth, not quadratic; wide, shallow programs scale fine.
- `mem.add_mem` places a memory operation with `Scheduler::late`, so sibling continuations share it.
  The continuations among an axiom's arguments receive the current memory if the axiom declares that parameter as a function (`takes_fn`); otherwise, one is a mere value, e.g. for `mem.store` (`lit/mem/add_mem_stored_cont.mim`) or `core.bitcast` (`lit/tuple/scalarize_variant.mim`).
- For an operation with a curried token, `AddMem::thread` rewrites the argument before the callee: the effects inside `p` precede `mem.load m p`, so `m` must be spliced last; a token in the argument itself keeps the callee first.
  A partial application such as `mem.load ⊥` is hash-consed and thus shared by every load on the same old token, so `AddMem::rewrite` must not memoize it, or the second load would get the first one's memory (`lit/mem/curried_token.mim`).
- `EscapeAnalysis` takes a return continuation for escaping if the callee uses its own as a value (`EscapeAnalysis::retains_`), since it may run again after the callee returned: `mem.free_locals` had freed its allocations once per run (`lit/mem/free_locals_multi_shot.mim`).
- `EscapeAnalysis` takes a `vec.pmzip` of `mem.load` for an unknown operation, as `mem` does not depend on `vec`: an allocation that is only gathered from escapes, so `mem.heap2stack` and `mem.free_locals` leave it alone.
- `mem.sink_args` runs in `optimize`'s β/η loop, before SEO: a dispatch passes nothing but memory, its targets become wrappers that `compile.beta_red` fills with a target that occurs once, so SEO sees the arguments of a split.
  A return continuation that is chosen at run time and takes more than memory becomes a continuation that ends in such a dispatch (`lit/mem/sink_args_ret.mim`).
  It lives in `mem`, since libmim cannot tell a `mem.M`; after `mem.add_mem`, every dispatch passes exactly its `m`, which `mach.close` relies on.
- `mem.add_mem` η-expands a Sigma-typed def only once the def's type is set: rebuilding a telescope rewrites its own Var for an op that refers to an earlier component, while the later ops are still unset.
- `core::mem_def` only looks at a value and its direct projections: a memory is never nested deeper, and descending further would unfold a recursive type forever.
- C interop: C `T*` parameters are element pointers `mem.Ptr0 T` (pass `mem.decay p`), and memory of unknown length is `mem.assume (p, n)`.
- `mem.scalarize` (`Scalarize`) is type-directed: it flattens per immutable `Cn` Pi, so every producer and consumer of a type is reshaped in one sweep; only a Lam whose every use is a call or a jump (`find_unknowns`) decides for itself, and its calls are coerced.
  An external or bodyless `Cn` with a memory token is a C function: it only loses the one peel that puts the token flat (a `fun`'s parameter list), so its aggregates stay whole for `mach.abi`; one without a memory token flattens as before, since it cannot be called from C.
  Interface signatures go through the nested `Scalarize::Keep` rewriter; a mutable with a Cn (a dependent Pi like `{m n: Nat} → …`) must be rebuilt there, or curried externs flatten.
  `keep_opaque` is needed for correctness (a `Cn` behind a pointer or a Variant, which coerce() cannot take apart); the other keeps are for code quality: a dynamically indexed param, an `«n; T»` param that an Axm consumes whole as a component of its argument (a vector of `vec.zip` or `mem.store`, not the operand pair of `core.nat.sub`), and a param passed to a kept one.
  The analysis is optimistic: a cycle of jumps keeps nothing by itself, so a loop-carried vector read lane by lane still splits (`lit/tuple/scalarize_vec.mim`).
  The native pipelines run it again in the `optimize` after `mach.legalize`, which takes apart what kept a vector whole before (see `../mach/AGENTS.md`).
  An interface's other params are spread and reassembled where used whole (`mem.store`, `core.bitcast`).
  It lives in `mem` to recognize a memory token, like `mem.sink_args`.
- `Scheduler` stays in libmim, since `ll`, `mem.add_mem`, and `mach.schedule` use it and plugins never link each other.
- Gap: `mem.free_locals` was seen to `free` an allocation too early; a return continuation that runs twice was one cause, but it is open whether it was this one.
  Ruled out so far: the Nest placement (Late moves the `free` in `lit/mem/free_locals.mim` later, not earlier) and a closed join receiving the pointer (escape analysis treats the hand-over as escaping).
