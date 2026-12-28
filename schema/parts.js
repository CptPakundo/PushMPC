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
//   node schema/parts.js check [<tree>=<build folder>]...
//       holds the maps (ci.json "checks", "compiles"): every file of this repository that a part's shipped targets were made from, by the records of the
//       build folder (ninja, Makefiles, Visual Studio), must be in its map. The job that builds a part runs it on its folder; a folder proves the parts of
//       its own system only. packed=<folder>: the finished parts below it (each with its manifest.txt): a file in one that is a file of this repository was
//       copied there and must be in its map; a program or library in one that this repository makes must come from a target, a source or a script that the
//       part's row names; and a module named in ci.json "has" must say it was built with what stands there. Without a folder: what the data alone shows (a line that matches nothing, a source of a plain compiler call and
//       what it includes, what a Python script imports, a file no part owns, a workflow a part's workflow calls, a tree no job hands over). A part with sources in its map that nothing holds is built anew in every release
//   node schema/parts.js key <job> [<more>]
//       the cache key of what that job makes: a hash over the files ci.json "keys" names and the maps of the job's parts; record is red for a file read
//       by its build that is not among them
//   node schema/parts.js same <old folder> <new folder>
//       the finished files of a part, twice: prints those that differ, exit 1 if any does
// A file no part owns: both name it, and plan builds every part; one that only a job's key knows (ci.json keys): that job's parts. Exit 1: a file called unshipped that a part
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
        parts[k] = { id, os, arch, says, map: globs(k, [...(r.map || []), ...pack]), tools: [...(tools.package ? ['package'] : []), ...use], reads: r.reads, checks: r.checks, has: r.has || {}, compiles: globs(k, r.compiles), jobs: (r.jobs || {})[on] || (r.jobs || {})[''] || [] };
    }
    const keys = Object.fromEntries(Object.entries(m.keys || {}).map(([job, items]) => [job, [...globs(`keys ${job}`, items), ...m.roots.flatMap((r) => globs('roots', r.by)), ...Object.values(parts).filter((p) => p.jobs.includes(job)).flatMap((p) => p.map)]]));
    return { parts, tools, keys, ours: m.ours || [], unshipped: globs('unshipped', m.unshipped), notInput: globs('notInput', m.notInput),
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

// a part of sources whose map nothing proves: nobody would know what its map misses
const SOURCE = /[.](?:c|cc|cpp|cu|m|mm|hlsl|comp|metal)$/;
const unheld = (row, tree) => !row.reads && !row.checks && !row.compiles.length && mapped(row, tree).some((f) => SOURCE.test(f));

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
        const say = unheld(row, tree) ? ['nothing proves its map: built anew in every release'] : !signed ? ['not in the last list'] : !was ? ['no record of its last build'] : sha(was) !== signed ? ['its record is not the one the list was signed with']
            : [...is.filter((l) => !was.includes(l)).map((l) => `now ${l}`), ...was.filter((l) => !is.includes(l)).map((l) => `was ${l}`)];
        build[k] = say.length > 0;
        if (say.length) why.push(`${k}: ${say.slice(0, 6).join('; ')}${say.length > 6 ? `; and ${say.length - 6} more` : ''}`);
    }
    // every file has an owner: a part, or the list of what no part ships. Nobody knows what another one changes: every part is built
    const reads = new Set(Object.keys(M.parts).filter((k) => M.parts[k].reads).flatMap((k) => of(old(k), 'file'))), looks = any(Object.keys(M.parts).flatMap((k) => of(old(k), 'look')));
    const map = any([...Object.values(M.parts).flatMap((r) => r.map), ...M.notInput]), un = any(M.unshipped), keyed = Object.entries(M.keys).map(([j, g]) => [j, any(g)]);
    for (const f of tree.keys()) {
        if (reads.has(f) && un(f) && !map(f)) bad.push(`${f}: unshipped in schema/ci.json, but a part reads it`);
        if (reads.has(f) || map(f) || looks(f) || un(f)) continue;
        const near = keyed.filter(([, g]) => g(f)).map(([j]) => j), theirs = Object.keys(build).filter((k) => M.parts[k].jobs.some((j) => near.includes(j)));
        for (const k of theirs) build[k] = true;
        if (theirs.length) why.push(`${theirs.join(', ')}: ${f}: only the key of the job ${near.join(', ')} knows it`); else unowned.push(`${f}: no part owns it (schema/ci.json: a part's map, or unshipped)`);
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
    let on = false, records = 0;
    for (const l of t('deps')) { const o = l.match(/^(\S.*): #deps/); if (o) { on = goals.has(abs(o[1])); records += on && targets.some((x) => slash(o[1]).includes(`CMakeFiles/${x}.dir/`)); } else if (on && l.trim()) compiled.add(abs(l.trim())); }
    for (const l of t('query', 'build.ninja')) if (/^ {4}/.test(l) && !/outputs:/.test(l)) cmake.add(abs(l.trim().replace(/^\|\|? /, '')));
    for (const l of t('commands', ...targets)) for (const i of l.matchAll(/(?:^|\s)(?:[-/](?:external:)?I|-isystem)\s*("[^"]+"|\S+)/g)) dirs.add(abs(i[1]));
    for (const d of fs.readdirSync(path.join(dir, 'CMakeFiles'), { withFileTypes: true }).filter((x) => x.isDirectory() && /^\d/.test(x.name)))   // the compilers CMake found
        for (const f of fs.readdirSync(path.join(dir, 'CMakeFiles', d.name)).filter((x) => /^CMake\w+Compiler\.cmake$/.test(x)))
            for (const c of fs.readFileSync(path.join(dir, 'CMakeFiles', d.name, f), 'utf8').matchAll(/^set\(CMAKE_\w+_COMPILER "([^"]+)"\)/gm)) cmake.add(abs(c[1]));
    const vg = path.join(dir, 'CMakeFiles/VerifyGlobs.cmake');
    if (fs.existsSync(vg)) for (const g of fs.readFileSync(vg, 'utf8').matchAll(/file\(GLOB(_RECURSE)? NEW_GLOB .*?"([^"]+)"\)/g)) {
        const p = abs(g[2]); if (p.startsWith(`${src}/`)) globs.add(g[1] ? `${path.posix.dirname(p.slice(src.length + 1))}/**` : p.slice(src.length + 1));
    }
    return { compiled: [...compiled], cmake: [...cmake], dirs: [...dirs], globs: [...globs], src, build: abs('.'), records };
}

// trees = {tree: folder}; from = parts.json files, the last release's first; some = other parts are another job's (a part's id: all but it) -> {parts: {key: {inputs, lines}}, bad}
function record(trees, from, tree, M, some = false, look = ninja) {
    const parts = {}, bad = [], take = (b) => Object.entries(b).map(([n, targets]) => { const r = look(trees[n], targets); return sort(r, r.src, r.build, tree, M); });
    const have = (b) => b && Object.keys(b).every((n) => trees[n]);
    for (const [k, row] of Object.entries(M.parts)) {
        if (typeof some === 'string' && row.id !== some) continue;
        let got = [];
        const had = [].concat(from || []).map((f) => f.parts[k]).filter(Boolean), was = had.find((w) => sha(now(row, w.lines, tree, M)) === w.inputs);
        if (was) { parts[k] = was; continue; }
        if (have(row.reads)) got = take(row.reads);
        else if (row.reads) {   // not built now, and no record of it holds
            if (had.length) parts[k] = had[0];
            if (!some) bad.push(`${k}: ${had.length ? 'changed' : 'has no record'}, and its build folders (${Object.keys(row.reads).join(', ')}) are not named`);
            continue;
        }
        bad.push(...got.flatMap((r) => r.bad));
        const ls = lines({ says: row.says, files: [...mapped(row, tree), ...got.flatMap((r) => r.files)], looks: got.flatMap((r) => r.looks), tools: [...row.tools, ...got.flatMap((r) => r.tools)] }, tree, M);
        for (const j of row.jobs.filter((x) => M.keys[x])) { const in_ = any(M.keys[j]); bad.push(...of(ls, 'file').filter((f) => !in_(f)).map((f) => `${f}: ${k} reads it, the cache key of the job ${j} (ci.json keys) does not name it`)); }
        parts[k] = { inputs: sha(ls), lines: ls };
    }
    return { parts, bad: [...new Set(bad)] };
}

// ---- the check of the maps
const slash = (p) => p.replace(/\\/g, '/').replace(/^[a-z]:/, (d) => d.toUpperCase()), text = (f, as = 'utf8') => fs.readFileSync(f, as);
// a build folder as its own files name it (a container's paths are not this machine's): src, build = the names of the two folders, os, arch = the system and
// processor it builds for (arch '': not said), at() = a file of it here, targets = CMake's targets with their folders
function folder(dir, tree) {
    if (!fs.existsSync(path.join(dir, 'CMakeFiles/TargetDirectories.txt'))) throw new Error(`${dir}: no build folder that CMake finished`);
    const cache = text(path.join(dir, 'CMakeCache.txt')), val = (k) => slash((cache.match(new RegExp(`^${k}:[^=]*=(.*?)\\r?$`, 'm')) || [])[1] || '');
    const build = val('CMAKE_CACHEFILE_DIR'), home = val('CMAKE_HOME_DIRECTORY').split('/'), n = home.findIndex((_, i) => i && tree.has([...home.slice(i), 'CMakeLists.txt'].join('/')));
    if (n < 0) throw new Error(`${dir}: not a build of this repository`);
    const abs = (p) => path.posix.normalize(/^([a-z]:)?\//i.test(slash(p)) ? slash(p) : `${build}/${slash(p)}`);
    const at = (p) => (`${abs(p)}/`.toLowerCase().startsWith(`${build}/`.toLowerCase()) ? path.join(dir, abs(p).slice(build.length)) : null);
    const made = fs.readdirSync(path.join(dir, 'CMakeFiles')).map((d) => path.join(dir, 'CMakeFiles', d, 'CMakeSystem.cmake')).find((f) => fs.existsSync(f));
    const of = (k) => (text(made).match(new RegExp(`set\\(CMAKE_SYSTEM_${k} "([^"]*)"\\)`)) || [])[1] || '', system = of('NAME'), cpu = of('PROCESSOR'), arch = /^(amd64|x86_64|x64)$/i.test(cpu) ? 'x64' : /^(arm64|aarch64)$/i.test(cpu) ? 'arm64' : '', os = { Windows: 'windows', Linux: 'linux', Darwin: 'macos', Android: 'android' }[system];
    if (!os) throw new Error(`${dir}: built for ${system}, a system no part has`);
    const targets = new Map(text(path.join(dir, 'CMakeFiles/TargetDirectories.txt')).split(/\r?\n/).filter(Boolean).map((l) => [slash(l).match(/([^/]+)[.]dir$/), abs(l)]).filter(([m]) => m).map(([m, d]) => [m[1], d]));
    return { dir, src: home.slice(0, n).join('/'), build, os, arch, abs, at, targets };
}
// one target of a folder: every path it was made from, its libraries' with it; null = it was not built there (a source of its own has no record, whatever
// its libraries have). Three records for one question
function madeFrom(F, target) {
    if (fs.existsSync(path.join(F.dir, 'build.ninja'))) { const r = ninja(F.dir, [target]); return r.records && [...r.compiled, ...r.cmake]; }
    return (fs.existsSync(path.join(F.dir, 'Makefile')) ? makefiles : studio)(F, target);
}
// Makefiles: the rules of every target's build.make, and the list the compiler left beside each object
function makefiles(F, target) {
    if (!F.rules) {
        F.rules = new Map();
        for (const d of F.targets.values()) if (fs.existsSync(path.join(F.at(d), 'build.make'))) for (const l of text(path.join(F.at(d), 'build.make')).split(/\r?\n/)) {
            const r = l.match(/^([^\s#.][^=]*?|[.][^A-Z=][^=]*?): (\S.*)$/); if (!r) continue;
            const [to, from] = r.slice(1).map((x) => F.abs(x.replace(/\\(?=[ #])/g, ''))); F.rules.set(to, [...(F.rules.get(to) || []), from]);
        }
        const block = text(path.join(F.dir, 'CMakeFiles/Makefile.cmake')).match(/set\(CMAKE_MAKEFILE_DEPENDS([^)]*)\)/);
        F.cmake = [...(block ? block[1] : '').matchAll(/"([^"]+)"/g)].map((m) => F.abs(m[1]));
    }
    const seen = new Set(), todo = [`${F.targets.get(target)}/build`]; let records = 0;
    for (let p; (p = todo.pop());) {
        if (seen.has(p)) continue;
        seen.add(p); todo.push(...(F.rules.get(p) || []));
        const d = F.at(`${p}.d`); if (!d || !fs.existsSync(d)) continue;
        const read = text(d).replace(/\\\r?\n/g, ' ').replace(/^[^]*?:(?=\s)/, '').match(/(?:\\ |\S)+/g) || [];
        if (read.length && p.startsWith(`${F.targets.get(target)}/`)) records++;
        todo.push(...read.map((x) => F.abs(x.replace(/\\(?=[ #])/g, ''))));
    }
    return records ? [...seen, ...F.cmake] : null;
}
// Visual Studio: a project's sources, build steps and referred projects, and the lists its tools left (the paths in capitals)
function studio(F, target) {
    const seen = new Set(), files = new Set(), todo = [path.join(F.at(F.targets.get(target)), '../..', `${target}.vcxproj`)]; let records = 0;
    for (let p; (p = todo.pop());) {
        if (seen.has(p.toLowerCase()) || !fs.existsSync(p)) continue;
        seen.add(p.toLowerCase());
        const x = text(p).replace(/&amp;/g, '&'), here = path.dirname(p), name = path.basename(p, '.vcxproj');
        for (const m of x.matchAll(/<(ProjectReference|\w+) Include="([^"]+)"/g)) if (m[1] === 'ProjectReference') todo.push(F.at(m[2]) || path.join(here, m[2])); else if (/[\\/]/.test(m[2])) files.add(F.abs(m[2]));
        for (const m of x.matchAll(/<AdditionalInputs[^>]*>([^<]*)</g)) for (const f of m[1].split(';')) if (/^[a-z]:/i.test(f)) files.add(F.abs(f));
        const logs = path.join(here, `${name}.dir`); if (!fs.existsSync(logs)) continue;
        for (const f of fs.readdirSync(logs, { recursive: true }).filter((n) => /[.]read[.][\w.]*tlog$/i.test(n))) {
            if (name === target && /(^|[\\/])CL[.]/i.test(f)) records++;
            for (const l of text(path.join(logs, f), 'utf16le').split(/\r?\n/)) for (const q of l.replace(/^[^A-Za-z]*/, '').split('|')) if (/^[a-z]:/i.test(q)) files.add(F.abs(q));
        }
    }
    return records ? [...files] : null;
}
// a source of a plain compiler call with every file of the repository it includes: beside the including file, else those of that name the map has, else
// each one of that name (which folders the compiler looks in is in no data). A Python script's imports the same way, tools that ship in no part too
function included(sources, tree, M, read, in_) {
    const seen = new Set(), todo = [...sources], names = [...tree.keys()].filter((f) => !any(M.unshipped)(f));
    for (let f; (f = todo.pop());) {
        if (seen.has(f)) continue;
        seen.add(f);
        const py = f.endsWith('.py'), all = py ? [...tree.keys()] : names;
        for (const [, is] of read(f).matchAll(py ? /^\s*(?:import|from)\s+(\w+)/gm : /^\s*#\s*(?:include|import)\s*"([^"]+)"/gm)) {
            const want = py ? `${is}.py` : is, near = path.posix.join(path.posix.dirname(f), want);
            const same = tree.has(near) ? [near] : want.startsWith('.') ? [] : all.filter((n) => n === want || n.endsWith(`/${want}`));
            todo.push(...(same.some(in_) ? same.filter(in_) : same));
        }
    }
    return [...seen];
}
// a program or library: by its ending, or its first bytes (Linux and Mac programs have none); base: its name without what differs by system
const PROGRAM = /[.](?:dll|exe|com|ax|dylib|so(?:[.][\d.]+)?)$/, program = (f, b) => PROGRAM.test(f) || /^(?:7f454c46|cffaedfe|feedfacf|cafebabe)/.test(b.toString('hex', 0, 4));
const base = (f) => path.posix.basename(f).replace(PROGRAM, '').replace(/^lib/, '');
// who in this repository makes a program or library, by its base: a CMake target {target}, a compiler call {sources}, a build script that is told its name
// or gives it one with a version {script} (base up to the version). needs = a target's own needs; loose = targets whose file only the build knows by name
function makers(names, read) {
    const made = {}, needs = {}, loose = new Set(), add = (n, by) => (made[n] = made[n] || []).push(by), ours = names.filter((f) => !/(?:^|[/])tests?[/]/.test(f));
    for (const s of ours.filter((f) => /(?:CMakeLists[.]txt|[.]cmake)$/.test(f)).map(read)) {
        for (const [, t, to] of s.matchAll(/add_dependencies\(\s*([\w.-]+)\s([^)]*)\)/g)) needs[t] = [...(needs[t] || []), ...to.split(/\s+/)];
        for (const [, kind, t, how] of s.matchAll(/add_(executable|library)\(\s*([\w.-]+)\s*(\w*)/g)) {
            if (kind === 'library' && !['SHARED', 'MODULE'].includes(how)) continue;
            const as = (s.match(new RegExp(`set_target_properties\\(\\s*${t.replace(/[.]/g, '[.]')}\\s[^)]*?\\bOUTPUT_NAME\\s+"?([^\\s")]+)`)) || [, t])[1];
            if (as.includes('$')) loose.add(t); else add(as, { target: t });
        }
    }
    for (const f of ours.filter((x) => /[.](?:sh|ps1|yml|cmd)$/.test(x))) for (const l of read(f).replace(/\\\r?\n/g, ' ').split(/\r?\n/)) {
        const out = l.match(/\s-o\s+"?\S*?([\w.-]+)"?(?=\s|$)/), sources = [...l.matchAll(/([\w.-]+[.](?:c|cc|cpp|m|mm))(?=["\s]|$)/g)].map((m) => m[1]), name = l.match(/^\s*name="([\w.-]+-)\$[^"]*"/), sub = l.match(/\bsh\s+"?[^\s"]*?((?:app|routes|scripts)[/][\w/.-]*?build[\w-]*[.]sh)"?\s+"[^\s"]*[/]([\w.-]+)"/);
        if (out && sources.length) add(base(out[1]), { sources });
        if (name) add(base(name[1]), { script: f });
        if (sub) add(base(sub[2]), { script: sub[1] });
    }
    return { made, needs, loose };
}
// the finished parts below a folder: [key of the part, the files of the repository it carries as they are, each under every name it has here, its folder, its programs and libraries]
function packed(dir, tree, M) {
    const blobs = new Map(); for (const [f, b] of tree) blobs.set(b, [...(blobs.get(b) || []), f]);
    const blob = (b) => crypto.createHash('sha1').update(`blob ${b.length}\0`).update(b).digest('hex');
    return fs.readdirSync(dir, { recursive: true }).filter((f) => path.basename(f) === 'manifest.txt').map((f) => path.join(dir, path.dirname(f))).map((d) => {
        const says = text(path.join(d, 'manifest.txt')), val = (k) => (says.match(new RegExp(`^${k}=(.*?)\\r?$`, 'm')) || [])[1], c = JSON.parse(val('contract') || '{}'), os = [].concat(c.os || 'windows')[0], arch = [].concat(c.arch || [])[0] || val('arch') || 'x64', id = val('component');
        const key = [`${id}-${os}-${arch}`, `${id}-${os}`, id].find((k) => M.parts[k]); if (!key) throw new Error(`${d}: ci.json parts has no ${id} for ${os}`);
        const all = fs.readdirSync(d, { recursive: true }).filter((f) => fs.statSync(path.join(d, f)).isFile() && fs.statSync(path.join(d, f)).size).map((f) => [f.replace(/\\/g, '/'), fs.readFileSync(path.join(d, f))]);
        return [key, all.map(([, b]) => blobs.get(blob(b)) || blobs.get(blob(Buffer.from(b.toString('latin1').replace(/\r\n/g, '\n'), 'latin1')))).filter(Boolean), d, all.filter(([f, b]) => program(f, b)).map(([f]) => f)];
    });
}
// trees = {tree: build folder}, read = the text of a file of the tree -> {bad, said: what was looked at}; no tree: what the data alone shows
function check(trees, tree, M, read = (f) => (fs.existsSync(path.join(root, f)) ? text(path.join(root, f)) : '')) {
    const bad = new Set(), said = [], names = [...tree.keys()], keys = Object.entries(M.parts), no = any(M.notInput);
    const hold = (k, row, files) => { const in_ = any(row.map); for (const f of files) if (!in_(f) && !no(f)) bad.add(`${f}: ${k} is made from it, its map does not name it`); };
    if (!Object.keys(trees).length) data();
    function data() {
        for (const [k, row] of keys) {
            for (const g of new Set([...row.map, ...row.compiles])) if (!names.some(any([g]))) bad.add(`${k}: ${g} matches no file`);
            hold(k, row, included([...names.filter(any(row.compiles)), ...mapped(row, tree).filter((f) => f.endsWith('.py'))], tree, M, read, any(row.map)));
            if (unheld(row, tree)) said.push(`${k}: nothing proves its map, it is built anew in every release`);
        }
        for (const [j, globs] of Object.entries(M.keys)) for (const g of new Set(globs)) if (!names.some(any([g]))) bad.add(`keys ${j}: ${g} matches no file`);
        // what ninja's records alone would show: a file none of the lists knows. It makes a release build every part (plan)
        const known = any([...keys.flatMap(([, r]) => r.map), ...Object.values(M.keys).flat(), ...M.unshipped, ...M.notInput]); for (const f of names) if (!known(f)) bad.add(`${f}: no part owns it (schema/ci.json: a part's map, a job's key, or unshipped)`);
        // a workflow that a job of a part's workflow calls makes a piece of what release.yml's job gets from there: one of that job's parts, or its key, names it
        const jobs = (f) => [...`${read(f)}\n`.replace(/\r/g, '').matchAll(/^ {2}([\w-]+):\n((?: {4}.*\n|\n)+)/gm)], calls_ = (t) => (t.match(/^ {4}uses: [.][/]([.]github[/]workflows[/]\S+[.]yml)/m) || [])[1];
        for (const [, j, t] of jobs('.github/workflows/release.yml')) {
            const theirs = keys.filter(([, r]) => r.jobs.includes(j)), known = any([...theirs.flatMap(([, r]) => r.map), ...(M.keys[j] || [])]), given = (a, v) => new RegExp(`\\b${a}: '?${v}\\b`).test(t);
            for (const [k, r] of theirs) if (calls_(t) && !any([...r.map, ...(M.keys[j] || [])])(calls_(t))) bad.add(`${calls_(t)}: the job ${j} makes ${k} there, its map or the job's key does not name it`);
            if (theirs.length && calls_(t)) for (const [, i, u] of jobs(calls_(t))) {
                const c = calls_(u), only = [...u.matchAll(/inputs[.](\w+) == '([^']+)'/g)];   // the job is asked for by an input: does this call give it
                if (c && !known(c) && (!only.length || only.some(([, a, v]) => given(a, v)))) bad.add(`${c}: the job ${i} of ${calls_(t)} calls it for ${theirs.map(([k]) => k).join(', ')}, whose map or key does not name it`);
            }
        }
        const wanted = new Set(keys.flatMap(([, r]) => Object.keys(r.checks || {}))), all = (what) => names.filter((f) => what.test(f)).map(read).join('\n');
        const calls = all(/^([.]github|scripts|routes)[/].*[.](yml|sh|ps1)$/).split(/\r?\n/).filter((l) => /parts[.]js"? check /.test(l)).join('\n'), cmake = all(/(CMakeLists[.]txt|[.]cmake)$/);
        for (const n of wanted) if (!calls.includes(` ${n}=`)) bad.add(`${n}: ci.json checks names this build folder, no job hands it to parts.js check`);
        for (const t of new Set(keys.flatMap(([, r]) => Object.values(r.checks || {}).flat()))) if (!new RegExp(`add_(?:library|executable)\\(\\s*${t.replace(/[.]/g, '[.]')}\\s`).test(cmake)) bad.add(`${t}: ci.json checks names this target, no CMake file makes it`);
        const say = all(/^(routes|engine|pmml)[/].*[.](cpp|c|mm)$/); for (const w of new Set(keys.flatMap(([, r]) => Object.values(r.has).flat()))) if (!say.includes(`" ${w}"`)) bad.add(`${w}: ci.json has asks for it, no module says it (base/built_with.h)`);
        if (!calls.includes(' packed=')) bad.add('packed: no job hands its finished parts to parts.js check');
    }
    // what a finished part is packed from: whoever makes a program or library in it stands in its row. Another maker's file is only named: no data says from which package it came
    function from(parts) {
        const { made, needs, loose } = makers(names, read);
        for (const [k, , , files] of parts) {
            const row = M.parts[k], in_ = any(row.map), src = names.filter(any(row.compiles)).map((f) => path.posix.basename(f)), own = new Set([row.reads, row.checks].flatMap((r) => Object.values(r || {}).flat()).map((t) => path.posix.basename(t))), others = [];
            for (const t of own) for (const x of needs[t] || []) own.add(x);
            const outs = new Set([...own].map(base)), is = (m) => (m.target ? own.has(m.target) : m.sources ? m.sources.every((s) => src.includes(s)) : in_(m.script));
            for (const f of files) {
                const by = made[base(f)] || made[base(f).replace(/-\d.*$/, '-')];
                if (outs.has(base(f)) || (by && by.some(is))) continue;
                if (by) bad.add(`${f}: ${k} carries it, made by ${[...new Set(by.flatMap((m) => m.target || m.sources || m.script))].join(', ')}: the part's row names none of them (ci.json reads, checks, compiles, map)`);
                else if ([...own].some((t) => loose.has(t))) continue;
                else if (M.ours.some((o) => base(f).toLowerCase().startsWith(o))) bad.add(`${f}: ${k} carries it, its name is ours and nothing here is found to make it (schema/parts.js makers)`);
                else others.push(f);
            }
            if (others.length) said.push(`${k}: of other makers, by name: ${others.join(', ')}`);
        }
    }
    for (const [n, dir] of Object.entries(trees)) {
        if (n === 'packed') {
            const parts = packed(dir, tree, M); if (!parts.length) bad.add(`packed: no finished part (manifest.txt) below ${dir}`);
            from(parts);
            for (const [k, , d] of parts) for (const [f, words] of Object.entries(M.parts[k].has)) {
                const says = fs.existsSync(path.join(d, f)) ? text(path.join(d, f), 'latin1').match(/pushmpc built with:([^;\0]*);/) : null, lacks = words.filter((w) => !says || !says[1].split(' ').includes(w));
                if (lacks.length) bad.add(`${k}: ${f} was not built with ${lacks.join(', ')} (${says ? `it says:${says[1]}` : fs.existsSync(path.join(d, f)) ? 'it does not say what it has' : 'it is not there'})`); else said.push(`${k}: ${f} has${says[1]}`);
            }
            for (const [k, same] of parts) { const in_ = any(M.parts[k].map); for (const f of same) if (!f.some((x) => in_(x) || no(x))) bad.add(`${f[0]}: ${k} carries it, its map does not name it`); said.push(`${k}: ${same.length} files of the repository in its package`); }
            continue;
        }
        const F = folder(dir, tree), mine = keys.filter(([, r]) => (r.checks || {})[n] && (!r.os || r.os === F.os) && (!r.arch || !F.arch || r.arch === F.arch));
        if (!mine.length) bad.add(`${n}: no part for ${F.os} is checked by this build folder (schema/ci.json)`);
        const got = {}, files = (t) => (got[t] = got[t] || (F.targets.has(t) && madeFrom(F, t)));
        for (const [k, row] of mine) {
            const built = row.checks[n].filter(files);
            if (!built.length) bad.add(`${n}: ${k}: none of ${row.checks[n].join(', ')} was built in ${dir}: its records prove nothing`);
            const f = sort({ compiled: built.flatMap(files) }, F.src, F.build, tree, { ...M, roots: [] }).files;
            hold(k, row, f); if (built.length) said.push(`${k}: ${built.join(', ')} of ${n}: ${f.length} files of the repository`);
        }
    }
    return { bad: [...bad], said };
}
const keyOf = (job, tree, M, more = '') => { const in_ = any(M.keys[job]); return `pushmpc-${job}-out-v4-${more}-${sha([...tree].filter(([f]) => in_(f)).map((x) => x.join(' ')).sort()).slice(0, 40)}`; };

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

module.exports = { load, treeOf, lines, entryOf, plan, sort, ninja, record, check, keyOf, sha, differs };

if (require.main === module) {
    const [cmd, ...a] = process.argv.slice(2), M = load(), tree = treeOf(), at = (p) => rd(path.resolve(p));
    let bad = [];
    if (cmd === 'same' && a.length === 2) bad = differs(...a).map((f) => `${f} differs`);
    else if (cmd === 'check') {
        const r = check(Object.fromEntries(a.map((x) => [x.slice(0, x.indexOf('=')), x.slice(x.indexOf('=') + 1)])), tree, M);
        bad = r.bad; if (r.said.length) console.log(r.said.join('\n'));
    } else if (cmd === 'key' && M.keys[a[0]]) console.log(keyOf(a[0], tree, M, a[1]));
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
    } else throw new Error('parts.js: record <parts.json> [--from <parts.json>]... [--some | --only <part>] <tree>=<folder>... | plan [<release.json> <parts.json>] | check [<tree>=<folder>]... | key <job> [<more>] | same <old folder> <new folder>');
    for (const b of bad) console.error(`parts: ${b}`);
    process.exitCode = bad.length ? 1 : 0;
}
