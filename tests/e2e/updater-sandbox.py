# The updater's one end-to-end check (on demand and at release; not on every push): the real updater exe and the installer script on throwaway installs and
# local feeds. tests/contract covers the plan and apply logic on fakes, this the Windows parts it cannot. Nothing outside the work folder and the sandbox
# registry root is touched (PUSHMPC_REG_ROOT, which every child inherits; --allow-unsigned, --no-register); both are deleted after.
# a  the automatic path: the runtime overlay's URL unreachable (said in the status, exit 1; the package's file stays, the other units go on), then there; a --check is UpToDate
# b  a filter that fails its self-test is rolled back with core and held     c  a staged file changed: nothing moves
# d  the script's update (the overlay over an installed runtime without it, fetched once), prepare-runtime again, its rollback
# e  Setup from an unpacked release into an empty folder (the models declined: nothing is fetched): a filter that fails its check stays, as a warning
# f  Setup while a process holds core: refused, nothing left pending; then a repair: of a waiting update the older filter is superseded, the newer core fails
#    against the installed bad filter and is dropped, Setup's own go in and every record is cleared
# g  Setup over a newer filter and core while a process holds core: both stay and so does the runtime they need (--kept); nothing moves, so nothing is refused
# h  the runtime's load check, each kind of fault planted in a waiting runtime
# i  Microsoft's files (a stand-in vcruntime999.dll, which no Windows has, in a local package). i-update: the download fails in an update (nothing is swapped, the
#    staged folders are completed in place, state.json and pending.json are never written into), then works. i-file: a broken installed runtime waits for nothing
#    (updater, Setup); the file taken from the installed runtime; what lies at its place before; a write that fails; the installed runtime completed by a check
# j  Setup's own record (state.json) damaged before an install, a repair and an uninstall, with PotPlayer's list under the sandbox root. j-cut: the three whole;
#    j-empty, j-gone: one function reads it (Read-State), so the script's PotPlayer step twice and a whole uninstall
# The GROUPS (h goes with a-d) share no install: each is a process with its own registry root and work folder, side by side, over one set of stub DLLs; so two
# whole runs may run side by side too.
#   py -3 -I -B tests/e2e/updater-sandbox.py <PushMpcUpdater.exe> [work folder] [--keep] [--rows=<group>[,<group>]]      exit 0 = every case passed
import ctypes, glob, hashlib, json, os, re, shutil, struct, subprocess, sys, tempfile, time, zipfile, zlib
ARGS = [a for a in sys.argv[1:] if not a.startswith('--')]
EXE = os.path.abspath(ARGS[0])
WORK = os.path.abspath(ARGS[1] if len(ARGS) > 1 else tempfile.mkdtemp(prefix='pushmpc-updater-e2e-'))
GROUPS = ('a-d', 'e-g', 'i-update', 'i-file', 'j-cut', 'j-empty', 'j-gone')
ROWS = next((a[7:] for a in sys.argv if a.startswith('--rows=')), ''); PART = os.environ.get('PM_E2E_STUBS')   # PART: the stub folder of the run this one group belongs to
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stubs')
REPO = os.path.abspath(os.path.join(SRC, '..', '..', '..'))
REGROOT = re.search(r"PM_kRegRoot='(.+)'", open(os.path.join(REPO, 'scripts', 'pm_names.sh'), encoding='utf-8').read()).group(1)
INS, STUBS = os.path.join(WORK, 'install'), PART or os.path.join(WORK, 'stubs')
ROOT = REGROOT + f'-run\\updater-e2e-{os.getpid()}@{int(time.time())}'   # a run root by name and time, as every test run's: what a killed run leaves is swept with them
KEY = ROOT + r'\Update'   # the updater's status key under the sandbox root
os.environ['PUSHMPC_REG_ROOT'] = ROOT   # the one registry override: the updater, the script and Setup follow it
APPS = r'Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC'   # read only: written by the updater unless --no-register
ctypes.windll.kernel32.SetErrorMode(0x8003)   # no error boxes for us or the updater's children
os.environ.update(PUSHMPC_TEST_GPU='10DE:2B85:test GPU', PUSHMPC_DISABLE_XESSFG='1', PUSHMPC_DISABLE_XESSSR='1')   # every script run, the updater's too
sha = lambda b: hashlib.sha256(b).hexdigest().upper()
has = lambda p: open(p, 'rb').read() if os.path.exists(p) else None
fails = []
NAMES = json.load(open(os.path.join(REPO, 'schema', 'names.json'), encoding='utf-8'))
VAL = {e['id']: e['value'] for g in NAMES['groups'].values() for e in g}
APP, ROOTS = VAL['kAppExeWin'], [VAL[i] for i in NAMES['ship']['root']]   # the companion app; the programs run from the install root (names.json ship.root)

def build_stubs():
    vs = subprocess.run([os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe'), '-latest', '-products', '*',
                         '-property', 'installationPath'], capture_output=True, text=True).stdout.strip()
    inc = os.path.join(REPO, 'engine', 'include')
    cl = [f'cl /nologo /O1 /LD /DGOOD "{SRC}\\fakefilter.c" /Fe:filter-good.ax /link /NOLOGO ole32.lib /EXPORT:DllGetClassObject',
          f'cl /nologo /O1 /LD "{SRC}\\fakefilter.c" /Fe:filter-bad.ax /link /NOLOGO ole32.lib /EXPORT:DllGetClassObject',
          f'cl /nologo /O1 /LD /DPUSHCORE_BUILD /I"{inc}" "{SRC}\\fakecore.c" /Fe:pushcore.dll']
    write(os.path.join(STUBS, 'dep.c'), b'__declspec(dllexport) int dep(void) { return 1; }'); write(os.path.join(STUBS, 'use.c'), b'int dep(void); __declspec(dllexport) int use(void) { return dep(); }')
    write(os.path.join(STUBS, 'app.c'), b'__declspec(dllimport) void __stdcall Sleep(unsigned long); int main(void) { Sleep(120000); return 0; }'); cl.append('cl /nologo /O1 app.c /Fe:app.exe')   # the companion app's stand-in: it runs, bounded
    for d in ('pm-driver', 'pm-part', 'vcruntime999'): cl += [f'cl /nologo /LD dep.c /Fe:{d}.dll', f'cl /nologo /LD use.c {d}.lib /Fe:needs-{d}.dll']   # rows h, i: pm-*.dll itself is never installed
    bat = os.path.join(STUBS, 'b.cmd')
    open(bat, 'w').write(f'@call "{vs}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul || exit /b 1\n' + ''.join(c + ' || exit /b 1\n' for c in cl))
    r = subprocess.run(['cmd', '/c', bat], cwd=STUBS, capture_output=True, text=True, creationflags=0x08000000)
    if r.returncode: raise RuntimeError('stub build failed:\n' + r.stdout[-1500:])

