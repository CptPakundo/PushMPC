// Contract of schema/parts.js (which parts of a release changed) over a made-up repository of four parts: "one" and "two" are built by
// ninja and share logic/shared.h, "page" and "data" are only mapped. Each row changes one thing and names the parts that must be built,
// or the error. Then the check of the maps, over made-up build folders of the three kinds and over this repository's own data, and the finished files of a
// part, on copies of a DLL of Windows. Usage: node tests/parts_test.js  (exit 0 = all pass)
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

// the maps: a project of one library, lib (one/one.cpp with logic/shared.h, its data made from logic/only_one.h by a step), and its test, as each generator records it
const vs = (x) => Buffer.from(`\ufeff${x.join('\r\n')}`, 'utf16le'), rules = ['lib.so: CMakeFiles/lib.dir/one.cpp.o', 'CMakeFiles/lib.dir/one.cpp.o: /w/one/one.cpp', 'CMakeFiles/lib.dir/build: lib.so', 'gen.h: /w/logic/only_one.h'].join('\n');
const listed = (home, build, os, more) => ({ 'CMakeCache.txt': `CMAKE_HOME_DIRECTORY:INTERNAL=${home}/one\nCMAKE_CACHEFILE_DIR:INTERNAL=${build}\n`, 'CMakeFiles/4.3/CMakeSystem.cmake': `set(CMAKE_SYSTEM_NAME "${os}")\n`,
    'CMakeFiles/TargetDirectories.txt': ['lib', 'lib_test'].map((t) => `${build}/CMakeFiles/${t}.dir\n`).join(''), ...more });
const make = (read, more = {}) => listed('/w', '/w/b', 'Linux', { Makefile: '', 'CMakeFiles/Makefile.cmake': 'set(CMAKE_MAKEFILE_DEPENDS\n  "/w/one/CMakeLists.txt"\n  "CMakeCache.txt"\n  )\n', 'CMakeFiles/lib.dir/build.make': rules, 'CMakeFiles/lib_test.dir/build.make': 'lib_test: /w/tests/t.cpp\nCMakeFiles/lib_test.dir/build: lib_test',
    'CMakeFiles/lib.dir/one.cpp.o.d': `CMakeFiles/lib.dir/one.cpp.o: \\\n ${read.map((f) => (f.includes(':') || /^[/]|^gen/.test(f) ? f : `/w/${f}`)).join(' \\\n ')}\n`, ...more });
const studio = (read) => listed('C:/w', 'c:/w/b', 'Windows', { 'lib.vcxproj': '<ClCompile Include="C:\\w\\one\\one.cpp" /><CustomBuild Include="C:\\w\\one\\CMakeLists.txt"><AdditionalInputs>C:\\w\\logic\\only_one.h;%(AdditionalInputs)</AdditionalInputs></CustomBuild>',
    'lib.dir/Release/lib.tlog/CL.read.1.tlog': vs([`^${read.map((f) => `C:\\W\\${f.replace(/[/]/g, '\\').toUpperCase()}`).join('|')}`]) });
