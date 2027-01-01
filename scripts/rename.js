#!/usr/bin/env node
// The change of the product's name over the whole tree, by the table schema/names.json "rename" (its note says what each field is). Nothing is typed here:
// a new exception, another way to write the name, a kind of place is a row there.
//   node scripts/rename.js --dry     what run would do, counted by kind; nothing is changed
//   node scripts/rename.js run       files, folders and texts, the names table's values among them; then schema/gen.js. A clean tree only; a second run changes nothing
//                                    --engine <a repository>: where the engine's tag is taken from (default: its address in scripts/engine-pin.json). Our patch on it holds
//                                    the name too, so the pin of the finished engine tree is made again; before that the old one must come out as pinned
//   node scripts/rename.js run --done repository     the rows that waited for that word go too (stay ... until)
//   node scripts/rename.js --check   exit 1: a place left without a row that says why, a way to write the name that no row knows, a row that holds nothing
// Bytes stay as they are but for the name: line ends, encodings and file modes are not read. A file with a zero byte is never changed; one that holds the name is refused.
'use strict';
const fs = require('fs');
const crypto = require('crypto');
const os = require('os');
const path = require('path');
const { execFileSync } = require('child_process');

const quote = (s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
const TABLE = 'schema/names.json';
const read = (root, f) => fs.readFileSync(path.join(root, f), 'latin1');   // latin1: every byte is one character and goes back as it came
const git = (root, ...a) => execFileSync('git', ['-C', root, ...a], { maxBuffer: 1 << 28 }).toString();
const files = (root) => git(root, 'ls-files', '-z').split('\0').filter((f) => f && fs.existsSync(path.join(root, f)));
// the table's own section names the old writings as data: it is never changed as text (cut: where it begins)
const cut = (f, s) => f === TABLE ? s.indexOf('\n  "rename": {') + 1 || s.length : s.length;

function rules(table, done = table.rename.done) {
    const r = table.rename, forms = Object.keys(r.forms), words = Object.keys(r.words), alt = (l) => l.map(quote).join('|');
    const name = new RegExp(`${alt([...forms].sort((a, b) => b.length - a.length))}|\\b(?:${alt(words)})\\b`, 'g');
    return {
        r, name, to: (m) => r.forms[m] || r.words[m],
        stay: r.stay.filter((x) => !done.includes(x.until)).map((x) => ({ ...x, re: new RegExp(x.text, 'g'), files: new RegExp(x.in || ''), held: 0 })),
        any: /push(?:<[^<>\n]*>|[^A-Za-z0-9\n]){0,6}mpc|push\[?m?\[(?=\w*[mpc]\w*\])/gi,   // the name however it is written; what is no form is unknown
        counted: [/cmp\w*\([^;\n]*"[^"\n]*<N>[^"\n]*", *\d+\)/, /%\d+%[^%\n]*<N>/, /<N>[^\n]*\bSubstring\(\d+\)/].map((x) => new RegExp(x.source.replace('<N>', `(?:${alt(forms)})`), 'g')),
    };
}
// s with the name changed, but where a stay row holds it; at: every place that is (or would be) changed
function change(R, f, s, at) {
    const held = [];
    for (const x of R.stay) if (x.files.test(f)) for (const m of s.matchAll(x.re)) { held.push([m.index, m.index + m[0].length]); x.held++; }
    return s.replace(R.name, (m, i) => { if (held.some(([a, b]) => i >= a && i < b)) return m; if (at) at.push([i, m]); return R.to(m); });
}
const line = (s, i) => s.slice(0, i).split('\n').length;

// what stands in the way of a run, as sentences: unknown writings, names that become one or the old one again, letters that are counted, binary files, two files at one place
function faults(R, tree) {
    const known = new Set(Object.entries(R.r.forms).flat()), bad = [], olds = new Map(), news = new Set(), paths = new Set(tree.map((x) => x.f));
    const token = /[A-Za-z0-9_$]+/g;
    for (const { f, s, bin } of tree) {
        const to = change(R, f, f);
        if (to !== f && paths.has(to)) bad.push(`${f}: there is a ${to} already`);
        if (bin) { if (R.any.test(s.replace(/\0/g, ''))) bad.push(`${f}: a binary file holds the name`); R.any.lastIndex = 0; continue; }
        const t = s.slice(0, cut(f, s));
        for (const m of [...f.matchAll(R.any), ...t.matchAll(R.any)]) if (!known.has(m[0])) bad.push(`${f}:${line(t, m.index)}: "${m[0]}" is no known way to write the name (names.json rename.forms)`);
        for (const c of R.counted) for (const m of t.matchAll(c)) bad.push(`${f}:${line(t, m.index)}: counts the letters of the name: ${m[0].slice(0, 100)}`);
        if (f === TABLE) continue;
        for (const m of t.matchAll(token)) {
            const n = m[0].replace(R.name, R.to);
            if (n === m[0]) { news.add(n); continue; }
            if (n.search(R.name) >= 0) bad.push(`${f}:${line(t, m.index)}: ${m[0]} would become ${n}, which holds the old name again (names.json rename.forms)`);
            (olds.get(n) || olds.set(n, new Set()).get(n)).add(m[0]);
        }
    }
    for (const [n, o] of olds) if ((o.size > 1 || news.has(n)) && !R.r.merge[n]) bad.push(`${[...o].join(', ')}${news.has(n) ? ` and the ${n} that is there` : ''} would become one name (names.json rename.merge)`);
    return bad;
}
const load = (root) => files(root).filter((f) => fs.lstatSync(path.join(root, f)).isFile()).map((f) => { const s = read(root, f); return { f, s, bin: s.includes('\0') }; });

function kindOf(R, s, i, m) {
    const from = s.lastIndexOf('\n', i - 1) + 1, to = (s.indexOf('\n', i) + 1 || s.length + 1) - 1, mark = (x) => x.replace(R.name, (y) => R.r.words[y] ? '\x02' : y === y.toUpperCase() ? '\x03' : '\x01');
    const a = mark(s.slice(Math.max(from, i - 120), i)), b = mark(s.slice(i + m.length, Math.min(to, i + m.length + 120))), l = a + mark(m) + b;
    for (const k of R.r.kinds) {
        k.re = k.re || new RegExp(k.is.replace(/<([NUW])>/g, (_, w) => ({ N: '[\x01\x03]', U: '\x03', W: '\x02' })[w]), 'g');
        for (const x of l.matchAll(k.re)) if (x.index <= a.length && x.index + x[0].length > a.length) return k;
    }
    return { id: 'no kind', must: 'change', why: '' };
}

// the git tree of the engine with our patch on it (scripts/engine-tree.ps1 lays the same one down as files): in a repository of its own, nothing is checked out
const PIN = 'scripts/engine-pin.json';
function engineTree(root, source, at) {
    const p = JSON.parse(read(root, PIN)).engine;
    if (!fs.existsSync(path.join(at, 'HEAD'))) { git(at, 'init', '-q', '--bare'); git(at, 'fetch', '-q', '--depth', '1', '--no-tags', source || `https://github.com/${p.repository}.git`, `refs/tags/${p.tag}`); }
    if (git(at, 'rev-parse', 'FETCH_HEAD^{commit}').trim() !== p.commit) throw new Error(`${p.tag} is not the pinned commit`);
    git(at, 'read-tree', p.commit); git(at, 'apply', '--cached', '--whitespace=nowarn', path.join(root, p.patch));
    return git(at, 'write-tree').trim();
}

function main(root, args) {
    const what = args[0], after = (k) => { const i = args.indexOf(k); return i > 0 ? args[i + 1] : undefined; }, said = [after('--done')].filter(Boolean);
    if (!['--dry', 'run', '--check'].includes(what)) { console.error('usage: node scripts/rename.js --dry | run [--done <word>] [--engine <repository>] | --check'); return 2; }
    const table = JSON.parse(read(root, TABLE));
    for (const w of said) if (!table.rename.stay.some((x) => x.until === w)) { console.error(`--done ${w}: no row waits for that`); return 2; }
    const done = [...new Set([...table.rename.done, ...(what === 'run' ? ['name'] : []), ...said])], R = rules(table, done), tree = load(root), bad = faults(R, tree);
    const renamed = table.rename.done.includes('name');
    const places = [], moves = [];
    for (const x of tree) {
        if (change(R, x.f, x.f) !== x.f) moves.push(x.f);
        if (x.bin) continue;
        const at = []; change(R, x.f, x.s.slice(0, cut(x.f, x.s)), at);
        for (const [i, m] of at) places.push({ ...x, i, m });
    }
    for (const x of R.stay) if (!x.held) bad.push(`rename.stay "${x.text}" holds nothing: the row can go`);
    if (what === '--check' && renamed) { for (const p of places) bad.push(`${p.f}:${line(p.s, p.i)}: ${p.m} is left`); for (const f of moves) bad.push(`${f}: the old name in a path`);
        for (const [f, p] of Object.entries(R.r.pictures)) if (fs.existsSync(path.join(root, f)) && crypto.createHash('sha256').update(fs.readFileSync(path.join(root, f))).digest('hex') === p.old) bad.push(`${f} still shows the old name: draw it again from ${p.from}`); }
    if (what !== 'run') {
        for (const x of R.stay) if (x.held) console.log(`stays ${x.held} times until ${x.until || 'for good'}: ${x.text} (${x.why})`);
        if (what === '--dry' || !renamed) {
            const n = new Map(); for (const p of places) { const k = kindOf(R, p.s, p.i, p.m), e = n.get(k.id) || n.set(k.id, { ...k, n: 0, f: new Set() }).get(k.id); e.n++; e.f.add(p.f); }
            console.log(`${renamed ? '' : 'before the rename: '}${places.length} places in ${new Set(places.map((p) => p.f)).size} of ${tree.length} files, ${moves.length} file names`);
            for (const e of [...n.values()].sort((a, b) => b.n - a.n)) console.log(`  ${String(e.n).padStart(6)}  ${e.id} (${e.f.size} files): ${e.must}; ${e.why}`);
        }
        for (const b of bad.slice(0, 60)) console.log(`RED ${b}`);
        console.log(bad.length ? `rename: ${bad.length} to settle` : what === '--check' && renamed ? 'rename: nothing is left' : 'rename: ready');
        return bad.length ? 1 : 0;
    }
    if (bad.length) { for (const b of bad.slice(0, 60)) console.error(`RED ${b}`); console.error(`rename: ${bad.length} to settle, nothing changed`); return 1; }
    if (!places.length && !moves.length && renamed && done.length === table.rename.done.length) { console.log('rename: nothing to do'); return 0; }
    if (git(root, 'status', '--porcelain').trim()) { console.error('rename: the tree has changes of its own; commit them first'); return 1; }
    const pin = JSON.parse(read(root, PIN)).engine.tree, engine = [after('--engine'), fs.mkdtempSync(path.join(os.tmpdir(), 'engine-tree-'))], was = renamed ? pin : engineTree(root, ...engine);
    process.on('exit', () => fs.rmSync(engine[1], { recursive: true, force: true }));
    if (was !== pin) { console.error(`rename: the engine's patch gives ${was}, not the pinned ${pin}; nothing changed`); return 1; }
    for (const { f, s, bin } of tree) {
        const to = change(R, f, f), t = bin ? s : change(R, f, s.slice(0, cut(f, s))) + s.slice(cut(f, s));
        if (t !== s) fs.writeFileSync(path.join(root, f), t, 'latin1');
        if (to === f) continue;
        fs.mkdirSync(path.dirname(path.join(root, to)), { recursive: true }); git(root, 'mv', f, to);   // git's own: a Windows checkout knows no file mode, only the index does
        for (let p = path.dirname(f); p !== '.' && !fs.readdirSync(path.join(root, p)).length; p = path.dirname(p)) fs.rmdirSync(path.join(root, p));
    }
    fs.writeFileSync(path.join(root, TABLE), read(root, TABLE).replace(/\n    "done": \[[^\]]*\]/, () => `\n    "done": ${JSON.stringify(done)}`), 'latin1');
    if (!renamed) {   // an updater under the old name refuses the list ("Install the newest version once"): its number is newer than it knows, and its own oldest
        const [f, now, oldest] = table.rename.feed, n = JSON.parse(read(root, f))[now] + 1, set = (s, k) => s.replace(new RegExp(`("${k}": )\\d+`), `$1${n}`);
        fs.writeFileSync(path.join(root, f), set(set(read(root, f), now), oldest), 'latin1');
        fs.writeFileSync(path.join(root, PIN), read(root, PIN).replace(pin, engineTree(root, ...engine)), 'latin1');
    }
    console.log(execFileSync(process.execPath, [path.join(root, 'schema/gen.js')], { cwd: root }).toString().trim().split('\n').pop());
    git(root, 'add', '-A');
    console.log(`rename: ${places.length} places, ${moves.length} file names`);
    return 0;
}
module.exports = { rules, change, faults, main };
if (require.main === module) process.exitCode = main(path.resolve(__dirname, '..'), process.argv.slice(2));
