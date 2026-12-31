# libpbqp

A PBQP (Partitioned Boolean Quadratic Programming) solver for the native backends' instruction selection and register allocation; it is a static library like `src/automaton/` that depends only on `fe` and knows nothing about MimIR.
It is kept warning-free under `-Wpedantic -Wconversion -Wshadow` (`-Wshadow=local` on GCC) on top of `-Wall -Wextra`.
Its tests are `test/pbqp.cpp` run as `build/bin/mim-pbqp-test` (`-tc=NAME` for one case).

- `include/pbqp/` holds the public headers and `src/pbqp/` the implementations.
- `fe` is a public dependency: the public headers use `fe::Vector` for storage and `fe::View`/`fe::Span` for spans.
- `Graph` only grows: it stores cost vectors and matrices under dense ids handed out from 0, with at most one edge per node pair; `add_edge_costs` sums onto an existing edge in either direction.
- `graph.h` owns all matrix indexing, so no caller computes `r * cols + c`: `MatrixSpan`/`MatrixView` view row-major storage, where `transposed()` is an O(1) column-major view, and `Matrix` is a `MatrixView` of storage it owns (built from a shape plus a literal, a fill value, or a generator `f(r, c)`; writes go through `span()`).
  `row()`, `data()` and the vectorized kernels need `row_major()`; a transposed single row or column still is.
- The edge API takes shaped matrices: `link`/`add_edge_costs` take `MatrixView`s with `m`'s options as rows in either orientation, and `edge_matrix(e, from)` views an edge from either end.
  Orientation is never branched on at call sites; the solver's `matrix(e, n)` does the same for its working copy.
- An edge matrix is read-only and only changes through `add_edge_costs`, whereas `node_costs(n)` of a mutable `Graph` is a span to write to; so equal edge matrices are hash-consed into one copy in an append-only `ankerl::unordered_dense` set whose positions are the matrix ids; a matrix that `add_edge_costs` replaces stays in the pool.
- `Cost` is a class around one `std::int32_t` whose `+`/`+=` saturate for any sign and absorb `Cost::inf`; totals are `Cost`s too, and `Cost::inf` marks forbidden entries and absorbs any total.
- `solve` reduces a normalized `int32` working copy (non-negative, saturating at `Cost::inf`, all-zero edges dropped) and then decides the nodes in reverse; `Solver` in `solver.cpp` has three lifetime rules:
  - Everything lives in one `fe::Arena` until the solve ends; nothing is freed or rolled back.
  - An edge borrows the graph's matrix until `own` copies it for the first write; the `Traits` of a shared matrix are computed once.
    Normalization never writes to an interference, since all it can do to an option is to forbid it.
  - Once `reduce` has removed a node, nothing writes to its costs or its edges' matrices anymore, so `choose` reads them in place.
- An option that costs `Cost::inf` is forbidden but keeps its id, so choices need no renumbering and equal matrices stay equal.
  A matrix that the solver owns charges a forbidden option nothing: a negative entry would wrap `Cost::inf` around in `add_normalized` and allow the option again.
- Among the allowed options, every node, row, and column has a zero (`normalize_edge`), so after `n` lost options, only the minima of its neighbours can change (`propagate`).
  So a node with a single option has no edges: their costs move to the neighbours.
  A scan for a minimum stops at the first zero, which is entry 0 or 1 of nearly every interference row.
- Any change to a node's costs or edges has to `touch` it, which also normalizes the node; the worklists are LIFO, so the order of the `touch`es is part of the result.
- `step` prefers the exact reductions R0, RI, and RII, then RM, then RN.
- RM merges two neighbours by committing both to _partners_: `y` is the partner of `x` if it is the only option that the edge charges nothing along with `x`.
  Buchwald et al. (CC 2011) merge only where a neighbour has no other choice; here, this exact case is just the one with the highest rank, and between registers the others are conservative coalescing.
  Without them, RN decides the first node of a chain of copies before it can see what the last one prefers.
  - The _regret_ is how much more both have to pay at least if they pick no partners; it is `Cost::inf` in the exact case, and the highest one goes first.
  - The _loss_ is the regret of all copies to a common neighbour that the other end interferes with, as the merge makes them impossible; the lowest one goes first, and a merge that loses more than its regret does not happen.
  - The merged node takes the place of the end that RN would decide first, so only the options that this end loses matter, and the merge that costs it the fewest goes first.
- If each node has an option left whatever its neighbours of a higher priority choose, the solution is feasible, as every reduction preserves this property.
  A merge has to prove it: it moves the later end to the place of the earlier one, so `is_safe` counts whether the merged node and all neighbours in between keep an option (`threat`, `forbidden`).
  Only an exact one-to-one merge needs no proof, since the choice of the earlier end determines the later one anyway.
  Test it with arbitrary matrices (`random_ordered_instance` in `test/pbqp.cpp`), since registers hide most mistakes.
- RN commits to the locally best option, taking the highest optional `rn_priority` first (PEO positions for SSA-based register allocation), then the highest degree, then the widest cost spread.
  Its heap is lazy: a node whose rank falls keeps its old entry (`Node::queued`), which is ranked anew once it reaches the top, whereas a node whose rank rises gets a new one at once.
- `solve` back-substitutes in reverse reduction order; infeasible solutions carry `conflicts`, the nodes whose choice hits a `Cost::inf` entry.
- `solve_exhaustive` (`exhaustive.cpp`) is the reference for tiny instances; only the tests use it.
- A change that should keep the results has to keep every choice over random graphs, not only the cost: register assignment depends on them, and the tests do not pin them.
- `Colorer` only numbers the allocatable registers, so an option is no register number (`Colorer::allocatable_`).
- Reduction kernels are plain 32-bit add/min loops over normalized costs that the compiler vectorizes, using the solver's own non-negative `add_normalized`/`sub_normalized` and by-value `min` since GCC does not vectorize `std::min` over `Cost`.
  `target_clones` for wider vectors made them slower, as it prevents inlining and a row has about 16 entries.