const C = (map, over = {}) => P.load({ layers: {}, parts: { lib: [{ on: { 'linux-x64': [], windows: [] }, checks: { libs: ['lib'] }, map, ...over }] }, roots: [], unshipped: over.unshipped || ['*/**'], keys: over.keys, ours: over.ours }, {}, {});
const T = tree({ 'one/CMakeLists.txt': 'a', 'two/shared.h': 'a', '.github/workflows/w.yml': 'a' }), said = { 'one/CMakeLists.txt': 'add_library(lib SHARED)', '.github/workflows/w.yml': 'run: node schema/parts.js check libs=b packed=p', 'one/one.cpp': '#include "logic/shared.h"\n#include <vector>\n#include "x/outside.h"' };
const maps = (map, files, over, texts = said, t = T) => P.check(files ? { libs: folder(`b${n}`, files) } : {}, t, C(map, over), (f) => texts[f] || '').bad.map((b) => b.replace(/ \S*pm-parts-\S*/, '')).sort().join('; ');
const WHOLE = ['one/**', 'logic/shared.h', 'logic/only_one.h'], HOLE = ['one/**', 'logic/only_one.h'], read1 = ['one/one.cpp', 'logic/shared.h'];
for (const [kind, files, os] of [['Makefiles', make([...read1, 'gen.h', '/usr/include/stdio.h']), 'linux-x64'], ['Visual Studio', studio(read1), 'windows']]) {
    row(`maps, ${kind}: whole`, maps(WHOLE, files), '');
    row(`maps, ${kind}: a header the map does not name`, maps(HOLE, files), `logic/shared.h: lib-${os} is made from it, its map does not name it`);
    row(`maps, ${kind}: what a build step reads`, maps(['one/**', 'logic/shared.h'], files), `logic/only_one.h: lib-${os} is made from it, its map does not name it`);
}
row('maps: a folder where nothing was built', maps(WHOLE, { ...make(read1), 'CMakeFiles/lib.dir/one.cpp.o.d': '' }).replace(/ in: /, ': '), /^libs: lib-linux-x64: none of lib was built/);
row('maps: a target that was not built beside a library that was', maps(WHOLE, make(read1, { 'CMakeFiles/lib.dir/build.make': `CMakeFiles/lib.dir/build: CMakeFiles/lib_test.dir/x.o\n${rules.split('\n')[1]}`, 'CMakeFiles/lib_test.dir/x.o.d': 'x.o: /w/one/one.cpp', 'CMakeFiles/lib.dir/one.cpp.o.d': '' })), /none of lib was built/);
row('maps: a folder of a system no part has', maps(WHOLE, make(read1, { 'CMakeFiles/4.3/CMakeSystem.cmake': 'set(CMAKE_SYSTEM_NAME "Darwin")' })), /^libs: no part for macos is checked/);
row('maps: a folder for another processor', maps(HOLE, make(read1, { 'CMakeFiles/4.3/CMakeSystem.cmake': 'set(CMAKE_SYSTEM_NAME "Linux")\nset(CMAKE_SYSTEM_PROCESSOR "aarch64")' })), /^libs: no part for linux is checked/);
row('maps: a line that matches nothing', maps([...WHOLE, 'one/gone/**']), 'lib-linux-x64: one/gone/** matches no file; lib-windows: one/gone/** matches no file');
row('maps: a folder no job hands over', maps(WHOLE, null, {}, { ...said, '.github/workflows/w.yml': 'node schema/parts.js check packed=p' }), /^libs: .* no job hands it/);
row('maps: a file no part owns', maps(WHOLE, null, { unshipped: ['tests/**', '.github/**', 'build/**', 'data/**', 'pins/**', 'scripts/**', 'two/**', 'ui/**'] }), /^logic\/nobody\.h: no part owns it [^;]*$/);
row('maps: finished parts no job hands over', maps(WHOLE, null, {}, { ...said, '.github/workflows/w.yml': 'node schema/parts.js check libs=b' }), /^packed: no job hands/);
const called = (map, only) => P.check({}, T, P.load({ layers: {}, parts: { lib: [{ on: { windows: [] }, jobs: { '': ['mine'] }, map, compiles: ['one/one.cpp'] }], far: [{ on: { linux: [] }, map: ['.github/workflows/x.yml'] }] }, roots: [], unshipped: ['*/**'] }, {}, {}), (f) => ({
    '.github/workflows/release.yml': 'jobs:\n  mine:\n    uses: ./.github/workflows/w.yml\n    with: { only: arm }\n', '.github/workflows/w.yml': `jobs:\n  piece:\n    if: \${{ inputs.only == '${only}' }}\n    uses: ./.github/workflows/x.yml\n` })[f] || '').bad.filter((b) => b.includes('calls it')).join('; ');