def unit_files(unit, ver, bad, setup=False):
    f = {'unit.txt': f'{unit} {ver}\n'.encode()}
    if setup and unit == 'filter': f['PushMpcUpdater.exe'] = open(EXE, 'rb').read()   # a release's filter carries the updater
    if setup and unit == 'filter': f.update({VAL[i]: open(os.path.join(STUBS, 'app.exe'), 'rb').read() + ver.encode() for i in NAMES['ship']['built']})   # and the built programs (names.json ship.built), one copy per version
    if unit == 'filter': f['PushMpcFilter.ax'] = open(os.path.join(STUBS, f'filter-{"bad" if bad else "good"}.ax'), 'rb').read()
    if unit == 'core': f['pushcore.dll'] = open(os.path.join(STUBS, 'pushcore.dll'), 'rb').read()
    return f

def put(d, unit, ver, bad=False, setup=False):   # a unit's files and its manifest in folder d (a release's filter: root= as the stage writes it)
    files = unit_files(unit, ver, bad, setup)
    for p, b in {**files, 'manifest.txt': manifest(unit, ver, files, f'root={"|".join(ROOTS)}\n' if setup and unit == 'filter' else '')}.items(): write(os.path.join(d, p), b)

def manifest(unit, ver, files, extra=''):   # plexnative names a downloaded package: its cleanup is part of the per-unit step
    extra += f'package={unit}-cache.bin\n' if unit == 'plexnative' else ''
    return (f'component={unit}\nversion={ver}\n{extra}' + ''.join(f'file {sha(b)} {len(b)} {p}\n' for p, b in sorted(files.items()))).encode()

def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True); open(path, 'wb').write(data)

def feed(ver, units, bad, rt=False):
    d, comps = os.path.join(WORK, f'feed-{ver}'), []; os.makedirs(d, exist_ok=True)
    for u in units:
        files = unit_files(u, ver, u == bad); m = manifest(u, ver, files); z = os.path.join(d, f'{u}-{ver}.zip')
        with zipfile.ZipFile(z, 'w') as zf:
            zf.writestr('manifest.txt', m)
            for p, b in files.items(): zf.writestr(p, b)
        comps.append({'name': u, 'version': ver, 'url': f'{u}-{ver}.zip', 'sha256': sha(open(z, 'rb').read()), 'manifestSha256': sha(m)})
    json.dump({'schema': 3, 'release': ver, 'channel': 'Stable', 'components': [RTE] * rt + comps}, open(os.path.join(d, 'release.json'), 'w'))
    return d

PS1 = open(os.path.join(REPO, 'scripts', 'pushmpc-install.ps1'), encoding='utf-8-sig').read()
pin = {k: re.search(k + r"\s*=\s*'([^']+)'", PS1[PS1.index('NVIDIA = @{'):]).group(1) for k in ('Version', 'Sha256', 'Subset')}   # Prepare-Runtime takes a staged runtime of the pin
PINS = json.load(open(os.path.join(REPO, 'scripts', 'runtime-pins.json'), encoding='utf-8-sig'))
OVR, OV = next(iter(PINS['overlay'].items())); OVF = os.path.join(WORK, 'overlay', OVR.rsplit('/', 1)[1])
SHIPPED, HLX, LOADER = json.load(open(os.path.join(REPO, 'scripts', 'pins.json'), encoding='utf-8-sig')), PINS['HelixSR'], 'runtime_local/amd/fidelityfx/amd_fidelityfx_loader_dx12.dll'
HLZ = os.path.join(WORK, HLX['url'].rsplit('/', 1)[1])
def optional_part():   # an optional part Setup brings, offline: HelixSR's archive drawn here under its own member names, its pins those bytes'; every other address in both copied pins leads nowhere
    global PINS, SHIPPED
    drawn = lambda m: open(os.path.join(STUBS, 'pushcore.dll'), 'rb').read() if m.endswith('.dll') else m.encode()
    with zipfile.ZipFile(HLZ, 'w') as z:
        for part in HLX['parts'].values():
            for f in part.values(): z.writestr(f[0], drawn(f[0])); f[1] = f'{sha(drawn(f[0])).upper()} {len(drawn(f[0]))}'
    whole = open(HLZ, 'rb').read(); HLX['pin'] = f'{sha(whole).upper()} {len(whole)}'
    for row in (r for k, r in SHIPPED.items() if k.startswith('helixsr-')):
        row.update(sha256=sha(whole).upper(), size=len(whole))
        for f in row['files']: 'from' in f and f.update(sha256=sha(drawn(f['from'])).upper(), size=len(drawn(f['from'])))
    PINS, SHIPPED = (json.loads(json.dumps(x).replace('https://', 'https://sandbox.invalid/')) for x in (PINS, SHIPPED))
def offline():   # the engine takes a pinned archive from the install's download folder before it asks for its address
    d = os.path.join(INS, 'download'); os.makedirs(d, exist_ok=True); shutil.copy(HLZ, d)
def runtime_stubs():   # after build_stubs: the package's copy and the offline overlay are stub DLLs (the updater loads runtime DLLs)
    global OV, RT, RTM
    write(OVF, open(os.path.join(STUBS, 'pushcore.dll'), 'rb').read()); OV = dict(OV, url='file:///' + OVF.replace('\\', '/'), pin=f'{sha(open(OVF, "rb").read())} {os.path.getsize(OVF)}')
    optional_part()
    RT = {'rt.txt': b'runtime stub\n', LOADER.replace('/', '\\'): open(os.path.join(STUBS, 'pushcore.dll'), 'rb').read(), OVR.replace('/', '\\'): open(os.path.join(STUBS, 'filter-good.ax'), 'rb').read()}   # a runtime of the pinned package, no overlay= (paths as Write-Manifest writes them)
    RTM = manifest('runtime', pin['Version'], RT, f"vendor=NVIDIA\npackage-sha256={pin['Sha256']}\nsubset={pin['Subset']}\n")
    RTE.update(version=pin['Version'], subset=pin['Subset'], sha256=pin['Sha256'], overlay=OVR.replace('/', '\\') + ' ' + OV['pin'])
    os.makedirs(os.path.join(WORK, 'scripts')); scripts(os.path.join(WORK, 'scripts'))
def scripts(d, ov=None, vc=None):   # the installer script and the files it reads (as Invoke-Package copies them); the copied pins carry OV
    os.makedirs(d, exist_ok=True)
    for n in NAMES['ship']['files']: shutil.copy(os.path.join(REPO, 'scripts', n), d)   # the ship list, flat
    json.dump(dict(PINS, overlay={OVR: ov or OV}, VcRuntime=vc or PINS['VcRuntime']), open(os.path.join(d, 'runtime-pins.json'), 'w')); json.dump(SHIPPED, open(os.path.join(d, 'pins.json'), 'w'))
