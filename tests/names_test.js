#!/usr/bin/env node
// Names table test (design v4 s2.8, round N1). Run: node tests/names_test.js [--report <file>]
//  1. generator: every file schema/gen.js generates is checked in byte for byte (its one stale() check)
//  1c. line ends: no text file of ours has a CR, but for what needs it or is not ours to turn
//  1b. the app's tabs: every stored setting in one place, else the generator refuses
//  2. escaping: a backslash name and a '$' name come out right in each target
//  3. drift: each table value with a "source" file:line still matches the literal at that line (until N2-N4 move it)
//  4. literal grep self-test: a planted hard-coded name in a fixture is found, a clean fixture has no hit
//  5. strict scope (names.json strictDirs = new app code; {dir, ids} = migrated code, strict for those ids only;
//     {dir, ids, code: true} = C/C++ files only, other file types stay report-only; {file, ids} = one migrated file):
//     zero hard-coded listed names in code (comments are skipped: whole-line, trailing // and /* */ bodies, <# #> bodies), else FAIL
//  6. report-only: hits in the rest of the repo (existing code, migrated in N2/N3) are listed, never fail
//  7. env reader: every pm_env* call in product code names a variable listed in env.names, else FAIL
//  8. shaders: no two resources of a shader in the checked-in SPIR-V have one binding, else FAIL
//  9. builds: no step that make runs asks for parallel jobs without their number, else FAIL
// 10. packages: each that installs mpv's script (Homebrew, the AUR, the Linux download) installs in the same line the scripts Setup lays beside it (ship.vsplugin), else FAIL
// 11. the name: scripts/rename.js --check on this tree; and each fault it knows, planted, is told for its own reason, else FAIL
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const gen = require('../schema/gen.js');

const root = gen.root;
let failed = 0;
const ok = (cond, what) => { console.log(`${cond ? 'PASS' : 'FAIL'} ${what}`); if (!cond) failed++; };

const j = gen.load();
const files = gen.generate(j);

// 1
const st = gen.stale();
ok(!st.length, `every generated file is current (the generator's one check)${st.length ? ': stale ' + st.join(', ') : ''}`);

// 1c: our own text files have LF alone: an editor that turns a file to CRLF makes every line of it a change. Not ours to turn: a maker's files, the patches of them, the GPL's text; .cmd needs CRLF
const cr = spawnSync('git', ['-C', root, 'ls-files', '--eol'], { encoding: 'utf8', windowsHide: true }).stdout.split('\n').filter((l) => /^(i\/(crlf|mixed)|\S+\s+w\/(crlf|mixed))\s/.test(l)).map((l) => l.split('\t')[1]).filter((f) => !/third_party\/|^patches\/|^LICENSE$|\.cmd$/.test(f));
ok(!cr.length, `our own text files have LF line ends${cr.length ? ': CR in ' + cr.join(', ') : ''}`);

// 1b: the app's pages (schema/layout.json): each broken layout is refused for its own reason
const broken = (why, edit) => { const l = gen.layoutJson(), t = gen.settingsTable(); edit(l, (f) => t.settings.find((r) => r.field === f)); let got = ''; try { gen.genSettingsJs(t, l); } catch (e) { got = e.message; }
    ok(got.includes(why), `layout: refused with "${why}"${got.includes(why) ? '' : ' (got "' + got + '")'}`); };
broken('Nope is no stored setting', (l) => l.tabs[0].cards[0].rows.push('Nope'));
broken('Osd stands twice', (l) => l.tabs[0].cards[0].rows.push('Osd'));
broken('on no page: FrameLog', (l) => { for (const t of l.tabs) for (const c of t.cards) c.rows = c.rows.filter((r) => r !== 'FrameLog'); });
broken('HdrToSdr stands twice, or its row cannot be offered', (l) => l.tabs[1].cards[0].rows.push('HdrToSdr'));
broken('hdrToSdr: page is absent', (l, row) => { delete row('hdrToSdr').page; });
broken('Osd has no label or no tip', (l, row) => { row('osd').tip = ''; });
broken('animeModel: a text row, and only that, names its list', (l, row) => { delete row('animeModel').list; });
broken('fgMethod: enabledIf smoother: route vs_ml takes the row without it', (l, row) => { row('fgMethod').enabledIf = { smoother: { not: ['Off'] } }; });
broken('deband: enabledIf debandStrength: no earlier row of the page', (l, row) => { row('deband').enabledIf = { debandStrength: { not: ['Low'] } }; });
broken('osdDetail: enabledIf osd: is or not, with words of that row', (l, row) => { row('osdDetail').enabledIf = { osd: { not: ['Never'] } }; });
const lift = (o) => (l, row) => { row('fgBorderGuard').enabledIf.fgMethod.unless = o; };
for (const o of [{ implRife: { is: ['Rife'] } }, { implRife: { is: ['RifeDml'] }, hudLock: { is: ['Off'] } }, { nothere: { is: ['Off'] } }]) broken('fgBorderGuard: enabledIf fgMethod: unless PushFlow: one row', lift({ PushFlow: o }));
broken('fgBorderGuard: enabledIf fgMethod: unless DLSSG: no word of its "not" list', lift({ DLSSG: { implRife: { is: ['RifeDml'] } } }));
broken('fgBorderGuard: enabledIf fgMethod: unless PushFlow: one row', (l, row) => { row('implRife').enabledIf = { fgBorderGuard: { not: ['Off'] } }; });
broken('block nothere has no page script', (l) => l.tabs[1].cards[1].rows.push({ block: 'nothere', holds: [] }));
const list = (l) => l.tabs[0].cards.flatMap((c) => c.rows).find((r) => r.pages).pages;
broken('page motion: one with a summary (says) stands in one list of pages, another in none', (l) => list(l).shift());
broken('page motion: one with a summary (says) stands in one list of pages, another in none', (l) => list(l).push('motion'));
broken('page players: one with a summary (says) stands in one list of pages, another in none', (l) => list(l).push('players'));
broken('a list names nothere, which is no page', (l) => list(l).push('nothere'));
broken('motion says Osd, which is no setting of that page', (l) => l.tabs[1].says.push('Osd'));
broken('block page: about names nothere, no word of a setting it holds', (l) => { l.tabs[0].cards.flatMap((c) => c.rows).find((r) => r.about).about.nothere = 'x'; });
// 1c: the property page (layout.json page) is generated: a page dialog written by hand into the rc, a row whose control
// resource.h lacks and a caption with no control id are refused for their own reason
const pageRc = require('fs').readFileSync(require('path').join(gen.root, 'routes/dshow/src/PushMpcFilter.rc'), 'utf8');
const pageBroken = (why, rc, edit = () => {}) => { const l = gen.layoutJson(); edit(l); let got = ''; try { gen.genPage(gen.settingsTable(), l, rc); } catch (e) { got = e.message; }
    ok(got.includes(why), `page: refused with "${why}"${got.includes(why) ? '' : ' (got "' + got + '")'}`); };
