// Compiles a program with the freshly built wasm `mim` to catch a wasm-only regression.
// usage: node smoke.js <dir holding mim.js> <source.mim> [x86|arm]

const fs   = require('node:fs');
const path = require('node:path');

const OUTPUTS = ['/out.mim', '/out.ll', '/out.dot', '/out.nest'];
const NATIVE = ['x86', 'arm'];

async function main([dir, src, arch]) {
    if (!dir || !src) throw new Error('usage: node smoke.js <dir holding mim.js> <source.mim> [x86|arm]');
    if (arch && !NATIVE.includes(arch)) throw new Error(`unknown native backend '${arch}'`);

    const createMim = require(path.resolve(dir, 'mim.js'));
    const log = [];
    // mim.wasm and mim.data sit next to mim.js, not in the cwd.
    const M = await createMim({
        print: s => log.push(s),
        printErr: s => log.push(s),
        locateFile: file => path.resolve(dir, file),
    });

    const graphs = ['isel-in', 'isel', 'color-in', 'color'];
    const native = [`/out.${arch}`, ...graphs.map(graph => `/out.${arch}-${graph}`)];
    // A process loads exactly one native backend, so x86 and arm are separate runs.
    const args = arch
        ? ['/in.mim', '-P', '/mim', '-X', `${arch}:o=${native[0]}`,
           ...graphs.flatMap(graph => ['-X', `${arch}:${graph}-dot=/out.${arch}-${graph}`]), '-p', 'opt', '-p', arch]
        : ['/in.mim', '-P', '/mim', '-p', 'opt', '-p', 'll',
           '-X', 'll:o=/out.ll', '--output-dot', '/out.dot', '--output-nest', '/out.nest', '-o', '/out.mim'];

    M.FS.writeFile('/in.mim', fs.readFileSync(src, 'utf8'));
    const code = M.callMain(args);
    if (code !== 0) {
        console.error(log.join('\n'));
        throw new Error(`mim exited with ${code}`);
    }

    for (const out of arch ? native : OUTPUTS) {
        const size = M.FS.readFile(out, { encoding: 'utf8' }).length;
        if (size === 0) throw new Error(`${out} is empty`);
        console.log(`${out}: ${size} bytes`);
    }
}

main(process.argv.slice(2)).catch(e => {
    console.error(String(e?.message ?? e));
    process.exit(1);
});
