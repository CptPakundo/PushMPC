#!/usr/bin/env node
// Which parts of a release changed: the one answer for the cloud (a part that did not change is copied) and the `inputs` of the release's
// list. Two questions: the inputs say what must be built; of a part of the engine that was built, its finished files say whether it is a new
// one (differs), since a new engine is an input of them all. The data: schema/ci.json "parts" (what each part is made from), scripts/toolchain-pin.json (compilers, images).
// A part's inputs are LINES, its `inputs` value their SHA-256:
//   file <path> <git blob> | file <path> gone      what went into it
//   look <glob> <hash of the names there>          a folder its compiler looks in: a file added or taken away there counts
//   tool <name> <version>                          package = how a part is laid out and packed (raised by hand when that changes)
//   row <id> <hash>                                what the part says about itself (schema/components.json), which its package carries
// What ninja builds ("reads") is taken from ninja's own records of the last release's build, the rest from the part's map. The lines of a
// release are its parts.json, published beside release.json; the signed list holds each `inputs`, so a changed parts.json is noticed.
//   node schema/parts.js record <parts.json> [--from <parts.json>]... [--some | --only <part>] <tree>=<build folder>...
//       after a build: writes the lines of every part whose trees are given and checks the map. An unchanged part keeps the lines of the first
//       --from that has it: its package is the old one. --some: a job that builds only these trees; the job that packs does the rest.
//       --only <part>: a job that builds this one part alone
//   node schema/parts.js plan [<release.json> <parts.json>]
//       <part>=true|false per part, as ci.js pick prints them (no build folder needed); why = on stderr. No list: every part is built.
//       scripts/ci/shared/release-plan.js is the release's own use of it: ci.json "jobs" says which jobs of release.yml make a part
//   node schema/parts.js same <old folder> <new folder>
//       the finished files of a part, twice: prints those that differ, exit 1 if any does
// A file no part owns: both name it, and plan builds every part. Exit 1: a file called unshipped that a part
// reads, an input no pin or tool stands for, a tool of another version, a changed part whose build folder record was not given.
'use strict';
const fs = require('fs'), path = require('path'), crypto = require('crypto');
const { execFileSync } = require('child_process');
const ci = require('./ci');
const root = path.resolve(__dirname, '..');
const rd = (p) => JSON.parse(fs.readFileSync(path.resolve(root, p), 'utf8').replace(/^﻿/, ''));
const run = (exe, args) => execFileSync(exe, args, { encoding: 'utf8', maxBuffer: 1 << 28, windowsHide: true }).split(/\r?\n/);
const sha = (lines) => crypto.createHash('sha256').update(lines.join('\n')).digest('hex');
const any = (globs) => { const r = globs.map(ci.glob); return (f) => r.some((x) => x.test(f)); };

// what the table says about each part of a release: the Windows parts, and the script rows with a folder (packaging/parts.py); one id may be both
const rowsOf = () => {
    const gen = require('./gen'), c = gen.loadComponents(), out = {};
    for (const r of c.components) {
        const own = r.source === 'release'; if (!own && !('script' in r.source && 'folder' in r)) continue;
        (out[r.id] = out[r.id] || []).push(own ? gen.partFacts(c, r) : { os: r.applies.os, folder: r.folder, ship: r.ship, provision: r.provision, requires: r.requires });
    }
    return out;
};
// the data with every layer and ship list resolved: parts = key (id + system + processor) -> its row
function load(m = rd('schema/ci.json'), ship = rd('schema/names.json').ship.files, tools = rd('scripts/toolchain-pin.json').tools, facts = arguments.length ? {} : rowsOf()) {
    const lists = { ...m.layers, ...Object.fromEntries(Object.entries(ship).filter(([, v]) => Array.isArray(v)).map(([k, v]) => [`ship.${k}`, v.map((f) => path.posix.join('scripts', f))])) };
    const globs = (at, items = []) => ci.resolve(at, items, lists), parts = {};
    const of = (id, os) => [].concat(facts[id] || []).filter((f) => !os || f.os.includes(os));
    for (const id of Object.keys(facts)) for (const os of of(id).flatMap((f) => f.os)) if (!(m.parts[id] || []).some((r) => Object.keys(r.on).some((on) => !on || on.split('-')[0] === os)))
        throw new Error(`ci.json parts: the release's part ${id} (schema/components.json) has no row for ${os}: nobody would know when it changed`);
    for (const [id, rows] of Object.entries(m.parts)) for (const r of rows) for (const [on, use] of Object.entries(r.on)) {
        const k = [id, on].filter(Boolean).join('-');
        if (parts[k]) throw new Error(`ci.json parts: ${k} twice`);
        for (const t of use) if (!tools[t]) throw new Error(`ci.json parts ${k}: no tool ${t} in toolchain-pin.json`);
        const [os, arch] = on.split('-'), says = of(id, os).map((f) => `row ${id} ${sha([JSON.stringify(f)])}`);
        const pack = ['linux', 'macos'].includes(os) && lists.tarball ? ['tarball'] : [];   // what lays out and packs the downloads' parts
        parts[k] = { id, os, arch, says, map: globs(k, [...(r.map || []), ...pack]), tools: [...(tools.package ? ['package'] : []), ...use], reads: r.reads, checks: r.checks, jobs: (r.jobs || {})[on] || (r.jobs || {})[''] || [] };
    }
    return { parts, tools, unshipped: globs('unshipped', m.unshipped), notInput: globs('notInput', m.notInput),
        roots: m.roots.map((r) => ({ at: new RegExp(r.at, 'i'), by: globs('roots', r.by), tool: r.tool })) };
}

