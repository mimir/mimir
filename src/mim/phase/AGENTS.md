# Phases

- EtaConv η-splits only a Lam that is both called and used as a value, with one wrapper for all of its uses as a value (`EtaSplit` in `lam.h`); a Lam only used as a value stays bare, since its wrapper would be its only caller, which BetaRed inlines, so the `compile.phases tt` loop never converged.
  It used to give every occurrence its own wrapper, which split critical edges; such copies are α-equivalent and merge once terms are hash-consed.
  `mem.sink_args` sinks only a target that occurs in no other place (`SinkArgs::is_private`) and wraps the others per Dispatch.
- After EtaConv, every Lam is either *unknown* (used as a value) or *well-known* (all uses are calls or jumps); use these words, not "escaping".
- StaticArgOpt seeds with the rightmost Pi-typed domain, freezes the sites forwarding it, and pools every other domain static across them; per-site routing is mandatory (sites outside the class call the wrapper).
- A phase scanning the World is written like `beta_red.cpp`: an `analyze(const Def*)` member guarded by a `DefSet`, recursing into `deps()`; use `Nest` only when you need scope, dominance, or SCCs.
- `compile.dispatch_normalize` and `mem.sink_args` are no duplicates: `sink_args` wraps only dispatches that pass more than memory, so its wrappers are no η-redexes and it can run in the β/η loop; `dispatch_normalize` wraps non-Lam and shared targets (nested switches, merged blocks, immutable λs), whose wrappers are η-redexes, so it must run after the last EtaConv.
- A phase that post-processes a Lam's filter or body overrides `RWPhase::rewrite_filter_body`, not `rewrite_mut_Lam`; `DS2CPS` (lifting direct-style calls of CPS functions into continuations) is shared by `cps.conv`, `mach.legalize`, and `tensor.lower_to_mem`.
- Verify behavior-preserving changes with the optimizer dump oracle (see the root `AGENTS.md`).
