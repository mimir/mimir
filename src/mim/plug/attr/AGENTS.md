# attr

- An attribute is an ordinary term of type `attr.Attr` that a value carries through the identity `attr.on`; `on (fact c) x` means `(⊥, x)#c`, every other attribute is a hint without meaning.
  A phase that does not know an attribute may always drop it, and nothing a hint does may change what a program computes.
- `attr.on` hides what it wraps: a matcher for a Var or a Lam misses the wrapped one, and a wrapped Lam is *unknown* to `Analysis`.
  Put attributes on Vars and branch conditions, not on Lams.
- `normalize_on` merges `on a (on b y)` and restates `a` about `y` with `Replace`, which leaves Vars and mutables alone; the plain `Rewriter` copies the binder of every Var it meets.
- Profile feedback is three stages in `opt.mim`: `attr.early` at the start (the branches the program spells out, before tensors are lowered), `attr.values` (the `Nat` parameters of external functions), and `attr.profile` after `affine.lower_for`; `attr.version` follows `attr.early` and `attr.profile` and clones for what they attached.
- A branch is identified by its function's name, its source offset from the start of that function, the shape() of its condition, and the number of its targets - never by a gid, and not by its targets, which instrumenting or cloning renames.
  Branches that agree in all of these are told apart by discovery order; a recorded operand is named by its shape().
- The counters are `mim_prof_*` in `rt/prof.c`, built to `<libdir>/mim/rt/attr_rt.ll`; link that file into an instrumented program.
  The two stages call them by names of their own, since a tensor phase in between gives the early ones a `mem.M`.
- A counter call sits in a Lam of its own whose continuation takes a value: a `Cn []` continuation is an η-redex of the jump table, and `ll` cannot emit a call that returns to a select of blocks.
- Hotness is `work`, the branches that ran after an early target or a function entry, not the count: a path taken once in a thousand calls may be half of the run.
- Nothing is mutated in place: `specialize` builds a clone's body in the old World beside the continuation it is for, and `Cloner`, an `RWPhase`, sets the rebuilt continuation once, to the test that picks its own body or the clone's; `attr.values` wraps a counted function the same way.
- A clone's test carries `attr.cloned`; a later stage neither clones such a function again nor puts its counts on what is left of it, which only serves the values the profile did not see.
- `attr.lower` runs before `ll.emit` and spends what this plugin attached for itself - facts and the profile records but `hits` - and leaves every other attribute to whoever reads it: `ll` emits `hits` as `!prof` branch weights and its own `ll.vec`/`ll.novec` as loop metadata; the native backends drop every `on` with `attr.drop`.
- Another plugin declares an attribute as an axiom of type `attr.Attr` (`axm vec: attr.Attr;` in `ll.mim`) and reads it with `attr::find<Id>(attr::of(def))`, which also looks into `attr.all`.
- `clos.anno` is no attribute: dropping `clos.anno.esc` would put an escaping closure on the stack, and an attribute must be safe to drop.
- Tests: `lit/attr/rt.mim` drives the counters alone, `cycle_*.mim` run generate, train, and use, and `version.mim` drives `attr.version` from hand-written attributes.
  `scripts/pgo.py` runs the three builds on a program and times the result; `examples/pgo/` holds the workloads.
- `attr.knob id (a, b, c)` is one of its alternatives, picked on construction by `-X attr:k<id>=<i>`; `scripts/tune.py` searches the assignments by building and timing each.
