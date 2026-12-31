import { Graphviz } from 'https://cdn.jsdelivr.net/npm/@hpcc-js/wasm-graphviz@1/dist/index.js';
import { GraphView } from './graphview.js';

const $ = id => document.getElementById(id);
const status = $('status');

// Written by web/CMakeLists.txt from the list that stages the examples.
const EXAMPLES = await fetch('examples/index.json').then(r => r.json());

let loaded = ''; // the example the editor shows; a link or a restored draft is the user's own program

// The `RUN:`/`CHECK:` lines make these lit tests; they are noise in the editor.
const example = name => fetch(`examples/${name}.mim`)
    .then(r => r.text())
    .then(text => loaded = text.replace(/^\/\/ (RUN|CHECK[\w-]*):.*\n/gm, '').trim() + '\n');

// Only terminate() stops a wasm loop that never returns, and only a Worker can be terminated.
const LOAD_TIMEOUT = 60_000; // the first run also pays for downloading the compiler
const RUN_TIMEOUT  = 10_000;

let worker = null;
let inflight = null;

function compile(src, args) {
    return new Promise((resolve, reject) => {
        worker ??= spawn();
        inflight = { resolve, reject, timer: 0 };
        wait(LOAD_TIMEOUT, 'the compiler did not load');
        worker.postMessage({ src, args });
    });
}

function spawn() {
    const w = new Worker('mim-worker.js');
    w.onmessage = ({ data }) => data.ready
        ? wait(RUN_TIMEOUT, `gave up after ${RUN_TIMEOUT / 1000} s - this program may not terminate`)
        : settle(f => f.resolve(data));
    w.onerror = e => abort(e.message || 'the compiler worker died');
    return w;
}

function wait(ms, why) {
    if (!inflight) return;
    clearTimeout(inflight.timer);
    inflight.timer = setTimeout(() => abort(why), ms);
}

// A hung worker stays hung; the next run spawns a fresh one.
function abort(why) {
    worker?.terminate();
    worker = null;
    settle(f => f.reject(new Error(why)));
}

function settle(f) {
    const cur = inflight;
    if (!cur) return;
    inflight = null;
    clearTimeout(cur.timer);
    f(cur);
}

// Overlaps the Graphviz download with the first compile.
let graphvizReady = Graphviz.load();
let running = false;
let queued = false;

// A process loads exactly one native backend, so x86 and arm need a compile each.
const ARCHS = {
    x86: ['x86-64-v3', 'skylake', 'alderlake', 'sapphirerapids', 'znver4', 'znver5'],
    arm: ['generic', 'cortex-a72', 'neoverse-n1', 'neoverse-n2', 'neoverse-v2', 'apple-m1'],
};
const NATIVE = Object.keys(ARCHS);
for (const arch of NATIVE) {
    $('panes').insertAdjacentHTML('beforeend', $('native').innerHTML.replaceAll('ARCH', arch));
    $(`${arch}-arch`).append(...ARCHS[arch].map(name => new Option(name)));
}

const nativeSeen = new Set(); // a backend whose tab was opened; every run then refreshes it
const nativeSource = {};      // the source a native pane was last compiled for

// The graphs of a native backend, each written by `-X <arch>:<graph>-dot=`.
const GRAPHS = { 'isel-in': 'Before isel', isel: 'Instructions', 'color-in': 'Before regalloc', color: 'Registers' };

function nativeArgs(arch) {
    const flags = [`o=/out.${arch}`, ...Object.keys(GRAPHS).map(graph => `${graph}-dot=/out.${arch}-${graph}`), `arch=${$(`${arch}-arch`).value}`];
    return ['/in.mim', '-P', '/mim', ...(dark ? ['--dot-dark'] : []), ...flags.flatMap(flag => ['-X', `${arch}:${flag}`]), '-p', 'opt', '-p', arch];
}