RTE = {'name': 'runtime', 'vendor': 'NVIDIA', 'format': 'veyra-package', 'url': 'https://github.com/stub/stub/releases/download/stub/stub.zip'}   # the package of the stub runtimes
def stage(ver, bad):   # an unpacked release: the installer script and the two files it reads beside filter\ core\ runtime\
    d = os.path.join(WORK, f'setup-{ver}')
    for u in ('filter', 'core'): put(os.path.join(d, u), u, ver, u == bad, True)
    for p, b in {**RT, 'manifest.txt': RTM}.items(): write(os.path.join(d, 'runtime', p), b)
    scripts(d)
    return d
def overlay_ok(seen={}):   # the installed runtime has OV's file and records its pin; its download is cached once per install folder
    f, c = os.path.join(INS, 'runtime', OVR), glob.glob(os.path.join(INS, 'download', 'overlay-*', '*'))
    seen.setdefault(INS, [os.path.getmtime(x) for x in c]); want = 'overlay=' + OVR.replace('/', '\\') + ' ' + OV['pin']
    return (os.path.exists(f) and f'{sha(open(f, "rb").read())} {os.path.getsize(f)}' == OV['pin'] and len(c) == 1 and seen[INS] == [os.path.getmtime(x) for x in c]
            and want in open(os.path.join(INS, 'runtime', 'manifest.txt'), encoding='utf-8').read().splitlines())

def tree():   # the install's units (staging, downloads, logs and pending.json excluded)
    out = []
    for base, _, fs in sorted(os.walk(INS)):
        for f in sorted(fs):
            rel = os.path.relpath(os.path.join(base, f), INS).replace('\\', '/')
            if rel.split('/')[0] not in ('staging', 'download', 'logs', 'pending.json'): out.append((rel, sha(open(os.path.join(base, f), 'rb').read())))
    return out

def upd(verb, fd, *a):
    offline()
    return subprocess.run([EXE, verb, '--install-dir', INS, '--feed', fd, '--allow-unsigned', '--no-register', *a],
                          capture_output=True, timeout=300, creationflags=0x08000000).returncode
def rt_file():   # the installed runtime's file at the overlay path
    return open(os.path.join(INS, 'runtime', OVR), 'rb').read()

SETUP = ('install', '-Machine', '-Gpu', 'NVIDIA', '-Xess', 'No', '-FidelityFx', 'Package', '-NoMpcHc', '-NoMpcBe', '-NoPotPlayer', '-NoKodi', '-PlexSwap', 'No', '-NoMpv', '-NoVlc',
         '-MpvBuild', 'No', '-LibmpvSwap', 'No', '-AnimeUpscalers', 'No', '-ComponentChoice', 'content-model=removed,helixsr-fg=wanted', '-Pmml', 'No', '-Capture', 'Off', '-NoTask')   # every step outside the install folder off
SM = {k: re.sub(r'\{(\w+)\}', lambda m: VAL[m.group(1)], e['name']) for k, e in NAMES['startMenu']['entries'].items()}   # the Start menu entries' names (names.json startMenu)
def script(*a, ps1=os.path.join(WORK, 'scripts', 'pushmpc-install.ps1')):   # the installer script against the sandbox (its updater key follows the test root; its Start menu folder beside INS, never the real one)
    offline()
    return subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', ps1,
                           *a, '-InstallDir', INS, '-StartMenu', INS + '-start-menu', '-NoRegister'], capture_output=True, text=True, errors='replace', timeout=300, creationflags=0x08000000)

def holding(run):   # run() while a process holds the installed core's dll (a player's stand-in)
    h = subprocess.Popen([sys.executable, '-I', '-B', '-c', f'import ctypes,sys; ctypes.WinDLL({os.path.join(INS, "core", "pushcore.dll")!r}); print(1, flush=True); sys.stdin.read()'],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, creationflags=0x08000000)
    h.stdout.readline()
    try: return run()
    finally: h.stdin.close(); h.wait()
def app_open(run):   # run() while the app's root copy runs as Setup left it (its stand-in), stopped by its own handle after
    h = subprocess.Popen([os.path.join(INS, APP)], creationflags=0x08000000)
    try: r = run(); expect('f', "the app's stand-in still runs when Setup returns", h.poll() is None); return r
    finally: h.kill(); h.wait()

def refused(case, r, st0, left):   # an apply refused in use: exit 1 naming the holder, status as before, nothing left pending or staged
    left = [k for k, v in {**st0, **reg()}.items() if reg().get(k) != st0.get(k)] + [p for p in left if os.path.exists(p)]
    expect(case, f'refused in use, names the holder, status as before, nothing pending or staged: "{r.stdout.strip()[-120:]}" (left: {left})',
           r.returncode == 1 and 'in use by python' in r.stdout.lower() and not left)

def reg(sub='', key=KEY):
    r = subprocess.run(['reg', 'query', 'HKCU\\' + key + sub], capture_output=True, text=True).stdout
    return {l.split()[0]: l.split(None, 2)[2] if len(l.split()) > 2 else '' for l in r.splitlines()[1:] if l.startswith('    ')}

def expect(case, what, ok):
    print(f'{case} {"ok  " if ok else "FAIL"} {what}'); ok or fails.append(f'{case}: {what}')

