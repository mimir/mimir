# MimIR Language Server {#lsp}

[TOC]

`mim-lsp` shows Mim compiler errors and warnings in any editor with language-server support.
It reports diagnostics only.

## Build

The server is off by default.
Enable it at configure time and build the `mim-lsp` target:

```sh
cmake -B build -DMIM_BUILD_LSP=ON
cmake --build build --target mim-lsp
```

The binary lands in `build/bin/mim-lsp`.
You need the submodules, so clone with `--recursive` or run `git submodule update --init`.

## Connect your editor

Point your editor's language-server client at `mim-lsp`, communicating over stdio, for `.mim` files.

The server handles one project per process.
It compiles an entry-point file and reads `mim.toml` from the project root for search paths and plugins.
By default the first `.mim` file you open becomes the entry point.
Set it yourself on the command line:

```sh
build/bin/mim-lsp path/to/main.mim
build/bin/mim-lsp --config path/to/mim.toml path/to/main.mim
```

Run `build/bin/mim-lsp --help` for all options.

## Diagnostics

Diagnostics update as you type, 300 ms after your last keystroke.
Change the delay with `--debounce <milliseconds>`.
Saving recompiles immediately.
Editing `mim.toml` also recompiles, if your editor reports file changes to the server.

The server compiles unsaved text for open files and reads every other file from disk.

## Optimization

The server skips optimization and backends.
`--optimize` turns them on.
Backends can write files or start external tools, so enable it only if you need it.
