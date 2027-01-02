#!/usr/bin/env node
// CI job selection from the ONE map, schema/ci.json (plan g08). GitHub path-filter semantics: * stays inside a folder, ** crosses.
//   workflows()             -> {file: text} for every .github/workflows/*.yml: each push / pull_request block gets its paths from the
//                              map and loses any branch-name filter, each job on a Mac the choice of its machine, but for those that name theirs (gen.js writes them; gen --check is the lint)
//   byHand(read)            -> the jobs a release runs that name a kind of Mac themselves, and its calls that do not hand on the input mac (tests/parts_test.js)
//   node schema/ci.js pick <workflow> [files...]
//                           -> <group>=true|false for the workflow's '<workflow>:<group>' rows (to $GITHUB_OUTPUT). Changed files:
//                              the ones given, else git diff against the push's before (PR: base); unknown base = every group true
'use strict';
const fs = require('fs');
const path = require('path');
const root = path.resolve(__dirname, '..');
const WF = '.github/workflows';
const map = () => JSON.parse(fs.readFileSync(path.join(root, 'schema/ci.json'), 'utf8'));

// a row's items as globs: the name of a list (a layer) or a glob itself
const resolve = (at, items, lists) => items.flatMap((i) => lists[i] || (i.includes('/') ? [i] : (() => { throw new Error(`ci.json ${at}: no layer ${i}`); })()));
// the globs of each map row: layers resolved, the row's own workflow file and its scripts/ci/<workflow> folder (when there) last
function groups(m = map()) {
    const out = {};
    for (const [k, items] of Object.entries(m.groups)) {
        const g = resolve(k, items, m.layers);
        const wf = k.split(':')[0], own = fs.existsSync(path.join(root, 'scripts/ci', wf)) ? [`scripts/ci/${wf}/**`] : [];
        out[k] = [...new Set([...g, `${WF}/${wf}.yml`, ...own])];
    }
    return out;
}
const glob = (g) => new RegExp('^' + g.replace(/[.+^${}()|[\]\\?]/g, '\\$&').replace(/\*\*\/|\*\*|\*/g, (s) => (s === '*' ? '[^/]*' : s === '**' ? '.*' : '(?:.*/)?')) + '$');
const hits = (globs, files) => files.some((f) => globs.some((g) => glob(g).test(f)));

// a workflow's trigger paths: the union of its rows
function triggers(wf, G = groups()) {
    return [...new Set(Object.keys(G).filter((k) => k.split(':')[0] === wf).flatMap((k) => G[k]))];
}

