# Phases

- EtaConv gives every occurrence of an unknown Lam its own fresh `eta_` wrapper, like a per-call-site join point; the missing `map` on those paths is intended.
- EtaConv unfolds an immutable that contains a mutable (other than an App or a Var) into a tree up to the next App or mutable: it is analyzed and rewritten once per occurrence, so a hash-consed branch tuple shared by several Apps gets wrappers per App and no critical edge arises.
  A Lam's body App counts as its own occurrence too, so Lams with the same body (`lit/eta_shared_body.mim`) get separate wrappers; analysis and rewrite must agree on this, or the `compile.phases tt` loop never converges.
- After EtaConv, every Lam is either *unknown* (used as a value) or *well-known* (all uses are calls or jumps); use these words, not "escaping".
- BetaRed inlines a trivial forwarder at every call site but no Lam that only dispatches: in a chain of tests, such as the lanes of a masked store, each copy of a test copies the rest of the chain, one level per round of `compile.phases tt`.
  64 lanes had 2080 tests and took 38 G instructions to compile, now 65 tests and 7.4 G; `mach::layout` duplicates a lone test where that saves a jump.
- StaticArgOpt seeds with the rightmost Pi-typed domain, freezes the sites forwarding it, and pools every other domain static across them; per-site routing is mandatory (sites outside the class call the wrapper).
- A phase gathers one-shot facts in `RWPhase::prepare()`: `visit_old` visits every reachable Def, `mentions` searches with an early exit.
  Write a walk of your own only to track positions or back edges, as `BetaRed` and `EtaConv` do; use `Nest` only when you need scope, dominance, or SCCs.
- A phase that changes the program must `invalidate()`, or a surrounding `compile.phases tt` stops too early; a nested `compile.phases ff` passes the reports of its phases on.
  Most lowerings run once and don't report: check that before putting one into a fixed point.
- `SigPhase` is for a new Lam signature whose calls are all known: ADCE and SCCP via `DropParams`, `mem.seo` directly.
  `StaticArgOpt`, `mem.scalarize`, and the ABI phases don't fit: they keep a wrapper, or reshape per type and coerce.
- `compile.dispatch_normalize` and `mem.sink_args` are no duplicates: `sink_args` wraps only dispatches that pass more than memory, so its wrappers are no η-redexes and it can run in the β/η loop; `dispatch_normalize` η-expands non-Lam targets (nested switches), whose wrappers are η-redexes, so it must run after the last EtaConv.
  A return continuation chosen at run time splits between them alike: `sink_args` turns one that takes more than memory into a continuation with a dispatch, `dispatch_normalize` the others.
- A phase that post-processes a Lam's filter or body overrides `RWPhase::rewrite_filter_body`, not `rewrite_mut_Lam`; `DS2CPS` (lifting direct-style calls of CPS functions into continuations) is shared by `cps.conv`, `mach.libcall`, and `tensor.lower_to_mem`.
  A call is lifted into the Lam that reaches it first, so a subclass rewrites what the curried operands of an axiom need, such as a memory, before its values: a stored Lam would otherwise lift a call that came before the store once more (`lit/cps/stored_cont.mim`).
- Verify behavior-preserving changes with the optimizer dump oracle (see the root `AGENTS.md`).
