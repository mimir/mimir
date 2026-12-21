# Contributing & Debugging {#coding}

[TOC]

Start here if you want to work on MimIR itself.
This page is the contributor entry point for build, test, style, and debugging workflow.
For API and IR usage patterns, continue with the [Developer Guide](@ref dev).

## Contributor Quick Start {#building}

If you do not have a [GitHub account set up with SSH](https://docs.github.com/en/authentication/connecting-to-github-with-ssh), you can clone MimIR via HTTPS instead:

```sh
git clone --recursive https://github.com/mimir/mimir.git
```

For day-to-day development, a good default is:

```sh
cmake --preset debug
cmake --build --preset debug
```

Useful follow-up commands are:

```sh
cmake --build --preset debug --target test-all
cmake --build --preset debug --target lit
ctest --preset debug
pre-commit run --all-files
```

### Presets {#presets}

`CMakePresets.json` provides a configure, build, and test preset of the same name for each common setup.
All but `docs` and `wasm` enable `BUILD_TESTING` and `MIM_BUILD_EXAMPLES`.

| Preset    | Build directory | Setup                                                                                        |
| --------- | --------------- | -------------------------------------------------------------------------------------------- |
| `debug`   | `build`         | `Debug`                                                                                      |
| `release` | `build-release` | `Release`                                                                                    |
| `asan`    | `build-asan`    | `Debug` with AddressSanitizer, UndefinedBehaviorSanitizer, and LeakSanitizer (not on Windows) |
| `static`  | `build-static`  | `Debug` with `BUILD_SHARED_LIBS=OFF`                                                         |
| `docs`    | `build-docs`    | Only the documentation; its build preset builds the `docs` target                            |
| `wasm`    | `build-wasm`    | The [playground](@ref playground) via Emscripten; builds the `mim_playground` target         |

Further `-D` options and `-G` override a preset, e.g. `cmake --preset release -G Ninja -DMIM_BUILD_PYTHON=OFF`.
CI configures with these presets as well.

### Build Options

The following CMake switches are available:

| CMake Switch            | Options                                  | Default      | Comment                                                                                                                                                                                             |
| ----------------------- | ---------------------------------------- | ------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `CMAKE_BUILD_TYPE`      | `Debug` \| `Release` \| `RelWithDebInfo` | `Debug`      | Build type.                                                                                                                                                                                         |
| `CMAKE_INSTALL_PREFIX`  |                                          | `/usr/local` | Install prefix.                                                                                                                                                                                     |
| `BUILD_SHARED_LIBS`     | `ON` \| `OFF`                            | `ON`         | If `ON`, build shared libraries.                                                                                                                                                                    |
| `MIM_BUILD_DOCS`        | `ON` \| `OFF`                            | `OFF`        | If `ON`, build the documentation <br> (requires Doxygen).                                                                                                                                           |
| `MIM_BUILD_EXAMPLES`    | `ON` \| `OFF`                            | `OFF`        | If `ON`, build the examples.                                                                                                                                                                        |
| `MIM_BUILD_LL_RUNTIME`  | `ON` \| `OFF`                            | `ON`         | If `ON`, compile the `ll` backend's C runtime wrappers to LLVM IR <br> (requires `clang`).                                                                                                          |
| `MIM_BUILD_PYTHON`      | `ON` \| `OFF`                            | `ON`         | If `ON`, build Python bindings.                                                                                                                                                                     |
| `MIM_CLANG`             | `<path/to/clang>`                        | autodetected | `clang` used to compile the `ll` backend's C runtime wrappers.                                                                                                                                      |
| `MIM_DEBUG_OPTIMIZE`    | `ON` \| `OFF`                            | `ON`         | If `ON`, compile `Debug` builds with `-Og` instead of `-O0`: same assertions and checks, but roughly 6x faster. <br> Switch `OFF` when stepping through code, as `-Og` optimizes away some locals.  |
| `MIM_ENABLE_CHECKS`     | `ON` \| `OFF`                            | `ON`         | If `ON`, enable expensive runtime checks <br> (requires `CMAKE_BUILD_TYPE=Debug`).                                                                                                                  |
| `FE_NO_INT128`          | `ON` \| `OFF`                            | `ON`         | If `ON`, `fe::u128` is the class `fe::UInt128`, as on MSVC, instead of `unsigned __int128` <br> (requires `CMAKE_BUILD_TYPE=Debug`).                                                                |
| `MIM_LLVM_LINK`         | `<path/to/llvm-link>`                    | autodetected | `llvm-link` used to link C runtime wrappers consisting of several files.                                                                                                                            |
| `MIM_VER_SUFFIX`        | `<suffix>`                               | `-dev`       | Suffix appended to the version string; use `""` for a release.                                                                                                                                      |
| `MIM_VERIFY_PLUGINS`    | `ON` \| `OFF`                            | `ON`         | If `ON`, elaborate every plugin's `.mim` with its plugin library loaded after building it. <br> `--bootstrap` alone never loads the libraries, so it cannot catch errors that need the normalizers. |
| `BUILD_TESTING`         | `ON` \| `OFF`                            | `OFF`        | If `ON`, build all unit tests and `lit` tests.                                                                                                                                                      |
| `MIM_FILECHECK`         | `<filecheck_cmd>`                        | autodetected | `FileCheck` command used by the `lit` tests. <br> (requires `BUILD_TESTING=ON`).                                                                                                                    |
| `MIM_LIT_TIMEOUT`       | `<timeout_in_sec>`                       | `120`        | Timeout for `lit` tests. <br> (requires `BUILD_TESTING=ON`).                                                                                                                                        |
| `MIM_LIT_WITH_VALGRIND` | `ON` \| `OFF`                            | `OFF`        | If `ON`, run the Mim CLI in the `lit` tests under Valgrind. <br> (requires `BUILD_TESTING=ON`).                                                                                                     |
| `MIM_TEST_ROUNDTRIP`    | `ON` \| `OFF`                            | `ON`         | If `ON`, `test-all` also checks that `-o` and `--output-ast` round-trip. <br> (requires `BUILD_TESTING=ON`). |

### Dependencies

In addition to the provided [submodules](https://github.com/mimir/mimir/tree/master/submodules), you will need:

- a recent version of [CMake](https://cmake.org/),
- a C++23-compatible C++ compiler, and
- optionally [LLVM](https://llvm.org/).

Mim emits LLVM IR, but it does _not_ link against LLVM.
So you can simply hand the emitted `*.ll` file to your system's LLVM toolchain.
Strictly speaking, LLVM is not required unless you want to continue from emitted LLVM IR.

## Testing {#testing}

Run every in-tree test suite with:

```sh
cmake --build build --target test-all
```

@see [Third-Party Plugin Discovery](@ref extra_plugins)
@note A third-party plugin in `extra/` contributes to both suites automatically.

### lit Tests

Run the [lit](https://llvm.org/docs/CommandGuide/lit.html) test suite with:

```sh
cmake --build build --target lit
```

You can also invoke the `lit` tests manually and filter for a specific test:

```sh
cd lit
./lit ../build/lit -a --filter foo.mim
```

If your build directory is actually called `build`, you can also use `probe.sh`:

```sh
cd lit
../scripts/probe.sh foo.mim
```

lit runs the copies staged into `build/lit/`, so a manual run after editing a test needs `cmake --build build --target mim_lit_tests` first.
`scripts/lit.sh` does that for you, caps each run's virtual memory, and prints only failures and the summary while the full log goes to `build/lit.log`:

```sh
scripts/lit.sh                      # whole suite
scripts/lit.sh x86/ 'clos/|matrix/' # regexes over test paths, or-ed
scripts/lit.sh -- --param x86_k=3   # options after `--` go to lit
```

`MIM_BUILD_DIR`, `MIM_JOBS`, and `MIM_VMEM` (KiB) override the build tree, the parallelism, and the memory cap.

@note To generate a one-line reproducer for the current checkout and a specific `lit` failure, use:

```sh
./scripts/make_lit_error.sh foo.mim
```

### Round-Trip Tests

These check that re-reading the output of `mim -o` and `mim --output-ast` for each `lit` input reproduces it byte for byte:

```sh
cmake --build build --target test-roundtrip   # or test-roundtrip-mim / test-roundtrip-ast
cd lit
./lit ../build/lit --param roundtrip=mim -a --filter foo.mim
```

`test-all` includes them unless `MIM_TEST_ROUNDTRIP=OFF`.

### Unit Tests

`test/` holds the [doctest](https://github.com/doctest/doctest) unit tests, built as `mim-test`, `mim-regex-test`, and `mim-pbqp-test`.
Run them - and every other CTest test - with:

```sh
ctest --test-dir build --output-on-failure
```

You can additionally enable [Valgrind](https://valgrind.org/) via:

```sh
ctest --test-dir build -T memcheck --output-on-failure
```

During debugging, you will usually want to run only a specific test case or subcase.
Both filters accept `*` wildcards:

```sh
build/bin/mim-test --list-test-cases              # list all test cases
build/bin/mim-test -tc="*free vars*"              # run matching test cases
build/bin/mim-test -tc="Hole" -sc="*zonk*"        # narrow down to matching subcases
```

doctest breaks into an attached debugger on a failing assertion; pass `-nb` to suppress that.

@note To generate a one-line reproducer for the current checkout and a specific unit-test failure, use:

```sh
./scripts/make_test_error.sh "World: dependent extract"
```

### Output Oracles {#oracles}

lit only checks a few lines per test, so a phase can silently emit different - still valid - IR.
`scripts/oracle.sh` runs `mim` over every `lit/` and `extra/*/lit/` input and compares stdout, stderr, and exit code byte for byte:

```sh
scripts/oracle.sh snap base             # before the change: record the current build's outputs
scripts/oracle.sh diff base             # after rebuilding: compare against them
scripts/oracle.sh rev HEAD -m dump5     # or build HEAD in a scratch worktree and compare against that
scripts/oracle.sh diff base -- lit/fib.mim lit/x86/emit_cf.mim  # only some inputs
```

| Mode (`-m`) | Command per input                     | Use for                                    |
| ----------- | ------------------------------------- | ------------------------------------------ |
| `opt`       | `mim -p opt <f> -o -` (default)       | optimizer and phase refactors              |
| `noopt`     | `mim --no-opt <f> -o -`               | the frontend                               |
| `ast`       | `mim --output-ast - <f>`              | the parser                                 |
| `ll`        | `mim -p opt <f> -p ll -X ll:o=-`      | codegen                                    |
| `nest`      | `mim --output-nest - <f>`             | `Nest` and scheduling                      |
| `dump5`     | `opt`, `noopt`, `typed`, `ascii`, `dot` | the dumper                               |
| `NAME='ARGS'` | your own arguments, `{}` for the input |                                         |

The dump carries gids, so even a changed number or order of created `Def`s shows up: a pure refactor must be byte-identical.
Snapshots live in `MIM_ORACLE_DIR` (default `${TMPDIR:-/tmp}/mim-oracle`); `rev` builds `mim` and the plugins once per commit with the build type and compiler of your tree, and never touches your working tree.

### Performance {#perf_ab}

Wall time varies by several percent from run to run, so compare user-space instruction counts of two staged Release builds instead:

```sh
scripts/perf_ab.sh snap before          # copies build-release/{bin,lib}
# ... change and rebuild build-release ...
scripts/perf_ab.sh cmp before live      # median of 3 runs per workload, delta in percent
scripts/perf_ab.sh cmp before live -w vgg16 -w "mine=$PWD/foo.mim -p opt -o -"
```

The default workloads are `hlo` (`-p opt -p gpu lit/tensor/hlo.mim -p nvptx`) and `vgg16` (`lit/tensor/vgg16.mim -p opt -o -`).

This measures the compiler.
To measure the code that a native backend generates, compare two revisions with `scripts/native_ab.sh`:

```sh
scripts/native_ab.sh HEAD live                       # every built-in workload
scripts/native_ab.sh HEAD live -w mail_long -r 15    # one workload, more rounds
scripts/native_ab.sh HEAD live -w "mine=lit/foo.mim arg1 arg2"
```

It compiles each workload with both, renames its `main` to `mim_main`, and links it with a driver that calls it in a loop over the workload's inputs, so process startup does not count.
As a reference, it also compiles each workload with B's `mim` through the `ll` backend and `clang -O1` (`-O LEVEL`, repeatable, e.g. `-O 1 -O 2`), which adds LLVM's backend but few optimizations on top of ours.
A, B, and `ll` run alternately under `perf stat`, pinned to one CPU, and it reports the median cycles, instructions, and branch misses per call, B relative to A and to `ll`, the spread of cycles, and the size of `.text`.
Cycles are noisy: stop anything else that runs, plug in AC, and use the performance governor.
The built-in workloads run `lit/regex/match_mail.mim` on long valid, mixed, short, and rejected inputs; a revision other than `live` is built in the scratch worktree that `oracle.sh rev` shares.

To compare a native backend with LLVM's codegen alone, use `scripts/backend_ab.sh`:

```sh
scripts/backend_ab.sh                          # every built-in workload
scripts/backend_ab.sh -w hlo_exec -a znver5    # one workload, another µarch for both
scripts/backend_ab.sh -w "mine=lit/foo.mim lit/foo_aux.cpp foo:3p"
```

It compiles each workload with the build tree's `mim -p opt` through the host's native backend, and through `-p ll` and `llc -O2` with no `opt` in between, so neither LLVM's vectorizers nor its scalar optimizations take part.
`clang -O1`, the reference of `native_ab.sh`, is no such baseline: InstCombine and VectorCombine turn the lane-wise vector accumulators of `tensor` back into vector code.
The built-in workloads are the kernels of the executable `lit/tensor` tests: their unchanged drivers call the kernel, and `ld --wrap` interposes a shim that times it in a loop under `perf_event_open`, so neither startup nor the drivers' reference computations count.
A `main(argc, argv)` workload is wrapped the same way, such as the `mail_*` inputs of `native_ab.sh`, one input each.

### Profile Feedback {#pgo}

`scripts/pgo.py` builds a program three times through the `ll` backend and `clang`: plain, instrumented with `-X attr:prof-gen`, and with the profile that a run of the instrumented build wrote (`-X attr:prof-use=<file>`).
It prints what the profile recorded and times the third build against the first; see the [attr](@ref attr) plugin for what the profile is used for.

```sh
scripts/pgo.py examples/pgo/kernel.mim                      # a program with its own main
scripts/pgo.py examples/pgo/mixed.mim --mim-flags "-p opt -p ll" --link examples/pgo/mixed_main.c \
    --cflags "-O2 -lm" --train "8 256 1000 20" -- 8 256 1000 10000
```

`--train ARGS` gives the arguments of a training run and is repeatable; the arguments after `--` are those of the timed runs.
The instrumented build links the counters from `<build>/lib/mim/rt/attr_rt.ll`.

### Native Backends at Small Register Counts {#mach_ksweep}

Most bugs in the x86 register allocator only show when it has to spill.
`--param x86_k=<n>` makes lit compile every `-p x86 … -X x86:o=` RUN line with `-X x86:k=<n>`, so each test's expected exit codes check the spiller at that register count; on an x86 host it also applies to the `-p %native … -X %native:o=` RUN lines that the shared backend tests use.
`--param arm_k=<n>` does the same for `arm` on an AArch64 host.
`scripts/mach_ksweep.sh` runs the whole allowlist that way, with the host's backend:

```sh
scripts/mach_ksweep.sh                # k = 2, 3, 4, 6
scripts/mach_ksweep.sh -k 3 regex/    # one k, some tests
```

Keep `-p x86 -X x86:o=` or `-p %native -X %native:o=` adjacent in new RUN lines so the parameter finds them.

### AArch64 under QEMU {#qemu}

The native legs of the shared backend tests (`%if native %{ … %}`) run on the host's backend.
`--param qemu=arm` runs them on `arm` instead, on any host, under `qemu-aarch64`; it is off by default and needs `qemu-aarch64` (user mode), `clang`, and `ld.lld`, but no AArch64 sysroot:

```sh
scripts/lit.sh --param qemu=arm                    # the whole suite, native legs on arm
cmake --build build --target lit-qemu              # the same through CMake
scripts/mach_ksweep.sh --qemu -k "3 4"             # arm at small k
```

The legs link statically against the freestanding `lit/qemu_rt.c` (`_start`, `strlen`, `atoi`, a bump `malloc`), so a leg that needs libm is `%if native-libm` and is skipped there.

### Claude Code Skills {#skills}

`.claude/skills/` holds project skills for [Claude Code](https://claude.com/claude-code) that encode the workflows above; invoke them as `/<name>` or let the agent pick them up:

| Skill          | Does                                                                                                   |
| -------------- | ------------------------------------------------------------------------------------------------------ |
| `verify`       | maps a diff to the checks it needs (lit, unit tests, oracles, `test-py`, k-sweep, perf) and runs them |
| `new-lit-test` | writes a lit test in the right shape, stages, runs, and mutation-checks it                            |
| `x86-status`   | brings `src/mim/plug/x86/AGENTS.md`, the backend's design and status, in line with the code            |
| `sync-syntax`  | propagates a surface-syntax change to the language reference, editors, and grammars                    |

Agent instructions live in `AGENTS.md` at the root and in the subdirectories that need their own; each has a `CLAUDE.md` next to it that imports it.

## Coding Style

### C++ Style

Use the following coding conventions:

- Class/type names use `CamelCase`.
- Constants defined in an `enum` or via `static const` use `Camel_Snake_Case`.
- Macro names use `SNAKE_IN_ALL_CAPS`.
- Everything else - variables, functions, etc. - uses `snake_case`.
- Use a trailing underscore for `private_or_protected_member_variables_`.
- Methods/functions that return a `bool` should be prefixed with `is_`.
- Methods/functions that return a `std::optional` or a pointer that may be `nullptr` should be prefixed with `isa_`.
- Do **not** do this for a `public_member_variable`.
- Use `struct` for [plain old data](https://en.cppreference.com/w/cpp/named_req/PODType).
- Use `class` for everything else.
- Prefer `// C++-style comments` over `/* C-style comments */`.
- Use `#pragma once` as the include guard for headers.
- Order visibility groups like this:
  1. `public`
  2. `protected`
  3. `private`

#### Include Style {#includes}

Use `#include "..."` for headers that belong to the artifact you are currently building and `#include <...>` for everything you link against - including external dependencies such as [ankerl](https://github.com/martinus/unordered_dense), [fe](https://github.com/leissa/fe), and the standard library.

The artifact a file belongs to - and hence the prefix of its own headers - follows from its path:

| Path                                           | Artifact               | Own headers        |
| ---------------------------------------------- | ---------------------- | ------------------ |
| `src/mim/...`, `include/mim/...`               | `libmim`               | `"mim/..."`        |
| `src/automaton/...`, `include/automaton/...`   | `libautomaton`         | `"automaton/..."`  |
| `src/pbqp/...`, `include/pbqp/...`             | `libpbqp`              | `"pbqp/..."`       |
| `src/mim/plug/X/...`, `include/mim/plug/X/...` | plugin `X`             | `"mim/plug/X/..."` |
| `extra/X/...`                                  | out-of-tree plugin `X` | `"mim/plug/X/..."` |
| `src/mim/cli/...`                              | the `mim` CLI          | -                  |
| `test/...`                                     | the unit tests         | -                  |
| `py/bindings/...`                              | the Python bindings    | -                  |

The last three link against `libmim` but do not ship headers of their own, so they use `<...>` throughout.
A plugin is a separate build artifact as well, so for a plugin `X`:

```cpp
#include <cstdlib> // standard library

#include <ankerl/unordered_dense.h> // other external dependencies
#include <fe/assert.h>

#include <mim/world.h> // libmim

#include <mim/plug/mem/mem.h> // another plugin

#include "mim/plug/X/autogen.h" // the plugin itself
#include "mim/plug/X/X.h"
```

The generated `autogen.h` counts as part of the plugin, while another plugin's `autogen.h` does not.

The main upshot is that in-tree plugins in `src/mim/plug/X` and out-of-tree plugins in `extra/X` spell their includes in exactly the same way.
Hence, `scripts/extract_plugin.py` can move a plugin out of the tree without touching a single `#include`, and an in-tree plugin exercises the same public header surface that an external plugin sees.

This is checked by `scripts/check_includes.py`, which is also wired up as a [pre-commit](https://pre-commit.com/) hook:

```sh
./scripts/check_includes.py          # check all sources
./scripts/check_includes.py --fix    # rewrite offending includes in place
```

@note `--fix` only changes `"..."` to `<...>` and vice versa.
Since the two forms belong to different include groups, run `pre-commit run clang-format --files <fixed files>` afterwards to regroup them.
Only path-qualified includes are checked, so a plain `#include "foo.h"` next to the including file is always fine.

#### Doxygen Style

- Use `///` for Doxygen comments.
- Use [Markdown-style](https://doxygen.nl/manual/markdown.html) Doxygen comments.
- Group related functions, methods, etc. via [named member groups](https://www.doxygen.nl/manual/grouping.html#memgroup).
- Capitalize the group name unless it is directly named after a method.

For all the smaller details such as indentation width, use [clang-format](https://clang.llvm.org/docs/ClangFormat.html) and the provided `.clang-format` file in the repository root.

To run `clang-format` automatically on changed files, install the provided [pre-commit](https://pre-commit.com/) hook:

```sh
pre-commit install
```

You can also [disable clang-format for a piece of code](https://clang.llvm.org/docs/ClangFormatStyleOptions.html#disabling-formatting-on-a-piece-of-code) when necessary.
Depending on your editor, the [Vim integration](https://clang.llvm.org/docs/ClangFormat.html#vim-integration) and similar plugins may also be useful.

### Example

Here is a small header that follows the conventions above:

```cpp
#pragma once

namespace mim {

/// This is a cool class.
class Foo {
public:
    Foo(int foo, int bar)
        : foo_(foo)
        , bar_(bar) {}

    /// @name Getters
    ///@{
    int foo() const { return foo_; }
    int bar() const { return bar_; }
    ///@}

private:
    int foo_;
    int bar_;
};

} // namespace mim
```

### CMake Style

- Use 4 spaces for one indentation level.
- Prefer lowercase CMake commands such as `set`, `if`, `foreach`, and `add_subdirectory`.
- Use uppercase names for project-specific CMake variables and options such as `MIM_BUILD_DOCS` or `MIM_PLUGINS`.
- For longer CMake calls, put arguments on separate indented lines instead of cramming everything onto one line.

### Markdown Style

- Use one sentence per line in Markdown prose.
- Do not hard-wrap Markdown text to 80 columns.

<!-- Keep the invisible separator in `M⁠im` so Doxygen does not link this heading to the `mim` namespace in the TOC. -->

### M⁠im Coding Style

- Prefer the primary UTF-8 surface syntax over ASCII-only spellings when writing Mim code and tests.
- Prefer 4 spaces for one indentation level, but aligned layouts may use different spacing when that makes the code clearer.
- Write callable declarations with parenthesized domain groups, for example `lam foo (x: X) (y: Y): Z = ...`.
- Prefer group patterns `lam foo (a b c: T)` over `lam foo (a: T, b: T, c: T)`
- Separate curried domain groups with a space, and write the return type as `): Z`, with no space before `:` and one space after it.
- Use spaces after commas in lists and groups: `a, b, c`.
- Write binder ascriptions as `x: X`, but keep literal and bottom ascriptions tight: `23:T`.
- Use `snake_case` for value-level names such as functions, lambdas, binders, local lets, and pattern-bound values.
- Use `CamelCase` for type-level names such as types and type constructors.

### Syntax Highlighting

- [Mim (Neo)Vim Plugin](https://github.com/mimir/vim-mim): Vim syntax highlighting and abbreviations for Unicode chars.
- [Tree Sitter Mim](https://github.com/mimir/tree-sitter-mim): Neovim syntax highlighting (can be used in combination with the Vim plugin).
- [Helix fork](https://github.com/amaebel/helix) of the tree sitter repo above.

## Debugging

The [Testing](@ref testing) section above already provides some debugging tips.
This section has more information about this topic.

**See also:**

- [Command-Line Reference](@ref cli)
- [GDB: A quick guide to make your debugging easier](https://johnnysswlab.com/gdb-a-quick-guide-to-make-your-debugging-easier/)
- [Advanced GDB Usage](https://interrupt.memfault.com/blog/advanced-gdb)
- [Debugging with GDB](https://sourceware.org/gdb/current/onlinedocs/gdb.html/)

### Dumping

You can directly invoke several MimIR dump helpers from within GDB, for example:

- [`mim::Def::dump`](@ref mim::Def::dump),
- [`mim::Def::write`](@ref mim::Def::write),
- [`mim::World::dump`](@ref mim::World::dump),
- [`mim::World::write`](@ref mim::World::write), ...

```gdb
(gdb) call def->dump()
(gdb) call def->dump(0)
(gdb) call def->dump(2)
(gdb) call world().write("out.mim")
```

In particular, note the different output levels of [`mim::Def::dump`](@ref mim::Def::dump).

You can also tweak the output behavior directly from within GDB by changing [`mim::World::flags`](@ref mim::World::flags) or [`mim::World::log`](@ref mim::World::log):

```gdb
(gdb) call world().flags().mim_typed_let = 1
(gdb) call world().log.max_level_ = 4
```

Another useful trick is to recover a `Def*` from a [`mim::Def::gid`](@ref mim::Def::gid) via [`mim::World::gid2def`](@ref mim::World::gid2def):

```gdb
(gdb) p world().gid2def(123)
$1 = ...
(gdb) call $1->dump()
```

### Displaying DOT Graphs

`scripts/xdot.gdb` provides custom GDB commands to generate a [DOT](https://graphviz.org/) graph and display it with [xdot](https://github.com/jrfonseca/xdot.py).

To enable it, source `scripts/xdot.gdb` from your `~/.gdbinit`:

```gdb
source ~/mimir/scripts/xdot.gdb
```

Here is the `xdot` GDB command in action:

![cgdb session using xdot](gdb-xdot.png)

\include "xdot-help.gdb"

### Conditional Breakpoints

Often, you will want to inspect a specific [`mim::Def`](@ref mim::Def) at a particular point in the program.
[Conditional breakpoints](https://ftp.gnu.org/old-gnu/Manuals/gdb/html_node/gdb_33.html) are very handy for this.

For example, the following command breaks if the [`mim::Def::gid`](@ref mim::Def::gid) of variable `def` is `42` at source location `foo.cpp:23`:

```gdb
break foo.cpp:23 if def->gid() == 42
```

### Catching Exceptions

For several things, such as errors in the Mim frontend, MimIR uses C++ exceptions for error handling.
To stop when an exception is thrown, use:

```gdb
catch throw
```

### Valgrind & GDB

If you run into memory-related problems, it can be useful to run the program with [Valgrind's GDB server](https://valgrind.org/docs/manual/manual-core-adv.html).

Launch the test binary like this:

```sh
valgrind --vgdb=yes --vgdb-error=0 build/bin/mim-test
```

and then follow the instructions printed by Valgrind.

### Logging {#logging}

Each `-V` raises the log level by one; MimIR logs to `stderr`:

| Flag     | `fe::Log::Level` |
| -------- | ---------------- |
| _none_   | `Error`          |
| `-V`     | `Warn`           |
| `-VV`    | `Info`           |
| `-VVV`   | `Verbose`        |
| `-VVVV`  | `Debug`          |
| `-VVVVV` | `Trace`          |

`Debug` and `Trace` output only exists in a `Debug` build.

### Triggering Breakpoints

You can tell `mim` to trigger a breakpoint when certain events happen:

```sh
mim test.mim -b 1234            # Break if the node with gid 1234 is created.
mim test.mim -w 1234            # Break if the node with gid 1234 sets one of its operands.
mim test.mim --break-on-alpha   # Break if a check for alpha-equivalence fails.
```

See the [Command-Line Reference](@ref cli) for the full list of flags.

### Profiling {#profiling}

If a compilation is taking longer than expected, use `--profile` to find out which [`mim::Phase`](@ref mim::Phase) is responsible.
It measures wall-clock time spent in each phase and reports it via `--output-profile <file>` (or `-` for stdout) in one of three formats:

```sh
mim test.mim --profile summary                      # Flat table aggregated by phase name, sorted by total time.
mim test.mim --profile tree                         # Indented tree that preserves phase nesting/order.
mim test.mim --profile trace --output-profile trace.json
```

Once `--profile` has enabled profiling, `--output-profile` defaults to `-`; conversely, `--output-profile <file>` alone implies `--profile trace`.
An unknown `<mode>` is an error.

The `trace` format dumps [Chrome Trace Event Format](https://docs.google.com/document/d/1CvAClvFfyA5R-PhYUmn5OOQtYMH4h6I0nSsKchNAySU) JSON.
Load the resulting file into `chrome://tracing` (see the [official guide](https://www.chromium.org/developers/how-tos/trace-event-profiling-tool/)), into [Perfetto](https://ui.perfetto.dev/), or into [speedscope](https://www.speedscope.app/) to inspect it as a timeline.

See `fe::Profiler` in the `fe` submodule for implementation details.

<div class="section_buttons">

| Previous                               |                    Next |
| :------------------------------------- | ----------------------: |
| [Mim Language Reference](@ref langref) | [Plugins](@ref plugins) |

</div>