# release, units, bad unit, mode (tamper: flip a staged byte; script: the script's update, download and apply), apply exit, unit versions after, status words, Failed units,
# log words (in order); Setup: + installed units newer than its own (it then runs while core is held, else a held refusal and a waiting update first), stdout lines
CASES = [
    ('a', '1.1.0', ('core', 'filter', 'plexnative'), None, '', 0, {'core': '1.1.0', 'filter': '1.1.0', 'plexnative': '1.1.0'},
     ['Updated to PushMPC 1.1.0'], set(), ['installed core 1.1.0', 'installed filter 1.1.0', 'installed plexnative 1.1.0']),
    ('b', '1.2.0', ('core', 'filter', 'plexnative'), 'filter', '', 1, {'core': '1.1.0', 'filter': '1.1.0', 'plexnative': '1.2.0'},
     ['self-test 13', 'previous version of core and filter was restored', 'plexnative 1.2.0 stayed installed'], {'core', 'filter'},
     ['rolled back filter', 'rolled back core', 'installed plexnative 1.2.0']),
    ('c', '1.3.0', ('core', 'plexnative'), None, 'tamper', 1, {'core': '1.1.0', 'filter': '1.1.0', 'plexnative': '1.2.0'},
     ['incomplete (unit.txt)'], {'core', 'filter', 'plexnative'}, []),
    ('d', '1.4.0', ('core', 'plexnative'), None, 'script', 0, {'core': '1.4.0', 'filter': '1.1.0', 'plexnative': '1.4.0'},
     ['core and plexnative updated to release 1.4.0'], set(), ['installed core 1.4.0', 'installed plexnative 1.4.0']),
    ('e', '2.0.0', ('core', 'filter'), 'filter', 'setup', 0, {'core': '2.0.0', 'filter': '2.0.0'},
     ['2.0.0 is installed, but the filter did not load (self-test 13) with the new runtime', 'nothing was installed before, so it stays'], {'runtime', 'core', 'filter'}, ['installed runtime', 'installed filter 2.0.0', 'installed core 2.0.0']),
    ('f', '2.0.1', ('core', 'filter'), None, 'setup', 0, {'core': '2.0.1', 'filter': '2.0.1'}, ['Updated to PushMPC 2.0.1'], set(),
     ['superseded filter 2.0.0w', 'rolled back core', 'not installed: the filter did not load (self-test 13) with the new core 2.0.2.', 'installed filter 2.0.1', 'installed core 2.0.1']),
    ('g', '2.0.1', ('core', 'filter'), None, 'setup', 0, {'core': '2.0.2', 'filter': '2.0.2'}, ['PushMPC 2.0.2 is installed and passed its checks'], set(),
     ['kept with what requires it runtime ' + pin['Version'], 'kept the newer core 2.0.2', 'kept the newer filter 2.0.2'], {'core': '2.0.2', 'filter': '2.0.2'},
     [f'@@info|runtime {pin["Version"]} stays (the installed PushMPC that uses it is newer', '@@info|core 2.0.2 stays', '@@info|filter 2.0.2 stays']),
]
def load_check():   # row h: what the runtime's load check counts; one added DLL per waiting runtime (a pass stays installed, a fault rolls back)
    stub, files, lp = lambda n: open(os.path.join(STUBS, n), 'rb').read(), dict(RT), os.path.join(INS, 'logs', 'updater.log')
    for name, data, rc, word in (('driver', stub('needs-pm-driver.dll'), 0, 'driver.dll is not loadable here (absent pm-driver.dll: a graphics driver'), ('part', stub('needs-pm-part.dll'), 1, 'part.dll, fail 126 needs pm-part.dll)'),
                                 ('damaged', stub('pushcore.dll')[:3000], 1, 'damaged.dll, fail 193)'), ('model', stub('needs-pm-part.dll'), 0, 'runtime load check -> 0'), ('model2', stub('pushcore.dll')[:3000], 1, 'model2.dll, fail 193)'),
                                 ('root', stub('needs-pm-part.dll'), 0, 'runtime load check -> 0'), (r'later\x', stub('needs-pm-part.dll'), 1, r'later\x.dll, fail 126 needs pm-part.dll)')):   # last two: pm-part.dll lies in the root, which serves the root's own DLLs only
        new, w, before, log0 = {**files, name + '.dll': data, **({'pm-part.dll': stub('pm-part.dll')} if name in ('root', r'later\x') else {})}, os.path.join(INS, 'staging', 'runtime-h'), tree(), os.path.getsize(lp)
        for p, b in {**new, 'manifest.txt': manifest('runtime', f'h-{name}', new, 'vendor=NVIDIA\ndriver-dlls=pm-driver.dll\ndata-only=model.dll|model2.dll\n')}.items(): write(os.path.join(w, p), b)
        json.dump([{'name': 'runtime', 'version': f'h-{name}', 'staging': w, 'release': '2.0.3'}], open(os.path.join(INS, 'pending.json'), 'w'))
        got = upd('--apply', WORK); log = open(lp, 'rb').read()[log0:].decode('utf-8', 'replace')
        expect('h', f'{name}: apply exit {rc} ({got}), {"rolled back" if rc else "installed"}, log says "{word}"', got == rc and word in log and (tree() == before) == bool(rc))
        if not rc: files = new
