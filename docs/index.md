# MimIR

<div class="big-button"><a href="https://mimir.github.io/playground/">▶ Try MimIR in your Browser</a></div>

[TOC]

**MimIR** is a pure, graph-based, [higher-order](https://en.wikipedia.org/wiki/Higher-order_function) intermediate representation rooted in the [**Calculus of Constructions**](https://en.wikipedia.org/wiki/Calculus_of_constructions).
MimIR provides:

- [**Higher-order functions**](https://en.wikipedia.org/wiki/Higher-order_function), [**parametric polymorphism**](https://en.wikipedia.org/wiki/Parametric_polymorphism), and [**dependent types**](https://en.wikipedia.org/wiki/Dependent_type) out of the box
- **Extensible plugins** for domain-specific axioms, types, normalizers, and code generation
- [**SSA**](https://en.wikipedia.org/wiki/Static_single-assignment_form) **without dominance**: a scopeless IR for higher-order programs based on free-variable nesting
- A [**sea-of-nodes**](https://github.com/SeaOfNodes) style IR with on-the-fly normalization, type checking, and [partial evaluation](https://en.wikipedia.org/wiki/Partial_evaluation)
- **High-performance output** through [LLVM](@ref ll) or native [x86](@ref x86) and [ARM](@ref arm) backends that **never leave MimIR**: each backend is a plugin, and every stage down to assembly is a phase on the same graph

MimIR is well suited for [DSL](https://en.wikipedia.org/wiki/Domain-specific_language) compilers, tensor compilers, [automatic differentiation](https://en.wikipedia.org/wiki/Automatic_differentiation), [regex](https://en.wikipedia.org/wiki/Regular_expression) engines, and other systems that need high-performance code from high-level abstractions.

MimIR brings two worlds together: typed functional IRs supply the abstractions — polymorphism, dependent types — while sea-of-nodes graphs supply the performance.
It has both at once, by extending sea-of-nodes to the Calculus of Constructions.
And it pays off in practice: the [regex](@ref regex) plugin is the fastest engine in our evaluation (see the [POPL'25 paper](https://doi.org/10.1145/3704840)).

@note 🆕 **New here?**
- 🧭 Read the [**Tour of MimIR**](@ref mimir) — it walks through Mim's syntax and MimIR's plugin architecture.
- 🎓 Take the [**Tutorial**](@ref tutorial) — every Mim construct in one annotated file, runnable in the [playground](https://mimir.github.io/playground/).
- 📚 Then, pick what you need from the [documentation](#index_docs).

## ✨ A Taste of Mim

The following function `sq` squares `x` for **any** type `T`, as long as you hand it a multiplication on `T`.
Then, `f` instantiates `sq` for `Nat`:

\include "sq.mim"

@note ▶ Every Mim snippet in these docs comes with a run button that opens it in the [playground](https://mimir.github.io/playground/): hit it to play around with the code right away.

The type `T` sits in `{}` and is therefore an **implicit** argument: `f` just writes `sq nat.mul`, and MimIR infers `T = Nat` from the type of `nat.mul`.
The remaining parameter is named `` `* `` — the [infix operator](@ref infix) `*` escaped into an ordinary identifier — so the body's `x * x` is nothing but an application of that very parameter.
Its type `[T, T] → T` mentions `T`, which makes `sq` a [**dependent function**](https://en.wikipedia.org/wiki/Dependent_type#%CE%A0_type).
In MimIR, types are ordinary [**first-class values**](https://en.wikipedia.org/wiki/First-class_citizen): `T` and `` `* `` are just arguments, so polymorphism, [type operators](https://en.wikipedia.org/wiki/Type_constructor), and dependent types all fall out of the same mechanism.
(`plugin core as *` splices `core`'s annexes into the top-level scope, which is why `nat.mul` needs no `core.` prefix.)

And under the hood, MimIR is not a list of instructions but a **graph** — and that graph _is_ the program.
The graph is also **complete**: it holds everything needed to make sense of the program, with no auxiliary side structure.
Contrast a traditional instruction list, which is meaningless on its own and only becomes intelligible once you pair it with a separately maintained [control-flow graph](https://en.wikipedia.org/wiki/Control-flow_graph).

Watch what happens to `sq`.
When `f` applies `sq nat.mul`, that application is [β-reduced](https://en.wikipedia.org/wiki/Lambda_calculus) **on the fly, during graph construction** — not in any later pass.
This is permitted because `sq` carries the default `tt` [`filter`](@ref mim::Lam::filter) that every direct-style function gets, which greenlights inlining.
What remains is the bare `x * x`, with **no trace** of `sq` or its abstraction over `T` and `` `* ``.
The original `sq` lambda is now simply unreachable from the world's [roots](@ref mim::World::externals) (`sq` is not `extern`), so traversing the graph never reaches it; a [`Cleanup`](@ref mim::Cleanup) phase later drops it for good:

See [Reading the graphs](@ref mimir_reading_graphs) for the notation.

@image html sq.svg "The MimIR graph of `f` — the abstraction has evaporated (type edges elided)"
@image html sq-dark.svg "The MimIR graph of `f` — the abstraction has evaporated (type edges elided)"

For the full picture, with more examples and the graphs MimIR builds for them, read the [Tour of MimIR](@ref mimir).
With MimIR's Python bindings, you can write full-blown DSL compilers embedded in Python; see the [embedded Python DSL](@ref python) for a complete end-to-end example.
Or, naturally, you can continue exploring the rest of the [documentation](#index_docs).

## 💡 Why MimIR?

| Feature                                                                             | LLVM                         | MLIR                                   | MimIR                                                                                                                                                                                |
| ----------------------------------------------------------------------------------- | ---------------------------- | -------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| [Higher-order functions](https://en.wikipedia.org/wiki/Higher-order_function)       | ❌                           | ⚠️ (regions only)                      | ✅ (first-class functions)                                                                                                                                                           |
| [Type operators](https://en.wikipedia.org/wiki/Type_constructor)                    | ❌                           | ❌                                     | ✅                                                                                                                                                                                   |
| [Parametric polymorphism](https://en.wikipedia.org/wiki/System_F)                   | ❌                           | ❌                                     | ✅                                                                                                                                                                                   |
| [Higher-kinded polymorphism](https://en.wikipedia.org/wiki/System_F#System_F%CF%89) | ❌                           | ❌                                     | ✅                                                                                                                                                                                   |
| [Dependent types](https://en.wikipedia.org/wiki/Calculus_of_constructions)          | ❌                           | ❌                                     | ✅                                                                                                                                                                                   |
| Semantic extensibility                                                              | ❌                           | 🔧 (dialect-specific C++ semantics)    | ✅ (typed axioms)                                                                                                                                                                    |
| Program representation                                                              | CFG + <br> instruction lists | CFG / regions + <br> instruction lists | Arbitrary expressions <br> (direct style + [CPS](https://en.wikipedia.org/wiki/Continuation-passing_style))                                                                          |
| Structural foundation                                                               | CFG + <br> dominance         | CFG / regions + <br> dominance         | Free variables + nesting                                                                                                                                                             |
| DSL embedding / <br> semantics retention                                            | ⬇️ Low                       | ➡️ Medium <br> (dialects, lowering)    | ⬆️ High ([CC](https://en.wikipedia.org/wiki/Calculus_of_constructions), [partial evaluation](https://en.wikipedia.org/wiki/Partial_evaluation), typed axioms, normalizers, lowering) |

@note The table compares native IR-level support and representation, not what can be emulated via custom IR extensions, closure conversion, lowering, or external analyses.

## 🚀 Quick Start

```sh
git clone --recursive git@github.com:mimir/mimir.git
cd mimir
cmake --preset debug
cmake --build --preset debug
```

### 📦 Install (Optional)

```sh
cmake --preset release -DCMAKE_INSTALL_PREFIX=/my/local/install/prefix
cmake --build --preset release --target install
```

See the [presets](@ref presets) and the full [build options](@ref building) in the [Contributing & Debugging](@ref coding) guide.

## 🔥 Key Innovations

### 🧩 Plugins

Declare new types, operations, and normalizers in a single `.mim` file.
For example, the [`demo`](@ref demo) plugin declares one axiom and wires it to a C++ normalizer:

```mim
/// the 42 constant, folded by the `normalize_const` C++ normalizer
axm demo.const_idx: [n: Nat] → Idx n, normalize_const;
```

The matching shared library implements `normalize_const` and any lowering or [phases](@ref phases); C++ does the heavy lifting of optimization, lowering, and code generation.

Explore the [Plugin Registry](https://mimir.github.io/plugins) to discover and share community-developed plugins.

### 🌊 Sea of Nodes

MimIR uses a [sea-of-nodes-style](https://github.com/SeaOfNodes) program graph and extends it to the Calculus of Constructions with higher-order functions, polymorphism, and dependent types.
MimIR hits the [**sweet spot**](@ref mut) between a fully mutable IR, which is easy to construct, and a fully immutable IR:

- **Non-binder expressions are immutable**:

  [Hash-consing](https://en.wikipedia.org/wiki/Hash_consing), normalization, type checking, and partial evaluation happen **automatically** during graph construction.

- **Binders are mutable where needed**:

  They support variables and recursion by “tying the knot” through in-place mutation.

- **Terms and types share one graph**:

  Terms, types, and type-level computations all live in the same program graph as ordinary expressions.

### 🪾 SSA without Dominance

Forget CFG dominance.
MimIR uses free-variable nesting:

- **Free variables** replace dominance; the **nesting tree** replaces the dominator tree
- Free-variable queries “just work”:

  ```cpp
  if (expr->free_vars().contains(x))           // x free in expr
  if (expr->free_vars().has_intersection(xyz)) // x, y, or z free in expr
  ```

  This is always correct.
  MimIR maintains free-variable information **lazily**, **locally**, and **transparently**: results are computed on demand, memoized, and invalidated only where needed.
  For realistic programs a query costs **O(n log n)** in the size of the subgraph, and **O(1)** once memoized (see the [PLDI'26 paper](https://doi.org/10.48550/arXiv.2604.09961)).

- Data dependencies remain precise, even for higher-order code
- Loop peeling and unrolling reduce to simple β-reduction
- Mutual recursion and higher-order functions are handled naturally

### 🔩 Native Backends in the IR

MimIR has no separate machine IR.
The [x86](@ref x86) and [ARM](@ref arm) backends are plugins like any other: machine instructions are axioms, and instruction selection, scheduling, register allocation, and SSA destruction are [phases](@ref phases) on the same `World`.
So the type checker, the dumper, and lit tests work at every stage down to assembly.
Instruction-selection rules are written in Mim and solved with [PBQP](@ref backend), and register allocation runs on SSA form until the emitter; see [Native Backends](@ref backend).

## 📚 Documentation {#index_docs}

### Learn

- 🧭 [A Tour of MimIR](@ref mimir) — Mim's syntax, MimIR's graphs, and the plugin architecture.
- 🎓 [Tutorial](@ref tutorial) — every Mim construct in one annotated, lit-tested file.
- ▶ [Playground](https://mimir.github.io/playground/) — edit and run Mim in the browser, with graph, LLVM, and assembly views.

### Reference

- 📖 [Mim Language Reference](@ref langref) — the full surface syntax.
- 💻 [Mim Command-Line Reference](@ref cli) — the `mim` driver and its options.
- 🗂️ [Plugin Overview](@ref plugin_overview) — every plugin, grouped, with a one-line summary.
- 📇 [Glossary](@ref glossary) — MimIR's vocabulary, from annex to zonk.
- 🐍 [Python Bindings](@ref python) — build MimIR programs from Python, including an embedded DSL end to end.

### Extending MimIR

- 🌱 [Your First Plugin](@ref plugin_tutorial) — a `min`/`max` plugin with a normalizer and a test, step by step.
- 🧩 [Writing Plugins](@ref plugins) — create, build, and publish a plugin, in-tree or out-of-tree.
- 🛠️ [Developer Guide](@ref dev) — the C++ API: immutables vs. mutables, matching IR, and traversals.
- 🔁 [Rewriting](@ref rewriting) — rebuilding a graph into a new `World` while preserving sharing.
- ⚙️ [Phases](@ref phases) — `Phase`, `Analysis`, `RWPhase`, and `PhaseMan`, with SCCP as a worked example.
- 🔩 [Native Backends](@ref backend) — how the x86 and ARM backends work.

### Contributing

- 🤝 [Contributing & Debugging](@ref coding) — building, testing, oracles, logging, and profiling.
- 🌐 [Building the Playground](@ref playground) — the WebAssembly build of `mim`.

## 🐉 Naming: MimIR vs. Mim

**MimIR** is a recursive acronym for _MimIR is my Intermediate Representation_.

In Norse mythology, [Mímir](https://en.wikipedia.org/wiki/M%C3%ADmir) was a being of immense wisdom.
After being beheaded in the Æsir–Vanir War, Odin preserved his head, which continued to speak secret knowledge and offer counsel.

Today, **you** have Mímir's head at your fingertips.

- **MimIR** refers to the graph-based intermediate representation and its C++ API.
- **Mim** is a lightweight textual representation of MimIR.
  It is not a full-featured programming language, but provides enough syntactic sugar to concisely express polymorphic and dependent types (including type-level dependencies introduced by many type variables).
  Mim is mainly intended for defining plugin interfaces and writing small test cases.

Throughout the codebase, we consistently use `mim` / `MIM` for namespaces, macros, CMake variables, and related identifiers.

**Acknowledgments**:
We gratefully acknowledge [Alex Wendland](https://github.com/AlexWendland) and the other maintainers of the former `MimIR` GitHub organization for kindly making the organization name available for this project.
The previous organization has been renamed to [`mimir-depricated`](https://github.com/mimir-depricated).

## 💬 Community

- 💬 **Discord** → [Join the chat](https://discord.gg/FPp7hdj3fQ)
- 📚 **Documentation** → <https://mimir.github.io>
- 💻 **Examples** → [`examples/`](https://github.com/mimir/mimir/tree/master/examples) and [`lit/`](https://github.com/mimir/mimir/tree/master/lit)

**Ready to build the next generation of DSL compilers?**

[⭐ Star MimIR on GitHub](https://github.com/mimir/mimir), join Discord, and let's make high-performance DSLs easy.

## ⚖️ License

MimIR is licensed under the [MIT License](https://github.com/mimir/mimir/blob/master/LICENSE.TXT).

## 📖 Publications

- **SSA without Dominance for Higher-Order Programs** <br>
  Roland Leißa, Johannes Griebler <br>
  [![PLDI 2026](https://img.shields.io/badge/PLDI-2026-blue?style=flat-square)](https://pldi26.sigplan.org)
  [![PDF](https://img.shields.io/badge/PDF-grey?style=flat-square&logo=readthedocs)](https://raw.githubusercontent.com/leissa/leissa/main/pdf/lg26.pdf)
  [![ACM](https://img.shields.io/badge/ACM-10.1145/3808286-blue?style=flat-square&logo=acm)](https://doi.org/10.1145/3808286)
  [![arXiv](https://img.shields.io/badge/arXiv-10.48550/arXiv.2604.09961-blue?style=flat-square&logo=arxiv)](https://doi.org/10.48550/arXiv.2604.09961)
  [![zenodo](https://img.shields.io/badge/-10.5281/zenodo.19069678-blue?style=flat-square&logo=zenodo&logoColor=white&labelColor=555&logoSize=auto)](https://doi.org/10.5281/zenodo.19069678)
  [![YouTube](https://img.shields.io/badge/YouTube-grey?style=flat-square&logo=youtube)](https://www.youtube.com/watch?v=Xo5N0SGkuHg)
  [![dblp](https://img.shields.io/badge/dblp-grey?style=flat-square&logo=dblp)](https://dblp.uni-trier.de/rec/journals/pacmpl/LeissaG26.html?view=bibtex)
  <br><br>

- **MimIrADe: Automatic Differentiation in MimIR** <br>
  Marcel Ullrich, Sebastian Hack, Roland Leißa <br>
  [![CC 2025](https://img.shields.io/badge/CC-2025-blue?style=flat-square)](https://conf.researchr.org/home/CC-2025)
  [![PDF](https://img.shields.io/badge/PDF-grey?style=flat-square&logo=readthedocs)](https://raw.githubusercontent.com/leissa/leissa/main/pdf/uhl25.pdf)
  [![ACM](https://img.shields.io/badge/ACM-10.1145/3708493.3712685-blue?style=flat-square&logo=acm)](https://doi.org/10.1145/3708493.3712685)
  [![zenodo](https://img.shields.io/badge/-10.5281/zenodo.14681109-blue?style=flat-square&logo=zenodo&logoColor=white&labelColor=555&logoSize=auto)](https://doi.org/10.5281/zenodo.14681109)
  [![dblp](https://img.shields.io/badge/dblp-grey?style=flat-square&logo=dblp)](https://dblp.uni-trier.de/rec/conf/cc/UllrichHL25.html?view=bibtex)
  <br><br>

- **MimIR: An Extensible and Type-Safe Intermediate Representation for the DSL Age** <br>
  Roland Leißa, Marcel Ullrich, Joachim Meyer, Sebastian Hack <br>
  [![POPL 2025](https://img.shields.io/badge/POPL-2025-blue?style=flat-square)](https://conf.researchr.org/home/POPL-2025)
  [![PDF](https://img.shields.io/badge/PDF-grey?style=flat-square&logo=readthedocs)](https://raw.githubusercontent.com/leissa/leissa/main/pdf/lumh25.pdf)
  [![ACM](https://img.shields.io/badge/ACM-10.1145/3704840-blue?style=flat-square&logo=acm)](https://doi.org/10.1145/3704840)
  [![arXiv](https://img.shields.io/badge/arXiv-10.48550/arXiv.2411.07443-blue?style=flat-square&logo=arxiv)](https://doi.org/10.48550/arXiv.2411.07443)
  [![zenodo](https://img.shields.io/badge/-10.5281/zenodo.13935445-blue?style=flat-square&logo=zenodo&logoColor=white&labelColor=555&logoSize=auto)](https://doi.org/10.5281/zenodo.13935445)
  [![YouTube](https://img.shields.io/badge/YouTube-grey?style=flat-square&logo=youtube)](https://youtu.be/2zKUa6b9XYc?si=3ZX68gEHarsCsO-R)
  [![dblp](https://img.shields.io/badge/dblp-grey?style=flat-square&logo=dblp)](https://dblp.uni-trier.de/rec/journals/pacmpl/LeissaUMH25.html?view=bibtex)

<div class="section_buttons">

|                          Next |
| ----------------------------: |
| [A Tour of MimIR](@ref mimir) |

</div>
