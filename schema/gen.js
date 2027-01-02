#!/usr/bin/env node
// The ONE schema generator: every generated file from schema/*.json. Names (design v4 s2.8, schema/names.json): a C++ header,
// a C header (macros, for C sources and code that must not need the C++ library), a PowerShell include, a POSIX sh include,
// a CMake include (configure_file templates: .rc.in, addon.xml.in) and the app's pm_names.js; the players table
// (schema/players.json: pm_players.h, .ps1, .sh; contract: loadPlayers()); the component list (schema/components.json:
// pm_components.h; contract: loadComponents(), a release.json against it: checkRelease()); the settings table
// (schema/settings.json -> logic/settings/settings_table.h, ARC1 2.2 stage b; its core column -> core_wire_table.h,
// its routes and the app's layout, schema/layout.json -> the app's pm_settings.js) and the Auto policy data (schema/auto/ ->
// logic/auto/policy_builtin.h, embedded as exact bytes), the tables inside mpv's Lua scripts (settings.json scripts,
// schema/colour.json: marked blocks, the rest of those files is hand-written), the GPU family table (schema/gpu.json -> gpu_table.h, pm_gpu.ps1), the versions of our own engines' programs (their source, or SPIR-V -> programs.h), Auto's orders per card for Setup and the user guide (auto_orders.js). `node schema/gen.js` writes what is stale; `--check` only
// compares (exit 1 when any output is stale or a table breaks its contract); stale() is the same check for tests.
// Outputs are LF, byte-exact, so the check is the same on every OS.
'use strict';
const fs = require('fs');
const path = require('path');

const root = path.resolve(__dirname, '..');
const OUT = {
    h: 'engine/include/pushmpc/pm_names.h', vfg: 'engine/include/pushmpc/vfg_library.h',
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
    jsComp: 'app/ui/pm_components.js',   // the words of the app's Components page (components.json page + each row's group, about, fits, before)
    jsPl: 'app/ui/pm_players.js',   // the words of the app's Players page (players.json page and levels)
    jsSet: 'app/ui/pm_settings.js',   // the same for the settings table: the player routes, the page's texts per row and the sidebar's pages (PmSettings)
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
    // the ship list: each a file in the repo (paths from scripts/), one leaf name each (the parts lay them out flat)
    for (const list of Object.values(j.ship.files)) if (new Set(list.map((f) => path.posix.basename(f))).size !== list.length) throw new Error('ship: two files share a name');
    for (const f of Object.values(j.ship.files).flat()) { const p = path.join(root, 'scripts', f); if (!fs.existsSync(p) || !fs.statSync(p).isFile()) throw new Error(`ship: ${f} is not in scripts/`); }
    for (const [id, part] of Object.entries(j.ship.built)) { if (!ids.has(id)) throw new Error(`ship.built: ${id} is not a name`); if (!fs.readFileSync(path.join(root, 'scripts/build-pushmpc.cmd'), 'utf8').includes(`(set _COMP=${part}&`)) throw new Error(`ship.built: ${part} is no component of scripts/build-pushmpc.cmd`); }
    for (const id of j.ship.root) if (!ids.has(id)) throw new Error(`ship.root: ${id} is not a name`);
    for (const [n, why] of Object.entries(j.env.names)) if (typeof why !== 'string' || !why.trim()) throw new Error(`env name ${n} has no purpose`);
    j.env.own = Object.keys(j.env.names).filter((n) => n.startsWith(j.env.prefix));   // the product prefix's names: the generated lists
    for (const o of OVERRIDES) if (!j.env.own.includes(j.env.prefix + o)) throw new Error(`override env ${j.env.prefix}${o} missing from env.names`);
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
    L.push(`// runtime environment names, without the prefix (${j.env.own.length})`);
    L.push('constexpr const char* kEnvNames[] = {');
    for (const n of j.env.own) L.push(`    "${cEsc(n.slice(j.env.prefix.length))}",`);
    L.push('};', '', '} }  // namespace pm::names', '');
    return L.join('\n');
}

