#!/usr/bin/env node
// Names table test (design v4 s2.8, round N1). Run: node tests/names_test.js [--report <file>]
//  1. generator: regenerating from schema/names.json gives the checked-in pm_names.h/.ps1/.sh byte for byte
//  2. escaping: a backslash name and a '$' name come out right in each target
//  3. drift: each table value with a "source" file:line still matches the literal at that line (until N2-N4 move it)
//  4. literal grep self-test: a planted hard-coded name in a fixture is found, a clean fixture has no hit
//  5. strict scope (names.json strictDirs = new app code): zero hard-coded listed names, else FAIL
//  6. report-only: hits in the rest of the repo (existing code, migrated in N2/N3) are listed, never fail
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const gen = require('../schema/gen_names.js');

const root = gen.root;
let failed = 0;
const ok = (cond, what) => { console.log(`${cond ? 'PASS' : 'FAIL'} ${what}`); if (!cond) failed++; };

const j = gen.load();
const files = gen.generate(j);

// 1
for (const [rel, text] of Object.entries(files)) {
    const p = path.join(root, rel);
    ok(fs.existsSync(p) && fs.readFileSync(p, 'utf8') === text, `generated ${rel} is current`);
}

// 2
const h = files[gen.OUT.h], ps1 = files[gen.OUT.ps1], sh = files[gen.OUT.sh];
ok(h.includes('kAppPipeWin = L"\\\\\\\\.\\\\pipe\\\\PushMP.App";'), 'C escape of the pipe name');
ok(h.includes('kRegRoot = L"Software\\\\PushMPC";'), 'C escape of the registry root');
ok(ps1.includes("kAppSocketLinux = '$XDG_RUNTIME_DIR/pushmp/app.sock'"), "ps1 keeps '$' literal (single quotes)");
ok(ps1.includes("kAppPipeWin = '\\\\.\\pipe\\PushMP.App'"), 'ps1 keeps backslashes as is');
ok(sh.includes("PM_kAppSocketLinux='$XDG_RUNTIME_DIR/pushmp/app.sock'"), "sh keeps '$' literal (single quotes)");
ok(gen.shEsc("a'b") === "'a'\\''b'" && gen.psEsc("a'b") === "'a''b'", 'quote escaping in sh and ps1');
ok(!/\r/.test(h + ps1 + sh), 'outputs are LF only');

// 3
for (const list of Object.values(j.groups)) for (const e of list) {
    if (!e.source) continue;
    const m = /^([^:,;]+):(\d+)/.exec(e.source);
    if (!m) continue;
    const lines = fs.readFileSync(path.join(root, m[1]), 'utf8').split('\n');
    const line = lines[Number(m[2]) - 1] || '';
    ok(line.includes(gen.cEsc(e.value)) || line.includes(e.value), `drift: ${e.id} still at ${m[1]}:${m[2]}`);
}