// the on: block rewritten: in push / pull_request, branch filters dropped and paths from the map (a mapped workflow without such a block fails);
// a push block also gets branches ['**'] (every branch, no name), so tag pushes (no path filter there) start only workflows with tags:
function rewrite(wf, text, G) {
    const L = text.split('\n'), ind = (s) => s.length - s.trimStart().length, key = (s) => (s.trim() && !s.trim().startsWith('#') ? ind(s) : 99);
    const want = triggers(wf, G), out = [];
    let on = false, ev = false, drop = false, seen = 0;
    for (const l of L) {
        if (key(l) === 0) on = /^on:\s*$/.test(l);
        if (on && key(l) === 2) { ev = /^  (push|pull_request):\s*$/.test(l); drop = false; out.push(l); if (ev && want.length) { seen++; out.push(`    paths: [${want.map((g) => `'${g}'`).join(', ')}]`); if (/push/.test(l)) out.push(`    branches: ['**']`); } continue; }
        if (on && ev && key(l) === 4) drop = /^    (paths|branches|branches-ignore):/.test(l);
        if (!(on && ev && drop && l.trim() && ind(l) >= 4)) out.push(l);
    }
    if (want.length && !seen) throw new Error(`ci.json names ${wf}, which has no push or pull_request trigger`);
    return out.join('\n');
}
// Which kind of Mac a job asks for: the attempt decides (scripts/toolchain-pin.json runners), so that repeating the jobs GitHub had no machine for asks for another kind. It
// stands in the runs-on of every Mac job but those that look at one system (comparisons, apple.yml's vt) or at whatever is newest (macos-latest: vsplugin.yml, pins.yml):
// a repeat keeps what the finished jobs handed on (no job can choose for another), and runs-on reads no env. Not in a matrix: a leg is named by its values. The input mac names
// the kind the first attempt asks for. A new job writes fromJSON('')[github.run_attempt] || '', and gen.js fills it in
const macs = () => JSON.parse(fs.readFileSync(path.join(root, 'scripts/toolchain-pin.json'), 'utf8')).runners.mac;
const CHOICE = /fromJSON\((?:(?!fromJSON\()[^\n])*?\)\[github\.run_attempt\] \|\| '[^'\n]*'/g;
function choice(labels = macs().labels, attempts = 6) {
    const from = (first) => `'${JSON.stringify(Object.fromEntries(Array.from({ length: attempts }, (_, n) => [n + 1, labels[(first + n) % labels.length]])))}'`;
    return `fromJSON(${labels.map((l, i) => (i ? `inputs.mac == '${l}' && ${from(i)} || ` : '')).join('')}${from(0)})[github.run_attempt] || '${labels[0]}'`;
}
function byHand(read = (f) => fs.readFileSync(path.join(root, f), 'utf8'), { comparisons } = macs()) {
    const files = new Set([`${WF}/release.yml`]), out = [];
    for (const f of files) for (const [i, l] of read(f).split('\n').entries()) {
        const says = l.replace(/(^|\s)#.*/, '').replace(CHOICE, ''), calls = says.match(/^ {4}uses: \.\/(\S+\.yml)/);
        if (calls) files.add(calls[1]);
        for (const [m] of says.matchAll(/\bmacos-(?:\d+|latest)[\w-]*/g)) if (!(comparisons[f] || []).includes(m)) out.push(`${f}:${i + 1}: ${m}`);
    }
    // a job of release.yml that calls a workflow with such a choice hands the input on, unless it asks for a piece no Mac makes
    for (const j of read(`${WF}/release.yml`).split(/^(?= {2}[\w-]+:)/m)) {
        const f = (j.match(/^ {4}uses: \.\/(\S+\.yml)/m) || [])[1], t = f ? read(f) : '';
        if (t.match(CHOICE) && !/\b(part: release|only: )/.test(j) && !(/\bmac: '?\$\{\{ inputs\.mac \}\}/.test(j) && /^ {2}workflow_call:\n(?: {4}.*\n| *#.*\n)*? {6}mac:/m.test(t))) out.push(`${f}: ${j.split(':')[0].trim()} hands it no mac`);
    }
    return out;
}
function workflows() {
    const G = groups(), files = {}, mac = choice();
    for (const f of fs.readdirSync(path.join(root, WF)).filter((n) => n.endsWith('.yml')).sort()) {
        const rel = `${WF}/${f}`;
        files[rel] = rewrite(f.slice(0, -4), fs.readFileSync(path.join(root, rel), 'utf8'), G).replace(CHOICE, () => mac);
    }
    return files;
}

function pick(wf, files) {
    const G = groups(), out = {};
    for (const k of Object.keys(G).filter((k) => k.startsWith(`${wf}:`))) out[k.split(':')[1]] = !files || hits(G[k], files);
    return out;
}

// <name>=true|false per row, to the log and to the job's outputs
function print(out) {
    const lines = Object.entries(out).map(([g, v]) => `${g}=${v}`);
    console.log(lines.join('\n'));
    if (process.env.GITHUB_OUTPUT) fs.appendFileSync(process.env.GITHUB_OUTPUT, lines.map((l) => l + '\n').join(''));
}

module.exports = { groups, glob, resolve, triggers, workflows, choice, byHand, pick, print };

if (require.main === module && process.argv[2] === 'pick') {
    const { execFileSync } = require('child_process'), git = (...a) => execFileSync('git', a, { encoding: 'utf8' });
    let files = process.argv.length > 4 ? process.argv.slice(4) : null;
    const base = process.env.GITHUB_EVENT_NAME === 'pull_request' ? process.env.PR_BASE : process.env.PUSH_BEFORE;
    if (!files && base && /[^0]/.test(base)) {
        try { git('fetch', '-q', '--no-tags', '--depth=1', 'origin', base); files = git('diff', '--name-only', base, 'HEAD').split('\n').filter(Boolean); } catch { files = null; }
    }
    print(pick(process.argv[3], files));
}
