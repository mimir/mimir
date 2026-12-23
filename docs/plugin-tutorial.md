# Your First Plugin {#plugin_tutorial}

[TOC]

This tutorial builds a small plugin, `natx`, that adds `min` and `max` on natural numbers.
Along the way you declare axioms in Mim, give them a C++ normalizer, test them with static assertions, and look at what MimIR makes of them.
It assumes a configured and built tree; see [Building](@ref building).

MimIR ships the finished plugin as `natx`: its files are in `src/mim/plug/natx/`, `include/mim/plug/natx/`, and `lit/natx/`, and CI builds and tests them, so every listing on this page is the real thing.
To build your own copy, give it another name, say `mynatx`, and write that wherever this page says `natx`.

## 1. Create the Plugin

```sh
./scripts/new_plugin.py mynatx --extra
```

This copies the [demo](@ref demo) plugin to `extra/mynatx/`, renames it, and makes it a Git repository of its own:

```text
extra/mynatx/
├── CMakeLists.txt
├── mynatx.mim
├── include/mim/plug/mynatx/mynatx.h
├── src/mynatx.cpp
├── src/normalizers.cpp
├── lit/const.mim
└── .github/workflows/
```

Every directory under `extra/` with a `CMakeLists.txt` is [picked up](@ref extra_plugins) when you configure, and so are its lit tests.
`src/mynatx.cpp` registers the normalizers and needs no change; delete `lit/const.mim`, which tests the demo's axiom.

## 2. Declare the Axioms

Replace `mynatx.mim` with:

\include "src/mim/plug/natx/natx.mim"

`axm minmax.(min, max)` declares two axioms at once, `natx.minmax.min` and `natx.minmax.max`, with one type and one normalizer.
The `///` comments become this plugin's documentation page, and the first line of prose below the title is its summary in the [Plugin Overview](@ref plugin_overview).
Building the plugin turns this file into a C++ header with an `enum class minmax { min, max }` and the wiring for `normalize_minmax`; see [Generated Interfaces](@ref plugin_codegen).

## 3. Write the Normalizer

Replace `src/normalizers.cpp` with:

\include "src/mim/plug/natx/normalizers.cpp"

MimIR calls `normalize_minmax` whenever it builds an application of either axiom, so these rules apply everywhere, without a separate pass:

- `a == b` compares pointers, which suffices because MimIR [hash-conses](@ref mut) immutable nodes: equal expressions are the same node.
- [`Def::commute`](@ref mim::Def::commute) puts the arguments of a commutative operation in a canonical order, with a literal on the right, so `min (x, y)` and `min (y, x)` become one node.
- Two literals fold to a literal, and `0` is neutral for `max` and absorbing for `min`.
- [`World::raw_app`](@ref mim::World::raw_app) builds the application with the reordered arguments; returning `nullptr` would build it unchanged.

`MIM_natx_NORMALIZER_IMPL` comes from the generated header and registers the normalizer for both subtags.

## 4. Build

```sh
cmake --preset debug                           # discovers extra/mynatx
cmake --build build --target mim_mynatx
```

## 5. Test

Add `lit/minmax.mim`:

\include "lit/natx/minmax.mim"

`refly.struc.e (a, b)` is a static assertion: it fails while the graph is built unless `a` and `b` end up as the same node.
The assertions on literals check constant folding, and the ones inside `f` check the symbolic rules on the variables `x` and `y`.
So the file compiling at all is the test; the `RUN:` line adds it to the lit suite and checks the output shown in the next step.

```sh
cd lit && ../scripts/probe.sh natx/minmax.mim                # the in-tree natx
cd lit && ../scripts/probe.sh extra/mynatx/lit/minmax.mim    # your copy
```

Comment out `if (a == b) return a;` and rebuild to watch it fail:

```text
lit/natx/minmax.mim:11:13-11:53: error: '_981' and 'x' not structural-equivalent
```

## 6. Look at the Result

```sh
build/bin/mim lit/natx/minmax.mim -o -
```

```mim
plugin core;
import compile;
plugin natx;
plugin refly;

extern lam f (_: Nat, _: Nat) as _1: Nat =
    natx.minmax.max _1;
```

The assertions are gone, since they only returned their argument.
And `max (y, x)` turned into `max _1`: commuting the arguments to `(x, y)` rebuilt exactly the tuple of `f`'s parameters, so MimIR passes `f`'s variable along as a whole.
`--output-dot natx.dot` draws the same program as a graph; see [Reading the graphs](@ref mimir_reading_graphs).

## Where to Go Next

- Lower `natx.minmax` to `core.select` with a [phase](@ref phases), so that backends need not know about it.
- Learn the rest of the plugin machinery — phases, `-X` arguments, runtime wrappers — in [Writing Plugins](@ref plugins).
- Push `extra/mynatx` to a repository of its own: `new_plugin.py` already generated CI workflows that build it against MimIR.