async function refreshNative(arch, src, log) {
    status.className = '';
    status.textContent = `${arch}…`;
    const asm = `${arch}-asm`;
    let out = null;
    if (!$('optimize').checked) {
        showCode(asm, null, `(enable "optimize" to run the ${arch} backend)`);
    } else {
        showCode(asm, null, `compiling ${arch}…`);
        try {
            const res = await compile(src, nativeArgs(arch));
            out = res.out; // a backend that fails still writes the graphs up to there
            if (res.code === 0) {
                showCode(asm, AsmCode, out?.[arch] || `(the ${arch} backend produced no output)`);
            } else {
                log.push(...res.log);
                if (res.error) log.push(res.error);
                showCode(asm, null, `(the ${arch} backend failed - see Log)`);
            }
        } catch (e) {
            log.push(`the ${arch} backend: ${String(e?.message ?? e)}`);
            showCode(asm, null, `(the ${arch} backend failed - see Log)`);
        }
    }
    await Promise.all(Object.keys(GRAPHS).map(graph => layouts[`${arch}-${graph}`].show(out?.[`${arch}-${graph}`])));
    // Even a failure counts as handled, or clicking the tab would retry the same compile forever.
    nativeSource[arch] = src;
}

async function run() {
    clearTimeout(timer);
    if (running) { queued = true; return; }
    running = true;
    $('run').classList.add('running');
    $('run').lastChild.textContent = 'Stop';
    status.className = '';
    status.textContent = 'running…';

    const src = getSource();
    const args = ['/in.mim', '-P', '/mim', '--output-dot', '/out.dot', '--output-nest', '/out.nest', '--output-ast', '/out.ast', '-o', '/out.mim'];
    for (const box of document.querySelectorAll('#dot-opts input:checked')) args.push(`--dot-${box.dataset.dot}`);
    if (dark) args.push('--dot-dark');
    for (const box of document.querySelectorAll('#mim-opts input[data-mim]:checked')) args.push(`--mim-${box.dataset.mim}`);
    if ($('ascii').checked) args.push('-a');
    if ($('optimize').checked) args.push('-p', 'opt', '-p', 'll', '-X', 'll:o=/out.ll');
    else args.push('--no-opt');

    const t0 = performance.now();
    let log = [];
    let code = -1;
    let why = 'failed - see Log';

    try {
        const res = await compile(src, args);
        ({ code, log } = res);
        if (res.error) log.push((why = res.error));
        showCode('mim', MimCode, res.out?.mim);
        showCode('ast', MimCode, res.out?.ast);
        if (res.out?.ll) showCode('ll', LlvmCode, res.out.ll);
        else if ($('optimize').checked) showCode('ll', null, '(the ll backend failed - see Log)');
        else showCode('ll', null, '(enable "optimize" to run the ll backend)');
        await Promise.all([layouts.graph.show(res.out?.dot), layouts.nest.show(res.out?.nest)]);
    } catch (e) {
        log.push((why = String(e?.message ?? e)));
    }
    const ms = Math.round(performance.now() - t0);
    if (code === 0) for (const arch of NATIVE) if (nativeSeen.has(arch)) await refreshNative(arch, src, log);

    showLog(log.join('\n') || '(no diagnostics)');
    const failed = code !== 0;
    status.className = failed ? 'error' : '';
    status.textContent = failed ? `${why} (${ms} ms)` : `ok (${ms} ms)`;
    select(failed ? 'log' : userPane);

    running = false;
    $('run').classList.remove('running');
    $('run').lastChild.textContent = 'Compile';
    if (queued) { queued = false; run(); }
}

// Above this the lexer costs more than the colours are worth.
const MAX_CODE = 256 * 1024;

const pending = {}; // pane -> the {lexer, text} it should show; lexed only while up: a big dump blocks the editor
const shown = {};   // pane -> the `text` the pane already shows

// A subpane is also down while its tab is.
const isUp = pane => $(`pane-${pane}`).getClientRects().length !== 0;

function showCode(pane, lexer, text) {
    pending[pane] = { lexer, text: text ?? '' };
    if (isUp(pane)) renderCode(pane);
}

