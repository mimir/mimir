# Plugins

## Axiom design

- Never put a computed size (`core.nat.add (a, b)`) in a *domain*: unification is purely structural and cannot invert it.
  Computing forward in the codomain is fine; reparametrize (e.g. by the total) and recover the parts in the lowering.
- A literal-rank `«s; T»` only reverse-unifies when an earlier operand pins the rank, since a Sigma domain is checked in declaration order.
  Swap operands when the pinning operand determines the later operand's values; curry when it only determines its type.
- A literal-1 extent collapses out of the type (`«1, 3; I32»` is `«3; I32»`), so a shape with size-1 axes cannot be inferred back.
- Put inference-friendly meta into a carrier type (`buffer.Buf (r, s, T)`), not into an array shape.
- An operation that acts on memory takes its token in a group of its own, right before the values, which form the last group: `mem.load: {T: *, a: Nat} as Ta → M a → Ptr Ta → [M a, T]`.
  Several tokens share the group (`gpu.copy_to_device.block (m0, m1) (ptr, d_ptr)`), the result stays flat, and a direct-style `lam` over memory follows suit, so it fits wherever such an axiom does.
  Then `op->arg()` is exactly the values, and every operation has the shape `M a → D → C` that `vec.mzip` and `vec.pmzip` lift; a predicate goes before the token (`vec.pmzip f pred m vs`), so `vec.pmzip f pred` has that shape again.
  Still flat are:
  - the domain of a `Cn` or `Fn`, incl. `mem.slot`, `gpu.launch`, and `clos.longjmp`: a curried `Cn` is a direct-style function that yields a continuation, so jumps, φs, and return continuations would no longer be recognized;
  - the memory instructions of `mach`, `x86`, and `arm`, since isel's rules and `Target::is_mem_insn` read the token as the first argument;
  - `btensor`'s operations and `regex.RE`, which work on whole buffers and strings, so nothing lifts them.
- Generic code must not look for a token in `app->arg()` alone: `core::op_mem` finds it along the curried spine, and `core::with_mem` replaces it there; `core::mem_def` only sees one argument or result.
- In C++, build an operation by `w.call<mem::load>(m, p)`, which infers the implicits; don't add `op_*` wrappers that spell them out.
- libmim core knows no plugin axioms: no `#include` of `plug/` from `src/mim/` or `include/mim/`.

## Conventions

- `mem.M`/`mem.Ptr` are aliases of `core.M`/`core.Ptr`; spell them `mem.*` everywhere except where `mem` must not be a dependency (dumps print `core.*`).
- A top-level cross-plugin `anx X = other.Y;` is a foreign alias: bootstrap emits `using X = plug::other::Y;`.
- `mem.Char` is for semantic characters only; raw buffers and handles stay `I8`.
- Plugin-local free functions (e.g. `reg_phases`) must be `static`: `MIM_STATIC_PLUGINS` links all plugins into one binary.
- Cross-plugin symbol lookup goes through `Plugin::syms` (`PluginSym`), not `dlsym`.
- Layout decisions (sizes, niches) are the backend's call; keep them symbolic in the IR until late.
- As a rule of thumb, prefer a normalizer over an isel rule: a canonical form settled at construction serves every backend and `ll` at once, and the rules then match only that form.
- A normalizer puts a literal operand right: a commutative one orders its operands with `Def::commute`, a comparison swaps a literal left operand under the converse predicate, and `reassociate` pulls literals outward to the right; the native backends' rules rely on this and have no swapped forms.
