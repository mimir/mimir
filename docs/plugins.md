# Plugins {#plugins}

[TOC]

A plugin consists of two halves with the same name: a `<plugin>.mim` file that declares the public annexes and a shared library that registers the runtime behavior.
The [demo](@ref demo) plugin is the worked example below and also the template from which [`new_plugin.py`](@ref plugin_new) creates every new plugin.
It uses our custom [`add_mim_plugin`](@ref add_mim_plugin_cmake) CMake command.

Plugin names may only contain letters, digits, and underscores, and are limited to 16 characters.

## Walkthrough: the demo Plugin {#plugin_walkthrough}

The [demo](@ref demo) plugin adds `min` and `max` on natural numbers.
It consists of six checked-in files:

- `src/mim/plug/demo/CMakeLists.txt` — a single `add_mim_plugin` call
- `src/mim/plug/demo/demo.mim` — the public annex surface
- `include/mim/plug/demo/demo.h` — the public header
- `src/mim/plug/demo/demo.cpp` — the plugin's entry point
- `src/mim/plug/demo/normalizers.cpp` — the normalizer
- `lit/demo/minmax.mim` — the test

To follow along with a plugin of your own, create one with `./scripts/new_plugin.py <name> --extra`: it starts as a renamed copy of these files in `extra/<name>/`; see [Create a Plugin](@ref plugin_new).

### Declaring Axioms

**`CMakeLists.txt`**:

\include "src/mim/plug/demo/CMakeLists.txt"

`GROUP` files the plugin in the sidebar and the [Plugin Overview](@ref plugin_overview); see [below](@ref plugin_groups).

**`demo.mim`**:

\include "src/mim/plug/demo/demo.mim"

`axm minmax.(min, max)` declares two axioms at once, `demo.minmax.min` and `demo.minmax.max`, sharing one type and one normalizer, `normalize_minmax`.
Doc comments (`///`) are ordinary Doxygen-flavored Markdown (headings, `[TOC]`, `@see`, ...); everything else is plain Mim syntax declaring the annexes themselves.
Building the plugin auto-generates a C++ header and a Python module from this very file, and turns its doc comments into the plugin's Doxygen page — see [Generated Interfaces](@ref plugin_codegen) below, since this applies to every plugin, not just `demo`.

\anchor demo_h
**`demo.h`**:

\include "include/mim/plug/demo/demo.h"

It is a header, not a translation unit of its own: `demo.cpp` and `normalizers.cpp` `#include` it, and it in turn `#include`s the generated header it wraps.
See [Generated Header](@ref plugin_h) below for why it is just this two-line indirection.

### The Entry Point

**`demo.cpp`**:

\include "src/mim/plug/demo/demo.cpp"

`MIM_PLUGIN_ENTRY` defines the single entry point [`Driver`](@ref mim::Driver) looks up when a `plugin demo;` directive or `-p demo` loads the plugin - via `dlopen`/`dlsym`, or from a table of the plugins linked in when `MIM_STATIC_PLUGINS` is set.
It takes the plugin's name because a static build gives each plugin its own symbol; a shared one always yields `mim_get_plugin`.
It returns a [`mim::Plugin`](@ref mim::Plugin) record: the plugin's name, the `MIM_VERSION` it was built against (checked against the loading `mim` binary), the `register_normalizers` function that `normalizers.cpp` defined via `MIM_demo_NORMALIZER_IMPL`, an optional phase-registration callback, the [`-X` arguments](@ref mim::PluginArg) and [environment variables](@ref mim::PluginEnv) it reads, and the [symbols](@ref mim::PluginSym) it offers to other plugins.
It is a POD, so every field must be spelled out - `{}` for the ones a Plugin does not use.
The [CLI reference](@ref cli) generates a table per plugin from those two lists - [arguments](@ref clipluginargs) and [environment variables](@ref clipluginenv) - and links it with the plugin's page.

### The Normalizer

**`normalizers.cpp`**:

\include "src/mim/plug/demo/normalizers.cpp"

MimIR calls `normalize_minmax` whenever it builds an application of either axiom, so these rules apply everywhere, without a separate pass:

- `a == b` compares pointers, which suffices because MimIR [hash-conses](@ref mut) immutable nodes: equal expressions are the same node.
- [`Def::commute`](@ref mim::Def::commute) puts the arguments of a commutative operation in a canonical order, with a literal on the right, so `min (x, y)` and `min (y, x)` become one node.
- Two literals fold to a literal, and `0` is neutral for `max` and absorbing for `min`.
- [`World::raw_app`](@ref mim::World::raw_app) builds the application with the reordered arguments.