row("maps: a workflow that a part's job calls, named by another part only", called(WHOLE, 'arm'), '.github/workflows/x.yml: the job piece of .github/workflows/w.yml calls it for lib-windows, whose map or key does not name it');
row('maps: the same, named by the part itself', called([...WHOLE, '.github/workflows/x.yml'], 'arm'), ''); row('maps: a workflow called for another release job', called(WHOLE, 'x64'), '');
row('maps: a target that is gone', maps(WHOLE, null, {}, { ...said, 'one/CMakeLists.txt': 'add_library(other)' }), /^lib: .* no CMake file makes it/);
row('maps: what a plain compiler call includes', maps(['one/**'], null, { checks: undefined, compiles: ['one/one.cpp'], unshipped: ['tests/**'] }), /logic\/shared\.h: lib-linux-x64 is made from it, its map does not name it/);
row('maps: what a Python script of the map imports', maps(['one/**'], null, { checks: undefined, unshipped: ['tests/**'] }, { ...said, 'one/gen.py': 'import os\nimport helper' }, new Map([...T, ['one/gen.py', 'a'], ['two/tools/helper.py', 'a']])), /two\/tools\/helper\.py: lib-linux-x64 is made from it/);
row('maps: a name that is there twice is the one the map has', maps(['one/one.cpp', 'logic/**'], null, { checks: undefined, compiles: ['one/one.cpp'], unshipped: ['tests/**'] }, { ...said, 'one/one.cpp': '#include "shared.h"' }).includes('shared.h: lib'), false);
const sha1 = (s) => require('crypto').createHash('sha1').update(`blob ${s.length}\0${s}`).digest('hex'), pack = { 'parts/lib/manifest.txt': 'component=lib\ncontract={"os":["linux"],"arch":["x64"]}\n', 'parts/lib/bin.so': 'made', 'parts/lib/shared.h': 'text\r\n' }, blobs = tree({ 'logic/shared.h': sha1('text\n') });
for (const [name, map, files, want] of [['whole', WHOLE, pack, ''], ['a copied file the map does not name', HOLE, pack, 'logic/shared.h: lib-linux-x64 carries it, its map does not name it'], ['a folder without a finished part', WHOLE, { 'a.txt': 'a' }, /^packed: no finished part/]])
    row(`finished parts: ${name}`, P.check({ packed: folder(`p${n}`, files) }, blobs, C(map)).bad.join('; '), want);
row("maps: the workflow a part's job lies in", P.check({}, T, P.load({ layers: {}, parts: { lib: [{ on: { windows: [] }, jobs: { '': ['mine'] }, map: WHOLE, compiles: ['one/one.cpp'] }], far: [{ on: { linux: [] }, jobs: { '': ['mine'] }, map: ['.github/workflows/w.yml'] }] }, roots: [], unshipped: ['*/**'] }, {}, {}),
    (f) => (f.endsWith('release.yml') ? 'jobs:\n  mine:\n    uses: ./.github/workflows/w.yml\n' : '')).bad.filter((b) => b.includes(' there, ')).join('; '), ".github/workflows/w.yml: the job mine makes lib-windows there, its map or the job's key does not name it");
// who makes what a finished part carries: each kind of maker, named by the row and not
const by = { 'one/CMakeLists.txt': 'add_library(lib SHARED a.cpp)\nadd_custom_target(all_of)\nadd_dependencies(all_of helper)\nadd_executable(helper b.cpp)\nadd_library(two_dll MODULE c.cpp)\nset_target_properties(two_dll PROPERTIES PREFIX "" OUTPUT_NAME "second")',
    'one/make.sh': 'cc -O2 one/hook.c -o "$out/hook.so"\n    name="glue-$maj.$min.so"\nsh app/tool/build.sh "$out/tool"' }, OWNED = [...blobs.keys(), ...Object.keys(by), 'one/hook.c'];