// literal grep
const TEXT = /\.(c|cc|cpp|cxx|h|hpp|hxx|inl|m|mm|js|mjs|ts|html|css|json|ps1|psm1|sh|bash|lua|py|xml|in|txt|md|yml|yaml|cmake|rb|nsi|iss|rc|cmd|bat|desktop|plist|toml|ini)$/i;
const SKIP_DIRS = new Set(['.git', 'node_modules']);
const EXEMPT = new Set(['schema/names.json', 'schema/gen_names.js', 'tests/names_test.js', ...Object.values(gen.OUT)]);
function literals(tab, strict) {
    const out = [];
    for (const list of Object.values(tab.groups)) for (const e of list) {
        if (e.grep === false || (e.grep === 'strict' && !strict)) continue;
        out.push({ id: e.id, s: e.value });
        const c = gen.cEsc(e.value);
        if (c !== e.value) out.push({ id: e.id, s: c });
    }
    for (const n of tab.env.names) out.push({ id: 'env', s: n });
    return out;
}
const WORD = /[A-Za-z0-9_]/;
// strict scope skips comment-only lines and #include lines (names in prose and the include path itself are fine)
const HASH_COMMENT = /\.(ps1|psm1|sh|bash|py|yml|yaml|toml|ini|cmake|rb)$|CMakeLists\.txt$/i;
function skipLine(line, file) {
    const t = line.trim();
    if (t.startsWith('//') || t.startsWith('/*') || t.startsWith('*') || /^#\s*include\b/.test(t)) return true;
    if (HASH_COMMENT.test(file) && t.startsWith('#')) return true;
    if (/\.lua$/i.test(file) && t.startsWith('--')) return true;
    return false;
}
function scanText(text, lits, file, strict) {
    const hits = [];
    const lines = text.split('\n');
    lines.forEach((line, i) => {
        if (strict && skipLine(line, file)) return;
        for (const l of lits) {
            let at = line.indexOf(l.s);
            while (at >= 0) {
                const before = at > 0 ? line[at - 1] : '', after = line[at + l.s.length] || '';
                const bOk = !(WORD.test(l.s[0]) && WORD.test(before)), aOk = !(WORD.test(l.s[l.s.length - 1]) && WORD.test(after));
                if (bOk && aOk) { hits.push({ line: i + 1, id: l.id, s: l.s }); break; }
                at = line.indexOf(l.s, at + 1);
            }
        }
    });
    return hits;
}
function walk(dir, base, out) {
    if (!fs.existsSync(dir)) return out;
    for (const d of fs.readdirSync(dir, { withFileTypes: true })) {
        const p = path.join(dir, d.name);
        if (d.isDirectory()) { if (!SKIP_DIRS.has(d.name)) walk(p, base, out); continue; }
        if (!TEXT.test(d.name) && d.name !== 'CMakeLists.txt') continue;
        const rel = path.relative(base, p).split(path.sep).join('/');
        if (EXEMPT.has(rel)) continue;
        if (fs.statSync(p).size > 4 * 1024 * 1024) continue;
        out.push({ rel, p });
    }
    return out;
}
function scanDir(dir, base, lits, strict) {
    const all = [];
    let n = 0;
    for (const f of walk(dir, base, [])) { n++; for (const hit of scanText(fs.readFileSync(f.p, 'utf8'), lits, f.rel, strict)) all.push({ file: f.rel, ...hit }); }
    return { files: n, hits: all };
}
const lits = literals(j, false), strictLits = literals(j, true);

// 4
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-names-'));
try {
    fs.mkdirSync(path.join(tmp, 'app'));
    fs.writeFileSync(path.join(tmp, 'app', 'bad.cpp'), 'auto m = CreateMutexW(nullptr, FALSE, L"Local\\\\PushMP.App");\nauto k = L"Software\\\\PushMPC\\\\Learned";\n');
    fs.writeFileSync(path.join(tmp, 'app', 'composed.cpp'), 'auto d = localAppData + L"\\\\PushMPC";\nauto ini = home + "/.config/pushmpc/settings.ini";\nauto o = "pushmpc-engine";\n');
    fs.writeFileSync(path.join(tmp, 'app', 'clean.cpp'), '#include "pushmpc/pm_names.h"\nauto m = CreateMutexW(nullptr, FALSE, pm::names::kAppMutexWin);\n// PushMP window; PushMPC and pushmpc_vs_extra in a comment\nauto x = pushmpc_vs_extra;\n');
    const bad = scanDir(path.join(tmp, 'app'), tmp, strictLits, true);
    ok(bad.hits.some((x) => x.file === 'app/bad.cpp' && x.id === 'kAppMutexWin') && bad.hits.some((x) => x.file === 'app/bad.cpp' && x.id === 'kRegRoot'),
        'self-test: planted hard-coded names are found');
    ok([1, 2, 3].every((ln) => bad.hits.some((x) => x.file === 'app/composed.cpp' && x.line === ln)),
        'self-test: composed shared roots (\\\\PushMPC, pushmpc/ ini dir, pushmpc- option) are found');
    ok(!bad.hits.some((x) => x.file === 'app/clean.cpp'), 'self-test: clean fixture (include, comments, longer identifier) has no hit');
} finally { fs.rmSync(tmp, { recursive: true, force: true }); }

// 5
for (const d of j.strictDirs) {
    const r = scanDir(path.join(root, d), root, strictLits, true);
    for (const x of r.hits) console.log(`  strict hit ${x.file}:${x.line} ${x.id} ${x.s}`);
    ok(r.hits.length === 0, `strict scope ${d}/ (${r.files} files): no hard-coded listed name`);
}

// 6
const rep = scanDir(root, root, lits);
const strictHits = new Set(j.strictDirs.map((d) => d + '/'));
const rest = rep.hits.filter((x) => ![...strictHits].some((d) => x.file.startsWith(d)));
const byId = {};
for (const x of rest) byId[x.id] = (byId[x.id] || 0) + 1;
console.log(`REPORT (not failing): ${rest.length} hits in ${new Set(rest.map((x) => x.file)).size} files of ${rep.files} scanned; by id: ${JSON.stringify(byId)}`);
const ri = process.argv.indexOf('--report');
if (ri > 0 && process.argv[ri + 1]) fs.writeFileSync(process.argv[ri + 1], rest.map((x) => `${x.file}:${x.line}\t${x.id}\t${x.s}`).join('\n') + '\n');

console.log(failed ? `names_test: ${failed} FAILED` : 'names_test: all passed');
process.exit(failed ? 1 : 0);