Normalizers usually obtain the owning [`World`](@ref mim::World) from one of their arguments — here `type->world()` — and build the replacement directly in that world, without ever materializing the [`App`](@ref mim::App) node it replaces.
If a normalizer cannot do anything meaningful, it should return `{}`/`nullptr`: [`World::app`](@ref mim::World::app) treats a null return as "give up" and falls back to constructing the real `App` node from the original arguments instead.
The macro `MIM_demo_NORMALIZER_IMPL` stems from the generated header (see [below](@ref plugin_codegen)) and expands into a full definition of `register_normalizers`, wiring `normalize_minmax` up under the mangled id of each subtag.

### Testing

**`lit/demo/minmax.mim`**:

\include "lit/demo/minmax.mim"

`refly.struc.e (a, b)` is a static assertion: it fails while the graph is built unless `a` and `b` end up as the same node.
The assertions on literals check constant folding, and the ones inside `f` check the symbolic rules on the variables `x` and `y`.
So the file compiling at all is the test; the `RUN:` line adds it to the lit suite and checks the output shown below.

```sh
cd lit && ../scripts/probe.sh demo/minmax.mim
```

Comment out `if (a == b) return a;` and rebuild to watch it fail:

```text
lit/demo/minmax.mim:11:13-11:53: error: '_981' and 'x' not structural-equivalent
```

### The Result

```sh
build/bin/mim lit/demo/minmax.mim -o -
```

```mim
plugin core;
import compile;
plugin demo;
plugin refly;

extern lam f (_: Nat, _: Nat) as _1: Nat =
    demo.minmax.max _1;
```

The assertions are gone, since they only returned their argument.
And `max (y, x)` turned into `max _1`: commuting the arguments to `(x, y)` rebuilt exactly the tuple of `f`'s parameters, so MimIR passes `f`'s variable along as a whole.
`--output-dot demo.dot` draws the same program as a graph; see [Reading the graphs](@ref mimir_reading_graphs).
A natural next step is a [phase](@ref phases) that lowers `demo.minmax` to `core.select`, so that backends need not know about it.

## Generated Interfaces {#plugin_codegen}

Every plugin's `<plugin>.mim` file is also machine-readable input to `mim` itself:
the switches `--output-h`, `--output-py`, and `--output-md` turn it into, respectively, a C++ header, a Python `IntEnum` module, and a Markdown documentation page.
MimIR's custom CMake command [`add_mim_plugin`](@ref add_mim_plugin_cmake) runs the freshly built `mim` binary over it once, in `--bootstrap` mode (which makes `plugin` directives behave as plain `import`s instead of `dlopen`ing other plugins that may not exist yet at header-generation time), asking for all three outputs in one invocation:

```sh
mim demo.mim --bootstrap \
    --output-h  build/include/mim/plug/demo/autogen.h \
    --output-py build/py/mim/_plugins/demo.py \
    --output-md build/docs/plug/demo.md
```

This happens automatically as part of the normal build — plugin authors never invoke this by hand.
See the [CLI reference](@ref cli) for the flags themselves.

### Generated Header {#plugin_h}

The switch `--output-h` walks the plugin's annexes after name binding and writes `include/mim/plug/<plugin>/autogen.h` into the build tree.
For `demo`, that's:

\include "include/mim/plug/demo/autogen.h"

For each annex tag it emits an `enum class <tag>` of its subtags and aliases (here `minmax` with `min` and `max`) and, for a tag with subtags, the array `<tag>_subs` of their names by index, a forward declaration of the tag's normalizer matching [`mim::NormalizeFn`](@ref mim::NormalizeFn)'s `(type, callee, arg) -> const Def*` signature, and — once per plugin — a `register_normalizers` declaration plus the `MIM_<plugin>_NORMALIZER_IMPL` macro that defines it, wiring every axiom's normalizer into the `Normalizers` map under its mangled `Annex::base<Tag>()` id.
For an axiom with implicit arguments that the types of its explicit ones determine, it also specializes `mim::Implicits`, which spares `World::call` the unification.
The `Annex::Base`/`Annex::Num` template specializations outside the plugin's namespace are implementation plumbing and are hidden from Doxygen via `#ifndef DOXYGEN`.

This generated header is never checked in and never included directly.
Instead, each plugin checks in a thin wrapper at `include/mim/plug/<plugin>/<plugin>.h` that plugin sources `#include` — [`demo.h`](@ref demo_h), shown above, is exactly that wrapper.

Larger plugins (e.g. [core](@ref core), [mem](@ref mem), [tensor](@ref tensor)) follow the same wrapper pattern but add hand-written declarations around the `#include`, so plugin authors can extend the generated boilerplate without editing generated code.
`add_mim_plugin`'s `INSTALL` option installs `autogen.h` itself (not the wrapper) into `<prefix>/include/mim/plug/<plugin>/` for out-of-tree consumers.