const carries = (file, over, map = WHOLE) => P.check({ packed: folder(`m${n}`, { ...pack, [`parts/lib/${file}`]: file === 'tool' ? '\x7fELF' : 'made' }) }, new Map([...blobs, ...OWNED.map((f) => [f, blobs.get(f) || 'a'])]), C(map, over), (f) => by[f] || '').bad.join('; ');
for (const [name, file, right, wrong, maker, map] of [['a target', 'liblib.so', {}, { checks: { libs: ['helper'] } }, 'lib'], ['a target under another name', 'second.dll', { checks: { libs: ['two_dll'] } }, {}, 'two_dll'], ["a target's own need", 'sub/helper.exe', { checks: { libs: ['all_of'] } }, {}, 'helper'],
    ["a compiler call's source", 'hook.so', { compiles: ['one/hook.c'] }, {}, 'hook.c'], ['a script that names it by version', 'libglue-8.1.so', {}, {}, 'one/make.sh', ['logic/*']], ['a build script told its name', 'tool', {}, {}, 'app/tool/build.sh', WHOLE]]) {
    row(`packed from ${name}: in the row`, carries(file, right, file === 'tool' ? [...WHOLE, 'app/tool/**'] : WHOLE), ''); row(`packed from ${name}: not in the row`, carries(file, wrong, map), `${file}: lib-linux-x64 carries it, made by ${maker}: the part's row names none of them (ci.json reads, checks, compiles, map)`);
}
row("packed from another maker's package: only said", carries('libother-9.so', {}), ''); row('packed: our name, and nobody makes it', carries('libOurs_old.so', { ours: ['ours_'] }), "libOurs_old.so: lib-linux-x64 carries it, its name is ours and nothing here is found to make it (schema/parts.js makers)");
for (const [name, bin, want] of [['with all it must have', 'x\0pushmpc built with: processor vulkan;\0y', ''], ['without an engine', 'x\0pushmpc built with: processor;\0', 'lib-linux-x64: bin.so was not built with vulkan (it says: processor)'], ['that does not say', 'made', /bin\.so was not built with vulkan \(it does not say/]])
    row(`a finished module ${name}`, P.check({ packed: folder(`h${n}`, { ...pack, 'parts/lib/bin.so': bin }) }, blobs, C(WHOLE, { has: { 'bin.so': ['vulkan'] } })).bad.join('; '), want);
row('a word no module says', maps(WHOLE, null, { has: { 'bin.so': ['vulcan'] } }), /^vulcan: ci\.json has asks/);
const loose = C(['one/**'], { checks: undefined }), kept = Object.fromEntries(Object.entries(loose.parts).map(([k, r]) => { const lines = P.lines({ files: ['one/CMakeLists.txt', 'one/one.cpp', 'one/version.h'], says: r.says, tools: r.tools }, T, loose); return [k, { lines, inputs: P.sha(lines) }]; }));
row('a part of sources that nothing holds is built anew', built(P.plan({ components: [{ name: 'lib', os: ['linux'], arch: ['x64'], inputs: kept['lib-linux-x64'].inputs }, { name: 'lib', inputs: kept['lib-windows'].inputs }] }, { parts: kept }, T, loose)), 'lib-linux-x64 lib-windows');
const keyed = (t) => P.keyOf('a', tree(t), P.load({ layers: {}, parts: { one: [{ on: { '': [] }, jobs: { '': ['a'] }, map: ['data/**'] }] }, keys: { a: ['one/**'] }, roots: [], unshipped: [] }, {}, {}));
const keyM = (keys) => P.load({ layers: {}, parts: { one: [{ on: { 'windows-x64': [] }, jobs: { '': ['a'] }, reads: { one: ['one.dll'] }, map: ['build/**'] }] }, keys: { a: keys }, roots: [], unshipped: ['*/**'] }, {}, {});
const looked = (keys) => P.record({ one: 'C:/b/one' }, null, tree(), keyM(keys), false, () => ({ compiled: ['C:/repo/one/one.cpp', 'C:/repo/logic/shared.h'], src: 'C:/repo', build: 'C:/b/one' })).bad.join('; ');
row("a record inside its job's key", looked(['one/**', 'logic/**']), ''); row("a record with a file outside its job's key", looked(['one/**']), 'logic/shared.h: one-windows-x64 reads it, the cache key of the job a (ci.json keys) does not name it');
const beside = M(); beside.keys = { b: ['odd/**'] }; const only = P.plan(last().rel, last().rec, tree({ 'odd/new.txt': 'a' }), beside);
row("a file only a job's key knows builds that job's parts", `${built(only)}: ${only.unowned.length}`, `${TWO}: 0`);
row('a cache key: its own files and the maps of its parts', [{ 'one/one.cpp': 'b' }, { 'data/table.json': 'b' }, { 'ui/page.js': 'b' }].map((t) => keyed(t) !== keyed({})).join(), 'true,true,false');
const waits = fs.readFileSync(path.join(__dirname, '../.github/workflows/release.yml'), 'utf8').match(/^  extras:\n    needs: \[([^\]]+)\]/m)[1].split(', ').sort().join(), extras = P.load().parts.extras;
row('the jobs behind the files no list names', extras.jobs.slice().sort().join(), waits);
// this repository's own release after one where nothing changed: every part a list can name (it has a row in components.json) stands in the last one
const OWN = P.load(), TREE = P.treeOf(), like = (globs) => { const r = globs.map(require('../schema/ci.js').glob); return (f) => r.some((x) => x.test(f)); }, none = like(OWN.unshipped), was = Object.fromEntries(Object.entries(OWN.parts).map(([k, r]) => {
    const in_ = like(r.map), lines = P.lines({ files: [...TREE.keys()].filter((f) => in_(f) || (r.reads && !none(f))), says: r.says, tools: r.tools }, TREE, OWN); return [k, { lines, inputs: P.sha(lines) }]; }));