pageBroken('holds IDD_PUSHMPC_PAGE', pageRc + '\nIDD_PUSHMPC_PAGE DIALOGEX 0, 0, 300, 20\nBEGIN\n    COMBOBOX        IDC_PM_HAND, 70, 24, 74, 200, CBS_DROPDOWNLIST\nEND\n');
pageBroken('IDC_PM_LINEART is not in resource.h', pageRc, (l) => l.page[1].rows.push(['LineArt', 'LINEART']));
pageBroken('page: Nope is no stored setting', pageRc, (l) => l.page[0].rows.push(['Nope', 'NOPE']));
pageBroken('caption "Hand" has no control id', pageRc, (l) => l.pageBlocks.status.pieces.push(['LTEXT', 'Hand', '-1', 0, 0, 20, 8, '']));

// 2
const h = files[gen.OUT.h], ps1 = files[gen.OUT.ps1], sh = files[gen.OUT.sh], ch = files[gen.OUT.ch];
ok(h.includes('kAppPipeWin = L"\\\\\\\\.\\\\pipe\\\\PushMP.App";'), 'C escape of the pipe name');
ok(ch.includes('#define PM_kAppPipeWin_W L"\\\\\\\\.\\\\pipe\\\\PushMP.App"\n') && ch.includes('#define PM_kTaskFolder "\\\\PushMPC"\n')
    && ch.includes('#define PM_DATA_FOLDER_A "PushMPC"\n#define PM_DATA_FOLDER_W L"PushMPC"\n')
    && /^#ifndef PUSHMPC_PM_NAMES_C_H$/m.test(ch) && !/\/\//.test(ch.replace(/"[^"\n]*"/g, '""')),
    'C header: escapes, data folder from kDataRootWin, include guard, no // comments');
ok(h.includes('kRegRoot = L"Software\\\\PushMPC";'), 'C escape of the registry root');
ok(ps1.includes("kAppSocketLinux = '$XDG_RUNTIME_DIR/pushmp/app.sock'"), "ps1 keeps '$' literal (single quotes)");
ok(ps1.includes("kAppPipeWin = '\\\\.\\pipe\\PushMP.App'"), 'ps1 keeps backslashes as is');
ok(sh.includes("PM_kAppSocketLinux='$XDG_RUNTIME_DIR/pushmp/app.sock'"), "sh keeps '$' literal (single quotes)");
ok(gen.shEsc("a'b") === "'a'\\''b'" && gen.psEsc("a'b") === "'a''b'", 'quote escaping in sh and ps1');
ok(!/\r/.test(h + ps1 + sh + ch), 'outputs are LF only');
ok(ch.includes('#define PM_REG_ROOT_ENV PM_ENV_PREFIX "REG_ROOT"\n') && ps1.includes("$PmRegRoot = if ($env:PUSHMPC_REG_ROOT) { $env:PUSHMPC_REG_ROOT } else { $PmNames.kRegRoot }\n")
    && sh.includes('PM_REG_ROOT="${PUSHMPC_REG_ROOT:-$PM_kRegRoot}"\n') && j.env.own.includes('PUSHMPC_REG_ROOT') && j.env.own.includes('PUSHMPC_DATA_DIR'),
    'registry-root override: C macro, ps1 $PmRegRoot and sh $PM_REG_ROOT resolve env PUSHMPC_REG_ROOT else kRegRoot; both overrides listed');