function renderCode(pane) {
    const { lexer, text } = pending[pane];
    if (shown[pane] === text) return;
    shown[pane] = text;
    const pre = $(`pane-${pane}`).querySelector('pre');
    if (lexer && text && text.length <= MAX_CODE) pre.innerHTML = lexer.code(text);
    else pre.textContent = text;
}

// An SGR colour replaces the previous one rather than nesting, so every escape closes the open span.
function showLog(text) {
    let html = '';
    let open = false;
    let last = 0;

    for (const m of text.matchAll(/\x1b\[([0-9;]*)m/g)) {
        html += Code.escape(text.slice(last, m.index));
        last  = m.index + m[0].length;
        if (open) html += '</span>';
        const code = Number(m[1].split(';').pop() || 0);
        open = (code >= 30 && code <= 36) || code === 90;
        if (open) html += `<span class="fg${code}">`;
    }

    $('pane-log').querySelector('pre').innerHTML
        = html + Code.escape(text.slice(last)) + (open ? '</span>' : '');
}

// Layout runs on the page, so a graph big enough to freeze it is refused.
const MAX_DOT = 512 * 1024;

// `color-dot` writes a graph per function and register class and `color-in-dot` one per function, but Graphviz only lays out the first one of a file.
const splitGraphs = dot => (dot ?? '').split(/^(?=(?:di)?graph ")/m).filter(Boolean)
    .map(dot => ({ dot, name: /^(?:di)?graph "([^"]*)"/.exec(dot)[1] }));

// The function of `f_42: vector`.
const funOf = name => name.replace(/: .*/, '');

// A recompile renumbers the gid of `f_42: vector`.
const stable = name => name.replace(/_\d+(?=: |$)/, '');

// Laid out only while its pane is up or its pop-out is watching: layout blocks the editor.
class Layout {
    #name;
    #title;
    #picker;           // chooses among several graphs, if given
    #peer = null;      // follows the picked function
    #graphs = [];
    #view;
    #popout = null;
    #dot = null;
    #laidOut;          // the `dot` the pane already shows
    #svg = null;       // what came out of the layout, or null with `msg` saying why there is none
    #msg = '';

    constructor(name, title, picker = null) {
        this.#name = name;
        this.#title = title;
        this.#view = new GraphView($(name), () => this.#popOut());
        this.#picker = picker;
        picker?.addEventListener('change', () => {
            this.#picked();
            this.layout();
            this.#peer?.#follow(funOf(picker.value));
        });
    }

    link(peer) {
        this.#peer = peer;
        peer.#peer = this;
    }

    #picked() {
        this.#view.message('laying out…'); // drops the view, so the other graph is framed anew
        this.#dot = this.#graphs[this.#picker.selectedIndex].dot;
    }

    #follow(fun) {
        if (funOf(this.#picker.value) === fun) return;
        const i = this.#graphs.findIndex(({ name }) => funOf(name) === fun);
        if (i < 0) return; // a function without values has no register assignment
        this.#picker.selectedIndex = i;
        this.#picked();
        this.#refresh();
    }

    async #refresh() {
        if (isUp(this.#name) || this.#watched()) await this.layout();
    }

    async show(latest) {
        this.#dot = this.#picker ? this.#pick(latest) : latest;
        await this.#refresh();
    }

    // Keeps the function and register class that were picked, if they are still around.
    #pick(latest) {
        const old = stable(this.#picker.value);
        this.#graphs = splitGraphs(latest);
        this.#picker.replaceChildren(...this.#graphs.map(({ name }) => new Option(name)));
        const i = Math.max(0, this.#graphs.findIndex(({ name }) => stable(name) === old));
        this.#picker.selectedIndex = i;
        return this.#graphs[i]?.dot;
    }

    async layout() {
        const dot = this.#dot;
        if (dot === this.#laidOut) return this.#post();
        this.#laidOut = dot;
        if (!dot) return this.#render(null, '(no graph)');
        if (dot.length > MAX_DOT) return this.#render(null, `(${Math.round(dot.length / 1024)} KB of DOT - too large to lay out here)`);
        const graphviz = await graphvizReady;
        if (dot !== this.#laidOut) return; // superseded while Graphviz was still loading
        let svg = null, msg = '';
        try { svg = graphviz.layout(dot, 'svg', 'dot'); } catch (e) {
            msg = `(Graphviz failed: ${e?.message ?? e})`;
            Graphviz.unload(); // a crash corrupts the instance for all later layouts
            graphvizReady = Graphviz.load();
        }
        this.#render(svg, msg);
    }

    owns(win) { return win === this.#popout; }

    #render(svg, msg) {
        this.#svg = svg;
        this.#msg = msg;
        svg ? this.#view.render(svg) : this.#view.message(msg);
        this.#post();
    }

    // The pop-out shows the very SVG this page laid out, so it needs neither Graphviz nor the compiler.
    #watched() { return this.#popout && !this.#popout.closed; }

    #popOut() {
        if (this.#watched()) return this.#popout.focus();
        this.#popout = window.open('graph.html', `mim-${this.#name}`, 'popup,width=1000,height=800');
    }

    #post() {
        if (this.#watched()) this.#popout.postMessage({ svg: this.#svg, msg: this.#msg, dark, title: this.#title }, '*');
    }
}

const layouts = {
    graph: new Layout('graph', 'MimIR Graph'),
    nest:  new Layout('nest',  'MimIR Nest'),
};
for (const arch of NATIVE) {
    for (const [graph, title] of Object.entries(GRAPHS)) {
        const name = `${arch}-${graph}`;
        layouts[name] = new Layout(name, `MimIR ${arch} ${title}`, $(`${name}-pick`)?.querySelector('select'));
    }
    layouts[`${arch}-color`].link(layouts[`${arch}-color-in`]);
}

window.addEventListener('message', e => {
    if (e.data?.ready) Object.values(layouts).find(l => l.owns(e.source))?.layout();
});

let userPane = 'graph'; // the tab that was picked by hand; showing the Log of a failing run does not count

function activate(tabs, pane) {
    for (const tab of tabs) {
        const on = tab.dataset.pane === pane;
        tab.setAttribute('aria-selected', String(on));
        $(`pane-${tab.dataset.pane}`).hidden = !on;
    }
}

const tabs = document.querySelectorAll('#tabs button');
const subTabs = arch => document.querySelectorAll(`#pane-${arch} .subtabs button`);

function select(pane) {
    activate(tabs, pane);
    refresh(subPane[pane] ?? pane);
}

function refresh(pane) {
    if (layouts[pane]) layouts[pane].layout();
    else if (pending[pane]) renderCode(pane);
}

const subPane = Object.fromEntries(NATIVE.map(arch => [arch, `${arch}-asm`])); // the subtab that each tab is on

function selectSub(arch, sub) {
    subPane[arch] = sub;
    activate(subTabs(arch), sub);
    for (const graph of ['color-in', 'color']) $(`${arch}-${graph}-pick`).hidden = sub !== `${arch}-${graph}`;
    refresh(sub);
}

let editor = null; // CodeMirror, if it loads; the <textarea> is the fallback
let viSlot = null; // the compartment the vi keymap is swapped in and out of
const getSource = () => editor ? editor.state.doc.toString() : $('source').value;

function setSource(text) {
    if (editor) editor.dispatch({ changes: { from: 0, to: editor.state.doc.length, insert: text } });
    else $('source').value = text;
}

// Ctrl+W is a reserved browser shortcut - an accidental one cannot be intercepted, only survived.
const DRAFT_KEY = 'mim-playground-draft';
const dirty = () => getSource() !== loaded;

let leaving = false; // the version picker carries the program in the link, so nothing is lost

function save() {
    if (dirty()) localStorage.setItem(DRAFT_KEY, getSource());
    else localStorage.removeItem(DRAFT_KEY);
}

window.addEventListener('beforeunload', e => {
    save();
    if (leaving || !dirty()) return;
    e.preventDefault();
    e.returnValue = true; // Chrome/Edge < 119 ignore preventDefault here.
});

// One copy of @codemirror/state must back every extension, so import the packages individually from
// a CDN that shares dependencies; `+esm` bundles ship a private copy each and break instanceof.
async function setupEditor(initial) {
    $('source').value = initial;
    try {
        const cdn = 'https://esm.sh/@codemirror/';
        const [state, view, language, commands, { Tag }] = await Promise.all(
            ['state@6', 'view@6', 'language@6', 'commands@6'].map(pkg => import(cdn + pkg))
                .concat(import('https://esm.sh/@lezer/highlight@1')));
        const tokens = Object.fromEntries(Object.keys(MimCode.CLASS).map(kind => [kind, Tag.define()]));

        viSlot = new state.Compartment();
        editor = new view.EditorView({
            doc: initial,
            extensions: [
                viSlot.of([]), // vi rebinds Esc and the printable keys, so it has to outrank the keymaps below
                view.lineNumbers(),
                view.highlightActiveLine(),
                view.drawSelection(),
                commands.history(),
                language.indentUnit.of('    '),
                // Tab moves the focus unless it is bound; Esc first still lets a keyboard user out.
                view.keymap.of([...commands.defaultKeymap, ...commands.historyKeymap, commands.indentWithTab]),
                language.syntaxHighlighting(language.HighlightStyle.define(
                    Object.entries(MimCode.CLASS).map(([kind, cls]) => ({ tag: tokens[kind], class: cls })))),
                language.StreamLanguage.define(mimMode(tokens)),
                view.EditorView.updateListener.of(u => u.docChanged && schedule()),
            ],
            parent: $('editor'),
        });
        $('source').remove();
    } catch (e) {
        console.warn('CodeMirror unavailable, falling back to a plain textarea:', e);
        $('source').addEventListener('input', schedule);
        $('vi').closest('label').remove();
    }
}

const VI_KEY = 'mim-playground-vi';
let vi = null; // @replit/codemirror-vim, fetched when the box is first ticked

async function toggleVi() {
    const on = $('vi').checked;
    localStorage.setItem(VI_KEY, on ? '1' : '');
    if (!viSlot) return;
    try {
        if (on && !vi) {
            vi = await import('https://esm.sh/@replit/codemirror-vim@6');
            vi.Vim.defineEx('write', 'w', run);
        }
        editor.dispatch({ effects: viSlot.reconfigure(on ? vi.vim({ status: true }) : []) });
        editor.focus();
    } catch (e) {
        console.warn('vi mode unavailable:', e);
        $('vi').checked = false;
    }
}

// mim-code.js does the classifying and code.css the colouring, so the editor matches the code panes and the docs.
function mimMode(tokens) {
    return {
        startState: () => ({ comment: false }),
        token(stream, state) {
            const { end, kind } = MimCode.next(stream.string, stream.pos, state);
            stream.pos = end;
            return kind in tokens ? `mim-${kind}` : null;
        },
        // StreamLanguage claims legacy names such as `type` before it consults the table.
        tokenTable: Object.fromEntries(Object.entries(tokens).map(([kind, tag]) => [`mim-${kind}`, tag])),
        languageData: { commentTokens: { line: '//', block: { open: '/*', close: '*/' } } },
    };
}

let timer = 0;
function schedule() {
    clearTimeout(timer);
    timer = setTimeout(() => { save(); run(); }, 500);
}

async function urlSource() {
    const z = /#z=(.*)/.exec(location.hash);
    if (z) { try { return await ShareLink.decode(z[1]); } catch { return null; } }

    // A pre-#z= link; read raw since URLSearchParams would turn a `+` operator into a space.
    const src = /[?&]src=([^&]*)/.exec(location.search);
    if (!src) return null;
    try { return decodeURIComponent(src[1]); } catch { return src[1]; }
}

async function shareLink() {
    const url = new URL(location.href);
    url.search = '';
    url.hash = 'z=' + await ShareLink.encode(getSource());
    return url.href;
}

// navigator.clipboard needs a secure context, which a plain http:// page is not.
async function copy(text) {
    try {
        return await navigator.clipboard.writeText(text);
    } catch {}
    const ta = document.createElement('textarea');
    ta.value = text;
    document.body.append(ta);
    ta.select();
    const ok = document.execCommand('copy');
    ta.remove();
    if (!ok) throw new Error('could not copy');
}

async function share() {
    const btn = $('share').lastChild;
    try {
        await copy(await shareLink());
        btn.textContent = 'Link copied!';
    } catch {
        btn.textContent = 'Copy failed';
    }
    setTimeout(() => (btn.textContent = 'Share'), 1500);
}

// Released builds are siblings of master; the deploy writes a manifest listing only the ones it serves,
// so an entry never points at a missing build.
async function setupVersions() {
    const versionPicker = $('version');
    const here = new URL('.', import.meta.url);
    const root = new URL(here.pathname.replace(/\/v[0-9][^/]*\/$/, '/'), here.origin);

    let versions;
    try {
        const response = await fetch(new URL('versions.json', root), { cache: 'no-store' });
        if (!response.ok) return; // a locally staged build has no deployed siblings
        versions = (await response.json())
            .filter(v => typeof v.label === 'string' && typeof v.href === 'string')
            .map(v => ({ label: v.label, url: new URL(v.href, root) }));
    } catch {
        return;
    }

    const current = versions.find(v => v.url.pathname === here.pathname);
    if (!current || versions.length < 2) return;

    versionPicker.replaceChildren(...versions.map(v => new Option(v.label, v.url.href)));
    versionPicker.value = current.url.href;
    versionPicker.hidden = false;
    versionPicker.onchange = async () => {
        const url = new URL(versionPicker.value);
        url.search = '';
        try {
            url.hash = 'z=' + await ShareLink.encode(getSource());
        } catch {
            url.hash = location.hash;
        }
        leaving = true;
        location.href = url.href;
    };
}

const custom = (await urlSource()) ?? localStorage.getItem(DRAFT_KEY);
const picker = $('examples');
if (custom !== null) picker.add(new Option('(custom)', ''));
for (const name of EXAMPLES) picker.add(new Option(`${name}.mim`, name));
picker.onchange = async () => { setSource(picker.value ? await example(picker.value) : custom); run(); };
$('run').onclick = () => { if (running) { queued = false; abort('stopped'); } else run(); };
$('share').onclick = share;
$('vi').checked = localStorage.getItem(VI_KEY) === '1';
$('vi').onchange = toggleVi;
$('optimize').onchange = run;
$('dot-opts').onchange = run;
$('mim-opts').onchange = run;
for (const arch of NATIVE) {
    $(`${arch}-arch`).onchange = run;
    for (const tab of subTabs(arch)) tab.onclick = () => selectSub(arch, tab.dataset.pane);
}
for (const tab of tabs)
    tab.onclick = () => {
        const pane = tab.dataset.pane;
        select(userPane = pane);
        if (NATIVE.includes(pane)) {
            nativeSeen.add(pane);
            if (nativeSource[pane] !== getSource()) {
                if (running) queued = true;
                else run();
            }
        }
    };

// darkmode-toggle.js owns the preference and the <html> class; the graph is baked by the compiler, so a
// theme change - by click or by the system flipping underneath us - has to recompile.
let dark = document.documentElement.classList.contains('dark-mode');
$('theme').updateIcon();

new MutationObserver(() => {
    $('theme').updateIcon();
    const now = document.documentElement.classList.contains('dark-mode');
    if (now !== dark) { dark = now; run(); }
}).observe(document.documentElement, { attributeFilter: ['class'] });

// setupEditor fills the textarea before it awaits, so the first compile starts alongside.
const initial = custom ?? await example(EXAMPLES[0]);
setupVersions();
await Promise.all([setupEditor(initial), run()]);
if (editor && $('vi').checked) await toggleVi();