def own_record(how, own_lav):   # row j: what uninstall leaves is what was there before, whatever state.json holds; own_lav: the user's own LAV Video entry, a pmml folder that is not Setup's
    global INS
    pot, fd, exe, lav = ROOT + '-Pot', stage('2.0.1', None), os.path.join(WORK, 'PotPlayerMini64.exe'), os.path.join(WORK, 'LAVVideo.ax'); write(exe, b'x'); write(lav, b'x')
    po = pot + '\\Software\\DAUM\\PotPlayerMini64\\Override'   # PotPlayer's key (players.json setup regRoot) under the test key
    add = lambda n, **v: [subprocess.run(['reg', 'add', f'HKCU\\{po}\\{n}', '/v', k, '/t', 'REG_DWORD' if isinstance(d, int) else 'REG_SZ', '/d', str(d), '/f'], capture_output=True) for k, d in v.items()]
    listed = lambda: sorted((e, *sorted(reg(key=f'{po}\\{e}').items())) for e in (f'{n:04}' for n in range(8)) if reg(key=f'{po}\\{e}'))
    flags = [a for a in SETUP if a != '-NoPotPlayer'] + ['-PlayerRegRoot', 'HKCU:\\' + pot, '-PotPlayerExe', exe, '-PotLavPath', lav]
    kept = {k: os.environ.get(k) for k in ('LOCALAPPDATA', 'APPDATA')}; os.environ.update({k: os.path.join(WORK, 'user', k) for k in kept})   # uninstall removes the app's data folder: the sandbox's
    try:
        INS = os.path.join(WORK, f'j-{how}'); INSES.append(INS); sj = os.path.join(INS, 'state.json'); os.makedirs(os.path.join(INS, 'logs'))
        def damage(how=how):   # cut = inside the last, nested value (a first install: a cut piece of an old file)
            b = open(sj, 'rb').read() if os.path.exists(sj) else b'\xef\xbb\xbf{\r\n    "choices":  {\r\n        "vendor"'
            os.path.exists(sj) and os.remove(sj); how != 'gone' and write(sj, (b[:b.find(b'"vendor"') + 5] if b'"vendor"' in b else b) if how == 'cut' else b'')
        for k in (ROOT, pot): subprocess.run(['reg', 'delete', 'HKCU\\' + k, '/f'], capture_output=True)   # beside the settings root: uninstall removes that whole
        add('0000', Type=1, Disabled=0, Name='LAV Video Decoder' if own_lav else 'A filter of the user', CLSID='{EE30215D-164F-4A92-A4EB-9D4C13390F9F}' if own_lav else '{00000000-1111-2222-3333-444444444444}', Path=lav, FilterType=0, Merit=0x00800003, MeritHi=0, mod0000='{73646976-0000-0010-8000-00AA00389B71}')
        add('0001', Type=0, Disabled=0, Name='VapourSynth Filter', CLSID='{3AB7506B-FC4A-4144-8EE3-A97FAB4F9CB3}'); add('0002', Type=0xFFFFFFFE); was = listed()
        steps = [('cut', flags)] * 2 if how == 'cut' else [(how, ['step-install', '-Part', 'potplayer'] + flags[flags.index('-PlayerRegRoot'):])] * 2; rcs = []
        if how != 'cut': put(os.path.join(INS, 'filter'), 'filter', '2.0.1')   # an install is there: its filter
        for x, a in steps: damage(x); rcs.append(script(*a, ps1=os.path.join(fd, 'pushmpc-install.ps1')).returncode)
        mine, sm = [e for e in listed() if 'PushMPC Filter' in str(e)], INS + '-start-menu'; lnk = os.path.join(sm, SM['app'] + '.lnk')
        if how == 'cut':   # the app's entry as install left it (its target read back), and a foreign entry beside it
            to = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', f"(New-Object -ComObject WScript.Shell).CreateShortcut('{lnk}').TargetPath"], capture_output=True, text=True, creationflags=0x08000000).stdout.strip()
            write(os.path.join(sm, 'foreign.lnk'), b'x')
        write(os.path.join(INS, 'vlc', 'pushmpc-vlc.ps1'), b'param($Action, $PluginDir) [IO.File]::WriteAllText("$PluginDir.back", $Action)')   # a stand-in for VLC's own installer
        write(os.path.join(INS, 'pmml', 'ort', 'x.txt' if own_lav else 'manifest.txt'), b'component=pmml\\ort\n')
        write(os.path.join(INS, 'components-state.keep'), b'foreign')   # not ours: the uninstall removes only the files PushMPC writes
        write(os.path.join(INS, 'pending.json.tmp'), b'[')   # ours: the updater's write of pending.json, stopped before its rename
        damage(); r = script(*[a for a in flags if a not in ('install', '-NoVlc')], 'uninstall', ps1=os.path.join(fd, 'pushmpc-install.ps1')); rcs.append(r.returncode)
        end, svp = listed(), how == 'cut'   # a cut file still names SVP's entry; otherwise nobody knows who switched it off: it stays off, and Setup says so
        if not svp: was = [tuple(('Disabled', '0x1') if x == ('Disabled', '0x0') and 'VapourSynth' in str(e) else x for x in e) for e in was]
        left = sorted(os.listdir(INS)); said = [l for l in r.stdout.splitlines() if l.startswith(('@@warn', '@@fail'))]
        expect('j', f'{how}{", the user has LAV and a pmml folder" if own_lav else ""}: install, repair, uninstall exit 0 ({rcs}), one entry of ours in between ({len(mine)})', rcs == [0, 0, 0] and len(mine) == 1)
        expect('j', f'{how}: PotPlayer\'s list as before{"" if svp else ", SVP stays off and Setup says so"} {"" if end == was else end} {said}', end == was and svp != any('switched off in PotPlayer' in l for l in said))
        expect('j', f'{how}: VLC put back, only foreign items and logs left ({left})', left == ['components-state.keep', 'logs'] + ['pmml'] * own_lav + ['vlc.back'])
        if how == 'cut': expect('j', f"cut: the app's Start menu entry points at its root copy after install ({to}), the uninstall removes it, a foreign entry stays ({os.listdir(sm)})",
                                to.lower() == os.path.join(INS, APP).lower() and os.listdir(sm) == ['foreign.lnk'])
    finally: os.environ.update(kept); subprocess.run(['reg', 'delete', 'HKCU\\' + pot, '/f'], capture_output=True)
