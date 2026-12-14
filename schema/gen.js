#!/usr/bin/env node
// The ONE schema generator: every generated file from schema/*.json. Names (design v4 s2.8, schema/names.json): a C++ header,
// a C header (macros, for C sources and code that must not need the C++ library), a PowerShell include, a POSIX sh include,
// a CMake include (configure_file templates: .rc.in, addon.xml.in) and the app's pm_names.js; the players table
// (schema/players.json: pm_players.h, .ps1, .sh; contract: loadPlayers()); the component list (schema/components.json:
// pm_components.h; contract: loadComponents(), a release.json against it: checkRelease()); the settings table
// (schema/settings.json -> logic/settings/settings_table.h, ARC1 2.2 stage b; its core column -> core_wire_table.h,
// its routes and the app's layout, schema/layout.json -> the app's pm_settings.js) and the Auto policy data (schema/auto/ ->
// logic/auto/policy_builtin.h, embedded as exact bytes), the tables inside mpv's Lua scripts (settings.json scripts,
// schema/colour.json: marked blocks, the rest of those files is hand-written), the GPU family table (schema/gpu.json -> gpu_table.h, pm_gpu.ps1). `node schema/gen.js` writes what is stale; `--check` only
// compares (exit 1 when any output is stale or a table breaks its contract); stale() is the same check for tests.
// Outputs are LF, byte-exact, so the check is the same on every OS.
'use strict';
const fs = require('fs');
const path = require('path');

const root = path.resolve(__dirname, '..');
const OUT = {
    h: 'engine/include/pushmpc/pm_names.h',
    ps1: 'scripts/pm_names.ps1',
    sh: 'scripts/pm_names.sh',
    ch: 'engine/include/pushmpc/pm_names_c.h',
    cmake: 'cmake/pm_names.cmake',
    ph: 'engine/include/pushmpc/pm_players.h',   // players table (schema/players.json)
    pps1: 'scripts/pm_players.ps1',
    psh: 'scripts/pm_players.sh',
    comp: 'engine/include/pushmpc/pm_components.h',   // the component list (schema/components.json, round UPD-2)
    cat: 'logic/components/catalogue.h',   // the same file's whole catalogue + gpu.json's named facts (CM1)
    root: 'logic/install_root.h',   // names.json installRoot.files as C++ constants (pm_names.h reaches every component; this, only logic/'s readers)
    pins: 'scripts/pins.json',   // every row with a part: its pinned files, install-root relative (notes-dr-cm3 D8; read by logic/components Resolve)
    js: 'app/ui/pm_names.js',   // the companion app's pages (classic script: PmNames in the page, module.exports in node)
    jsSet: 'app/ui/pm_settings.js',   // the same for the settings table: the player routes, the page's texts per row and its tabs (PmSettings)
};

// the per-run overrides (env name after the prefix): DATA_DIR = the data root folder, REG_ROOT = the HKCU-relative registry
// root (default kRegRoot); a test run sets both, so it shares no state with other runs or the user's own
const OVERRIDES = ['DATA_DIR', 'REG_ROOT'];

function load(file) {
    const j = JSON.parse(fs.readFileSync(file || path.join(root, 'schema/names.json'), 'utf8'));
    const ids = new Set();
    for (const [g, list] of Object.entries(j.groups)) {
        for (const e of list) {
            if (!/^k[A-Za-z0-9]+$/.test(e.id)) throw new Error(`bad id ${e.id} in ${g}`);
            if (ids.has(e.id)) throw new Error(`duplicate id ${e.id}`);
            if (typeof e.value !== 'string' || !e.value) throw new Error(`empty value for ${e.id}`);
            ids.add(e.id);
        }
    }
    // the uninstall joins each with the install root: bare file names only
    for (const f of [j.installRoot.store, ...j.installRoot.files]) if (!/^[\w.-]+$/.test(f || '') || /^\.+$/.test(f)) throw new Error(`installRoot: ${f} is not a file name`);
    if (new Set(j.installRoot.files.map(rootId)).size !== j.installRoot.files.length) throw new Error('installRoot: two files share a constant name');
    for (const x of ['.json', '.lock']) if (!j.installRoot.files.includes(j.installRoot.store + x)) throw new Error(`installRoot: ${j.installRoot.store}${x} (the store) is not on files`);
    // the ship list: each a file in the repo (paths from scripts/), one leaf name each (the packages lay them out flat)
    const leaves = new Set(j.ship.files.map((f) => path.posix.basename(f)));
    if (leaves.size !== j.ship.files.length) throw new Error('ship: two files share a name');
    for (const f of j.ship.files) { const p = path.join(root, 'scripts', f); if (!fs.existsSync(p) || !fs.statSync(p).isFile()) throw new Error(`ship: ${f} is not in scripts/`); }
    for (const [id, src] of Object.entries(j.ship.built)) { if (!ids.has(id)) throw new Error(`ship.built: ${id} is not a name`); if (!fs.existsSync(path.join(root, src, 'CMakeLists.txt'))) throw new Error(`ship.built: ${src} has no CMakeLists.txt`); }
    for (const id of j.ship.root) if (!ids.has(id)) throw new Error(`ship.root: ${id} is not a name`);
    for (const n of j.env.names) if (!n.startsWith(j.env.prefix)) throw new Error(`env name ${n} lacks ${j.env.prefix}`);
    for (const o of OVERRIDES) if (!j.env.names.includes(j.env.prefix + o)) throw new Error(`override env ${j.env.prefix}${o} missing from env.names`);
    return j;
}

// an install-root file's constant name: k + its parts between "-" and "." capitalized (pending.json -> kPendingJson)
const rootId = (f) => 'k' + f.split(/[-.]/).map((p) => p.charAt(0).toUpperCase() + p.slice(1)).join('');

