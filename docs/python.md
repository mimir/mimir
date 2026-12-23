# Python Bindings {#python}

[TOC]

MimIR ships a Python package called `mim`.
Its binding code is generated directly from the C++ headers via [nanobind](https://nanobind.readthedocs.io/) (see [Extending the Bindings](#python_extending)), so it mirrors a large portion of the C++ API rather than a hand-picked subset, with a small Python layer on top for convenience.
Because the surface is generated, it stays close to the C++ API by construction.
Names such as `lit_i8`, `type_i32`, `arr`, `mut_con`, and `optimize` are exposed with the same spelling you see in the C++ code.
You have to enable `MIM_BUILD_PYTHON` (default) during configuration for Python support.
The binding generator runs on the clang Python bindings (`clang.cindex`) of the Python CMake finds, so install them first: e.g. `clang` on Arch, `python3-clang-<N>` on Debian/Ubuntu, or `pip install libclang`.
The build fetches nothing.
It stages the package in `build/python`, so point `PYTHONPATH` there to import `mim` from the build tree:

```sh
export PYTHONPATH=build/python
python -c 'import mim; print(mim.Driver)'
```

`cmake --install` puts the package into the Python `site-packages` below the install prefix; `MIM_PY_INSTALL_DIR` overrides that location.

Run the Python test suite (requires `pytest`) with:

```sh
cmake --build build --target test-py
```

## Package Layout

The public entry point is:

```python
import mim
```

Internally, the package consists of a few layers:

- `_mim`: the compiled nanobind extension module (its C++ sources are generated at build time, see [Extending the Bindings](#python_extending)),
- `mim`: the public Python package that re-exports `_mim` and adds helper functions,
- `mim.plug.<name>`: generated plugin enum facades, for example `mim.plug.core`,

The package also ships `.pyi` stubs, so editors and type checkers can see the exported binding surface.

## First Steps

The usual entry point is [`Driver`](@ref mim::Driver), just like in C++:

```python
import mim

driver = mim.Driver()
world = driver.world()

i8 = world.type_i8()
lit = world.lit_i8(7)

assert isinstance(lit, mim.Def)
assert lit.world() is world
```

`Def` objects are lightweight handles into the current [`World`](@ref mim::World).
The bindings currently expose a few frequently used helpers:

```python
m = world.mut_con([world.type_bool(), world.type_i8()]).set("pair")
var = m.var()

first = var.proj(0)
again = var[0]
typed = var[2, 0]
parts = var.projs(2)
```

So the Python surface follows the same “named IR handle” model as the C++ API rather than copying nodes into Python-owned objects.

## Loading Plugins {#pyplugins}

Runtime plugins are still discovered the same way as in C++.
`Driver()` usually picks up the in-tree plugin build directory automatically, including from the staged Python package.
Use `add_plugin_path(...)` only when you want to load plugins from an extra directory;
`add_import_path(...)` and `add_prefix_path(...)` add an import directory and an install prefix respectively:

```python
import mim

driver = mim.Driver()
driver.load_plugins(["core"])
world = driver.world()
```

The package also stages generated Python enums for in-tree plugins.
Those are re-exported as `mim.plug.<name>` modules:

```python
import mim.plug.core as core

bit_and = world.annex(core.bit2.and_)
```

For plugin calls, the convenience helper `World.call(...)` is the nicest entry point:
It is designed around these generated plugin enums and folds each Python argument or argument list into `implicit_app` calls:

```python
import mim.plug.regex as regex

driver.load_plugins(["core", "compile", "regex", "opt"])
expr = world.call(regex.any)
```

If you need finer control, call `world.annex(...)`, `world.implicit_app(...)`, or `world.app(...)` directly.

## Error Handling Helpers

The top-level Python package adds a few small utilities for MimIR exceptions:

```python
import io
import mim

buffer = io.StringIO()

with mim.guard_mim_errors(file=buffer):
    raise mim.MIM_Error("boom")
```

Available helpers:

- `print_mim_error(exc, file=...)`
- `guard_mim_errors(...)`
- `catch_mim_errors(...)`

These are ordinary Python wrappers around the `MIM_Error` exception type exported by the binding module.

## Coverage

Because the bindings are generated straight from the C++ headers (see [Extending the Bindings](#python_extending)), the Python surface tracks the C++ API broadly rather than being a hand-picked subset.
Core types such as [`Def`](@ref mim::Def), [`World`](@ref mim::World), [`Driver`](@ref mim::Driver), and [`Lam`](@ref mim::Lam) and their public methods are exposed automatically, with the same spelling.

Typical workflows are all supported out of the box:

- constructing IR fragments directly from Python,
- loading plugins and calling generated annex enums,
- driving optimization over a [`World`](@ref mim::World) (`world.optimize()`), and
- end-to-end regex/JIT experiments (which emit LLVM IR and invoke `clang` under the hood).

The gaps are the handful of constructs libclang cannot express as a plain binding (e.g. template methods) and the members whose signature mentions a type nanobind cannot convert to a Python object (see [Bindable Types](#python_bindable)); closing either is trivial — expose the C++ method, or add a small `.nbextra` patch, as described next.

## Extending the Bindings {#python_extending}

Most of the binding code is **generated at build time** rather than written by hand.
`scripts/gen_nanobind_bindings.py` parses the C++ headers with libclang and emits one nanobind translation unit per header into `build/py/auto_bindings/`.
`py/CMakeLists.txt` holds two hand-maintained lists: the headers to wrap, and the order in which every `init_*` — generated and hand-written alike — is registered.
The module entry point (`NB_MODULE`) is generated from the second one, so its forward declarations and its calls can never disagree; keeping a new header in both lists is still up to you.

To expose more of an already-wrapped class, just add the C++ method: on the next build it is picked up automatically, provided every type in its signature is convertible (see [Bindable Types](#python_bindable)).
Adding a new header to the manifest in `py/CMakeLists.txt` wraps a new class.

Some declarations cannot be expressed by the generator: template methods (e.g. `World::app`), signatures that need translating into something Python can use at all (`Log::set` takes a `std::ostream*`, so `py/nbextra/log.nbextra` substitutes a `set_stdout()`), and overload sets whose C++ resolution differs across standard libraries (`py/nbextra/sym.nbextra` replaces `SymPool::sym`'s three overloads with a single one).
For these, drop a companion `<header-stem>.nbextra` file into `py/nbextra/` (it is picked up automatically when it exists).
An `.nbextra` file is a small patch applied to the generated unit, with bracketed sections:

- `[include]` — extra `#include` lines,
- `[class:Name]` — a `.def(...)` chain appended to that class's binding,
- `[skip:Name]` — whitespace-separated method names to drop from that class (pair with `[class:Name]` to substitute a hand-written binding),
- `[standalone]` — raw code injected after all class/enum blocks.

A `[class:Name]`/`[skip:Name]` that matches no parsed class fails the build loudly, so a stale name after a C++ rename cannot silently drop bindings.

A handful of units are still fully hand-written under `py/bindings/` (listed in `py/CMakeLists.txt`): `error.cpp` registers the `MIM_Error` exception, while `ast.cpp` and `parser.cpp` cover surface the generator does not yet handle.

### Bindable Types {#python_bindable}

A member is only generated if nanobind can convert _every_ type in its signature; otherwise it is dropped.
This matters because nanobind does not complain about the ones it cannot: the binding compiles, fails only when Python eventually calls it, and `stubgen` spells the raw C++ type into `_mim.pyi` (`std::reverse_iterator<char const*>`, `ankerl::unordered_dense::map<…>`, `fe::Dbg`) in the meantime.

Convertible are: built-in types and `const char*`; the standard containers with a nanobind caster (`std::pair`, `std::tuple`, `std::optional`, `std::function`, `std::filesystem::path`, …, for which the generator emits the matching `nanobind/stl/*.h` include); every top-level class or enum declared in a header of the manifest — those are the ones registered as Python types, so a pointer or reference to one becomes a Python object; and MimIR's own ranges (`Defs`, `DefVec`, `Vars`, `Muts`, `Span<const nat_t>`), which are copied into a `std::vector` so they arrive as a list and can be passed as one.

Everything else — `std::ostream`, ankerl containers, iterators, nested classes such as `World::State`, and any class from a header nobody wraps — makes its member disappear.
To get such a member into Python, either add its type's header to the manifest, or write a `[class:Name]` binding that translates the type into a Python-friendly one (`py/nbextra/driver.nbextra` does this for `Imports::add`, which reports a `const fs::path*`).
Every build lists the members it dropped in `build/py/log/<header-stem>.log`.

`py/tests/stubs.py` fails `test-py` if any C++ type still reaches `_mim.pyi`, e.g. from a hand-written `.nbextra` fragment or on a standard library that spells a type differently.

## Embedded Python DSL

The file `mim.plug.regex` provides a higher-level wrapper around the regex plugin in form of an embedded domain-specific language.
It builds MimIR through overloaded operators, runs optimization, emits LLVM IR, invokes `clang`, and loads the resulting shared object via `ctypes`.

\include "examples/regex.py"

`RegBuilder` loads the required plugins by default, and `pattern.jit()` returns Python callables that wrap the exported compiled functions.

<div class="section_buttons">

| Previous                               |                      Next |
| :------------------------------------- | ------------------------: |
| [Mim Command-Line Reference](@ref cli) | [Glossary](@ref glossary) |

</div>