// a commit's files: path -> blob (no checkout is read)
const treeOf = (ref = 'HEAD', dir = root) => new Map(run('git', ['-C', dir, 'ls-tree', '-r', '-z', '--full-tree', ref]).join('\n').split('\0').filter(Boolean).map((l) => [l.slice(l.indexOf('\t') + 1), l.split(/\s/, 3)[2]]));

function lines({ files = [], looks = [], tools = [], says = [] }, tree, M) {
    const names = [...tree.keys()].sort(), no = any(M.notInput);
    return [...new Set([...files.filter((f) => !no(f)).map((f) => `file ${f} ${tree.get(f) || 'gone'}`),
        ...looks.map((l) => `look ${l} ${sha(names.filter(any([l])))}`),
        ...says, ...tools.map((t) => `tool ${t} ${M.tools[t] ? M.tools[t].version : 'gone'}`)])].sort();
}
const mapped = (row, tree) => [...tree.keys()].filter(any(row.map));
const of = (ls, kind) => (ls || []).filter((l) => l.startsWith(`${kind} `)).map((l) => l.slice(kind.length + 1, l.lastIndexOf(' ')));
// a part's lines in this tree: its map, and for a ninja part what its last build read
const now = (row, old, tree, M) => lines({ says: row.says, files: [...mapped(row, tree), ...(row.reads ? of(old, 'file') : [])],
    looks: row.reads ? of(old, 'look') : [], tools: [...row.tools, ...(row.reads ? of(old, 'tool') : [])] }, tree, M);

// a part's entry in a release's list: of its id, for its system (one that names none is a Windows part's) and processor (none: for any)
const entryOf = (rel, row) => {
    const at = (e, f) => [].concat(e[f] || []), mine = (rel ? rel.components : []).filter((e) => e.name === row.id && (at(e, 'os').length ? at(e, 'os') : ['windows']).includes(row.os || 'windows'));
    return mine.find((e) => row.arch && at(e, 'arch').includes(row.arch)) || mine.find((e) => !at(e, 'arch').length || !row.arch);
};
// rel = the last signed release.json, rec = its parts.json (both null: none yet) -> {build: {key: true|false}, idle: the jobs no changed part
// needs, why: [...], bad: [...], unowned: [...]}
function plan(rel, rec, tree, M) {
    const build = {}, why = [], bad = [], unowned = [];
    const old = (k) => rec && rec.parts[k] && rec.parts[k].lines;
    for (const [k, row] of Object.entries(M.parts)) {
        const was = old(k), is = now(row, was, tree, M), signed = (entryOf(rel, row) || {}).inputs;
        const say = !signed ? ['not in the last list'] : !was ? ['no record of its last build'] : sha(was) !== signed ? ['its record is not the one the list was signed with']
            : [...is.filter((l) => !was.includes(l)).map((l) => `now ${l}`), ...was.filter((l) => !is.includes(l)).map((l) => `was ${l}`)];
        build[k] = say.length > 0;
        if (say.length) why.push(`${k}: ${say.slice(0, 6).join('; ')}${say.length > 6 ? `; and ${say.length - 6} more` : ''}`);
    }
    // every file has an owner: a part, or the list of what no part ships. Nobody knows what another one changes: every part is built
    const reads = new Set(Object.keys(M.parts).filter((k) => M.parts[k].reads).flatMap((k) => of(old(k), 'file'))), looks = any(Object.keys(M.parts).flatMap((k) => of(old(k), 'look')));
    const map = any([...Object.values(M.parts).flatMap((r) => r.map), ...M.notInput]), un = any(M.unshipped);
    for (const f of tree.keys()) {
        if (!reads.has(f) && !map(f) && !looks(f) && !un(f)) unowned.push(`${f}: no part owns it (schema/ci.json: a part's map, or unshipped)`);
        if (reads.has(f) && un(f) && !map(f)) bad.push(`${f}: unshipped in schema/ci.json, but a part reads it`);
    }
    if (unowned.length) { for (const k of Object.keys(build)) build[k] = true; why.push(`every part: ${unowned.slice(0, 6).join('; ')}${unowned.length > 6 ? `; and ${unowned.length - 6} more` : ''}`); }
    const jobs = (want) => new Set(Object.keys(build).filter(want).flatMap((k) => M.parts[k].jobs)), busy = jobs((k) => build[k]);
    return { build, idle: [...jobs(() => true)].filter((j) => !busy.has(j)), why, bad, unowned };
}

