# libpbqp

A PBQP (Partitioned Boolean Quadratic Programming) solver for the native backends' instruction selection and register allocation; it is a static library like `src/automaton/` that depends only on `fe` and knows nothing about MimIR.
It is kept warning-free under `-Wpedantic -Wconversion -Wshadow` (`-Wshadow=local` on GCC) on top of `-Wall -Wextra`.
Its tests are `test/pbqp.cpp` run as `build/bin/mim-pbqp-test` (`-tc=NAME` for one case) with inputs in `test/data/pbqp/`.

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
  - Each edge owns a row-major matrix that knows its shape, copied from the graph up front; borrowing the graph's until the first write saved nothing, as 97 % were written.
  - Once `reduce` has removed a node, nothing writes to its costs or its edges' matrices anymore, so `choose` reads them in place.
- `Solver::steps_` records each removal and each deletion of options; undoing them in reverse renumbers a node's choice (`Step::kept`), so a choice always has the numbering of the matrices around it and no matrix needs an index map.
- Every node, row, and column has a zero (`normalize_edge`), so after `n` lost options, only the minima of its neighbours can change (`prune`).
  So a node with a single option has no edges: their costs move to the neighbours.
  A scan for a minimum stops at the first zero, which is entry 0 or 1 of nearly every interference row.
- Any change to a node's costs or edges has to `touch` it, which also normalizes the node; the worklists are LIFO, so the order of the `touch`es is part of the result.
- Worklists separate exact reductions from RN candidates: forbidden options are deleted, RI/RII are reduced exactly, and RM merges implied neighbours right before RN.
- RN commits to the locally best option, taking the highest optional `rn_priority` first (PEO positions for SSA-based register allocation), then the highest degree, then the widest cost spread.
- `solve` back-substitutes in reverse reduction order; infeasible solutions carry `conflicts`, the nodes whose choice hits a `Cost::inf` entry.
- `solve_exhaustive` (`exhaustive.cpp`) is the reference for tiny instances; only the tests use it and `json.cpp`.
- `read_json`/`write_json` speak our own JSON format: a node's position in `nodes` is its id, edge `costs` are row-major with `src` as the row (`rows`/`cols` are optional checks), `"inf"` is `Cost::inf`, and the optional `rn_priority` has one entry per node.
  The reader is built on `fe::Lexer`/`fe::Parser`, keeps string escapes verbatim, recovers at anchored `}`/`]`, and throws everything it collected once parsing is done.
- A change that should keep the results has to keep every choice and all `Statistics` over random graphs, not only the cost: register assignment depends on them, and the tests do not pin them.
- `Colorer` only numbers the allocatable registers, so an option is no register number (`Colorer::allocatable_`).
- Reduction kernels are plain 32-bit add/min loops over normalized costs that the compiler vectorizes, using the solver's own non-negative `add_normalized`/`sub_normalized` and by-value `min` since GCC does not vectorize `std::min` over `Cost`.
  `target_clones` for wider vectors made them slower, as it prevents inlining and a row has about 16 entries.