function genRootH(j, c) {
    const app = c.components.find((r) => r.id === 'app').folder, script = path.posix.basename(j.ship.files.app[0]);
    return [`// ${HEAD}`, '// The files PushMPC writes in its install root (names.json installRoot.files): k<Name> wide, k<Name>A narrow.',
        '// kAppPart: the folder of the app part; kSetupScript: Setup\'s script in it (uninstall, update and repair run it from there).',
        '#pragma once', '', 'namespace pm { namespace install_root {', '',
        `inline constexpr const wchar_t* kAppPart = L"${cEsc(app)}", * kSetupScript = L"${cEsc(`${app}\\${script}`)}";`,
        ...j.installRoot.files.flatMap((f) => [`inline constexpr const wchar_t* ${rootId(f)} = L"${cEsc(f)}";`, `inline constexpr const char* ${rootId(f)}A = "${cEsc(f)}";`]),
        `inline constexpr const char* kByHandA[] = { ${j.installRoot.byHand.map((x) => `"${cEsc(x)}"`).join(', ')} };   // the kinds of file a person edits`,
        `inline constexpr const char* kProgramsA[] = { ${j.installRoot.programs.map((x) => `"${cEsc(x)}"`).join(', ')} };   // the kinds a system loads as a program: whoever runs a part has one of them open`,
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
    L.push('', '#ifndef RC_INVOKED', '#include <stdio.h>', '#include <stdlib.h>', '#include <string.h>',
        '#include "../../../base/env.h"   /* the one environment reader */', '#define PM_ROOT_CAP 1024',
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
        '    if (pm_env_s(&len, la, sizeof la, PM_DATA_DIR_ENV) == 0 && la[0]) { snprintf(out[0], PM_ROOT_CAP, "%s", la); return 1; }',
        '    if (pm_env_s(&len, la, sizeof la, "LOCALAPPDATA") != 0) la[0] = 0;',
        '    return pm_data_roots_for(la, NULL, NULL, 1, 0, out);',
        '#else',
        '    const char *o = pm_env(PM_DATA_DIR_ENV);',
        '    if (o && *o && strlen(o) < PM_ROOT_CAP) { snprintf(out[0], PM_ROOT_CAP, "%s", o); return 1; }',
        '#endif',
        '#if defined(_MSC_VER)',
        '#elif defined(_WIN32)',
        '    return pm_data_roots_for(pm_env("LOCALAPPDATA"), NULL, NULL, 1, 0, out);',
        '#elif defined(__APPLE__)',
        '    return pm_data_roots_for(NULL, pm_env("HOME"), pm_env("XDG_DATA_HOME"), 0, 1, out);',
        '#else',
        '    return pm_data_roots_for(NULL, pm_env("HOME"), pm_env("XDG_DATA_HOME"), 0, 0, out);',
        '#endif',
        '}',
        '#endif');
    L.push('', '#endif', '');
    return L.join('\n');
}

function genPs1(j, c) {
    const L = [`# ${HEAD}`, '# Dot-source: . "$PSScriptRoot\\pm_names.ps1"; then $PmNames.kRegRoot etc.', '$PmNames = [ordered]@{'];
    for (const list of Object.values(j.groups)) for (const e of list) L.push(`    ${e.id} = ${psEsc(e.value)}`);
    L.push(`    kEnvPrefix = ${psEsc(j.env.prefix)}`);
    L.push('}', '# the files PushMPC writes in its install root (names.json installRoot.files; k<Name> as in logic/install_root.h): Setup\'s uninstall removes exactly these', '$PmInstallRoot = [ordered]@{');
    for (const f of j.installRoot.files) L.push(`    ${rootId(f)} = ${psEsc(f)}`);
    L.push('}', '$PmInstallFiles = @($PmInstallRoot.Values)', `$PmByHand = ${j.installRoot.byHand.map(psEsc).join(', ')}   # the kinds of file a person edits (names.json installRoot.byHand)`, '# the repository\'s files in each part of a release (names.json ship.files: paths from scripts/, laid out flat in the part\'s folder, with the folders after a /./)', '$PmShip = [ordered]@{');
    for (const [id, list] of Object.entries(j.ship.files)) L.push(`    ${psEsc(id)} = @(${list.map(psEsc).join(', ')})`);
    const val = Object.fromEntries(Object.values(j.groups).flat().map((e) => [e.id, e.value]));
    L.push('}', '# the built programs of the app part beside the updater: file name -> the build entry\'s component (names.json ship.built)', '$PmShipBuilt = [ordered]@{');
    for (const [id, part] of Object.entries(j.ship.built)) L.push(`    ${psEsc(val[id])} = ${psEsc(part)}`);
    L.push('}', '# the programs of the app part that run from the install root (names.json ship.root): the stage writes them as root=', `$PmShipRoot = @(${j.ship.root.map((id) => psEsc(val[id])).join(', ')})`);
    L.push('# what each part of a release says about itself (schema/components.json; the interfaces\' numbers from their owners), as JSON: contract= of its manifest, and its entry of the signed list; and the list\'s own head', `$PmFeed = [ordered]@{ schema = ${c.feedSchema}; oldest = ${c.feedOldest}${c.minApp ? `; minApp = ${psEsc(c.minApp)}` : ''} }`, '# 7-Zip\'s console extractor, for a .7z archive Windows\' tar.exe cannot read', `$PmUnpacker = @{ Url = ${psEsc(c.unpacker.url)}; Pin = ${psEsc(c.unpacker.pin)} }`, '$PmParts = [ordered]@{');
    for (const r of c.components.filter(isRelease)) L.push(`    ${psEsc(r.id)} = ${psEsc(JSON.stringify(partFacts(c, r)))}`);
    L.push('}');
    const rows = c.components.filter((r) => r.folder && !isRelease(r) && ((r.applies || {}).os || ['windows']).includes('windows')), key = (r) => psEsc(r.id + (((r.applies || {}).arch || []).length === 1 ? `@${r.applies.arch[0]}` : '')), win = (p) => psEsc(p.replace(/\//g, '\\'));
    L.push('# where each optional part lies below the install folder (components.json folder; "<id>@<processor>" where that differs), and the files that show it is there (marks)', '$PmPartFolders = [ordered]@{',
        ...rows.map((r) => `    ${key(r)} = ${win(r.folder)}`), '}', '$PmPartMarks = [ordered]@{', ...rows.filter((r) => r.marks).map((r) => `    ${key(r)} = @(${r.marks.map(win).join(', ')})`), '}',
        '# each part\'s name, and the parts the core does not start without', '$PmPartNames = [ordered]@{', ...[...new Map(rows.map((r) => [r.id, r.name]))].map(([id, n]) => `    ${psEsc(id)} = ${psEsc(n)}`), '}', `$PmRequiredParts = @(${rows.filter((r) => r.provision === 'required').map((r) => psEsc(r.id)).join(', ')})`);
    const tpl = (s) => (s || '').replace(/\{(\w+)\}/g, (_, id) => { if (!(id in val)) throw new Error(`startMenu: {${id}} is not a name`); return val[id]; });
    L.push('# the Start menu entries (names.json startMenu): row -> Name (the .lnk), Target (under the install folder; none = made by its own script), About', `$PmStartMenuFolder = ${psEsc(tpl(j.startMenu.folder))}`, '$PmStartMenu = [ordered]@{');
    for (const [k, e] of Object.entries(j.startMenu.entries)) L.push(`    ${k} = @{ Name = ${psEsc(tpl(e.name))}; Target = ${psEsc(tpl(e.target))}; About = ${psEsc(tpl(e.about))} }`);
    L.push('}', '$PmEnvNames = @(');
    for (const n of j.env.own) L.push(`    ${psEsc(n)}`);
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
    L.push(`PM_kEnvPrefix=${shEsc(j.env.prefix)}`, `PM_kComponentsStateJson=${shEsc(`${j.installRoot.store}.json`)}`, `PM_kByHand=${shEsc(j.installRoot.byHand.join(' '))}   # the kinds of file a person edits (names.json installRoot.byHand)`);
    L.push(`PM_ENV_NAMES=${shEsc(j.env.own.join(' '))}`, `# the registry root this run uses (HKCU-relative): env ${j.env.prefix}REG_ROOT, else kRegRoot`,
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
const ROW_KEYS = ['player', 'os', 'name', 'aka', 'route', 'level', 'homepage', 'minVersion', 'needs', 'connect', 'detect', 'sources', 'configure'];
const SRC_KEYS = ['kind', 'id', 'state', 'scope', 'packaging', 'allowHosts', 'signer', 'shut'];
// detect = one rule for every player: candidates in order reg (key|value: an exe or its folder), uninstall (DisplayName
// prefix: InstallLocation, else the UninstallString's folder), path (%VAR% expanded; %Programs% = Program Files, Program
// Files (x86), LOCALAPPDATA/Programs; %PATH% = each PATH folder); a folder counts when it holds a file (in file order), a
// file when its name is in file (any file when file is absent); skip = folders never counted; appx = an installed package;
// proc = its process names, identity only ('name' or 'name|arch'); the role close comes from roles() below
const DETECT_KEYS = ['reg', 'uninstall', 'path', 'file', 'skip', 'appx', 'proc'];
const CONF_KEYS = ['script', 'target'];
const SETUP_KEYS = ['id', 'marks', 'routes', 'player', 'skip', 'after', 'title', 'fn', 'undo', 'warn', 'undoWarn', 'capture', 'check', 'checkWarn', 'status', 'regRoot', 'rendererRoot'];
const TOOL_CHECKS = { file: [/\{id\}.*\{dir\}/, /\{id\}.*\{version\}/], listing: [/\{id\}/, /\{id\}/], remote: [/./, /\{remote\} \{id\}/] };   // players.json installAbout: what get and run must name
const MARK_FORMS = { file: 1, near: 1, state: 1, in: 2, line: 2, list: 3, entry: 3 };   // players.json marksAbout: each form's parts after its name
const HOST_RULES = ['row', 'feed', 'system'];   // row = each offered source lists its hosts; feed = our signed feed; system = the OS's package repos
// the steps that connect a row, in the order they are tried: on Windows the Setup step with marks, its own where it has one (a step that names
// another player never does); elsewhere the row's parts
const connectors = (p, r) => (r.os !== 'win' ? (r.connect || []).map(({ part, marks }) => ({ id: part, marks })) : p.setup.filter((s) => s.marks && s.routes.includes(r.route) && (!s.player || s.player === r.player)));
function loadPlayers(file) {
    const p = JSON.parse(fs.readFileSync(file || path.join(root, 'schema/players.json'), 'utf8')), E = p.enums;
    const fail = (r, what) => { throw new Error(`players.json ${r.player || '?'}/${r.os || '?'}: ${what}`); };
    const only = (r, o, keys, what) => { for (const k of Object.keys(o)) if (!keys.includes(k)) fail(r, `unknown ${what} field '${k}'`); };
    const oneOf = (r, f, v, list) => { if (!list.includes(v)) fail(r, `${f} '${v}' is not in enums`); };
    const strs = (r, f, a) => { if (!Array.isArray(a) || !a.length || a.some((x) => typeof x !== 'string' || !x)) fail(r, `${f} must be a list of strings`); };
    for (const [k, v] of Object.entries(p.kinds)) if (!(HOST_RULES.includes(v.hosts) || (Array.isArray(v.hosts) && v.hosts.length))) throw new Error(`players.json kind ${k}: bad hosts`);
    for (const [k, { at }] of Object.entries(p.kinds)) if (at && !(Array.isArray(at) && at.length && at.every((x) => /^(%(HOME|CONFIG|DATA)%)?\/.*\{id\}/.test(x)))) throw new Error(`players.json kind ${k}: bad at`);
    for (const [k, { tool: t }] of Object.entries(p.kinds)) if (t && !(Object.keys(t).join() === 'os,program,check,get,run,ends' && E.os.includes(t.os) && TOOL_CHECKS[t.check] && TOOL_CHECKS[t.check].every((x, i) => x.test([t.get, t.run][i])) && Object.entries(t.ends).every(([c, w]) => /^0x[0-9A-F]{8}$/.test(c) && w in p.page.ends))) throw new Error(`players.json kind ${k}: bad tool`);
    for (const k of ['holdRoutes', 'closeRoutes']) { strs({}, k, p[k]); for (const v of p[k]) oneOf({}, k, v, E.route); }
    strs({}, 'builtArch', p.builtArch); for (const v of p.builtArch) oneOf({}, 'builtArch', v, E.arch); oneOf({}, 'procArch', p.procArch, E.arch);
    const players = new Set(p.rows.map((r) => r.player)), seen = new Set();
    const marks = (t, list, regRoot) => { for (const m of list || []) {
        only(t, m, ['by', 'with'], 'mark');
        for (const x of [m.by, ...m.with]) { const [form, ...parts] = String(x).split('|'); if (parts.length !== MARK_FORMS[form] || !parts[0] || (parts[0][0] === '%' && !/^%(HOME|CONFIG|DATA)%\/./.test(parts[0]))) fail(t, `mark '${x}' is of no known form`); if (form === 'entry' && !regRoot) fail(t, `mark '${x}' needs regRoot`); }
    } };
    for (const r of p.rows) {
        only(r, r, ROW_KEYS, 'row');
        for (const f of ['player', 'os', 'name', 'route', 'level']) if (typeof r[f] !== 'string' || !r[f]) fail(r, `${f} missing`);
        if (!/^[a-z0-9-]+$/.test(r.player)) fail(r, 'player id must be a-z 0-9 -');
        if (seen.has(`${r.player}/${r.os}`)) fail(r, 'duplicate player/os'); seen.add(`${r.player}/${r.os}`);
        oneOf(r, 'os', r.os, E.os); oneOf(r, 'route', r.route, E.route); oneOf(r, 'level', r.level, E.level);
        if (!(r.level in p.levels)) fail(r, `level '${r.level}' has no text in levels`);
        if (r.route !== 'capture' && !/^https:\/\/[^\s|]+$/.test(r.homepage || '')) fail(r, 'homepage missing (https URL)');
        if (r.minVersion !== undefined && !/^\d+(\.\d+)*$/.test(r.minVersion)) fail(r, 'minVersion must be dotted numbers');
        if (r.aka) strs(r, 'aka', r.aka);
        if (r.needs) { strs(r, 'needs', r.needs); for (const n of r.needs) if (!players.has(n) && !E.dep.includes(n)) fail(r, `needs '${n}' is neither a player nor in enums.dep`); }
        if (r.detect) { only(r, r.detect, DETECT_KEYS, 'detect'); for (const [k, v] of Object.entries(r.detect)) strs(r, `detect.${k}`, v);
            for (const g of r.detect.reg || []) if (!/^HK(CU|LM)\\[^|]+\|[^|]+$/.test(g)) fail(r, `detect.reg '${g}' must be HKCU|HKLM\\key|value`);
            for (const x of r.detect.proc || []) { if (!/^[^|]+(\|[^|]+)?$/.test(x)) fail(r, `detect.proc '${x}' must be name or name|arch`); if (x.includes('|')) oneOf(r, 'detect.proc arch', x.split('|')[1], E.arch); } }
        if (r.configure) { only(r, r.configure, CONF_KEYS, 'configure'); for (const [k, v] of Object.entries(r.configure)) if (typeof v !== 'string' || !v) fail(r, `configure.${k} empty`); }
        if (r.os === 'win' ? r.connect : r.route !== 'capture' && !(Array.isArray(r.connect) && r.connect.length)) fail(r, 'connect: the parts of a Linux or macOS row, and only there');
        for (const c of r.connect || []) { only(r, c, ['part', 'marks'], 'connect'); if (!c.part || !(c.marks || []).length) fail(r, 'connect needs part and marks'); marks(r, c.marks); }
        if (!Array.isArray(r.sources)) fail(r, 'sources must be a list');
        for (const s of r.sources) {
            only(r, s, SRC_KEYS, 'source');
            if (!p.kinds[s.kind]) fail(r, `source kind '${s.kind}' is not in kinds`);
            if (typeof s.id !== 'string' || !s.id) fail(r, `${s.kind} source without id`);
            oneOf(r, `source ${s.id} state`, s.state, E.state);
            if (s.signer !== undefined && (typeof s.signer !== 'string' || !s.signer)) fail(r, `source ${s.id}: signer empty`);
            if (s.shut !== undefined && (s.shut !== true || !p.kinds[s.kind].at)) fail(r, `source ${s.id}: shut is true or left out, and only where its kind says where it lies`);
            if (s.state === 'rejected') continue;   // kept so nobody re-adds it; never offered
            oneOf(r, `source ${s.id} packaging`, s.packaging, E.packaging); oneOf(r, `source ${s.id} scope`, s.scope, E.scope);
            if (p.kinds[s.kind].hosts === 'row') { if (!s.allowHosts) fail(r, `source ${s.id} lists no allowHosts`); strs(r, `source ${s.id} allowHosts`, s.allowHosts); }
            else if (s.allowHosts) fail(r, `source ${s.id}: kind ${s.kind} has fixed hosts; the source must not list its own`);
        }
    }
    // Setup's Windows steps (setupAbout): every Windows row's route has one; a player step names a Windows row of its routes
    const ids = new Set(), win = p.rows.filter((r) => r.os === 'win');
    for (const s of p.setup) {
        const t = { player: `setup ${s.id}`, os: 'win' };
        only(t, s, SETUP_KEYS, 'setup');
        if (typeof s.id !== 'string' || !s.id || ids.has(s.id)) fail(t, 'id missing or twice'); ids.add(s.id);
        oneOf(t, 'after', s.after, E.after); strs(t, 'routes', s.routes); for (const v of s.routes) oneOf(t, 'routes', v, E.route);
        strs(t, 'fn', s.fn); strs(t, 'undo', s.undo); if (s.check || s.checkWarn) { strs(t, 'check', s.check); strs(t, 'checkWarn', s.checkWarn); if (s.check.length !== s.checkWarn.length) fail(t, 'checkWarn: one per check'); } if (s.status) strs(t, 'status', s.status);
        for (const f of ['title', 'player', 'skip', 'warn', 'undoWarn', 'capture', 'regRoot', 'rendererRoot']) if (s[f] !== undefined && (typeof s[f] !== 'string' || !s[f])) fail(t, `${f} empty`);
        marks(t, s.marks, s.regRoot);
        if (s.player && !win.some((r) => r.player === s.player && s.routes.includes(r.route))) fail(t, `player '${s.player}' is no Windows row of its routes`);
    }
    for (const r of win) { const n = connectors(p, r).length; if (n !== 1) fail(r, `${n} setup steps with marks for route '${r.route}' (one connects a player)`); }
    if (!Array.isArray(p.setupUndo) || p.setupUndo.length !== ids.size || p.setupUndo.some((id, i) => !ids.has(id) || p.setupUndo.indexOf(id) !== i)) fail({ player: 'setupUndo', os: 'win' }, 'must name every setup id once');
    return p;
}
// per offered source, what a consumer needs: hostRule list (hosts = the row's or the kind's) | feed | system
const hostRule = (p, s) => (s.allowHosts || Array.isArray(p.kinds[s.kind].hosts) ? 'list' : p.kinds[s.kind].hosts);
const hostsOf = (p, s) => s.allowHosts || (Array.isArray(p.kinds[s.kind].hosts) ? p.kinds[s.kind].hosts : []);
// process names by role, from the rules: identity = every name; close = Windows row, arch built, route in holdRoutes (it loads PushMPC's
// files) and in closeRoutes. Consumers pick a list; none re-derives route or arch.
const procs = (p, r) => ((r.detect && r.detect.proc) || []).map((x) => { const [name, arch = p.procArch] = x.split('|'); return { name, arch }; });
const roleNames = (p, r, routes) => (r.os === 'win' && routes.includes(r.route) ? procs(p, r).filter((x) => p.builtArch.includes(x.arch)) : []).map((x) => x.name);
const roles = (p, r) => ({ proc: procs(p, r).map((x) => x.name), close: roleNames(p, r, p.holdRoutes.filter((x) => p.closeRoutes.includes(x))) });
const PHEAD = head('schema/players.json', 'players.json');

// C++: narrow UTF-8 strings (the app builds on every OS); lists end in nullptr; absent text = nullptr
function genPlayersH(p, names) {
    const q = (v) => (v == null ? 'nullptr' : `"${cEsc(v)}"`);
    const L = [`// ${PHEAD}`, '// The players table (design v4 s3.1-3.2): detection, homepage, install sources, route setup. Rows: kRows[0..kRowCount).',
        '#pragma once', '', 'namespace pm { namespace players {', '',
        '// hostRule: list = the download must come from hosts; feed = our signed release feed; system = the OS\'s own package repos',
        'struct Source { const char* kind; const char* id; const char* state; const char* scope; const char* packaging;',
        '                const char* hostRule; const char* const* hosts; const char* signer; const char* const* at; bool shut; };   // at = where it lies while it is installed; shut = that one takes nothing from outside',
        '// a package manager: get brings a source\'s file into {dir}, run installs its {version}; ends = exit codes in the page\'s words',
        'struct End { unsigned code; const char* say; };',
        'struct Tool { const char* kind; const char* os; const char* program; const char* check; const char* get; const char* run; const End* ends; int endCount; };',
        'struct Row { const char* player; const char* os; const char* name; const char* route; const char* level; const char* homepage;',
        '             const char* minVersion; const char* const* needs; const char* const* reg;',
        '             const char* const* uninstall; const char* const* path; const char* const* file; const char* const* skip;',
        '             const char* const* appx; const char* const* proc; const Source* sources; int sourceCount;',
        '             const char* script; const char* target; const char* const* close; const char* const* aka; int step; int stepCount; };   // those that connect it, in the order they are tried: kSteps[step] and on',
        '// Setup\'s steps (pushmpc-install.ps1 step-install / step-uninstall -Part <id>), then the parts of the Linux and macOS rows (id = components.json\'s), and the marks of a connection (players.json marksAbout)',
        'struct Mark { const char* by; const char* const* with; };',
        'struct Step { const char* id; const char* regRoot; const Mark* marks; int markCount; };',
        '// proc = identity; close = names Setup and the updater close (closeRoutes, of those that load PushMPC\'s files)', ''];
    const list = (name, a) => { if (!a || !a.length) return 'nullptr'; L.push(`inline constexpr const char* ${name}[] = { ${a.map(q).join(', ')}, nullptr };`); return name; };
    const all = [...p.setup];
    const rows = p.rows.map((r, i) => {
        const by = connectors(p, r); if (r.os !== 'win') all.push(...by);
        const ro = roles(p, r), d = { ...(r.detect || {}), proc: ro.proc }, c = r.configure || {}, n = `kR${i}`;
        const lists = [list(`${n}Needs`, r.needs), ...DETECT_KEYS.map((k) => list(`${n}${k[0].toUpperCase()}${k.slice(1)}`, d[k]))];
        const src = r.sources.map((s, k) => {
            const off = s.state !== 'rejected';
            return `{ ${[s.kind, s.id, s.state, s.scope, s.packaging, off ? hostRule(p, s) : null].map(q).join(', ')}, ${list(`${n}S${k}Hosts`, off ? hostsOf(p, s) : null)}, ${q(s.signer)}, ${list(`${n}S${k}At`, off && p.kinds[s.kind].at ? p.kinds[s.kind].at.map((x) => x.replace('{id}', s.id)) : null)}, ${!!s.shut} }`;
        });
        if (src.length) L.push(`inline constexpr Source ${n}Src[] = { ${src.join(', ')} };`);
        return `    { ${[r.player, r.os, r.name, r.route, r.level, r.homepage, r.minVersion].map(q).join(', ')}, ${lists.join(', ')}, `
            + `${src.length ? `${n}Src` : 'nullptr'}, ${src.length}, ${[c.script, c.target].map(q).join(', ')}, ${list(`${n}Close`, ro.close)}, ${list(`${n}Aka`, r.aka)}, ${all.indexOf(by[0])}, ${by.length} },`;
    });
    const named = (x) => x.replace(/\{(\w+)\}/g, (_, id) => names[id] || (() => { throw new Error(`players.json mark '${x}': ${id} is no name`); })());
    const steps = all.map((s, i) => {
        const marks = (s.marks || []).map((m, k) => `{ ${q(named(m.by))}, ${list(`kT${i}M${k}`, m.with.map(named))} }`);
        if (marks.length) L.push(`inline constexpr Mark kT${i}Marks[] = { ${marks.join(', ')} };`);
        return `    { ${[s.id, s.regRoot].map(q).join(', ')}, ${marks.length ? `kT${i}Marks` : 'nullptr'}, ${marks.length} },`;
    });
    L.push('', 'inline constexpr Step kSteps[] = {', ...steps, '};');
    const tools = Object.entries(p.kinds).filter(([, k]) => k.tool).map(([id, { tool: t }], i) => {
        if (Object.keys(t.ends).length) L.push(`inline constexpr End kTool${i}Ends[] = { ${Object.entries(t.ends).map(([c, w]) => `{ ${c}u, ${q(w)} }`).join(', ')} };`);
        return `    { ${[id, t.os, t.program, t.check, t.get, t.run].map(q).join(', ')}, ${Object.keys(t.ends).length ? `kTool${i}Ends` : 'nullptr'}, ${Object.keys(t.ends).length} },`;
    });
    L.push('inline constexpr Tool kTools[] = {', ...tools, '};');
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
const resolved = (p, { connect, ...r }) => ({ ...r, ...(r.detect && r.detect.proc ? { detect: { ...r.detect, proc: roles(p, r).proc }, close: roles(p, r).close } : {}), sources: r.sources.map((s) => (s.state === 'rejected' ? s : { ...s, hostRule: hostRule(p, s), allowHosts: hostsOf(p, s) })) });
function genPlayersPs1(p) {
    const L = [`# ${PHEAD}`, '# Dot-source: . "$PSScriptRoot\\pm_players.ps1"; then $PmPlayers (rows), $PmPlayerLevels, $PmSetupSteps (Setup\'s steps in install order) and $PmSetupUndo (their ids in uninstall order).', '$PmPlayers = @('];
    for (const r of p.rows) L.push(`    ${psLit(resolved(p, r))}`);
    L.push(')', `$PmPlayerLevels = ${psLit(p.levels)}`, '$PmSetupSteps = @(', ...p.setup.map(({ marks, ...s }) => `    ${psLit(s)}`), ')', `$PmSetupUndo = ${psLit(p.setupUndo)}`, '');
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
// the named facts a row may select on: every schema/gpu.json family, chip and adapter column (one owner per fact)
const GPU_PLAIN = new Set(['id', 'name', 'vendor', 'first', 'last', 'caps', 'adds', 'guide', 'keys']);   // the columns that are no named fact
function gpuFacts() {
    const g = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')), skip = GPU_PLAIN;
    return new Set([...g.families, ...g.chips, ...g.adapters].flatMap((r) => Object.keys(r).filter((k) => !skip.has(k))));
}
// a pin file's part: the dotted key path inside the JSON ('' = the file itself; undefined = absent)
const pinPart = (pin, key) => key.split('.').filter(Boolean).reduce((o, k) => (o && typeof o === 'object' ? o[k] : undefined), JSON.parse(fs.readFileSync(path.join(root, 'scripts', pin), 'utf8')));
// a package of a pin file (runtime-pins.json packages): its address and SHA-256, the folder its files lie in, the table of them
function packageOf(pin, id) {
    const g = pinPart(pin, `packages.${id}`), z = typeof g.zip === 'string' ? pinPart(pin, g.zip) : g.zip, fill = (t) => t.replace(/\{v\}/g, z.tag.replace(/^v/, ''));
    return { version: fill('{v}'), url: `https://github.com/${z.repository}/releases/download/${z.tag}/${fill(g.asset)}`, sha256: z.sha256, size: z.size, in: fill(g.in), to: g.to, load: g.load || {}, elsewhere: g.elsewhere || {}, table: pinPart(pin, g.files) };
}
// a row's member map {name: [zip member or url, 'SHA-256 size', text, what else its pin says]}: its part as it stands, or a file list [{name, url, size, sha256, component, from, archive}]
// turned into one (source.only = the components, or of an archive's list the file names, the row takes; an archive's licences/ always come along), or what the part takes out of its package's table
function memberMap(s) {
    const m = pinPart(s.pin, `${s.key}.${s.part}`), p = m && pinPart(s.pin, s.key);
    if (p && p.of && s.part === 'take') {
        const k = packageOf(s.pin, p.of), has = (l, f) => (l || []).some((x) => x === f || ((x.endsWith('/') || !x) && f.startsWith(x)));
        return Object.fromEntries(Object.keys(k.table).filter((f) => has(m, f) && !has(p.but, f)).map((f) => [`${k.to}/${f}`, [k.in + f, k.table[f], undefined, f in k.load ? { load: k.load[f] } : {}]]));
    }
    return Array.isArray(m) ? Object.fromEntries(m.map((f) => ({ ...f, lic: !f.url && (f.to || '').startsWith('licenses/'), base: f.url ? f.name : path.posix.basename(f.name) }))
        .filter((f) => !s.only || f.lic || s.only.includes(f.component || f.base)).map((f) => [f.lic ? f.to : f.base, [f.url || f.name, `${String(f.sha256).toUpperCase()} ${f.size}`, f.text, f.archive ? { from: f.from, archive: f.archive } : {}]])) : m;
}
const ptr = (o, p) => p.split('/').slice(1).reduce((n, k) => (n && typeof n === 'object' ? n[k.replace(/~1/g, '/').replace(/~0/g, '~')] : undefined), o);
// a number of an interface as its owner states it: a #define or constexpr of a header, a JSON pointer of a data file; NaN = not in this tree
function ownerNumber(i, name) {
    const f = path.join(root, i.owner), t = fs.existsSync(f) ? fs.readFileSync(f, 'utf8') : '';
    return Number(!t ? NaN : name.startsWith('/') ? ptr(JSON.parse(t), name) : (t.match(new RegExp(`(?:#define\\s+|constexpr[^;=]*\\b)${name}\\b\\s*=?\\s*(\\d+)`)) || [])[1]);
}
const cardNames = () => { const g = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')); return new Set([...g.families, ...g.chips].map((x) => x.name)); };   // the words of cards and tested
const keysOf = (r, K) => { const a = r.applies || {}; return (a.os || [K.os[0]]).flatMap((o) => (a.arch || K.arch).map((x) => `${r.id} ${o} ${x}`)); };   // id + os + arch
// the SHA-256 of an install-root relative file, from the pin of the row that brings it
function knownHashes(c, file) {
    const h = Object.values(c.pinRows).flatMap((p) => p.files.filter((f) => f.rel === file && f.sha256).map((f) => f.sha256));
    return [...new Set(h)];
}
// the lists of builds a pin file says our code was checked against (known), and every build of the list that holds this one
const knownLists = () => fs.readdirSync(path.join(root, 'scripts')).filter((f) => /pin.*\.json$/.test(f)).flatMap((f) => (pinPart(f, 'known') || []).map((l) => ({ ...l, pin: f })));
const builds = (sha256) => { const l = knownLists().find((x) => x.builds.some((b) => b.sha256 === sha256)); return l ? l.builds.map((b) => b.sha256) : [sha256]; };
// every program that asks "is this library one of ours to patch" reads this header
function genVfgLibraryH() {
    const l = knownLists().filter((x) => x.pin === 'nvidia-vfx-pin.json'), q = (s) => JSON.stringify(s);
    for (const x of l) if (!x.builds.some((b) => b.sha256 === (pinPart(x.pin, `wheels.${x.platform}.files`).find((f) => f.name === x.file) || {}).sha256)) throw new Error(`${x.pin}: known ${x.platform} lacks the pinned ${x.file} (nvidia-vfx-wheel.py move writes its row)`);
    const rows = (p) => l.find((x) => x.platform === p).builds.map((b) => `    { ${q(b.version)}, ${q(b.sha256)}, ${b.size}ull, ${b.flowSize || 0}, ${b.medium || 0}, ${b.containers} },`);
    return [`// ${head('scripts/nvidia-vfx-pin.json (known)', 'it')}`, "// NVIDIA's video frame generation library: the builds our code was checked against. The RTX 30 patch and the motion size at High touch no other one.",
        '#pragma once', '#include <cstddef>', '#include <cstdint>', '#include <string_view>', '', 'namespace pm { namespace vfg {',
        'struct Library { const char* version; const char* sha256; uint64_t size; uint32_t flowSize, medium; unsigned containers; };   // flowSize: the address of the instruction with the motion size, 0 = none; medium: where in the file the weights of quality Medium lie, 0 = nobody reads them there; containers: its CUDA program containers',
        'inline constexpr Library kWindows[] = {', ...rows('win_amd64'), '};', 'inline constexpr Library kLinux[] = {', ...rows('linux_x86_64'), '};',
        '// the build with this size and SHA-256 (upper case; none given: by its size alone, no two are the same); null = not one of them',
        'template <size_t N> constexpr const Library* Of(const Library (&l)[N], uint64_t size, std::string_view sha256 = {})', '{',
        '    for (const Library& x : l) if (x.size == size && (sha256.empty() || sha256 == x.sha256)) return &x;', '    return nullptr;', '}', '} }  // namespace pm::vfg', ''].join('\n');
}
// the part contract's fields of a row (components.json about): said in the pins of a fetched part, in the manifest and the entry of a release row
function contractOf(c, r) {
    const out = {}, mine = (r.speaks || []).map((id) => c.interfaces.find((i) => i.id === id)), gives = mine.filter((i) => i.by === r.id).map((i) => i.id);
    if (mine.length) out.speaks = Object.fromEntries(mine.map((i) => [i.id, [i.oldest, i.now].map((n) => ownerNumber(i, n))]));
    if (gives.length) out.gives = gives;
    if (r.knows) out.knows = r.knows.flatMap((k) => knownHashes(c, k.file).map((sha256) => ({ feature: k.feature, ...(k.cards ? { cards: k.cards } : {}), file: k.file, sha256, ...(builds(sha256).length > 1 ? { also: builds(sha256).filter((x) => x !== sha256) } : {}) })));
    for (const f of ['accepts', 'together', 'tested']) if (f in r) out[f] = r[f];
    return out;
}
function checkContract(c, fail) {
    const cards = cardNames(), ids = new Set(), words = (l) => Array.isArray(l) && l.length > 0 && l.every((x) => typeof x === 'string' && x), plain = (f) => typeof f === 'string' && f.split('/').every((p) => p && p !== '.' && p !== '..' && !/[\\:]/.test(p));
    for (const i of c.interfaces) {
        if (ids.has(i.id) || Object.keys(i).sort().join() !== 'by,id,now,oldest,owner' || !words(Object.values(i))) fail(i, 'an interface has one id, by, owner, now and oldest (names in its owner, never numbers)');
        ids.add(i.id);
    }
    for (const r of c.components) {
        if ('speaks' in r && !(isRelease(r) && words(r.speaks))) fail(r, 'speaks: interfaces, on a release row');
        for (const id of r.speaks || []) {
            const i = c.interfaces.find((x) => x.id === id) || fail(r, `speaks '${id}', which is no interface`), [oldest, now] = [i.oldest, i.now].map((n) => ownerNumber(i, n));
            if (!(oldest > 0 && oldest <= now)) fail(r, `speaks '${id}': ${i.owner} states no range ${i.oldest} to ${i.now} (${oldest} to ${now})`);
            if (!((c.components.find((x) => x.id === i.by) || {}).speaks || []).includes(id)) fail(r, `speaks '${id}', which '${i.by}' does not give`);
        }
        for (const k of r.knows || []) if (!(k.feature && plain(k.file) && (!('cards' in k) || words(k.cards)) && knownHashes(c, k.file).length)) fail(r, `knows ${JSON.stringify(k)}: a feature and a file that some row's pin brings`);
        const known = new Set((r.knows || []).map((k) => k.file)), hashes = new Set([...known].flatMap((f) => knownHashes(c, f)));   // a second copy of it for other cards is as known as the first
        for (const f of r.knows ? Object.values(c.pinRows).flatMap((p) => p.files) : []) if (hashes.has(f.sha256) && !known.has(f.rel)) fail(r, `knows lacks ${f.rel}: the same file as one it names, at another place`);
        for (const x of [...(r.knows || []).flatMap((k) => k.cards || []), ...(r.tested || []), ...(r.cards || [])]) if (!cards.has(x)) fail(r, `card '${x}' is no name of gpu.json`);
        if ('cards' in r && !isRelease(r)) fail(r, 'cards: on a release row (another row has applies)');
        if ('accepts' in r && !/^[<>]=?[\w.+-]+( [<>]=?[\w.+-]+)*$/.test(r.accepts)) fail(r, `accepts '${r.accepts}' is not as '>=1.24 <2'`);
        if ('together' in r && !r.together.every((g) => words(g) && g.length > 1 && g.every(plain))) fail(r, 'together: groups of two or more files');
    }
}
function loadComponents(file) {
    const c = JSON.parse(fs.readFileSync(file || path.join(root, 'schema/components.json'), 'utf8')), E = c.enums, K = c.catalogue, facts = gpuFacts();
    const fail = (r, what) => { throw new Error(`components.json ${(r && r.id) || '?'}: ${what}`); };
    if (![c.feedSchema, c.feedOldest].every(Number.isInteger) || c.feedOldest < 2 || c.feedOldest > c.feedSchema) fail(null, 'feedOldest and feedSchema must be integers, 2 <= feedOldest <= feedSchema');
    if (!/^https:\/\/\S+\/7zr\.exe$/.test((c.unpacker || {}).url) || !/^[0-9A-F]{64} \d+$/.test(c.unpacker.pin)) fail(null, 'unpacker: an https address of 7zr.exe and its "<SHA-256> <size>"');
    // engine/src/part_methods.h, a method a line: its name, and the rows whose files it opens ("{capability, row, file}"). What that says of a row and what `methods` says of it are one thing
    const table = [...fs.readFileSync(path.join(root, 'engine/src/part_methods.h'), 'utf8').matchAll(/^ *\{"([\w-]+)", "([\w.]+)", Files::(.*)$/gm)].map((m) => ({ method: `${m[1]}/${m[2]}`, rest: m[3] }));
    const methods = new Set(table.map((t) => t.method)), nameOf = (m) => m.replace(/=[^|=]+$/, '');
    const opens = table.flatMap((t) => [...t.rest.matchAll(/\{PUSHCORE_CAP_\w+, "([\w-]+)", "[^"]+"\}/g)].map((m) => ({ row: m[1], method: t.method })));
    const seen = new Set(), keys = new Set(), slots = new Set();
    for (const r of c.components) {
        if (typeof r.id !== 'string' || !/^[a-z0-9-]+$/.test(r.id)) fail(r, 'id must be a-z 0-9 -');
        for (const k of keysOf(r, K)) if (keys.has(k)) fail(r, `duplicate id (${k})`); else keys.add(k);   // one id per product: its rows are told apart by os and arch
        if (typeof r.name !== 'string' || !r.name.trim()) fail(r, 'name (plain words) missing');
        if (!K.type.includes(r.type)) fail(r, `type '${r.type}' not in catalogue.type`);
        if (!Array.isArray(r.requires)) fail(r, 'requires must be a list');
        // row order = apply order: what a row requires is listed (and so applied) before it; this also rules out cycles
        for (const q of r.requires.flatMap((x) => x.split('/'))) if (!seen.has(q)) fail(r, `requires '${q}' is not an earlier row`);   // "a/b" = any of them
        if (isRelease(r)) {   // an updatable unit of release.json: the update fields; its provision follows install
            for (const f of ['folder', 'rollback']) if (typeof r[f] !== 'string' || !r[f]) fail(r, `${f} missing`);
            for (const f of Object.keys(E)) if (!E[f].includes(r[f])) fail(r, `${f} '${r[f]}' not in enums.${f}`);
            if (typeof r.experimental !== 'boolean') fail(r, 'experimental must be true or false');
            if (('checkSeconds' in r) !== (r.check !== 'none') || ('checkSeconds' in r && !(Number.isInteger(r.checkSeconds) && r.checkSeconds > 0))) fail(r, 'checkSeconds: whole seconds, with a check and only then');
            if ('provision' in r || 'applies' in r) fail(r, 'a release row takes its provision from install');
            if (('step' in r || 'marks' in r) && !(r.install === 'if-present' && loadPlayers().setup.some((s) => s.id === r.step) && Array.isArray(r.marks) && r.marks.length && r.marks.every((m) => /^[\w.-]+(\/[\w.-]+)+$/.test(m))))
                fail(r, `step '${r.step}' must be a players.json setup id of an if-present row, with marks (files below the install root)`);
            if (slots.has(r.rollback) || r.rollback === r.folder) fail(r, `rollback slot '${r.rollback}' is not its own`);
            slots.add(r.rollback);
        } else {
            const s = r.source || {}, a = r.applies || {}, sh = 'script' in s;
            if (sh && !(fs.existsSync(path.join(root, 'integrations/linux', s.script)) && a.os && !a.os.includes(K.os[0]) && (!('folder' in r) || /^parts\/[a-z-]+$/.test(r.folder))))
                fail(r, `script '${s.script}' must be an integrations/linux file, with applies.os; its folder, what it sets the part up from, is parts/<name>`);
            if ('trial' in r && !(sh && 'folder' in r && /^[\w-]+$/.test(r.trial))) fail(r, 'trial: a program in the folder of a script row');
            if ('ship' in r && !(sh && 'folder' in r && Array.isArray(r.ship) && r.ship.length)) fail(r, 'ship: what packaging/parts.py takes from the top of a download into the folder of a script row');
            for (const k of ['os', 'arch']) for (const o of a[k] || []) if (!K[k].includes(o)) fail(r, `applies.${k} '${o}' is not in catalogue.${k}`);
            if (!sh && !(s.pin && typeof s.key === 'string' && fs.existsSync(path.join(root, 'scripts', s.pin)) && pinPart(s.pin, s.key) !== undefined))
                fail(r, `source ${JSON.stringify(r.source)} is not a scripts/ pin file + key`);
            const m = 'part' in s ? memberMap(s) : null;   // not empty
            if ('part' in s && !(m && typeof m === 'object' && Object.keys(m).length && Object.values(m).every((v) => Array.isArray(v) && typeof v[0] === 'string' && /^[0-9A-F]{64} \d+$/.test(v[1]))))
                fail(r, `part '${s.part}' names no member map of '${s.key}'`);
            if ('marks' in r && !(!sh && 'folder' in r && Array.isArray(r.marks) && r.marks.length && r.marks.every((x) => x.startsWith(`${r.folder}/`)))) fail(r, 'marks: files below the folder of a pinned row');
            if (!K.provision.includes(r.provision)) fail(r, `provision '${r.provision}' not in catalogue.provision`);
            for (const k of Object.keys(a)) if (!['fact', 'unlocks', 'os', 'arch'].includes(k)) fail(r, `applies.${k} is not a selector`);
            const named = [a.fact && a.fact.replace(/^!/, '').split('=')[0], ...(a.unlocks || []).filter((u) => u.startsWith('@')).map((u) => u.slice(1))].filter(Boolean);
            for (const f of named) if (!facts.has(f)) fail(r, `applies fact '${f}' is not a gpu.json column`);
            if ('community' in r && typeof r.community !== 'boolean') fail(r, 'community must be true or false');
            if (!sh && !('folder' in r)) fail(r, 'needs a folder');
            if (sh ? 'methods' in r : !(Array.isArray(r.methods) && r.methods.every((m) => methods.has(nameOf(m))))) fail(r, 'methods: on a pinned row, the methods that run on its files, as "<part>/<id>" of engine/src/part_methods.h, "=<runtime>" after it where only that one opens them; [] = none does');
            const open = sh ? null : opens.find((o) => o.row === r.id && !a.arch && !r.methods.map(nameOf).includes(o.method));
            if (open) fail(r, `methods: ${open.method} opens its file (engine/src/part_methods.h)`);
        }
        const ap = r.applies || {};   // the page's words
        if (c.page.versions.some((v) => !v.is || (v.op && !c.page.ops[v.op]) || (v.note && !/\.$/.test(v.note)))) fail(r, 'page.versions: a rule has is, an op of page.ops, a note that is a sentence');
        if (isRelease(r) && r.install !== 'if-present' ? 'group' in r : !c.page.groups.some((g) => g.id === r.group) || !/\.$/.test(r.about || '')) fail(r, 'an optional row has a group of page.groups and an about sentence');
        if (!!(ap.fact || ap.arch) !== /\.$/.test(r.fits || '')) fail(r, 'fits: said exactly where applies has a fact or an arch');
        if (Object.keys(r.before || {}).some((k) => !Object.values(c.page.ops).some((o) => o.before === k))) fail(r, 'before: an unknown key');
        seen.add(r.id);
    }
    // folders: install-root relative, component-wise; a release row's own, an other row's strictly below one release row's or below a root folder no release row and no slot uses (a row Setup lays down itself, with marks: that folder too)
    const parts = (r) => { const p = String(r.folder).split('/'); if (/^[A-Za-z]:/.test(r.folder) || p.some((x) => !x || x === '.' || x === '..' || /[\\:]/.test(x))) fail(r, `folder '${r.folder}' is not a plain relative path`); return p; };
    const below = (p, q) => p.length > q.length && q.every((x, i) => x === p[i]), rel = c.components.filter(isRelease), roots = new Set([...slots, ...rel.map((o) => o.folder)].map((s) => String(s).split('/')[0]));
    for (const r of c.components.filter((x) => 'folder' in x)) {
        const p = parts(r);
        if ([...slots].some((s) => s === r.folder || below(p, s.split('/')))) fail(r, `folder '${r.folder}' is a rollback slot`);
        if (!isRelease(r) && rel.filter((o) => below(p, parts(o))).length !== 1 && ((p.length < 2 && !r.marks) || roots.has(p[0]))) fail(r, `folder '${r.folder}' is not below one release row's folder or a root folder of its own`);
    }
    for (const f of ['pins', 'app']) if (!isRelease(c.components.find((r) => r.id === c[f]) || {})) fail(null, `${f} '${c[f]}' is not a release row`);
    // sources (read.md D9-D11): each non-release row is named by one upstream entry of its pin file; the entry's trust and templates
    const named = new Map(); c.sources = [];   // the entries the PC reads (discover.h): it has no pin file
    for (const pin of new Set(c.components.filter((x) => x.source.pin).map((x) => x.source.pin))) {
        const doc = JSON.parse(fs.readFileSync(path.join(root, 'scripts', pin), 'utf8'));
        for (const u of doc.upstream || []) {
            const at = (s) => (s.includes('#') ? ptr(JSON.parse(fs.readFileSync(path.join(root, 'scripts', s.split('#')[0]), 'utf8')), s.split('#')[1]) : ptr(doc, s));
            const raw = String(at(u.pinned || '')), v = u.pinnedPattern ? (raw.match(new RegExp(u.pinnedPattern.replace(/\(\?P</g, '(?<'))) || { groups: {} }).groups.v : raw;   // Python's (?P<v>) as in upstream-check.py
            const tag = (u.tag || '').replace('{v}', v), who = { id: `${pin} '${u.name}'` };
            for (const [p, t] of Object.entries(u.templates || {}))
                if (!/\{(v|tag)\}/.test(t) || t.replace(/\{v\}/g, v).replace(/\{tag\}/g, tag) !== at(p)) fail(who, `template ${p} does not reproduce the pinned value`);
            for (const id of u.rows || []) {
                const mine = c.components.filter((x) => x.id === id && !isRelease(x) && x.source.pin === pin); if (!mine.length) fail(who, `rows '${id}' is not a row of this pin`);
                named.set(id, (named.get(id) || 0) + 1);
                for (const r of mine) {
                    r.version = typeof at(u.pinned || '') !== 'string' ? undefined : /^[0-9a-f]{40}$/.test(v) ? v.slice(0, 8) : v.replace(/^v(?=\d)/, ''); r.commit = /^[0-9a-f]{40}$/.test(v);   // a commit by its first 8, and said to be one: no version a user reads
                    if (!['vendor', 'community', 'hash'].includes(u.trust) || (u.trust === 'community') !== (r.community === true)) fail(r, `trust '${u.trust}' does not match community`);
                    if (u.trust === 'vendor' && (typeof u.signer !== 'string' || !u.signer.trim())) fail(r, 'trust vendor needs a signer');
                }
            }
            if (!(u.rows || []).length) continue;
            if (!u.none && !(u.feed && ['releases', 'tags', 'commit', 'links', 'text'].includes(u.form) && (u.form === 'commit' || /\(\?P<v>/.test(u.pattern || '')))) fail(who, 'says no page of its versions: feed, form and a pattern with the group v, or none with the reason');
            c.sources.push(Object.fromEntries(SOURCE_KEYS.filter((k) => k in u).map((k) => [k, u[k]])));
        }
    }
    for (const r of c.components.filter((x) => x.source.pin))
        if (named.get(r.id) !== 1) fail(r, 'is not named by exactly one upstream entry of its pin');
        else if (('part' in r.source) === ('by' in r.source)) fail(r, 'source: either part, whose files stand on the list of parts, or by, who brings them to the PC: no list names those');
    // the pinned files of every row with a part (read.md D8, D-c; OUT.pins): an archive object (url + pin) gives the row's url/sha256/size and
    // its members' from; else each member's url. Rels: folder/<name>. No file is claimed by two rows. Along come the pin's notices (the
    // licence texts the vendor wants beside its files), its signer (the name its program files must be signed by) and the row's copies (files of
    // another row that belong beside these, {name: rel}), its version (the upstream entry's) and resets (the file that a change of the row's files makes out of date). A
    // processor with files of its own: the key <key>@<arch>, which gives <id>@<arch> beside the row (the engine takes that one there); a row that is for one processor has only that key.
    // a package's part (source.part take) names its files from the install root, as its package has them. also: every other address of the same bytes.
    const claimed = new Map(), pool = new Map(), hs = (t) => ({ sha256: t.split(' ')[0], size: Number(t.split(' ')[1]) });
    const place = (sha256, a) => { const s = sha256.toUpperCase(), l = pool.get(s) || pool.set(s, []).get(s); if (a.url && !l.some((x) => x.url === a.url)) l.push(a); };
    c.pinRows = {}; const said = [];
    for (const [r, at] of c.components.filter((x) => !isRelease(x) && 'part' in x.source).flatMap((x) => ['', ...K.arch.map((a) => `@${a}`)].map((a) => [x, a]))) {
        const { pin } = r.source, key = r.source.key + at, arc = pinPart(pin, key);
        if (at && !arc) continue;
        const rel = (name) => !arc.take || !name.startsWith('runtime/') ? `${r.folder}/${name}` : name.startsWith(`${r.folder}/`) ? name : fail(r, `${name} is not below its folder`);
        const pkg = arc.of ? packageOf(pin, arc.of) : {}, inn = r.source.in ? `${r.source.in}/` : '';
        const version = 'version' in arc && (arc.take || !r.version) ? arc.version || undefined : r.version;
        if (arc.of && version && version === pkg.version) fail(r, `version ${version} is the one of the package its files come out of: its pin names their own (${key}.version, "" where they say none)`);
        const row = { version, ...(r.commit ? { commit: true } : {}), ...(pkg.url ? { url: pkg.url, sha256: pkg.sha256, size: pkg.size } : arc.url ? { url: arc.url, ...(arc.pin ? hs(arc.pin) : { sha256: arc.sha256 }) } : {}), ...(arc.signer ? { signer: arc.signer } : {}), ...(r.resets ? { resets: r.resets } : {}), files: [] };
        for (const [name, [of, p, text, more]] of Object.entries({ ...Object.fromEntries(Object.entries(memberMap({ ...r.source, key })).map(([n, x]) => [inn + n, x])), ...arc.notices, ...Object.fromEntries(Object.entries(r.copies || {}).map(([n, x]) => [n, [x]])) })) {
            const f = p ? { rel: rel(name), ...(text ? { text } : row.url ? { from: of } : { url: of }), ...more, ...hs(p) } : { rel: rel(name), copy: of };
            if (f.copy && !c.components.some((x) => isRelease(x) && of.startsWith(`${x.folder}/`)) && !needed(c, r).some((x) => said.some(([y, w]) => y === x && w.files.some((b) => b.rel === of)))) fail(r, `copy of ${of}, which no row it requires brings`);
            if (claimed.has(f.rel + at)) fail(r, `rows '${claimed.get(f.rel + at)}' and '${r.id}' claim one file ${f.rel}`);
            claimed.set(f.rel + at, r.id); row.files.push(f);
            if (p && !text) place(f.sha256, f.url && !f.from ? { url: f.url } : { url: f.url || row.url, from: f.from, sha256: f.archive || row.sha256, ...(f.load ? { load: f.load } : {}) });
        }
        c.pinRows[r.id + (((r.applies || {}).arch || []).length === 1 ? `@${r.applies.arch[0]}` : at)] = row; said.push([r, row]);
    }
    samePlaces(c, place, pool, said, fail);
    checkContract(c, fail);
    if (!Array.isArray(c.blocked) || !c.blocked.every((b) => /^[0-9A-F]{64}$/.test(b.sha256) && typeof b.why === 'string' && b.why)) fail(null, 'blocked: [{sha256 (upper case), why}]');
    for (const [r, row] of said) Object.assign(row, contractOf(c, r));
    return c;
}
const SOURCE_KEYS = ['name', 'rows', 'trust', 'signer', 'repoId', 'feed', 'form', 'pattern', 'digests', 'tag', 'templates', 'carry', 'none'];   // of an upstream entry; the rest is for upstream-check.py
// the rows a row requires, and theirs
const needed = (c, r) => r.requires.flatMap((q) => q.split('/')).flatMap((q) => c.components.filter((x) => x.id === q)).flatMap((x) => [x, ...needed(c, x)]);
// each file's other addresses (also): every package and every pin that has the same bytes, and the maker's own server. And every file of a
// package is brought by one row with these bytes, or its `elsewhere` says who has it: what no row names stops the generator
function samePlaces(c, place, pool, said, fail) {
    const doc = 'runtime-pins.json', parts = pinPart(doc, 'parts'), used = new Set(said.map(([r]) => (r.source.pin === doc && parts[r.source.key.slice('parts.'.length)] || {}).of)), all = new Map(said.flatMap(([, w]) => w.files.map((f) => [f.rel, f])).reverse());   // the row before its other processors' files
    for (const id of Object.keys(pinPart(doc, 'packages')).filter((x) => x !== 'note')) {
        const k = packageOf(doc, id), no = (f, what) => fail({ id: `${doc} packages.${id}` }, `${f} ${what}`);
        for (const [f, h] of Object.entries(k.table)) {
            const [sha256] = h.split(' '), mine = all.get(`${k.to}/${f}`), is = mine && (mine.copy ? all.get(mine.copy) : mine);
            place(sha256, { url: k.url, from: k.in + f, sha256: k.sha256, ...(f in k.load ? { load: k.load[f] } : {}) });
            if (used.has(id) && !(f in k.elsewhere) && !(is && is.sha256.toUpperCase() === sha256)) no(f, is ? 'is brought with other bytes' : 'is brought by no row');
        }
        for (const f of Object.keys(k.elsewhere)) if (!(f in k.table)) no(f, 'is elsewhere, but not in its table');
    }
    for (const p of Object.values(parts)) for (const [f, url] of Object.entries(p.maker || {})) place(packageOf(doc, p.of).table[f].split(' ')[0], { url });
    for (const [, w] of said) for (const f of w.files) { const l = f.copy || f.text ? [] : (pool.get(f.sha256.toUpperCase()) || []).filter((a) => a.url !== (f.url || w.url)); if (l.length) f.also = l; }
}
const genPins = (c, hosts) => `${JSON.stringify({ about: 'GENERATED by schema/gen.js from schema/components.json and its pin files - do not edit; edit those and regenerate.',
    upstream: c.sources, blocked: c.blocked, hosts, ...c.pinRows }, null, 2)}\n`;

// what a release row says about itself in its manifest and in the signed list: its fixed facts, so an updater can bring a part it was not built with, and its contract
const partFacts = (c, r) => ({ kind: r.kind, folder: r.folder, install: r.install, requires: r.requires, check: r.check, os: (r.applies || {}).os || [c.catalogue.os[0]], ...((r.applies || {}).arch ? { arch: r.applies.arch } : {}), ...(r.cards ? { cards: r.cards } : {}), ...(r.install === 'if-present' ? { optional: true } : {}), ...contractOf(c, r) });
// the row an entry is of: a release row (Windows), or on another system the script row with a folder (packaging/parts.py)
const rowOfEntry = (c, e) => { const own = Array.isArray(e.os) && e.os.length && !e.os.includes(c.catalogue.os[0]); return c.components.find((r) => r.id === e.name && (own ? !isRelease(r) && 'script' in r.source && 'folder' in r && e.os.every((o) => r.applies.os.includes(o)) : isRelease(r))); };
// A release.json (parsed) against the entry contract: "" = valid, else the first problem. Every entry names a listed
// component; hashes are 64 hex; files = [{path, sha256, size}].
function checkRelease(rel, c = loadComponents()) {
    const E = c.entry, hex = /^[0-9A-Fa-f]{64}$/, keys = new Set();
    if (!Number.isInteger(rel.schema) || rel.schema < 2 || rel.schema > c.feedSchema) return `schema ${rel.schema} not in 2..${c.feedSchema}`;
    if (!Array.isArray(rel.components)) return 'no components';
    for (const e of rel.components) {
        const r = rowOfEntry(c, e);
        if (!r) return `entry '${e.name}' is not a listed component`;
        for (const f of E.required) if (typeof e[f] !== 'string' || !e[f]) return `${e.name}: ${f} missing`;
        for (const f of Object.keys(e)) if (!E.required.includes(f) && !E.optional.includes(f)) return `${e.name}: unknown field ${f}`;
        for (const f of E.hash) if (f in e && !hex.test(e[f])) return `${e.name}: ${f} is not 64 hex`;
        for (const f of E.bool) if (f in e && typeof e[f] !== 'boolean') return `${e.name}: ${f} must be true or false`;
        for (const [f, v] of Object.entries(isRelease(r) ? partFacts(c, r) : { kind: 'built', folder: r.folder, check: 'setup' })) if (f in e && JSON.stringify(e[f]) !== JSON.stringify(v)) return `${e.name}: ${f} is not what its row says`;
        if ('files' in e) {
            if (!Array.isArray(e.files)) return `${e.name}: files must be a list`;
            for (const f of e.files) {
                if (Object.keys(f).sort().join() !== [...E.fileKeys].sort().join()) return `${e.name}: a file needs exactly ${E.fileKeys.join(', ')}`;
                if (typeof f.path !== 'string' || !f.path || /(^|[\\/])\.\.([\\/]|$)/.test(f.path) || /^([A-Za-z]:|[\\/])/.test(f.path)) return `${e.name}: bad file path ${f.path}`;
                if (!hex.test(f.sha256) || !Number.isInteger(f.size) || f.size < 0) return `${e.name}: bad hash or size of ${f.path}`;
            }
        }
        const k = [e.name, ...(e.os || []), ...(e.arch || [])].join('/');
        if (keys.has(k)) return `${e.name}: duplicate entry`;
        keys.add(k);
    }
    for (const d of rel.downloads || [])   // the tarballs of Linux and macOS: no component row, the required fields and nothing else
        if (Object.keys(d).sort().join() !== [...E.required].sort().join() || !E.required.every((f) => typeof d[f] === 'string' && d[f]) || !hex.test(d.sha256)) return `download ${d.name}: needs exactly ${E.required.join(', ')}`;
    return '';
}

const genPlayersJs = (p) => jsFile(PHEAD, 'pm_players.js', 'PmPlayers', 'PmPlayers.groups, .states, .ops, .ends, .texts, .levels', `{\n${Object.entries({ ...p.page, levels: p.levels }).map(([k, v]) => `    ${k}: ${JSON.stringify(v)}`).join(',\n')} }`);
const CHEAD = head('schema/components.json', 'components.json');
function genComponentsH(c) {
    const q = (s) => `"${cEsc(s)}"`, en = (f, v) => `${f[0].toUpperCase()}${f.slice(1)}::${v.replace(/-(.)/g, (m, x) => x.toUpperCase()).replace(/^./, (x) => x.toUpperCase())}`;
    const L = [`// ${CHEAD}`, '// The component list (round UPD-2): one row per updatable unit, in apply order (a row\'s requires come earlier).',
        '// Per-release values (version, url, hashes, files) come from the signed release.json; this table holds the static facts.',
        '#pragma once', '', 'namespace pm { namespace components {', ''];
    for (const f of Object.keys(c.enums)) {
        const vals = c.enums[f].map((v) => en(f, v).split('::')[1]);
        L.push(`enum class ${en(f, 'x').split('::')[0]} { ${vals.join(', ')} };`);
        if (f === 'kind' || f === 'check') L.push(`inline constexpr const char* k${en(f, 'x').split('::')[0]}Words[] = { ${c.enums[f].map(q).join(', ')} };   // as the signed list says it`);
    }
    L.push('', 'struct Row { const char* id; Kind kind; const char* folder; const char* rollback; const char* needs;   // needs = "requires" in components.json, "|"-separated (requires is a C++20 keyword)',
        '             Install install; Check check; Signature signature; bool experimental; int checkSeconds = 0; };   // checkSeconds: how long its check may take', '',
        `inline constexpr int kFeedSchema = ${c.feedSchema};`, `inline constexpr const char* kAppPart = ${q(c.app)};   // the part that carries the app and its updater`,
        ...Object.entries(c.says).map(([k, v]) => `inline constexpr const char* kSay${k[0].toUpperCase()}${k.slice(1)} = ${q(v)};`), 'inline constexpr Row kRows[] = {');
    const rel = c.components.filter(isRelease);
    for (const r of rel) {
        L.push(`    { ${q(r.id)}, ${en('kind', r.kind)}, ${q(r.folder)}, ${q(r.rollback)}, ${q(r.requires.join('|'))}, `
            + `${en('install', r.install)}, ${en('check', r.check)}, ${en('signature', r.signature)}, ${r.experimental}, ${r.checkSeconds || 0} },`);
    }
    L.push('};', `inline constexpr int kRowCount = ${rel.length};`, '', '} }  // namespace pm::components', '');
    return L.join('\n');
}
// the words of the app's Components page; {players} = the Windows players of the routes of the row's step
function genComponentsJs(c, p) {
    const players = (r) => { const st = p.setup.find((x) => x.id === r.step), l = p.rows.filter((x) => x.os === 'win' && st.routes.includes(x.route)).map((x) => x.name); return `${l.slice(0, -1).join(', ')} and ${l[l.length - 1]}`; };
    const cards = (r) => { const [, no, k, v] = /^(!?)(\w+)=?(.*)$/.exec(r.applies.fact); return JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')).families.slice(1).filter((f) => !!no !== !!(f[k] && (!v || String(f[k]) === v))).map((f) => f.name).join(', '); };
    const rows = c.components.map((r) => !r.group ? '    null' : `    ${JSON.stringify({ group: r.group, about: r.about, fits: r.fits, before: r.before }).replace(/\{players\}/g, () => players(r)).replace('{cards}', () => cards(r))}`);
    return jsFile(CHEAD, 'pm_components.js', 'PmComponents', 'PmComponents.groups, .states, .versions (what is said of an installed part\'s version: the first rule whose is fits the list\'s row), .ops, .ends, .texts, .rows (by the row\'s place in the catalogue: a product has a row per system and processor)', `{\n${Object.entries(c.page).map(([k, v]) => `    ${k}: ${JSON.stringify(v)},`).join('\n')}\n    rows: [\n${rows.join(',\n')}\n] }`);
}
// the whole catalogue (every row) + every gpu.json family / chip / adapter column as a named fact, for logic/components
function genCatalogueH(c, store) {
    const q = (s) => `"${cEsc(String(s))}"`, up = (v) => v.replace(/(^|-)(.)/g, (m, d, x) => x.toUpperCase());
    const g = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')), skip = GPU_PLAIN;
    const val = (v) => (v === true ? '1' : v === false || v === 0 || v === '' ? null : String(v));
    const facts = [...g.families.flatMap((f, i) => Object.entries(f).filter(([k, v]) => !skip.has(k) && val(v)).map(([k, v]) => `    { ${i}, "", ${q(k)}, ${q(val(v))} },`)),
        ...g.chips.flatMap((ch) => Object.entries(ch).filter(([k, v]) => !skip.has(k) && val(v)).map(([k, v]) => `    { -1, ${q(ch.name)}, ${q(k)}, ${q(val(v))} },`))];
    const src = (r) => (isRelease(r) ? 'release' : r.source.script ? `script:${r.source.script}` : `${r.source.by ? 'system' : 'pin'}:${r.source.pin}#${[r.source.key, r.source.part].filter(Boolean).join('.')}`);   // pin: the path AT the member map; system: the PC's system brings its files
    const tail = (l) => { const none = ['windows', '', '', '', '', '']; while (l.length && l[l.length - 1] === none[l.length - 1]) l.pop(); return l.map((x) => `, ${q(x)}`).join(''); };   // the fields with a default, as far as one differs
    const prov = (r) => (isRelease(r) ? (r.install === 'if-present' ? 'offer' : 'required') : r.provision);
    return [`// ${CHEAD}`, '// The component catalogue (CM1): every row of schema/components.json in apply order, and the named facts its applies',
        '// selectors read (every schema/gpu.json family / chip / adapter column; an adapter row wins over the chip\'s, that over its family\'s). Read by logic/components/components.h.',
        '#pragma once', '#include <cstdint>', '#include "../install_root.h"', '', 'namespace pm { namespace components {', '',
        `enum class Type { ${c.catalogue.type.map(up).join(', ')} };`, `enum class Provision { ${c.catalogue.provision.map(up).join(', ')} };`,
        `inline constexpr const char* kTypes[] = { ${c.catalogue.type.map(q).join(', ')} }, * kProvisions[] = { ${c.catalogue.provision.map(q).join(', ')} };`,
        `enum class Shown { ${Object.keys(c.page.states).map(up).join(', ')} };   // a row's state on the app's page (operations.h ListJson); its words: components.json page`,
        `inline constexpr const char* kShown[] = { ${Object.keys(c.page.states).map(q).join(', ')} };`,
        '// unlocks: "|"-separated; fact: "col", "!col" (a graphics card without it) or "col=value"; an unlock "@col" = the unlock named by that fact\'s value',
        '// community: a community port or unlock (Setup\'s -ExperimentalExtras No removes every such row by the user)',
        '// step: the Setup step that sets a release row up (players.json setup), marks: the files of which any one says that what Setup lays there (no record) is there, "|"-separated',
        '// source "script:<file>": a part its shell script sets up (operations.h Verb); os, arch: the systems and processors ("" = any) the row is for, "|"-separated',
        '// needs: the rows it requires, "|"-separated; "a/b" = any of them, the last where no row here needs an earlier one',
        '// folder: install-root relative, "/"-separated; name: the plain words a user reads; methods: what runs on its files, "<engine part>/<method>", "|"-separated (logic/update/trial.h MethodOf, RunsOn)',
        '// trial: the program in it that times its own engines when it is started with a trial\'s words (engine_trial.h)',
        'struct Item { const char* id; Type type; Provision provision; const char* needs; const char* fact; const char* unlocks; const char* source; bool community; const char* folder; const char* name; const char* os = "windows"; const char* arch = ""; const char* step = ""; const char* marks = ""; const char* methods = ""; const char* trial = ""; };',
        'inline constexpr Item kCatalogue[] = {',
        ...c.components.map((r) => { const a = r.applies || {}; return `    { ${q(r.id)}, Type::${up(r.type)}, Provision::${up(prov(r))}, ${q(r.requires.join('|'))}, ${q(a.fact || '')}, ${q((a.unlocks || []).join('|'))}, ${q(src(r))}, ${!!r.community}, ${q(r.folder || '')}, ${q(r.name)}${tail([(a.os || ['windows']).join('|'), (a.arch || []).join('|'), r.step || '', (r.marks || []).join('|'), (r.methods || []).join('|'), r.trial || ''])} },`; }),
        '};', `inline constexpr const char* kPinsFolder = ${q(c.components.find((r) => r.id === c.pins).folder)}, * kPinsFile = ${q(path.posix.basename(OUT.pins))};   // the pin data's folder (components.json pins) and file (shipped: names.json ship)`,
        '// reads a .7z archive where the system\'s own tar does not (components.json unpacker)', `inline constexpr const char* kUnpackerUrl = ${q(c.unpacker.url)}, * kUnpackerSha256 = ${q(c.unpacker.pin.split(' ')[0])};`,
        `// the install-state store's files (names.json installRoot.store; Setup's uninstall removes installRoot.files, which lists them)`,
        `inline constexpr const char* kStateFile = install_root::${rootId(store + '.json')}A, * kLockFile = install_root::${rootId(store + '.lock')}A;`, '// family >= 0: that family\'s row (index = GpuFamily); -1: the chip row of that name (gpu_table.h kChips, found by caps.h ChipOf); an adapter\'s own facts: gpu_table.h kAdapterFacts',
        'struct Fact { int family; const char* chip; const char* key; const char* value; };', 'inline constexpr Fact kFacts[] = {', ...facts, '};', '',
        '} }  // namespace pm::components', ''].join('\n');
}

function generate(j, p = loadPlayers(), c = loadComponents()) {
    // the pin data the updater reads (kPinsFolder/kPinsFile) ships: among the pins row's files
    const pins = path.posix.relative('scripts', OUT.pins);
    if (!(j.ship.files[c.pins] || []).includes(pins)) throw new Error(`ship: ${pins} (the updater reads it) is not on ship.files of the pins row`);
    for (const id of Object.keys(j.ship.files)) if (!c.components.some((r) => r.id === id && isRelease(r))) throw new Error(`ship: ${id} is not a release row`);
    for (const r of p.rows) for (const x of r.connect || []) if (!c.components.some((i) => i.id === x.part && ((i.applies || {}).os || []).some((o) => o.startsWith(r.os)))) throw new Error(`players.json ${r.player}/${r.os}: '${x.part}' is no part there`);
    return { [OUT.h]: genH(j), [OUT.vfg]: genVfgLibraryH(), [OUT.ps1]: genPs1(j, c), [OUT.sh]: genSh(j), [OUT.ch]: genC(j), [OUT.cmake]: genCmake(j),
        [OUT.ph]: genPlayersH(p, Object.fromEntries(Object.values(j.groups).flat().map((e) => [e.id, e.value]))), [OUT.pps1]: genPlayersPs1(p), [OUT.psh]: genPlayersSh(p), [OUT.comp]: genComponentsH(c), [OUT.cat]: genCatalogueH(c, j.installRoot.store), [OUT.jsComp]: genComponentsJs(c, p), [OUT.jsPl]: genPlayersJs(p), [OUT.root]: genRootH(j, c), [OUT.pins]: genPins(c, j.downloads.hosts), [OUT.js]: genJs(j) };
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

// a pick row's providers: a switch row's (patches/engine/sources.json), else a choice type's own, in the type's order (schema/auto/types.json, the one home)
function switchProviders(id) {
    const rd = (rel) => JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'));
    const sw = rd('patches/engine/sources.json').rows.find((x) => x.id === id && x.kind === 'switch'), choice = sw ? sw.choice : id;
    const mine = sw && new Set(Object.values(sw.candidates).flatMap((c) => (c.impl ? [].concat(c.impl) : [])));
    const type = rd('schema/auto/types.json').types.find((x) => x.id === choice && x.kind === 'choice') || fail(`impl ${id}: no choice type ${choice}`);
    return { type: choice, impls: type.impls.filter((m) => !mine || mine.has(m.provider)) };
}
// the provider -> capability map (ruling F48-2): logic/auto/provider_caps.h, per choice type its providers in types.json order with the
// capability each needs, from schema/auto/needs.json; an enum's bit comes from that value's own row (the compiler checks name and row)
const CAPOF = { FgMethod: 'FgCap', Upscaler: 'UpCap' };
const rdj = (rel) => JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'));
// needs.json over types.json's choice types; valueOf(t, n, m): an enum type's provider -> its enum value (an implementation pick runs as its
// switch's first provider's method), null for a provider listed apart (its native is no value of the enum) or a type without an enum
function needsData() {
    const types = rdj('schema/auto/types.json').types.filter((t) => t.kind === 'choice'), needs = rdj('schema/auto/needs.json').types;
    const sw = rdj('patches/engine/sources.json').rows.filter((r) => r.kind === 'switch');
    for (const id of Object.keys(needs)) if (!types.some((t) => t.id === id)) fail(`needs: ${id} is no choice type`);
    const valueOf = (t, n, m) => { if (!n.enum || (n.providers && m.provider in n.providers)) return null;
        const s = sw.find((r) => r.choice === t.id && Object.values(r.candidates).some((x) => [].concat(x.impl || []).includes(m.provider)));
        return `${n.enum}::${(s ? switchProviders(s.id).impls[0] : m).native}`; };
    return { types, needs, valueOf };
}
function genProviderCaps() {
    const { types, needs, valueOf } = needsData();
    const caps = rdj('schema/gpu.json').capabilities, vals = [], rows = types.flatMap((t) => {   // vals: each enum value once, [type, value, its capability function]
        const n = needs[t.id] ?? fail(`needs: choice type ${t.id} has no entry`), of = (p) => t.impls.find((m) => m.provider === p);
        if (n !== 'none' && !(n.enum ? CAPOF[n.enum] : n.providers)) fail(`needs: ${t.id}: "none", {"enum": ${Object.keys(CAPOF).join(' | ')}, "providers"?} or {"providers"}`);
        for (const p of Object.keys(n.providers || {})) if (!of(p)) fail(`needs: ${t.id}: ${p} is no provider of the type`);
        return t.impls.map((m) => {
            if (n === 'none') return [t.id, m.provider, 'kNoCap'];
            if (n.providers && (!n.enum || m.provider in n.providers)) {   // an enum type's listed providers: their own entry
                const c = n.providers[m.provider] ?? fail(`needs: ${t.id}: provider ${m.provider} has no entry`);
                return [t.id, m.provider, c === 'none' ? 'kNoCap' : caps.includes(c) ? c : fail(`needs: ${t.id}: ${m.provider}: ${c} is no kCap name`)];
            }
            const v = valueOf(t, n, m); if (!vals.some((x) => x[1] === v)) vals.push([t.id, v, CAPOF[n.enum]]);
            return [t.id, m.provider, `${CAPOF[n.enum]}(${v})`];
        });
    });
    return ['// ' + head('schema/auto/types.json, schema/auto/needs.json, patches/engine/sources.json', 'needs.json'), '#pragma once', '#include <cstdint>', '#include <iterator>', '#include <optional>', '#include <string_view>',
        '#include "methods.h"   // kUpRows; caps.h kFgFacts', '', 'namespace pm {', '',
        'inline constexpr uint32_t kNoCap = kCapCount;   // needs.json "none": runs on any GPU',
        '// an enum value\'s bit from its own row; a value without one does not compile',
        'consteval uint32_t FgCap(FgMethod m) { return int(m) > 0 && size_t(int(m)) < std::size(kFgFacts) ? uint32_t(kFgFacts[int(m)].cap) : throw "no kFgFacts row"; }',
        'consteval uint32_t UpCap(Upscaler u) { for (const UpRow& r : kUpRows) if (r.v == u && u != Upscaler::Auto) return r.cap; throw "no kUpRows row"; }',
        'struct ProviderNeed { const char *type, *provider; uint32_t cap; };',
        'inline constexpr ProviderNeed kProviderNeeds[] = {', ...rows.map(([t, p, x]) => `    { "${c(t)}", "${c(p)}", ${x} },`), '};',
        '// an enum type\'s value -> its capability (a page row naming the type: settings.json capType); none: the value has no row',
        'struct ValueNeed { const char* type; int value; uint32_t cap; };',
        'inline constexpr ValueNeed kValueNeeds[] = {', ...vals.map(([t, v, f]) => `    { "${c(t)}", int(${v}), ${f}(${v}) },`), '};',
        'inline std::optional<uint32_t> ValueCap(std::string_view type, int v) { for (const ValueNeed& n : kValueNeeds) if (type == n.type && v == n.value) return n.cap; return std::nullopt; }',
        '', '}  // namespace pm', ''].join('\n');
}
// the providers' short labels (ruling B07-14): logic/settings/provider_names.h from needs.json "names", per provider a "default" and any
// gpu.json family fact (ruling B07-17): "fact" = the families where that column is true, "!fact" = where it is false (absent: not known,
// neither); one row per family. A provider without names has no row (absent). Rows carry the enum value where the provider has one (kNoValue else).
function genProviderNames() {
    const { types, needs, valueOf } = needsData(), fams = rdj('schema/gpu.json').families, facts = gpuFacts(), rows = [];
    const famsOf = (k, where) => { const no = k.startsWith('!'), f = no ? k.slice(1) : k;
        return facts.has(f) ? fams.filter((r) => r[f] !== undefined && !r[f] === no).map((r) => r.id) : fail(`${where}: names key ${k} is no gpu.json family fact`); };
    for (const t of types) for (const [p, nm] of Object.entries(needs[t.id].names || {})) {
        const m = t.impls.find((x) => x.provider === p) ?? fail(`needs: ${t.id}: names: ${p} is no provider of the type`), v = valueOf(t, needs[t.id], m);
        if (typeof nm.default !== 'string') fail(`needs: ${t.id}: ${p} has names but no "default"`);
        if (v && rows.some((r) => r[0] === t.id && r[2] === v && r[1] !== p)) fail(`needs: ${t.id}: ${p} names ${v}, which another provider names`);
        for (const [k, s] of Object.entries(nm)) for (const f of k === 'default' ? [''] : famsOf(k, `needs: ${t.id}: ${p}`)) rows.push([t.id, p, v, f, s]);
    }
    return ['// ' + head('schema/auto/needs.json, schema/auto/types.json, schema/gpu.json', 'needs.json "names"'),
        '// Included by settings.h inside namespace pm after its enums (and its <limits>, <string_view>): FgMethodLabel (settings.h,',
        '// methods.h) and the page\'s capped words read it.', '#pragma once', '',
        'inline constexpr int kNoValue = std::numeric_limits<int>::min();   // a provider whose native is no value of its type\'s enum',
        'struct ProviderLabel { const char *type, *provider; int value; const char* family; const wchar_t* name; };   // family "" = the default',
        'inline constexpr ProviderLabel kProviderNames[] = {', ...rows.map(([t, p, v, f, s]) => `    { "${c(t)}", "${c(p)}", ${v ? `int(${v})` : 'kNoValue'}, "${c(f)}", L"${c(s)}" },`), '};',
        '// a type\'s value by the GPU\'s family id: that family\'s label, else (orDefault) the default; nullptr = the value has no label',
        'inline const wchar_t* ProviderName(std::string_view type, int value, std::string_view family, bool orDefault) {',
        '    const wchar_t* d = nullptr;',
        '    for (const ProviderLabel& r : kProviderNames) if (type == r.type && value == r.value) { if (!*r.family) d = orDefault ? r.name : d; else if (family == r.family) return r.name; }',
        '    return d;', '}', ''].join('\n');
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
        if (r.autoSay && !(r.kind === 'onoff' && r.autoSay.length > 1 && r.autoSay.every((w) => /^Auto \([^|]+\)$/.test(w)))) fail(`${f}: autoSay = "Auto (...)" per Auto state, on an onoff row`);
        // shut: the row does nothing yet (unless = the define that opens it); both pages grey it and say why
        if (r.shut && !(/^PM_[A-Z0-9_]+$/.test(r.shut.unless) && /^[^"]+\.$/.test(r.shut.why))) fail(`${f}: shut = { unless: a define, why: one sentence }`);
        // elsewhere: on a system none of whose engines takes the row the app shows it all the same, greyed, with this sentence
        if (r.elsewhere !== undefined && (r.page || !/^[^"]+\.$/.test(r.elsewhere))) fail(`${f}: elsewhere = one sentence, on a row of the page`);
        if (r.autoGate && !(r.autoSay && r.autoSay.length === 3)) fail(`${f}: autoGate = a row whose autoSay names off, on and the gated Auto`);
        for (const w of r.pageItems || []) if (!val.has(w)) fail(`${f}: pageItems names ${w}, no word of the row`);
        // the page's own marks: pageJoin [another numeric row, the word of this row its items take the place of]; perShow; capType = a
        // needs.json enum type (each item's capability, provider_caps.h kValueNeeds)
        if (r.pageJoin && !t.settings.some((y) => y.field === r.pageJoin[0] && y.field !== f && y.ctype !== 'string' && r.ctype !== 'string')) fail(`${f}: pageJoin = [another numeric row, a word of this row]`);
        if (r.pageJoin && !val.has(r.pageJoin[1])) fail(`${f}: pageJoin names ${r.pageJoin[1]}, no word of the row`);
        if (r.perShow !== undefined && r.perShow !== true) fail(`${f}: perShow is true or absent`);
        if (r.capType && !(JSON.parse(fs.readFileSync(path.join(root, 'schema/auto/needs.json'), 'utf8')).types[r.capType] || {}).enum) fail(`${f}: capType ${r.capType} is no enum type of needs.json`);
        if (r.suggest &&!(r.range && r.suggest.every((v) => /^\d+$/.test(v) && Number(r.range[0]) <= Number(v) && Number(v) <= Number(r.range[1])))) fail(`${f}: suggest = figures in the row's range`);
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
const everyRoute = (t) => t.everyRoute.flatMap((st) => t.stages[st] || fail(`everyRoute: no stage ${st}`));   // the rows every route takes, whatever its engine: the player shows them
function routes(t, R = rows(t)) {
    const byField = new Map(R.map((x) => [x.field, x])), stages = Object.keys(t.stages), seen = new Set();
    const stageOf = new Map(Object.entries(t.stages).flatMap(([st, l]) => l.map((f) => [f, st]))), every = new Set(everyRoute(t));
    return t.routes.map((r) => {
        const { hostDraws = [], forces = {}, caller = [], defaults = {}, byOption = [], keeps = {}, ways = [], onlyOn = {}, noLevels = [], cannot = [] } = r, anyEngine = (r.anyEngine || []).map((e) => ({ rows: r.rows, ...e })), has = (st) => r.stages.includes(st);
        if (!/^[a-z_]+$/.test(r.id) || seen.has(r.id) || !/^[a-z_]+$/.test(r.engine) || !('stages' in r) === !('rows' in r)) fail(`route ${r.id}: id twice, engine, or not one of stages / rows`);
        seen.add(r.id);
        for (const f of [...stageOf.keys(), ...caller, ...(r.rows || []), ...Object.keys(forces)]) if (!byField.has(f)) fail(`route ${r.id}: row ${f} unknown`);
        for (const [f, w] of Object.entries(forces)) if (!byField.get(f).val.has(w)) fail(`route ${r.id}: ${f} has no word ${w}`);
        for (const [f, w] of Object.entries(defaults)) if (!byField.has(f) || ![...byField.get(f).val.keys(), ...byField.get(f).reads.map(([x]) => x)].includes(w)) fail(`route ${r.id}: default ${f} = ${w}`);
        for (const [w, l] of Object.entries(keeps)) for (const f of l) if (!/^\w+$/.test(w) || !r.rows || !r.rows.includes(f) || !byField.get(f).option || Object.values(keeps).flat().indexOf(f) !== Object.values(keeps).flat().lastIndexOf(f)) fail(`route ${r.id}: keeps ${w}: ${f} is a row of the route with an option, once`);
        for (const st of hostDraws) if (st === 'core' || !(t.stages[st] || []).length || !(r.stages ? has(st) : t.stages[st].every((f) => r.rows.includes(f)))) fail(`route ${r.id}: hostDraws ${st}: one of its stages, or all rows of one, which its player's own drawing does in the engine's place`);
        for (const f of byOption) if (!byField.has(f) || !byField.get(f).option || !r.rows || r.rows.includes(f)) fail(`route ${r.id}: byOption ${f} needs an option and may not stand in rows`);
        for (const x of [...ways.filter((w) => !t.ways.includes(w)), ...(r.stages || []).filter((st) => st === 'none' || t.everyRoute.includes(st) || !stages.includes(st))]) fail(`route ${r.id}: ${x} unknown`);
        const used = (x) => every.has(x.field) || (r.rows ? r.rows.includes(x.field)
            : x.core.length ? has('core') && x.core.some((g) => !stages.includes(g.gate) || has(g.gate)) : !stageOf.has(x.field) || has(stageOf.get(x.field)));
        const lifted = cannot.filter((x) => x.unless).flatMap((x) => x.rows);   // fixed only where the player does not answer unless: the route takes the row
        for (const x of cannot) if ('unless' in x && (!t.answers.includes(x.unless) || !x.player || x.rows.some((f) => !(f in forces) || !used(byField.get(f))))) fail(`route ${r.id}: cannot ${x.rows}: unless is one of ${t.answers.join(', ')}, with the player's name, on rows the route runs and fixes`);
        const state = (x) => (x.field in forces && !lifted.includes(x.field) ? forces[x.field] : caller.includes(x.field) ? 'caller' : used(x) ? '' : 'unused');
        const why = cannot.flatMap((x) => x.rows.map((f) => [f, x.why, x.unless, x.player]));   // [row, the reason in plain words]: only what the route does not take from the user, once
        for (const [f, w, , player] of why) if (!w || why.filter(([g]) => g === f).length > 1 || !(byField.has(f) && (player || state(byField.get(f))))) fail(`route ${r.id}: cannot ${f}: a row it fixes or does not take, or that a player it names has not (unless, or on one system), once, with its why`);
        for (const [f, w] of Object.entries(onlyOn)) if (!byField.has(f) || state(byField.get(f)) || ways.length < 2 || !ways.includes(w)) fail(`route ${r.id}: onlyOn ${f}: a row it takes, and one of its several ways`);
        for (const f of noLevels) if (!byField.has(f) || !byField.get(f).rng || state(byField.get(f))) fail(`route ${r.id}: noLevels ${f}: a row it takes, with a range of which it knows the words alone`);
        for (const e of anyEngine) if (!e.as || !(e.rows || []).length || e.rows.some((f) => !byField.has(f) || state(byField.get(f)))) fail(`route ${r.id}: anyEngine: rows it takes, and a name (as)`);
        return { ...r, why, stages: r.stages ? [...r.stages, ...t.everyRoute] : [], hostDraws, forces, caller, defaults, byOption, ways, onlyOn, noLevels, anyEngine, keeps: new Map(Object.entries(keeps).flatMap(([w, l]) => l.map((f) => [f, w]))), state, name: 'kRoute' + camel(r.id) };
    });
}
// what a player cannot do on any of its routes, and why (routes[].cannot): the app's rows and the user guide
function whyNots(t, R, P) {
    const out = new Map();
    for (const r of P) for (const [f, why, , player] of r.why) for (const o of r.hosts) {
        const x = R.find((y) => y.field === f), key = `${player || o} ${f}`;
        if (!out.has(key) && (player || !(x && P.some((q) => q.hosts.includes(o) && !q.state(x))))) out.set(key, { player: player || t.hosts[o].name, named: !!player, field: f, label: x ? x.label : '', why });
    }
    return [...out.values()];
}
// the app's pages (schema/layout.json): every setting the app can offer stands in one place exactly once (a page or a block); a page with a
// summary (says: settings of its own) stands in exactly one list of pages, and nothing else does;
// the row itself says when it cannot: its page column, "no: <why>"
const layoutJson = () => JSON.parse(fs.readFileSync(path.join(root, 'schema/layout.json'), 'utf8'));
function layout(l, R, all) {
    const left = new Set(R.map((x) => x.key)), ids = new Set(), listed = l.tabs.flatMap((t) => t.cards.flatMap((x) => x.rows.flatMap((r) => r.pages || [])));
    const place = (k) => { if (!left.delete(k)) fail(`layout: ${k} ${all.some((x) => x.key === k) ? 'stands twice, or its row cannot be offered' : 'is no stored setting'}`); };
    for (const t of l.tabs) {
        if (!/^[a-z]+$/.test(t.id) || ids.has(t.id) || !t.label || !t.cards.some((x) => x.rows.length)) fail(`layout: page ${t.id}: id twice, no label or nothing in it`);
        ids.add(t.id);
        for (const x of t.cards) {
            if (x.fold && !x.label) fail(`layout: ${t.id}: a fold has a label`);
            for (const r of x.rows) if (typeof r === 'string') { place(r); const s = R.find((y) => y.key === r); if (!s.label || !s.tip) fail(`layout: ${r} has no label or no tip`); } else if (!r.pages) {
                if (!fs.existsSync(path.join(root, 'app/ui', r.block + '.js'))) fail(`layout: block ${r.block} has no page script`);
                r.holds.forEach(place);
                for (const w of Object.keys(r.about || {})) if (!r.holds.some((k) => R.find((y) => y.key === k).val.has(w))) fail(`layout: block ${r.block}: about names ${w}, no word of a setting it holds`);
            }
        }
        for (const k of t.says || []) if (!t.cards.some((x) => x.rows.includes(k))) fail(`layout: ${t.id} says ${k}, which is no setting of that page`);
        if (listed.filter((k) => k === t.id).length !== (t.says ? 1 : 0)) fail(`layout: page ${t.id}: one with a summary (says) stands in one list of pages, another in none`);
    }
    for (const k of listed) if (!ids.has(k)) fail(`layout: a list names ${k}, which is no page`);
    for (const b of l.top) if (!fs.existsSync(path.join(root, 'app/ui', b + '.js'))) fail(`layout: block ${b} has no page script`);
    if (left.size) fail(`layout: on no page: ${[...left].join(', ')}`);
    return l.tabs;
}
// where a row has no effect, for the app's tips and the user guide (guide_settings.js): the ways to run and the players that do without it, and why
function whereNot(t, P) {
    // ways: how or where a route runs (its ways column); a way is named for a row only where no route that runs so takes it, though its player has another that does
    const whys = whyNots(t, rows(t), P), whyOf = (x) => { const l = whys.filter((w) => w.field === x.field); return l.length ? { why: Object.fromEntries(l.map((w) => [w.player, w.why])) } : {}; };
    const takes = (x, r) => r.hosts.some((o) => P.some((q) => q.hosts.includes(o) && !q.state(x)));
    for (const r of P) if (r.hosts.some((o) => P.some((q) => q.engine !== r.engine && q.hosts.includes(o))) && (r.engine === 'pushcore' || r.anyEngine.length > 0) === (r.ways.length > 0)) fail(`route ${r.id}: where its player has routes of two engines, it names one of ways (${t.ways.join(', ')}), or it is pushcore's or beside every engine (anyEngine)`);
    const notOn = (x) => t.ways.filter((w) => { const l = P.filter((r) => r.ways.includes(w)); return l.every((r) => r.state(x) || (r.onlyOn[x.field] || w) !== w) && l.some((r) => takes(x, r)); });
    const levels = (x) => t.ways.filter((w) => P.some((r) => r.ways.includes(w) && r.noLevels.includes(x.field) && (r.onlyOn[x.field] || w) === w));   // ways to run that take its words, not its figures
    const but = (x) => P.flatMap((r) => r.anyEngine).filter((e) => e.rows.includes(x.field)).map((e) => e.as);   // a player whose own output does the row on every engine: out of notOn's sentence
    return (x) => { const w = notOn(x), b = but(x), l = levels(x); return { ...(w.length ? { notOn: w, ...(b.length ? { but: b } : {}) } : {}), ...(l.length ? { noLevels: l } : {}),
        notIn: hostsOfRoutes(t).filter((o) => !P.some((r) => r.hosts.includes(o) && !r.state(x))).map((o) => t.hosts[o].name).concat(whys.filter((w) => w.named && w.field === x.field).map((w) => w.player)), ...whyOf(x) }; };
}
// the app's view: per route only the stored rows it does not take from the user; per row what the host's table does not carry
// (players = those with no route that takes it); the pages
// what a row needs to have an effect (enabledIf, after those of its gates): a setting the page offers, earlier in the table (so no
// two rows can grey each other), by its words, and one every route that takes the row takes too (else the row works without it there).
// unless: per word of a "not" list a setting that lifts that word alone, by its words; it may stand later, as long as it does not hang on the row itself
function needs(x, t, R, P, tabs) {
    const offered = tabs.flatMap((tab) => tab.cards.flatMap((k) => k.rows)), gates = x.core.map((g) => t.gates[g.gate]);
    return Object.entries({ ...(gates.every(Boolean) ? Object.assign({}, ...gates) : {}), ...x.enabledIf }).map(([f, { unless, ...cond }]) => {
        const p = R.find((y) => y.field === f), [[op, words], more] = Object.entries(cond), bad = (why) => fail(`${x.field}: enabledIf ${f}: ${why}`);
        const without = (y) => P.find((r) => !r.state(x) && r.state(y)), wrong = (y, w) => !w || !w.length || w.some((v) => !y.words.some(([u]) => u === v));
        if (!p || !offered.includes(p.key) || R.indexOf(p) >= R.indexOf(x)) bad('no earlier row of the page');
        if (more || !['is', 'not'].includes(op) || wrong(p, words)) bad('is or not, with words of that row');
        const r = without(p); if (r) bad(`route ${r.id} takes the row without it`);
        if (!unless) return { key: p.key, [op]: words };
        const lifts = Object.entries(unless).map(([w, by]) => {
            const [[g, { is }], two] = Object.entries(by), q = R.find((y) => y.field === g);
            if (op !== 'not' || !words.includes(w)) bad(`unless ${w}: no word of its "not" list`);
            if (two || !q || !offered.includes(q.key) || (q.enabledIf || {})[x.field] || wrong(q, is) || is.length > 1 || without(q)) bad(`unless ${w}: one row of the page that does not hang on this one, is with one of its words, on every route of this one`);
            return [w, { key: q.key, is }];
        });
        return { key: p.key, [op]: words, unless: Object.fromEntries(lifts) };
    });
}
function genSettingsJs(t, l = layoutJson()) {
    const all = rows(t).filter((x) => x.key && x.store !== 'ini'), R = all.filter((x) => !x.page), P = routes(t), tabs = layout(l, R, all);
    for (const x of hostsOfRoutes(t)) if (!t.hosts[x] || !t.hosts[x].name) fail(`host ${x} has no name`);
    // now: a change of the row counts while a video plays (its apply column), in every player that uses it
    const now = (x) => x.apply !== 'stream' ? { now: true } : {};
    const where = whereNot(t, P);
    const of = (x) => { const n = needs(x, t, R, P, tabs); return { label: x.label, ...where(x),
        ...(x.say ? { say: x.say } : {}), ...(x.unit ? { unit: x.unit } : {}), ...(x.rng ? { step: Number(x.step || 1) } : {}), ...(x.rng && x.core.length && x.core[0].def ? { at: x.core[0].def } : {}), ...(n.length ? { needs: n } : {}) }; };
    const texts = R.map((x) => `    ${JSON.stringify(x.key)}:${JSON.stringify({ ...of(x), ...now(x) })}`);
    const lines = P.map((r) => {
        const st = R.map((x) => [x.key, r.state(x)]).filter(([, v]) => v), of = (w) => st.filter(([, v]) => v === w).map(([k]) => k);
        return '    ' + JSON.stringify({ id: r.id, label: r.label, engine: r.engine, hosts: r.hosts, unused: of('unused'), caller: of('caller'),
            fixed: Object.fromEntries(st.filter(([, v]) => v !== 'unused' && v !== 'caller')) });
    });
    return jsFile(SHEAD, 'pm_settings.js', 'PmSettings', 'PmSettings.routes, .rows (by registry value name), .top, .tabs', `{ routes: [\n${lines.join(',\n')}\n], rows: {\n${texts.join(',\n')}\n}, top: ${JSON.stringify(l.top)}, tabs: [\n${tabs.map((x) => '    ' + JSON.stringify(x)).join(',\n')}\n] }`);
}

// the property page (layout.json page): its dialog, written from one row component (caption | control | Now line) in 1 or 2
// columns, and its row table (control, caption control, descriptor row, group). A control resource.h lacks, a caption with no
// control id, or a page dialog written by hand into the rc fails (a row's caption and tooltip are its label and tip).
const PAGE = { out: 'routes/dshow/src/page_table.h', dlg: 'routes/dshow/src/page_dialog.rc', rc: 'routes/dshow/src/PushMpcFilter.rc', res: 'routes/dshow/src/resource.h', dialog: 'IDD_PUSHMPC_PAGE' };
// dialog units: page margin and width, row pitch, caption width (2 lines), control width in 1 / 2 columns, column step, box insets
const PM = { x: 7, w: 278, pitch: 18, lbl: 62, lblH: 16, ctl: [100, 64], col: 135, box: { pad: 8, top: 14, bottom: 4 } };
function genPage(t, l = layoutJson(), rc = fs.readFileSync(path.join(root, PAGE.rc), 'utf8'), res = fs.readFileSync(path.join(root, PAGE.res), 'utf8')) {
    const R = rows(t), seen = new Set(), out = [], ids = new Set([...res.matchAll(/^#define\s+(IDC_PM_\w+)\s/gm)].map((m) => m[1])), dlg = [];
    if (new RegExp(`^${PAGE.dialog}\\s+DIALOGEX`, 'm').test(rc) || !rc.includes(`#include "${path.basename(PAGE.dlg)}"`)) fail(`page: ${PAGE.rc} holds ${PAGE.dialog} or lacks #include "${path.basename(PAGE.dlg)}"; the page dialog is generated`);
    const id = (n) => { if (!ids.has('IDC_PM_' + n)) fail(`page: IDC_PM_${n} is not in ${path.basename(PAGE.res)}`); return 'IDC_PM_' + n; };
    const put = (kind, text, ctl, x, y, w, h, style) => { if (text && ctl === '-1') fail(`page: caption "${text}" has no control id`);
        dlg.push(`    ${kind.padEnd(16)}${kind === 'EDITTEXT' || kind === 'COMBOBOX' ? '' : `"${text}", `}${ctl}, ${x}, ${y}, ${w}, ${h}${style ? ', ' + style : ''}`); };
    let y = PM.x;
    put('LTEXT', '', '-1', PM.x + PM.w, 0, 300 - PM.x - PM.w, 8);   // keeps the page 300 units wide: room for its scroll bar (hosts size the page to its controls)
    l.page.forEach((g, gi) => {
        if (g.fold && !g.label) fail(`page: group ${gi}: a fold has a label`);
        const cols = g.cols || 1, x0 = PM.x + (g.label ? PM.box.pad : 0), w = PM.w - (g.label ? 2 * PM.box.pad : 0), top = y, at = dlg.length;
        if (g.label) y += PM.box.top;
        let c = 0;
        for (const e of g.rows) {
            if (!Array.isArray(e)) {   // a block: on its own line
                const b = (l.pageBlocks || {})[e.block]; if (!b) fail(`page: block ${e.block} is not in pageBlocks`);
                if (c) { y += PM.pitch; c = 0; }
                for (const [kind, text, ctl, dx, dy, bw, bh, style] of b.pieces) put(kind, text, ctl === '-1' ? '-1' : id(ctl), x0 + dx, y + dy, bw || w - dx, bh, style);
                y += b.h; continue;
            }
            const [key, ctl, mode] = e, x = R.find((r) => r.key === key), line = mode === 'line';   // "line": the row's words need a whole line
            if (!x) fail(`page: ${key} is no stored setting`);
            if (seen.has(key) || !/^[A-Z0-9]+$/.test(ctl) || (mode !== undefined && !line)) fail(`page: ${key} stands twice, its control ${ctl} is no IDC_PM_ name or its mode ${mode} is not "line"`);
            if (!x.label || !x.tip) fail(`page: ${key} has no label or no tip`);
            if (line && c) { y += PM.pitch; c = 0; }
            const box = x.kind === 'dwordbool', cx = x0 + c * PM.col, cw = line || (c === cols - 1 && cols > 1) ? x0 + w - cx - PM.lbl - 1 : PM.ctl[cols - 1];   // a line and the last of 2 columns reach the right edge
            // the row's kind, from its columns; a row none fits stops the generator (the walk has no silent skip)
            const kind = box ? 'Check' : x.ctype === 'string' ? 'Text'
                : x.pageJoin ? 'Joined' : x.suggest ? 'Figure' : x.words.length || x.rng ? 'Choice' : fail(`page: ${key}: no row kind (ctype ${x.ctype}, no words)`);
            seen.add(key); out.push({ x, ctl: id(ctl), lbl: box ? '0' : id(ctl + '_LBL'), group: g.fold ? 1 : 0, w: cw, kind });
            if (box) put('AUTOCHECKBOX', '', id(ctl), cx, y, PM.lbl + 1 + cw, 10);
            else {
                put('LTEXT', '', id(ctl + '_LBL'), cx, y + 2, PM.lbl, PM.lblH, 'SS_NOTIFY');   // the caption: up to two lines, mouse messages for its tooltip
                put('COMBOBOX', '', id(ctl), cx + PM.lbl + 1, y, cw, 200, `${x.rng && x.kind !== 'choice' ? 'CBS_DROPDOWN' : 'CBS_DROPDOWNLIST'} | WS_VSCROLL | WS_TABSTOP`);   // a free number: typed
            }
            const nx = cx + PM.lbl + 1 + cw + 6;
            if (cols === 1 && ids.has(`IDC_PM_${ctl}_NOW`)) put('LTEXT', '', `IDC_PM_${ctl}_NOW`, nx, y + 2, x0 + w - nx, 8, 'SS_ENDELLIPSIS');
            if (line || ++c === cols) { y += PM.pitch; c = 0; }
        }
        if (c) y += PM.pitch;
        if (g.label) { y += PM.box.bottom; dlg.splice(at, 0, `    ${'GROUPBOX'.padEnd(16)}"${g.label}", ${id('ADV_GROUP')}, ${PM.x}, ${top}, ${PM.w}, ${y - top}`); }
    });
    const dialog = [`// ${head('schema/layout.json (page, pageBlocks) and schema/settings.json', 'the JSON')}`,
        `${PAGE.dialog} DIALOGEX 0, 0, 300, ${y + PM.box.bottom}`, 'STYLE DS_SETFONT | DS_CONTROL | WS_CHILD', 'FONT 8, "MS Shell Dlg", 400, 0, 0x1', 'BEGIN', ...dlg, 'END', ''].join('\n');
    const table = [`// ${head('schema/layout.json (page) and schema/settings.json', 'the JSON')}`,
        '// The property page\'s rows in order: the control, its caption (0: a check box, its own caption), the descriptor row (label,',
        '// tip: settings_table.h), group 1 = behind the Advanced button, w = the control\'s width in dialog units.', '#pragma once', '#include "resource.h"', '#include "../../../logic/settings/settings_table.h"', '',
        'namespace pm { namespace page {', 'enum class Kind { Check, Text, Figure, Choice, Joined };   // check box, a list\'s text, typed figure, drop-down, one drop-down for two rows',
        'struct Row { int ctl, lbl, row, group, w; Kind kind; };', `inline constexpr int kLabelW = ${PM.lbl}, kLabelH = ${PM.lblH};   // a caption's field, dialog units: two lines`, 'inline constexpr Row kRows[] = {',
        ...out.map((r) => `    { ${r.ctl}, ${r.lbl}, settings::kRow_${r.x.field}, ${r.group}, ${r.w}, Kind::${r.kind} },`), '};', '}}  // namespace pm::page', ''].join('\n');
    return { [PAGE.out]: table, [PAGE.dlg]: dialog };
}

function genSettings(t) {
    const R = rows(t), P = routes(t, R), engines = [...new Set(P.map((r) => r.engine))];
    // the rows with a member in pm::Settings: all but those only Kodi's routes take (the add-on keeps them, Kodi stores them)
    const kodiOnly = (x) => x.kodi && P.every((r) => r.state(x) === 'unused' || String(r.hosts) === 'kodi'), M = R.filter((x) => !kodiOnly(x));
    for (const x of R) if (kodiOnly(x) && x.store !== 'none') fail(`${x.field}: a row only Kodi takes is stored by Kodi (store none)`);
    const L = [`// ${SHEAD}`, '#pragma once', '', 'namespace pm { namespace settings {', ''];
    const bits = (p, l) => l.forEach((x, i) => L.push(`inline constexpr unsigned ${p}_${x} = 1u << ${i};`));
    const mask = (p, l) => l.map((x) => `${p}_${x}`).join(' | ') || '0u';
    const only = (r, f) => { const w = r.why.find(([g, , u]) => g === f && u); return w ? `if (!(answers & settings::kAnswer_${w[2]})) ` : ''; };
    bits('kHost', hostsOfRoutes(t)); bits('kEngine', engines); bits('kStage', Object.keys(t.stages).filter((x) => x !== 'none')); bits('kAnswer', t.answers);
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
        '    const char* shut;   // why the row does nothing yet, so the pages grey it ("": it works)',
        '    const char* elsewhere;   // why a system none of whose engines takes the row does without it ("": the app does not draw it there)',
        '    unsigned engines;   // the engines of those routes', '    unsigned routes;    // the routes that take the row from the user (bit = pm::RouteId)', '    List list;',
        '    bool page;          // on the app\'s page (the row\'s page column: absent = yes)', '    const char* unit;   // a ranged row\'s figures read value + unit (the app\'s host and the property page alike)',
        '    const char* autoSay;   // the Auto item\'s word per Auto state the page finds at run time, | between ("": the row\'s word)',
        '    const char* suggest;   // the figures a typed row\'s list offers, | between',
        '    const char* pageItems;   // the property page\'s items: words in its order, | between; a value left out shows as the first ("": the words)',
        '    int joinRow; double joinAt;   // pageJoin: the row (-1 none) whose items take the place of this row\'s item joinAt in its one drop-down',
        '    bool perShow;   // kept per show while one plays (the caller\'s, not the page walk\'s)', '    const char* capType;   // a capped row: its needs.json type ("": none)', '};',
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
        if (x.shut) L.push(`#ifdef ${x.shut.unless}`, `inline constexpr const char* kShut_${x.field} = "";`, '#else', `inline constexpr const char* kShut_${x.field} = "${c(x.shut.why)}";`, '#endif');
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
            + `${mask('kHost', x.reach)}, "${c(x.label)}", "${c(x.tip)}", ${x.shut ? 'kShut_' + x.field : '""'}, "${c(x.elsewhere || '')}", ${mask('kEngine', on)}, 0x${takes.reduce((m, v, i) => m + (v ? 2 ** i : 0), 0).toString(16)}u, ${listName(x)}, ${!x.page}, "${c(x.unit || '')}", "${c((x.autoSay || []).join('|'))}", "${(x.suggest || []).join('|')}", "${c((x.pageItems || []).join('|'))}", `
            + `${x.pageJoin ? R.findIndex((y) => y.field === x.pageJoin[0]) : -1}, ${x.pageJoin ? x.val.get(x.pageJoin[1]) : 0}, ${!!x.perShow}, "${c(x.capType || '')}"},`);
    }
    L.push('};', `inline constexpr int kCount = ${R.length};`, '',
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
        'struct Route {', '    const char* id; const char* label; const char* engine;', '    unsigned stages;      // settings::kStage_*: what a pushcore route runs (0: another engine)', '    unsigned hostDraws;   // what its player\'s own drawing does over every picture, so no engine is asked for it',
        '    bool callerTarget;    // the output size is the caller\'s, not the UpscaleTarget row\'s',
        '    int forces;           // how many rows ForRoute fixes', '};', 'inline constexpr Route kRoutes[kRouteCount] = {',
        ...P.map((r) => `    {"${c(r.id)}", "${c(r.label)}", "${r.engine}", ${mask('settings::kStage', r.stages)}, ${mask('settings::kStage', r.hostDraws)}, ${r.caller.includes('target')}, ${Object.keys(r.forces).length}},`), '};',
        '// the route\'s settings: its fixed words over the user\'s (an in-memory copy; the store is never written). answers: what its player says of itself, settings::kAnswer_*',
        'template <class S> S ForRoute(S s, RouteId r, [[maybe_unused]] unsigned answers = 0)', '{', '    switch (r) {',
        ...P.filter((r) => Object.keys(r.forces).length).map((r) => `    case ${r.name}: ${R.filter((x) => x.field in r.forces).map((x) => `${only(r, x.field)}s.${x.field} = decltype(s.${x.field})(${x.val.get(r.forces[x.field])});`).join(' ')} break;`),
        '    default: break;', '    }', '    return s;', '}',
        '// the settings as an engine sees them: the rows every route takes (everyRoute) at their defaults, since no engine reads them; with a player, also those its own drawing does (hostDraws), whichever engine makes its pictures',
        'template <class S> S EnginePart(S s, RouteId player = kRouteCount)', '{', ...R.filter((x) => everyRoute(t).includes(x.field)).map((x) => `    s.${x.field} = ${val(x, false)};`), '    [[maybe_unused]] const unsigned drawn = player < kRouteCount ? kRoutes[player].hostDraws : 0u;',
        ...[...new Set(P.flatMap((r) => r.hostDraws))].map((st) => `    if (drawn & settings::kStage_${st}) { ${R.filter((x) => t.stages[st].includes(x.field)).map((x) => `s.${x.field} = ${val(x, false)};`).join(' ')} }`), '    return s;', '}',
        '// what a route itself says of a row (routes[].defaults, routes[].byOption, routes[].keeps). word: its own default where nothing is stored, as a store',
        '// typed by hand takes it (nullptr: the row\'s). byOption: the route takes the row from its option alone, the stored value is not its own',
        '// keeps: the option text that means not given there (nullptr: none)', 'struct RouteRow { RouteId route; int row; const char* word; bool byOption; const char* keeps; };', 'inline constexpr RouteRow kRouteRows[] = {',
        ...P.flatMap((r) => [...new Set([...Object.keys(r.defaults), ...r.byOption, ...r.keeps.keys()])].map((f) => `    {${r.name}, ${R.findIndex((x) => x.field === f)}, ${f in r.defaults ? `"${c(r.defaults[f])}"` : 'nullptr'}, ${r.byOption.includes(f)}, ${r.keeps.has(f) ? `"${c(r.keeps.get(f))}"` : 'nullptr'}},`)), '};',
        '// why a route does not take a row (routes[].cannot)', 'struct RouteWhy { RouteId route; int row; const char* why; unsigned unless; };   // unless: the settings::kAnswer_* that lifts it', 'inline constexpr RouteWhy kRouteWhy[] = {',
        ...P.flatMap((r) => r.why.filter(([, , u, player]) => u || !player).map(([f, w, u]) => [r.name, R.findIndex((x) => x.field === f), w, u]).filter(([, i]) => i >= 0).map(([n, i, w, u]) => `    {${n}, ${i}, "${c(w)}", ${mask('settings::kAnswer', u ? [u] : [])}},`)), '};', '', '}  // namespace pm', '');
    return L.join('\n');
}

// ---- the settings -> core wire table (the rows with a `core` column, WIRE-A1 design s2): logic/settings/core_wire_table.h.
// Pure data for logic/settings/core_wire.h: each row's settings descriptor index, member and targets (E-ABI bit, field
// offset, slice, gate; live = the row's apply is live); an impl row also names its switch type and providers (checked against the core's kImplSlots).
const WHEAD = head('schema/settings.json (core column)', 'the JSON');
// the ABI's words that are one bit each: two lanes that take the same next bit merge without a conflict, and each would then switch the other's setting
function bitWords(abi = fs.readFileSync(path.join(root, 'engine/include/pushmpc/pushcore_abi.h'), 'utf8')) {
    for (const family of ['EXT']) {
        const words = [...abi.matchAll(new RegExp(`^#define (PUSHCORE_${family}_\\w+) (?:(\\d+)u|\\(1u << (\\d+)\\))`, 'gm'))].map((m) => [m[1], m[2] ? Number(m[2]) : 2 ** m[3]]), by = new Map();
        for (const [name, v] of words.filter(([n]) => !n.endsWith('_ALL'))) {
            if (!Number.isInteger(Math.log2(v))) fail(`pushcore_abi.h: ${name} (${v}) is not one bit`);
            if (by.has(v)) fail(`pushcore_abi.h: ${by.get(v)} and ${name} are both bit ${v}`);
            by.set(v, name);
        }
        const all = words.find(([n]) => n.endsWith('_ALL')), sum = [...by.keys()].reduce((x, v) => x + v, 0);
        if (!by.size || (all && all[1] !== sum)) fail(`pushcore_abi.h: the ${family} words add up to ${sum}${all ? `, ${all[0]} is ${all[1]}` : ''}`);
    }
}
function genCoreWire(t) {
    bitWords();
    const R = rows(t), C = R.map((x, i) => ({ ...x, desc: i })).filter((x) => x.core.length);
    const L = [`// ${WHEAD}`, '#pragma once', '#include <cstddef>', '#include <cstdint>', '#include <cstring>', '#include "eabi_gates.h"', '',
        'namespace pm { namespace wire {', '',
        'using Gate = pushmpc::eabi::Gate;   // the run fact a target needs (None: always); the core gates with the same table',
        'struct Target { uint32_t bit; size_t offset; uint32_t shift, mask; Gate gate; bool live; int64_t def; };   // mask = the slice, in place; def = the core default of the slice (core column "def"), -1 = none',
        'struct Row { int desc; const Target* targets; int nTargets; const char* implType; const char* const* providers; int nProviders; };', ''];
    const stored = (f, w) => R.find((y) => y.field === f).words.find(([v]) => v === w)[1];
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
        '// the steps a frame generation method does not have (settings.json enabledIf fgMethod "not"): the row here, the method as it is stored; the row and its value that bring them all the same with that method (its "unless"; -1 = none)',
        'struct NoStep { int row, method, unlessRow, unless; };', `inline constexpr NoStep kNoStep[] = { ${C.flatMap((x, i) => { const m = (x.enabledIf || {}).fgMethod || {}; return (m.not || []).map((w) => { const [g, u] = Object.entries((m.unless || {})[w] || {})[0] || []; return `{${i}, ${stored('fgMethod', w)}, ${g ? C.findIndex((y) => y.field === g) : -1}, ${g ? stored(g, u.is[0]) : 0}}`; }); }).join(', ')} };`,
        `inline constexpr bool kAutoGate[] = { ${R.map((x) => String(!!x.autoGate)).join(', ')} };   // per descriptor row: the core gates its Auto (autoGate; settings.h AutoSwitch)`,
        '// the rows\' live fills (settings.json fills): the members and extension bits setSettings alone takes', 'inline void CopyLiveFills(PushCoreSettings& to, const PushCoreSettings& from)', '{',
        ...R.flatMap((x) => x.fills || []).map((m) => (m.startsWith('ext:') ? `    to.extMask = (to.extMask & ~uint32_t(PUSHCORE_EXT_${m.slice(4)})) | (from.extMask & PUSHCORE_EXT_${m.slice(4)});`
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

// one data file as C++ string literals, its exact bytes
function embedded(rel) {
    const text = fs.readFileSync(path.join(root, rel), 'utf8');
    if (text.includes('\r')) throw new Error(`${rel}: CR found (files are LF)`);
    if (!text.endsWith('\n')) throw new Error(`${rel}: no final newline`);
    JSON.parse(text);   // well-formed only; every other rule is the run-time reader's
    return text.slice(0, -1).split('\n').map((line) => '        ' + lit(line));
}

// a data file of schema/auto as one built-in text: what a program has where the part's own copy is missing or older; more: lines before it
function genText(rel, ns, name, more = []) {
    return [`// ${head(rel, 'the JSON file')}`, '#pragma once', '', `namespace pm { namespace ${ns} { namespace builtin {`, '', ...more, `inline constexpr const char ${name}[] =`, ...embedded(rel), '        ;', '',
        `} } }  // namespace pm::${ns}::builtin`, ''].join('\n');
}

// the first estimates of what each method costs (logic/auto/first_costs.h reads them): each row says where it is from, a family is gpu.json's
function genFirstCosts() {
    const rel = 'schema/auto/first_costs.json', t = JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'));
    const families = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')).families.map((f) => f.name);
    for (const r of t.rows) if (!r.source || (r.family && !families.includes(r.family))) fail(`${rel}: ${r.id}: ${r.source ? `no family ${r.family}` : 'no source'}`);
    return genText(rel, 'first', 'kFirstCosts', [`inline constexpr int kFirstCostsFormat = ${t.format};`]);
}

function genPolicy() {
    const T = JSON.parse(fs.readFileSync(path.join(root, 'schema/auto/types.json'), 'utf8'));
    const L = [`// ${POLHEAD}`, '#pragma once', '', 'namespace pm { namespace policy { namespace builtin {', '',
        'struct File { const char* id; const char* bytes; };   // id "types" = types.json; others = a built-in preset', '',
        `inline constexpr int kFormat = ${T.format}, kFormatOldest = ${T.oldest};   // the interface auto-data as this program speaks it (types.json's head; schema/components.json): the newest format it knows, the oldest it reads`, '',
        'inline constexpr File kFiles[] = {'];
    for (const [id, rel] of inputs()) {
        L.push(`    {"${id}",`, ...embedded(rel), '    },');
    }
    L.push('};', '', '} } }  // namespace pm::policy::builtin', '');
    return L.join('\n');
}

// ---- the code inside a hand-written Lua file: each part stands between two marker lines, everything else there is the file's own.
// scripts (settings.json) = the script options mpv.conf may set, per file; colour.json = mpv's colour names -> H.273 codes;
// names.json env.lua = the Lua files that read the environment: base/env.h's Lua side (names_test section 7 checks the calls' names)
const luaVal = (v) => (typeof v === 'string' ? `"${cEsc(v)}"` : /^-?\d+$/.test(v.source) ? v.source : fail(`Lua value ${JSON.stringify(v)}`));
const luaTables = (t) => Object.entries(t).map(([name, o]) => `local ${name} = {\n${Object.entries(o).map(([k, v]) => `    ["${cEsc(k)}"] = ${luaVal(v)},`).join('\n')}\n}`).join('\n');
const LUA_ENV = ['-- the environment reader (base/env.h): pm_env(name) = the value, nil when unset; pm_env_nonempty(name): nil when unset or empty',
    'local function pm_env(name) return os.getenv(name) end',
    'local function pm_env_nonempty(name) local v = pm_env(name); if v ~= nil and v ~= "" then return v end end'].join('\n');
// the install's folder for a script beside it or elsewhere, in pm_data_root.h InstallRoot's order without its registered filter (Lua reads no registry)
const ROOT_SAYS = "the install's folder, as pm_data_root.h InstallRoot finds it: the first folder above this script that holds the deployed filter, else PUSHMPC_DATA_DIR, else the data root";
const rootTail = (v, base) => { const s = v.replace(base, ''); if (s === v || /[%~]/.test(s)) fail(`the data root ${v} does not start with ${base}`); return s.replace(/[\\/]/g, '/'); };
const luaRoot = (n) => `-- ${ROOT_SAYS}; nil = no home
local script_dir = (debug.getinfo(1, "S").source or ""):match("^@(.*)[/\\\\][^/\\\\]*$")
local function install_root()
    local d = script_dir
    while d do
        local f = io.open(d .. "/filter/manifest.txt", "rb")
        if f then f:close(); return d end
        d = d:match("^(.*)[/\\\\][^/\\\\]*$")
    end
    if pm_env_nonempty("PUSHMPC_DATA_DIR") then return pm_env("PUSHMPC_DATA_DIR") end
    if package.config:sub(1, 1) == "\\\\" then return pm_env("LOCALAPPDATA") and pm_env("LOCALAPPDATA") .. "${rootTail(n.kDataRootWin, '%LOCALAPPDATA%')}" end
    local data = pm_env_nonempty("XDG_DATA_HOME") or (pm_env("HOME") and pm_env("HOME") .. "/.local/share")
    return data and data .. "${rootTail(n.kDataRootLinux, '~/.local/share')}"
end`;
const pyRoot = (n) => `# ${ROOT_SAYS}
def pm_install_root(d):
    while d and os.path.dirname(d) != d:
        if os.path.isfile(os.path.join(d, "filter", "manifest.txt")):
            return d
        d = os.path.dirname(d)
    home = os.path.expanduser("~")
    if os.environ.get("PUSHMPC_DATA_DIR"):
        return os.environ["PUSHMPC_DATA_DIR"]
    if sys.platform == "win32":
        return os.environ.get("LOCALAPPDATA", "") + "${rootTail(n.kDataRootWin, '%LOCALAPPDATA%')}"
    if sys.platform == "darwin":
        return home + "${rootTail(n.kDataRootMac, '~')}"
    return (os.environ.get("XDG_DATA_HOME") or home + "/.local/share") + "${rootTail(n.kDataRootLinux, '~/.local/share')}"`;
function splice(text, rel, src, body, marked = [], mark = (s) => `-- ${s}`) {   // marked: the regions written, which check-structure compares to the tree's marked regions; mark: the file's comment
    const open = mark(head(src, 'the JSON')), close = mark('end of the generated tables');
    const [before, ...rest] = text.split(`${open}\n`), end = (rest[0] || '').indexOf(`${close}\n`);
    if (rest.length !== 1 || end < 0 || rest[0].slice(0, end).includes('GENERATED by')) fail(`${rel}: the marker lines of ${src} must stand there once each`);
    marked.push(`${open}\n${body}\n${close}`);
    return `${before}${open}\n${body}\n${rest[0].slice(end)}`;
}
function genLua(marked = {}) {
    const rd = (rel) => JSON.parse(fs.readFileSync(path.join(root, rel), 'utf8'), (k, v, ctx) => (typeof v === 'number' ? { source: ctx.source } : v));
    const out = {}, colour = rd('schema/colour.json');
    const put = (rel, src, body, mark) => { out[rel] = splice(out[rel] ?? fs.readFileSync(path.join(root, rel), 'utf8'), rel, src, body, marked[rel] ??= [], mark); };
    for (const rel of colour.files) put(rel, 'schema/colour.json', luaTables(colour.tables));
    const env = rd('schema/names.json').env, id = Object.values(load().groups).flat(), at = Object.fromEntries(['kDataRootWin', 'kDataRootLinux', 'kDataRootMac'].map((k) => [k, (id.find((x) => x.id === k) || fail(`no ${k}`)).value]));
    const own = (k) => (k[0] === '@' ? (id.find((x) => x.id === k.slice(1)) || fail(`no ${k}`)).value.replace(/^pushmpc-/, '') : k);   // an option other code reads too: its name in names.json
    for (const [rel, opts] of Object.entries(rd('schema/settings.json').scripts)) put(rel, 'schema/settings.json', luaTables({ opts: Object.fromEntries(Object.entries(opts).map(([k, v]) => [own(k), v])) }));
    for (const rel of env.lua) put(rel, 'schema/names.json', env.installRoot.includes(rel) ? `${LUA_ENV}
${luaRoot(at)}` : LUA_ENV);
    for (const rel of env.installRoot.filter((x) => !env.lua.includes(x))) put(rel, 'schema/names.json', pyRoot(at), (s) => `# ${s}`);
    return out;
}

// ---- Auto's orders per card (auto_orders.js): the block of setup.sh and the user guide's table (pm_gpu.ps1 has its rows from gpuTable); the guide's tables of settings (guide_settings.js); and what else the pages say from a table
const autoOrders = () => require('./auto_orders').load(root, needsData().valueOf);
function genOrderTexts(marked = {}) {
    const A = autoOrders(), src = 'schema/auto/types.json, schema/auto/needs.json, schema/gpu.json';
    const put = (rel, body, mark) => [rel, splice(fs.readFileSync(path.join(root, rel), 'utf8'), rel, src, body, marked[rel] ??= [], mark)];
    const md = (s) => `<!-- ${s} -->`, guide = 'docs/user-guide.md', t = settingsTable(), R = rows(t);
    const out = Object.fromEntries([put('integrations/linux/setup.sh', require('./auto_orders').sh(A, shEsc), (s) => `# ${s}`), put(guide, require('./auto_orders').md(A), md)]);
    const cannot = whyNots(t, R, routes(t, R)).map((w) => `- **${w.player}**: ${w.label && `no ${w.label}, `}${w.why}.`);   // the guide's list of what a player cannot do
    out[guide] = splice(out[guide], guide, 'schema/settings.json', ['', ...cannot, ''].join('\n'), marked[guide], md);
    const P = routes(t, R), offered = R.filter((x) => x.key && x.store !== 'ini');   // and its tables of every setting the app offers
    out[guide] = splice(out[guide], guide, 'schema/settings.json, schema/layout.json', require('./guide_settings').md(t, R, P, layout(layoutJson(), offered.filter((x) => !x.page), offered), whereNot(t, P)), marked[guide], md);
    // the engine this version carries, on its own release page; an older version's page keeps what it said
    const pinFile = 'scripts/engine-pin.json', pin = JSON.parse(fs.readFileSync(path.join(root, pinFile), 'utf8')), number = (x) => x.tag.replace(/^v/, ''), page = `docs/release-notes-${fs.readFileSync(path.join(root, 'packaging/version.txt'), 'utf8').trim()}.md`;
    if (!pin.engineName.includes(` ${number(pin.engine)} `)) fail(`${pinFile}: engineName "${pin.engineName}" is not of ${pin.engine.tag}`);
    if (fs.existsSync(path.join(root, page))) out[page] = splice(fs.readFileSync(path.join(root, page), 'utf8'), page, pinFile, `\nEngine: ${pin.engineName} (it carries the frame generation and sharpening parts of PushFPS ${number(pin.pushfpsLayer)}).\n`, marked[page] ??= [], md);
    return out;
}

// ---- the browser extension's switches (settings.json browser): { id: on at first }, for routes/browser/pack.js
function browserSwitches(t) {
    const out = {};
    for (const { id, row, default: own } of t.browser.switches) {
        const r = row === undefined ? null : t.settings.find((x) => x.field === row) || fail(`browser ${id}: no row ${row}`), word = own ?? r?.default;
        if (!/^[a-z]+$/.test(id) || id in out || (own !== undefined && !['On', 'Off'].includes(own)) || word === undefined) fail(`browser ${id}: id twice, or its default is not On, Off or a row's`);
        out[id] = word !== 'Off';
    }
    return out;
}
// ---- Kodi's settings page (settings.json kodi: its groups of rows; each row's kodi column: id, level, caption and help string ids, options, and the conditions it depends on).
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
            const when = ['visible', 'enable'].filter((w) => c[w]);   // where Kodi shows the row, and where it is not grey: conditions as a skin writes them
            if (when.some((w) => /[<>&"]/.test(c[w]))) fail(`kodi ${c.id}: a condition is plain text`);
            for (const n of when.flatMap((w) => c[w].match(/[A-Za-z]+(\.[A-Za-z0-9]+)+/g) || [c[w]])) if (!k.knows.includes(n)) fail(`kodi ${c.id}: ${n} is not on the list (kodi.knows) of names read in Kodi's own xbmc/GUIInfoManager.cpp, 21.3 and 22.0rc2: Kodi takes a name it doesn't know as empty and says nothing`);
            if (when.length) S.unshift(`${I(10)}<dependencies>`, ...when.flatMap((w) => [`${I(12)}<dependency type="${w}">`, `${I(14)}<condition on="property" name="InfoBool">${c[w]}</condition>`, `${I(12)}</dependency>`]), `${I(10)}</dependencies>`);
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

// what a route takes only the words of (routes[].noLevels): a file of its own, for the hosts' log line alone asks it (route_tells.h) and the core reads the table
const genRouteWords = (t) => [`// ${head('schema/settings.json (routes: noLevels)', 'the JSON')}`, '#pragma once', '#include "settings_table.h"', '', 'namespace pm {', '',
    '// the route takes this row but for its figures, which change nothing there',
    'inline constexpr bool RouteWordsOnly(RouteId r, int row)', '{', '    switch (r) {',
    ...routes(t).filter((r) => r.noLevels.length).map((r) => `    case ${r.name}: return ${r.noLevels.map((f) => `row == settings::kRow_${f}`).join(' || ')};`),
    '    default: return false;', '    }', '}', '', '}  // namespace pm', ''].join('\n');

// the GPU family table (schema/gpu.json): the core's rows (included by caps.h after its GpuFamily enum) and Setup's (rows + Get-GpuFamily)
const GHEAD = head('schema/gpu.json', 'gpu.json');
function gpuTable() {
    const g = JSON.parse(fs.readFileSync(path.join(root, 'schema/gpu.json'), 'utf8')), ids = g.families.map((f) => f.id);
    const fam = (id) => (ids.includes(id) ? id : fail(`gpu.json: unknown family ${id}`)), name = (id) => g.families[ids.indexOf(fam(id))].name;
    const plain = (w) => w.replace(/^kCap|^PUSHCORE_CAP_|_/g, '').toLowerCase();   // the same word in both spellings: kCapFsr4Fg, PUSHCORE_CAP_FSR4_FG
    const abi = [...fs.readFileSync(path.join(root, 'engine/include/pushmpc/pushcore_abi.h'), 'utf8').matchAll(/^#define (PUSHCORE_CAP_\w+) (\d+)u/gm)], at = [...g.capabilities, 'kCapCount'];
    for (const [, n, v] of abi) if (plain(at[v] || '') !== plain(n)) fail(`gpu.json: capability ${v} is ${at[v] || 'not there'}, the core's is ${n}`);
    if (abi.length !== at.length) fail(`gpu.json: ${g.capabilities.length} capabilities, the core has ${abi.length - 1}`);
    for (const x of [...g.families, ...g.chips]) for (const c of [...(x.caps || []), ...(x.adds || [])]) if (!g.capabilities.includes(c)) fail(`gpu.json: ${x.name}: ${c} is no capability`);
    if (g.names.some((r) => r.keys.length > 3)) fail('gpu.json: a names row holds at most 3 keys');
    if (!g.archs.length || g.archs[g.archs.length - 1].major !== undefined) fail('gpu.json: the last archs row (no major) takes the rest');
    const VFG = [[undefined, 'kVfgNone'], ['native', 'kVfgNative'], ['port', 'kVfgPort']];
    const first = [...Array(10).keys()].map((d) => (g.rx.first[d] ? fam(g.rx.first[d]) : 'kFamUnknown'));
    const h = [`// ${GHEAD}`, '// The one GPU family table: adapter PCI vendor id + name -> family (rules in schema/gpu.json). Included by caps.h after',
        '// its GpuFamily enum (= PUSHCORE_FAMILY_*): FamilyOf, FamilyRow (name, HLX FSR 4, XeSS, ZLUDA VSR, DLSS-G port, HelixSR FG, native VFG, VSR streaming style), ChipOf, ArchOf and HardwareGpu read it;',
        '// Setup reads scripts/pm_gpu.ps1.',
        '#pragma once', '', '// what the GPU can run with the installed files: the bit of Gpu::available (= PUSHCORE_CAP_*)', `enum Cap : uint32_t { ${g.capabilities.join(', ')}, kCapCount };`, '',
        'namespace gpu {', ...ids.map((id, i) => `static_assert(${id} == ${i});`),
        'struct Family { const wchar_t* name; int hlxFsr4; bool xess, zludaVsr; const wchar_t* dlssgPort; bool hlxFg; signed char nativeVfg; bool vsrStreaming, weak; const char* id; };   // nativeVfg 1 / 0 / -1 not known; vsrStreaming: the streaming style of RTX VSR loads (Ampere or newer, pushcore_abi.h); weak: Auto starts with the cold start order (caps.h IsWeakGpu); id: the family fact Auto\'s orders read (schema/auto/types.json "orders")', 'inline constexpr Family kFamilies[] = {   // index = GpuFamily',
        ...g.families.map((f) => `    { L"${cEsc(f.name)}", ${f.hlxFsr4 || 0}, ${!!f.xess}, ${!!f.zludaVsr}, L"${cEsc(f.dlssgPort || '')}", ${!!f.hlxFg}, ${f.nativeVfg === undefined ? -1 : +f.nativeVfg}, ${!!f.vsrStreaming}, ${!!f.weak}, "${f.id}" },`), '};',
        'struct Chip { const wchar_t* name; uint32_t vendor, first, last; const wchar_t* dlssgPort; };   // device ids first..last: its row wins over the family\'s',
        'inline constexpr Chip kChips[] = {', ...g.chips.map((c) => `    { L"${cEsc(c.name)}", ${c.vendor}, ${c.first}, ${c.last}, L"${cEsc(c.dlssgPort || '')}" },`), '};',
        `enum ArchVfg { ${VFG.map(([, e]) => e).join(', ')} };   // NVIDIA's frame generation there: none, as it ships, through the RTX 30 port (after its self-test)`,
        'struct Arch { uint32_t vendor; int major, minor; const wchar_t* key; uint32_t family; double card; const char* label; ArchVfg vfg; };   // compute architecture (-1: any; key "": any) -> family; card 0: the family\'s',
        'inline constexpr Arch kArchs[] = {   // the first match wins (caps.h ArchOf); the last row takes the rest',
        ...g.archs.map((a) => `    { ${a.vendor}, ${a.major ?? -1}, ${a.minor ?? -1}, L"${cEsc(a.key || '')}", ${fam(a.family)}, ${a.card || 0}, "${cEsc(a.label)}", ${(VFG.find(([w]) => w === a.vfg) || fail(`gpu.json: archs vfg ${a.vfg}`))[1]} },`), '};',
        'struct NameRow { uint32_t vendor, family; const wchar_t* keys[3]; };   // the first row whose vendor matches and whose name holds a key',
        'inline constexpr NameRow kNames[] = {', ...g.names.map((r) => `    { ${r.vendor}, ${fam(r.family)}, { ${r.keys.map((k) => `L"${cEsc(k)}"`).join(', ')} } },`), '};',
        'struct AdapterFact { uint32_t vendor; const wchar_t* nameKey; const char* key; const char* value; };   // an adapter\'s own fact (vendor 0: any; nameKey "": any name)', 'inline constexpr AdapterFact kAdapterFacts[] = {',
        ...g.adapters.flatMap((a) => (a.keys || ['']).flatMap((n) => Object.entries(a).filter(([k]) => !GPU_PLAIN.has(k)).map(([k, v]) => `    { ${a.vendor || 0}, L"${cEsc(n)}", "${k}", "${cEsc(String(v))}" },`))), '};',
        'struct VendorRow { uint32_t vendor, family; };   // else the vendor\'s family', 'inline constexpr VendorRow kVendors[] = {',
        ...Object.entries(g.vendors).map(([v, f]) => `    { ${v}, ${fam(f)} },`), '};',
        `inline constexpr uint32_t kRxVendor = ${g.rx.vendor}, kRxDigits = ${g.rx.digits}, kOther = ${fam(g.other)}, kCudaVendor = ${g.cuda};   // RX + a kRxDigits-digit model number: its first digit; CUDA's GPUs (kArchs)`,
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
        `    return ${psEsc(name(g.other))}`, '}', 'function Get-GpuChip($g) { @($PmGpuChips | Where-Object { $_.Vendor -eq $g.Vendor -and $g.Device -ge $_.First -and $g.Device -le $_.Last })[0] }   # the core\'s ChipOf',
        ...require('./auto_orders').ps(autoOrders(), psEsc), ''];
    const cards = [`// ${GHEAD}`, "// The tests' one card table: a family's card starts with the capabilities schema/gpu.json names for it (caps); what a port, an unlock or an optional",
        '// upscaler adds on top is the test\'s own input (more). Not read by product code.',
        '#pragma once', '#include "../../logic/auto/caps.h"', '', 'namespace pm::test {', 'inline constexpr uint32_t kFamilyCaps[] = {   // index = GpuFamily',
        ...g.families.map((f) => `    ${(f.caps || fail(`gpu.json: ${f.id} has no caps`)).map((c) => `1u << ${c}`).join(' | ')},   // ${f.id}`), '};',
        'struct CapName { const char* name; uint32_t cap; };', `inline constexpr CapName kCapNames[] = { ${g.capabilities.map((c) => `{ "${c}", ${c} }`).join(', ')} };   // gpu_table.h Cap`,
        'inline Gpu Family(uint32_t family, const wchar_t* name, uint32_t more = 0)', '{',
        '    Gpu g; g.family = family; g.name = name; g.available = kFamilyCaps[family] | more;',
        '    for (auto& r : g.reason) r = L"not on this GPU";', '    return g;', '}', '}   // namespace pm::test', ''];
    return { 'logic/auto/gpu_table.h': h.join('\n'), 'scripts/pm_gpu.ps1': ps.join('\n'), 'tests/contract/gpu_cards.h': cards.join('\n') };
}

// the back ends that switch variable refresh on for the players (schema/vrr.json): cards as bits, the words of each
function genVrr() {
    const CARDS = ['nvidia', 'amd', 'intel', 'other'], bit = (c) => `kCard${c[0].toUpperCase()}${c.slice(1)}`, j = rdj('schema/vrr.json'), ids = j.backends.map((b) => b.id);
    for (const b of j.backends) {
        if (!/^[a-z]+$/.test(b.id) || ids.filter((x) => x === b.id).length > 1 || typeof b.experimental !== 'boolean' || typeof (b.film || false) !== 'boolean' || !b.name || !b.offer) fail(`vrr.json: ${b.id}: id (once), experimental, film (true or none), name, offer`);
        if (!b.cards.length || b.cards.some((c) => !CARDS.includes(c))) fail(`vrr.json: ${b.id}: cards are of ${CARDS.join(', ')}`);
    }
    return [`// ${head('schema/vrr.json', 'the JSON')}`, '#pragma once', '', 'namespace pm::vrr {', '',
        `enum CardBits : unsigned { ${CARDS.map((c, i) => `${bit(c)} = ${1 << i}`).join(', ')} };   // the vendor of the card that drives the player's screen`,
        'struct SwitchRow { const char* id; unsigned cards; bool experimental, film; const wchar_t* name; const wchar_t* offer; const wchar_t* tip; };', 'inline constexpr SwitchRow kSwitchRows[] = {',
        ...j.backends.map((b) => `    { "${b.id}", ${b.cards.map(bit).join(' | ')}, ${b.experimental}, ${!!b.film}, L"${cEsc(b.name)}", L"${cEsc(b.offer)}", L"${cEsc(b.tip || '')}" },`), '};', '', '}  // namespace pm::vrr', ''].join('\n');
}

// the versions of our own engines' programs, in the store of what they cost: of what each is made of, but for comments and spaces (and the shaders' made list, an .inc). A processor's stands where a card has its driver;
// the Vulkan engine's are of the SPIR-V it runs, so whatever makes other shaders (their text, the makers' headers, the compiler) makes another version. Every shader of the folder counts, whichever header it lies in,
// for the figure of the program that runs it: film grain's (gpu_grain.cpp names it, or the list of grain's shaders it takes) for grain's, any other one, so a new one too, for the engine's
const SPV = 'engines/gpu/spv', spvOf = (grain) => {
    const own = [['engines/gpu/gpu_grain.cpp', /kSpv_(\w+)/g], ['logic/picture/grain_shaders.inc', /^PM_GRAIN_SHADER\((\w+)/gm]].flatMap(([f, r]) => [...fs.readFileSync(path.join(root, f), 'utf8').matchAll(r)].map((m) => m[1]));
    return fs.readdirSync(path.join(root, SPV)).filter((f) => f.endsWith('.h')).flatMap((f) => [...fs.readFileSync(path.join(root, SPV, f), 'utf8').matchAll(/\bkSpv_(\w+)\[\]\s*=\s*\{([^}]*)\}/g)])
        .filter(([, n]) => own.includes(n.replace(/_r(8|16)ui$/, '')) === grain).map(([, n, code]) => `${n} ${code.replace(/\s+/g, '')}`).sort(); };
const PFP = 'routes/vapoursynth/third_party/pushfps-portable', PROGRAM_FILES = {
    'engines/portable/programs.h': { space: 'pmvs::portable', says: 'the version of each program that runs on a processor, in the store where a card has its driver: another with every change of its code, so what was too slow is asked again.', rows: [
    { name: 'kGrainRows', word: 'grain', what: "film grain's removal and laying", of: ['engines/grain/reference.h', 'engines/grain/back.h'], within: ['engines/grain', 'base', 'logic/picture'] },
    { name: 'kSeenRows', word: 'assist', what: 'Colour vision assist over a finished picture', of: ['engines/portable/vision_rows.h'], within: ['engines/portable', 'engines/grain', 'base', 'logic/picture'] },
    { name: 'kProgram', word: 'engine', what: "the processor's engine: motion, pictures, HUD Lock", of: ['engines/portable/portable_engine.cpp', `${PFP}/src/Motion.cpp`], within: ['engines/portable', 'engine/include', 'base', 'logic/picture', PFP] }] },
    'engines/gpu/programs.h': { space: 'pmvs::gpu', says: "the version of this engine's shaders, in every figure of what they cost: another with every change of one, so what was slow is measured again.", rows: [
    { name: 'kShaders', word: 'shaders', what: 'all but those of film grain', of: [`${SPV}/*.h`], spv: () => spvOf(false) },
    { name: 'kGrainShaders', word: 'grain', what: "film grain's removal and laying, whose figures are their own", of: [], spv: () => spvOf(true) }] } };
function genPrograms(file) {
    const { space, says, rows } = PROGRAM_FILES[file];
    const hash = (texts) => require('crypto').createHash('sha256').update(texts.join('\n')).digest('hex').slice(0, 8), version = ({ of, within, spv }) => {
        if (spv) return hash(spv());
        const seen = new Map(), read = (rel) => { if (seen.has(rel) || PROGRAM_FILES[rel] || !within.some((d) => rel.startsWith(`${d}/`)) || !/\.(h|cpp)$/.test(rel)) return;
            const text = fs.readFileSync(path.join(root, rel), 'utf8'); seen.set(rel, text.replace(/\/\/.*$/gm, '').replace(/\s+/g, ' '));
            for (const m of text.matchAll(/^#include "([^"]+)"/gm)) read(m[1].startsWith('veyra/') ? `${PFP}/include/${m[1]}` : path.posix.join(path.posix.dirname(rel), m[1])); };
        of.forEach(read); return hash([...seen.keys()].sort().map((k) => seen.get(k))); };
    return [`// ${head(rows.flatMap((r) => r.of).join(', '), 'those')}`, '#pragma once', `namespace ${space} {`, `// ${says}`,
        '// A figure of another version counts until the first film or trial that measures this one',
        ...rows.map((r) => `inline constexpr const char* ${r.name} = "${r.word} ${version(r)}";   // ${r.what}`), `}  // namespace ${space}`, ''].join('\n');
}

// every output (generate(j) is the names-table part); numbers in settings.json keep their JSON token text
const settingsTable = () => {
    const t = JSON.parse(fs.readFileSync(path.join(root, 'schema/settings.json'), 'utf8'), (k, v, ctx) => (typeof v === 'number' ? ctx.source : v));
    const ty = JSON.parse(fs.readFileSync(path.join(root, 'schema/auto/types.json'), 'utf8'));
    for (const s of ty.switches) { const r = t.settings.find((x) => x.field === s.name); if (r && r.label !== s.label) fail(`types.json switches: ${s.name} is "${s.label}", its setting "${r.label}"`); }   // one name for one thing
    // B07-10: a range naming a type is that type's levels (types.json, their one home): whole numbers, top first, each one below the last
    for (const r of t.settings.filter((x) => typeof x.range === 'string')) {
        const l = ((ty.types.find((y) => y.id === r.range) || {}).impls || [{}])[0].levels;
        if (!Array.isArray(l) || l.some((v, i) => !/^\d+$/.test(v.native) || (i && +v.native !== l[i - 1].native - 1))) fail(`settings.json: ${r.field}: range ${r.range} is no type whose levels are whole numbers each one below the last (a duplicate or a gap)`);
        r.range = [l[l.length - 1].native, l[0].native];
    }
    browserSwitches(t); return t; };
const all = () => ({ ...generate(load()), ...Object.fromEntries(Object.keys(PROGRAM_FILES).map((f) => [f, genPrograms(f)])), ...genLua(), ...genOrderTexts(), 'logic/settings/settings_table.h': genSettings(settingsTable()), 'logic/settings/settings_abi.h': genSettingsAbi(settingsTable()), 'logic/settings/route_words.h': genRouteWords(settingsTable()),
    [OUT.jsSet]: genSettingsJs(settingsTable()), ...genPage(settingsTable()),
    'logic/settings/core_wire_table.h': genCoreWire(settingsTable()), 'logic/settings/eabi_gates.h': genEabiGates(settingsTable()),
    'logic/auto/policy_builtin.h': genPolicy(), 'logic/auto/first_costs_builtin.h': genFirstCosts(), 'logic/auto/quality_builtin.h': genText('schema/auto/quality.json', 'quality', 'kQuality'), 'logic/auto/provider_caps.h': genProviderCaps(), 'logic/settings/provider_names.h': genProviderNames(),[settingsTable().kodi.file]: genKodiXml(settingsTable()), ...gpuTable(), 'logic/vrr/backends.h': genVrr(),
    ...require('./ci').workflows(),   // every workflow's trigger paths from schema/ci.json, no branch filters (ci.js)
    ...require('./engine_parts').sources() });   // which engine part an upstream file belongs to (engine_parts.js)
// ONNX Runtime's headers that pmml is built with are the pinned version's: written, with their hashes, by scripts/pin-members.py
const vendored = () => { const dir = 'pmml/third_party/onnxruntime', sha = (f) => require('crypto').createHash('sha256').update(fs.readFileSync(f)).digest('hex').toUpperCase();
    const ort = JSON.parse(fs.readFileSync(path.join(root, 'scripts/ml-runtime-pin.json'), 'utf8')).onnxruntime, bad = [];
    for (const [flavour, e] of Object.entries(ort)) if (e.vendored) {
        if (e.vendored.version !== e.version) bad.push(`${dir} (${flavour} is pinned at ${e.version}, its headers are ${e.vendored.version}'s: scripts/pin-members.py)`);
        for (const [name, want] of Object.entries(e.vendored.files)) { const f = path.join(root, dir, name); if (!fs.existsSync(f) || sha(f) !== want) bad.push(`${dir}/${name} (not the pinned ${e.version}'s: scripts/pin-members.py)`); }
    }
    return bad; };
// the ONE check (CLI --check, names_test): the outputs whose file is missing or differs
const stale = (files = all()) => Object.keys(files).filter((rel) => { const p = path.join(root, rel); return !fs.existsSync(p) || fs.readFileSync(p, 'utf8') !== files[rel]; });

module.exports = { settingsTable, browserSwitches, layoutJson, genSettingsJs, genPage, genLua, load, loadPlayers, loadComponents, partFacts, checkRelease, generate, stale, rootId, cEsc, psEsc, shEsc, cmakeEsc, OUT, root };

if (require.main === module) {
    if (process.argv.includes('--regions')) { const m = {}; genLua(m); genOrderTexts(m); console.log(JSON.stringify(m)); process.exit(0); }   // the marked regions it writes, per file
    const check = process.argv.includes('--check'), files = all(), st = stale(files), bad = vendored();
    for (const b of bad) console.log(`differs: ${b}`);
    for (const rel of st) if (check) console.log(`stale: ${rel}`); else { fs.writeFileSync(path.join(root, rel), files[rel]); console.log(`wrote ${rel}`); }
    if (!st.length && !bad.length) console.log('gen: up to date');
    process.exit((check && st.length) || bad.length ? 1 : 0);
}