// every path a build read, sorted out: files of the tree, what stands for the outside (pins as files, tools), and what nothing stands for.
// compiled = the paths the compilers read, cmake = those CMake read, dirs = the include folders. src, build = the two folders as the build names them
function sort({ compiled, cmake = [], dirs = [], globs = [] }, src, build, tree, M) {
    const files = new Set(), looks = new Set(globs), tools = new Set(), bad = new Set(), used = new Set(), low = new Map([...tree.keys()].map((f) => [f.toLowerCase(), f]));
    const rel = (p, base) => (p.toLowerCase().startsWith(`${base.toLowerCase()}/`) ? p.slice(base.length + 1) : null);
    const own = (p) => { const r = rel(p, src); return r && (tree.has(r) ? r : low.get(r.toLowerCase())); };
    for (const p of [...compiled, ...cmake]) {
        const f = own(p), made = `${p}/`.startsWith(`${build}/`) && !p.includes('/_deps/'), r = f || made ? null : M.roots.find((x) => x.at.test(p));
        if (f) files.add(f);
        else if (made || (!r && rel(p, build))) continue;   // made by the build itself (_deps = what CMake fetched)
        else if (!r) bad.add(`${p}: read by the build, but neither in the repository nor under a row of ci.json roots`);
        else {
            used.add(r);
            const v = r.tool && p.match(r.at)[1];
            if (r.tool) tools.add(r.tool);
            if (r.tool && v !== M.tools[r.tool].version) bad.add(`${r.tool} ${v} built it, toolchain-pin.json says ${M.tools[r.tool].version} (${p})`);
        }
    }
    for (const f of [...tree.keys()].filter(any([...used].flatMap((r) => r.by)))) files.add(f);
    // an include folder with all below; the repository's root is one of every target (cmake/pm_folders.cmake), there only the folders
    // the read files stand in: where "folder/name.h" is looked for
    for (const d of dirs) { const r = rel(d, src); if (r && [...tree.keys()].some((f) => f.startsWith(`${r}/`))) looks.add(`${r}/**`); }
    if (dirs.some((d) => d.toLowerCase() === src.toLowerCase())) for (const p of compiled) { const f = own(p); if (f && f.includes('/')) looks.add(`${path.posix.dirname(f)}/*`); }
    return { files: [...files], looks: [...looks], tools: [...tools], bad: [...bad] };
}