const cmk = files[gen.OUT.cmake];
let cmkRefused = false;
try { gen.cmakeEsc('a]==]b'); } catch { cmkRefused = true; }
ok(cmk.includes('set(PM_kAppPipeWin [==[\\\\.\\pipe\\PushMP.App]==])\n') && cmk.includes('set(PM_kRegRoot [==[Software\\PushMPC]==])\n')
    && !/\r/.test(cmk) && cmkRefused, 'cmake include: bracket arguments keep backslashes as is, LF only, a value ending the bracket is refused');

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
const EXEMPT = new Set(['schema/names.json', 'schema/gen.js', 'tests/names_test.js', 'logic/settings/settings_table.h', ...Object.values(gen.OUT)]);
function literals(tab, strict) {
    const out = [];
    for (const list of Object.values(tab.groups)) for (const e of list) {
        if (e.grep === false || (e.grep === 'strict' && !strict)) continue;
        out.push({ id: e.id, s: e.value });
        const c = gen.cEsc(e.value);
        if (c !== e.value) out.push({ id: e.id, s: c });
        // a home-relative root ("~/...") is composed in code as <home> / "...": the part after "~/" is the name too
        if (e.value.startsWith('~/')) out.push({ id: e.id, s: e.value.slice(2) });
        // a root (%VAR%\... or ~/...) is also composed as <any expression> + its product-folder tail (the value after its OS
        // base, names.json rootBases): matched after a separator, or quoted as the child of a path join (Join-Path $x 'PushMPC')
        if (/^(%[A-Za-z_]+%\\|~\/)/.test(e.value)) {
            const base = tab.rootBases.find((b) => e.value.startsWith(b) && /^[\\/]/.test(e.value.slice(b.length)));
            if (!base) throw new Error(`root ${e.id} (${e.value}) has no base in names.json rootBases`);
            const tail = e.value.slice(base.length);
            out.push({ id: e.id, s: tail, tail: 'sep' }, { id: e.id, s: tail.slice(1), tail: 'quoted' });
        }
    }
    for (const n of tab.env.own) out.push({ id: 'env', s: n });   // the product's own names (OS names are no product literal)
    // a settings key (schema/settings.json: value names and their mirrors) quoted by hand: strict where kSettingsKey is listed (plan b08)
    if (strict) for (const r of gen.settingsTable().settings) for (const k of [r.key, r.mirror && r.mirror.key]) if (k) out.push({ id: 'kSettingsKey', s: `"${k}"` });
    return out;
}
const WORD = /[A-Za-z0-9_]/, QUOTE = /['"`]/;
// a quoted root tail counts only as the child of a path join (a bare quoted product name is kProductName's, strict):
// any argument of PowerShell Join-Path (positional or -ChildPath, whatever the parent expression), .NET Path.Combine /
// Python path.join after a comma, C++ std::filesystem "/"
const JOIN = /(Join-Path\b.*\s|::Combine\(.*,|path\.join\(.*,|[^/*]\/)\s*L?$/;
// strict scope skips comment-only lines and #include lines (names in prose and the include path itself are fine)
const HASH_COMMENT = /\.(ps1|psm1|sh|bash|py|yml|yaml|toml|ini|cmake|rb)$|CMakeLists\.txt$/i;
function skipLine(line, file) {
    const t = line.trim();
    if (t.startsWith('//') || t.startsWith('/*') || t.startsWith('*') || /^#\s*include\b/.test(t)) return true;
    if (HASH_COMMENT.test(file) && t.startsWith('#')) return true;
    if (/\.lua$/i.test(file) && t.startsWith('--')) return true;
    if (/\.(cmd|bat)$/i.test(file) && /^(@?rem\b|::)/i.test(t)) return true;
    return false;
}
// C-like files in strict scope: the code part of a line, without // comments and /* */ bodies (state.block carries an
// open block comment to the next line); string and char literals are kept, so a name inside a string is still found
const C_LIKE = /\.(c|cc|cpp|cxx|h|hpp|hxx|inl|m|mm|js|mjs|ts|css)$/i;
// "code": true scopes: C/C++/ObjC sources only
const C_CODE = /\.(c|cc|cpp|cxx|h|hpp|hxx|inl|m|mm)$/i;
function codeOnly(line, state) {
    let out = '', q = '';
    for (let i = 0; i < line.length; i++) {
        const c = line[i], n = line[i + 1];
        if (state.block) { if (c === '*' && n === '/') { state.block = false; i++; } continue; }
        if (q) { out += c; if (c === '\\') { out += n || ''; i++; } else if (c === q) q = ''; continue; }
        if (c === '/' && n === '/') break;
        if (c === '/' && n === '*') { state.block = true; i++; out += ' '; continue; }
        if (c === '"' || c === "'") q = c;
        out += c;
    }
    return out;
}
// PowerShell in strict scope: a <# ... #> block (comment-based help) is a comment from the line that opens it to the one that closes it
const PS = /\.psm?1$/i;
function scanText(text, lits, file, strict) {
    const hits = [];
    const lines = text.split('\n');
    const cLike = strict && C_LIKE.test(file), ps = strict && PS.test(file), state = { block: false };
    lines.forEach((raw, i) => {
        let line = raw;
        if (ps && (state.block || raw.trim().startsWith('<#'))) { state.block = !raw.includes('#>'); return; }
        if (cLike) { line = codeOnly(raw, state); if (/^\s*#\s*include\b/.test(line)) return; }
        else if (strict && skipLine(raw, file)) return;
        for (const l of lits) {
            let at = line.indexOf(l.s);
            while (at >= 0) {
                const before = at > 0 ? line[at - 1] : '', after = line[at + l.s.length] || '';
                const bOk = l.tail === 'quoted' ? QUOTE.test(before) && JOIN.test(line.slice(0, at - 1)) : !(WORD.test(l.s[0]) && WORD.test(before));
                const aOk = l.tail === 'sep' ? !after || /[\\/'"`\s)]/.test(after) : l.tail === 'quoted' ? after === before || /[\\/]/.test(after)
                    : !(WORD.test(l.s[l.s.length - 1]) && WORD.test(after));
                if (bOk && aOk) { hits.push({ line: i + 1, id: l.id, s: l.s, tail: l.tail }); break; }
                at = line.indexOf(l.s, at + 1);
            }
        }
    });
    return hits;
}
// the files this repository tells of, new ones that nothing ignores too: what else lies in the folder (a build tree, the engine's checkout, a stage) is not ours to judge
const ours = spawnSync('git', ['-C', root, 'ls-files', '-z', '--cached', '--others', '--exclude-standard'], { encoding: 'utf8', windowsHide: true, maxBuffer: 1 << 28 }).stdout.split('\0')
    .filter((f) => f && !f.endsWith('/')).map((f) => path.join(root, f));   // one that ends in "/" is another repository
ok(ours.includes(__filename), `the files to look at come from git (${ours.length})`);
function filesIn(dir)   // a fixture's folder is no repository
{
    if (dir === root || dir.startsWith(root + path.sep)) return ours.filter((f) => f.startsWith(dir + path.sep) && fs.existsSync(f));
    return fs.readdirSync(dir, { recursive: true }).map((f) => path.join(dir, f)).filter((f) => fs.statSync(f).isFile());
}
function walk(dir, base, out, codeOnly) {
    if (!fs.existsSync(dir)) return out;
    if (fs.statSync(dir).isFile()) { out.push({ rel: path.relative(base, dir).split(path.sep).join('/'), p: dir }); return out; }
    for (const p of filesIn(dir)) {
        const name = path.basename(p);
        if (!TEXT.test(name) && name !== 'CMakeLists.txt') continue;
        if (codeOnly && !C_CODE.test(name)) continue;
        const rel = path.relative(base, p).split(path.sep).join('/');
        if (EXEMPT.has(rel)) continue;
        if (fs.statSync(p).size > 4 * 1024 * 1024) continue;
        out.push({ rel, p });
    }
    return out;
}
function scanDir(dir, base, lits, strict, codeOnly) {
    const all = [];
    let n = 0;
    for (const f of walk(dir, base, [], codeOnly)) { n++; for (const hit of scanText(fs.readFileSync(f.p, 'utf8'), lits, f.rel, strict)) all.push({ file: f.rel, ...hit }); }
    return { files: n, hits: all };
}
const lits = literals(j, false), strictLits = literals(j, true);
// a hit is covered by a strict scope (and so left out of the report) only where that scope scans the file
const inScope = (s, x) => (x.file === s.dir || x.file.startsWith(s.dir + '/')) && (!s.ids || s.ids.includes(x.id)) && (!s.code || C_CODE.test(x.file));

// 4
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-names-'));
try {
    fs.mkdirSync(path.join(tmp, 'app'));
    fs.writeFileSync(path.join(tmp, 'app', 'bad.cpp'), 'auto m = CreateMutexW(nullptr, FALSE, L"Local\\\\PushMP.App");\nauto k = L"Software\\\\PushMPC\\\\Learned";\n');
    fs.writeFileSync(path.join(tmp, 'app', 'composed.cpp'), 'auto d = localAppData + L"\\\\PushMPC";\nauto ini = home + "/.config/pushmpc/settings.ini";\nauto o = "pushmpc-engine";\n');
    fs.writeFileSync(path.join(tmp, 'app', 'clean.cpp'), '#include "pushmpc/pm_names.h"\nauto m = CreateMutexW(nullptr, FALSE, pm::names::kAppMutexWin);\n// PushMP window; PushMPC and pushmpc_vs_extra in a comment\nauto x = pushmpc_vs_extra;\n');
    fs.writeFileSync(path.join(tmp, 'app', 'comments.cpp'), [
        '/* block opens',
        '   HKCU\\Software\\PushMPC\\Learned in a block body',
        '*/ auto k = L"Software\\\\PushMPC";',
        'int a = 1;  // trailing HKCU\\Software\\PushMPC',
        'auto u = L"http://x"; auto r = L"Software\\\\PushMPC";', ''].join('\n'));
    const bad = scanDir(path.join(tmp, 'app'), tmp, strictLits, true);
    const cm = bad.hits.filter((x) => x.file === 'app/comments.cpp').map((x) => x.line);
    ok(cm.includes(3) && cm.includes(5) && !cm.includes(2) && !cm.includes(4),
        `self-test: block-comment body and trailing // are skipped, code after */ and after a "//" inside a string is found (hit lines ${cm})`);
    ok(bad.hits.some((x) => x.file === 'app/bad.cpp' && x.id === 'kAppMutexWin') && bad.hits.some((x) => x.file === 'app/bad.cpp' && x.id === 'kRegRoot'),
        'self-test: planted hard-coded names are found');
    ok([1, 2, 3].every((ln) => bad.hits.some((x) => x.file === 'app/composed.cpp' && x.line === ln)),
        'self-test: composed shared roots (\\\\PushMPC, pushmpc/ ini dir, pushmpc- option) are found');
    ok(!bad.hits.some((x) => x.file === 'app/clean.cpp'), 'self-test: clean fixture (include, comments, longer identifier) has no hit');
    fs.writeFileSync(path.join(tmp, 'app', 'tails.ps1'), ["$a = Join-Path $env:APPDATA 'PushMPC'", '$b = "$($E.LocalAppData)\\PushMPC\\x"',
        'logdir=$state/pushmpc/logs', "$c = 'PushMPC Filter'; $d = \"PushMPC's mpv\"; $e = Join-Path $x 'PushMPC-Setup.exe'",
        "$f = Join-Path (Split-Path $x) 'PushMPC'", "$g = Join-Path -Path $x -ChildPath 'PushMPC'", ''].join('\n'));
    const tl = scanDir(path.join(tmp, 'app'), tmp, strictLits, true).hits.filter((x) => x.file === 'app/tails.ps1' && x.tail).map((x) => x.line);
    ok([1, 2, 3, 5, 6].every((ln) => tl.includes(ln)) && !tl.includes(4),
        `self-test: composed roots by tail (Join-Path child, Windows and POSIX after a separator) are found, bare quoted names are not (tail hit lines ${[...new Set(tl)]})`);
    fs.mkdirSync(path.join(tmp, 'mig'));
    fs.writeFileSync(path.join(tmp, 'mig', 'a.cpp'), 'auto u = L"PushMpcUpdater.exe";\n');
    fs.writeFileSync(path.join(tmp, 'mig', 'a.rc.in'), 'VALUE "OriginalFilename", "PushMpcUpdater.exe"\n');
    const ul = strictLits.filter((l) => l.id === 'kUpdaterExe');
    const cs = scanDir(path.join(tmp, 'mig'), tmp, ul, true, true), all = scanDir(path.join(tmp, 'mig'), tmp, ul, false);
    const csScope = { dir: 'mig', ids: ['kUpdaterExe'], code: true };
    ok(cs.hits.length === 1 && cs.hits[0].file === 'mig/a.cpp' && all.hits.some((x) => x.file === 'mig/a.rc.in' && !inScope(csScope, x)),
        'self-test: a code-only scope fails on the .cpp hit and leaves the .rc.in hit to the report');
    fs.mkdirSync(path.join(tmp, 'cmd'));
    fs.writeFileSync(path.join(tmp, 'cmd', 'b.cmd'), '@echo off\r\nrem Builds bin\\PushMpcUpdater.exe\r\n:: PushMpcUpdater.exe\r\n@REM PushMpcUpdater.exe\r\ncopy x PushMpcUpdater.exe\r\n');
    const cmdHits = scanDir(path.join(tmp, 'cmd'), tmp, ul, true).hits.map((x) => x.line);
    ok(cmdHits.length === 1 && cmdHits[0] === 5, `self-test: rem/:: comment lines in .cmd are skipped, the command line is found (hit lines ${cmdHits})`);
    fs.mkdirSync(path.join(tmp, 'ps'));
    fs.writeFileSync(path.join(tmp, 'ps', 'a.ps1'), "<#\n  installs PushMpcUpdater.exe\n#>\n$u = 'PushMpcUpdater.exe'\n");
    fs.writeFileSync(path.join(tmp, 'ps', 'b.ps1'), "$u = 'PushMpcUpdater.exe'\n");
    const fScope = { dir: 'ps/a.ps1', ids: ['kUpdaterExe'] }, fr = scanDir(path.join(tmp, fScope.dir), tmp, ul, true);
    const sib = scanDir(path.join(tmp, 'ps'), tmp, ul, false).hits.filter((x) => x.file === 'ps/b.ps1');
    ok(fr.files === 1 && fr.hits.length === 1 && fr.hits[0].line === 4 && sib.length === 1 && !inScope(fScope, sib[0]),
        `self-test: a {file} scope scans that one file (<# #> help skipped, code line found) and leaves its sibling to the report (hit lines ${fr.hits.map((x) => x.line)})`);
} finally { fs.rmSync(tmp, { recursive: true, force: true }); }

// 5
// a strictDirs entry: "dir" (every listed name), { dir, ids } (those ids only) or { file, ids } (one file, those ids)
const scopes = j.strictDirs.map((d) => (typeof d === 'string' ? { dir: d, ids: null } : { dir: d.dir || d.file, ids: d.ids, code: !!d.code }));
for (const s of scopes) {
    const sl = s.ids ? strictLits.filter((l) => s.ids.includes(l.id)) : strictLits;
    const r = scanDir(path.join(root, s.dir), root, sl, true, s.code);
    for (const x of r.hits) console.log(`  strict hit ${x.file}:${x.line} ${x.id} ${x.s}`);
    const what = (s.ids ? ` [${s.ids.join(', ')}]` : '') + (s.code ? ' code' : '');
    ok(r.files > 0, `strict scope ${s.dir}/ exists and has files to scan (${r.files})`);
    ok(r.hits.length === 0, `strict scope ${s.dir}/${what} (${r.files} files): no hard-coded listed name`);
}

// 6
const rep = scanDir(root, root, lits);
const rest = rep.hits.filter((x) => !scopes.some((s) => inScope(s, x)));
const byId = {};
for (const x of rest) byId[x.id] = (byId[x.id] || 0) + 1;
console.log(`REPORT (not failing): ${rest.length} hits in ${new Set(rest.map((x) => x.file)).size} files of ${rep.files} scanned; by id: ${JSON.stringify(byId)}`);
const ri = process.argv.indexOf('--report');
if (ri > 0 && process.argv[ri + 1]) fs.writeFileSync(process.argv[ri + 1], rest.map((x) => `${x.file}:${x.line}\t${x.id}\t${x.s}`).join('\n') + '\n');

// 6b an install-root file name (names.json installRoot.files) typed as a quoted literal: only in installRoot.handSites, at exactly
//    its count there (logic/install_root.h and pm_names.ps1 are generated: the rest read those)
{
    const rl = j.installRoot.files.flatMap((f) => [`"${f}"`, `'${f}'`].map((s) => ({ id: 'installRoot', s })));
    const by = {}, want = j.installRoot.handSites;
    for (const x of scanDir(root, root, rl, true).hits) (by[x.file] = by[x.file] || []).push(`${x.file}:${x.line} ${x.s}`);
    for (const f of new Set([...Object.keys(by), ...Object.keys(want)])) {
        const n = (by[f] || []).length, w = want[f] || 0;
        ok(n === w, `install-root names typed by hand: ${f} has ${n}, handSites says ${w}${n !== w ? ' (' + (by[f] || []).join(', ') + ')' : ''}`);
    }
    // a key the table lacks is $null, and Join-Path <dir> $null is <dir> itself: every $PmInstallRoot.k<Name> must exist
    const ids = new Set(j.installRoot.files.map(gen.rootId)), bad = [];
    for (const f of walk(root, root, []).filter((x) => PS.test(x.rel)))
        for (const m of fs.readFileSync(f.p, 'utf8').matchAll(/\$PmInstallRoot\.(\w+)/g)) if (!ids.has(m[1])) bad.push(`${f.rel}: $PmInstallRoot.${m[1]} is not an install-root name`);
    ok(!bad.length, `every $PmInstallRoot key is an install-root name${bad.length ? ': ' + bad.join(', ') : ''}`);
}

// 7 component list (schema/components.json, round UPD-2): the real list and the example release pass the contract; each
//   broken fake list / release (temp files, no download, no install folder, no registry) is rejected for its own reason
{
    const c = gen.loadComponents(), rows = c.components;
    ok(rows.every((r, i) => r.requires.every((q) => rows.findIndex((x) => x.id === q) < i)), `component rows are in apply order (${rows.map((r) => r.id).join(' > ')})`);
    const ex = JSON.parse(fs.readFileSync(path.join(root, 'release-manifest.example.json'), 'utf8'));
    const exErr = gen.checkRelease(ex, c);
    ok(exErr === '', `release-manifest.example.json passes the entry contract${exErr ? ': ' + exErr : ''}`);
    const ctmp = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-comp-'));
    const row = (id, more) => Object.assign({ id, name: id, type: 'core', source: 'release', kind: 'built', folder: id, rollback: 'previous/' + id, requires: [], install: 'required', check: 'none', signature: 'release', experimental: false }, more);
    const list = (comps, more) => { const f = path.join(ctmp, 'c.json'); fs.writeFileSync(f, JSON.stringify(Object.assign({}, c, { components: comps, pins: comps[0].id, app: comps[0].id }, more))); return f; };
    const rejects = (comps, want, more) => { try { gen.loadComponents(list(comps, more)); return false; } catch (e) { return e.message.includes(want); } };
    ok(gen.loadComponents(list([row('a'), row('b', { requires: ['a'] })])).components.length === 2, 'a fake two-unit list loads');
    ok(rejects([row('b', { requires: ['a'] }), row('a')], "requires 'a' is not an earlier row"), 'a row before what it requires is rejected');
    ok(rejects([row('a', { requires: ['b'] }), row('b', { requires: ['a'] })], 'is not an earlier row'), 'a requires cycle is rejected');
    ok(rejects([row('a', { requires: ['zz'] })], "requires 'zz'"), 'an unknown requires is rejected');
    ok(rejects([row('a', { kind: 'compiled' })], "kind 'compiled' not in enums.kind"), 'an unknown kind is rejected');
    ok(rejects([row('a'), row('a')], 'duplicate id'), 'a duplicate id is rejected');
    ok(rejects([row('a'), row('b', { rollback: 'previous/a' })], "rollback slot 'previous/a'"), 'a shared rollback slot is rejected');
    ok(rejects([row('a'), row('b', { folder: 'previous/a' })], "is a rollback slot"), 'a folder that is a rollback slot is rejected');
    ok(rejects([row('a', { experimental: 'no' })], 'experimental must be'), 'a non-boolean experimental flag is rejected');
    ok(rejects([row('a', { name: ' ' })], 'name (plain words) missing'), 'a row without plain words is rejected');
    const part = (id, applies) => ({ id, name: id, type: 'engine', provision: 'auto', requires: [], applies, group: 'shared', about: 'A part.', methods: [], source: { pin: 'runtime-pins.json', key: 'FidelityFX' } });
    ok(rejects([part('x', { fact: 'noSuchFact' })], "applies fact 'noSuchFact' is not a gpu.json column"), 'a catalogue row naming an unknown gpu.json fact is rejected');
    ok(['runtime', 'previous/x', 'x'].every((folder) => rejects([row('runtime', { folder: 'runtime' }), Object.assign(part('x', {}), { folder })], 'is not below one release row')),
        'a catalogue row in a release folder, in the rollback slots or in the install root itself is rejected');
    for (const [more, want] of [[{ about: '' }, 'about sentence'], [{ group: 'no' }, 'group of page.groups'], [{ applies: { arch: ['x64'] } }, 'fits:'], [{ before: { start: 'x' } }, 'before:'], [{ methods: undefined }, 'methods:'], [{ methods: ['core-dml/no.such'] }, 'methods:'], [{ methods: ['core/no.such'] }, 'methods:'], [{ id: 'nvidia-dlss' }, 'methods: core/nvidia.dlss opens its file']])
        ok(rejects([Object.assign(part('x', {}), { folder: 'x/y' }, more)], want), `a catalogue row without its words for the page is rejected (${want})`);
    ok(rejects([Object.assign(part('x', {}), { source: { pin: 'runtime-pins.json', key: 'NoSuchKey' } })], 'is not a scripts/ pin file + key'),
        'a catalogue row with an unknown pin key is rejected');
    // the runtime's parts: each file of the packages they come out of has a row, and a copy's owner is required
    const raw = JSON.parse(fs.readFileSync(path.join(root, 'schema/components.json'), 'utf8')), less = (id, more) => { const f = path.join(ctmp, 'c.json'); fs.writeFileSync(f, JSON.stringify({ ...raw, components: raw.components.filter((r) => r.id !== id).map((r) => ({ ...r, ...more(r) })) })); try { gen.loadComponents(f); return ''; } catch (x) { return x.message; } };
    ok(less('nr-nvidia', () => ({})).includes("'nr-nvidia' is not a row") && less('', (r) => (r.id === 'rife' ? { requires: [] } : {})).includes('which no row it requires brings'), 'a part of the runtime without its row, and a copy of a part that is not required, are rejected');
    ok(less('', (r) => (r.id === 'pmml-amdgpu' ? { source: { pin: r.source.pin, key: r.source.key } } : {})).includes('source: either part'), 'a part that says neither which files stand on the list nor who brings them is rejected');
    ok(c.pinRows.rife.files.map((f) => f.rel.replace('runtime/runtime/rife/', '')).sort().join() === 'DirectML.dll,onnxruntime.dll,onnxruntime_providers_shared.dll,rife_v4.22_lite.onnx,rife_v4.26.onnx', 'RIFE: the two models and the three DLLs they need all have a row');
    // the part contract: one id per product (its rows told apart by os and arch), the interfaces' numbers from their owners, ties and cards that exist
    const speaker = (more) => [row('core', { speaks: ['core'] }), row('b', more)], linux = (id) => Object.assign(part(id, { os: ['linux'] }), { methods: undefined, source: { script: 'setup.sh' } });
    ok(gen.loadComponents(list([...speaker({ speaks: ['core'], tested: ['RTX 50'], together: [['a.dll', 'b.dll']], accepts: '>=1.24 <2' }), linux('b')])).components.length === 3, 'a part with its contract, and the same product for another system, load');
    ok(rejects([row('a'), linux('b'), linux('b')], 'duplicate id (b linux'), 'a product named twice for one system is rejected');
    for (const [more, want] of [[{ speaks: ['zz'] }, 'is no interface'], [{ speaks: ['settings'] }, 'does not give'], [{ knows: [{ feature: 'x', file: 'runtime/no.dll' }] }, "row's pin brings"],
        [{ tested: ['RTX 99'] }, "card 'RTX 99'"], [{ accepts: '1.24' }, 'accepts'], [{ together: [['a.dll']] }, 'together']]) ok(rejects(speaker(more), want), `a contract is rejected: ${JSON.stringify(more)} (${want})`);
    ok(less('', (r) => (r.id === 'core' ? { knows: r.knows.filter((k) => !k.file.includes('/amd-vfg/')) } : {})).includes('knows lacks runtime/runtime/amd-vfg/nvVFXVideoFrameGeneration.dll'), 'a known file that lies at a second place is rejected without that place');
    ok(rejects(speaker({}), 'names in its owner', { interfaces: [{ ...c.interfaces[0], now: 3 }] }) && rejects(speaker({}), 'states no range', { interfaces: [{ ...c.interfaces[0], now: 'NO_SUCH_NUMBER' }] }), 'a typed number and a number its owner does not state are rejected');
    fs.rmSync(ctmp, { recursive: true, force: true });
    const H = 'A'.repeat(64), e = (name, more) => Object.assign({ name, version: '1', url: 'x.zip', sha256: H }, more);
    const rel = (comps, schema = 3) => gen.checkRelease({ schema, components: comps }, c);
    ok(rel([e('filter', { files: [{ path: 'a/b.dll', sha256: H, size: 1 }], experimental: true }), e('vsplugin', { optional: true })]) === '',
        'a fake release with per-file hashes, an optional unit passes');
    const bad = [
        [[e('nosuch')], 'not a listed component'], [[e('runtime')], 'not a listed component'], [[e('core', { vendor: 'AMD' })], 'unknown field vendor'],
        [[e('core', { sha256: 'abc' })], 'not 64 hex'], [[e('core', { url: '' })], 'url missing'], [[e('core', { extra: 1 })], 'unknown field extra'],
        [[e('core', { files: [{ path: '../x.dll', sha256: H, size: 1 }] })], 'bad file path'], [[e('core', { files: [{ path: 'x.dll', sha256: H }] })], 'a file needs exactly'],
        [[e('core'), e('core')], 'duplicate entry'], [[e('core', { folder: 'elsewhere' })], 'folder is not what its row says'], [[e('core', { experimental: 1 })], 'experimental must be'],
    ];
    for (const [comps, want] of bad) { const r = rel(comps); ok(r.includes(want), `a release with ${want} is rejected (${r || 'accepted'})`); }
    ok(rel([e('core')], c.feedSchema + 1).startsWith('schema'), 'a release newer than feedSchema is rejected');
    const down = (d) => gen.checkRelease({ schema: 3, components: [e('core')], downloads: [d] }, c);
    ok(down(e('pushmpc-linux-x86_64')) === '' && down(e('x', { vendor: 'AMD' })).startsWith('download x') && down(e('x', { sha256: 'abc' })).startsWith('download x'), 'a download has the required fields of an entry and no others');
}

// 7 the environment reader reads listed variables (row e26): each base/env.h call (pm_env*) in product code (scripts/structure.json's
//   extensions, exclude and owners_skip; and the Lua files of env.lua) names a variable of env.names (a name ending in _ is a family); a call whose name is a
//   variable (a helper's parameter, a composed name) is counted against env.throughVariable, which only goes down
{
    const st = JSON.parse(fs.readFileSync(path.join(root, 'scripts', 'structure.json'), 'utf8'));
    const skip = new RegExp(st.owners_skip), excl = new RegExp(st.exclude), ext = new Set(st.extensions);
    const fams = Object.keys(j.env.names).filter((n) => n.endsWith('_'));
    const listed = (n) => Object.hasOwn(j.env.names, n) || fams.some((f) => n.startsWith(f));
    // the nth argument of the call whose "(" is at t[at - 1] (string literals and nested parentheses skipped)
    const arg = (t, at, nth) => {
        let d = 0, k = 0, s = at;
        for (let i = at; i < t.length; i++) {
            const c = t[i];
            if (c === '"') { for (i++; i < t.length && t[i] !== '"'; i++) if (t[i] === '\\') i++; continue; }
            if (c === '(') d++;
            else if (c === ')' && d-- === 0) return k === nth ? t.slice(s, i) : '';
            else if (c === ',' && d === 0) { if (k === nth) return t.slice(s, i); k++; s = i + 1; }
        }
        return '';
    };
    // the Lua side (names.json env.lua: gen.js writes pm_env / pm_env_nonempty into each file): the calls on the raw text, only the regions gen.js writes there (genLua = its --regions list) blanked, each once
    let through = 0, calls = 0; const made = {}; gen.genLua(made);
    for (const f of walk(root, root, [], false)) {
        const lua = j.env.lua.includes(f.rel);
        if (excl.test(f.rel) || skip.test(f.rel) || f.rel === 'base/env.h' || !(lua || (C_CODE.test(f.rel) && ext.has(path.extname(f.rel))))) continue;
        const state = { block: false }, raw = fs.readFileSync(f.p, 'utf8');
        const t = lua ? (made[f.rel] || []).reduce((s, g) => s.replace(g, () => g.replace(/[^\n]/g, ' ')), raw) : raw.split('\n').map((l) => codeOnly(l, state)).join('\n');
        for (const m of t.matchAll(/\bpm_w?env\w*\s*\(/g)) {
            calls++;
            const a = arg(t, m.index + m[0].length, /_s$/.test(m[0].replace(/\s*\($/, '')) ? 3 : 0);
            const names = [...a.matchAll(/"((?:[^"\\]|\\.)+)"/g)].map((x) => x[1]);
            if (!names.length || /^pm_env_expand_w/.test(m[0])) { through++; continue; }
            const at = `${f.rel}:${t.slice(0, m.index).split('\n').length}`;
            for (const n of names) if (!listed(n)) ok(false, `env name not listed: ${n} at ${at} (schema/names.json env.names)`);
        }
    }
    const pin = j.env.throughVariable;
    ok(calls > 0 && through <= pin, `env reads through a variable: ${through}, pinned ${pin} (of ${calls} reader calls; every literal name listed above or none failed)`);
    if (through < pin) console.log(`  note: lower env.throughVariable to ${through}`);
}

// a player's end on Windows (platform/os/exit_first.h): the filter asks for it always (a warm NGX core), and the core says its last step. No suite has a real player that ends
for (const [f, re] of [['routes/dshow/src/exit_watch.cpp', /\be\.always = 1;[\s\S]*pm::LoadLast\(\)/], ['engine/src/method_host.cpp', /pm::TheExits\(\)\.last = closing/]])
    ok(re.test(fs.readFileSync(path.join(root, f), 'utf8').split('\n').map((l) => l.replace(/^\s*\/\/.*/, '')).join('\n')), `${f}: asks for the end ahead of the makers' libraries`);

// 8 a binding names one resource of a shader. Vulkan lets two blocks share one (the same buffer seen in two ways); MoltenVK's way to Metal then leaves the second out of the descriptor set's struct, and no
//   engine starts on a Mac. In the checked-in SPIR-V itself, so that includes, HLSL registers and glslang's shifts are in it, and in the words of the GLSL that only a build compiles, once plain and once
//   for each "#ifdef NAME". What comes of them all in Metal's language: scripts/metal-shaders.sh
{
    const OP_NAME = 5, OP_DECORATE = 71, BINDING = 33, SET = 34, HEADER_WORDS = 5;
    const shared = (w) => {
        const name = {}, at = {}, seen = {}, twice = [];
        for (let i = HEADER_WORDS; i < w.length; i += w[i] >>> 16 || w.length) {
            const op = w[i] & 0xffff, id = w[i + 1];
            if (op === OP_NAME) name[id] = Buffer.from(Uint32Array.from(w.slice(i + 2, i + (w[i] >>> 16))).buffer).toString().replace(/\0.*$/s, '');
            else if (op === OP_DECORATE && (w[i + 2] === BINDING || w[i + 2] === SET)) (at[id] ||= {})[w[i + 2]] = w[i + 3];
        }
        for (const [id, a] of Object.entries(at)) {
            const key = `set ${a[SET] || 0} binding ${a[BINDING]}`;
            if (key in seen) twice.push(`${key} (${name[seen[key]] || seen[key]}, ${name[id] || id})`); else seen[key] = id;
        }
        return twice;
    };
    const op = (o, ...a) => [(a.length + 1) << 16 | o, ...a], two = (b) => [0, 0, 0, 0, 0, ...op(OP_DECORATE, 1, SET, 0), ...op(OP_DECORATE, 1, BINDING, 3), ...op(OP_DECORATE, 2, SET, 0), ...op(OP_DECORATE, 2, BINDING, b)];
    ok(shared(two(3)).length === 1 && !shared(two(4)).length, 'two blocks on one binding are found, on two they pass');
    let n = 0;
    for (const f of ours.filter((p) => p.endsWith('.h') && path.basename(path.dirname(p)) === 'spv' && fs.existsSync(p)))
        for (const m of fs.readFileSync(f, 'utf8').matchAll(/uint32_t (kSpv_\w+)\[\] = \{([^}]*)\}/g)) {
            const twice = shared((m[2].match(/0x[0-9a-fA-F]+/g) || []).map(Number)); n++;
            if (twice.length) ok(false, `${m[1]}: two resources on ${twice.join(', ')}: ${path.relative(root, f).split(path.sep).join('/')}`);
        }
    const active = (t, name) => { const on = []; return t.split('\n').filter((l) => { const m = l.match(/^\s*#\s*(ifdef|ifndef|if|else|endif)\b\s*(\w*)/);
        if (!m) return on.every(Boolean); if (m[1] === 'endif') on.pop(); else if (m[1] === 'else') on.push(!on.pop()); else on.push(m[1] === 'if' || (m[2] === name) === (m[1] === 'ifdef')); return false; }); };
    const words = (t) => ['', ...new Set([...t.matchAll(/^#ifdef (\w+)/gm)].map((m) => m[1]))].flatMap((name) => { const all = active(t, name).flatMap((l) => l.replace(/\/\/.*/, '').match(/\bbinding\s*=\s*\d+/g) || []); return all.filter((b, i) => all.indexOf(b) !== i); });
    const src = 'layout(binding = 0) a;\n#ifdef X\nlayout(binding = 1) b;\n#else\nlayout(binding = 1) c;\n#endif\n';
    ok(!words(src).length && words(src + 'layout(std430, binding = 1) d;\n').length === 2, 'in the words too, and the two sides of an #ifdef are no clash');
    let s = 0;
    for (const f of ours.filter((p) => /\.(comp|cpp)$/.test(p) && fs.existsSync(p))) {
        const t = fs.readFileSync(f, 'utf8');
        for (const one of f.endsWith('.comp') ? [t] : [...t.matchAll(/R"GLSL\(([^]*?)\)GLSL"/g)].map((m) => m[1])) { s++; const twice = words(one); if (twice.length) ok(false, `two resources on one ${twice.join(', ')}: ${path.relative(root, f).split(path.sep).join('/')}`); }
    }
    ok(n > 0 && s > 0, `each resource of a shader has a binding of its own (${n} in SPIR-V, ${s} in GLSL)`);
}

// 9 "cmake --build --parallel" and "make -j" without a number make "make" start every file at once: a dozen heavy ones killed Kodi's build on a hosted Linux machine. The number is counted where the
//   compile runs (in the container): --parallel "$(getconf _NPROCESSORS_ONLN)", the one way that Linux, Mac and Git Bash share. Ninja and Visual Studio count by themselves: the nearest configure of
//   the same build folder above says so (-G Ninja, -A <platform>); one that leaves the generator to the machine doesn't
{
    const JOBS = /(?:--build|\bmake)\b[^\n;&|]*?\s(?:--parallel|--jobs|-j)(?![\w-])(?![ \t=]*(?:[1-9$%]|ENV\.))/g, OWN = /\s(?:-G Ninja|-A \w+)/;
    const bare = (text, file) => {
        // a line that goes on below is one command; quotes and commas don't matter; a comment is none
        const t = text.replace(/\r/g, '').split('\n').map((l) => (skipLine(l, file) ? '' : l)).join('\n').replace(/[\\`^]\n/g, ' \v').replace(/["',]/g, ' ');
        return [...t.matchAll(JOBS)].filter((m) => {
            const dir = m[0].match(/^--build\s+(\S+)/), set = dir && t.slice(0, m.index).split(/[\n;&|]/).filter((c) => `${c} `.replace(/\s+/g, ' ').includes(` -B ${dir[1]} `)).pop();
            return !(set && OWN.test(set.replace(/\s+/g, ' ')));
        }).map((m) => t.slice(0, m.index).split(/[\n\v]/).length);
    };
    const N = '--parallel "$(getconf _NPROCESSORS_ONLN)"', ninja = 'cmake -S a -B b -G Ninja\ncmake --build b --parallel\n';
    for (const [what, text, want, file = 'x.sh'] of [
        ['bare at the end, before another option, a redirection and a ;', 'cmake --build b --parallel\ncmake --build b --parallel --target x\ncmake --build b --parallel > l\ncmake --build b -j; x\n', '1,2,3,4'],
        ['on a line that goes on, and in a container', 'cmake --build b \\\n  --parallel\ndocker run i sh -c \'cmake -B b && cmake --build b --parallel\'\n', '1,3'],
        ['make -j', 'make -j\nmake -j install\nmake -j4\nmake -j"$J"\n', '1,2'],
        ['with a number', `cmake --build b ${N}\ncmake --build b --parallel 4\ncmake --build b %P% --parallel %N% --\n# cmake --build b --parallel\n`, ''],
        ['Ruby', 'system "cmake", "--build", "b", "--parallel"\nsystem "cmake", "--build", "b", "--parallel", ENV.make_jobs\n', '1', 'x.rb'],
        ['Ninja and Visual Studio', `${ninja}cmake -S a -B "c" \`\n  -A x64\ncmake --build "c" --parallel\n`, '', 'x.ps1'],
        ['the same folder once for Ninja, then for make', `${ninja}cmake -S a -B b\ncmake --build b --parallel\n`, '4'],
        ['another folder is Ninja\'s', `${ninja}cmake --build bb --parallel\n`, '3'],
    ]) { const got = bare(text, file).join(); ok(got === want, `jobs without a number, ${what}: ${got === want ? 'as it should be' : `lines ${got || 'none'}, not ${want || 'none'}`}`); }
    let n = 0;
    for (const p of ours.filter((f) => f !== __filename && !/\.(md|html)$/i.test(f) && fs.existsSync(f) && fs.statSync(f).size < 4 * 1024 * 1024)) {
        const t = fs.readFileSync(p, 'utf8'), rel = path.relative(root, p).split(path.sep).join('/');
        if (!/--build\b|\bmake\s/.test(t)) continue;
        n++;
        for (const l of bare(t, rel)) ok(false, `${rel}:${l} starts every file at once: ${N}`);
    }
    ok(n > 0, `each parallel build that make runs says how many jobs (${n} files looked at)`);
}

// 10
{
    const beside = j.ship.files.vsplugin.filter((f) => f.endsWith('.lua')).map((f) => f.replace(/^\.\.\//, '')), into = [];
    for (const p of ours) {
        const rel = path.relative(root, p).split(path.sep).join('/');
        if (!/^(Formula|packaging)\//.test(rel)) continue;
        for (const l of fs.readFileSync(p, 'utf8').split('\n').filter((x) => !/^\s*#/.test(x) && x.includes(beside[0]))) { into.push(rel); const no = beside.filter((f) => !l.includes(f)); ok(!no.length, `${rel} installs all of mpv's scripts${no.length ? `: not ${no.join(', ')}` : ''}`); }
    }
    ok(beside.length > 1 && new Set(into).size >= 3, `three packages install mpv's scripts (${beside.join(', ')}): ${into.join(', ')}`);
}

// 11
{
    const ren = require('../scripts/rename.js'), R = () => ren.rules(j), [was, now] = Object.entries(j.rename.forms)[0], file = (f, s) => ({ f, s, bin: s.includes('\0') });
    ok(ren.main(root, ['--check']) === 0, 'the name: every place is as the table says (node scripts/rename.js --check)');
    for (const [what, tree, want] of [
        ['nothing wrong', [file('a.txt', `${was} is here`), file(`${was}/b.txt`, 'x')], /^$/],
        ['another way to write it', [file('a.txt', `one\n${was.slice(0, 4)}-${was.slice(4)}`)], /^a\.txt:2: .* is no known way/],
        ['the name with a mark-up in it', [file('a.svg', `${was.slice(0, 4)}<b x="1">${was.slice(4)}</b>`)], /^a\.svg:1: .* is no known way/],
        ['letters that are counted', [file('a.c', `strncmp(e, "${was}-x", 9)`)], /^a\.c:1: counts the letters/],
        ['a binary file', [file('a.bin', `\0${[...was].join('\0')}`)], /^a\.bin: a binary file/],
        ['two names that become one', [file('a.c', `${was}Thing ${now}Thing`)], /^\S+ and the \S+ that is there would become one name/],
        ['the old name again', [file('a.c', `${was.toLowerCase()}${was.slice(-1).toLowerCase()}()`)], /holds the old name again/],
        ['two files at one place', [file(`${was}.txt`, ''), file(`${now}.txt`, '')], /there is a \S+ already$/],
    ]) { const got = ren.faults(R(), tree).join('; '); ok(want.test(got), `the name, planted: ${what}${want.test(got) ? '' : ` (got "${got}")`}`); }
    const once = ren.change(R(), 'x', `${was} ${was}s`);
    ok(once === `${now} ${now}s` && ren.change(R(), 'x', once) === once, 'the name: changed once, a second time changes nothing');
}

console.log(failed ? `names_test: ${failed} FAILED` : 'names_test: all passed');
process.exit(failed ? 1 : 0);