// per-target escaping: C/C++ literal, single-quoted PowerShell, single-quoted sh
const cEsc = (s) => s.replace(/\\/g, '\\\\').replace(/"/g, '\\"');
const psEsc = (s) => "'" + s.replace(/'/g, "''") + "'";
const shEsc = (s) => "'" + s.replace(/'/g, "'\\''") + "'";

// line 1 of every output names this one generator and the output's source
const head = (src, edit) => `GENERATED by schema/gen.js from ${src} - do not edit; edit ${edit} and regenerate.`;
const HEAD = head('schema/names.json', 'names.json');

function genH(j) {
    const L = [`// ${HEAD}`, '// The one names table (design v4 s2.8). Registry root seam: pm_root.h (round N2); N3-N4 move the remaining literals here.',
        '#pragma once', '', 'namespace pm { namespace names {', ''];
    for (const [g, list] of Object.entries(j.groups)) {
        L.push(`// ---- ${g}`);
        for (const e of list) {
            L.push(`constexpr const wchar_t* ${e.id} = L"${cEsc(e.value)}";`);
            L.push(`constexpr const char* ${e.id}A = "${cEsc(e.value)}";`);
        }
        L.push('');
    }
    L.push(`constexpr const char* kEnvPrefixA = "${cEsc(j.env.prefix)}";`);
    L.push(`constexpr const wchar_t* kEnvPrefix = L"${cEsc(j.env.prefix)}";`);
    L.push(`// runtime environment names, without the prefix (${j.env.names.length})`);
    L.push('constexpr const char* kEnvNames[] = {');
    for (const n of j.env.names) L.push(`    "${cEsc(n.slice(j.env.prefix.length))}",`);
    L.push('};', '', '} }  // namespace pm::names', '');
    return L.join('\n');
}

function genRootH(j) {
    return [`// ${HEAD}`, '// The files PushMPC writes in its install root (names.json installRoot.files): k<Name> wide, k<Name>A narrow.',
        '#pragma once', '', 'namespace pm { namespace install_root {', '',
        ...j.installRoot.files.flatMap((f) => [`inline constexpr const wchar_t* ${rootId(f)} = L"${cEsc(f)}";`, `inline constexpr const char* ${rootId(f)}A = "${cEsc(f)}";`]),
        '', '} }  // namespace pm::install_root', ''].join('\n');
}

// C header: string-literal macros (PM_<id> narrow, PM_<id>_W wide), so C files and C++ files built without the STL
// (mingw forks, FFmpeg's tree) compose paths by literal concatenation. A "~/" path exists only as PM_<id>_HOME, the part
// after $HOME ("/.local/..."): no C code expands "~", and cutting it off a literal there is clang's -Wstring-plus-int.
// PM_DATA_FOLDER_A/_W is the data-root folder, derived from kDataRootWin here, once (the text after the first backslash):
// pm::DataRootWin(A) and pm_data_roots use it.
function genC(j) {
    const L = [`/* ${HEAD} */`, '/* The names table as C macros (design v4 s2.8); C++ code uses pm_names.h / pm_root.h. */',
        '#ifndef PUSHMPC_PM_NAMES_C_H', '#define PUSHMPC_PM_NAMES_C_H', ''];
    for (const [g, list] of Object.entries(j.groups)) {
        L.push(`/* ---- ${g} */`);
        for (const e of list) {
            if (e.value.startsWith('~/')) { L.push(`#define PM_${e.id}_HOME "${cEsc(e.value.slice(1))}"`); continue; }
            L.push(`#define PM_${e.id} "${cEsc(e.value)}"`);
            L.push(`#define PM_${e.id}_W L"${cEsc(e.value)}"`);
        }
        L.push('');
    }
    const dr = Object.values(j.groups).flat().find((e) => e.id === 'kDataRootWin');
    if (!dr) throw new Error('kDataRootWin missing');
    const p = dr.value.indexOf('\\'), folder = p < 0 ? dr.value : dr.value.slice(p + 1);
    L.push('/* the data-root folder under %LOCALAPPDATA% (from kDataRootWin) */');
    L.push(`#define PM_DATA_FOLDER_A "${cEsc(folder)}"`);
    L.push(`#define PM_DATA_FOLDER_W L"${cEsc(folder)}"`);
    L.push(`#define PM_ENV_PREFIX "${cEsc(j.env.prefix)}"`);
    // the ONE data-root order (pm_root.h's DataRoots wraps it; C hosts call it): pure in its inputs, the #if only in the env wrapper
    L.push('', '#ifndef RC_INVOKED', '#include <stdio.h>', '#include <stdlib.h>', '#include <string.h>', '#define PM_ROOT_CAP 1024',
        '/* the data roots in search order: Windows <LOCALAPPDATA>\\<PM_DATA_FOLDER_A>; else (mac) PM_kDataRootMac_HOME under HOME, then',
        '   $XDG_DATA_HOME/<leaf of PM_kDataRootLinux_HOME> (absolute only, the XDG rule), then that under HOME. Writes up to 3',
        '   roots to out (a root that would not fit is dropped) and returns the count. */',
        'static inline int pm_data_roots_for(const char *la, const char *home, const char *xdg, int win, int mac, char out[3][PM_ROOT_CAP])',
        '{',
        '    int n = 0, k;',
        '    if (win) {',
        '        if (la && *la && (k = snprintf(out[n], PM_ROOT_CAP, "%s\\\\%s", la, PM_DATA_FOLDER_A)) > 0 && k < PM_ROOT_CAP) n++;',
        '        return n;',
        '    }',
        '    if (mac && home && *home && (k = snprintf(out[n], PM_ROOT_CAP, "%s%s", home, PM_kDataRootMac_HOME)) > 0 && k < PM_ROOT_CAP) n++;',
        '    if (xdg && *xdg == \'/\' && (k = snprintf(out[n], PM_ROOT_CAP, "%s%s", xdg, strrchr(PM_kDataRootLinux_HOME, \'/\'))) > 0 && k < PM_ROOT_CAP) n++;',
        '    if (home && *home && (k = snprintf(out[n], PM_ROOT_CAP, "%s%s", home, PM_kDataRootLinux_HOME)) > 0 && k < PM_ROOT_CAP) n++;',
        '    return n;',
        '}',
        '/* the override: env PM_DATA_DIR_ENV names the data root itself (tests and harnesses point it at a scratch folder); every',
        '   component resolves its per-user data through pm_data_roots or pm::DataRoot (pm_data_root.h), so the override reaches all */',
        '#define PM_DATA_DIR_ENV PM_ENV_PREFIX "DATA_DIR"',
        '/* the registry override: env PM_REG_ROOT_ENV names the HKCU-relative root (default PM_kRegRoot); pm::Root() reads it */',
        '#define PM_REG_ROOT_ENV PM_ENV_PREFIX "REG_ROOT"',
        '/* the same for this process\'s environment and platform; the override, when set, is the only root */',
        'static inline int pm_data_roots(char out[3][PM_ROOT_CAP])',
        '{',
        '#if defined(_MSC_VER)',
        '    char la[PM_ROOT_CAP]; size_t len = 0;   /* getenv_s: MSVC\'s C4996 on getenv; too long = unset, as the snprintf cap */',
        '    if (getenv_s(&len, la, sizeof la, PM_DATA_DIR_ENV) == 0 && la[0]) { snprintf(out[0], PM_ROOT_CAP, "%s", la); return 1; }',
        '    if (getenv_s(&len, la, sizeof la, "LOCALAPPDATA") != 0) la[0] = 0;',
        '    return pm_data_roots_for(la, NULL, NULL, 1, 0, out);',
        '#else',
        '    const char *o = getenv(PM_DATA_DIR_ENV);',
        '    if (o && *o && strlen(o) < PM_ROOT_CAP) { snprintf(out[0], PM_ROOT_CAP, "%s", o); return 1; }',
        '#endif',
        '#if defined(_MSC_VER)',
        '#elif defined(_WIN32)',
        '    return pm_data_roots_for(getenv("LOCALAPPDATA"), NULL, NULL, 1, 0, out);',
        '#elif defined(__APPLE__)',
        '    return pm_data_roots_for(NULL, getenv("HOME"), getenv("XDG_DATA_HOME"), 0, 1, out);',
        '#else',
        '    return pm_data_roots_for(NULL, getenv("HOME"), getenv("XDG_DATA_HOME"), 0, 0, out);',
        '#endif',
        '}',
        '#endif');
    L.push('', '#endif', '');
    return L.join('\n');
}

function genPs1(j) {
    const L = [`# ${HEAD}`, '# Dot-source: . "$PSScriptRoot\\pm_names.ps1"; then $PmNames.kRegRoot etc.', '$PmNames = [ordered]@{'];
    for (const list of Object.values(j.groups)) for (const e of list) L.push(`    ${e.id} = ${psEsc(e.value)}`);
    L.push(`    kEnvPrefix = ${psEsc(j.env.prefix)}`);
    L.push('}', '# the files PushMPC writes in its install root (names.json installRoot.files; k<Name> as in logic/install_root.h): Setup\'s uninstall removes exactly these', '$PmInstallRoot = [ordered]@{');
    for (const f of j.installRoot.files) L.push(`    ${rootId(f)} = ${psEsc(f)}`);
    L.push('}', '$PmInstallFiles = @($PmInstallRoot.Values)', '# what travels with the installer (names.json ship: paths from scripts/, laid out flat in $PmShipFolder)', `$PmShipFolder = ${psEsc(j.ship.folder)}`, '$PmShipFiles = @(');
    for (const f of j.ship.files) L.push(`    ${psEsc(f)}`);
    const val = Object.fromEntries(Object.values(j.groups).flat().map((e) => [e.id, e.value]));
    L.push(')', '# the built programs that travel there too: file name -> the build entry\'s source folder (names.json ship.built)', '$PmShipBuilt = [ordered]@{');
    for (const [id, src] of Object.entries(j.ship.built)) L.push(`    ${psEsc(val[id])} = ${psEsc(src.replace(/\//g, '\\'))}`);
    L.push('}', '# the programs of the filter unit that run from the install root (names.json ship.root): the stage writes them as root=', `$PmShipRoot = @(${j.ship.root.map((id) => psEsc(val[id])).join(', ')})`);
    const tpl = (s) => (s || '').replace(/\{(\w+)\}/g, (_, id) => { if (!(id in val)) throw new Error(`startMenu: {${id}} is not a name`); return val[id]; });
    L.push('# the Start menu entries (names.json startMenu): row -> Name (the .lnk), Target (under the install folder; none = made by its own script), About', `$PmStartMenuFolder = ${psEsc(tpl(j.startMenu.folder))}`, '$PmStartMenu = [ordered]@{');
    for (const [k, e] of Object.entries(j.startMenu.entries)) L.push(`    ${k} = @{ Name = ${psEsc(tpl(e.name))}; Target = ${psEsc(tpl(e.target))}; About = ${psEsc(tpl(e.about))} }`);
    L.push('}', '$PmEnvNames = @(');
    for (const n of j.env.names) L.push(`    ${psEsc(n)}`);
    L.push(')', `# the registry root this run uses (HKCU-relative): env ${j.env.prefix}REG_ROOT, else kRegRoot`,
        `$PmRegRoot = if ($env:${j.env.prefix}REG_ROOT) { $env:${j.env.prefix}REG_ROOT } else { $PmNames.kRegRoot }`,
        '# a named kernel object of this root: pm::ScopedName (pm_root.h), the same name for the same root', 'function Get-PmScopedName([string]$base) {',
        '    if ($PmRegRoot -ceq $PmNames.kRegRoot) { return $base }', '    [long]$h = 2166136261   # FNV-1a 32-bit',
        '    foreach ($c in $PmRegRoot.ToCharArray()) { $h = (($h -bxor [int]$c) * 16777619) % 4294967296 }', "    '{0}-{1:x8}' -f $base, $h", '}', '');
    return L.join('\n');
}

function genSh(j) {
    const L = [`# ${HEAD}`, '# Source: . "$(dirname "$0")/pm_names.sh"; then $PM_kRegRoot etc.'];
    for (const list of Object.values(j.groups)) for (const e of list) L.push(`PM_${e.id}=${shEsc(e.value)}`);
    L.push(`PM_kEnvPrefix=${shEsc(j.env.prefix)}`);
    L.push(`PM_ENV_NAMES=${shEsc(j.env.names.join(' '))}`, `# the registry root this run uses (HKCU-relative): env ${j.env.prefix}REG_ROOT, else kRegRoot`,
        `PM_REG_ROOT="\${${j.env.prefix}REG_ROOT:-$PM_kRegRoot}"`, '');
    return L.join('\n');
}

// app JS: one classic script (the pages' CSP allows 'self' scripts, no modules); values through JSON.stringify
const jsFile = (hd, file, name, use, body) => [`// ${hd}`, `// Page: <script src="${file}"> before the page scripts, then ${use}; node: require.`,
    `(() => { const n = Object.freeze(${body});`, `if (typeof module !== 'undefined') module.exports = n; else window.${name} = n; })();`, ''].join('\n');
const genJs = (j) => jsFile(HEAD, 'pm_names.js', 'PmNames', 'PmNames.kProductName etc.',
    JSON.stringify(Object.fromEntries(Object.values(j.groups).flat().map((e) => [e.id, e.value])), null, 4));

// CMake include: set(PM_<id> [==[value]==]) bracket arguments (no escaping, no variable expansion), for configure_file
// templates (@PM_<id>@ with @ONLY) and CMake code
const cmakeEsc = (s) => { if (s.includes(']==]')) throw new Error(`value ends a bracket argument: ${s}`); return `[==[${s}]==]`; };
function genCmake(j) {
    const L = [`# ${HEAD}`, '# include("${CMAKE_CURRENT_LIST_DIR}/../cmake/pm_names.cmake"); then ${PM_kRepoUrl} or @PM_kRepoUrl@ in configure_file.'];
    for (const list of Object.values(j.groups)) for (const e of list) L.push(`set(PM_${e.id} ${cmakeEsc(e.value)})`);
    L.push(`set(PM_kEnvPrefix ${cmakeEsc(j.env.prefix)})`, '');
    return L.join('\n');
}

// ---- players table (schema/players.json, round PL2): the contract lives here, as names' does in load()
const ROW_KEYS = ['player', 'os', 'name', 'route', 'level', 'homepage', 'minVersion', 'needs', 'detect', 'sources', 'configure'];
const SRC_KEYS = ['kind', 'id', 'state', 'scope', 'packaging', 'allowHosts'];
// detect = one rule for every player: candidates in order reg (key|value: an exe or its folder), uninstall (DisplayName
// prefix: InstallLocation, else the UninstallString's folder), path (%VAR% expanded; %Programs% = Program Files, Program
// Files (x86), LOCALAPPDATA/Programs; %PATH% = each PATH folder); a folder counts when it holds a file (in file order), a
// file when its name is in file (any file when file is absent); skip = folders never counted; appx = an installed package;
// proc = its Windows process names, identity only ('name' or 'name|arch'); roles hold / close come from roles() below
const DETECT_KEYS = ['reg', 'uninstall', 'path', 'file', 'skip', 'appx', 'proc'];
const CONF_KEYS = ['verb', 'undo', 'fn', 'script', 'target'];
const HOST_RULES = ['row', 'feed', 'system'];   // row = each offered source lists its hosts; feed = our signed feed; system = the OS's package repos
function loadPlayers(file) {
    const p = JSON.parse(fs.readFileSync(file || path.join(root, 'schema/players.json'), 'utf8')), E = p.enums;
    const fail = (r, what) => { throw new Error(`players.json ${r.player || '?'}/${r.os || '?'}: ${what}`); };
    const only = (r, o, keys, what) => { for (const k of Object.keys(o)) if (!keys.includes(k)) fail(r, `unknown ${what} field '${k}'`); };
    const oneOf = (r, f, v, list) => { if (!list.includes(v)) fail(r, `${f} '${v}' is not in enums`); };
    const strs = (r, f, a) => { if (!Array.isArray(a) || !a.length || a.some((x) => typeof x !== 'string' || !x)) fail(r, `${f} must be a list of strings`); };
    for (const [k, v] of Object.entries(p.kinds)) if (!(HOST_RULES.includes(v.hosts) || (Array.isArray(v.hosts) && v.hosts.length))) throw new Error(`players.json kind ${k}: bad hosts`);
    for (const k of ['holdRoutes', 'closeRoutes']) { strs({}, k, p[k]); for (const v of p[k]) oneOf({}, k, v, E.route); }
    strs({}, 'builtArch', p.builtArch); for (const v of p.builtArch) oneOf({}, 'builtArch', v, E.arch); oneOf({}, 'procArch', p.procArch, E.arch);
    const players = new Set(p.rows.map((r) => r.player)), seen = new Set();
    for (const r of p.rows) {
        only(r, r, ROW_KEYS, 'row');
        for (const f of ['player', 'os', 'name', 'route', 'level']) if (typeof r[f] !== 'string' || !r[f]) fail(r, `${f} missing`);
        if (!/^[a-z0-9-]+$/.test(r.player)) fail(r, 'player id must be a-z 0-9 -');
        if (seen.has(`${r.player}/${r.os}`)) fail(r, 'duplicate player/os'); seen.add(`${r.player}/${r.os}`);
        oneOf(r, 'os', r.os, E.os); oneOf(r, 'route', r.route, E.route); oneOf(r, 'level', r.level, E.level);
        if (!(r.level in p.levels)) fail(r, `level '${r.level}' has no text in levels`);
        if (r.route !== 'capture' && !/^https:\/\/[^\s|]+$/.test(r.homepage || '')) fail(r, 'homepage missing (https URL)');
        if (r.minVersion !== undefined && !/^\d+(\.\d+)*$/.test(r.minVersion)) fail(r, 'minVersion must be dotted numbers');
        if (r.needs) { strs(r, 'needs', r.needs); for (const n of r.needs) if (!players.has(n) && !E.dep.includes(n)) fail(r, `needs '${n}' is neither a player nor in enums.dep`); }
        if (r.detect) { only(r, r.detect, DETECT_KEYS, 'detect'); for (const [k, v] of Object.entries(r.detect)) strs(r, `detect.${k}`, v);
            for (const g of r.detect.reg || []) if (!/^HK(CU|LM)\\[^|]+\|[^|]+$/.test(g)) fail(r, `detect.reg '${g}' must be HKCU|HKLM\\key|value`);
            for (const x of r.detect.proc || []) { if (!/^[^|]+(\|[^|]+)?$/.test(x)) fail(r, `detect.proc '${x}' must be name or name|arch`); if (x.includes('|')) oneOf(r, 'detect.proc arch', x.split('|')[1], E.arch); } }
        if (r.configure) { only(r, r.configure, CONF_KEYS, 'configure'); for (const [k, v] of Object.entries(r.configure)) if (typeof v !== 'string' || !v) fail(r, `configure.${k} empty`); }
        if (!Array.isArray(r.sources)) fail(r, 'sources must be a list');
        for (const s of r.sources) {
            only(r, s, SRC_KEYS, 'source');
            if (!p.kinds[s.kind]) fail(r, `source kind '${s.kind}' is not in kinds`);
            if (typeof s.id !== 'string' || !s.id) fail(r, `${s.kind} source without id`);
            oneOf(r, `source ${s.id} state`, s.state, E.state);
            if (s.state === 'rejected') continue;   // kept so nobody re-adds it; never offered
            oneOf(r, `source ${s.id} packaging`, s.packaging, E.packaging); oneOf(r, `source ${s.id} scope`, s.scope, E.scope);
            if (p.kinds[s.kind].hosts === 'row') { if (!s.allowHosts) fail(r, `source ${s.id} lists no allowHosts`); strs(r, `source ${s.id} allowHosts`, s.allowHosts); }
            else if (s.allowHosts) fail(r, `source ${s.id}: kind ${s.kind} has fixed hosts; the source must not list its own`);
        }
    }
    return p;
}
// per offered source, what a consumer needs: hostRule list (hosts = the row's or the kind's) | feed | system
const hostRule = (p, s) => (s.allowHosts || Array.isArray(p.kinds[s.kind].hosts) ? 'list' : p.kinds[s.kind].hosts);
const hostsOf = (p, s) => s.allowHosts || (Array.isArray(p.kinds[s.kind].hosts) ? p.kinds[s.kind].hosts : []);
// process names by role, from the rules: identity = every name; hold = Windows row, route in holdRoutes, arch built;
// close = hold and route in closeRoutes. Consumers pick a list; none re-derives route or arch.
const procs = (p, r) => ((r.detect && r.detect.proc) || []).map((x) => { const [name, arch = p.procArch] = x.split('|'); return { name, arch }; });
const roleNames = (p, r, routes) => (r.os === 'win' && routes.includes(r.route) ? procs(p, r).filter((x) => p.builtArch.includes(x.arch)) : []).map((x) => x.name);
const roles = (p, r) => ({ proc: procs(p, r).map((x) => x.name), hold: roleNames(p, r, p.holdRoutes), close: roleNames(p, r, p.holdRoutes.filter((x) => p.closeRoutes.includes(x))) });
const PHEAD = head('schema/players.json', 'players.json');

// C++: narrow UTF-8 strings (the app builds on every OS); lists end in nullptr; absent text = nullptr
function genPlayersH(p) {
    const q = (v) => (v == null ? 'nullptr' : `"${cEsc(v)}"`);
    const L = [`// ${PHEAD}`, '// The players table (design v4 s3.1-3.2): detection, homepage, install sources, route setup. Rows: kRows[0..kRowCount).',
        '#pragma once', '', 'namespace pm { namespace players {', '',
        '// hostRule: list = the download must come from hosts; feed = our signed release feed; system = the OS\'s own package repos',
        'struct Source { const char* kind; const char* id; const char* state; const char* scope; const char* packaging;',
        '                const char* hostRule; const char* const* hosts; };',
        'struct Row { const char* player; const char* os; const char* name; const char* route; const char* level; const char* homepage;',
        '             const char* minVersion; const char* const* needs; const char* const* reg;',
        '             const char* const* uninstall; const char* const* path; const char* const* file; const char* const* skip;',
        '             const char* const* appx; const char* const* proc; const Source* sources; int sourceCount; const char* verb; const char* undo; const char* fn;',
        '             const char* script; const char* target; const char* const* hold; const char* const* close; };',
        '// proc = identity; hold = names that load PushMPC\'s files (holdRoutes, builtArch); close = names Setup and the updater close (closeRoutes)', ''];
    const list = (name, a) => { if (!a || !a.length) return 'nullptr'; L.push(`inline constexpr const char* ${name}[] = { ${a.map(q).join(', ')}, nullptr };`); return name; };
    const rows = p.rows.map((r, i) => {
        const ro = roles(p, r), d = { ...(r.detect || {}), proc: ro.proc }, c = r.configure || {}, n = `kR${i}`;
        const lists = [list(`${n}Needs`, r.needs), ...DETECT_KEYS.map((k) => list(`${n}${k[0].toUpperCase()}${k.slice(1)}`, d[k]))];
        const src = r.sources.map((s, k) => {
            const off = s.state !== 'rejected';
            return `{ ${[s.kind, s.id, s.state, s.scope, s.packaging, off ? hostRule(p, s) : null].map(q).join(', ')}, ${list(`${n}S${k}Hosts`, off ? hostsOf(p, s) : null)} }`;
        });
        if (src.length) L.push(`inline constexpr Source ${n}Src[] = { ${src.join(', ')} };`);
        return `    { ${[r.player, r.os, r.name, r.route, r.level, r.homepage, r.minVersion].map(q).join(', ')}, ${lists.join(', ')}, `
            + `${src.length ? `${n}Src` : 'nullptr'}, ${src.length}, ${[c.verb, c.undo, c.fn, c.script, c.target].map(q).join(', ')}, ${list(`${n}Hold`, ro.hold)}, ${list(`${n}Close`, ro.close)} },`;
    });
    L.push('', 'inline constexpr Row kRows[] = {', ...rows, '};', `inline constexpr int kRowCount = ${p.rows.length};`, '',
        '// level texts (the Players page shows the text of a row\'s level)');
    for (const [k, v] of Object.entries(p.levels)) L.push(`inline constexpr const char* kLevel_${k.replace(/-/g, '_')} = ${q(v)};`);
    L.push('', '} }  // namespace pm::players', '');
    return L.join('\n');
}

// PowerShell: one ordered hashtable per row (one line each), offered sources with hostRule + hosts resolved
function psLit(v) {
    if (v == null) return '$null';
    if (Array.isArray(v)) return `@(${v.map(psLit).join(', ')})`;
    if (typeof v === 'object') return `[ordered]@{ ${Object.entries(v).map(([k, x]) => `${/^[A-Za-z_]\w*$/.test(k) ? k : psEsc(k)} = ${psLit(x)}`).join('; ')} }`;
    return psEsc(String(v));
}
const resolved = (p, r) => ({ ...r, ...(r.detect && r.detect.proc ? { detect: { ...r.detect, proc: roles(p, r).proc }, hold: roles(p, r).hold, close: roles(p, r).close } : {}), sources: r.sources.map((s) => (s.state === 'rejected' ? s : { ...s, hostRule: hostRule(p, s), allowHosts: hostsOf(p, s) })) });
function genPlayersPs1(p) {
    const L = [`# ${PHEAD}`, '# Dot-source: . "$PSScriptRoot\\pm_players.ps1"; then $PmPlayers (rows) and $PmPlayerLevels.', '$PmPlayers = @('];
    for (const r of p.rows) L.push(`    ${psLit(resolved(p, r))}`);
    L.push(')', `$PmPlayerLevels = ${psLit(p.levels)}`, '');
    return L.join('\n');
}

// POSIX sh: one record per row: printf '%s\n' "$PM_PLAYERS" | while IFS='|' read -r player os name route level homepage script target sources
// sources = kind:id:state:scope:packaging:hosts;...  hosts = a,b or the rule feed/system; rejected sources are left out
function genPlayersSh(p) {
    const f = (v, sep) => { v = v == null ? '' : String(v); if (sep.test(v) || /['\n]/.test(v)) throw new Error(`players sh: separator in '${v}'`); return v; };
    const rec = p.rows.map((r) => {
        const c = r.configure || {};
        const src = r.sources.filter((s) => s.state !== 'rejected').map((s) => [s.kind, s.id, s.state, s.scope, s.packaging,
            hostRule(p, s) === 'list' ? hostsOf(p, s).map((h) => f(h, /[|;:,]/)).join(',') : hostRule(p, s)].map((v) => f(v, /[|;:]/)).join(':'));
        return [r.player, r.os, r.name, r.route, r.level, r.homepage, c.script, c.target].map((v) => f(v, /\|/)).concat(src.join(';')).join('|');
    });
    return [`# ${PHEAD}`, '# Source: . "$(dirname "$0")/pm_players.sh"; one line per row in $PM_PLAYERS:',
        '#   player|os|name|route|level|homepage|script|target|sources   (sources = kind:id:state:scope:packaging:hosts;...)',
        `PM_PLAYERS=${shEsc(rec.join('\n'))}`, ''].join('\n');
}

// ---- component list (schema/components.json, round UPD-2): the contract lives here, as names' does in load()
const isRelease = (r) => r.source === 'release';
// the named facts a row may select on: every schema/gpu.json family and chip column (one owner per fact)
function gpuFacts() {
    const g = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')), skip = new Set(['id', 'name', 'vendor', 'first', 'last']);
    return new Set([...g.families, ...g.chips].flatMap((r) => Object.keys(r).filter((k) => !skip.has(k))));
}
// a pin file's part: the dotted key path inside the JSON ('' = the file itself; undefined = absent)
const pinPart = (pin, key) => key.split('.').filter(Boolean).reduce((o, k) => (o && typeof o === 'object' ? o[k] : undefined), JSON.parse(fs.readFileSync(path.join(root, 'scripts', pin), 'utf8')));
function loadComponents(file) {
    const c = JSON.parse(fs.readFileSync(file || path.join(root, 'schema/components.json'), 'utf8')), E = c.enums, K = c.catalogue, facts = gpuFacts();
    const fail = (r, what) => { throw new Error(`components.json ${(r && r.id) || '?'}: ${what}`); };
    if (!Number.isInteger(c.feedSchema) || c.feedSchema < 2) fail(null, 'feedSchema must be an integer >= 2');
    const seen = new Set(), slots = new Set();
    for (const r of c.components) {
        if (typeof r.id !== 'string' || !/^[a-z0-9-]+$/.test(r.id)) fail(r, 'id must be a-z 0-9 -');
        if (seen.has(r.id)) fail(r, 'duplicate id');
        if (typeof r.name !== 'string' || !r.name.trim()) fail(r, 'name (plain words) missing');
        if (!K.type.includes(r.type)) fail(r, `type '${r.type}' not in catalogue.type`);
        if (!Array.isArray(r.requires)) fail(r, 'requires must be a list');
        // row order = apply order: what a row requires is listed (and so applied) before it; this also rules out cycles
        for (const q of r.requires) if (!seen.has(q)) fail(r, `requires '${q}' is not an earlier row`);
        if (isRelease(r)) {   // an updatable unit of release.json: the update fields; its provision follows install
            for (const f of ['folder', 'rollback']) if (typeof r[f] !== 'string' || !r[f]) fail(r, `${f} missing`);
            for (const f of Object.keys(E)) if (!E[f].includes(r[f])) fail(r, `${f} '${r[f]}' not in enums.${f}`);
            if (typeof r.experimental !== 'boolean') fail(r, 'experimental must be true or false');
            if ('provision' in r || 'applies' in r) fail(r, 'a release row takes its provision from install');
            if (slots.has(r.rollback) || r.rollback === r.folder) fail(r, `rollback slot '${r.rollback}' is not its own`);
            slots.add(r.rollback);
        } else {
            const s = r.source || {}, a = r.applies || {};
            if (!(s.pin && typeof s.key === 'string' && fs.existsSync(path.join(root, 'scripts', s.pin)) && pinPart(s.pin, s.key) !== undefined))
                fail(r, `source ${JSON.stringify(r.source)} is not a scripts/ pin file + key`);
            const m = 'part' in s ? pinPart(s.pin, `${s.key}.${s.part}`) : null;   // a member map: {name: [zip member or url, 'SHA-256 size']}, not empty
            if ('part' in s && !(m && typeof m === 'object' && Object.keys(m).length && Object.values(m).every((v) => Array.isArray(v) && typeof v[0] === 'string' && /^[0-9A-F]{64} \d+$/.test(v[1]))))
                fail(r, `part '${s.part}' names no member map of '${s.key}'`);
            if (!K.provision.includes(r.provision)) fail(r, `provision '${r.provision}' not in catalogue.provision`);
            for (const k of Object.keys(a)) if (!['fact', 'package', 'unlocks'].includes(k)) fail(r, `applies.${k} is not a selector`);
            const named = [a.fact && a.fact.split('=')[0], ...(a.unlocks || []).filter((u) => u.startsWith('@')).map((u) => u.slice(1))].filter(Boolean);
            for (const f of named) if (!facts.has(f)) fail(r, `applies fact '${f}' is not a gpu.json column`);
            for (const p of a.package || []) if (!K.package.includes(p)) fail(r, `package '${p}' not in catalogue.package`);
            if ('community' in r && typeof r.community !== 'boolean') fail(r, 'community must be true or false');
            // where its files go: its own folder, or the paths of the release row it overrides (D3: that row owns paths + baseline bytes)
            if (('folder' in r) === ('overrides' in r)) fail(r, 'needs exactly one of folder or overrides');
            if ('overrides' in r && !(r.requires.includes(r.overrides) && isRelease(c.components.find((o) => o.id === r.overrides))))
                fail(r, `overrides '${r.overrides}' is not a release row it requires`);
        }
        seen.add(r.id);
    }
    // folders: install-root relative, component-wise; a release row's own, an other row's strictly below one release row's, never in a slot
    const parts = (r) => { const p = String(r.folder).split('/'); if (/^[A-Za-z]:/.test(r.folder) || p.some((x) => !x || x === '.' || x === '..' || /[\\:]/.test(x))) fail(r, `folder '${r.folder}' is not a plain relative path`); return p; };
    const below = (p, q) => p.length > q.length && q.every((x, i) => x === p[i]), rel = c.components.filter(isRelease);
    for (const r of c.components.filter((x) => 'folder' in x)) {
        const p = parts(r);
        if ([...slots].some((s) => s === r.folder || below(p, s.split('/')))) fail(r, `folder '${r.folder}' is a rollback slot`);
        if (!isRelease(r) && rel.filter((o) => below(p, parts(o))).length !== 1) fail(r, `folder '${r.folder}' is not below one release row's folder`);
    }
    if (!isRelease(c.components.find((r) => r.id === c.pins) || {})) fail(null, `pins '${c.pins}' is not a release row`);
    for (const r of c.components.filter((x) => x.table))   // a release row's pin table: one top-level key per package vendor
        for (const v of K.package) if (pinPart(r.table.pin, r.table.key.replace('{vendor}', v)) === undefined) fail(r, `table ${r.table.pin} has no '${v}'`);
    // sources (read.md D9-D11): each non-release row is named by one upstream entry of its pin file; the entry's trust and templates
    const named = new Map(), ptr = (o, p) => p.split('/').slice(1).reduce((n, k) => (n && typeof n === 'object' ? n[k.replace(/~1/g, '/').replace(/~0/g, '~')] : undefined), o);
    for (const pin of new Set(c.components.filter((x) => !isRelease(x)).map((x) => x.source.pin))) {
        const doc = JSON.parse(fs.readFileSync(path.join(root, 'scripts', pin), 'utf8'));
        for (const u of doc.upstream || []) {
            const at = (s) => (s.includes('#') ? ptr(JSON.parse(fs.readFileSync(path.join(root, 'scripts', s.split('#')[0]), 'utf8')), s.split('#')[1]) : ptr(doc, s));
            const raw = String(at(u.pinned || '')), v = u.pinnedPattern ? (raw.match(new RegExp(u.pinnedPattern.replace(/\(\?P</g, '(?<'))) || { groups: {} }).groups.v : raw;   // Python's (?P<v>) as in upstream-check.py
            const tag = (u.tag || '').replace('{v}', v), who = { id: `${pin} '${u.name}'` };
            for (const [p, t] of Object.entries(u.templates || {}))
                if (!/\{(v|tag)\}/.test(t) || t.replace(/\{v\}/g, v).replace(/\{tag\}/g, tag) !== at(p)) fail(who, `template ${p} does not reproduce the pinned value`);
            for (const id of u.rows || []) {
                const r = c.components.find((x) => x.id === id && !isRelease(x) && x.source.pin === pin) || fail(who, `rows '${id}' is not a row of this pin`);
                named.set(id, (named.get(id) || 0) + 1);
                if (!['vendor', 'community'].includes(u.trust) || (u.trust === 'community') !== (r.community === true)) fail(r, `trust '${u.trust}' does not match community`);
                if (u.trust === 'vendor' && (typeof u.signer !== 'string' || !u.signer.trim())) fail(r, 'trust vendor needs a signer');
            }
        }
    }
    for (const r of c.components.filter((x) => !isRelease(x)))
        if (named.get(r.id) !== 1) fail(r, 'is not named by exactly one upstream entry of its pin');
    // the pinned files of every row with a part (read.md D8, D-c; OUT.pins): an archive object (url + pin) gives the row's url/sha256/size and
    // its members' from; else each member's url. Rels: folder/<name>; an override row's = the owner's table key of that file name ({vendor} =
    // the row's one package), so an override swaps only owner files (O3). No file is claimed by two rows.
    const claimed = new Map(), hs = (t) => ({ sha256: t.split(' ')[0], size: Number(t.split(' ')[1]) });
    c.pinRows = {};
    for (const r of c.components.filter((x) => !isRelease(x) && 'part' in x.source)) {
        const { pin, key, part } = r.source, arc = pinPart(pin, key), o = c.components.find((x) => x.id === r.overrides);
        const tbl = o && o.table && (r.applies.package || []).length === 1 ? pinPart(o.table.pin, o.table.key.replace('{vendor}', r.applies.package[0])) : null;
        const rel = (name) => { if (!o) return `${r.folder}/${name}`; const k = Object.keys(tbl || {}).filter((x) => x.split('/').pop() === name); return k.length === 1 ? `${o.folder}/${k[0]}` : fail(r, `${name} is not one file of ${o.id}'s table`); };
        const row = arc.url && arc.pin ? { url: arc.url, ...hs(arc.pin), files: [] } : { files: [] };
        for (const [name, [at, p]] of Object.entries(pinPart(pin, `${key}.${part}`))) {
            const f = { rel: rel(name), ...(row.url ? { from: at } : { url: at }), ...hs(p) };
            if (claimed.has(f.rel)) fail(r, `rows '${claimed.get(f.rel)}' and '${r.id}' claim one file ${f.rel}`);
            claimed.set(f.rel, r.id); row.files.push(f);
        }
        c.pinRows[r.id] = row;
    }
    return c;
}
const genPins = (c) => `${JSON.stringify({ about: 'GENERATED by schema/gen.js from schema/components.json and its pin files - do not edit; edit those and regenerate.', ...c.pinRows }, null, 2)}\n`;

// A release.json (parsed) against the entry contract: "" = valid, else the first problem. Every entry names a listed
// component; a vendor-variant unit has one entry per vendor; hashes are 64 hex; files = [{path, sha256, size}].
function checkRelease(rel, c = loadComponents()) {
    const ids = new Map(c.components.filter(isRelease).map((r) => [r.id, r])), E = c.entry, hex = /^[0-9A-Fa-f]{64}$/, keys = new Set();
    if (!Number.isInteger(rel.schema) || rel.schema < 2 || rel.schema > c.feedSchema) return `schema ${rel.schema} not in 2..${c.feedSchema}`;
    if (!Array.isArray(rel.components)) return 'no components';
    for (const e of rel.components) {
        const r = ids.get(e.name);
        if (!r) return `entry '${e.name}' is not a listed component`;
        for (const f of E.required) if (typeof e[f] !== 'string' || !e[f]) return `${e.name}: ${f} missing`;
        for (const f of Object.keys(e)) if (!E.required.includes(f) && !E.optional.includes(f)) return `${e.name}: unknown field ${f}`;
        for (const f of E.hash) if (f in e && !hex.test(e[f])) return `${e.name}: ${f} is not 64 hex`;
        if ((r.variant === 'vendor') !== (typeof e.vendor === 'string' && e.vendor !== '')) return `${e.name}: vendor ${r.variant === 'vendor' ? 'missing' : 'not allowed'}`;
        for (const f of E.bool) if (f in e && typeof e[f] !== 'boolean') return `${e.name}: ${f} must be true or false`;
        if ('files' in e) {
            if (!Array.isArray(e.files)) return `${e.name}: files must be a list`;
            for (const f of e.files) {
                if (Object.keys(f).sort().join() !== [...E.fileKeys].sort().join()) return `${e.name}: a file needs exactly ${E.fileKeys.join(', ')}`;
                if (typeof f.path !== 'string' || !f.path || /(^|[\\/])\.\.([\\/]|$)/.test(f.path) || /^([A-Za-z]:|[\\/])/.test(f.path)) return `${e.name}: bad file path ${f.path}`;
                if (!hex.test(f.sha256) || !Number.isInteger(f.size) || f.size < 0) return `${e.name}: bad hash or size of ${f.path}`;
            }
        }
        const k = `${e.name}/${e.vendor || ''}`;
        if (keys.has(k)) return `${e.name}: duplicate entry`;
        keys.add(k);
    }
    return '';
}

const CHEAD = head('schema/components.json', 'components.json');
function genComponentsH(c) {
    const q = (s) => `"${cEsc(s)}"`, en = (f, v) => `${f[0].toUpperCase()}${f.slice(1)}::${v.replace(/-(.)/g, (m, x) => x.toUpperCase()).replace(/^./, (x) => x.toUpperCase())}`;
    const L = [`// ${CHEAD}`, '// The component list (round UPD-2): one row per updatable unit, in apply order (a row\'s requires come earlier).',
        '// Per-release values (version, url, hashes, files) come from the signed release.json; this table holds the static facts.',
        '#pragma once', '', 'namespace pm { namespace components {', ''];
    for (const f of Object.keys(c.enums)) {
        const vals = c.enums[f].map((v) => en(f, v).split('::')[1]);
        L.push(`enum class ${en(f, 'x').split('::')[0]} { ${vals.join(', ')} };`);
    }
    L.push('', 'struct Row { const char* id; Kind kind; const char* folder; const char* rollback; const char* needs;   // needs = "requires" in components.json, "|"-separated (requires is a C++20 keyword)',
        '             Variant variant; Install install; Check check; Signature signature; bool experimental; };', '',
        `inline constexpr int kFeedSchema = ${c.feedSchema};`, 'inline constexpr Row kRows[] = {');
    const rel = c.components.filter(isRelease);
    for (const r of rel) {
        L.push(`    { ${q(r.id)}, ${en('kind', r.kind)}, ${q(r.folder)}, ${q(r.rollback)}, ${q(r.requires.join('|'))}, ${en('variant', r.variant)}, `
            + `${en('install', r.install)}, ${en('check', r.check)}, ${en('signature', r.signature)}, ${r.experimental} },`);
    }
    L.push('};', `inline constexpr int kRowCount = ${rel.length};`, '', '} }  // namespace pm::components', '');
    return L.join('\n');
}
// the whole catalogue (every row) + every gpu.json family / chip column as a named fact, for logic/components
function genCatalogueH(c, store) {
    const q = (s) => `"${cEsc(String(s))}"`, up = (v) => v.replace(/(^|-)(.)/g, (m, d, x) => x.toUpperCase());
    const g = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')), skip = new Set(['id', 'name', 'vendor', 'first', 'last']);
    const val = (v) => (v === true ? '1' : v === false || v === 0 || v === '' ? null : String(v));
    const facts = [...g.families.flatMap((f, i) => Object.entries(f).filter(([k, v]) => !skip.has(k) && val(v)).map(([k, v]) => `    { ${i}, "", ${q(k)}, ${q(val(v))} },`)),
        ...g.chips.flatMap((ch) => Object.entries(ch).filter(([k, v]) => !skip.has(k) && val(v)).map(([k, v]) => `    { -1, ${q(ch.name)}, ${q(k)}, ${q(val(v))} },`))];
    const src = (r) => (isRelease(r) ? 'release' : `pin:${r.source.pin}#${[r.source.key, r.source.part].filter(Boolean).join('.')}`);   // the path AT the member map
    const prov = (r) => (isRelease(r) ? (r.install === 'required' ? 'required' : 'offer') : r.provision);
    return [`// ${CHEAD}`, '// The component catalogue (CM1): every row of schema/components.json in apply order, and the named facts its applies',
        '// selectors read (every schema/gpu.json family / chip column; a chip row wins over its family\'s). Read by logic/components/components.h.',
        '#pragma once', '#include <cstdint>', '#include "../install_root.h"', '', 'namespace pm { namespace components {', '',
        `enum class Type { ${c.catalogue.type.map(up).join(', ')} };`, `enum class Provision { ${c.catalogue.provision.map(up).join(', ')} };`,
        '// needs, package, unlocks: "|"-separated; fact: "col" or "col=value"; an unlock "@col" = the unlock named by that fact\'s value',
        '// community: a community port or unlock (Setup\'s -ExperimentalExtras No removes every such row by the user)',
        '// folder: install-root relative, "/"-separated; overrides: the release row whose paths it swaps (no folder of its own); name: the plain words a user reads',
        'struct Item { const char* id; Type type; Provision provision; const char* needs; const char* fact; const char* package; const char* unlocks; const char* source; bool community; const char* folder; const char* overrides; const char* name; };',
        'inline constexpr Item kCatalogue[] = {',
        ...c.components.map((r) => { const a = r.applies || {}; return `    { ${q(r.id)}, Type::${up(r.type)}, Provision::${up(prov(r))}, ${q(r.requires.join('|'))}, ${q(a.fact || '')}, ${q((a.package || []).join('|'))}, ${q((a.unlocks || []).join('|'))}, ${q(src(r))}, ${!!r.community}, ${q(r.folder || '')}, ${q(r.overrides || '')}, ${q(r.name)} },`; }),
        '};', `inline constexpr const char* kPinsFolder = ${q(c.components.find((r) => r.id === c.pins).folder)}, * kPinsFile = ${q(path.posix.basename(OUT.pins))};   // the pin data's folder (components.json pins) and file (shipped: names.json ship)`,
        `// the install-state store's files (names.json installRoot.store; Setup's uninstall removes installRoot.files, which lists them)`,
        `inline constexpr const char* kStateFile = install_root::${rootId(store + '.json')}A, * kLockFile = install_root::${rootId(store + '.lock')}A;`, '// family >= 0: that family\'s row (index = GpuFamily); -1: the chip row of that name (gpu_table.h kChips, found by caps.h ChipOf)',
        'struct Fact { int family; const char* chip; const char* key; const char* value; };', 'inline constexpr Fact kFacts[] = {', ...facts, '};', '',
        '} }  // namespace pm::components', ''].join('\n');
}

function generate(j, p = loadPlayers(), c = loadComponents()) {
    // the pin data the updater reads (kPinsFolder/kPinsFile) ships: on the ship list, which lands in the pins row's folder
    const pins = path.posix.relative('scripts', OUT.pins);
    if (!j.ship.files.includes(pins)) throw new Error(`ship: ${pins} (the updater reads it) is not on ship.files`);
    if (j.ship.folder !== c.components.find((r) => r.id === c.pins).folder) throw new Error(`ship: folder ${j.ship.folder} is not the pins row's folder`);
    return { [OUT.h]: genH(j), [OUT.ps1]: genPs1(j), [OUT.sh]: genSh(j), [OUT.ch]: genC(j), [OUT.cmake]: genCmake(j),
        [OUT.ph]: genPlayersH(p), [OUT.pps1]: genPlayersPs1(p), [OUT.psh]: genPlayersSh(p), [OUT.comp]: genComponentsH(c), [OUT.cat]: genCatalogueH(c, j.installRoot.store), [OUT.root]: genRootH(j), [OUT.pins]: genPins(c), [OUT.js]: genJs(j) };
}

// ---- settings table (schema/settings.json): a descriptor array plus four templates over the settings struct type
// (ApplyDefaults, Poison, Visit, Diffs) and an arity check (BindAll: a structured binding with one name per member row, so a struct member
// the table lacks fails to compile). Every in-memory default is derived from the row's default word through its own words
// (or the number itself), never typed twice. The header is pure (no OS, no filter include).
const SHEAD = head('schema/settings.json', 'the JSON');
const CTYPES = new Set(['bool', 'int', 'enum', 'float', 'double', 'string']);
const STORES = new Set(['sz', 'dword', 'read', 'ini', 'none']);

const fail = (msg) => { throw new Error(`gen: ${msg}`); };
const c = cEsc;   // C string literal body
// numbers stay the table's own text (a reviver keeps the JSON token), so 2.0 is written 2.0 and -1 stays -1;
// a float the generator computes is written with a fraction (as a C++ double literal reads)
const flt = (v) => (Number.isInteger(v) ? v.toFixed(1) : String(v));

// a switch row's providers (patches/engine/sources.json) in its choice type's order (schema/auto/types.json, the one home)
function switchProviders(id) {
    const rd = (rel) => JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'));
    const sw = rd('patches/engine/sources.json').rows.find((x) => x.id === id && x.kind === 'switch') || fail(`impl ${id}: no switch row`);
    const mine = new Set(Object.values(sw.candidates).flatMap((c) => (c.impl ? [].concat(c.impl) : [])));
    const type = rd('schema/auto/types.json').types.find((x) => x.id === sw.choice) || fail(`impl ${id}: no type ${sw.choice}`);
    return { type: sw.choice, impls: type.impls.filter((m) => mine.has(m.provider)) };
}
const GATES = ['fg', 'vfg', 'sr', 'nr', 'flow'], SLICE = 32;
function coreTargets(r, val, words) {   // the core column: names are checked by the compiler (macro, offsetof), numbers here
    if (r.ctype !== 'int' || val.get(r.default) !== '-1') fail(`${r.field}: a core row is int, its default the Auto word = -1`);
    const vals = words.filter(([w]) => w !== r.default).map(([, v]) => Number(v));
    if (r.range) for (let v = Number(r.range[0]); v <= Number(r.range[1]); ++v) vals.push(v);
    return r.core.map((x) => {
        const shift = Number(x.shift), width = Number(x.width);
        if (!/^[A-Z_]+$/.test(x.bit) || !/^\w+$/.test(x.field) || !(shift >= 0 && width >= 1 && shift + width <= SLICE)) fail(`${r.field}: target ${x.bit}`);
        if (!(x.gate === null || GATES.includes(x.gate))) fail(`${r.field}: gate of ${x.bit}`);
        if (vals.some((v) => !Number.isInteger(v) || v < 0 || v >= 2 ** width)) fail(`${r.field}: a value does not fit ${x.field} [${shift}, ${width}]`);
        // a part slice shares its bit with siblings: it states the core default, so an unpinned sibling is sent and compared as unset
        const def = x.def === undefined ? undefined : Number(x.def);
        if (width < SLICE ? !(Number.isInteger(def) && def >= 0 && def < 2 ** width) : def !== undefined) fail(`${r.field}: def of ${x.bit}`);
        return { ...x, shift, width, def };
    });
}
function rows(t) {
    const kinds = t.kinds, seenF = new Set(), seenK = new Set(), seenO = new Set(), slices = new Map();
    return t.settings.map((r) => {
        if (r.impl) {   // words = Auto + the switch's providers (value 1 + index = the E-ABI pick); never typed by hand
            if (r.words || r.kind) fail(`${r.field}: an impl row takes its words from the switch`);
            const sw = switchProviders(r.impl);
            r = { ...r, implType: sw.type, providers: sw.impls.map((m) => m.provider), words: [['Auto', '-1'], ...sw.impls.map((m, i) => [m.native, String(i + 1)])] };
        }
        const f = r.field;
        if (seenF.has(f)) fail(`${f}: field twice`);
        if (!t.apply.includes(r.apply)) fail(`${f}: apply is one of ${t.apply.join(', ')}`);   // what a change of the row alone takes mid-stream
        if ((r.fills || []).some((m) => !/^(ext:[A-Z0-9_]+|[a-z]\w*)$/.test(m)) || (r.fills && r.core)) fail(`${f}: fills = core members or ext:<bit>, on a row without a core column`);
        seenF.add(f);
        if (!CTYPES.has(r.ctype) || !STORES.has(r.store)) fail(`${f}: ctype or store unknown`);
        if ((r.store === 'none') !== (r.key === '')) fail(`${f}: a key exactly when stored`);
        if (r.key && seenK.has(r.key.toLowerCase())) fail(`${f}: key twice`);
        seenK.add(r.key.toLowerCase());
        const k = 'kind' in r ? kinds[r.kind] : {};
        const words = r.words || k.words || [], own = r.aliases || k.aliases || [];
        const val = new Map(words), means = (w) => (val.has(w) ? w : (own.find(([a]) => a === w) || [])[1]);   // a word by name, through the row's aliases
        const aliases = [...own, ...t.onOff.filter(([a, to]) => means(to) !== undefined && means(a) === undefined).map(([a, to]) => [a, means(to)])];
        if (r.page !== undefined ? !/^no: \S/.test(r.page) : r.store === 'read') fail(`${f}: page is absent (on the app's page, which writes it) or "no: <why>" (a row the store only reads)`);
        if (r.list ? !(r.ctype === 'string' && r.store !== 'ini' && /^[a-z][A-Za-z]*$/.test(r.list)) : r.ctype === 'string' && r.store !== 'ini' && !r.page) fail(`${f}: a text row, and only that, names its list`);   // a text row on the app's page
        for (const w of Object.keys(r.say || {})) if (!val.has(w)) fail(`${f}: say names ${w}, no word of the row`);
        if (r.range && /float|double/.test(r.ctype) && !(Number(r.step) > 0)) fail(`${f}: a fraction has a step`);
        for (const [a, to] of aliases) if (!val.has(to) || val.has(a)) fail(`${f}: alias ${a} -> ${to}`);
        const rng = r.range, d = r.default, real = r.ctype === 'float' || r.ctype === 'double';
        let dv;
        if (val.has(d)) dv = val.get(d);
        else if (r.ctype !== 'string' && (rng || r.store === 'none')) {   // runtime-only rows carry no range: nothing is read
            const n = Number(d);
            if (d === '' || !Number.isFinite(n) || (!real && !Number.isInteger(n))) fail(`${f}: default ${d} is no number`);
            if (rng && !(Number(rng[0]) <= n && n <= Number(rng[1]))) fail(`${f}: default ${d} out of range`);
            dv = real ? flt(n) : String(n);
        } else fail(`${f}: default ${JSON.stringify(d)} is no word and no number in range`);
        if (r.ctype === 'string' && words.some(([w, v]) => v !== '' && v !== w)) fail(`${f}: a text word stands for none ("") or for itself`);
        if (r.ctype === 'string' && ![d, dv].every((s) => /^[\x20-\x7e]*$/.test(s)))   // Text<T>() widens byte by byte
            fail(`${f}: string default ${JSON.stringify(d)} -> ${JSON.stringify(dv)} is not printable ASCII`);
        for (const x of r.reach) if (!hostsOfRoutes(t).includes(x)) fail(`${f}: host ${x} unknown`);
        const core = r.core ? coreTargets(r, val, words) : [];
        for (const x of core) {   // rows sharing a core field own disjoint slices
            const bits = (2 ** x.width - 1) * 2 ** x.shift, had = slices.get(x.field) || 0;
            if (Number(BigInt(had) & BigInt(bits))) fail(`${f}: ${x.field} slice overlaps another row`);
            slices.set(x.field, had + bits);
        }
        // what a store takes beside the words: never shown, never written
        const pairs = (l, what) => (l || []).map(([w, to]) => (val.has(to) ? [w, val.get(to)] : fail(`${f}: ${what} ${w} -> ${to}`)));
        const typedOwn = r.reads || [], reads = [...typedOwn, ...t.onOff.flatMap(([a, to]) => (means(to) === undefined && means(a) === undefined ? typedOwn.filter(([w]) => w === to).map(([, v]) => [a, v]) : []))], m = r.mirror, b = r.before;
        for (const [w] of reads) if (val.has(w) || aliases.some(([a]) => a === w)) fail(`${f}: reads ${w}, a word of the row already`);
        if (m && (!m.key || seenK.has(m.key.toLowerCase()) || m.writes.length !== words.length || m.writes.some(([w]) => !val.has(w)))) fail(`${f}: mirror`);
        if (m) seenK.add(m.key.toLowerCase());
        if (b && !(val.has(b.word) && val.has(b.means) && Number(b.version) <= Number(t.version.value))) fail(`${f}: before`);
        if (r.maxLen && r.ctype !== 'string') fail(`${f}: maxLen is for text`);
        const option = r.option || (core.length ? r.key : '');   // a core row's option is its value name
        if (!/^[A-Za-z_]*$/.test(option) || (option && seenO.has(option.toLowerCase()))) fail(`${f}: option ${option}`);
        if (option) seenO.add(option.toLowerCase());
        const abi = r.abi || [];   // [word, code]: a word of the row, a code outside its range, each code once
        if (abi.some(([w, c]) => !val.has(w) || !/^-?\d+$/.test(c) || (rng && Number(rng[0]) <= Number(c) && Number(c) <= Number(rng[1]))) || new Set(abi.map(([, c]) => c)).size !== abi.length) fail(`${f}: abi`);
        const lv = r.levels;   // [word, engine level] for every word of the row, once each (kLevels_<field>)
        if (lv && (lv.length !== words.length || words.some(([w]) => lv.filter(([x, l]) => x === w && /^\d+$/.test(l)).length !== 1))) fail(`${f}: levels`);
        return { ...r, words, aliases, val, dv, rng, real, core, reads, option,
            mirror: m && { key: m.key, writes: m.writes.map(([w, o]) => [o, val.get(w)]), reads: pairs(m.reads, 'mirror'), alone: pairs(m.alone, 'mirror') },
            before: b && [b.version, val.get(b.word), val.get(b.means)] };
    });
}

// ---- the player routes (settings.json routes): what each does with a row, the one derivation for C++ and the app.
// state: '' = used, 'unused', 'caller' (the caller's own configuration decides), else the word the route fixes
const hostsOfRoutes = (t) => [...new Set(t.routes.flatMap((r) => r.hosts))];
const camel = (id) => id.split('_').map((x) => x[0].toUpperCase() + x.slice(1)).join('');
function routes(t, R = rows(t)) {
    const byField = new Map(R.map((x) => [x.field, x])), stages = Object.keys(t.stages), seen = new Set();
    const stageOf = new Map(Object.entries(t.stages).flatMap(([st, l]) => l.map((f) => [f, st])));
    return t.routes.map((r) => {
        const { forces = {}, caller = [], holds = [], defaults = {}, byOption = [], keeps = {} } = r, has = (st) => r.stages.includes(st);
        if (!/^[a-z_]+$/.test(r.id) || seen.has(r.id) || !/^[a-z_]+$/.test(r.engine) || !('stages' in r) === !('rows' in r)) fail(`route ${r.id}: id twice, engine, or not one of stages / rows`);
        if (!t.apply.includes(r.apply)) fail(`route ${r.id}: apply is one of ${t.apply.join(', ')}`);   // the most it takes without a restart
        seen.add(r.id);
        for (const f of [...stageOf.keys(), ...caller, ...(r.rows || []), ...Object.keys(forces)]) if (!byField.has(f)) fail(`route ${r.id}: row ${f} unknown`);
        for (const [f, w] of Object.entries(forces)) if (!byField.get(f).val.has(w)) fail(`route ${r.id}: ${f} has no word ${w}`);
        for (const [f, w] of Object.entries(defaults)) if (!byField.has(f) || ![...byField.get(f).val.keys(), ...byField.get(f).reads.map(([x]) => x)].includes(w)) fail(`route ${r.id}: default ${f} = ${w}`);
        for (const [w, l] of Object.entries(keeps)) for (const f of l) if (!/^\w+$/.test(w) || !r.rows || !r.rows.includes(f) || !byField.get(f).option || Object.values(keeps).flat().indexOf(f) !== Object.values(keeps).flat().lastIndexOf(f)) fail(`route ${r.id}: keeps ${w}: ${f} is a row of the route with an option, once`);
        for (const f of byOption) if (!byField.has(f) || !byField.get(f).option || !r.rows || r.rows.includes(f)) fail(`route ${r.id}: byOption ${f} needs an option and may not stand in rows`);
        for (const x of [...holds.filter((h) => !t.holds.includes(h)), ...(r.stages || []).filter((st) => st === 'none' || !stages.includes(st))]) fail(`route ${r.id}: ${x} unknown`);
        const used = (x) => (r.rows ? r.rows.includes(x.field)
            : x.core.length ? has('core') && x.core.some((g) => !stages.includes(g.gate) || has(g.gate)) : !stageOf.has(x.field) || has(stageOf.get(x.field)));
        const state = (x) => (x.field in forces ? forces[x.field] : caller.includes(x.field) ? 'caller' : used(x) ? '' : 'unused');
        return { ...r, stages: r.stages || [], forces, caller, holds, defaults, byOption, keeps: new Map(Object.entries(keeps).flatMap(([w, l]) => l.map((f) => [f, w]))), state, name: 'kRoute' + camel(r.id) };
    });
}
// the app's tabs (schema/layout.json): every setting the app can offer stands in one place exactly once (a tab or a block);
// the row itself says when it cannot: its page column, "no: <why>"
const layoutJson = () => JSON.parse(fs.readFileSync(path.join(root, 'schema/layout.json'), 'utf8'));
function layout(l, R, all) {
    const left = new Set(R.map((x) => x.key)), ids = new Set();
    const place = (k) => { if (!left.delete(k)) fail(`layout: ${k} ${all.some((x) => x.key === k) ? 'stands twice, or its row cannot be offered' : 'is no stored setting'}`); };
    for (const t of l.tabs) {
        if (!/^[a-z]+$/.test(t.id) || ids.has(t.id) || !t.label || !t.cards.some((x) => x.rows.length)) fail(`layout: tab ${t.id}: id twice, no label or nothing in it`);
        ids.add(t.id);
        for (const x of t.cards) {
            if (x.fold && !x.label) fail(`layout: ${t.id}: a fold has a label`);
            for (const r of x.rows) if (typeof r === 'string') { place(r); const s = R.find((y) => y.key === r); if (!s.label || !s.tip) fail(`layout: ${r} has no label or no tip`); } else {
                if (!fs.existsSync(path.join(root, 'app/ui', r.block + '.js'))) fail(`layout: block ${r.block} has no page script`);
                r.holds.forEach(place);
            }
        }
    }
    if (left.size) fail(`layout: in no tab: ${[...left].join(', ')}`);
    return l.tabs;
}
// the app's view: per route only the stored rows it does not take from the user; per row what the host's table does not carry
// (players = those with no route that takes it); the tabs
// what a row needs to have an effect (enabledIf, after those of its gates): a setting the page offers, earlier in the table (so no
// two rows can grey each other), by its words, and one every route that takes the row takes too (else the row works without it there)
function needs(x, t, R, P, tabs) {
    const offered = tabs.flatMap((tab) => tab.cards.flatMap((k) => k.rows)), gates = x.core.map((g) => t.gates[g.gate]);
    return Object.entries({ ...(gates.every(Boolean) ? Object.assign({}, ...gates) : {}), ...x.enabledIf }).map(([f, cond]) => {
        const p = R.find((y) => y.field === f), [[op, words], more] = Object.entries(cond), bad = (why) => fail(`${x.field}: enabledIf ${f}: ${why}`);
        if (!p || !offered.includes(p.key) || R.indexOf(p) >= R.indexOf(x)) bad('no earlier row of the page');
        if (more || !['is', 'not'].includes(op) || !words.length || words.some((w) => !p.words.some(([v]) => v === w))) bad('is or not, with words of that row');
        const r = P.find((y) => !y.state(x) && y.state(p)); if (r) bad(`route ${r.id} takes the row without it`);
        return { key: p.key, [op]: words };
    });
}
function genSettingsJs(t, l = layoutJson()) {
    const all = rows(t).filter((x) => x.key && x.store !== 'ini'), R = all.filter((x) => !x.page), P = routes(t), tabs = layout(l, R, all);
    for (const x of hostsOfRoutes(t)) if (!t.hosts[x] || !t.hosts[x].name) fail(`host ${x} has no name`);
    const of = (x) => { const n = needs(x, t, R, P, tabs); return { notIn: hostsOfRoutes(t).filter((o) => !P.some((r) => r.hosts.includes(o) && !r.state(x))).map((o) => t.hosts[o].name),
        ...(x.say ? { say: x.say } : {}), ...(x.unit ? { unit: x.unit } : {}), ...(x.rng ? { step: Number(x.step || 1) } : {}), ...(n.length ? { needs: n } : {}) }; };
    const texts = R.map((x) => `    ${JSON.stringify(x.key)}:${JSON.stringify(of(x))}`);
    const lines = P.map((r) => {
        const st = R.map((x) => [x.key, r.state(x)]).filter(([, v]) => v), of = (w) => st.filter(([, v]) => v === w).map(([k]) => k);
        return '    ' + JSON.stringify({ id: r.id, label: r.label, engine: r.engine, hosts: r.hosts, unused: of('unused'), caller: of('caller'),
            fixed: Object.fromEntries(st.filter(([, v]) => v !== 'unused' && v !== 'caller')) });
    });
    return jsFile(SHEAD, 'pm_settings.js', 'PmSettings', 'PmSettings.routes, .rows (by registry value name), .tabs', `{ routes: [\n${lines.join(',\n')}\n], rows: {\n${texts.join(',\n')}\n}, tabs: [\n${tabs.map((x) => '    ' + JSON.stringify(x)).join(',\n')}\n] }`);
}

function genSettings(t) {
    const R = rows(t), P = routes(t, R), engines = [...new Set(P.map((r) => r.engine))];
    // the rows with a member in pm::Settings: all but those only Kodi's routes take (the add-on keeps them, Kodi stores them)
    const kodiOnly = (x) => x.kodi && P.every((r) => r.state(x) === 'unused' || String(r.hosts) === 'kodi'), M = R.filter((x) => !kodiOnly(x));
    for (const x of R) if (kodiOnly(x) && x.store !== 'none') fail(`${x.field}: a row only Kodi takes is stored by Kodi (store none)`);
    const L = [`// ${SHEAD}`, '#pragma once', '', 'namespace pm { namespace settings {', ''];
    const bits = (p, l) => l.forEach((x, i) => L.push(`inline constexpr unsigned ${p}_${x} = 1u << ${i};`));
    const mask = (p, l) => l.map((x) => `${p}_${x}`).join(' | ') || '0u';
    bits('kHost', hostsOfRoutes(t)); bits('kEngine', engines); bits('kStage', Object.keys(t.stages).filter((x) => x !== 'none')); bits('kHold', t.holds);
    // the apply words, cheapest first (settings.json apply)
    const ap = (w) => 'Apply::' + w[0].toUpperCase() + w.slice(1);
    L.push(`enum class Apply { ${t.apply.map((w) => ap(w).slice(7)).join(', ')} };   // what a change takes mid-stream, cheapest first`);
    const lists = [...new Set(R.map((x) => x.list).filter(Boolean))], listName = (x) => 'List::' + (x.list ? x.list[0].toUpperCase() + x.list.slice(1) : 'None');
    L.push('', `enum class List { None, ${lists.map((x) => x[0].toUpperCase() + x.slice(1)).join(', ')} };   // where a text row's words come from, beside the table's own`);
    L.push('struct Word { const char* word; double v; const char* means; const char* say = nullptr; };   // means = the canonical word an alias stands for; say = what a person reads for a canonical word (the row\'s say; nullptr: the word)',
        '// a second value name older builds read and write (stored.h): writes = the old word per value, reads = the old words,',
        '// the last nAll - nReads of them only where the row itself has no value', 'struct Mirror { const char* key; const Word* writes; int nWrites; const Word* reads; int nReads, nAll; };',
        'struct Before { int version; double v, means; };   // a value stored under an older SettingsVersion stands for another one',
        'struct Desc {', '    const char* field; const char* key; const char* ctype; const char* store;',
        '    const char* option; // the name a player option or plugin argument gives it by ("": none), read over the stored value (stored.h Over)',
        '    const Word* words; int nWords; bool ranged; double lo, hi;', '    const Word* typed; int nTyped;   // the words only a store typed by hand takes: a list of their own, so no option or page finds them',
        '    bool pin;           // a core row: its default is kept as no value, and any legal number is read (core_wire.h Parse)',
        '    int maxLen;         // text: the most characters (0: no limit)', '    const Before* before; const Mirror* mirror;',
        '    const char* def; unsigned reach; const char* label; const char* tip;',
        '    unsigned engines;   // the engines of those routes', '    unsigned routes;    // the routes that take the row from the user (bit = pm::RouteId)', '    List list;',
        '    bool page;          // on the app\'s page (the row\'s page column: absent = yes)', '};',
        `inline constexpr const char* kVersionKey = "${c(t.version.key)}";`,
        `inline constexpr const char* kVersion = "${c(t.version.value)}";`,
        '// other spellings a store typed by hand takes: word stands for means, on every row that has that word and not the spelling',
        'struct Spelling { const char* word; const char* means; };', `inline constexpr Spelling kTyped[] = { ${t.typed.map(([w, m]) => (t.onOff.some(([a]) => a === w) ? fail(`typed ${w}: an onOff spelling, kept there only`) : `{"${c(w)}", "${c(m)}"}`)).join(', ')} };`, '');
    for (const x of R) {
        const num = (v) => (x.ctype === 'string' ? (v === '' ? '0' : '1') : v);   // a text word stands for none (0) or for itself (1)
        const ws = [...x.words.map(([w, v]) => `{"${c(w)}", ${num(v)}, nullptr${x.say && x.say[w] !== undefined ? `, "${c(x.say[w])}"` : ''}}`),
            ...x.aliases.map(([a, to]) => `{"${c(a)}", ${num(x.val.get(to))}, "${c(to)}"}`)];
        const plain = (l) => l.map(([w, v]) => `{"${c(w)}", ${v}, nullptr}`);
        if (ws.length) L.push(`inline constexpr Word kWords_${x.field}[] = { ${ws.join(', ')} };`);
        if (x.reads.length) L.push(`inline constexpr Word kTyped_${x.field}[] = { ${plain(x.reads).join(', ')} };`);
        if (x.before) L.push(`inline constexpr Before kBefore_${x.field} = { ${x.before.join(', ')} };`);
        const m = x.mirror;
        if (m) L.push(`inline constexpr Word kWrites_${x.field}[] = { ${plain(m.writes).join(', ')} }, kReads_${x.field}[] = { ${plain([...m.reads, ...m.alone]).join(', ')} };`,
            `inline constexpr Mirror kMirror_${x.field} = { "${c(m.key)}", kWrites_${x.field}, ${m.writes.length}, kReads_${x.field}, ${m.reads.length}, ${m.reads.length + m.alone.length} };`);
    }
    L.push('', '// a string member value from a narrow literal, for std::string and std::wstring alike (ASCII ids)',
        'template <class T, unsigned N> T Text(const char (&v)[N]) { return T(v, v + N - 1); }');
    L.push('', 'inline constexpr Desc kTable[] = {');
    for (const x of R) {
        const n = x.words.length + x.aliases.length, [lo, hi] = x.rng || ['0', '0'];
        const takes = P.map((r) => !r.state(x)), on = engines.filter((e) => P.some((r, i) => takes[i] && r.engine === e));
        L.push(`    {"${x.field}", "${c(x.key)}", "${x.ctype}", "${x.store}", "${c(x.option)}", ${n ? 'kWords_' + x.field : 'nullptr'}, ${n}, `
            + `${x.rng ? 'true' : 'false'}, ${lo}, ${hi}, ${x.reads.length ? 'kTyped_' + x.field : 'nullptr'}, ${x.reads.length}, ${x.core.length > 0}, ${x.maxLen || 0}, `
            + `${x.before ? '&kBefore_' + x.field : 'nullptr'}, ${x.mirror ? '&kMirror_' + x.field : 'nullptr'}, "${c(x.default)}", `
            + `${mask('kHost', x.reach)}, "${c(x.label)}", "${c(x.tip)}", ${mask('kEngine', on)}, 0x${takes.reduce((m, v, i) => m + (v ? 2 ** i : 0), 0).toString(16)}u, ${listName(x)}, ${!x.page}},`);
    }
    L.push('};', `inline constexpr int kCount = ${R.length};`, `inline constexpr Apply kApply[kCount] = { ${R.map((x) => ap(x.apply)).join(', ')} };   // per row (its apply column)`, '',
        '// each field\'s row in kTable (kRow_<field>): the one handle from a field to its row, for single-row callers and the Kodi table',
        ...R.reduce((l, x, i) => (i % 8 ? l[l.length - 1].push(`kRow_${x.field}`) : l.push([`kRow_${x.field}`]), l), []).map((g, i, all) => `${i ? '    ' : 'enum : int { '}${g.join(', ')}${i < all.length - 1 ? ',' : ', kRowEnd };'}`),
        'static_assert(kRowEnd == kCount);', '');
    const K = R.filter((x) => x.kodi).map((x) => ({ x, ...kodiOf(x) }));
    L.push("// the Kodi add-on's own settings (the kodi column, as settings.xml): its id, the row, the integer Kodi saves for its default, and each",
        "// option's saved integer with the row's word it stands for; the engines' C interface integers of a row (the abi column, kAbi_<field>)", 'struct Code { int saved; const char* word; };',
        'struct KodiRow { const char* id; int row; int def; const Code* codes; int nCodes; };', 'struct Abi { int row; const Code* codes; int nCodes; };',
        ...K.filter((k) => k.codes.length).map(({ x, codes }) => `inline constexpr Code kKodiCodes_${x.field}[] = { ${codes.map(([s, w]) => `{${s}, "${c(w)}"}`).join(', ')} };`),
        ...R.filter((x) => x.abi).flatMap((x) => [`inline constexpr Code kAbiCodes_${x.field}[] = { ${x.abi.map(([w, s]) => `{${s}, "${c(w)}"}`).join(', ')} };`,
            `inline constexpr Abi kAbi_${x.field} = { kRow_${x.field}, kAbiCodes_${x.field}, ${x.abi.length} };`]),
        ...R.filter((x) => x.levels).map((x) => `inline constexpr Code kLevels_${x.field}[] = { ${x.levels.map(([w, l]) => `{${l}, "${c(w)}"}`).join(', ')} };   // the engine level of each word`),
        ...K.map(({ x, def, codes }) => `inline constexpr KodiRow kKodi_${x.field} = { "${x.kodi.id}", kRow_${x.field}, ${def}, ${codes.length ? 'kKodiCodes_' + x.field : 'nullptr'}, ${codes.length} };`),
        `inline constexpr const KodiRow* kKodi[] = { ${K.map(({ x }) => '&kKodi_' + x.field).join(', ')} };`, '');

    const val = (x, poison) => {
        const f = x.field, v = x.dv;
        if (x.ctype === 'string') return `Text<decltype(s.${f})>("${poison ? '\\x01poison' : c(v)}")`;
        if (x.ctype === 'bool') return `${poison ? '!' : ''}decltype(s.${f})(${v})`;
        if (x.real) return `decltype(s.${f})(${poison ? flt(Number(v) + 1000.5) : v})`;
        return `decltype(s.${f})(${Math.trunc(Number(v)) + (poison ? 1000 : 0)})`;
    };
    L.push('// sets every member to its default', 'template <class S> void ApplyDefaults(S& s)', '{', ...M.map((x) => `    s.${x.field} = ${val(x, false)};`), '}');
    const off = (x) => (x.ctype === 'string' ? val(x, true) : x.ctype === 'bool' ? `!s.${x.field}`
        : x.real ? `decltype(s.${x.field})(s.${x.field} + kPoisonReal)` : `decltype(s.${x.field})(int(s.${x.field}) + kPoison)`);
    L.push('// sets every member to a value no default has (the contract\'s start): each default moved by kPoison',
        'inline constexpr int kPoison = 1000;', 'inline constexpr double kPoisonReal = 1000.5;',
        'template <class S> void Poison(S& s)', '{', '    ApplyDefaults(s);', ...M.map((x) => `    s.${x.field} = ${off(x)};`), '}');
    L.push('// f(the member of row i [, the same member of each of o]): the one way from a row to its member (a row without one: f is not called)', 'template <class S, class F, class... O> void Visit(S& s, int i, F&& f, O&... o)', '{',
        '    const auto row = [&](auto&... m) { if (i-- == 0) { if constexpr (sizeof...(m) > 0) f(m...); } };',
        ...R.map((x) => (M.includes(x) ? `    row(s.${x.field}, o.${x.field}...);` : `    row();   // ${x.field}: no member`)), '}');
    L.push('// how many members differ between a and b', 'template <class S> int Diffs(const S& a, const S& b)', '{', '    return 0',
        ...M.map((x) => `        + int(!(a.${x.field} == b.${x.field}))`));
    L[L.length - 1] += ';';
    L.push('}', `inline constexpr int kMemberCount = ${M.length};`,
        '// compiles only when S has exactly kMemberCount members (a member the table lacks, or a row the struct lacks, fails here)',
        'template <class S> void BindAll(S& s)', '{',
        `    [[maybe_unused]] auto& [${M.map((_, i) => 'm' + i).join(', ')}] = s;`, '}', '', '}  // namespace settings', '',
        '// ---- the player routes (schema/settings.json routes): host x engine', `enum RouteId { ${P.map((r) => r.name).join(', ')}, kRouteCount };`,
        'struct Route {', '    const char* id; const char* label; const char* engine;', '    unsigned stages;      // settings::kStage_*: what a pushcore route runs (0: another engine)',
        '    unsigned holds;       // settings::kHold_*: the Auto words it cannot take yet', '    bool callerTarget;    // the output size is the caller\'s, not the UpscaleTarget row\'s',
        '    int forces;           // how many rows ForRoute fixes', '};', 'inline constexpr Route kRoutes[kRouteCount] = {',
        ...P.map((r) => `    {"${c(r.id)}", "${c(r.label)}", "${r.engine}", ${mask('settings::kStage', r.stages)}, ${mask('settings::kHold', r.holds)}, ${r.caller.includes('target')}, ${Object.keys(r.forces).length}},`), '};',
        `inline constexpr settings::Apply kRouteApply[kRouteCount] = { ${P.map((r) => 'settings::' + ap(r.apply)).join(', ')} };   // per route: the most it takes without a restart (stream: restart only)`,
        '// the route\'s settings: its fixed words over the user\'s (an in-memory copy; the store is never written)', 'template <class S> S ForRoute(S s, RouteId r)', '{', '    switch (r) {',
        ...P.filter((r) => Object.keys(r.forces).length).map((r) => `    case ${r.name}: ${R.filter((x) => x.field in r.forces).map((x) => `s.${x.field} = decltype(s.${x.field})(${x.val.get(r.forces[x.field])});`).join(' ')} break;`),
        '    default: break;', '    }', '    return s;', '}',
        '// what a route itself says of a row (routes[].defaults, routes[].byOption, routes[].keeps). word: its own default where nothing is stored, as a store',
        '// typed by hand takes it (nullptr: the row\'s). byOption: the route takes the row from its option alone, the stored value is not its own',
        '// keeps: the option text that means not given there (nullptr: none)', 'struct RouteRow { RouteId route; int row; const char* word; bool byOption; const char* keeps; };', 'inline constexpr RouteRow kRouteRows[] = {',
        ...P.flatMap((r) => [...new Set([...Object.keys(r.defaults), ...r.byOption, ...r.keeps.keys()])].map((f) => `    {${r.name}, ${R.findIndex((x) => x.field === f)}, ${f in r.defaults ? `"${c(r.defaults[f])}"` : 'nullptr'}, ${r.byOption.includes(f)}, ${r.keeps.has(f) ? `"${c(r.keeps.get(f))}"` : 'nullptr'}},`)), '};', '', '}  // namespace pm', '');
    return L.join('\n');
}

// ---- the settings -> core wire table (the rows with a `core` column, WIRE-A1 design s2): logic/settings/core_wire_table.h.
// Pure data for logic/settings/core_wire.h: each row's settings descriptor index, member and targets (E-ABI bit, field
// offset, slice, gate; live = the row's apply is live); an impl row also names its switch type and providers (checked against the core's kImplSlots).
const WHEAD = head('schema/settings.json (core column)', 'the JSON');
function genCoreWire(t) {
    const R = rows(t), C = R.map((x, i) => ({ ...x, desc: i })).filter((x) => x.core.length);
    const L = [`// ${WHEAD}`, '#pragma once', '#include <cstddef>', '#include <cstdint>', '#include <cstring>', '#include "eabi_gates.h"', '',
        'namespace pm { namespace wire {', '',
        'using Gate = pushmpc::eabi::Gate;   // the run fact a target needs (None: always); the core gates with the same table',
        'struct Target { uint32_t bit; size_t offset; uint32_t shift, mask; Gate gate; bool live; int64_t def; };   // mask = the slice, in place; def = the core default of the slice (core column "def"), -1 = none',
        'struct Row { int desc; const Target* targets; int nTargets; const char* implType; const char* const* providers; int nProviders; };', ''];
    const gate = (g) => 'Gate::' + (g ? g[0].toUpperCase() + g.slice(1) : 'None');
    for (const x of C) {
        L.push(`inline constexpr Target kTargets_${x.field}[] = { ${x.core.map((g) => `{PUSHCORE_EXT_${g.bit}, offsetof(PushCoreSettings, ${g.field}), ${g.shift}, `
            + `0x${(((2 ** g.width) - 1) * 2 ** g.shift).toString(16)}u, ${gate(g.gate)}, ${x.apply === 'live'}, ${g.def ?? -1}}`).join(', ')} };`);
        if (x.providers) L.push(`inline constexpr const char* kProviders_${x.field}[] = { ${x.providers.map((p) => `"${c(p)}"`).join(', ')} };`);
    }
    L.push('', 'inline constexpr Row kRows[] = {', ...C.map((x) => `    {${x.desc}, kTargets_${x.field}, ${x.core.length}, `
        + (x.providers ? `"${c(x.implType)}", kProviders_${x.field}, ${x.providers.length}},` : 'nullptr, nullptr, 0},')), '};',
        `inline constexpr int kRowCount = ${C.length};`,
        '// the settings member of each row (S = pm::Settings; a template keeps this header free of the filter)',
        `template <class S> inline constexpr int S::* kMembers[kRowCount] = { ${C.map((x) => '&S::' + x.field).join(', ')} };`,
        '// the live rows\' fills (settings.json fills, apply live): the members and extension bits setSettings alone takes', 'inline void CopyLiveFills(PushCoreSettings& to, const PushCoreSettings& from)', '{',
        ...R.filter((x) => x.apply === 'live').flatMap((x) => x.fills || []).map((m) => (m.startsWith('ext:') ? `    to.extMask = (to.extMask & ~uint32_t(PUSHCORE_EXT_${m.slice(4)})) | (from.extMask & PUSHCORE_EXT_${m.slice(4)});`
            : `    std::memcpy(&to.${m}, &from.${m}, sizeof(to.${m}));`)), '}',
        '', '} }  // namespace pm::wire', '');
    return L.join('\n');
}

// the same targets' gates for the core (logic/settings/eabi_gates.h, read by eabi::Resolve): per slice, since one E-ABI
// field can carry slices of different gates (implPick: FG picks + the NIS pick on SR)
function genEabiGates(t) {
    const C = rows(t).filter((x) => x.core.length), gate = (g) => 'Gate::' + (g ? g[0].toUpperCase() + g.slice(1) : 'None');
    return [`// ${WHEAD}`, '#pragma once', '#include <cstddef>', '#include <cstdint>', '#include "../../engine/include/pushmpc/pushcore_abi.h"', '',
        'namespace pushmpc::eabi {', '',
        'enum class Gate : uint8_t { None, Fg, Vfg, Sr, Nr, Flow, Count };   // the graph fact a slice needs (None: always)',
        'struct GateSlice { uint32_t bit; size_t offset; uint32_t mask; Gate gate; };',
        'inline constexpr GateSlice kGateSlices[] = {',
        ...C.flatMap((x) => x.core.map((g) => `    {PUSHCORE_EXT_${g.bit}, offsetof(PushCoreSettings, ${g.field}), `
            + `0x${(((2 ** g.width) - 1) * 2 ** g.shift).toString(16)}u, ${gate(g.gate)}},   // ${x.field}`)),
        '};', '', '}  // namespace pushmpc::eabi', ''].join('\n');
}

// ---- Auto policy data (schema/auto/types.json + schema/auto/policy/*.json, ARC1 2.2 amendment: built-in presets are run-time
// data), embedded as exact bytes. The run-time parser (logic/auto/policy.h) reads the embedded copy and a user's file through
// the SAME path; validation lives there once (tests/contract/policy.cpp runs it on every embedded file).
const POLHEAD = head('schema/auto/', 'the JSON files');

function inputs() {
    const dir = path.join(root, 'schema/auto/policy');
    const pol = fs.readdirSync(dir).filter((f) => f.endsWith('.json')).sort();   // a fixed file order only; the menus' order is each file's "menuOrder"
    return [['types', 'schema/auto/types.json'], ...pol.map((f) => [f.slice(0, -5), 'schema/auto/policy/' + f])];
}

// one short literal per line (MSVC caps a single literal near 16 KB; adjacent literals join)
const lit = (s) => '"' + cEsc(s) + '\\n"';

// S8b W2: the binary's one version home, carried into the logic side (which may not include the filter's header)
const binaryVersion = () => (/#define PUSHMPC_VERSION_STR "([^"]+)"/.exec(fs.readFileSync(path.join(root, 'routes/dshow/src/version.h'), 'utf8')) || fail('routes/dshow/src/version.h: no PUSHMPC_VERSION_STR'))[1];
function genPolicy() {
    const L = [`// ${POLHEAD}`, '#pragma once', '', 'namespace pm { namespace policy { namespace builtin {', '',
        'struct File { const char* id; const char* bytes; };   // id "types" = types.json; others = a built-in preset', '',
        `inline constexpr const char* kBinaryVersion = "${binaryVersion()}";   // this binary's version (routes/dshow/src/version.h): the files are read with it`, '',
        'inline constexpr File kFiles[] = {'];
    for (const [id, rel] of inputs()) {
        const text = fs.readFileSync(path.join(root, rel), 'utf8');
        if (text.includes('\r')) throw new Error(`${rel}: CR found (files are LF)`);
        if (!text.endsWith('\n')) throw new Error(`${rel}: no final newline`);
        JSON.parse(text);   // well-formed only; every other rule is policy.h's
        L.push(`    {"${id}",`);
        for (const line of text.slice(0, -1).split('\n')) L.push('        ' + lit(line));
        L.push('    },');
    }
    L.push('};', '', '} } }  // namespace pm::policy::builtin', '');
    return L.join('\n');
}

// ---- the tables inside a hand-written Lua file: each stands between two marker lines, everything else there is the file's own.
// scripts (settings.json) = the script options mpv.conf may set, per file; colour.json = mpv's colour names -> H.273 codes
const luaVal = (v) => (typeof v === 'string' ? `"${cEsc(v)}"` : /^-?\d+$/.test(v.source) ? v.source : fail(`Lua value ${JSON.stringify(v)}`));
const luaTable = (name, o) => `local ${name} = {\n${Object.entries(o).map(([k, v]) => `    ["${cEsc(k)}"] = ${luaVal(v)},`).join('\n')}\n}`;
function spliceLua(text, rel, src, tables) {
    const open = `-- ${head(src, 'the JSON')}`, close = '-- end of the generated tables';
    const [before, ...rest] = text.split(`${open}\n`), end = (rest[0] || '').indexOf(`${close}\n`);
    if (rest.length !== 1 || end < 0 || rest[0].slice(0, end).includes('-- GENERATED')) fail(`${rel}: the marker lines of ${src} must stand there once each`);
    return `${before}${open}\n${Object.entries(tables).map(([n, o]) => luaTable(n, o)).join('\n')}\n${rest[0].slice(end)}`;
}
function genLua() {
    const rd = (rel) => JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'), (k, v, ctx) => (typeof v === 'number' ? { source: ctx.source } : v));
    const out = {}, colour = rd('schema/colour.json');
    const put = (rel, src, tables) => { out[rel] = spliceLua(out[rel] ?? fs.readFileSync(path.join(root, rel), 'utf8'), rel, src, tables); };
    for (const [rel, opts] of Object.entries(rd('schema/settings.json').scripts)) put(rel, 'schema/settings.json', { opts });
    for (const rel of colour.files) put(rel, 'schema/colour.json', colour.tables);
    return out;
}

// ---- Kodi's settings page (settings.json kodi: its groups of rows; each row's kodi column: id, level, caption and help string ids, options).
// kodiOf: the integers Kodi saves for a row (its default, each option's): the one source of settings.xml and of the add-on's reader (kKodi_<field>).
// An option's integer is the kodi column's own code of its word (codes: the integer Kodi has saved for it, kept when the row's value
// moved), else the row's abi code (the engines' integer), else the word's value. lo: the smallest integer a number row's page takes.
function kodiOf(r) {
    const c = r.kodi, def = c.default ?? r.default, num = (w) => r.rng && Number(r.rng[0]) <= Number(w) && Number(w) <= Number(r.rng[1]);
    const own = new Map(c.codes || []), abi = new Map(r.abi || []);
    const code = ([, w]) => own.get(w) ?? abi.get(w) ?? (r.val.has(w) ? r.val.get(w) : num(w) ? w : fail(`kodi ${c.id}: ${w} is no word of ${r.field}`));
    if ((c.codes || []).some(([w]) => !r.val.has(w))) fail(`kodi ${c.id}: codes`);
    const d = !c.options || c.options.find(([, w]) => w === def) || fail(`kodi ${c.id}: the default ${def} is not offered`);
    const lo = r.rng && Math.min(Number(r.rng[0]), ...r.words.map(([w, v]) => Number(own.get(w) ?? v)));
    return { def: c.options ? code(d) : r.ctype === 'bool' ? (r.val.get(def) === '1' ? '1' : '0') : own.get(def) ?? r.val.get(def) ?? def, lo,
        codes: c.options ? c.options.map((o) => [code(o), o[1]]) : (c.codes || []).map(([w, s]) => [s, w]) };
}
function genKodiXml(t, R = rows(t)) {
    const k = t.kodi, by = new Map(R.map((x) => [x.field, x])), ids = new Set(), I = (n) => ' '.repeat(n);
    const L = ['<?xml version="1.0" encoding="utf-8" standalone="yes"?>', '<settings version="1">', `${I(2)}<section id="${k.section}">`, `${I(4)}<category id="${k.category[0]}" label="${k.category[1]}">`];
    const placed = k.groups.flatMap(([, , l]) => l);
    for (const r of R) if (!r.kodi !== !placed.includes(r.field) || placed.indexOf(r.field) !== placed.lastIndexOf(r.field)) fail(`kodi: ${r.field} has a kodi column exactly when it stands in one group, once`);
    for (const [gid, glabel, fields] of k.groups) {
        L.push(`${I(6)}<group id="${gid}"${glabel === null ? '' : ` label="${glabel}"`}>`);
        for (const r of fields.map((f) => by.get(f) || fail(`kodi: row ${f} unknown`))) {
            const c = r.kodi, { def, codes, lo } = kodiOf(r);
            if (!/^[a-z0-9]+$/.test(c.id) || ids.has(c.id)) fail(`kodi: id ${c.id}`);
            ids.add(c.id);
            const type = r.ctype === 'bool' ? 'boolean' : 'integer', S = [];
            if (c.options) S.push(`${I(10)}<default>${def}</default>`, `${I(10)}<constraints>`, `${I(12)}<options>`,
                ...c.options.map((o, i) => `${I(14)}<option label="${o[0]}">${codes[i][0]}</option>`), `${I(12)}</options>`, `${I(10)}</constraints>`, `${I(10)}<control type="list" format="string"/>`);
            else if (type === 'boolean') S.push(`${I(10)}<default>${def === '1'}</default>`, `${I(10)}<control type="toggle"/>`);
            else if (r.rng) S.push(`${I(10)}<default>${def}</default>`, `${I(10)}<constraints>`, `${I(12)}<minimum>${lo}</minimum>`,
                `${I(12)}<step>1</step>`, `${I(12)}<maximum>${r.rng[1]}</maximum>`, `${I(10)}</constraints>`, `${I(10)}<control type="edit" format="integer"/>`);
            else fail(`kodi ${c.id}: a number row without a range or options`);
            L.push(`${I(8)}<setting id="${c.id}" type="${type}" label="${c.label}" help="${c.help}">`, `${I(10)}<level>${c.level}</level>`, ...S, `${I(8)}</setting>`);
        }
        L.push(`${I(6)}</group>`);
    }
    L.push(`${I(4)}</category>`, `${I(2)}</section>`, '</settings>', '');
    return L.join('\n');
}

// the abi column for C and for the engines' compares (pm_engine.h, pushmpc_vlc.c, the backends): PM_<OPTION>_<WORD>, the codes of kAbi_<field>
function genSettingsAbi(t) {
    const R = rows(t).filter((x) => x.abi);
    if (R.some((x) => !x.option)) fail('abi: a row without an option');
    return [`/* ${head('schema/settings.json (abi column)', 'the JSON')} */`, '#ifndef PM_SETTINGS_ABI_H', '#define PM_SETTINGS_ABI_H',
        "/* the integer the engines' C interfaces carry for a row's word; C++ maps them both ways with core_wire.h FromAbi / ToAbi */",
        ...R.flatMap((x) => x.abi.map(([w, s]) => `#define PM_${x.option.toUpperCase()}_${w.toUpperCase()} ${s}`)), '#endif', ''].join('\n');
}

// the GPU family table (schema/gpu.json): the core's rows (included by caps.h after its GpuFamily enum) and Setup's (rows + Get-GpuFamily)
const GHEAD = head('schema/gpu.json', 'gpu.json');
function gpuTable() {
    const g = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')), ids = g.families.map((f) => f.id);
    const fam = (id) => (ids.includes(id) ? id : fail(`gpu.json: unknown family ${id}`)), name = (id) => g.families[ids.indexOf(fam(id))].name;
    if (g.names.some((r) => r.keys.length > 3)) fail('gpu.json: a names row holds at most 3 keys');
    const first = [...Array(10).keys()].map((d) => (g.rx.first[d] ? fam(g.rx.first[d]) : 'kFamUnknown'));
    const h = [`// ${GHEAD}`, '// The one GPU family table: adapter PCI vendor id + name -> family (rules in schema/gpu.json). Included by caps.h after',
        '// its GpuFamily enum (= PUSHCORE_FAMILY_*): FamilyOf, FamilyRow (name, HLX FSR 4, XeSS, ZLUDA VSR, DLSS-G port, HelixSR FG), ChipOf and HardwareGpu read it;',
        '// Setup reads scripts/pm_gpu.ps1.',
        '#pragma once', '', 'namespace gpu {', ...ids.map((id, i) => `static_assert(${id} == ${i});`),
        'struct Family { const wchar_t* name; int hlxFsr4; bool xess, zludaVsr; const wchar_t* dlssgPort; bool hlxFg; };', 'inline constexpr Family kFamilies[] = {   // index = GpuFamily',
        ...g.families.map((f) => `    { L"${cEsc(f.name)}", ${f.hlxFsr4 || 0}, ${!!f.xess}, ${!!f.zludaVsr}, L"${cEsc(f.dlssgPort || '')}", ${!!f.hlxFg} },`), '};',
        'struct Chip { const wchar_t* name; uint32_t vendor, first, last; const wchar_t* dlssgPort; };   // device ids first..last: its row wins over the family\'s',
        'inline constexpr Chip kChips[] = {', ...g.chips.map((c) => `    { L"${cEsc(c.name)}", ${c.vendor}, ${c.first}, ${c.last}, L"${cEsc(c.dlssgPort || '')}" },`), '};',
        'struct NameRow { uint32_t vendor, family; const wchar_t* keys[3]; };   // the first row whose vendor matches and whose name holds a key',
        'inline constexpr NameRow kNames[] = {', ...g.names.map((r) => `    { ${r.vendor}, ${fam(r.family)}, { ${r.keys.map((k) => `L"${cEsc(k)}"`).join(', ')} } },`), '};',
        'struct VendorRow { uint32_t vendor, family; };   // else the vendor\'s family', 'inline constexpr VendorRow kVendors[] = {',
        ...Object.entries(g.vendors).map(([v, f]) => `    { ${v}, ${fam(f)} },`), '};',
        `inline constexpr uint32_t kRxVendor = ${g.rx.vendor}, kRxDigits = ${g.rx.digits}, kOther = ${fam(g.other)};   // RX + a kRxDigits-digit model number: its first digit`,
        `inline constexpr uint32_t kRxFirst[10] = { ${first.join(', ')} };`,
        `inline constexpr bool Hardware(uint32_t vendor) { return ${g.software.map((v) => `vendor != ${v}`).join(' && ')}; }`, '}', ''];
    const ps = [`# ${GHEAD}`, '# Dot-source: . "$PSScriptRoot\\pm_gpu.ps1"; then Get-GpuFamily $gpu (.Name, .Vendor): the core\'s family name, \'none\' without a',
        '# hardware GPU; $PmGpuFamilies[<name>].hlxFsr4: the HLX FSR 4 network the core\'s self-test tries there (2 Full, 1 Lite, 0 none);',
        '# .xess: the core\'s Auto tries XeSS SR there; .zludaVsr: RTX VSR through ZLUDA; .dlssgPort: the community DLSS-G port\'s unlock;',
        '# $PmGpuChips: device-id ranges whose row wins over the family\'s.',
        '$PmGpuFamilies = [ordered]@{', ...g.families.map((f) => `    ${psEsc(f.name)} = @{ hlxFsr4 = ${f.hlxFsr4 || 0}; xess = $${!!f.xess}; zludaVsr = $${!!f.zludaVsr}; dlssgPort = ${psEsc(f.dlssgPort || '')} }`), '}',
        '$PmGpuChips = @(', ...g.chips.map((c) => `    @{ Name = ${psEsc(c.name)}; Vendor = ${c.vendor}; First = ${c.first}; Last = ${c.last}; dlssgPort = ${psEsc(c.dlssgPort || '')} }`), ')',
        '$PmGpuNames = @(', ...g.names.map((r) => `    @{ Vendor = ${r.vendor}; Family = ${psEsc(name(r.family))}; Keys = @(${r.keys.map(psEsc).join(', ')}) }`), ')',
        `$PmGpuRx = @{ Vendor = ${g.rx.vendor}; Digits = ${g.rx.digits}; First = @{ ${Object.entries(g.rx.first).map(([d, f]) => `'${d}' = ${psEsc(name(f))}`).join('; ')} } }`,
        `$PmGpuVendors = @{ ${Object.entries(g.vendors).map(([v, f]) => `${v} = ${psEsc(name(f))}`).join('; ')} }`,
        `$PmGpuSoftware = @(${g.software.join(', ')})`,
        'function Get-GpuFamily($g) {',
        '    $v = [int]$g.Vendor; $n = "$($g.Name)".ToUpperInvariant()',
        "    if ($v -in $PmGpuSoftware) { return 'none' }",
        '    foreach ($r in $PmGpuNames) { if ($r.Vendor -eq $v -and @($r.Keys | Where-Object { $n.Contains($_) }).Count) { return $r.Family } }',
        "    if ($v -eq $PmGpuRx.Vendor) { foreach ($m in [regex]::Matches($n, 'RX[ \\t]*([0-9]+)')) { $d = $m.Groups[1].Value; if ($d.Length -eq $PmGpuRx.Digits -and $PmGpuRx.First.Contains(\"$($d[0])\")) { return $PmGpuRx.First[\"$($d[0])\"] } } }",
        '    if ($PmGpuVendors.ContainsKey($v)) { return $PmGpuVendors[$v] }',
        `    return ${psEsc(name(g.other))}`, '}', ''];
    return { 'logic/auto/gpu_table.h': h.join('\n'), 'scripts/pm_gpu.ps1': ps.join('\n') };
}

// every output (generate(j) is the names-table part); numbers in settings.json keep their JSON token text
// S23 (F5): the policy row's default is types.json defaultPolicy, declared there only (the row carries none)
const settingsTable = () => {
    const t = JSON.parse(fs.readFileSync(path.join(root, 'schema/settings.json'), 'utf8'), (k, v, ctx) => (typeof v === 'number' ? ctx.source : v)), row = t.settings.find((r) => r.list === 'policy');
    if (!row || 'default' in row) fail('settings.json: the policy row takes its default from types.json defaultPolicy (it carries none)');
    row.default = JSON.parse(fs.readFileSync(path.join(root, 'schema/auto/types.json'), 'utf8')).defaultPolicy; return t; };
const all = () => ({ ...generate(load()), ...genLua(), 'logic/settings/settings_table.h': genSettings(settingsTable()), 'logic/settings/settings_abi.h': genSettingsAbi(settingsTable()),
    [OUT.jsSet]: genSettingsJs(settingsTable()),
    'logic/settings/core_wire_table.h': genCoreWire(settingsTable()), 'logic/settings/eabi_gates.h': genEabiGates(settingsTable()),
    'logic/auto/policy_builtin.h': genPolicy(), [settingsTable().kodi.file]: genKodiXml(settingsTable()), ...gpuTable() });
// the ONE check (CLI --check, names_test): the outputs whose file is missing or differs
const stale = (files = all()) => Object.keys(files).filter((rel) => { const p = path.join(root, rel); return !fs.existsSync(p) || fs.readFileSync(p, 'utf8') !== files[rel]; });

module.exports = { settingsTable, layoutJson, genSettingsJs, load, loadPlayers, loadComponents, checkRelease, generate, stale, rootId, cEsc, psEsc, shEsc, cmakeEsc, OUT, root };

if (require.main === module) {
    const check = process.argv.includes('--check'), files = all(), st = stale(files);
    for (const rel of st) if (check) console.log(`stale: ${rel}`); else { fs.writeFileSync(path.join(root, rel), files[rel]); console.log(`wrote ${rel}`); }
    if (!st.length) console.log('gen: up to date');
    process.exit(check && st.length ? 1 : 0);
}