### Generated Python Module

The switch `--output-py` emits the same information as an `IntEnum`, for tooling written in Python:

\include "demo.py"

A tag with subtags gets its own `_<plugin>_<tag>(IntEnum)` class (later aliased as `<plugin>.<tag>`) instead of a plain member.
This is the `mim.plug.<plugin>` module the Python bindings re-export; see [Loading Plugins](@ref pyplugins) in the [Python Bindings](@ref python) guide for `world.annex(...)`/`world.call(...)` from Python.

### Generated Markdown Page

The switch `--output-md` works differently from `-h`/`-py`: rather than being derived from the bound AST, it is streamed straight out of the lexer while it scans `<plugin>.mim`.
Text inside `///` doc comments (ordinary Markdown, including Doxygen commands like `[TOC]` and `@see`) is copied through verbatim; every stretch of actual Mim syntax between comments is wrapped in a fenced ` ``` ` code block.
The result for `demo.mim` is written to `docs/plug/demo.md` in the build tree:

\include "plug/demo.md"

`docs/Doxyfile.in`'s `INPUT` includes that build-tree `docs/plug` directory, so Doxygen picks up every plugin's generated `.md` file directly as a documentation page, anchored at whatever `{#...}` id the plugin's leading doc comment declares (`{#demo}` here — the same anchor used by `@ref demo` elsewhere in the docs).
\anchor plugin_groups
`add_mim_plugin`'s `GROUP` files the plugin under *Basics*, *Domains*, *Pipeline and Lowering*, *Backends*, *Bootstrapping* (the default for [bootstrapping plugins](@ref bootstrap_plugins)), *Examples*, or (the default otherwise) *Other* in the sidebar and in the [Plugin Overview](@ref plugin_overview).
The overview summarizes each plugin with the first line of prose below the title of its `.mim` documentation, so keep that line a one-sentence summary.
Writing good `///` doc comments in a plugin's `.mim` file is therefore both the axiom documentation and the plugin's Doxygen page — there is no separate place to describe a plugin's annexes.

## Plugin Registry

The [MimIR Plugin Registry](https://mimir.github.io/plugins) is the central hub for discovering, sharing, and maintaining third-party MimIR plugins.
The registry lists available plugins and provides guidance on how to discover and use them.
If you've created a plugin you'd like to share with the community, please consider submitting it to the registry.

## Create a Plugin {#plugin_new}

Every new plugin starts as a renamed copy of [demo](@ref demo): replace its `minmax` axioms, normalizer, and test with your own, and add a `GROUP`.

### In-Tree

Create a new in-tree plugin `foobar` based on the [demo](@ref demo) plugin:

```sh
./scripts/new_plugin.py foobar
```

The script also supports `-h`/`--help` and prints the same usage text when called incorrectly.

By default, the script creates an in-tree plugin and updates `src/mim/plug/CMakeLists.txt`.
The generated files are:

- `src/mim/plug/<plugin>/<plugin>.mim`
- `src/mim/plug/<plugin>/CMakeLists.txt`
- `src/mim/plug/<plugin>/<plugin>.cpp`
- `src/mim/plug/<plugin>/normalizers.cpp`
- `include/mim/plug/<plugin>/<plugin>.h`
- `lit/<plugin>/minmax.mim`

### Third-Party

To create a self-contained third-party plugin repository in `extra/`, use:

```sh
./scripts/new_plugin.py foobar --extra
```

This creates `extra/<plugin>/` with:

- `<plugin>.mim`
- `CMakeLists.txt`
- `src/<plugin>.cpp`
- `src/normalizers.cpp`
- `include/mim/plug/<plugin>/<plugin>.h`
- `lit/minmax.mim`
- `.github/workflows/{linux,macos,windows}.yml` — GitHub Actions CI/CD workflows

In `--extra` mode, the script also:

- Initializes a new Git repository for the plugin
- Generates GitHub Actions workflows that automatically build and test the plugin against the main MimIR repository
- Patches workflow configurations to clone the main repository as the parent and the plugin as a submodule in `extra/<plugin>`

#### Third-Party Plugin Discovery {#extra_plugins}

@see [`extra/README.md`](https://github.com/mimir/mimir/blob/master/extra/README.md)

If you clone a plugin repository into `extra/`, MimIR picks it up automatically during configuration when the repository contains a `CMakeLists.txt` as a direct child of `extra/`.

- If it also contains `lit/*.mim` tests, they are picked up automatically by the main `lit` target as well.
- If it also contains `test/*.cpp` unit tests, they are built as `mim-<plugin>-test` and picked up automatically by `ctest` and the `test-all` target as well.

## Bootstrapping Plugins {#bootstrap_plugins}

A plugin that only the build loads passes `BOOTSTRAP` to [`add_mim_plugin`](@ref add_mim_plugin_cmake):

```cmake
add_mim_plugin(x86_isel
    BOOTSTRAP
    SOURCES
        x86_isel.cpp
        gen.cpp
)
```

Such a plugin is built and documented like any other, but it is not installed and not linked into a `MIM_STATIC_PLUGINS` binary; the documentation lists it under *Bootstrapping*.
The instruction-selection rules of the native backends, `x86_isel` and `arm_isel`, and `mach_isel`, on which both build, are build-only plugins: they generate the tables that `x86` and `arm` compile in, and the compiler itself never loads them.

## Extract an Existing In-Tree Plugin

To move an existing in-tree plugin into `extra/foobar`, use:

```sh
./scripts/extract_plugin.py foobar
```

This moves:

- `src/mim/plug/<plugin>/` into `extra/<plugin>/`
- `include/mim/plug/<plugin>/` into `extra/<plugin>/include/...`
- `lit/<plugin>/` into `extra/<plugin>/lit/`

It also:

- Rewrites the extracted `CMakeLists.txt` for out-of-tree use
- Removes the plugin from the in-tree plugin list so it is picked up through `extra/` instead
- Generates GitHub Actions workflows that automatically build and test the extracted plugin against the main MimIR repository

The extracted plugin is staged with `git add` but not committed, allowing you to review the changes before committing.

## Standalone Third-Party Builds

After installing MimIR, a third-party plugin only needs to find the `mim` package.
For example, a plugin called `foo` can be set up like this:

```cmake
cmake_minimum_required(VERSION 3.25 FATAL_ERROR)
project(foo)

if(NOT COMMAND add_mim_plugin)
    find_package(mim REQUIRED)
endif()

add_mim_plugin(foo
    SOURCES
        src/foo.cpp
        src/normalizers.cpp
)
```

Configure the project standalone with:

```sh
cmake .. -Dmim_DIR=<MIM_INSTALL_PREFIX>/lib/cmake/mim
```

The authoritative reference for `add_mim_plugin` itself lives in [`cmake/Mim.cmake`](@ref add_mim_plugin_cmake).

## Runtime Wrappers {#plugin_runtime}

Backends such as [`ll`](@ref ll) sometimes need to emit calls to functionality that is awkward or brittle to express as hand-written LLVM IR — for example libc helpers, or complex argument setup for vendor APIs.
Instead of emitting the implementation inline, a backend can offload it to a small C _wrapper_ that is compiled to LLVM IR by `clang` and pulled into the output.
This keeps the backend focused on emitting LLVM and lets `clang` deal with platform- and version-specific details.

The [`add_mim_runtime`](@ref add_mim_runtime_cmake) CMake command compiles a plugin's C wrapper sources to textual LLVM IR:

```cmake
add_mim_plugin(foo
    SOURCES
        src/foo.cpp
)

add_mim_runtime(foo
    SOURCES
        rt/foo_rt.c
    INSTALL
)
```

All sources are merged into a single module `<libdir>/mim/rt/<plugin>_rt.ll` (next to the plugins) and, with `INSTALL`, installed alongside them — one runtime module per plugin, addressable by a well-known name no matter how many `.c` files it is split into.
This step is optional: it requires `clang` (discovered as `MIM_CLANG`; merging multiple sources additionally needs `llvm-link`) and is skipped when `clang` is unavailable or `MIM_BUILD_LL_RUNTIME` is `OFF`.

The [`ll`](@ref ll) backend locates such a runtime module via the driver's [search paths](@ref cli) and either embeds it into or links it with its emitted module, selected via [`-X ll:rt=embed`](@ref xarg_ll) (default) or `-X ll:rt=extern`.
The in-tree examples are `src/mim/plug/ll/rt/mim_rt.c`, which provides `@mim_jmpbuf_size` for `clos.alloc_jmpbuf`, and `src/mim/plug/nvptx/rt/mim_cuda_rt.c`, whose `@mim_cu_check` performs the `nvptx` backend's CUDA driver-API error handling.
The `nvptx` backend reuses the very same [`load_rt_module`](@ref mim::plug::ll::Emitter::load_rt_module) helper as `ll`, differing only in the runtime module it names.

The authoritative reference for `add_mim_runtime` lives in [`cmake/Mim.cmake`](@ref add_mim_runtime_cmake).

<div class="section_buttons">

| Previous                  |                        Next |
| :------------------------ | --------------------------: |
| [Glossary](@ref glossary) | [Developer Guide](@ref dev) |

</div>
