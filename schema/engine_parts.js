#!/usr/bin/env node
// The engine's parts as the build takes them: the one reader of the pm_part(<id> ... SOURCES ... SHADERS ...) calls in engine/modules/*/CMakeLists.txt.
//   sources()   -> {file: text}: patches/engine/sources.json with "part" on every candidate whose files a part takes (gen.js writes it,
//                  gen --check is the lint). An upstream file a part takes and no row names, or one candidate over two parts, is an error.
//   node schema/engine_parts.js list [all | <id>,... | a JSON list]   -> parts=["<id>",...] (to $GITHUB_OUTPUT as well): core.yml's matrix
'use strict';
const fs = require('fs');
const path = require('path');
const root = path.resolve(__dirname, '..');
const TABLE = 'patches/engine/sources.json', MODULES = 'engine/modules';
const fail = (m) => { throw new Error(`engine parts: ${m}`); };

// {id: [engine tree paths]}; a source given by its full path is the part's own file or a copy of one the base builds too: not the part's alone
function parts() {
    const out = {}, dir = path.join(root, MODULES);
    for (const d of fs.readdirSync(dir).sort()) {
        const f = path.join(dir, d, 'CMakeLists.txt');
        if (!fs.existsSync(f)) continue;
        const m = /^pm_part\(([\w-]+)([^)]*)\)/m.exec(fs.readFileSync(f, 'utf8').replace(/#.*$/gm, '')) || fail(`${MODULES}/${d} has no pm_part call`);
        let key = '';
        out[m[1]] = m[2].match(/"[^"]*"|\S+/g).flatMap((w) => {
            if (/^[A-Z]+(_[A-Z0-9]+)?$/.test(w)) { key = w; return []; }
            return w.includes('$') ? [] : key === 'SOURCES' ? [`src/${w}`] : key.startsWith('SHADERS') ? [`shaders/${w}.hlsl`] : [];
        });
    }
    return out;
}

const like = (g) => new RegExp('^' + g.replace(/[.+^${}()|[\]\\?]/g, '\\$&').replace(/\*/g, '.*') + '$');   // engine-watch.ps1's -clike: * crosses folders
function sources() {
    let text = fs.readFileSync(path.join(root, TABLE), 'utf8');
    const owner = new Map(), named = new Set();
    for (const [id, files] of Object.entries(parts())) for (const f of files) { if (owner.has(f)) fail(`${f} is taken by ${owner.get(f)} and ${id}`); owner.set(f, id); }
    for (const r of JSON.parse(text).rows) for (const [who, c] of Object.entries(r.candidates)) {
        const globs = c.files.map(like), hit = [...owner].filter(([f]) => globs.some((g) => g.test(f))), ids = [...new Set(hit.map(([, id]) => id))];
        if (ids.length > 1) fail(`${TABLE}: ${r.id} ${who} names files of ${ids.join(' and ')}: one candidate per part`);
        hit.forEach(([f]) => named.add(f));
        const at = text.indexOf(`"${who}": {`, text.indexOf(`{"id": "${r.id}"`)), head = `"${who}": {`;
        if (at < 0) fail(`${TABLE}: ${r.id} ${who}: not found as written`);
        text = text.slice(0, at) + head + (ids.length ? `"part": "${ids[0]}", ` : '') + text.slice(at + head.length).replace(/^"part": "[^"]*", /, '');
    }
    const lost = [...owner].filter(([f]) => !named.has(f)).map(([f, id]) => `${f} (${id})`);
    if (lost.length) fail(`taken by a part, but in no row of ${TABLE}: ${lost.join(', ')}`);
    return { [TABLE]: text };
}

function list(want = 'all') {
    const have = Object.keys(parts()), ids = want === 'all' ? have : want.trim().startsWith('[') ? JSON.parse(want) : want.split(',').map((s) => s.trim()).filter(Boolean);
    const odd = ids.filter((i) => i !== 'core' && !have.includes(i));   // core: not a part, its own job
    if (odd.length) fail(`no such part: ${odd.join(', ')} (${have.join(', ')})`);
    return ids.filter((i) => i !== 'core');
}

module.exports = { parts, sources, list };
if (require.main === module) {
    if (process.argv[2] !== 'list') { console.error('usage: engine_parts.js list [all | <id>,... | a JSON list]'); process.exit(2); }
    const line = `parts=${JSON.stringify(list(process.argv[3]))}`;
    console.log(line);
    if (process.env.GITHUB_OUTPUT) fs.appendFileSync(process.env.GITHUB_OUTPUT, line + '\n');
}
