# MimIR

[![Stars](https://img.shields.io/github/stars/mimir/mimir)](https://github.com/mimir/mimir/stargazers)
[![Forks](https://img.shields.io/github/forks/mimir/mimir)](https://github.com/mimir/mimir/fork)
[![Discord](https://img.shields.io/discord/960975142459179068?style=social&logo=discord&logoColor=black)](https://discord.gg/FPp7hdj3fQ)

[![Release](https://img.shields.io/github/v/release/mimir/mimir?style=flat-square&logo=starship&color=blue&label=Release)](https://github.com/mimir/mimir/releases)
[![Docs](https://img.shields.io/badge/Docs-master/v0.6/v0.5/v0.4/v0.3/v0.2/v0.1-blue?style=flat-square&logo=gitbook&logoColor=white)](https://mimir.github.io)
[![License](https://img.shields.io/github/license/mimir/mimir?style=flat-square&color=blue&logo=opensourceinitiative&logoColor=white&label=License)](https://github.com/mimir/mimir/blob/master/LICENSE.TXT)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-blue?style=flat-square&logo=cplusplus)](https://mimir.github.io/why_cpp.html)
[![Python](https://img.shields.io/badge/Python-3.10-blue?style=flat-square&logo=python&logoColor=white)](https://www.python.org)

[![Doxygen](https://img.shields.io/github/actions/workflow/status/mimir/mimir/doxygen.yml?style=flat-square&logo=doxygen&logoSize=auto&label=&labelColor=555&branch=master)](https://github.com/mimir/mimir/actions/workflows/doxygen.yml?query=branch%3Amaster)
[![Linux](https://img.shields.io/github/actions/workflow/status/mimir/mimir/linux.yml?style=flat-square&logo=linux&label=Linux&logoColor=white&branch=master)](https://github.com/mimir/mimir/actions/workflows/linux.yml?query=branch%3Amaster)
[![macOS](https://img.shields.io/github/actions/workflow/status/mimir/mimir/macos.yml?style=flat-square&logo=apple&label=macOS&branch=master)](https://github.com/mimir/mimir/actions/workflows/macos.yml?query=branch%3Amaster)
[![Windows](https://img.shields.io/github/actions/workflow/status/mimir/mimir/windows.yml?style=flat-square&label=⊞%20Windows&branch=master)](https://github.com/mimir/mimir/actions/workflows/windows.yml?query=branch%3Amaster)

**MimIR** is a pure, graph-based, [higher-order](https://en.wikipedia.org/wiki/Higher-order_function) intermediate representation rooted in the [**Calculus of Constructions**](https://en.wikipedia.org/wiki/Calculus_of_constructions).
It brings higher-order functions, polymorphism, and dependent types to a [sea-of-nodes](https://github.com/SeaOfNodes) graph, and extends it with plugins that declare new types, operations, normalizers, phases, and backends.
Code generation goes through [LLVM](https://mimir.github.io/ll.html) or through native [x86](https://mimir.github.io/x86.html) and [ARM](https://mimir.github.io/arm.html) backends that stay in MimIR all the way down to assembly.

▶ [**Try MimIR in your browser**](https://mimir.github.io/playground/) · 📚 [**Documentation**](https://mimir.github.io) · 🧭 [**Tour**](https://mimir.github.io/mimir.html) · 💬 [**Discord**](https://discord.gg/FPp7hdj3fQ)

## 🚀 Building

```sh
git clone --recursive git@github.com:mimir/mimir.git
cd mimir
cmake --preset debug
cmake --build --preset debug
```

You need a C++23 compiler and CMake.
Testing additionally needs LLVM's `FileCheck` and the Python `lit` package; the `ll` backend builds its runtime with `clang` and `llvm-link`.
See the [presets](https://mimir.github.io/coding.html#presets) and the full list of [build options](https://mimir.github.io/coding.html#building).

To install:

```sh
cmake --preset release -DCMAKE_INSTALL_PREFIX=/my/local/install/prefix
cmake --build --preset release --target install
```

## 🧪 Testing

```sh
cmake --build build --target test-all         # lit + round-trip + unit + Python
cd lit && ../scripts/probe.sh foo.mim         # one lit test
build/bin/mim-test -tc='World: dependent extract' # one unit test
```

Byte-exact output oracles, performance A/B scripts, and the native-backend sweeps are described under [Testing](https://mimir.github.io/coding.html#testing).

## 🗂️ Repository Layout

| Directory       | Contents                                                                              |
| --------------- | ------------------------------------------------------------------------------------- |
| `include/mim`   | Public C++ headers of `libmim`                                                        |
| `src/mim`       | `libmim`: the IR, the Mim frontend, rewriting, phases, and the driver                 |
| `src/mim/plug`  | In-tree plugins: each one a `.mim` annex file plus a C++ library                      |
| `src/pbqp`      | PBQP solver behind the native backends' instruction selection and register assignment |
| `src/automaton` | Regex automata                                                                        |
| `extra`         | Out-of-tree plugins, auto-discovered at configure time                                |
| `lit`           | End-to-end tests driving the `mim` CLI with `RUN:` lines and `FileCheck`              |
| `test`          | Unit tests of the C++ API ([doctest](https://github.com/doctest/doctest))             |
| `py`            | Python bindings ([nanobind](https://github.com/wjakob/nanobind))                      |
| `web`           | The WebAssembly [playground](https://mimir.github.io/playground/)                     |
| `docs`          | Doxygen sources of <https://mimir.github.io>                                          |
| `examples`      | Embedding `libmim` from C++ and Python                                                |
| `scripts`       | Test, oracle, benchmark, and release tooling                                          |

## 🧩 Writing a Plugin

```sh
./scripts/new_plugin.py my_plugin          # in-tree, under src/mim/plug/
./scripts/new_plugin.py --extra my_plugin  # out-of-tree, under extra/
```

A plugin pairs `my_plugin.mim`, its public annexes, with `libmim_my_plugin`, which registers normalizers, phases, and backends.
The [`demo`](https://mimir.github.io/demo.html) plugin is the minimal template; the [plugin guide](https://mimir.github.io/plugins.html) walks through the rest.

## 🤝 Contributing

Read [Contributing & Debugging](https://mimir.github.io/coding.html) and the [Developer Guide](https://mimir.github.io/dev.html) first.
Formatting is `clang-format`, include style is checked by `scripts/check_includes.py`, and `pre-commit` runs both.
The design rationale - invariants, measurements, and rejected alternatives - lives in [`AGENTS.md`](AGENTS.md) and its siblings in the subdirectories; they are written for coding agents but just as useful for humans.

## 📖 Publications

- **Principles for Multi-Level Compiler Design** <br>
  Joachim Totzeck, Al-Harith Farhad, Chong Zhang, Friedrich Tschirpke, Roland Leißa, Michel Steuwer, Sebastian Hack <br>
  [![CGO 2027](https://img.shields.io/badge/CGO-2027-blue?style=flat-square)](https://conf.researchr.org/home/cgo-2027)
  [![zenodo](https://img.shields.io/badge/-10.5281/zenodo.24303581-blue?style=flat-square&logo=zenodo&logoColor=white&labelColor=555&logoSize=auto)](https://doi.org/10.5281/zenodo.24303581)
  <br><br>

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

## ⚖️ License

MimIR is licensed under the [MIT License](LICENSE.TXT).
