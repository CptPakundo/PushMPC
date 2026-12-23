// Contract of schema/parts.js (which parts of a release changed) over a made-up repository of four parts: "one" and "two" are built by
// ninja and share logic/shared.h, "page" and "data" are only mapped. Each row changes one thing and names the parts that must be built,
// or the error. Then the finished files of a part, on copies of a DLL of Windows. Usage: node tests/parts_test.js  (exit 0 = all pass)
'use strict';
const fs = require('fs'), os = require('os'), path = require('path');
const P = require('../schema/parts.js');
const M = (over = {}) => P.load({
    layers: { ui: ['ui/**'] },
    parts: {
        one: [{ on: { 'windows-x64': [] }, jobs: { '': ['a'] }, reads: { one: ['one.dll'] }, map: ['build/flags.cmd'] }], two: [{ on: { 'windows-x64': [] }, jobs: { '': ['a', 'b'] }, reads: { two: ['two.dll'] } }],
        page: [{ on: { 'linux-x64': ['gcc'], macos: ['clang'] }, map: ['ui', 'ship.files'] }], data: [{ on: { '': [] }, map: over.data || ['data/**'] }],
    },
    roots: [{ at: '/MSVC/([0-9.]+)/', tool: 'msvc' }, { at: '/sdk-[0-9.]+/', by: ['pins/sdk.json'] }],
    notInput: ['one/version.h'], unshipped: over.unshipped || ['tests/**'],
}, { files: ['run.ps1'], note: 'text' }, { msvc: { version: '14.5' }, gcc: { version: '13' }, clang: { version: '17' }, ...over.tools }, over.facts);
const tree = (over = {}) => new Map(Object.entries({ 'logic/shared.h': 'a', 'logic/only_one.h': 'a', 'logic/nobody.h': 'a', 'one/one.cpp': 'a', 'one/version.h': 'a', 'two/two.cpp': 'a', 'two/inc/two.h': 'a',
    'build/flags.cmd': 'a', 'ui/page.js': 'a', 'scripts/run.ps1': 'a', 'data/table.json': 'a', 'pins/sdk.json': 'a', 'tests/t.cpp': 'a', ...over }).filter(([, b]) => b));
const R = 'C:/repo', under = (b) => (x) => (x.includes(':') ? x : `${b}/${x}`);
const read = { one: ['logic/shared.h', 'logic/only_one.h', 'one/one.cpp', 'ONE/Version.h', 'C:/b/one/one.obj', 'C:/deps/sdk-1.2/sdk.h', 'C:/VC/MSVC/14.5/include/vector'], two: ['logic/shared.h', 'two/two.cpp', 'two/inc/two.h'] };
const sorted = (n, m, t, more = []) => P.sort({ compiled: [...read[n], ...more].map(under(R)), dirs: [R, `${R}/two/inc`, `C:/b/${n}`].filter((d) => n === 'two' || !/inc/.test(d)) }, R, `C:/b/${n}`, t, m);

// the last release: every part's lines, and the list that names their inputs
function last(m = M(), t = tree()) {
    const parts = {};
    for (const [k, row] of Object.entries(m.parts)) {
        const r = row.reads ? sorted(Object.keys(row.reads)[0], m, t) : { files: [], looks: [], tools: [] }, map = [...t.keys()].filter((f) => k === 'one-windows-x64' ? f === 'build/flags.cmd' : k.startsWith('page') ? /^ui\/|run\.ps1/.test(f) : k === 'data' && f.startsWith('data/'));
        const lines = P.lines({ ...r, files: [...r.files, ...map], tools: [...row.tools, ...r.tools] }, t, m);
        parts[k] = { inputs: P.sha(lines), lines };
    }
    return { rec: { parts }, rel: { components: Object.entries(parts).map(([k, p]) => ({ name: k.split('-')[0], os: k.split('-')[1], arch: k.split('-')[2], inputs: p.inputs })) } };
}
const ALL = 'data one-windows-x64 page-linux-x64 page-macos two-windows-x64', ONE = 'one-windows-x64', TWO = 'two-windows-x64';
let fail = 0, n = 0;
const row = (name, got, want) => { n++; const ok = want instanceof RegExp ? want.test(got) : got === want; if (!ok) { fail++; console.log(`FAIL ${name}: ${got || '(nothing)'}, wanted ${want || '(nothing)'}`); } };
const built = (p) => Object.keys(p.build).filter((k) => p.build[k]).sort().join(' ');
const plan = (over, m = M(), l = last()) => P.plan(l.rel, l.rec, tree(over), m);