// what ninja's records say about these targets of a build folder (read only: -n)
function ninja(dir, targets) {
    const cache = fs.readFileSync(path.join(dir, 'CMakeCache.txt'), 'utf8'), val = (k) => (cache.match(new RegExp(`^${k}:[^=]*=(.*?)\\r?$`, 'm')) || [])[1];
    const abs = (p) => path.resolve(dir, p.replace(/^"|"$/g, '')).replace(/\\/g, '/'), t = (...a) => run(val('CMAKE_MAKE_PROGRAM'), ['-n', '-C', dir, '-t', ...a]);
    let src = abs(val('PUSHMPC_SOURCE_DIR') || val('CMAKE_HOME_DIRECTORY'));
    while (!fs.existsSync(path.join(src, 'schema/ci.json'))) { if (src === path.dirname(src)) throw new Error(`${dir}: not a build of this repository`); src = path.dirname(src); }
    const goals = new Set([...t('inputs', ...targets), ...targets].filter(Boolean).map(abs)), compiled = new Set(goals), cmake = new Set(), dirs = new Set(), globs = new Set();
    let on = false;
    for (const l of t('deps')) { const o = l.match(/^(\S.*): #deps/); if (o) on = goals.has(abs(o[1])); else if (on && l.trim()) compiled.add(abs(l.trim())); }
    for (const l of t('query', 'build.ninja')) if (/^ {4}/.test(l) && !/outputs:/.test(l)) cmake.add(abs(l.trim().replace(/^\|\|? /, '')));
    for (const l of t('commands', ...targets)) for (const i of l.matchAll(/(?:^|\s)(?:[-/](?:external:)?I|-isystem)\s*("[^"]+"|\S+)/g)) dirs.add(abs(i[1]));
    for (const d of fs.readdirSync(path.join(dir, 'CMakeFiles'), { withFileTypes: true }).filter((x) => x.isDirectory() && /^\d/.test(x.name)))   // the compilers CMake found
        for (const f of fs.readdirSync(path.join(dir, 'CMakeFiles', d.name)).filter((x) => /^CMake\w+Compiler\.cmake$/.test(x)))
            for (const c of fs.readFileSync(path.join(dir, 'CMakeFiles', d.name, f), 'utf8').matchAll(/^set\(CMAKE_\w+_COMPILER "([^"]+)"\)/gm)) cmake.add(abs(c[1]));
    const vg = path.join(dir, 'CMakeFiles/VerifyGlobs.cmake');
    if (fs.existsSync(vg)) for (const g of fs.readFileSync(vg, 'utf8').matchAll(/file\(GLOB(_RECURSE)? NEW_GLOB .*?"([^"]+)"\)/g)) {
        const p = abs(g[2]); if (p.startsWith(`${src}/`)) globs.add(g[1] ? `${path.posix.dirname(p.slice(src.length + 1))}/**` : p.slice(src.length + 1));
    }
    return { compiled: [...compiled], cmake: [...cmake], dirs: [...dirs], globs: [...globs], src, build: abs('.') };
}

// trees = {tree: folder}; from = parts.json files, the last release's first; some = other parts are another job's (a part's id: all but it) -> {parts: {key: {inputs, lines}}, bad}
function record(trees, from, tree, M, some = false) {
    const parts = {}, bad = [], take = (b) => Object.entries(b).map(([n, targets]) => { const r = ninja(trees[n], targets); return sort(r, r.src, r.build, tree, M); });
    const have = (b) => b && Object.keys(b).every((n) => trees[n]);
    for (const [k, row] of Object.entries(M.parts)) {
        if (typeof some === 'string' && row.id !== some) continue;
        let got = [];
        const had = [].concat(from || []).map((f) => f.parts[k]).filter(Boolean), was = had.find((w) => sha(now(row, w.lines, tree, M)) === w.inputs);
        if (was && !have(row.checks)) { parts[k] = was; continue; }
        if (have(row.reads)) got = take(row.reads);
        else if (row.reads) {   // not built now, and no record of it holds
            if (had.length) parts[k] = had[0];
            if (!some) bad.push(`${k}: ${had.length ? 'changed' : 'has no record'}, and its build folders (${Object.keys(row.reads).join(', ')}) are not named`);
            continue;
        }
        else if (have(row.checks)) {   // a part another build system makes: this build of the same sources checks its map
            const in_ = any(row.map), no = any(M.notInput);
            for (const r of take(row.checks)) bad.push(...r.bad, ...r.files.filter((f) => !in_(f) && !no(f)).map((f) => `${f}: ${k} reads it, its map does not name it`));
        }
        bad.push(...got.flatMap((r) => r.bad));
        const ls = lines({ says: row.says, files: [...mapped(row, tree), ...got.flatMap((r) => r.files)], looks: got.flatMap((r) => r.looks), tools: [...row.tools, ...got.flatMap((r) => r.tools)] }, tree, M);
        parts[k] = { inputs: sha(ls), lines: ls };
    }
    return { parts, bad: [...new Set(bad)] };
}

// a finished file without what every build writes anew and nothing reads at run time: the link time (file header, exports, debug entries), the
// checksum, the /Brepro hash, a signature, the value of our BuildStamp (cmake/build-stamp.cmake). Each is found through the file's own headers
function bare(file) {
    const b = fs.readFileSync(file);
    if (b.toString('latin1', 0, 2) !== 'MZ') return b;   // no program file: a shader, a text
    const pe = b.readUInt32LE(60), opt = pe + 24, sections = opt + b.readUInt16LE(pe + 20), zero = (o, n) => { if (o + n > b.length) throw new Error(`${file}: cut short`); b.fill(0, o, o + n); };
    if (b.toString('latin1', pe, pe + 4) !== 'PE\0\0' || b.readUInt16LE(opt) !== 0x20b) throw new Error(`${file}: not a 64-bit program file`);
    const dir = (i) => (i < b.readUInt32LE(opt + 108) ? [b.readUInt32LE(opt + 112 + 8 * i), b.readUInt32LE(opt + 116 + 8 * i)] : [0, 0]);
    const at = (rva) => {   // where an address of the loaded program lies in the file
        for (let s = sections; s < sections + 40 * b.readUInt16LE(pe + 6); s += 40) { const from = b.readUInt32LE(s + 12); if (rva >= from && rva < from + b.readUInt32LE(s + 16)) return rva - from + b.readUInt32LE(s + 20); }
        throw new Error(`${file}: an address outside every section`);
    };
    const [exports] = dir(0), [resources, size] = dir(2), [signature] = dir(4), [debug, length] = dir(6), REPRO = 16;
    zero(pe + 8, 4); zero(opt + 64, 4); if (signature) zero(opt + 112 + 8 * 4, 8);
    if (exports) zero(at(exports) + 4, 4);
    for (let o = debug && at(debug), end = o + length; o < end; o += 28) { zero(o + 4, 4); if (b.readUInt32LE(o + 12) === REPRO) zero(b.readUInt32LE(o + 24), b.readUInt32LE(o + 16)); }
    if (resources) {
        const key = Buffer.from('BuildStamp\0', 'utf16le'), from = at(resources), k = b.subarray(from, from + size).indexOf(key), v = (from + k + key.length + 3) & ~3;   // a value begins at a multiple of 4
        if (k >= 0 && /^s-[0-9a-f]{10}$/.test(b.toString('utf16le', v, v + 24))) zero(v, 24);
    }
    return signature ? b.subarray(0, signature) : b;
}
// the files that make a part a new one, by name; empty = the same part. What cannot be judged (no file at all, one that is not whole) differs. skip = names left out
function differs(old, now, skip = []) {
    const [a, b] = [old, now].map((d) => new Set(!fs.existsSync(d) ? [] : fs.readdirSync(d, { recursive: true }).filter((f) => !fs.statSync(path.join(d, f)).isDirectory()).map((f) => f.replace(/\\/g, '/')).filter((f) => !skip.includes(f))));
    if (!a.size || !b.size) return ['(a folder without files)'];
    const equal = (f) => { try { return a.has(f) && b.has(f) && bare(path.join(old, f)).equals(bare(path.join(now, f))); } catch { return false; } };
    return [...new Set([...a, ...b])].sort().filter((f) => !equal(f));
}

module.exports = { load, treeOf, lines, entryOf, plan, sort, ninja, record, sha, differs };

if (require.main === module) {
    const [cmd, ...a] = process.argv.slice(2), M = load(), tree = treeOf(), at = (p) => rd(path.resolve(p));
    let bad = [];
    if (cmd === 'same' && a.length === 2) bad = differs(...a).map((f) => `${f} differs`);
    else if (cmd === 'plan') {
        const p = plan(a[0] ? at(a[0]) : null, a[1] ? at(a[1]) : null, tree, M);
        bad = p.bad; console.error(p.why.join('\n')); ci.print(p.build);
    } else if (cmd === 'record' && a[0]) {
        const from = [], s = a.indexOf('--some'), o = a.indexOf('--only'), some = o > 0 ? a.splice(o, 2)[1] : s > 0 && a.splice(s, 1).length > 0;
        if (o > 0 && !Object.values(M.parts).some((r) => r.id === some)) throw new Error(`--only: no part ${some}`);
        for (let i; (i = a.indexOf('--from')) > 0;) from.push(at(a.splice(i, 2)[1]));
        const r = record(Object.fromEntries(a.slice(1).map((x) => [x.slice(0, x.indexOf('=')), x.slice(x.indexOf('=') + 1)])), from, tree, M, some);
        const p = plan(null, r, tree, M); bad = r.bad.length ? r.bad : p.bad; if (!some && p.unowned.length) console.error(p.unowned.join('\n')); fs.writeFileSync(a[0], JSON.stringify({ version: 1, parts: r.parts }, null, 1) + '\n');
        console.log(Object.entries(r.parts).map(([k, p]) => `${k} ${p.inputs} (${p.lines.length} lines)`).join('\n'));
    } else throw new Error('parts.js: record <parts.json> [--from <parts.json>]... [--some | --only <part>] <tree>=<folder>... | plan [<release.json> <parts.json>] | same <old folder> <new folder>');
    for (const b of bad) console.error(`parts: ${b}`);
    process.exitCode = bad.length ? 1 : 0;
}
