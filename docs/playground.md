# Playground {#playground}

[TOC]

The playground is MimIR in the browser: the `mim` CLI compiled to WebAssembly by [Emscripten](https://emscripten.org/), plus a small page that feeds it a buffer and renders what comes back.
Its sources live in `web/`; a build stages them next to the Emscripten artifacts in `${CMAKE_BINARY_DIR}/playground`, so serving that directory over HTTP is all it takes to run it.
A build of the current `master` is live at <https://mimir.github.io/playground/>.

| File                 | Role                                                                                              |
| -------------------- | ------------------------------------------------------------------------------------------------- |
| `index.html`         | The page: editor on the left, tabbed output on the right.                                         |
| `graph.html`         | The pop-out window: the graph, and nothing else.                                                  |
| `playground.css`     | Styling, including the light/dark palette and the log's terminal colors.                          |
| `playground.js`      | Editor, tabs, run loop, Graphviz layout.                                                          |
| `graphview.js`       | Pan, zoom and highlight over a laid-out graph; every graph tab and the pop-outs share it.         |
| `popout.js`          | The pop-out's glue: it renders the SVG the page sends over.                                       |
| `mim-worker.js`      | Runs `mim` in a Worker, so a program that never terminates can be killed.                         |
| `code.js`            | `docs/code.js`, staged; the lexer machinery the page and the docs share.                          |
| `mim-code.js`        | `docs/mim.js`, staged; the Mim lexer, renamed out of Emscripten's `mim.js` way.                   |
| `llvm-code.js`       | `docs/llvm.js`, staged; the LLVM lexer of the **LLVM** tab.                                       |
| `asm-code.js`        | `docs/asm.js`, staged; the GNU assembly lexer of the **x86** and **ARM** tabs.                    |
| `share-link.js`      | `docs/share-link.js`, staged; compresses a program into a `#z=` fragment and back.                |
| `darkmode-toggle.js` | `doxygen-awesome-darkmode-toggle.js`, staged; the very toggle these docs use.                     |
| `examples/*.mim`     | `lit/docs/*.mim`, staged; the examples are the ones the lit suite covers.                         |
| `mim.{js,wasm,data}` | Emscripten's output; `mim.data` carries the plugins' `.mim` halves and the [ll](@ref ll) runtime. |

## Building

### Emscripten

Install the SDK once and put it in the environment of every shell that configures or builds:

```sh
git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
~/emsdk/emsdk install 6.0.9 # the version CI pins
~/emsdk/emsdk activate 6.0.9
source ~/emsdk/emsdk_env.sh
```

### A native `mim` first

A cross build cannot run the `mim` it just built, but bootstrapping a plugin needs one, so `MIM_NATIVE_MIM` points at a native binary — the `wasm` preset uses an ordinary `build/bin/mim`.
The native backends also take their rule tables from it, so its `mach_isel`, `x86_isel`, and `arm_isel` plugins must be built; a full build does that.
Bring it up to date first:

```sh
cmake --build build -j16
```

@note Nothing checks that the binary matches the sources.
A `build/bin/mim` left over from an earlier state of the tree may abort on startup (`free(): invalid pointer`), and every plugin bootstrap fails with it.
Rebuild the native tree and try again.

### Configure and build

```sh
source ~/emsdk/emsdk_env.sh
cmake --preset wasm
cmake --build --preset wasm -j16
```

The preset takes the toolchain file from `$EMSDK`, disables what a cross build cannot use, and needs no `emcmake`; see [Presets](@ref presets) for what it sets and how to override it.

`mim_playground` also stages the page, so a change to it alone is a second's rebuild — no need to touch the compiler.

## Running

The page loads its Worker and wasm over `fetch`, which `file://` refuses; serve the directory instead:

```sh
python3 -m http.server -d build-wasm/playground 8080
```

Then open <http://localhost:8080>.
The server keeps running until you stop it with `Ctrl-C`; after a rebuild just reload the page.

@note The browser caches `mim.wasm` aggressively.
If a freshly built compiler seems to behave like the old one, reload while bypassing the cache (`Ctrl-Shift-R`).

## Using it

The editor compiles on every keystroke, half a second after you stop typing; **Compile** turns into **Stop** while a compile is in flight and kills a program that does not terminate.
_optimize_ runs the [opt](@ref opt) pipeline and the [ll](@ref ll) backend; without it the program is only parsed and emitted again.
The **x86** and **ARM** tabs run the native backends and need _optimize_, too; a compile loads one native backend, so each tab is a separate run, made when the tab is first opened and refreshed with every run after that.
Each has five subtabs, and a tab comes back on the one you left:

| Subtab              | Output                                                                                                     |
| ------------------- | ---------------------------------------------------------------------------------------------------------- |
| **Assembly**        | `-X <backend>:o=`                                                                                          |
| **Before isel**     | `-X <backend>:isel-in-dot=`, the program that instruction selection gets.                                  |
| **Instructions**    | `-X <backend>:isel-dot=`, the matches of instruction selection.                                            |
| **Before regalloc** | `-X <backend>:color-in-dot=`, the blocks and instructions of a function right before register assignment.  |
| **Registers**       | `-X <backend>:color-dot=`, the register assignment; the _graph_ box picks the function and register class. |

See @ref backend_testing for how to read the graphs; they navigate like the **Graph** tab and pop out, too.
A _Before_ graph uses the names of the one after it, so pop one out to read them side by side; picking a function in **Before regalloc** or **Registers** picks it in the other as well.
Each tab's _µarch_ box is `-X x86:arch=` or `-X arm:arch=`; `native` is left out, since the browser has no host to detect.
The **Mim** tab's _typed lets_ box is `--mim-typed-let`; see @ref cli for what it does.
_ASCII_ is `-a`, which is a global flag rather than a Mim-only one: it swaps the UTF-8 spellings out of every output, the graph's labels included.

The version picker beside the title switches builds: `master` is the root build and each tag lives under `playground/<tag>/`.
Switching carries the current program over in the `#z=` fragment, so the same source can be tried on an older compiler.
The picker lists only the builds the deploy found, so it stays hidden until a second one exists.

The _vi_ box in the editor bar switches the editor to vi keybindings — [@replit/codemirror-vim](https://github.com/replit/codemirror-vim), fetched from a CDN the first time you tick it.
The bar below the editor shows the mode and takes `:` commands; `:w` runs the program, which is the only thing there is to write to.
The box is remembered across reloads, and it is gone altogether when the editor falls back to a plain textarea because CodeMirror did not load.
`Ctrl-W` is not among the insert-mode keys that reach the editor: the browser reserves it for closing the tab, and no page can take it back.

A `#z=` URL fragment loads code instead of the first example, so a link can carry a whole program — [this one](https://mimir.github.io/playground/#z=K8gpTc_MU0jOL0q15iotTgWz9PILivVK9cqtubhSK0pSi_IU0krzFDLzkhU0KqwUPI2NNMGkgq1CUWpJaVGegkaFgraCIUjCmgsA) increments an `I32`.
`docs/share-link.js` produces it: UTF-8 bytes, deflated (`CompressionStream('deflate-raw')`), then base64url — `ShareLink.encode` in the browser's console produces exactly what the page expects.
A fragment never leaves the browser (unlike a query string, which servers and proxies log), and compression keeps even a sizeable program well under the URL-length limits a `?src=` link used to run into.
The picker keeps such a program under _(custom)_, so loading an example does not lose it.
The buffer itself is kept in `localStorage` on every pause in typing and comes back under _(custom)_ on the next visit, with a `#z=` link taking precedence; leaving the page with a buffer that is not an example asks for confirmation first.
Every Mim snippet in these docs is a link of that kind: hover it and the ▶ button next to the copy button opens it here.

The **Graph** tab lays out `--output-dot` with [Graphviz](https://graphviz.org/), and its checkboxes are exactly the CLI's `--dot-*` switches:

| Checkbox     | Flag                 |
| ------------ | -------------------- |
| type edges   | `--dot-follow-types` |
| no nest      | `--dot-no-nest`      |
| hidden edges | `--dot-show-hidden`  |
| no tooltips  | `--dot-no-tooltip`   |
| lean labels  | `--dot-lean-labels`  |

See @ref cli for what each one does.
Since they are compile-time flags, toggling one re-runs the compiler.

Layout happens on the page, so a graph beyond 512 KB of DOT is refused rather than attempted.
The last two checkboxes are the ones that buy room — on an optimized `ackermann.mim` the tooltips are a third of the file and the labels more than half of the rest, and the two together take it from 31 KB to 8 KB.
They are what a refused graph needs; the price is the hover text and the ports an edge docks at.

### Navigating

Drag to pan and turn the wheel to zoom at the pointer; **Fit**, a double-click, or `0` frames the whole graph again, and `+`/`-` zoom from the keyboard.
A re-run keeps the current view: the editor recompiles on every pause in typing, so re-framing each time would leave no way to stay zoomed in on one spot.

Hovering a node dims everything but that node, its direct neighbours and the edges between them; a click pins that focus, and a click elsewhere or `Esc` releases it.
The highlight paints detached edges too, so it shows per node what _hidden edges_ shows for the whole graph — without a recompile.

The button left of the zoom controls opens the graph in a window of its own, with the same controls and nothing else.
The page lays the DOT out and sends the SVG over, so the pop-out needs neither Graphviz nor the compiler and follows every re-run — including while the **Graph** tab itself is down, which leaves the whole page for the editor and the other tabs.

### Dark mode

The toggle in the header is the [doxygen-awesome](https://github.com/jothepro/doxygen-awesome-css) one these docs use, staged from the submodule, so both offer the same control and — served from one origin — share the stored preference.
The graph's colors are baked by the compiler rather than applied by CSS, so flipping the theme re-runs it with `--dot-dark`, which drops the white backdrop and lightens the edges.

## CI

`.github/workflows/playground.yml` does all of the above on every push, compiles a program with the binary it just built — a wasm-only regression such as the one behind `Def::ops_ptr` fails there instead of silently shipping — and uploads `build-wasm/playground/` as an artifact.

A push to `master` also deploys that directory into `playground/` of the [site repository](https://github.com/mimir/mimir.github.io), next to the Doxygen output, via `docs/deploy.py --subdir playground`.
A tag deploys into `playground/<tag>/` instead, and every playground deploy rewrites `playground/versions.json`, which is what the version picker lists.
Dispatching `playground.yml` by hand with a tag input rebuilds an older release whose tagged workflow predates this layout, such as `v0.4`.
The docs deploy sweeps the site root, so `playground/` only survives by being listed in that script's `FOREIGN_DIRS`.
Both workflows push to the same repository from their own concurrency group and rely on the script's rebase retry; they never write the same paths.

<div class="section_buttons">

| Previous                                 |
| :--------------------------------------- |
| [Contributing \& Debugging](@ref coding) |

</div>