for (const [name, change, want] of [
    ['nothing changed', {}, ''],
    ['exactly that part: one', { 'one/one.cpp': 'b' }, ONE], ['exactly that part: two', { 'two/two.cpp': 'b' }, TWO], ['exactly that part: data', { 'data/table.json': 'b' }, 'data'],
    ['exactly that part: page', { 'ui/page.js': 'b' }, 'page-linux-x64 page-macos'], ['a file on the ship list', { 'scripts/run.ps1': 'b' }, 'page-linux-x64 page-macos'],
    ['a build script', { 'build/flags.cmd': 'b' }, ONE], ['a shared header names both', { 'logic/shared.h': 'b' }, `${ONE} ${TWO}`], ['a header only one reads', { 'logic/only_one.h': 'b' }, ONE],
    ['a removed file counts', { 'logic/only_one.h': '', 'logic/nobody.h': 'a' }, /one-windows-x64/], ['a removed mapped file', { 'data/table.json': '' }, 'data'],
    ['a new file in a look folder', { 'two/inc/deep/new.h': 'a' }, TWO], ['a new file beside shared headers', { 'logic/new.h': 'a' }, `${ONE} ${TWO}`], ['a new mapped file', { 'data/more.json': 'a' }, 'data'],
    ['a header nobody reads', { 'logic/nobody.h': 'b' }, ''], ['a raised SDK pin', { 'pins/sdk.json': 'b' }, ONE], ['the release number', { 'one/version.h': 'b' }, ''], ['a test', { 'tests/t.cpp': 'b' }, ''],
]) { const p = plan(change); row(name, built(p), want); row(`${name}: no error`, p.bad.join(), ''); }
row('a removed file is said to be gone', plan({ 'logic/only_one.h': '' }).why.join(), /one-windows-x64: .*now file logic\/only_one\.h gone/);
row('a raised tool version', built(plan({}, M({ tools: { msvc: { version: '14.6' } } }))), ONE);
row('a raised image of one system', built(plan({}, M({ tools: { gcc: { version: '14' } } }))), 'page-linux-x64');
const odd = plan({ 'odd/new.txt': 'a' });
row('a file no part owns', built(odd), ALL);
row('a file no part owns is named', odd.why.join(), /^every part: odd\/new\.txt: no part owns it/);
row('a file no part owns: no error', odd.bad.join(), '');
row('an unshipped file a part reads', plan({}, M({ unshipped: ['tests/**', 'two/**'] })).bad.join(), /two\/two\.cpp: unshipped .* but a part reads it/);
const l = last();
row('no list yet', built(P.plan(null, null, tree(), M())), ALL);
row('a part the list does not have', built(P.plan({ components: l.rel.components.filter((e) => e.name !== 'two') }, l.rec, tree(), M())), TWO);
row('a ninja part without a record', built(P.plan(l.rel, { parts: { ...l.rec.parts, [TWO]: undefined } }, tree(), M())), ALL);
l.rec.parts[TWO].lines = l.rec.parts[TWO].lines.filter((x) => !x.includes('two.h'));
row('a record that is not the signed one', built(P.plan(l.rel, l.rec, tree(), M())), TWO);
row('an outside path no root names', sorted('two', M(), tree(), ['X:/stray/x.h']).bad.join(), /^X:\/stray\/x\.h: read by the build, but neither/);
row('a tool of another version', sorted('two', M(), tree(), ['C:/VC/MSVC/14.4/include/map']).bad.join(), /^msvc 14\.4 built it, toolchain-pin\.json says 14\.5/);
row('what the build made itself', sorted('two', M(), tree(), ['C:/b/two/gen/x.h']).bad.join(), '');
const took = (over) => P.record({}, last().rec, tree(over), M());
row('an unchanged part is taken over', `${took({}).bad.length} ${took({}).parts[ONE].inputs === last().rec.parts[ONE].inputs}`, '0 true');
row('a changed part nobody built', took({ 'one/one.cpp': 'b' }).bad.join(), /^one-windows-x64: changed, and its build folders \(one\) are not named$/);
row('a part with no build and no record', P.record({}, null, tree(), M()).bad.length, 2);
try { P.load({ layers: {}, parts: { one: [{ on: { '': ['none'] } }] }, roots: [], unshipped: [] }, {}, {}); row('an unknown tool name', '', 'an error'); } catch (e) { row('an unknown tool name', e.message, /no tool none/); }
row('jobs no changed part needs', [plan({}), plan({ 'one/one.cpp': 'b' }), plan({ 'two/two.cpp': 'b' })].map((p) => p.idle.join('+')).join(' '), 'a+b b ');
row('what a part says about itself', built(plan({}, M({ facts: { one: { os: ['windows'], oldest: 2 } } }))), ONE);
try { M({ facts: { one: { os: ['windows'] }, new_part: { os: ['windows'] } } }); row('a part of the release without a row', '', 'an error'); } catch (e) { row('a part of the release without a row', e.message, /part new_part .* has no row/); }
const entry = (e) => (P.entryOf({ components: [{ name: 'one', ...e }] }, M().parts[ONE]) ? 'its own' : 'none');
row('the entry of a part', [{}, { os: ['windows', 'linux'] }, { os: ['linux'] }, { arch: ['x64'] }, { arch: ['arm64'] }].map(entry).join(', '), 'its own, its own, none, its own, none');
const both = { components: [{ name: 'page', url: 'w' }, { name: 'page', os: ['macos'], url: 'm' }, { name: 'page', os: ['linux'], arch: ['arm64'], url: 'a' }, { name: 'page', os: ['linux'], arch: ['x64'], url: 'l' }] };
row('one id in three systems', ['page-linux-x64', 'page-macos'].map((k) => P.entryOf(both, M().parts[k]).url).join(), 'l,m');
row('an entry of another system only', P.entryOf({ components: both.components.slice(0, 2) }, M().parts['page-linux-x64']), undefined);
try { M({ facts: { one: [{ os: ['windows'] }, { os: ['macos'] }] } }); row('a part with no row for one of its systems', '', 'an error'); } catch (e) { row('a part with no row for one of its systems', e.message, /part one .* has no row for macos/); }
const two = P.record({}, [{ parts: {} }, last().rec], tree(), M());
row('a record from another job', `${two.bad.length} ${Object.keys(two.parts).sort().join(' ')}`, `0 ${ALL}`);
row('a job that makes some parts', P.record({}, null, tree(), M(), true).bad.length, 0); row('a job that makes one part', Object.keys(P.record({}, null, tree(), M(), 'data').parts).join(), 'data');