const names = Object.entries(OWN.parts).filter(([, r]) => r.says.length).map(([k, r]) => ({ name: r.id, os: r.os && [r.os], arch: r.arch && [r.arch], inputs: was[k].inputs })), idle = P.plan({ components: names }, { parts: was }, TREE, OWN).idle;
row('they run also when nothing changed, others do not', `${waits.split(',').filter((j) => idle.includes(j))} ${['core', 'vlc', 'app'].filter((j) => !idle.includes(j))}`, ' ');
const own = P.check({}, P.treeOf(), P.load()); row("maps: this repository's own", own.bad.join('; '), ''); row("maps: every part of this repository's is held", own.said.join('; '), '');
const cut = folder('cut', { 'a.dll': dll.subarray(0, 200) }); row('finished files, twice the same cut one', P.differs(cut, cut).join(), 'a.dll');
// the kind of Mac each job of the release asks for is data (toolchain-pin.json runners), never a word in a job; the generator's own text gives another kind at each attempt
const CI = require('../schema/ci.js'), flow = (runsOn) => (f) => (f.endsWith('release.yml') ? 'jobs:\n  mine:\n    uses: ./.github/workflows/w.yml\n' : `jobs:\n  piece:   # macos-15\n    runs-on: ${runsOn}\n`);
row('no job of a release names a kind of Mac itself', CI.byHand().join('; '), '');
row('... one that does, in a workflow the release calls', [CI.byHand(flow('macos-15')), CI.byHand(flow(`\${{ matrix.os || ${CI.choice()} }}`)).filter((x) => /macos/.test(x)), CI.byHand(flow('macos-26'), { comparisons: { '.github/workflows/w.yml': ['macos-26'] } })].map((x) => x.join()).join('|'), '.github/workflows/w.yml:3: macos-15||');
const handed = (call) => (f) => (f.endsWith('release.yml') ? `jobs:\n  mine:\n    uses: ./.github/workflows/w.yml\n    with: { ${call} }\n` : `on:\n  workflow_call:\n    inputs:\n      mac:\n        type: string\njobs:\n  piece:\n    runs-on: \${{ ${CI.choice()} }}\n`);
row('... and the input mac reaches it', ['tests: false', "mac: '${{ inputs.mac }}'", 'part: release'].map((c) => CI.byHand(handed(c)).join()).join('|'), '.github/workflows/w.yml: mine hands it no mac||');
const lists = (labels) => [...CI.choice(labels).matchAll(/(?:inputs\.mac == '(\w+)' && )?'(\{.*?\})'/g)].map(([, first, l]) => `${first || ''}:${Object.entries(JSON.parse(l)).map(([n, k]) => n + k).join('')}`).join(' ');
row('... and each attempt asks for the next kind, from the first or from the one the input names', lists(['a', 'b', 'c']), 'b:1b2c3a4b5c6a c:1c2a3b4c5a6b :1a2b3c4a5b6c');
fs.rmSync(top, { recursive: true, force: true });
console.log(`parts_test: ${n} checks, ${fail} failed`);
process.exit(fail ? 1 : 0);