def ms_files(part):   # row i: 'i-update' = the update that waits for the file, 'i-file' = a broken installed runtime and what lies at the file's place
    global INS
    stub, rel = lambda n: open(os.path.join(STUBS, n), 'rb').read(), OVR.replace('/', '\\')
    real, need = stub('vcruntime999.dll'), stub('needs-vcruntime999.dll')
    def package(name, data=None, size=0):   # Microsoft's package with the one file; size: the entry claims that many bytes and holds fewer
        z = os.path.join(WORK, 'vc', name + '.zip'); os.makedirs(os.path.dirname(z), exist_ok=True)
        if data is not None:
            with zipfile.ZipFile(z, 'w') as f: f.writestr('x/vcruntime999.dll', data)
            b = bytearray(open(z, 'rb').read()); c = b.index(b'PK\x01\x02')
            if size: struct.pack_into('<H', b, 8, 8); struct.pack_into('<I', b, 22, size); struct.pack_into('<H', b, c + 10, 8); struct.pack_into('<I', b, c + 24, size); write(z, bytes(b))
        return {'version': 'stub', 'x64': {'url': 'file:///' + z.replace('\\', '/'), 'pin': f'{sha(open(z, "rb").read())} {os.path.getsize(z)}' if data is not None else '0' * 64, 'folder': 'x/', 'files': {'vcruntime999.dll': f'{sha(real)} {len(real)}'}}}
    none, good, short = package('none'), package('good', real), package('short', zlib.compress(real, 9)[2:-4][:len(real) // 8], len(real))
    def fresh(name, over, vc, pins, at=None, own={}):   # an install whose overlay file is <over>; at = what lies at the missing file's place; own = more files of its runtime
        global INS
        INS = os.path.join(WORK, 'i-' + name); INSES.append(INS); os.makedirs(INS); shutil.copy(EXE, INS); f = dict(RT, **{rel: over}, **own); keys = f"vendor=NVIDIA\npackage-sha256={pin['Sha256']}\nsubset={pin['Subset']}\noverlay={rel} {sha(over)} {len(over)}\n"
        subprocess.run(['reg', 'delete', 'HKCU\\' + ROOT, '/f'], capture_output=True)
        for u in ('core', 'filter'): put(os.path.join(INS, u), u, '1.0.0')
        for p, b in {**f, 'manifest.txt': manifest('runtime', pin['Version'], f, keys)}.items(): write(os.path.join(INS, 'runtime', p), b)
        for p, b in (at or {}).items(): write(os.path.join(os.path.dirname(os.path.join(INS, 'runtime', rel)), p), b)
        scripts(os.path.join(INS, 'filter'), pins, vc)   # no optional part here: these rows are about one file of a runtime that is current
        write(os.path.join(INS, NAMES['installRoot']['store'] + '.json'), json.dumps({'version': 1, 'records': {k: {'status': 'removed', 'by': 'user', 'why': ''} for k in SHIPPED if k.startswith('helixsr-f')}}).encode())
        return os.path.join(os.path.dirname(os.path.join(INS, 'runtime', rel)), 'vcruntime999.dll')
    write(os.path.join(WORK, 'vc', 'need.dll'), need); row = dict(OV, url='file:///' + os.path.join(WORK, 'vc', 'need.dll').replace('\\', '/'), pin=f'{sha(need)} {len(need)}')
    keep, RTE['overlay'] = RTE['overlay'], f'{rel} {row["pin"]}'; fd = feed('3.0.0', ('core',), None, True); rj = os.path.join(fd, 'release.json')
    try:
        if part == 'i-update':
            # an update whose runtime needs the file; really = the same with a truly broken DLL beside it
            for really in (True, False):
                f = fresh('broken' if really else 'late', RT[rel], none, row); before = tree()
                expect('i', 'download exit 0 without Microsoft\'s file', upd('--download', fd) == 0)
                if really:
                    st = json.load(open(os.path.join(INS, 'pending.json'), encoding='utf-8-sig'))[0]['staging']; b = stub('pushcore.dll')[:3000]; write(os.path.join(st, 'zz.dll'), b)
                    with open(os.path.join(st, 'manifest.txt'), 'ab') as m: m.write(f'file {sha(b)} {len(b)} zz.dll\n'.encode())
                got = upd('--apply', fd); st = reg(); msg = st.get('Message', ''); held, pj, bad = set(reg(r'\Failed')), os.path.join(INS, 'pending.json'), []
                good1 = got == 1 and tree() == before and bool(held) == really and (st.get('FailedVersion') == '3.0.0') == really and not os.path.exists(pj) and ('self-test' in msg) == really and ('it needs vcruntime999.dll from Microsoft' in msg) != really
                if not really:   # the next check, still without the file; an open file here = a write that stops before its rename
                    sd, sj = os.path.join(INS, 'staging'), os.path.join(INS, 'state.json'); put(os.path.join(sd, 'core-2.9.0'), 'core', '2.9.0'); write(sj, b'{ "choices": { "pmml": "No" } }'); was, name2 = has(sj), os.path.join(WORK, 'old-state'); os.link(sj, name2)
                    ids = lambda: {q: (os.stat(q).st_ino, os.stat(q).st_mtime_ns) for u in ('core-3.0.0', 'runtime-' + pin['Version']) for q in glob.glob(os.path.join(sd, u, '**'), recursive=True) if os.path.isfile(q)}
                    moved, first = os.path.exists(os.path.join(INS, 'previous')), ids()   # a swap makes previous\, and a rollback leaves it there
                    with open(sj, 'rb'): upd('--download', fd)
                    bad = [n for n, ok in (('swapped', not moved), ('unpacked again', len(first) > 4 and ids() == first), ("an older release's folder stays", not os.path.exists(os.path.join(sd, 'core-2.9.0')))) if not ok]
                    cut, was = [] if has(sj) == was else ['state.json'], has(pj)   # (its second name is looked at after the next write)
                    with open(pj, 'rb'): r = script('apply-pending')
                    cut += [] if r.returncode == 1 and has(pj) == was else ['pending.json']
                expect('i', f'{"and a broken DLL" if really else "only Microsoft's file missing"}: exit 1 ({got}), the old version {"back" if really else "never moved, the staged one kept for the next check"}, {"recorded" if really else "not recorded"} ({held}) {bad}: "{msg}"', good1 and not bad)
                upd('--check', fd); msg = reg().get('Message', ''); expect('i', f'the next check {"holds it" if really else "offers it again"}: "{msg}"', ('waiting for a newer release' if really else 'is available (runtime') in msg)
            scripts(os.path.join(INS, 'filter'), row, good)
            expect('i', f'the download works: installed, the file is there, nothing of it open', (upd('--download', fd), upd('--apply', fd)) == (0, 0) and has(f) == real and 'unfetched=\n' in open(os.path.join(INS, 'runtime', 'manifest.txt')).read())
            expect('i', f'state.json and pending.json: a write stopped before its rename leaves the old one whole {cut}, the next one is in place, not written into it (a second name keeps it)', not cut and b'NVIDIA' in has(sj) and has(name2) == b'{ "choices": { "pmml": "No" } }')
        else:
            for how in ('the updater', 'Setup'):   # the installed runtime lacks a file of its own: no version that works to wait with, the incomplete new one goes in
                f = fresh('gone' + how[-3:], RT[rel], none, row); how == 'Setup' or upd('--download', fd); os.remove(os.path.join(INS, 'runtime', 'rt.txt'))
                if how == 'Setup': sd = stage('3.0.0', None); scripts(sd, row, none); got = script(*SETUP, ps1=os.path.join(sd, 'pushmpc-install.ps1')).returncode
                else: got = upd('--apply', fd)
                msg = reg().get('Message', ''); expect('i', f'a broken installed runtime, {how}: exit 0 ({got}), replaced, not recorded: "{msg}"', got == 0 and has(os.path.join(INS, 'runtime', 'rt.txt')) == RT['rt.txt'] and has(os.path.join(INS, 'runtime', rel)) == need and not reg(r'\Failed') and 'is installed, but vcruntime999.dll' in msg)
            f = fresh('same', RT[rel], none, row, own={r'other\vcruntime999.dll': real})
            got = upd('--download', fd), upd('--apply', fd); expect('i', f'no download, the installed runtime has the same file: installed {got}, "{reg().get("Message")}"', got == (0, 0) and has(f) == real)
            # what lies at the file's place | the package | what must lie there after the script ran
            for name, at, vc, want in (('half of it', {'vcruntime999.dll': real[:len(real) * 3 // 4]}, good, real), ('its first bytes', {'vcruntime999.dll': real[:100]}, good, real), ('a foreign file', {'vcruntime999.dll': RT[rel][:700]}, good, RT[rel][:700]),
                                       ('nothing, the write fails', {}, short, None), ('a stopped run\'s part, no download', {'vcruntime999.dll.vcpart': real[:700]}, none, None)):
                f = fresh(re.sub(r'\W', '', name), need, vc, row, at); r = script('prepare-runtime', '-ReleaseManifest', rj, '-Xess', 'No', '-Machine', ps1=os.path.join(INS, 'filter', 'pushmpc-install.ps1')); said = [l for l in r.stdout.splitlines() if l.startswith('@@warn')]
                expect('i', f'{name}: {"the pinned file" if want == real else "left as it was" if want else "no file"}, no part left, {len(said)} warning {said}', has(f) == want and not os.path.exists(f + '.vcpart') and '@@result|current=1' in r.stdout and bool(said) == (want != real))
            # the last one's runtime: nothing to install, the file is fetched; its manifest is replaced, never written into (a second name keeps the old one), and a stopped run's part is no file of it
            scripts(os.path.join(INS, 'filter'), row, good); put(os.path.join(INS, 'core'), 'core', '3.0.0'); mf, old = os.path.join(INS, 'runtime', 'manifest.txt'), os.path.join(WORK, 'old-manifest'); os.link(mf, old); was = has(old); write(mf + '.new', b'cut')
            upd('--download', fd); st = reg()
            expect('i', 'its manifest was replaced in one step, the part is gone', has(old) == was != has(mf) and not os.path.exists(mf + '.new') and b'manifest.txt.new' not in has(mf))
            expect('i', f'nothing to install: the missing file came, no version offered: {st.get("Status")} "{st.get("Message")}"', has(f) == real and st.get('Status') == 'UpToDate' and not st.get('AvailableVersion') and not os.path.exists(os.path.join(INS, 'pending.json')))
    finally: RTE['overlay'] = keep
INSES = [INS]
shutil.rmtree(WORK, ignore_errors=True); os.makedirs(WORK)
if not PART:   # the whole run: the stubs once, then every group side by side, its lines in the groups' order
    try:
        os.makedirs(STUBS); build_stubs(); os.environ['PM_E2E_STUBS'] = STUBS
        runs = [(g, subprocess.Popen([sys.executable, '-I', '-B', '-u', os.path.abspath(__file__), EXE, os.path.join(WORK, g), f'--rows={g}', *(a for a in sys.argv if a == '--keep')],
                stdout=open(os.path.join(WORK, g + '.out'), 'wb'), stderr=subprocess.STDOUT, creationflags=0x08000000)) for g in GROUPS if not ROWS or g in ROWS.split(',')]
        for g, p in runs:
            if p.wait(): fails.append(g)
            sys.stdout.write(open(os.path.join(WORK, g + '.out'), encoding='utf-8', errors='replace').read()); print(f'-- rows {g}: exit {p.returncode}', flush=True)
    finally:
        if '--keep' not in sys.argv: shutil.rmtree(WORK, ignore_errors=True)
    print('updater-sandbox:', 'PASS' if runs and not fails else 'FAILED: rows ' + '; '.join(fails)); sys.exit(0 if runs and not fails else 1)
try:
    runtime_stubs()
    for u in ('core', 'filter', 'plexnative'): put(os.path.join(INS, u), u, '1.0.0')
    for p, b in {**RT, 'manifest.txt': RTM}.items(): write(os.path.join(INS, 'runtime', p), b)   # in no release before d
    shutil.copy(EXE, INS)   # an install has it at its root (the script runs that one)
    scripts(os.path.join(INS, 'filter'), dict(OV, url='file:///' + os.path.join(WORK, 'missing', 'x.dll').replace('\\', '/')))   # the installed filter's script (the updater runs it): the overlay's URL unreachable first
    for case, ver, units, bad, mode, rc, after, status, failed, logs, newer, says in (c + ({}, [])[len(c) - 10:] for c in CASES if ROWS[0] <= c[0] <= ROWS[2]):
        if mode == 'setup' and INS == INSES[0]:   # a fresh PC: empty install folder, no status key
            INS = os.path.join(WORK, 'fresh'); INSES.append(INS); os.makedirs(os.path.join(INS, 'logs'))
            subprocess.run(['reg', 'delete', 'HKCU\\' + ROOT, '/f'], capture_output=True)
        fd = stage(ver, bad) if mode == 'setup' else feed(ver, units, bad, case in 'ad')   # a and d: the release names the installed runtime's package (+ overlay)
        pj = os.path.join(INS, 'pending.json')
        if case == 'a':   # the automatic path, the overlay's URL unreachable: one warning, the package's file stays, no runtime staged; then the URL works
            p = subprocess.Popen([sys.executable, '-I', '-B', '-c', 'import time; time.sleep(3)'], creationflags=0x08000000)   # a player that closes soon after it asked
            subprocess.run(['reg', 'add', 'HKCU\\' + KEY, '/v', 'LastAutoLaunch', '/t', 'REG_QWORD', '/d', '1', '/f'], capture_output=True); got = upd('--auto', fd, '--force', '--parent-pid', str(p.pid))
            expect(case, f'a player that closes early: exit {got}, no check was made {sorted(reg())}, its next video asks again', p.wait() == 0 == got and not {'LastAutoLaunch', 'LastCheck', 'Status'} & set(reg()))
            b0, late, lp = rt_file(), 'could not be fetched; it is tried again at the next check', os.path.join(INS, 'logs', 'updater.log')
            for verb, f2, want in (('--download', feed('1.0.8', (), None, True), 'Error'), ('--auto', feed('1.0.9', ('core',), None, True), 'Error'), ('--download', fd, 'Downloaded')):   # nothing else new; the others installed; the others staged
                os.path.exists(lp) and os.remove(lp); got = upd(verb, f2, '--force'); st = reg(); ver1 = open(os.path.join(INS, 'core', 'unit.txt')).read().split()[1]
                expect(case, f'unreachable overlay, {verb} of {os.path.basename(f2)}: exit 1 ({got}), core {ver1}, {st.get("Status")} "{st.get("Message")}"', got == 1 and st.get('Status') == want and late in st.get('Message', '') and ver1 == ('1.0.0' if '1.0.8' in f2 else '1.0.9')
                       and os.path.exists(pj) == (want == 'Downloaded'))
            lg = open(os.path.join(INS, 'logs', 'updater.log'), encoding='utf-8', errors='replace').read(); pend = open(pj, encoding='utf-8-sig').read()
            expect(case, 'unreachable overlay: one warning, the package\'s file stays, no runtime staged', lg.count("the package's copy stays") == 1 and rt_file() == b0 and '"runtime"' not in pend)
            upd('--check', fd); expect(case, f'unreachable overlay: the next check offers the runtime again ("{reg().get("Message")}")', 'runtime' in reg().get('Message', ''))
            scripts(os.path.join(INS, 'filter')); os.remove(pj)
        setup = lambda: script(*SETUP, ps1=os.path.join(fd, 'pushmpc-install.ps1'))
        if mode == 'setup' and not bad and not newer:   # Setup while a process holds the installed core: refused (-Now), then the repair below
            st0 = reg(); refused(case, holding(setup), st0, [pj] + [os.path.join(INS, 'staging', f'{u}-{ver}') for u in units])
            waiting = [(u, v, os.path.join(INS, 'staging', f'{u}-w')) for u, v in (('filter', '2.0.0w'), ('core', '2.0.2'))]   # then a waiting update
            for u, v, w in waiting: put(w, u, v)
            json.dump([{'name': u, 'version': v, 'staging': w, 'release': '2.0.2'} for u, v, w in waiting], open(pj, 'w'))
        for u, v in newer.items(): put(os.path.join(INS, u), u, v)
        if mode in ('', 'tamper'):   # a BOM in front, as older installer scripts wrote pending.json
            expect(case, 'download exit 0', upd('--download', fd) == 0); write(pj, b'\xef\xbb\xbf' + open(pj, 'rb').read())
        pkg = os.path.join(INS, 'download', 'plexnative-cache.bin')
        if mode != 'setup':   # a stale plexnative record and package (the per-unit cleanup)
            write(pkg, b'cache'); subprocess.run(['reg', 'add', 'HKCU\\' + KEY + r'\Failed', '/v', 'plexnative', '/d', 'stale', '/f'], capture_output=True)
        if mode == 'tamper':
            st = os.path.join(INS, 'staging', f'plexnative-{ver}', 'unit.txt'); b = bytearray(open(st, 'rb').read()); b[0] ^= 1; write(st, bytes(b))
        before, log0, apps0 = tree(), os.path.getsize(os.path.join(INS, 'logs', 'updater.log')) if os.path.exists(os.path.join(INS, 'logs', 'updater.log')) else 0, reg(key=APPS)
        r = script('update', '-ReleaseManifest', os.path.join(fd, 'release.json'), '-AllowUnsigned', '-Xess', 'No') if mode == 'script' else (holding(setup) if newer else app_open(setup) if case == 'f' and os.path.exists(os.path.join(INS, APP)) else setup()) if mode == 'setup' else None
        expect(case, f'apply exit {rc}', (r.returncode if r else upd('--apply', fd)) == rc)
        if r and 'DisplayName' not in apps0: print(f'{case} NOT ASSERTED --no-register (no Apps entry in this hive)')
        elif r: expect(case, '-NoRegister reached the updater: the Apps entry kept its version and size', reg(key=APPS) == apps0)
        log = open(os.path.join(INS, 'logs', 'updater.log'), 'rb').read()[log0:].decode('utf-8', 'replace')   # log0 counts bytes (CRLF lines)
        vers = {u: open(os.path.join(INS, u, 'unit.txt')).read().split()[1] for u in after}
        expect(case, f'units {after}', vers == after)
        expect(case, 'pending.json gone', not os.path.exists(os.path.join(INS, 'pending.json')))
        msg = reg().get('Message', '')
        expect(case, f'status names {status}: "{msg}"', all(s in msg for s in status))
        fr = reg(r'\Failed'); expect(case, f'Failed = {sorted(failed) or "none"} ({fr})', set(fr) == failed)
        at = [log.find(l) for l in logs]; expect(case, f'log has {logs} in that order', -1 not in at and at == sorted(at))
        if mode == 'setup':   # decision 1: a failed first-install check stays visible (FailedVersion, Error as a warning); a good one clears it
            st = reg(); out = r.stdout.replace('\r', '')
            expect(case, f'Status {st.get("Status")}, FailedVersion {st.get("FailedVersion")}, the message as a {"warning" if bad else "note"}',
                   (st.get('Status') == 'Error') == bool(bad) and st.get('FailedVersion') == (ver if bad else None) and f'@@{"warn" if bad else "info"}|{msg}\n' in out)
            says = says + ['@@info|regsvr32 skipped (-NoRegister)']
            expect(case, f'output has {says}', all(l in out for l in says))
        elif mode == 'tamper': expect(case, 'nothing changed: install, stale Failed value, package', tree() == before and os.path.exists(pkg))
        else: expect(case, 'staying units: Failed value cleared, package cleaned', 'plexnative' not in reg(r'\Failed') and not os.path.exists(pkg))
        if case in 'adef': expect(case, f'runtime has the overlay ({OV["url"]}), its pin in the manifest, fetched once', overlay_ok())
        if case == 'a': upd('--check', fd); expect(case, f'a second automatic run: up to date ("{reg().get("Message")}")', reg().get('Status') == 'UpToDate')
        if case == 'f':
            expect(case, 'a re-run: the runtime is current', f'@@info|runtime {pin["Version"]} (subset {pin["Subset"]}) is already installed' in out)
            got = {f['rel']: has(os.path.join(INS, f['rel'])) for k in ('helixsr-common', 'helixsr-fg') for f in SHIPPED[k]['files']}; want = {f['rel']: f['sha256'] for k in ('helixsr-common', 'helixsr-fg') for f in SHIPPED[k]['files']}
            expect(case, f'an optional part came with Setup, offline ({len(want)} files as drawn)', {k: b and sha(b).upper() for k, b in got.items()} == want)
            a, old = os.path.join(INS, APP), os.path.join(INS, re.sub(r'(\.[^.]*)$', r'.old\1', APP)); new = unit_files('filter', ver, None, True)[APP]
            expect(case, f'root copy {APP}: Setup while it runs (exit {r.returncode}) leaves it equal to the new filter copy', r.returncode == 0 and has(a) == has(os.path.join(INS, 'filter', APP)) == new)
            os.path.exists(a) and os.remove(a); lp = os.path.join(INS, 'logs', 'updater.log'); l2 = os.path.getsize(lp); r2 = setup()
            expect(case, f'root copy {APP}: a repair with every unit installed (exit {r2.returncode}) makes the missing one, no {os.path.basename(old)} left', r2.returncode == 0 and has(a) == new and not os.path.exists(old))
            expect(case, 'a same-version repair says filter and core are already installed and installs no unit', all(f'@@info|{u} {ver} is already installed' in r2.stdout for u in ('filter', 'core'))
                   and not re.search(r'\] installed \w+ \S+\r?$', open(lp, 'rb').read()[l2:].decode('utf-8', 'replace'), re.M))   # the updater's per-unit line (updater.cpp "installed <unit> <version>")
        if mode == 'script':
            r = script('prepare-runtime', '-ReleaseManifest', os.path.join(fd, 'release.json'), '-Xess', 'No', '-Machine'); expect(case, 'a re-run: prepare-runtime says current', '@@result|current=1' in r.stdout)
        if bad and mode != 'setup':
            upd('--check', fd); expect(case, 'recheck holds the blamed set', 'waiting for a newer release' in reg().get('Message', ''))
        if mode == 'script':   # the script's rollback (an in-use refusal: Setup's, row f)
            dll = os.path.join(INS, 'core', 'pushcore.dll'); r = script('rollback', '-Component', 'core')
            expect(case, f'rollback exit 0, core back to 1.1.0: "{r.stdout.strip()[-120:]}"', r.returncode == 0 and open(dll.replace('pushcore.dll', 'unit.txt')).read().split()[1] == '1.1.0')
    if ROWS == 'a-d': load_check()
    if ROWS[0] == 'i': ms_files(ROWS)
    if ROWS[0] == 'j': own_record(ROWS[2:], ROWS == 'j-gone')
    expect('all', 'no regsvr32 call', not any('regsvr32' in open(l, encoding='utf-8', errors='replace').read() for i in INSES for l in glob.glob(os.path.join(i, 'logs', 'updater.log'))))
finally:
    subprocess.run(['reg', 'delete', 'HKCU\\' + ROOT, '/f'], capture_output=True)
    if '--keep' not in sys.argv: shutil.rmtree(WORK, ignore_errors=True)
if fails: print(f'{len(fails)} FAILED: ' + '; '.join(fails))
sys.exit(1 if fails else 0)