const top = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-parts-')), dll = fs.readFileSync(path.join(process.env.SystemRoot, 'System32/version.dll')), pe = dll.readUInt32LE(60), opt = pe + 24, code = opt + dll.readUInt16LE(pe + 20) + 20;   // code: the first section's place in the file
const folder = (name, files) => { for (const [f, b] of Object.entries(files)) { const at = path.join(top, name, f); fs.mkdirSync(path.dirname(at), { recursive: true }); fs.writeFileSync(at, b); } fs.mkdirSync(path.join(top, name), { recursive: true }); return path.join(top, name); };
const but = (change) => { const b = Buffer.from(dll); return change(b) || b; }, part = { 'a.dll': dll, 'shaders/a.dxil': 'a', 'manifest.txt': '1' }, old = folder('old', part);
for (const [i, [name, files, want]] of [
    ['the same files', part, ''], ['another manifest', { ...part, 'manifest.txt': '2' }, ''],
    ['another link time and checksum', { ...part, 'a.dll': but((b) => { b.writeUInt32LE(1, pe + 8); b.writeUInt32LE(1, opt + 64); }) }, ''],
    ['another signature', { ...part, 'a.dll': but((b) => { const end = b.readUInt32LE(opt + 144) || b.length; b.writeUInt32LE(end, opt + 144); b.writeUInt32LE(8, opt + 148); return Buffer.concat([b.subarray(0, end), Buffer.alloc(8, 1)]); }) }, ''],
    ['one byte of code', { ...part, 'a.dll': but((b) => { b[b.readUInt32LE(code) + 64] ^= 1; }) }, 'a.dll'], ['a program file cut short', { ...part, 'a.dll': dll.subarray(0, 200) }, 'a.dll'],
    ['another shader', { ...part, 'shaders/a.dxil': 'b' }, 'shaders/a.dxil'], ['a file more', { ...part, 'b.txt': '' }, 'b.txt'], ['a file less', { 'a.dll': dll }, 'shaders/a.dxil'],
    ['an empty folder', {}, '(a folder without files)'],
].entries()) row(`finished files, ${name}`, P.differs(old, folder(`f${i}`, files), ['manifest.txt']).join(), want);
row('finished files, two empty folders', P.differs(folder('e1', {}), folder('e2', {})).length, 1);
const cut = folder('cut', { 'a.dll': dll.subarray(0, 200) }); row('finished files, twice the same cut one', P.differs(cut, cut).join(), 'a.dll');
fs.rmSync(top, { recursive: true, force: true });
console.log(`parts_test: ${n} checks, ${fail} failed`);
process.exit(fail ? 1 : 0);
