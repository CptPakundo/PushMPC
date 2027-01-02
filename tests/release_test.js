// A release builds only the parts that changed: the real plan, stage and package scripts, twice, on made-up parts. A clone of this commit in a
// temporary folder gets a map of one file per part (made/<part>.txt), a signing key made for the run and built files of a few bytes. Run 1:
// no release yet. Run 2: one part's file changed; only that part's built files are there. Run 3: one part of the engine. Run 4, 5:
// the app for Linux, the app for macOS (one id in three systems). Run 6, 7: a new engine, an input of all its parts, where few of the
// finished files differ. Then what must stop a release.
// Also: the jobs schema/ci.json names for a part are jobs of release.yml.
// Usage: node tests/release_test.js [<commit>]  (Windows; default HEAD; exit 0 = all pass)
'use strict';
const fs = require('fs'), os = require('os'), path = require('path'), crypto = require('crypto');
const { spawn, spawnSync } = require('child_process');
// by its short name where Windows keeps one, as TEMP is for a user with a long name: the scripts' file lists may not depend on how a folder is named
const made = fs.mkdtempSync(path.join(os.tmpdir(), 'pm-release-'));
const top = spawnSync('cmd.exe', ['/d', '/c', `for %I in ("${made}") do @echo %~sI`], { encoding: 'utf8', windowsHide: true, windowsVerbatimArguments: true }).stdout.trim() || made, repo = path.join(top, 'repo'), at = (...p) => path.join(top, ...p), key = path.join(repo, 'app/updater/release-key.xml');
const live = new Set();   // the programs that run now: none outlives a red end
process.on('exit', () => { for (const p of live) p.kill(); try { fs.rmSync(top, { recursive: true, force: true, maxRetries: 5 }); } catch { console.log(`left behind: ${top}`); } });
// as below PowerShell 7: its modules come first, and its Archive module (here one that only refuses) stands in for the one Windows PowerShell can use
const foreign = 'Microsoft.PowerShell.Archive', foreignAt = at('modules', foreign); fs.mkdirSync(foreignAt, { recursive: true });
fs.writeFileSync(path.join(foreignAt, `${foreign}.psm1`), "function Expand-Archive { throw 'the Archive module of another PowerShell' }\nfunction Compress-Archive { throw 'the Archive module of another PowerShell' }\n");
fs.writeFileSync(path.join(foreignAt, `${foreign}.psd1`), `@{ ModuleVersion = '9.9'; RootModule = '${foreign}.psm1'; FunctionsToExport = 'Expand-Archive', 'Compress-Archive' }\n`);
// ... and its Utility module, which Windows PowerShell cannot load: without Windows' own in front there is no Get-FileHash
const utility = 'Microsoft.PowerShell.Utility'; fs.mkdirSync(at('modules', utility)); fs.writeFileSync(at('modules', utility, `${utility}.psd1`), "@{ ModuleVersion = '7.0.0.0'; CompatiblePSEditions = 'Core'; PowerShellVersion = '7.0'; FunctionsToExport = 'Get-FileHash' }\n");
const windows = path.join(process.env.SystemRoot || 'C:\\Windows', 'System32\\WindowsPowerShell\\v1.0\\Modules');
// Windows takes one of two names that differ in case alone, and a caller may hand it on in capitals (Python does): the inherited one goes
const env = { ...Object.fromEntries(Object.entries(process.env).filter(([k]) => k.toUpperCase() !== 'PSMODULEPATH')), PSModulePath: `${at('modules')};${process.env.PSModulePath || windows}`, LOCALAPPDATA: at('local'), APPDATA: at('roaming'), GITHUB_OUTPUT: '', PUSHMPC_CODESIGN: '', PUSHMPC_BUILD_DIR: at('none') };
for (const k of ['PUSHMPC_LAST_RELEASE', 'PUSHMPC_PARTS', 'PUSHMPC_SIGNING_KEY', 'PUSHFLOW_PYTHON']) delete env[k];
const run = (exe, args, more = {}) => new Promise((done) => {
    const p = spawn(exe, args, { windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'], env: { ...env, ...more } }), said = ['', '']; live.add(p);
    [p.stdout, p.stderr].forEach((s, i) => s.setEncoding('utf8').on('data', (d) => { said[i] += d; }));
    const end = (code) => { live.delete(p); done({ code, text: said.join('').replace(/\s+/g, ' ') }); }; p.on('error', () => end(null)); p.on('close', end);
});
const python = ['py', 'python', 'python3'].find((x) => spawnSync(x, ['-I', '-c', ''], { env, windowsHide: true }).status === 0);
const must = async (told, what) => { const r = await told; if (r.code !== 0) { console.log(`release_test: ${what} ended with ${r.code}: ${r.text.slice(-1500)}`); process.exit(1); } return r; };
const ps = (file, args, more) => run('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', path.join(repo, file), ...args], more);
const git = (...a) => must(run('git', ['-C', repo, '-c', 'user.name=test', '-c', 'user.email=test@example.invalid', ...a]), `git ${a[0]}`);
const put = (f, s) => { fs.mkdirSync(path.dirname(f), { recursive: true }); fs.writeFileSync(f, s); };
const read = (f) => JSON.parse(fs.readFileSync(f, 'utf8')), sha = (f) => crypto.createHash('sha256').update(fs.readFileSync(f)).digest('hex');
const [LIST, SIG] = ['Json', 'Sig'].map((x) => JSON.stringify(read(path.join(__dirname, '../schema/names.json'))).match(new RegExp(`"kAssetRelease${x}","value":"([^"]+)`))[1]);
let n = 0, fail = 0;
const ok = (name, good, got = '') => { n++; if (!good) { fail++; console.log(`FAIL ${name}: ${got}`); } };

(async () => {   // a step waits for the one it builds on; what needs nothing but the same commit runs beside it
await must(run('git', ['clone', '-q', '--shared', path.resolve(__dirname, '..'), repo]), 'the clone');
if (process.argv[2]) await git('checkout', '-q', process.argv[2]);
const map = read(path.join(repo, 'schema/ci.json'));
map.parts = Object.fromEntries(Object.entries(map.parts).map(([id, rows]) => [id, rows.flatMap((r) => ['', 'windows-x64', 'linux-x64', 'macos'].filter((on) => r.on[on]).map((on) =>
    ({ on: { [on]: [] }, jobs: r.jobs && { '': r.jobs[on] || r.jobs[''] || [] }, map: [`made/${[id, on].filter(Boolean).join('-')}.txt`] })))]).filter(([, rows]) => rows.length));
map.unshipped = ['**/*']; map.layers.tarball = ['made/tarball.txt'];
put(path.join(repo, 'schema/ci.json'), JSON.stringify(map));
for (const f of Object.values(map.parts).flat().flatMap((r) => r.map)) put(path.join(repo, f), '1');
await must(ps('scripts/new-signing-key.ps1', ['-OutDir', at('key'), '-PublicKey', key]), 'the signing key');
await git('add', '-A'); await git('commit', '-q', '-m', 'made up');
const signing = { PUSHMPC_SIGNING_KEY: fs.readFileSync(at('key/release-private.xml'), 'utf8') };

// one release: plan -> record -> the Linux and the Mac download's parts -> stage -> package. built = { part: text of its made-up files }, more.posix = the same per
// system; without it their jobs made a setup nobody asked for and nothing else
const TOP = { setup: 'setup.sh', vlc: 'vlc/libpushmpc_plugin.so', app: 'app/pushmp', 'kodi-addon': 'kodi/install.sh' };
async function release(name, version, last, built, more = {}) {
    const own = Object.fromEntries(['LOCALAPPDATA', 'APPDATA', 'TEMP', 'TMP'].map((k) => [k, at(`${name}-${k.toLowerCase()}`)])); for (const d of Object.values(own)) fs.mkdirSync(d, { recursive: true });   // no other run's work files
    const dir = at(name), prev = at(`${name}-last`), bin = at(`${name}-bin`), rel = path.join(dir, 'release');
    if (!more.keepPlan) { const p = await run(process.execPath, [path.join(repo, 'scripts/ci/shared/release-plan.js'), prev, last], own); if (p.code) return p; ok(`${name}: plan`, more.want.test(p.text), p.text.slice(-600)); }
    if (more.between) more.between(prev);
    fs.mkdirSync(rel, { recursive: true });
    await must(run(process.execPath, [path.join(repo, 'schema/parts.js'), 'record', path.join(rel, 'parts.json'), ...(fs.existsSync(path.join(prev, 'parts.json')) ? ['--from', path.join(prev, 'parts.json')] : [])], own), 'record');
    const dist = path.join(dir, 'dist');
    for (const [os, arch] of [['linux', 'x86_64'], ['macos', 'any']]) {
        const top = path.join(dir, os); fs.mkdirSync(top, { recursive: true });
        for (const [id, s] of Object.entries((more.posix || { linux: { setup: version } })[os] || {})) put(path.join(top, TOP[id]), `${id} ${os} ${s}`);
        const p = await run(python, ['-I', '-B', path.join(repo, 'packaging/parts.py'), top, os, arch, version, dist, prev], own); if (p.code !== 0) return p;
    }
    if (more.packed) more.packed(dist);
    const engine = read(path.join(repo, 'schema/components.json')).components.filter((r) => r.install === 'with-release').map((r) => [r.id, [`core/modules/${r.id}/${r.id}.dll`, `core/modules/${r.id}/shaders/a.dxil`]]);
    const f = { ...Object.fromEntries(engine), engine: engine.flatMap(([, x]) => x), filter: ['PushMpcFilter.ax', 'PushMpcExit.dll'], core: ['core/pushcore.dll', 'shaders/a.dxil'], app: ['PushMpcUpdater.exe'], vsplugin: ['pushmpc_vs.dll'], 'a shader': ['core/modules/core-dml/shaders/a.dxil'] };
    for (const [id, s] of Object.entries(built)) for (const x of f[id]) put(path.join(bin, x), `${id} ${s}`);
    const s1 = await must(run(process.execPath, [path.join(repo, 'scripts/ci/shared/release-plan.js'), 'settle', prev, path.join(bin, 'core/modules'), path.join(rel, 'parts.json')], own), 'settle');
    if (more.settled) ok(`${name}: why each part is new or stays`, more.settled.test(s1.text), s1.text);
    const v = ['-ReleaseVersion', version, '-StageDir', path.join(dir, 'stage')], e = { ...own, ...signing, PUSHMPC_LAST_RELEASE: prev, PUSHMPC_PARTS: path.join(rel, 'parts.json') };
    const s = await ps('scripts/pushmpc-install.ps1', ['stage', ...v, '-FilterBin', bin, '-CoreDll', path.join(bin, 'core/pushcore.dll'), '-ShaderDir', path.join(bin, 'shaders'), '-UpdaterExe', path.join(bin, f.app[0]), '-VsPluginDll', path.join(bin, f.vsplugin[0])], e);
    if (s.code) return s;
    if (more.afterStage) more.afterStage(prev);
    const p = await ps('scripts/pushmpc-install.ps1', ['package', ...v, '-ReleaseDir', rel, '-Downloads', dist, '-NoSetup'], e);
    fs.cpSync(dist, rel, { recursive: true });   // as the job publish does
    return { ...p, rel, list: () => read(path.join(rel, LIST)) };
}
const signed = (rel) => {
    const x = fs.readFileSync(key, 'utf8'), b = (t) => Buffer.from(x.match(new RegExp(`<${t}>([^<]+)`))[1], 'base64').toString('base64url');
    return crypto.verify('sha256', fs.readFileSync(path.join(rel, LIST)), crypto.createPublicKey({ key: { kty: 'RSA', n: b('Modulus'), e: b('Exponent') }, format: 'jwk' }), Buffer.from(fs.readFileSync(path.join(rel, SIG), 'utf8'), 'base64'));
};

const jobs = new Set([...fs.readFileSync(path.join(repo, '.github/workflows/release.yml'), 'utf8').matchAll(/^  ([a-z0-9-]+):$/gm)].map((m) => m[1])), named = [...new Set(Object.values(read(path.join(__dirname, '../schema/ci.json')).parts).flat().flatMap((r) => Object.values(r.jobs || {}).flat()))];
// a release without a page of its own goes out with the downloads and the updates of the newest page, by its own files' names; one with a page with that page
const downloads = (t) => [...new Set([...t.matchAll(/\*\*([\w.<>-]+\.(?:exe|tar\.gz|iinaplgz))\*\*/g)].map((m) => m[1]))].sort().join(', ');
const sh = [path.join(spawnSync('git', ['--exec-path'], { encoding: 'utf8', windowsHide: true }).stdout.trim(), '../../../usr/bin/sh.exe')].find((x) => fs.existsSync(x)) || 'sh', docs = path.join(__dirname, '../docs');
const pages = fs.readdirSync(docs).filter((f) => /^release-notes-.*\.md$/.test(f)).sort(), newest = pages[pages.length - 1].slice(14, -3), spoken = async (v) => run(sh, [path.join(__dirname, '../scripts/ci/shared/release-notes.sh'), docs, v]), whole = await spoken(newest), next = await spoken('99.1.0-beta.2');
ok('a release with a page of its own goes out with it', whole.code === 0 && whole.text.trim() === fs.readFileSync(path.join(docs, pages[pages.length - 1]), 'utf8').replace(/\s+/g, ' ').trim());
ok('one without takes the downloads and the updates of the newest page', next.code === 0 && downloads(next.text).split(', ').length > 3 && downloads(next.text) === downloads(whole.text).replaceAll(newest, '99.1.0') && /\*\*Updates\.\*\*/.test(next.text) && !/## Known limits/.test(next.text) && !next.text.includes(newest), next.text.slice(0, 400));
// a job without a machine is cancelled, not failed: publish knows every job and goes on with none of them cancelled (the trial of 28 December went on without the Mac's app)
const publish = fs.readFileSync(path.join(repo, '.github/workflows/release.yml'), 'utf8').match(/^  publish:\n[\s\S]*?^    needs: \[(.*)\]\n    if: (.*)$/m), unknown = [...jobs].filter((j) => !['push', 'publish'].includes(j) && !publish[1].split(', ').includes(j));
ok('a release goes out only when no job was cancelled', !unknown.length && publish[2].includes("!contains(needs.*.result, 'cancelled')"), unknown.join() || publish[2]);
// what the jobs before it finished is taken piece by piece, never by a whole job's result: one machine of three that did not come cost the app of all three systems (the trial of 31 December)
// So what is there must have come through: it is uploaded at the end of its job, after every test and never after a failed one. Where a called workflow tests in jobs of their
// own (release.yml: tests: true), the job's result is asked for after all: those, and no others
const FLOW = '.github/workflows/', ACT = '.github/actions/pushmpc-package/action.yml', told = (f) => fs.readFileSync(path.join(repo, f), 'utf8');
const stepsOf = (t) => { const pad = (t.match(/^( +)steps:\n(?: *\n)*( +)- /m) || [])[2]; return pad ? t.slice(t.search(/^ +steps:$/m)).split(new RegExp(`^${pad}- `, 'm')).slice(1) : []; };
const jobsOf = (t) => t.slice(t.search(/^jobs:$/m)).split(/^(?=  [\w-]+: *$)/m).slice(1), globOf = (s) => new RegExp(`^${s.split('*').map((x) => x.replace(/[.]/g, '\\.')).join('.*')}$`);
const namesIn = (step) => { const n = (step.match(/(?:name|pattern): ("[^"]*"|'[^']*'|(?:\$\{\{.*?\}\}|[^,\n}])+)/g) || []).map((x) => x.replace(/^\w+: /, '').trim()).pop() || '', e = [...n.matchAll(/(?:&&|\|\|) '([^']+)'/g)].map((m) => m[1]);
    return e.length ? e : [n.replace(/^["']|["']$/g, '').replace(/\$\{\{.*?\}\}/g, '*')]; };
const meet = (a, b) => globOf(a).test(b.replace(/\*/g, 'x')) || globOf(b).test(a.replace(/\*/g, 'x'));
function through(from = told) {
    const read = (f) => from(f).replace(/(^| )#.*$/gm, ''), bad = [], release = read(`${FLOW}release.yml`), calls = jobsOf(release).map((j) => ({ file: (j.match(/uses: \.\/(\S+\.yml)/) || [])[1], tests: /tests: true/.test(j), part: (j.match(/part: (\w+)/) || [])[1] })).filter((c) => c.file);
    const takes = [release, read(ACT)].flatMap((t) => (t === release ? jobsOf(t).flatMap(stepsOf) : stepsOf(t))).filter((s) => s.startsWith('uses: actions/download-artifact')).flatMap((s) => namesIn(s).map((name) => ({ name, asks: /if: .*(?:\.result|inputs\.vlc)/.test(s), hit: false })));
    for (const f of new Set([`${FLOW}release.yml`, ACT, ...calls.map((c) => c.file)])) for (const j of f === ACT ? [read(f)] : jobsOf(read(f))) for (const [i, s] of stepsOf(j).entries()) {
        const mine = s.startsWith('uses: actions/upload-artifact') ? takes.filter((t) => namesIn(s).some((n) => meet(t.name, n))) : [];
        if (!mine.length) continue;
        const at = `${path.basename(f)} ${namesIn(s).join()}`, own = calls.some((c) => c.file === f && c.tests && !j.includes(`inputs.part != '${c.part}'`));   // a call that runs this job, with the tests on
        if (/^ +if: .*(?:always|cancelled|failure)\(/m.test(s)) bad.push(`${at}: uploaded after a failure too`);
        if (stepsOf(j).slice(i + 1).some((x) => /^(?: *)run: |^run: /m.test(x))) bad.push(`${at}: uploaded before the end of its job`);
        for (const t of mine) { t.hit = true; if (t.asks !== own) bad.push(`${at}: ${own ? 'its tests are jobs of their own, and nobody asks for their result' : 'left out when the job beside it fails'}`); }
    }
    return [...new Set([...bad, ...takes.filter((t) => !t.hit).map((t) => `${t.name}: no job uploads it`)])];
}
const flaw = (f, a, b) => through((x) => { const t = told(x); if (x.endsWith(f) && !t.includes(a)) throw new Error(`${f} has no ${a}`); return x.endsWith(f) ? t.replace(a, b) : t; }).join('; '), up = 'uses: actions/upload-artifact@v4\n';
ok('what a release takes came through its own tests, and is taken whatever became of the job beside it', !through().length, through().join('; '));
for (const [name, f, a, b, want] of [['uploaded whatever happened', 'mpv.yml', `${up}        with:\n          name: mpvnative-hook-`, `${up}        if: always()\n        with:\n          name: mpvnative-hook-`, /^mpv\.yml mpvnative-hook-\*: uploaded after a failure too$/],
    ['uploaded before a test', 'vlc-plugin.yml', '      - name: Module cases and the macosx display', `      - ${up}        with: { name: plugin-macos, path: x }\n      - name: Module cases and the macosx display`, /^vlc-plugin\.yml plugin-macos: uploaded before the end of its job$/],
    ['taken though its test job failed', 'action.yml', "      if: inputs.vlc == 'true'\n      with: { pattern: plugin-win64", "      if: inputs.others == 'true'\n      with: { pattern: plugin-win64", /^vlc-plugin\.yml plugin-win64: its tests are jobs of their own/],
    ['left out for the job beside it', 'release.yml', 'with: { pattern: app-macos', "if: needs.app.result == 'success'\n        with: { pattern: app-macos", /^release\.yml app-\*: left out when/]]) ok(`... a build ${name} is named`, want.test(flaw(f, a, b)), flaw(f, a, b));
// our updater is a program with windows: PowerShell goes on while one that it calls by & still runs, and the exit code read then is another's (pins.yml and vendor.yml until 1 January)
const unwaited = (from = told) => fs.readdirSync(path.join(repo, FLOW)).filter((f) => f.endsWith('.yml')).map((f) => FLOW + f).concat(ACT).filter((f) => /&\s*(?:\$env:UPD\b|["']?[^\s"'|;]*PushMpcUpdater\.exe)/.test(from(f).replace(/(^| )#.*$/gm, '')));
ok('every step that runs the updater waits for its end', !unwaited().length, unwaited().join());
ok('... one that does not is named', unwaited((f) => (f.endsWith('vendor.yml') ? told(f).replace('Start-Process $env:UPD -ArgumentList', '& $env:UPD') : told(f))).join() === `${FLOW}vendor.yml`, 'vendor.yml');
ok('every job a part names is in release.yml', named.length > 4 && named.every((j) => jobs.has(j)), named.filter((j) => !jobs.has(j)).join());
// scripts/release-components.txt has a row for every part of every system (ci.json parts, those components.json knows), and for no other; and for every zip Kodi's packer makes
const own = require('../schema/parts.js').load(), asks = fs.readFileSync(path.join(__dirname, '../scripts/release-components.txt'), 'utf8').split(/\r?\n/).map((l) => l.replace(/#.*/, '').trim().split(/\s+/)).filter((w) => w.length > 2);
const shipped = Object.values(own.parts).filter((r) => r.says.length).map((r) => `${r.id} ${r.os === 'macos' ? r.os : `${r.os || 'windows'}-${r.arch || 'x64'}`}`), systems = [...new Set(shipped.map((k) => k.split(' ')[1]))];
const has = new Set(asks.filter((w) => !['file', 'download'].includes(w[1])).flatMap((w) => systems.filter((s) => s === w[1] || s.startsWith(`${w[1]}-`)).map((s) => `${w[0]} ${s}`)));
ok('the list of what a release holds names every part of every system', shipped.length > 30 && shipped.every((k) => has.has(k)), shipped.filter((k) => !has.has(k)).join()); ok('... and no other', [...has].every((k) => shipped.includes(k)), [...has].filter((k) => !shipped.includes(k)).join());
ok('... and a download of every system', systems.filter((s) => s !== 'windows-arm64').every((s) => asks.some((w) => w[0] === s && w[1] === 'download')), systems.join());
const zips = [...fs.readFileSync(path.join(__dirname, '../routes/kodi/ci/make-zips.sh'), 'utf8').matchAll(/\) echo ([\w-]+) ;;/g)].map((m) => m[1]), asked = asks.find((w) => w[0] === 'kodi-addon' && w[1] === 'file')[2];
ok("... and every zip of Kodi's packer", zips.length > 6 && zips.every((z) => new RegExp(`[(|]${z}[|)]`).test(asked)), asked);
// the packer of the Linux downloads, whole, with empty files for the programs that other jobs make: every part is packed, and each file it takes out of this repository stands in that part's map
// (schema/ci.json). A job that packs only some parts does not see the others' (the trial of 31 December). Unpacked without its links: the files they lead to are in it, and not every Windows can make them
const root = path.resolve(__dirname, '..'), maps = require('../schema/parts.js'), given = (f, s = '') => { put(at('linux', f), s); return at('linux', f).replace(/\\/g, '/'); }, folderOf = (l) => path.posix.dirname(l.map((f) => given(f))[0]);
given('bin/python3', `#!/bin/sh\nPATH=\${PATH#*:}; case $1 in *make-shaders.py) mkdir -p "$2" ;; *) exec ${python} "$@" ;; esac\n`);   // the shaders come from weights it would fetch
for (const f of fs.readFileSync(path.join(root, '.github/workflows/kodi-addon.yml'), 'utf8').match(/^ *cp (routes\/kodi\/install\/install\.sh .*) pkg\/$/m)[1].split(' ')) given(`kodi/${path.basename(f)}`, fs.readFileSync(path.join(root, f), 'utf8'));
const packer = await run(sh, ['-c', 'cd "$1/bin" && PATH=$(pwd):/usr/bin:/mingw64/bin:$PATH && cd "$2" && sh packaging/linux/make-tarball.sh "$1/pushmpc_vs.so" "$1/out" x86_64 1.0 "$1/selftest" && cd "$1/out" && mkdir tb && tar -tvzf pushmpc-linux-x86_64-1.0.tar.gz | sed -n "s/^l.* \\([^ ]*\\) -> .*/\\1/p" > links && tar -xzf pushmpc-linux-x86_64-1.0.tar.gz -X links -C tb',
    'sh', folderOf(['selftest', 'pushmpc_vs.so']), root.replace(/\\/g, '/')], { CXX: given('bin/cxx', '#!/bin/sh\nwhile [ "$1" != -o ]; do shift; done; : > "$2"\n'), PUSHMPC_VLC_PLUGIN: given('vlc/libpushmpc_plugin.so'), PUSHMPC_VLC_SELFTEST_CLIP: given('clip.mkv'),
    PUSHMPC_PMML_GRAPHS: folderOf(['graphs/addt.onnx', 'graphs/anime-sr/a.onnx']), PUSHMPC_MPVNATIVE_DIR: folderOf(['hook/pushmpc_hook.so', 'hook/libpushmpc_engine.so', 'hook/libpushmpc-avfilter-8.1.so']), PUSHMPC_PLEX_DIR: folderOf(['plex/pushmpc_preload.so', 'plex/pushmpc-plex-selftest']),
    PUSHMPC_KODI_DIR: at('linux/kodi').replace(/\\/g, '/'), PUSHMPC_CAPTURE_BIN: given('pushmpc-capture'), PUSHMPC_CONTENT_HELPER: given('pushmpc-content'), PUSHMPC_PMML_CLI: given('pmml_cli'), PUSHMPC_APP_DIR: folderOf(['app/pushmp.desktop']) });
const looked = packer.code === 0 ? maps.check({ packed: at('linux/out/tb') }, maps.treeOf(), own) : { bad: [packer.text.slice(-600)], said: [] }, unnamed = looked.bad.filter((b) => !/was not built with/.test(b));   // an empty plug-in says nothing of itself
const packedNow = looked.said.map((s) => (s.match(/^(\S+)-linux-x64: \d+ files of the repository/) || [])[1]).filter(Boolean), due = shipped.filter((k) => k.endsWith(' linux-x64')).map((k) => k.split(' ')[0]).filter((k) => !packedNow.includes(k));
ok('the Linux packer packs every part of a Linux download', !due.length, due.join()); ok("... and no file of this repository that its part's map does not name", packer.code === 0 && !unnamed.length, unnamed.join('; '));
// What a user's Setup fetches from other makers is fetched by GitHub's check of the pins too (pins.yml, verify): every part of the catalogue with a source outside, for every system and processor it is for,
// in the turn of a job that the engine gets for them; and every program in the Linux download that loads something itself. (From 16 December to 1 January it asked for two of the component engine's parts alone, and did not wait for the answer.)
// Those jobs may not write, and put nothing of another maker in a cache or an artifact: the one they hand on is our updater
const outside = require('../schema/gen.js').loadComponents(), pinned = read(path.join(root, 'scripts/pins.json')), PINS = `${FLOW}pins.yml`, FETCH = 'scripts/ci/pins/linux_mac.py';
const loads = new Map(fs.readdirSync(at('linux/out/tb'), { recursive: true }).map(String).filter((f) => /\.(?:py|sh)$/.test(f)).map((f) => [path.basename(f), fs.readFileSync(at('linux/out/tb', f), 'utf8').replace(/^ *#.*$/gm, '')]).filter(([, t]) => /\burllib\.request\b|\bcurl -/.test(t)));
function unproved(c = outside, from = (f) => fs.readFileSync(path.join(root, f), 'utf8')) {
    const check = jobsOf(from(PINS).replace(/(^| )#.*$/gm, '')).filter((j) => !/inputs\.jobs == '(?!verify)|needs: (?:upstream|resolve)/.test(j)), text = check.join(''), bad = [];
    const turns = check.flatMap((j) => [...j.matchAll(/parts\.js install .*--os (\S+) --arch (\$\{\{.*?\}\}|\S+)/g)].flatMap(([, os, arch]) => (arch.includes('matrix.arch') ? [...j.matchAll(/\barch: (\w+)(.*)/g)].map((m) => [m[1], m[2].includes('--own')]) : [[arch, false]]).flatMap(([a, its]) => os.split(',').map((o) => [o, a, its]))));
    const keyOf = (id, a) => (pinned[`${id}@${a}`] ? `${id}@${a}` : id);   // files of a processor's own, or the same for all
    for (const r of c.components) if (r.source !== 'release' && !r.source.script && !r.source.by) {   // script: below; by: whoever brings it in our place
        const on = r.applies || {};
        for (const o of on.os || ['windows']) for (const a of on.arch || c.catalogue.arch) if (!turns.some(([to, ta, its]) => to === o && (!its || keyOf(r.id, ta).endsWith(`@${ta}`)) && (on.arch || c.catalogue.arch).includes(ta) && keyOf(r.id, ta) === keyOf(r.id, a))) bad.push(`${r.id} (${o}, ${a})`);
    }
    if (!/parts\.js addresses /.test(text)) bad.push("the files' other addresses");
    for (const [f] of loads) if (!text.includes(path.basename(FETCH)) || !from(FETCH).replace(/^"""[^]*?"""$/m, '').includes(f)) bad.push(f);
    for (const [f, t] of loads) if (/^ *--force\)/m.test(t) && !from(FETCH).split('\n').some((l) => l.includes(f) && l.includes('"--force"'))) bad.push(`${f} without --force`);   // it loads nothing where its card's driver is not, as on GitHub's machines
    if (/actions\/cache|permissions:/.test(text) || check.flatMap(stepsOf).some((s) => s.startsWith('uses: actions/upload-artifact') && !s.includes('path: \'${{ runner.temp }}/updater-build/bin/PushMpcUpdater.exe\''))) bad.push('a right, a cache or an artifact of theirs');
    return bad.join('; ');
}
ok('every file of another maker that Setup fetches is verified by a job', loads.size >= 3 && !unproved(), unproved() || [...loads.keys()].join());
const less = (f, a, b) => unproved(outside, (x) => { const t = fs.readFileSync(path.join(root, x), 'utf8'); if (x === f && !t.includes(a)) throw new Error(`${f} has no ${a}`); return x === f ? t.replace(a, b) : t; }), plus = (row) => unproved({ ...outside, components: [...outside.components, row] });
for (const [name, got, want] of [['that no processor is asked for whole', less(PINS, 'os: windows-2025 }', 'os: windows-2025, more: --own yes }'), /^runtime \(windows, x64\); runtime \(windows, arm64\); directml \(windows, x64\); /], ['of a processor without a machine', less(PINS, '- { arch: arm64,', '- { arch: x64,'), /nvidia-vfx \(windows, arm64\)/], ['of a system nobody asks for', less(PINS, '--os linux,macos', '--os linux'), /^content-model \(macos, x64\); content-model \(macos, arm64\)$/],
    ['new in the catalogue, for a system without a turn', plus({ id: 'new', source: { pin: 'x', part: 'files' }, applies: { os: ['android'] } }), /^new \(android, x64\); new \(android, arm64\)$/], ['with no second address asked', less(PINS, 'parts.js addresses', 'parts.js'), /^the files' other addresses$/],
    ['a program loads by itself', less(FETCH, 'pmml/scripts/pmml-models.py")', 'x")'), /^pmml-models\.py$/], ['a program leaves out without a card', less(FETCH, '"--force", ', ''), /^nvidia-vfx-fetch\.sh without --force$/], ['kept in a cache', less(PINS, 'uses: ./.github/actions/pushmpc-updater', 'uses: actions/cache@v4'), /^a right, a cache or an artifact of theirs$/]]) ok(`... one ${name} is named`, want.test(got), got);
// the notices that every download carries hold the licence texts that lie beside the code they are for
const flat = (f) => fs.readFileSync(path.join(__dirname, '..', f), 'utf8').replace(/^\/\/ ?/gm, '').replace(/\s+/g, ' ').trim(), notices = flat('THIRD-PARTY-NOTICES.txt'), theirs = spawnSync('git', ['-C', path.join(__dirname, '..'), 'ls-files', '*third_party/*LICENSE*'], { encoding: 'utf8', windowsHide: true }).stdout.trim().split('\n').filter((f) => !/pushfps-portable/.test(f));   // that one's is LICENSE
ok('the notices hold every licence text of third_party', theirs.length >= 3 && theirs.every((f) => notices.includes(flat(f))) && ['ncnn', 'Veyra-NRVideo'].every((n) => notices.includes(n)), theirs.filter((f) => !notices.includes(flat(f))).join());
// ... and those of what a build fetches by its pin and links, each whole, of the version that is pinned (licenceText: the SHA-256 of that archive's own text, its blanks as one). Every pin of the two files the
// builds fetch from has its text, or says why it needs none (noLicenceText); of the runtimes that a PC fetches for itself the one that is linked. Intel's VPL dispatcher in the core: core\\licenses
const pinsOf = (f) => Object.entries(JSON.parse(fs.readFileSync(path.join(__dirname, '..', f), 'utf8'))).filter(([, p]) => p && typeof p === 'object' && !Array.isArray(p));
const shelves = fs.readFileSync(path.join(__dirname, '..', 'THIRD-PARTY-NOTICES.txt'), 'utf8').split(/^={100}$/m), linked = [...['engines/gpu/gpu-pins.json', 'scripts/app-webview-pin.json'].flatMap(pinsOf), ...pinsOf('scripts/ml-runtime-pin.json').filter(([, p]) => /\blinked\b/.test(p.what || '')),
    ...[...fs.readFileSync(path.join(__dirname, '..', 'routes/kodi/ci/build-ffmpeg.sh'), 'utf8').matchAll(/^sum=\w+ +# of (\S+);.* (\w{64})$/gm)].map(([, version, licenceText]) => ['FFmpeg', { version, licenceText }])];   // the add-on's, pinned in the script that builds it
const unkept = linked.filter(([, p]) => !p.noLicenceText && !shelves.some((s, i) => i && shelves[i - 1].includes(' ' + (p.tag || p.version)) && crypto.createHash('sha256').update(s.replace(/\s+/g, ' ').trim()).digest('hex') === p.licenceText)).map(([n]) => n);
ok('the notices hold the licence text of everything a build fetches by its pin and carries', ['ncnn', 'FFmpeg'].every((x) => linked.some(([n]) => n === x)) && !unkept.length, unkept.join());
// a test's switch is not in what people get: VLC's output for a Mac reads it only in a build that the HDR job makes for itself
const macOutput = fs.readFileSync(path.join(__dirname, '..', 'routes/vlc/display/vlc3/pushmpc-vlc-3.0.24-macosx.patch'), 'utf8').replace(/^\+#ifdef PM_HDR_ANY_SCREEN[^]*?^\+#endif$/gm, ''), turnsOn = spawnSync('git', ['-C', path.join(__dirname, '..'), 'grep', '-l', 'PM_HDR_ANY_SCREEN=ON', '--', 'scripts', '.github', 'routes/mpv', 'packaging', 'Formula'], { encoding: 'utf8', windowsHide: true }).stdout.trim();
ok('the switch that shows HDR on any screen is in a test build alone', !macOutput.includes('ANY_SCREEN') && turnsOn === 'scripts/ci/vlc-plugin/macos-hdr-output.sh', turnsOn);
// the recipes that build PushMPC from its source put the notices into the package themselves
const bare = ['Formula/pushmpc.rb', 'packaging/aur/PKGBUILD'].filter((f) => !/^ *(prefix\.)?install .*THIRD-PARTY-NOTICES\.txt/m.test(fs.readFileSync(path.join(__dirname, '..', f), 'utf8')));
ok('a package built from the source holds the notices', !bare.length, bare.join());
// which release a run is, and whether it goes out: said once (the job plan)
const ver = fs.readFileSync(path.join(repo, 'packaging/version.txt'), 'utf8').trim(), fill = (s) => s.replaceAll('{ver}', ver);
await Promise.all([[{ GITHUB_EVENT_NAME: 'push', GITHUB_REF: 'refs/tags/v{ver}' }, 'tag=v{ver} version={ver} prerelease=false publishes=true'], [{ GITHUB_EVENT_NAME: 'push', GITHUB_REF: 'refs/heads/v{ver}' }, 'tag= version={ver}-ci.7 prerelease=true publishes=false'],
    [{ RELEASE_TAG: 'v{ver}-beta.3', GITHUB_REF: 'refs/heads/main' }, 'tag=v{ver}-beta.3 version={ver}-beta.3 prerelease=true publishes=true'], [{ RELEASE_TAG: 'v{ver}', DRY_RUN: 'true' }, 'tag=v{ver} version={ver} prerelease=false publishes=false'],
    [{ GITHUB_EVENT_NAME: 'workflow_dispatch', GITHUB_REF: 'refs/tags/v{ver}' }, 'tag= version={ver}-ci.7 prerelease=true publishes=false'], [{ RELEASE_TAG: 'v0.0.1' }, null], [{ RELEASE_TAG: 'v{ver};x' }, null]].map(async ([e, want]) => {
    const said = await run(process.execPath, [path.join(repo, 'scripts/ci/shared/release-plan.js'), 'which'], { GITHUB_RUN_NUMBER: '7', GITHUB_EVENT_NAME: '', GITHUB_REF: '', RELEASE_TAG: '', DRY_RUN: '', ...Object.fromEntries(Object.entries(e).map(([k, v]) => [k, fill(v)])) });
    ok(`which release: ${JSON.stringify(e)}`, want ? said.code === 0 && said.text.trim() === fill(want) : said.code !== 0, said.text.slice(0, 300));
}));
// Homebrew's, the AUR's, Scoop's and winget's files: a release of packaging/version.txt changes nothing in them but the hashes, all of them, to its files' own
const pk = at('packages'), pf = at('packages-files'), texts = (d) => ['Formula', 'packaging/aur', 'packaging/scoop', 'packaging/winget'].flatMap((x) => fs.readdirSync(path.join(d, x), { recursive: true }).map((f) => path.join(d, x, String(f))).filter((f) => fs.statSync(f).isFile())).map((f) => fs.readFileSync(f, 'utf8'));
for (const x of ['Formula', 'packaging', 'schema/names.json']) fs.cpSync(path.join(__dirname, '..', x), path.join(pk, x), { recursive: true });
const HASH = /(\bsha256 "|"hash": "|InstallerSha256: |^sha256sums=\(')([0-9a-f]{64}|SKIP)/gim, plain = (t, tag) => t.replace(HASH, '$1HASH').replaceAll(`/download/${tag}/`, `/download/v${ver}/`), names5 = [`pushmpc-${ver}-src.tar.gz`, `pmml-graphs-${ver}.tar.gz`, `pushmpc-plex-mac-${ver}.tar.gz`, `PushMPC-${ver}.zip`, 'PushMPC-Setup.exe'], before = texts(pk);
for (const [tag, what] of [[`v${ver}`, 'a'], [`v${ver}-beta.3`, 'b'], [`v${ver}`, 'c']]) {   // one after the other: as main stands after a release, too
    const sums = names5.map((f) => { put(path.join(pf, f), f + what); return sha(path.join(pf, f)); }), up = await run(python, ['-I', '-B', path.join(__dirname, '../scripts/update-packages.py'), 'release', pk, '--tag', tag, '--files', pf]), behind = texts(pk);
    const odd = before.flatMap((t, i) => { const a = plain(t, tag).split('\n'), b = plain(behind[i], tag).split('\n'); return a.map((l, k) => (l === b[k] ? '' : `${l} -> ${b[k]}`)).concat(a.length === b.length ? [] : ['another length']).filter(Boolean); }), found = behind.flatMap((t) => [...t.matchAll(HASH)].map((m) => m[2].toLowerCase()));
    ok(`other package managers' files say packaging/version.txt's version, and ${tag} fills in the hashes of its files`, up.code === 0 && !odd.length && sums.every((h) => found.includes(h)), `${up.code ? up.text.slice(0, 300) : ''} ${odd.slice(0, 4).join(' | ')}`);
}
// a tag that is there already stands on the built commit, or nothing goes out; no answer is a no
const head = (await git('rev-parse', 'HEAD')).text.trim();
await git('tag', 'v7.0.0'); await git('tag', '-a', 'v7.0.1', '-m', 'with a message'); await git('tag', 'v7.0.2', 'HEAD^{tree}');
for (const [what, tag, from, good] of [['is new', 'v7.0.9', repo, true], ['stands there', 'v7.0.0', repo, true], ['with a message stands there', 'v7.0.1', repo, true], ['stands elsewhere', 'v7.0.2', repo, false], ['nobody answers about', 'v7.0.0', at('nobody'), false]]) {
    const r = await run(sh, [path.join(repo, 'scripts/ci/shared/release-tag.sh'), tag, head, from]); ok(`a tag that ${what}`, (r.code === 0) === good && (good || /::error title=Release tag::/.test(r.text)), `${r.code} ${r.text}`);
}
// the scripts that are also started by themselves, below PowerShell 7; and paths from PowerShell's folder, which is not the process's
const here = at('here'), quoted = (s) => `'${s}'`, shell = (s) => run('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', `$ErrorActionPreference = 'Stop'; ${s}`]);
fs.mkdirSync(path.join(here, 'from'), { recursive: true }); fs.writeFileSync(path.join(here, 'from/a.txt'), 'a'); await must(shell(`Add-Type -AssemblyName System.IO.Compression.FileSystem; [IO.Compression.ZipFile]::CreateFromDirectory(${quoted(path.join(here, 'from'))}, ${quoted(path.join(here, 'a.zip'))})`), 'a .zip');
ok('below PowerShell 7 there is no Get-FileHash without us', (await shell(`Get-FileHash ${quoted(path.join(here, 'a.zip'))}`)).code !== 0);
await Promise.all([['scripts/pushmpc-capture.ps1', `status -InstallDir ${quoted(here)}`], ['scripts/pushmpc-libmpv.ps1', `status -InstallDir ${quoted(here)} -Root ${quoted(here)}`], ['scripts/pushmpc-plex.ps1', `status -InstallDir ${quoted(here)} -PlexRoot ${quoted(here)}`],
    ['routes/mpv/install/pushmpc-plex-native.ps1', `status -PlexDir ${quoted(here)}`], ['routes/vlc/install/pushmpc-vlc.ps1', '-TestVersion 3.0.24'], ['integrations/mpv/mpv-integration.ps1', '']].map(async ([file, args]) => {
    const r = await shell(`& ${quoted(path.join(repo, file))} ${args} | Out-Null; 'hash ' + (Get-FileHash ${quoted(path.join(here, 'a.zip'))}).Hash`); ok(`${path.basename(file)} started below PowerShell 7 has Get-FileHash`, r.text.includes(`hash ${sha(path.join(here, 'a.zip')).toUpperCase()}`), r.text.slice(-400));
}));
const near = await shell(`Set-Location ${quoted(here)}; . ${quoted(path.join(repo, 'scripts/pm_fetch.ps1'))}; Expand-Zip 'a.zip' '.\\to'; 'hash ' + (Get-Sha256 'a.zip')`); ok("a relative path counts from PowerShell's folder", fs.existsSync(path.join(here, 'to/a.txt')) && near.text.includes(`hash ${sha(path.join(here, 'a.zip')).toUpperCase()}`), near.text.slice(-400));
fs.mkdirSync(at('nothing'));
const one = await must(release('one', '1.0.0', at('nothing'), { filter: 'a', core: 'a', engine: 'a', app: 'a', vsplugin: 'a' },
    { posix: { linux: { setup: 1, vlc: 1, app: 1 }, macos: { setup: 1, 'kodi-addon': 1, app: 1 } }, want: /core-windows-x64=true.*filter-windows-x64=true.* skip= .*every part is built/ }), 'run 1');
const ours = (l) => l.components.filter((e) => /\.(zip|tar\.gz)$/.test(e.url) && !/:/.test(e.url)), list1 = one.list(), called = (e) => [e.name, ...(e.os.includes('windows') ? [] : [...e.os, ...(e.arch || [])])].join('-');
ok('run 1: the list is signed', signed(one.rel)); ok('run 1: every part says what it was made from', ours(list1).length >= 17 && ours(list1).every((e) => e.inputs), JSON.stringify(list1).slice(0, 600));
ok('run 1: Linux and Mac parts are in it', ours(list1).map(called).filter((k) => /linux|macos/.test(k)).sort().join(' ') === 'app-linux-x64 app-macos kodi-addon-macos setup-linux-x64 setup-macos vlc-linux-x64', ours(list1).map(called).join(' '));
ok('run 1: the list is one the contract takes', require('../schema/gen.js').checkRelease(list1) === '', require('../schema/gen.js').checkRelease(list1));
// what whole.py says of it: files are missing (these parts are a few bytes), but every package is the one its entry names, in Setup's zip too
const judged = await run(python, ['-I', '-B', path.join(repo, 'packaging/whole.py'), one.rel, '--signed']); ok('run 1: whole.py reads what the packers write', judged.code === 1 && /no PushMPC-Setup\.exe/.test(judged.text) && /whole\.py: the release: \d+ parts/.test(judged.text) && !/is not the package|another one|it is not there|not the release key/.test(judged.text), judged.text.slice(-1500));
ok('run 1: an archive of a part is no download of its own', !(list1.downloads || []).length, JSON.stringify(list1.downloads));

put(path.join(repo, 'made/filter-windows-x64.txt'), '2'); await git('commit', '-q', '-am', 'the filter changed');
const was = new Map(ours(list1).map((e) => [called(e), e]));
// id = the new parts; again = those made again from other inputs with the same files: the old entry but for its inputs
function onlyNew(run, now, before, id, version, again = []) {
    const old = new Map(ours(before.list()).map((e) => [called(e), e])), list = ours(now.list());
    ok(`${run}: the list is signed`, signed(now.rel)); ok(`${run}: the list holds every part`, list.map(called).join() === [...old.keys()].join(), list.map(called).join());
    for (const e of list) {
        const k = called(e), same = sha(path.join(now.rel, e.url)) === sha(path.join(before.rel, old.get(k).url));
        if ([].concat(id).includes(k)) ok(`${run}: ${k} is new`, e.version === version && !same && e.inputs !== old.get(k).inputs && e.sha256.toLowerCase() === sha(path.join(now.rel, e.url)), JSON.stringify(e));
        else ok(`${run}: ${k} is the old package, byte for byte, with its old entry`, same && JSON.stringify({ ...e, inputs: '' }) === JSON.stringify({ ...old.get(k), inputs: '' }) && (e.inputs !== old.get(k).inputs) === again.includes(k), JSON.stringify(e));
    }
}

// what stops a release: a copied package or list that is not the signed one, wherever it changed, and a part that is neither built nor copied
const stop = async (name, told, want) => { const r = await told; ok(name, r.code !== 0 && want.test(r.text), `${r.code}: ${r.text.slice(-500)}`); };
const url = was.get('core').url, other = (dir, f) => { fs.cpSync(one.rel, dir, { recursive: true }); fs.appendFileSync(path.join(dir, f), ' '); return dir; };
const want = /filter-windows-x64=true/;
const [two] = await Promise.all([
    must(release('two', '1.0.1', one.rel, { filter: 'b' }, { want: /core-windows-x64=false.*filter-windows-x64=true.*lists=false.* engine= tools=/ }), 'run 2'),
    stop('a package changed in the last release', release('p1', '1.0.2', other(at('p1-rel'), url), { filter: 'b' }), /is not the package the last signed list names/),
    stop('a list changed in the last release', release('p2', '1.0.2', other(at('p2-rel'), LIST), { filter: 'b' }), /list is not signed with the release key/),
    stop('a package changed before the stage', release('p3', '1.0.2', one.rel, { filter: 'b' }, { want, between: (d) => fs.appendFileSync(path.join(d, url), ' ') }), /is not the package the last signed list names/),
    stop('a package changed before the packing', release('p4', '1.0.2', one.rel, { filter: 'b' }, { want, afterStage: (d) => fs.appendFileSync(path.join(d, url), ' ') }), /is not the package the last signed list names/),
    stop('a part neither built nor copied', release('p5', '1.0.2', one.rel, { filter: 'b' }, { want, afterStage: () => fs.rmSync(at('p5/stage/vsplugin'), { recursive: true }) }), /vsplugin: the last release has it, this one neither built nor copied it/)]);
onlyNew('run 2', two, one, 'filter', '1.0.1');

// one part of the engine: the core's job builds that one alone (its other files are not even there), everything else is copied
put(path.join(repo, 'made/core-amd-windows-x64.txt'), '2'); await git('commit', '-q', '-am', 'a part of the engine changed');
const [three] = await Promise.all([
    must(release('three', '1.0.2', two.rel, { 'core-amd': 'b' }, { want: /core-windows-x64=false.*core-amd-windows-x64=true.*filter-windows-x64=false.* engine=\["core-amd"\] tools=/ }), 'run 3'),
    stop('a changed part of the engine that nobody built', release('p6', '1.0.2', two.rel, {}, { want: /./ }), /core-amd: the last release has it, this one neither built nor copied it/)]);
onlyNew('run 3', three, two, 'core-amd', '1.0.2');

// one id in three systems: the app for Linux, then the one for macOS; what the other jobs made again is not taken
put(path.join(repo, 'made/app-linux-x64.txt'), '2'); await git('commit', '-q', '-am', 'the app for Linux changed');
const four = await must(release('four', '1.0.3', three.rel, {}, { posix: { linux: { setup: 4, app: 4 }, macos: { app: 4 } }, want: /app-windows-x64=false app-linux-x64=true app-macos=false.* vlc-linux-x64=false/ }), 'run 4');
onlyNew('run 4', four, three, 'app-linux-x64', '1.0.3');
ok('run 4: the download has the new app and the old setup', /app linux 4/.test(fs.readFileSync(at('four/linux/parts/app/pushmp'), 'utf8')) && /setup linux 1/.test(fs.readFileSync(at('four/linux/setup.sh'), 'utf8')) && /vlc linux 1/.test(fs.readFileSync(at('four/linux/parts/vlc/libpushmpc_plugin.so'), 'utf8')));
put(path.join(repo, 'made/app-macos.txt'), '2'); await git('commit', '-q', '-am', 'the app for macOS changed');
const mac = { posix: { macos: { app: 5 } }, want: /app-windows-x64=false app-linux-x64=false app-macos=true/ };
const tgz = was.get('vlc-linux-x64').url;
const [five] = await Promise.all([
    must(release('five', '1.0.4', four.rel, {}, mac), 'run 5'),
    stop('no list of the Mac parts', release('p7', '1.0.4', four.rel, {}, { ...mac, packed: (d) => fs.rmSync(path.join(d, 'parts-macos-any.json')) }), /-macos: the last release has it, this one neither built nor copied it/),
    stop('a changed Mac part that nobody built', release('p8', '1.0.4', four.rel, {}, { want: mac.want }), /app-macos: the last release has it, this one neither built nor copied it/),
    stop('a Linux package changed after its entry', release('p9', '1.0.4', four.rel, {}, { ...mac, packed: (d) => fs.appendFileSync(path.join(d, tgz), ' ') }), /vlc-linux-x64: .* is not the package its entry names/),
    stop('a Linux package changed in the last release\'s folder', release('p10', '1.0.4', four.rel, {}, { ...mac, between: (d) => fs.appendFileSync(path.join(d, tgz), ' ') }), /is not the package the last signed list names/)]);
onlyNew('run 5', five, four, 'app-macos', '1.0.4');

// a new engine: every part of it is built, and only one whose finished files differ is a new part
const engines = Object.keys(map.parts).filter((id) => /^core/.test(id)), others = (...ids) => engines.filter((id) => id !== 'core' && !ids.includes(id)), all = { want: /core-windows-x64=true core-pushflow-windows-x64=true core-nvidia-vfx-windows-x64=true core-dml-windows-x64=true core-amd-windows-x64=true core-amd-nr-windows-x64=true filter-windows-x64=false/ };
const engine = async (s) => { for (const id of engines) put(path.join(repo, `made/${id}-windows-x64.txt`), s); await git('commit', '-q', '-am', `engine ${s}`); };
await engine('6');
const [six] = await Promise.all([
    must(release('six', '1.0.5', five.rel, { engine: 'a', core: 'c', 'core-amd': 'c' }, { ...all, settled: /core-pushflow-windows-x64: its finished files are the last release's.* core-amd-windows-x64: new, core-amd\.dll, shaders\/a\.dxil / }), 'run 6'),
    stop('a package of a part that is built again, changed in the last release', release('p11', '1.0.6', other(at('p11-rel'), was.get('core-dml').url), { filter: 'b' }), /is not the package the last signed list names/)]);
onlyNew('run 6', six, five, ['core', 'core-amd'], '1.0.5', others('core-amd'));
const after = await run(process.execPath, [path.join(repo, 'scripts/ci/shared/release-plan.js'), at('after'), six.rel]);
const again = [...after.text.matchAll(/([\w-]+)=true/g)].map((m) => m[1].replace('-windows-x64', '')).filter((k) => ours(six.list()).map(called).includes(k));   // a part the made-up release never had is always built
ok('the run after a new engine: nothing it holds is built', after.code === 0 && /core-dml-windows-x64=false/.test(after.text) && !again.length, `${after.code} ${again.join(' ')}`);
// new too: a part with another shader, one that says something else about itself (its DLL is the old one), one whose old package is damaged after the plan
const rows = path.join(repo, 'schema/components.json'), said = fs.readFileSync(rows, 'utf8').replace(/("id": "core-nvidia-vfx".*?"requires": \["core")\]/, '$1, "runtime"]');
put(rows, said); await engine('7');
const seven = await must(release('seven', '1.0.6', six.rel, { engine: 'a', core: 'd', 'core-amd': 'c', 'a shader': 'b' }, { ...all, between: (d) => fs.appendFileSync(path.join(d, was.get('core-amd-nr').url), ' '),
    settled: /core-nvidia-vfx-windows-x64: new, what it says about itself .* core-dml-windows-x64: new, shaders\/a\.dxil .* core-amd-nr-windows-x64: new, it cannot be compared: .* is not the package/ }), 'run 7');
onlyNew('run 7', seven, six, ['core', 'core-nvidia-vfx', 'core-dml', 'core-amd-nr'], '1.0.6', ['core-pushflow', 'core-amd']);
console.log(`release_test: ${n} checks, ${fail} failed`);
process.exitCode = fail ? 1 : 0;
})().catch((e) => { console.log(`release_test: ${e.stack}`); process.exit(1); });
