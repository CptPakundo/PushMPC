# The updater's one end-to-end check (on demand and at release; not on every push): the real updater exe and the installer script on throwaway installs and
# local feeds. tests/contract covers the plan and apply logic on fakes, this the Windows parts it cannot. Nothing outside the work folder and the sandbox
# registry root is touched (PUSHMPC_REG_ROOT, which every child inherits; --allow-unsigned, --no-register); both are deleted after.
# a  the automatic path: a player that closes early, then an update, then up to date
# b  a filter that fails its self-test is rolled back with core and held     c  a staged file changed: nothing moves
# d  the script's update and its rollback
# e  Setup from an unpacked release into an empty folder: a filter that fails its check stays, as a warning; every part this card gets came with it
# f  Setup while a process holds core: refused, nothing left pending; then a repair: of a waiting update the older filter is superseded, the newer core fails
#    against the installed bad filter and is dropped, Setup's own go in and every record is cleared
# g  Setup over a newer filter and core while a process holds core: both stay (--kept); nothing moves, so nothing is refused
# h  a filter's self-test that its clock ends (--test-check, the stub filter's own delay): old filter and core stay, nothing is held against the new ones, they wait. On which evening that was
#    stays with the parts' records, whoever writes pending.json anew: a slow one gets through on the next evening, one that hangs is held then, also where a program held the new files
#    when they had to go back; the installed core's own check cut as well: the second evening the new one goes in, and the same run's own look for updates still says so; a Setup that finds such an update waiting goes on
# i  Microsoft's files (a stand-in vcruntime999.dll, which no Windows has, in a local package): what lies at its place before, another part that has it, a write that fails
# j  Setup's own record (state.json) damaged before an install, a repair and an uninstall, with PotPlayer's list under the sandbox root. j-cut: the three whole;
#    j-empty, j-gone: one function reads it (Read-State), so the script's PotPlayer step twice and a whole uninstall
# m  a new core with a broken shader takes one method of a part that stays: the update goes back, though the part's other method works. PM_E2E_CORE, PM_E2E_RUNTIME: a
#    real core's folder and runtime folder in place of the stand-ins (this PC's card). Then what is unasked is asked once the player that started the updater has closed, not before,
#    once, and not while another film plays: after a new driver, and after an update
# l  two updaters at once: the one somebody asked for waits, ends with an exit code of its own and says so, --auto ends in silence; the script stops and leaves what waits, and nothing of its
#    own: its list is the updater's only once that has its turn. A list older than the program: named once, and gone through again only when another list is there;
#    another program has pending.json open at the moment a download writes it: written all the same; one has a file open where a rollback lays its own: refused, nothing of the script's left;
#    a player's start that ends an exchange which broke off: with automatic updates off the parts are left alone, nothing goes online
# o  the graphics card is somebody else's (a stand-in says so: PUSHMPC_TEST_LOAD, which every other group has on "free"): what needs it waits and is used by nobody, what does not goes in; a restart, a newer
#    update, a game and a film in the middle of the test, a card that is never free and the person's word, automatic updates off; Setup over a version, on a fresh PC and as a repair; an uninstall
# n  (group k) no release yet: said quietly, no error; an address that leads nowhere stays one
# k  an update of PushMPC's own mpv: what the user has beside it (mpv.conf, portable_config) stays as it is; the logon task asks which methods work only when it put files in
# The other makers' parts are drawn: one folder holds every pinned file (Setup's -PackageCache), the copied pin list has those bytes' hashes and no address that leads anywhere.
# What a part's load check counts is newest.py's.
# The GROUPS share no install: each is a process with its own registry root and work folder, side by side, over one set of stub DLLs; so two
# whole runs may run side by side too.
#   py -3 -I -B tests/e2e/updater-sandbox.py <PushMpcUpdater.exe> [work folder] [--keep] [--rows=<group>[,<group>]]      exit 0 = every case passed
import ctypes, glob, hashlib, json, os, re, shutil, struct, subprocess, sys, tempfile, time, zipfile, zlib
ARGS = [a for a in sys.argv[1:] if not a.startswith('--')]
EXE = os.path.abspath(ARGS[0])
WORK = os.path.abspath(ARGS[1] if len(ARGS) > 1 else tempfile.mkdtemp(prefix='pushmpc-updater-e2e-'))
GROUPS = ('a-d', 'e-g', 'h', 'i', 'j-cut', 'j-empty', 'j-gone', 'k', 'l', 'm', 'o')
ROWS = next((a[7:] for a in sys.argv if a.startswith('--rows=')), ''); PART = os.environ.get('PM_E2E_STUBS')   # PART: the stub folder of the run this one group belongs to
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stubs')
REPO = os.path.abspath(os.path.join(SRC, '..', '..', '..'))
REGROOT = re.search(r"PM_kRegRoot='(.+)'", open(os.path.join(REPO, 'scripts', 'pm_names.sh'), encoding='utf-8').read()).group(1)
PENDING = 'pending.json'   # what waits (logic/install_root.h)
INS, STUBS = os.path.join(WORK, 'install'), PART or os.path.join(WORK, 'stubs')
ROOT = REGROOT + f'-run\\updater-e2e-{os.getpid()}@{int(time.time())}'   # a run root by name and time, as every test run's: what a killed run leaves is swept with them
KEY = ROOT + r'\Update'   # the updater's status key under the sandbox root
os.environ['PUSHMPC_DATA_DIR'] = os.path.join(WORK, 'data')   # what plays and what was tried: each group's own
os.environ['PUSHMPC_REG_ROOT'] = ROOT   # the one registry override: the updater, the script and Setup follow it
APPS = ROOT + r'\Apps'   # a redirected root's entry among Windows' apps (logic/update AppsKey): written by the updater unless --no-register
LOAD = os.environ['PUSHMPC_TEST_LOAD'] = os.path.join(WORK, 'load.txt')   # who has the card just now, whatever else this PC does (updater selftest.cpp ToldProbe)
def load(who): write(LOAD, who.encode())
def scoped(name):   # a lock's name on this root (pm_root.h ScopedName)
    h = 2166136261
    for c in ROOT: h = (h ^ ord(c)) * 16777619 & 0xffffffff
    return f'{name}-{h:08x}'
ctypes.windll.kernel32.SetErrorMode(0x8003)   # no error boxes for us or the updater's children
os.environ.update(PUSHMPC_TEST_GPU='10DE:2B85:test GPU', PUSHMPC_DISABLE_XESSFG='1', PUSHMPC_DISABLE_XESSSR='1')   # every script run, the updater's too
sha = lambda b: hashlib.sha256(b).hexdigest().upper()
has = lambda p: open(p, 'rb').read() if os.path.exists(p) else None
fails = []
ASKED = 'the methods nobody had asked about'   # the updater's log: it asked (AskMethods); on a sandbox install everything is unasked, as after a new driver
NAMES = json.load(open(os.path.join(REPO, 'schema', 'names.json'), encoding='utf-8'))
RJ = next(f for f in NAMES['installRoot']['files'] if f.startswith('release'))
VAL = {e['id']: e['value'] for g in NAMES['groups'].values() for e in g}
APP, ROOTS = VAL['kAppExeWin'], [VAL[i] for i in NAMES['ship']['root']]   # the companion app; the programs run from the install root (names.json ship.root)

def build_stubs():
    vs = subprocess.run([os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe'), '-latest', '-products', '*',
                         '-property', 'installationPath'], capture_output=True, text=True).stdout.strip()
    inc = os.path.join(REPO, 'engine', 'include')
    cl = [f'cl /nologo /O1 /LD /DGOOD "{SRC}\\fakefilter.c" /Fe:filter-good.ax /link /NOLOGO ole32.lib /EXPORT:DllGetClassObject',
          f'cl /nologo /O1 /LD /DGOOD /DSLOW "{SRC}\\fakefilter.c" /Fe:filter-slow.ax /link /NOLOGO ole32.lib /EXPORT:DllGetClassObject',
          f'cl /nologo /O1 /LD "{SRC}\\fakefilter.c" /Fe:filter-bad.ax /link /NOLOGO ole32.lib /EXPORT:DllGetClassObject',
          f'cl /nologo /O1 /LD /DPUSHCORE_BUILD /I"{inc}" "{SRC}\\fakecore.c" /Fe:pushcore.dll']
    write(os.path.join(STUBS, 'dep.c'), b'__declspec(dllexport) int dep(void) { return 1; }'); write(os.path.join(STUBS, 'use.c'), b'int dep(void); __declspec(dllexport) int use(void) { return dep(); }')
    write(os.path.join(STUBS, 'app.c'), b'#include <stdio.h>\nint main(void) { while (getchar() != EOF); return 0; }'); cl.append('cl /nologo /O1 app.c /Fe:app.exe')   # the companion app's stand-in: it runs until its starter lets go of its input
    cl += ['cl /nologo /LD dep.c /Fe:vcruntime999.dll', 'cl /nologo /LD use.c vcruntime999.lib /Fe:needs-vcruntime999.dll']   # row i
    bat = os.path.join(STUBS, 'b.cmd')
    open(bat, 'w').write(f'@call "{vs}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul || exit /b 1\n' + ''.join(c + ' || exit /b 1\n' for c in cl))
    r = subprocess.run(['cmd', '/c', bat], cwd=STUBS, capture_output=True, text=True, creationflags=0x08000000)
    if r.returncode: raise RuntimeError('stub build failed:\n' + r.stdout[-1500:])
    for row in SHIPPED.values():
        for f in drawn_files(row): write(os.path.join(STUBS, 'near', *near(f).split('/')), drawn(f))

# the pinned parts, drawn: a file's bytes follow from its place below runtime\ or pmml\, which is where the engine looks for it in the folder given
SHIPPED, PINS = (json.load(open(os.path.join(REPO, 'scripts', n), encoding='utf-8-sig')) for n in ('pins.json', 'runtime-pins.json'))
near = lambda f: f['rel'].split('/', 1)[1]
drawn = lambda f: open(os.path.join(STUBS, 'pushcore.dll'), 'rb').read() if f['rel'].endswith('.dll') else near(f).encode()
def drawn_files(row): return [f for f in row['files'] if 'sha256' in f and 'text' not in f and 'copy' not in f] if isinstance(row, dict) and 'files' in row else []
def draw_pins():
    global SHIPPED
    for row in SHIPPED.values():
        for f in drawn_files(row): row.pop('signer', None); f.update(sha256=sha(drawn(f)).upper(), size=len(drawn(f)))
    SHIPPED = json.loads(json.dumps(SHIPPED).replace('https://', 'https://sandbox.invalid/'))

def unit_files(unit, ver, bad, setup=False):
    f = {'unit.txt': f'{unit} {ver}\n'.encode()}
    if setup and unit == 'app': f['PushMpcUpdater.exe'] = open(EXE, 'rb').read()   # a release's app part carries the updater
    if setup and unit == 'app': f.update({VAL[i]: open(os.path.join(STUBS, 'app.exe'), 'rb').read() + ver.encode() for i in NAMES['ship']['built']})   # and the built programs (names.json ship.built), one copy per version
    if unit == 'filter': f['PushMpcFilter.ax'] = open(os.path.join(STUBS, f'filter-{"slow" if bad == "slow" else "bad" if bad else "good"}.ax'), 'rb').read()
    if unit == 'filter': f['PushMpcExit.dll'] = open(os.path.join(STUBS, 'pushcore.dll'), 'rb').read() + ver.encode()
    if unit == 'core': f['pushcore.dll'] = open(os.path.join(STUBS, 'pushcore.dll'), 'rb').read()
    return f

def put(d, unit, ver, bad=False, setup=False):   # a unit's files, with those that lie in folder d already, and its manifest there (a release's app part: root= as the stage writes it)
    here = {os.path.relpath(os.path.join(b, p), d): has(os.path.join(b, p)) for b, _, fs in os.walk(d) for p in fs if setup and p != 'manifest.txt'}
    files = {**here, **unit_files(unit, ver, bad, setup)}
    for p, b in {**files, 'manifest.txt': manifest(unit, ver, files, f'root={"|".join(ROOTS)}\n' if setup and unit == 'app' else '')}.items(): write(os.path.join(d, p), b)

def manifest(unit, ver, files, extra=''):   # plexnative names a downloaded package: its cleanup is part of the per-unit step
    extra += f'package={unit}-cache.bin\n' if unit == 'plexnative' else ''
    return (f'component={unit}\nversion={ver}\n{extra}' + ''.join(f'file {sha(b)} {len(b)} {p}\n' for p, b in sorted(files.items()))).encode()

def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True); open(path, 'wb').write(data)

def feed(ver, units, bad):
    d, comps = os.path.join(WORK, f'feed-{ver}'), []; os.makedirs(d, exist_ok=True)
    for u in units:
        files = unit_files(u, ver, u == bad); m = manifest(u, ver, files); z = os.path.join(d, f'{u}-{ver}.zip')
        with zipfile.ZipFile(z, 'w') as zf:
            zf.writestr('manifest.txt', m)
            for p, b in files.items(): zf.writestr(p, b)
        comps.append({'name': u, 'version': ver, 'url': f'{u}-{ver}.zip', 'sha256': sha(open(z, 'rb').read()), 'manifestSha256': sha(m), **({'arch': ['x64']} if u == 'mpv-build' else {})})
    json.dump({'schema': 3, 'release': ver, 'channel': 'Stable', 'components': comps}, open(os.path.join(d, RJ), 'w'))
    return d

def scripts(d, vc=None):   # the parts of this repository's own files below d, as the stage lays them out (names.json ship.files), each with its manifest: app, lists, auto-data
    for part in ('app', 'lists', 'auto-data'):
        for n in NAMES['ship']['files'][part]: write(os.path.join(d, part, *(n.split('/./')[1].split('/') if '/./' in n else [os.path.basename(n)])), has(os.path.join(REPO, 'scripts', n)))
    json.dump(dict(PINS, VcRuntime=vc or PINS['VcRuntime']), open(os.path.join(d, 'lists', 'runtime-pins.json'), 'w')); json.dump(SHIPPED, open(os.path.join(d, 'lists', 'pins.json'), 'w'))
    for part in ('app', 'lists', 'auto-data'):
        p = os.path.join(d, part); write(os.path.join(p, 'manifest.txt'), manifest(part, '1.0.0', {os.path.relpath(os.path.join(b, f), p): has(os.path.join(b, f)) for b, _, fs in os.walk(p) for f in fs if f != 'manifest.txt'}))
def number(d, ver): write(os.path.join(d, RJ), json.dumps({'schema': 3, 'release': ver, 'tag': f'v{ver}', 'components': []}).encode())   # the release's list: the one home of the number
def stage(ver, bad):   # an unpacked release: its list and every part an install needs (a module of the engine is not in it: no fault)
    d = os.path.join(WORK, f'setup-{ver}'); scripts(d); number(d, ver)
    for u in ('lists', 'auto-data', 'core', 'filter', 'app'): put(os.path.join(d, u), u, ver, u == bad, True)
    return d
def tree():   # the install's units (staging, downloads, logs, pending.json and the parts' records excluded)
    out = []
    for base, _, fs in sorted(os.walk(INS)):
        for f in sorted(fs):
            rel = os.path.relpath(os.path.join(base, f), INS).replace('\\', '/')
            if rel.split('/')[0] not in ('staging', 'download', 'logs', PENDING) and not rel.startswith('components-state.'): out.append((rel, sha(open(os.path.join(base, f), 'rb').read())))
    return out

def upd(verb, fd, *a):
    r = subprocess.run([EXE, verb, '--install-dir', INS, '--feed', fd, '--allow-unsigned', '--no-register', *a], capture_output=True, timeout=300, creationflags=0x08000000)
    upd.out = r.stdout.decode('utf-8', 'replace'); return r.returncode
SETUP = ('install', '-Machine', '-PackageCache', os.path.join(STUBS, 'near'), '-Xess', 'No', '-NoMpcHc', '-NoMpcBe', '-NoPotPlayer', '-NoKodi', '-PlexSwap', 'No', '-NoMpv', '-NoVlc',
         '-MpvBuild', 'No', '-LibmpvSwap', 'No', '-AnimeUpscalers', 'No', '-ComponentChoice', 'content-model=removed,helixsr-fg=wanted', '-Pmml', 'No', '-Capture', 'Off', '-NoTask')   # every step outside the install folder off
SM = {k: re.sub(r'\{(\w+)\}', lambda m: VAL[m.group(1)], e['name']) for k, e in NAMES['startMenu']['entries'].items()}   # the Start menu entries' names (names.json startMenu)
def script(*a, ps1=os.path.join(WORK, 'scripts', 'app', 'pushmpc-install.ps1')):   # the installer script against the sandbox (its updater key follows the test root; its Start menu folder beside INS, never the real one)
    return subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', ps1,
                           *a, '-InstallDir', INS, '-StartMenu', INS + '-start-menu', '-NoRegister'], capture_output=True, text=True, errors='replace', timeout=300, creationflags=0x08000000)

def holding(run):   # run() while a process holds the installed core's dll (a player's stand-in)
    h = subprocess.Popen([sys.executable, '-I', '-B', '-c', f'import ctypes,sys; ctypes.WinDLL({os.path.join(INS, "core", "pushcore.dll")!r}); print(1, flush=True); sys.stdin.read()'],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, creationflags=0x08000000)
    h.stdout.readline()
    try: return run()
    finally: h.stdin.close(); h.wait()
def app_open(run):   # run() while the app's root copy runs as Setup left it (its stand-in), stopped by its own handle after
    h = subprocess.Popen([os.path.join(INS, APP)], stdin=subprocess.PIPE, creationflags=0x08000000); t = time.monotonic()
    try: r = run(); expect('f', f"the app's stand-in still runs when Setup returns after {time.monotonic() - t:.0f} s (its exit: {h.poll()})", h.poll() is None); return r
    finally: h.stdin.close(); h.kill(); h.wait()

def refused(case, r, st0, left):   # an apply refused in use: exit 1 naming the holder, status as before, nothing left pending or staged
    left = [k for k, v in {**st0, **reg()}.items() if reg().get(k) != st0.get(k)] + [p for p in left if os.path.exists(p)]
    expect(case, f'refused in use, names the holder, status as before, nothing pending or staged: "{r.stdout.strip()[-120:]}" (left: {left})',
           r.returncode == 1 and 'in use by python' in r.stdout.lower() and not left)

def entry(): [subprocess.run(['reg', 'add', 'HKCU\\' + APPS, '/v', k, '/d', v, '/f'], capture_output=True) for k, v in (('DisplayName', 'sandbox'), ('DisplayVersion', '0'))]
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
     ['Updated to PushMPC 1.4.0'], set(), ['installed core 1.4.0', 'installed plexnative 1.4.0']),
    ('e', '2.0.0', ('core', 'filter'), 'filter', 'setup', 0, {'core': '2.0.0', 'filter': '2.0.0'},
     ['2.0.0 is installed, but the filter did not load (self-test 13) with the new core 2.0.0', 'nothing was installed before, so it stays'], {'core', 'filter'}, ['installed core 2.0.0', 'installed filter 2.0.0']),
    ('f', '2.0.1', ('core', 'filter'), None, 'setup', 0, {'core': '2.0.1', 'filter': '2.0.1'}, ['Updated to PushMPC 2.0.1'], set(),
     ['superseded filter 2.0.0w', 'rolled back core', 'not installed: the filter did not load (self-test 13) with the new core 2.0.2.', 'installed core 2.0.1', 'installed filter 2.0.1']),
    ('g', '2.0.1', ('core', 'filter'), None, 'setup', 0, {'core': '2.0.2', 'filter': '2.0.2'}, ['PushMPC 2.0.2 is installed and passed its checks'], set(),
     ['kept the newer core 2.0.2', 'kept the newer filter 2.0.2'], {'core': '2.0.2', 'filter': '2.0.2'},
     ['@@info|core 2.0.2 stays', '@@info|filter 2.0.2 stays']),
]
def own_record(how, own_lav):   # row j: what uninstall leaves is what was there before, whatever state.json holds; own_lav: the user's own LAV Video entry; a pmml folder without a record is the user's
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
            os.path.exists(sj) and os.remove(sj); how != 'gone' and write(sj, b[:b.rfind(b':')] if how == 'cut' else b'')
        for k in (ROOT, pot): subprocess.run(['reg', 'delete', 'HKCU\\' + k, '/f'], capture_output=True)   # beside the settings root: uninstall removes that whole
        add('0000', Type=1, Disabled=0, Name='LAV Video Decoder' if own_lav else 'A filter of the user', CLSID='{EE30215D-164F-4A92-A4EB-9D4C13390F9F}' if own_lav else '{00000000-1111-2222-3333-444444444444}', Path=lav, FilterType=0, Merit=0x00800003, MeritHi=0, mod0000='{73646976-0000-0010-8000-00AA00389B71}')
        add('0001', Type=0, Disabled=0, Name='VapourSynth Filter', CLSID='{3AB7506B-FC4A-4144-8EE3-A97FAB4F9CB3}'); add('0002', Type=0xFFFFFFFE); was = listed()
        steps = [('cut', flags)] * 2 if how == 'cut' else [(how, ['step-install', '-Part', 'potplayer'] + flags[flags.index('-PlayerRegRoot'):])] * 2; rcs = []
        if how != 'cut': put(os.path.join(INS, 'filter'), 'filter', '2.0.1')   # an install is there: its filter
        for x, a in steps: damage(x); rcs.append(script(*a, ps1=os.path.join(fd, 'app', 'pushmpc-install.ps1')).returncode)
        mine, sm = [e for e in listed() if 'PushMPC Filter' in str(e)], INS + '-start-menu'; lnk = os.path.join(sm, SM['app'] + '.lnk')
        if how == 'cut':   # the app's entry as install left it (its target read back), and a foreign entry beside it
            to = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', f"(New-Object -ComObject WScript.Shell).CreateShortcut('{lnk}').TargetPath"], capture_output=True, text=True, creationflags=0x08000000).stdout.strip()
            write(os.path.join(sm, 'foreign.lnk'), b'x')
        write(os.path.join(INS, 'vlc', 'pushmpc-vlc.ps1'), b'param($Action, $PluginDir) [IO.File]::WriteAllText("$PluginDir.back", $Action)')   # a stand-in for VLC's own installer
        write(os.path.join(INS, 'vlc', 'manifest.txt'), manifest('vlc', '2.0.1', {'pushmpc-vlc.ps1': has(os.path.join(INS, 'vlc', 'pushmpc-vlc.ps1'))}))
        his = [os.path.join(INS, *p) for p in (('vlc', 'mine.conf'), ('filter', 'mine', 'notes.txt'))]   # the user's own, in a player's part and in one every install has
        for p in his: write(p, b'mine')
        write(os.path.join(INS, 'pmml', 'ort', 'manifest.txt' if how == 'cut' else 'x.txt'), b'component=pmml\\ort\n')
        write(os.path.join(INS, 'components-state.keep'), b'foreign')   # not ours: the uninstall removes only the files PushMPC writes
        write(os.path.join(INS, 'pending.json.tmp'), b'[')   # ours: the updater's write of pending.json, stopped before its rename
        data = os.environ['PUSHMPC_DATA_DIR']; own = [os.path.join('costs', 'user.json'), os.path.join('policy', 'user', 'mine.json')]; ours = [os.path.join('costs', f) for f in ('measured.json', 'trials.json')]
        for f in own + ours: write(os.path.join(data, f), b'{}')   # what this PC was measured at, and what the user wrote beside it
        os.makedirs(os.path.join(data, 'now-playing'), exist_ok=True)
        for d in (os.path.join(fd, 'app'), os.path.join(fd, 'updater', 'bin'), INS, os.path.join(INS, 'app')):
            if how == 'gone' and os.path.exists(os.path.join(d, 'PushMpcUpdater.exe')): os.remove(os.path.join(d, 'PushMpcUpdater.exe'))
        damage(); r = script(*[a for a in flags if a not in ('install', '-NoVlc')], 'uninstall', *(['-KeepSettings'] if how == 'empty' else []), ps1=os.path.join(fd, 'app', 'pushmpc-install.ps1')); rcs.append(r.returncode)
        stays = [os.path.relpath(os.path.join(b, f), INS) for d in ('vlc', 'filter') for b, _, fs in os.walk(os.path.join(INS, d)) for f in fs]
        expect('j', f"{how}: of a part's folder only the user's files are left ({stays})", sorted(stays) == sorted(os.path.relpath(p, INS) for p in his) and all(has(p) == b'mine' for p in his))
        for d in ('vlc', 'filter'): shutil.rmtree(os.path.join(INS, d), ignore_errors=True)   # looked at
        end, svp = listed(), how == 'cut'   # a cut file still names SVP's entry; otherwise nobody knows who switched it off: it stays off, and Setup says so
        if not svp: was = [tuple(('Disabled', '0x1') if x == ('Disabled', '0x0') and 'VapourSynth' in str(e) else x for x in e) for e in was]
        kept_data = sorted(os.path.relpath(os.path.join(b, f), data) for d in ('costs', 'policy', 'now-playing') for b, _, fs in os.walk(os.path.join(data, d)) for f in fs)
        tool, line = how == 'cut', 'What was measured on this PC stays' in r.stdout   # gone: without an updater the uninstall goes on, and says it; empty: it keeps the settings, so it asks for nothing
        expect('j', f"{how}: {dict(cut='what was measured goes, what the user wrote stays', gone='without the updater the figures stay, and it says so', empty='with the settings kept the figures stay too')[how]} ({kept_data}, said: {line})",
               kept_data == sorted(own if tool else own + ours) and line == (how == 'gone') and os.path.isdir(os.path.join(data, 'now-playing')) != tool)
        left = sorted(os.listdir(INS)); said = [l for l in r.stdout.splitlines() if l.startswith(('@@warn', '@@fail'))]
        expect('j', f'{how}{", the user has LAV" if own_lav else ""}: install, repair, uninstall exit 0 ({rcs}), one entry of ours in between ({len(mine)})', rcs == [0, 0, 0] and len(mine) == 1)
        expect('j', f'{how}: PotPlayer\'s list as before{"" if svp else ", SVP stays off and Setup says so"} {"" if end == was else end} {said}', end == was and svp != any('switched off in PotPlayer' in l for l in said))
        expect('j', f'{how}: VLC put back, only foreign items and logs left ({left})', left == ['components-state.keep', 'logs'] + ['pmml'] * (how != 'cut') + ['vlc.back'])
        if how == 'cut': expect('j', f"cut: the app's Start menu entry points at its root copy after install ({to}), the uninstall removes it, a foreign entry stays ({os.listdir(sm)})",
                                to.lower() == os.path.join(INS, APP).lower() and os.listdir(sm) == ['foreign.lnk'])
    finally: os.environ.update(kept); subprocess.run(['reg', 'delete', 'HKCU\\' + pot, '/f'], capture_output=True)
def ms_files():   # row i: the parts' folder lacks Microsoft's file; what lies at its place | the package | what must lie there after the script's vc-files ran
    global INS
    stub = lambda n: open(os.path.join(STUBS, n), 'rb').read(); real, need, other = stub('vcruntime999.dll'), stub('needs-vcruntime999.dll'), stub('filter-good.ax')[:700]
    def package(name, data=None, size=0):   # Microsoft's package with the one file; size: the entry claims that many bytes and holds fewer
        z = os.path.join(WORK, 'vc', name + '.zip'); os.makedirs(os.path.dirname(z), exist_ok=True)
        if data is not None:
            with zipfile.ZipFile(z, 'w') as f: f.writestr('x/vcruntime999.dll', data)
            b = bytearray(open(z, 'rb').read()); c = b.index(b'PK\x01\x02')
            if size: struct.pack_into('<H', b, 8, 8); struct.pack_into('<I', b, 22, size); struct.pack_into('<H', b, c + 10, 8); struct.pack_into('<I', b, c + 24, size); write(z, bytes(b))
        return {'version': 'stub', 'x64': {'url': 'file:///' + z.replace('\\', '/'), 'pin': f'{sha(open(z, "rb").read())} {os.path.getsize(z)}' if data is not None else '0' * 64, 'folder': 'x/', 'files': {'vcruntime999.dll': f'{sha(real)} {len(real)}'}}}
    none, good, short = package('none'), package('good', real), package('short', zlib.compress(real, 9)[2:-4][:len(real) // 8], len(real)); ms = 'vcruntime999.dll'
    for name, at, vc, want in (('half of it', {ms: real[:len(real) * 3 // 4]}, good, real), ('its first bytes', {ms: real[:100]}, good, real), ('a foreign file', {ms: other}, good, other), ('nothing', {}, good, real), ('another part has it, no download', {'../other/' + ms: real, '../other/a.txt': b'a'}, none, real),
                               ('nothing, the write fails', {}, short, None), ("a stopped run's part, no download", {ms + '.vcpart': real[:700]}, none, None)):
        INS = os.path.join(WORK, 'i-' + re.sub(r'\W', '', name)); INSES.append(INS); scripts(INS, vc); at = {'needs.dll': need, **at}; place = os.path.join(INS, 'runtime', 'part')
        for p, b in at.items(): write(os.path.normpath(os.path.join(place, p)), b)
        r = script('vc-files', '-Machine', ps1=os.path.join(INS, 'app', 'pushmpc-install.ps1')); said = [l for l in r.stdout.splitlines() if l.startswith('@@warn')]; f = os.path.join(place, ms)
        expect('i', f'{name}: exit {r.returncode}, {"the pinned file" if want == real else "left as it was" if want else "no file"}, no part left, {len(said)} warning {said}', r.returncode == 0 and has(f) == want and not os.path.exists(f + '.vcpart') and bool(said) == (want != real))
def lost_method():   # row m: the core of 1.1.0 has a shader file that breaks a part's method, that of 1.2.0 a whole one, that of 1.3.0 (the stub's) one that breaks a method of its own, which a maker's file here runs
    real, rt = os.environ.get('PM_E2E_CORE'), os.environ.get('PM_E2E_RUNTIME'); shader, part = 'shaders/VfgShotChange.dxil', 'core-nvidia-vfx'
    def core(ver, broken):
        f = {'unit.txt': f'core {ver}\n'.encode(), 'pushcore.dll': has(os.path.join(STUBS, 'pushcore.dll')), shader: b'DXBC'}
        if real: f.update({os.path.relpath(os.path.join(b, p), real).replace('\\', '/'): has(os.path.join(b, p)) for b, _, fs in os.walk(real) for p in fs if b == real and p.endswith('.dll') or b.endswith('shaders')})
        if broken: f[shader] = broken + f[shader][len(broken):]
        return f
    def lay(d, unit, ver, files):
        for p, b in {**files, 'manifest.txt': manifest(unit, ver, files)}.items(): write(os.path.join(d, p), b)
    def pack(ver, broken):
        d, files = os.path.join(WORK, f'feed-{ver}'), core(ver, broken); m, z = manifest('core', ver, files), os.path.join(d, f'core-{ver}.zip'); os.makedirs(d, exist_ok=True)
        with zipfile.ZipFile(z, 'w') as zf:
            for p, b in {**files, 'manifest.txt': m}.items(): zf.writestr(p, b)
        json.dump({'schema': 3, 'release': ver, 'channel': 'Stable', 'components': [{'name': 'core', 'version': ver, 'url': f'core-{ver}.zip', 'sha256': sha(has(z)), 'manifestSha256': sha(m)}]}, open(os.path.join(d, RJ), 'w'))
        return d
    lay(os.path.join(INS, 'core'), 'core', '1.0.0', core('1.0.0', b''))
    mine = {'unit.txt': f'{part} 1.0.0\n'.encode(), **({f'{part}.dll': has(os.path.join(real, 'modules', part, f'{part}.dll'))} if real else {})}; lay(os.path.join(INS, part), part, '1.0.0', mine)
    write(os.path.join(INS, NAMES['installRoot']['store'] + '.json'), json.dumps({'now': 1, 'oldest': 1, 'records': {'core': {'version': '1.0.0'}, 'nvidia-dlss': {'status': 'installed', 'by': 'auto', 'version': '1'}, part: {'status': 'installed', 'by': 'auto', 'version': '1.0.0',
        'files': [{'path': f'{part}/{p}', 'size': len(b), 'sha256': sha(b)} for p, b in mine.items()]}}}).encode())   # the core takes a module only as its record has it
    if rt: shutil.copytree(rt, os.path.join(INS, 'runtime', 'runtime', os.path.basename(rt)))
    else: os.makedirs(os.path.join(INS, 'runtime'), exist_ok=True)
    number(INS, '1.0.0'); now = lambda: open(os.path.join(INS, 'core', 'unit.txt')).read().split()[1]
    for ver, broken, want, lost in (('1.1.0', b'-X', '1.0.0', f'{part}/nvidia.vfg'), ('1.2.0', b'', '1.2.0', '')) + (() if real else (('1.3.0', b'D-', '1.2.0', 'core/nvidia.dlss'),)):
        d = pack(ver, broken); got = upd('--download', d), upd('--apply', d); msg = reg().get('Message', '')
        expect('m', f'core {ver} with a {"broken" if broken else "whole"} shader: exit {got}, now {now()}: {msg[-200:]}', now() == want and (not lost and 'could not' not in msg or f'{lost} no longer works' in msg))
    # what is loaded goes in when the last player has closed: --auto --put, tied to no process, the daily look not due or due. A part without a check and a step, so that this run can do without --no-register
    d = feed('1.4.0', ('auto-data',), None); down = upd('--download', d); entry(); pc = VAL['kUninstallKey']; pc0 = reg(key=pc); subprocess.run(['reg', 'delete', 'HKCU\\' + KEY, '/v', 'LastCheck', '/f'], capture_output=True)
    rc = subprocess.run([EXE, '--auto', '--put', '--install-dir', INS, '--feed', d, '--allow-unsigned', '--machine'], capture_output=True, timeout=300, creationflags=0x08000000).returncode; mine = reg(key=APPS)
    expect('m', f"put at a player's end: exit {down, rc}, {reg().get('Message')}; nothing was looked for; the entry among Windows' apps is the run's own: {mine}", rc == 0 and has(os.path.join(INS, 'auto-data', 'unit.txt')) == b'auto-data 1.4.0\n' and 'LastCheck' not in reg() and mine.get('DisplayVersion') == '1.4.0' and 'EstimatedSize' in mine and reg(key=pc) == pc0)
    log = has(os.path.join(INS, 'logs', 'updater.log')).decode('utf-8', 'replace'); print('m  trials: ' + ' | '.join(re.findall(r'core(?:-nvidia-vfx)?/\S+: \w+', log)))

def film():   # a player's stand-in: it holds the record of a film (platform/os/live_table.h)
    live = os.path.join(os.environ['PUSHMPC_DATA_DIR'], VAL['kLiveFolder']); os.makedirs(live, exist_ok=True)
    code = ('import ctypes, os, sys; k = ctypes.WinDLL("kernel32"); k.CreateFileW.restype = ctypes.c_void_p; '
            'h = ctypes.c_void_p(k.CreateFileW(sys.argv[1] + "\\\\%d-0" % os.getpid(), 0x40010000, 5, None, 1, 0x04000100, None)); n = ctypes.c_ulong(); '
            'k.WriteFile(h, b"film", 4, ctypes.byref(n), None); print(1, flush=True); sys.stdin.read()')
    p = subprocess.Popen([sys.executable, '-I', '-B', '-c', code, live], stdin=subprocess.PIPE, stdout=subprocess.PIPE, creationflags=0x08000000); p.stdout.readline(); return p
def close(p): p.stdin.close(); p.wait()

def free_card():   # row o
    import threading; pj, lp = (lambda: os.path.join(INS, PENDING)), (lambda: os.path.join(INS, 'logs', 'updater.log')); three = ('core', 'filter', 'plexnative'); WAIT = 'CardWaits'
    units = lambda: ' '.join(open(p).read().split()[1] if os.path.exists(p) else '-' for p in (os.path.join(INS, u, 'unit.txt') for u in three)); staged = lambda: ' '.join(p['name'] + ' ' + p['version'] for p in json.load(open(pj(), encoding='utf-8-sig'))) if os.path.exists(pj()) else ''
    wait = lambda: json.loads(reg().get(WAIT, '{}')); store = lambda: json.load(open(os.path.join(INS, NAMES['installRoot']['store'] + '.json'), encoding='utf-8-sig')) if os.path.exists(os.path.join(INS, NAMES['installRoot']['store'] + '.json')) else {}
    against = lambda: [*reg(r'\Failed'), *store().get('newest', {}).get('cut', {})]; number(INS, '1.0.0')
    def went(what, run, rc, is_, left, waits, says='', log=''):   # run: exit code; then the units, what is staged, what waits for the card, and that nothing is held against anybody
        at = os.path.getsize(lp()) if os.path.exists(lp()) else 0; t = time.monotonic(); got = run(); took = time.monotonic() - t; new = open(lp(), 'rb').read()[at:].decode('utf-8', 'replace'); w = wait(); msg = reg().get('Message', '')
        expect('o', f'{what}: exit {got} after {took:.0f} s, {units()}, staged "{staged()}", waits {w}, against {against()}: {msg}', got == rc and units() == is_ and staged() == left and w.get('what', '') == waits and not against() and says in msg and log in new); return new
    def task(*a): return lambda: upd('--apply', fd, '--from-task', *a)
    fd = feed('1.1.0', three, None); ready = ' until nothing else uses the graphics card. What you have goes on working until then.'; idle, logon = 'start at a logon and when the PC is idle', 'here it would start at a logon\r'
    load('card'); upd('--download', fd); went('busy: what needs no card goes in, the rest is used by nobody', task(), 5, '1.0.0 1.0.0 1.1.0', 'core 1.1.0 filter 1.1.0', 'update', ready, idle); first = wait()
    time.sleep(1.1); went('a restart, still busy', task(), 5, '1.0.0 1.0.0 1.1.0', 'core 1.1.0 filter 1.1.0', 'update', ready); expect('o', f'since the first time: {wait()}', wait().get('since') == first.get('since') and wait().get('last') > first.get('last') and not wait().get('asked'))
    fd = feed('1.2.0', three[:2], None); upd('--download', fd); went('a newer one comes while it waits', task(), 5, '1.0.0 1.0.0 1.1.0', 'core 1.2.0 filter 1.2.0', 'update', '1.2.0 waits to be tried' + ready); expect('o', f'and it is the same wait: {wait()}', wait().get('since') == first.get('since'))
    load('free'); os.environ['PM_E2E_TAKES'] = 'core 1.0.0|' + LOAD; went('free, and taken before anything moved', task(), 5, '1.0.0 1.0.0 1.1.0', 'core 1.2.0 filter 1.2.0', 'update', ready, 'the self-test core stood aside')
    load('free'); os.environ['PM_E2E_TAKES'] = 'core 1.2.0|' + LOAD; new = went('free, and a game starts in the middle of the test', task(), 5, '1.0.0 1.0.0 1.1.0', 'core 1.2.0 filter 1.2.0', 'update', ready, 'the self-test core stood aside'); expect('o', 'the new files had been in, and went back', 'rolled back core' in new)
    # slow on this PC: the second evening gives it more time, and that stands aside like the first
    sign = os.path.join(WORK, 'sign.txt'); os.environ['PM_E2E_TAKES'] = 'core 1.2.0|' + sign; load('free'); got = upd('--apply', fd, '--from-task', '--test-check', 'core=3000,60000'); cuts = lambda: {k: c['evenings'] for k, c in store()['newest'].get('cut', {}).items()}; expect('o', f'its clock ends it: exit {got}, {cuts()}', got == 2 and cuts() == {'core': 1})
    r = store(); [c.update({'from': c['from'] - 26 * 3600, 'last': c['last'] - 26 * 3600, 'day': '2000-01-01'}) for c in r['newest']['cut'].values()]; json.dump(r, open(os.path.join(INS, NAMES['installRoot']['store'] + '.json'), 'w'))
    os.environ['PM_E2E_TAKES'] = 'core 1.2.0|' + LOAD; t = time.monotonic(); got = upd('--apply', fd, '--from-task', '--test-check', 'core=3000,60000'); t = time.monotonic() - t; expect('o', f'the longer try, and a game starts: exit {got} after {t:.0f} s, {units()}, {cuts()}', got == 5 and t < 50 and units() == '1.0.0 1.0.0 1.1.0' and cuts() == {'core': 1} and not reg(r'\Failed')); os.remove(sign)
    r = store(); r['newest'].pop('cut'); json.dump(r, open(os.path.join(INS, NAMES['installRoot']['store'] + '.json'), 'w'))
    os.environ['PM_E2E_TAKES'] = 'core 1.2.0|' + sign; load('free'); played = []
    def plays():
        end = time.monotonic() + 120
        while not os.path.exists(sign) and time.monotonic() < end: time.sleep(.05)
        played.append(film())
    t = threading.Thread(target=plays); t.start(); new = went('a film starts in the middle of the test', task(), 5, '1.0.0 1.0.0 1.1.0', 'core 1.2.0 filter 1.2.0', 'update', ready, 'a film plays'); t.join(); went('and goes on', task(), 5, '1.0.0 1.0.0 1.1.0', 'core 1.2.0 filter 1.2.0', 'update', ready); close(played[0]); del os.environ['PM_E2E_TAKES']
    new = went('the card is free: in, and nothing waits', task(), 0, '1.2.0 1.2.0 1.1.0', '', '', 'Updated to', 'nothing waits for the graphics card any more'); expect('o', 'the task starts at a logon alone again', logon in new)
    load('card'); new = went('a logon with nothing waiting', task(), 0, '1.2.0 1.2.0 1.1.0', '', ''); expect('o', 'the card is not looked at', 'graphics card' not in new and ASKED not in new)
    fd = feed('1.3.0', three[:2], None); upd('--download', fd); went('a card that is never free', task(), 5, '1.2.0 1.2.0 1.1.0', 'core 1.3.0 filter 1.3.0', 'update', ready); w = wait(); w['since'] -= 30 * 86400; subprocess.run(['reg', 'add', 'HKCU\\' + KEY, '/v', WAIT, '/d', json.dumps(w), '/f'], capture_output=True)
    went('a month later it still does not begin by itself', task(), 5, '1.2.0 1.2.0 1.1.0', 'core 1.3.0 filter 1.3.0', 'update', ready); went('"Try them now": beside the others', lambda: upd('--apply', fd, '--beside'), 0, '1.3.0 1.3.0 1.1.0', '', '', 'Updated to')
    off = lambda v: subprocess.run(['reg', 'add', 'HKCU\\' + KEY, '/v', 'Enabled', '/t', 'REG_DWORD', '/d', str(v), '/f'], capture_output=True); off(0); fd = feed('1.4.0', three[:2], None); upd('--download', fd)
    went("automatic updates off, Setup's Update button", lambda: upd('--apply', fd, '--machine'), 5, '1.3.0 1.3.0 1.1.0', 'core 1.4.0 filter 1.4.0', 'update', ready, idle); load('free'); new = went('the person asked, so it follows', task(), 0, '1.4.0 1.4.0 1.1.0', '', '', 'Updated to'); expect('o', 'then the task goes', 'here it would go' in new); off(1)
    setup = lambda ver: lambda: (setup.__dict__.update(r=script(*SETUP, ps1=os.path.join(fd, 'app', 'pushmpc-install.ps1'))), setup.r.returncode)[1]; later = lambda: re.findall(r'@@plan\|later=(.*)', setup.r.stdout.replace('\r', ''))
    shutil.rmtree(os.path.join(INS, 'plexnative')); j = store(); j['records'].pop('plexnative', None); json.dump(j, open(os.path.join(INS, NAMES['installRoot']['store'] + '.json'), 'w'))   # Setup would undo Plex's own part
    load('card'); fd = stage('2.0.0', None)
    w = os.path.join(INS, 'staging', 'core-w'); put(w, 'core', '2.0.9'); json.dump([{'name': 'core', 'version': '2.0.9', 'staging': w, 'release': '2.0.9'}], open(pj(), 'w'))   # a newer one waits already: it gives way, and that is said once
    at = setup('2.0.0')(); drop = re.findall(r'@@warn\|(.*)', setup.r.stdout.replace('\r', '')); expect('o', f'an update that waited gives way to Setup: {drop}', drop == ['A downloaded update that waited for the graphics card was dropped; Setup installs its own.'] and not os.path.exists(w))
    expect('o', f'Setup over a version that works: exit {at}, {units()}, staged "{staged()}", it says {later()}, waits {wait()}', at == 0 and units() == '1.4.0 1.4.0 -' and 'core 2.0.0' in staged() and 'filter 2.0.0' in staged() and len(later()) == 1 and ready in later()[0] and wait().get('asked') is True and not against())
    load('free'); went('then it is free', task(), 0, '2.0.0 2.0.0 -', '', '', 'Updated to')
    load('card'); dll = os.path.join(INS, 'core', 'pushcore.dll'); write(dll, b'broken'); at = setup('2.0.0')(); expect('o', f'a repair of this version while the card is busy: exit {at}, {units()}, whole again: {has(dll) != b"broken"}, it says {later()}, waits {wait()}', at == 0 and has(dll) != b'broken' and staged() == '' and later() == [VAL['kSayCardLater']] and wait().get('what') == 'methods')
    r = script('rollback', '-Component', 'core'); expect('o', f'a rollback while the card is busy: exit {r.returncode}, {units()}: "{r.stdout.strip()[-110:]}"', r.returncode not in (0, 2) and units() == '2.0.0 2.0.0 -' and staged() == '' and 'another program uses the graphics card' in r.stdout + r.stderr and wait().get('what') == 'methods' and 'waits to be tried' not in reg().get('Message', ''))
    load('free'); new = went('its test follows', task(), 0, '2.0.0 2.0.0 -', '', '', 'passed its checks'); expect('o', 'and is not promised any more', VAL['kSayCardLater'] not in reg().get('Message', '') and not store()['newest'].get('untested'))
    # a release whose core comes with a newer file of a maker's part: the old core goes on with the old file, and both change in one exchange
    import copy; global SHIPPED; was = SHIPPED; SHIPPED = copy.deepcopy(was); key = next(k for k in SHIPPED if k.split('@')[0] == 'runtime'); f = next(x for x in drawn_files(SHIPPED[key]) if not x['rel'].endswith('.dll')); new2 = drawn(f) + b' newer'; f.update(sha256=sha(new2), size=len(new2)); SHIPPED[key]['version'] = '99.1'
    near2 = os.path.join(WORK, 'near2'); shutil.copytree(os.path.join(STUBS, 'near'), near2); write(os.path.join(near2, *near(f).split('/')), new2); at = os.path.join(INS, *f['rel'].split('/')); old = has(at); fd = stage('2.1.0', None); SHIPPED = was
    with2 = lambda: script(*[near2 if a == os.path.join(STUBS, 'near') else a for a in SETUP], ps1=os.path.join(fd, 'app', 'pushmpc-install.ps1')); both = lambda: (units(), 'new' if has(at) == new2 else 'old' if has(at) == old else 'other')
    load('card'); r = with2(); expect('o', f"Setup with a newer file of FFmpeg's while the card is busy: exit {r.returncode}, {both()}, staged {staged()}", r.returncode == 0 and both() == ('2.0.0 2.0.0 -', 'old') and 'runtime 99.1' in staged() and 'core 2.1.0' in staged())
    load('free'); os.environ['PM_E2E_TAKES'] = 'core 2.1.0|' + LOAD; got = task()(); expect('o', f'taken in the middle: exit {got}, {both()}, staged {staged()}', got == 5 and both() == ('2.0.0 2.0.0 -', 'old') and 'runtime 99.1' in staged()); del os.environ['PM_E2E_TAKES']
    load('free'); got = task()(); rec = store()['records']['runtime']; expect('o', f"free: exit {got}, {both()}, the record says {rec.get('version')}, left in staging {[x for x in os.listdir(os.path.join(INS, 'staging')) if x.startswith(('runtime', 'part'))]}", got == 0 and both() == ('2.1.0 2.1.0 -', 'new') and rec.get('version') == '99.1' and staged() == '' and not [x for x in os.listdir(os.path.join(INS, 'staging')) if x.startswith(('runtime', 'part'))])
    fd = stage('2.0.0', None)
    globals()['INS'] = os.path.join(WORK, 'fresh'); INSES.append(INS); os.makedirs(os.path.join(INS, 'logs')); subprocess.run(['reg', 'delete', 'HKCU\\' + ROOT, '/f'], capture_output=True)
    load('card'); at = setup('2.0.0')(); expect('o', f'a first install while the card is busy: exit {at}, {units()}, it says {later()}, waits {wait()}', at == 0 and units() == '2.0.0 2.0.0 -' and later() == [VAL['kSayCardLater']] and wait().get('what') == 'methods' and staged() == '')
    r = script('uninstall', *(a for a in SETUP if a not in ('install', '-NoVlc')), '-KeepSettings', ps1=os.path.join(fd, 'app', 'pushmpc-install.ps1')); expect('o', f'an uninstall ends the wait, also where the settings stay: exit {r.returncode}, {reg().get(WAIT)}', r.returncode == 0 and WAIT not in reg())

def after_close():   # row m, on its install: the stand-in of a player holds the record of a film (platform/os/live_table.h), the updater it started runs beside it
    lp = os.path.join(INS, 'logs', 'updater.log')
    subprocess.run(['reg', 'add', 'HKCU\\' + KEY, '/v', 'LastCheck', '/d', time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()), '/f'], capture_output=True)
    trials = lambda: [p for p in glob.glob(os.path.join(os.environ['PUSHMPC_DATA_DIR'], '**', 'trials.json'), recursive=True)]
    LATER = 'they are asked once the player has closed'   # the updater's log: there are unasked methods, and it waits for the player's end
    def asking():   # how long the updater's own question took here, by its log: from the line before it to the line that ends it (seconds, and one more: the log's times are whole ones)
        l = re.findall(r'^\S+ (\d+):(\d+):(\d+) \[\d+\] (.*)$', open(lp, 'rb').read().decode('utf-8', 'replace').replace('\r', ''), re.M); at = [i for i, x in enumerate(l) if ASKED in x[3]]
        when = lambda x: int(x[0]) * 3600 + int(x[1]) * 60 + int(x[2]); first = lambda i: next(k for k in range(i, -1, -1) if not k or not l[k][3].startswith('  methods') and ASKED not in l[k][3])
        return max((when(l[i]) - when(l[first(i)])) % 86400 for i in at) + 1
    def run(other):   # while the player lives one of two things comes: the updater ends, or it says that it waits for the player ('ended', 'waits'; neither = 'silent'); what the log says until then and after the player closed
        at, p = os.path.getsize(lp), film(); u = subprocess.Popen([EXE, '--auto', '--install-dir', INS, '--allow-unsigned', '--no-register', '--parent-pid', str(p.pid)], creationflags=0x08000000)
        said = lambda: open(lp, 'rb').read()[at:].decode('utf-8', 'replace'); limit = time.monotonic() + 200
        while u.poll() is None and LATER not in said() and time.monotonic() < limit: time.sleep(.2)
        end = time.monotonic() + 2 * asking()   # an updater that says it waits and asks all the same would have asked by then
        while u.poll() is None and ASKED not in said() and time.monotonic() < end: time.sleep(.2)
        early = 'waits' if LATER in said() else 'ended' if u.poll() is not None else 'silent'
        beside, q = said(), film() if other else None; close(p)
        try: u.wait(200)
        finally: u.poll() is None and u.kill(); q and close(q)
        return early, beside.count(ASKED), said()[len(beside):]
    anew = lambda: [os.remove(p) for p in trials()]   # as after a new driver
    trials_said = lambda: [n for p in trials() for n in json.load(open(p, encoding='utf-8')).get('tried', {}).values() if n]   # tries that count
    anew()
    down = upd('--download', feed('1.5.0', ('auto-data',), None)); early, beside, after = run(False)
    expect('m', f'an update put in beside a player: download {down}, beside it the updater {early}, asked {beside} times beside it, {after.count(ASKED)} after', has(os.path.join(INS, 'auto-data', 'unit.txt')) == b'auto-data 1.5.0\n' and early == 'waits' and beside == 0 and after.count(ASKED) == 1)
    anew(); early, beside, after = run(True); expect('m', f'a player closes while another film plays: the updater {early}, asked {beside} times beside it, then: {after.strip()[-160:]}', early == 'waits' and beside == 0 and 'a video is open' in after)
    early, beside, after = run(False); expect('m', f'a player closes: the updater {early}, asked {beside} times beside it, {after.count(ASKED)} after: {after.strip()[-200:]}', early == 'waits' and beside == 0 and after.count(ASKED) == 1 and 'every method here has been asked' in after)
    anew(); load('card'); early, beside, after = run(False); w = json.loads(reg().get('CardWaits', '{}')); expect('m', f'a player closes while another program uses the card: the updater {early}, {after.strip()[-120:]}, waits {w}', 'another program uses the graphics card' in after and w.get('what') == 'methods' and not trials_said())
    fd = feed('1.6.0', (), None); load('free'); at = os.path.getsize(lp); rc = upd('--apply', fd, '--from-task'); after = open(lp, 'rb').read()[at:].decode('utf-8', 'replace'); expect('m', f'free, at a logon: exit {rc}, asked {after.count(ASKED)} times, waits {reg().get("CardWaits")}', after.count(ASKED) == 1 and 'every method here has been asked' in after and 'CardWaits' not in reg())
    anew(); load('card'); run(False); load('free'); k = ctypes.WinDLL('kernel32'); k.CreateMutexW.restype = ctypes.c_void_p; k.CreateMutexW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_wchar_p]; held = ctypes.c_void_p(k.CreateMutexW(None, 1, scoped(VAL['kTrialsMutexWin'])))
    at = os.path.getsize(lp); upd('--apply', fd, '--from-task'); said = open(lp, 'rb').read()[at:].decode('utf-8', 'replace'); w = json.loads(reg().get('CardWaits', '{}')); expect('m', f'free, but this PC is being measured: the methods were not asked, so they wait on: {w}', 'being measured already' in said and w.get('what') == 'methods')
    k.ReleaseMutex(held); k.CloseHandle(held); upd('--apply', fd, '--from-task'); expect('m', f'then they are asked: waits {reg().get("CardWaits")}', 'CardWaits' not in reg())
    early, beside, after = run(False); expect('m', f'the next player, nothing unasked: the updater {early}, asked {beside + after.count(ASKED)} times', early == 'ended' and beside + after.count(ASKED) == 0)

def no_release():   # row n: GitHub's place is taken by this computer; a list without a release, one whose release has no files, an address that is not there
    import http.server, threading
    class Web(http.server.BaseHTTPRequestHandler):
        def do_GET(self): b = {'/none': b'[]', '/bare': b'[{"tag_name": "v1", "assets": []}]'}.get(self.path); self.send_response(200 if b else 404); self.send_header('Content-Length', str(len(b or b''))); self.end_headers(); self.wfile.write(b or b'')
        def log_message(self, *a): pass
    web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web); threading.Thread(target=web.serve_forever, daemon=True).start(); at = f'http://127.0.0.1:{web.server_port}'
    for what, a, rc, status in (('no release yet', ('--channel', 'Beta', '--releases-api', at + '/none'), 0, 'UpToDate'), ('a release without files', ('--channel', 'Beta', '--releases-api', at + '/bare'), 1, 'Error'), ('an address that is not there', ('--feed', at + '/release.json', '--releases-api', at + '/none'), 1, 'Error')):
        got = subprocess.run([EXE, '--check', '--install-dir', INS, '--allow-unsigned', '--no-register', *a], capture_output=True, timeout=300, creationflags=0x08000000).returncode; r = reg()
        expect('n', f'{what}: exit {got}, {r.get("Status")}: {r.get("Message")}', got == rc and r.get('Status') == status and ('There is no release' in r.get('Message', '')) == (rc == 0))
    log = has(os.path.join(INS, 'logs', 'updater.log')).decode('utf-8', 'replace'); expect('n', 'the quiet run wrote no error', not re.search(r'status Error|HTTP 404', log.split('exit 0')[0])); web.shutdown()

def clock():   # row h: slow = the stub filter takes 5 s, the first evening gives it 3 and the next its real, longer time; hangs = it never ends, and gets a second each time
    pj, store = os.path.join(INS, PENDING), os.path.join(INS, NAMES['installRoot']['store'] + '.json'); units = lambda: ' '.join(open(p).read().split()[1] for p in (os.path.join(INS, u, 'unit.txt') for u in ('core', 'filter', 'plexnative')) if os.path.exists(p))
    records = lambda: json.load(open(store, encoding='utf-8-sig')) if os.path.exists(store) else {}
    waits = lambda: sorted(p['name'] for p in json.load(open(pj, encoding='utf-8-sig'))) if os.path.exists(pj) else []
    counts = lambda: {k: (c['version'], c['evenings']) for k, c in records().get('newest', {}).get('cut', {}).items()}
    def evening():   # it goes by
        r = records(); [c.update({'from': c['from'] - 26 * 3600, 'last': c['last'] - 26 * 3600, 'day': '2000-01-01'}) for c in r['newest']['cut'].values()]; json.dump(r, open(store, 'w'))
    state = lambda: (units(), waits(), counts(), sorted(reg(r'\Failed')), reg().get('Status'), reg().get('Message', ''))
    def row(what, got, rc, want, says):
        have = state(); expect('h', f'{what}: exit {got}, {have}', got == rc and have[:5] == want and all(s in have[5] for s in says))
    yet = 'could not be installed yet (its self-test did not end in time); it is tried again later.'; two = ['core', 'filter']
    def ask(ver, how, sleep, held=False, by=('--apply',)):   # one press of Setup's Update button: loaded again, then put in. held: a program opens the new filter while it is tried
        os.environ['PM_E2E_SLOW_MS'] = str(sleep); expect('h', 'loaded', upd('--download', fd, '--force') == 0); p = None
        if held:
            hold = os.path.join(WORK, 'hold.py'); write(hold, b"""import sys, time
unit, file, ver = sys.argv[1:]
while True:
    try:
        if open(unit).read().split()[1] == ver: f = open(file, 'rb'); break   # opened like this it cannot be moved
    except OSError: pass
    time.sleep(0.02)
sys.stdin.read()
""")
            p = subprocess.Popen([sys.executable, '-I', '-B', hold, os.path.join(INS, 'filter', 'unit.txt'), os.path.join(INS, 'filter', 'PushMpcFilter.ax'), ver], stdin=subprocess.PIPE, creationflags=0x08000000)
        got = upd(by[0], fd, '--test-check', how, *by[1:]); p and (p.stdin.close(), p.wait()); return got
    all3 = ('core', 'filter', 'plexnative'); one = lambda ver, n: {'core': (ver, n), 'filter': (ver, n)}
    fd = feed('1.1.0', all3, None)
    row('slow, the first evening', ask('1.1.0', 'filter=3000', 5000), 2, ('1.0.0 1.0.0 1.1.0', two, one('1.1.0', 1), [], 'Downloaded'), [yet])
    row('once more that evening', ask('1.1.0', 'filter=3000', 5000), 2, ('1.0.0 1.0.0 1.1.0', two, one('1.1.0', 1), [], 'Downloaded'), [yet]); evening()
    row('the next evening, loaded again before', ask('1.1.0', 'filter=3000', 5000, by=('--apply', '--machine')), 0, ('1.1.0 1.1.0 1.1.0', [], {}, [], 'UpToDate'), ['Updated to'])
    expect('h', 'who waits reads each time that it may take longer: ' + repr(longer := [l.split('|')[-1] for l in upd.out.splitlines() if 'may take up to' in l]), longer == [f'This check did not end in its usual time before, so checking {what} may take up to {n} minutes now.' for what, n in (('the installed version', 4), ('the update', 4), ('the update', 2))])   # the core that is there and the new one, a minute each as a rule; then the filter
    fd = feed('1.2.0', all3, None); never = 600000
    row('it hangs, the first evening', ask('1.2.0', 'filter=1000,1000', never), 2, ('1.1.0 1.1.0 1.2.0', two, one('1.2.0', 1), [], 'Downloaded'), [yet]); evening()
    row('it hangs, the next evening', ask('1.2.0', 'filter=1000,1000', never), 1, ('1.1.0 1.1.0 1.2.0', [], one('1.2.0', 2), two, 'Error'), ['its self-test did not end in time, on 2 days'])
    fd = feed('1.3.0', all3, None); held = ask('1.3.0', 'filter=3000,3000', never, True); have = state()
    expect('h', f'held when it had to go back, the first evening: exit {held}, {have}', held == 2 and have[2] == one('1.3.0', 1) and set(two) <= set(have[1]) and have[4] == 'Downloaded')
    got = upd('--apply', fd, '--test-check', 'filter=1000'); have = state(); expect('h', f'free again that evening: the exchange ends, one more try is no other evening: exit {got}, {have}', got == 2 and have[0] == '1.1.0 1.1.0 1.3.0' and have[1] == two and have[2] == one('1.3.0', 1)); evening()
    held = ask('1.3.0', 'filter=3000,3000', never, True); have = state(); expect('h', f'and the next one: held against it, and nothing waits: exit {held}, {have}', held == 2 and have[2] == one('1.3.0', 2) and have[1] == [] and have[3] == two)
    got = upd('--apply', fd); expect('h', f'the next run ends the exchange: exit {got}, units {units()}', units() == '1.1.0 1.1.0 1.3.0' and not os.path.exists(os.path.join(INS, next(n for n in NAMES['installRoot']['files'] if n.startswith('moving') and n.endswith('.json')))))
    fd = feed('1.4.0', ('core',), None); os.environ['PM_E2E_SLOW_MS'] = '0'
    row("the installed core's check is cut as well, the first evening", ask('1.4.0', 'core=0,0', 0), 2, ('1.1.0 1.1.0 1.3.0', ['core'], {'filter': ('1.3.0', 2), 'core': ('1.4.0', 1)}, two, 'Downloaded'), [yet]); evening()
    row('the next evening it goes in, and it is said (the filter then passed on it)', ask('1.4.0', 'core=0,0', 0, by=('--auto', '--force')), 0, ('1.4.0 1.1.0 1.3.0', [], {'filter': ('1.3.0', 2)}, [], 'UpToDate'),
        ['is up to date.', 'The core 1.4.0 went in without a passed self-test: it did not end in time, and neither did that of the version before.'])
    del os.environ['PM_E2E_SLOW_MS']
    # Setup, while a newer filter waits whose test does not end: it gives way after its real 30 s, Setup goes on, and the evening is kept
    shutil.rmtree(os.path.join(INS, 'plexnative')); j = records(); j['records'].pop('plexnative', None); json.dump(j, open(store, 'w'))   # Setup would undo Plex's own part
    fd, w = stage('2.0.1', None), os.path.join(INS, 'staging', 'filter-w'); put(w, 'filter', '2.0.2', 'slow'); json.dump([{'name': 'filter', 'version': '2.0.2', 'staging': w, 'release': '2.0.2'}], open(pj, 'w'))
    r = script(*SETUP, ps1=os.path.join(fd, 'app', 'pushmpc-install.ps1')); have = state()
    expect('h', f'Setup finds an update waiting whose test does not end: exit {r.returncode}, {have}: "{r.stdout.strip()[-200:]}"', r.returncode == 0 and have[0].startswith('2.0.1 2.0.1') and have[1] == [] and have[2].get('filter') == ('2.0.2', 1)
           and 'its self-test did not end in time' in r.stdout and 'was dropped; Setup installs its own' in r.stdout and 'is in use' not in r.stdout)

def own_mpv():   # row k: the updater takes PushMPC's own mpv from 1.0.0 to 1.1.0; mpv reads its settings beside mpv.exe (mpv.conf) and in portable_config
    d = os.path.join(INS, 'mpv-native'); user = {'mpv.conf': b'volume=40\n', 'portable_config/mpv.conf': b'profile=mine\n', 'portable_config/scripts/mine.lua': b'-- mine\n', 'portable_config/watch_later/A1': b'start=12\n', 'my notes.txt': b'x'}
    put(d, 'mpv-build', '1.0.0'); number(INS, '1.0.0'); fd = feed('1.1.0', ('mpv-build',), None)
    for p, b in user.items(): write(os.path.join(d, p), b)
    asked = lambda: has(os.path.join(INS, 'logs', 'updater.log')).decode('utf-8', 'replace').count(ASKED)
    rc = upd('--apply', fd, '--from-task'); expect('k', f'the logon task with nothing pending: exit {rc}, the methods asked {asked()} times, want 0', rc == 0 and asked() == 0)
    got = upd('--download', fd), upd('--apply', fd, '--from-task'); expect('k', f'the logon task that puts an update in: the methods asked {asked()} times, want 1', asked() == 1); ver = open(os.path.join(d, 'unit.txt')).read().split()[1]; lost = [p for p, b in user.items() if has(os.path.join(d, p)) != b]
    expect('k', f"PushMPC's own mpv: exit {got}, now {ver}, the user's files as they were (changed or gone: {lost}): {reg().get('Message')}", got == (0, 0) and ver == '1.1.0' and not lost)
def two_at_once():   # row l
    import threading; units_of = lambda: open(os.path.join(INS, 'core', 'unit.txt')).read().split()[1]
    pj = os.path.join(INS, PENDING); write(pj, b'[]'); fd = feed('1.1.0', ('core',), None); f = open(pj, 'rb'); seen = []   # Python's open lets others read and write, not rename over it
    def lets():   # the new text lies beside the file: a moment later the reader is done
        end = time.monotonic() + 120
        while not seen and time.monotonic() < end: os.path.exists(pj + '.tmp') and seen.append(1); time.sleep(.01)
        time.sleep(.3); f.close()
    t = threading.Thread(target=lets); t.start(); got = upd('--download', fd); t.join(); names = [p['name'] for p in json.loads(has(pj))]
    expect('l', f'pending.json is read while a download writes it (seen: {bool(seen)}): exit {got}, it names {names}', got == 0 and names == ['core'] and seen and not os.path.exists(pj + '.tmp'))
    k = ctypes.WinDLL('kernel32'); k.CreateMutexW.restype = ctypes.c_void_p; k.CreateMutexW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_wchar_p]   # this process stands in for the updater that is at work: its lock (updater.cpp)
    lock = ctypes.c_void_p(k.CreateMutexW(None, 1, VAL['kUpdaterMutexPrefixWin'] + sha(INS.lower().encode())[:16])); was, st, says = has(pj), reg(), 'another update is still running'
    put(os.path.join(INS, 'previous', 'core'), 'core', '0.9.0'); staged = lambda: sorted(os.listdir(os.path.join(INS, 'staging'))); had, ran, lists = staged(), {}, set()   # beside it: the script gives the updater its whole two minutes
    ts = [threading.Thread(target=lambda a=a: ran.update({a[0]: script(*a)})) for a in (('apply-pending',), ('rollback', '-Component', 'core'))]; [t.start() for t in ts]
    while any(t.is_alive() for t in ts): lists.add(has(pj)); time.sleep(.2)
    r = ran['rollback']; expect('l', f'a rollback beside another updater: exit {r.returncode}, "{r.stdout.strip()[-90:]}"; what waits was untouched all the time: {lists == {was}}, left in staging: {[x for x in staged() if x not in had]}', r.returncode not in (0, 2) and 'still running' in r.stdout + r.stderr and lists == {was} and staged() == had)
    r = ran['apply-pending']; out = (r.stdout + r.stderr).replace('\r', '')
    expect('l', f'the script beside another updater: exit {r.returncode}: "{out.strip()[-200:]}"', r.returncode not in (0, 2) and says.lower() in out.lower() and 'dropped' not in out and has(pj) == was)
    for verb, a, rc, words in (('--apply', ('--machine',), 4, '@@status|Busy|'), ('--download', ('--machine', '--force'), 4, '@@status|Busy|'), ('--apply', (), 4, ''), ('--auto', ('--force',), 0, None)):
        got = upd(verb, fd, '--within', '1', *a); said = upd.out.strip()
        expect('l', f'{verb} {" ".join(a)} beside another updater: exit {got}, it says "{said}"', got == rc and (said == '' if words is None else said.startswith(words) and says in said))
    expect('l', f'the other one\'s status and what waits are as they were: {reg().get("Status")}', reg() == st and has(pj) == was and units_of() == '1.0.0')
    k.ReleaseMutex(lock); k.CloseHandle(lock); number(INS, '1.0.0'); had = staged(); parts = lambda: has(os.path.join(INS, 'logs', 'updater.log')).count(b"the parts' newer versions"); n = parts(); r = script('rollback', '-Component', 'core')
    expect('l', f'a rollback while an update waits: exit {r.returncode}: "{r.stdout.strip()[-90:]}", the parts gone through {parts() - n} times, want 0', r.returncode not in (0, 2) and 'waiting to be installed' in r.stdout + r.stderr and has(pj) == was and staged() == had and parts() == n)
    n = parts(); got = upd('--apply', fd); expect('l', f'the other one has ended: exit {got}, core {units_of()}, the parts gone through {parts() - n} times', got == 0 and units_of() == '1.1.0' and parts() == n + 1)
    ver = open(os.path.join(INS, 'previous', 'core', 'unit.txt')).read().split()[1]; to = os.path.join(INS, 'staging', f'core-{ver}', 'x'); write(to, b''); had = staged()
    with open(to, 'rb'): r = script('rollback', '-Component', 'core')   # another program has a file open where the staged part goes
    expect('l', f'a rollback that cannot lay its files down: exit {r.returncode}, "{(r.stdout + r.stderr).strip()[-120:]}", core {units_of()}, left in staging: {[x for x in staged() if x not in had]}', r.returncode not in (0, 2) and 'Cannot stage' in r.stdout + r.stderr and units_of() == '1.1.0' and staged() == had)
    list_, log = os.path.join(INS, 'lists', 'pins.json'), os.path.join(INS, 'logs', 'updater.log'); number(INS, '1.1.0'); st = reg().get('Message')
    def start(text):   # a player's start, on an install whose updater may write its status (no --no-register); how often the parts were gone through until now, and how often one was named
        write(list_, text); subprocess.run([EXE, '--auto', '--install-dir', INS, '--allow-unsigned', '--feed', fd], capture_output=True, timeout=300, creationflags=0x08000000)
        l = has(log).decode('utf-8', 'replace'); return len(re.findall(r'the parts of \S+ -> 0', l)), l.count('no pinned files for directml:')
    got = start(b'{"another": {"files": []}}'), start(b'{"another": {"files": []}}'), start(b'{"another one": {"files": []}}'); expect('l', f'an old list, the same at the next start, then another one: {got}; the status: {reg().get("Message")}', got == ((1, 1), (1, 1), (2, 2)) and reg().get('Message') == st)
    def ends(on, text):   # a player's start finds an exchange that broke off before its last step (platform/core/player_core.h starts the updater to end it), beside a list nobody has gone through
        subprocess.run(['reg', 'add', 'HKCU\\' + KEY, '/v', 'Enabled', '/t', 'REG_DWORD', '/d', str(on), '/f'], capture_output=True); write(list_, text); mj = os.path.join(INS, next(n for n in NAMES['installRoot']['files'] if n.startswith('moving') and n.endswith('.json')))
        write(mj, json.dumps({'legs': [{'id': 'core', 'version': '1.1.0', 'base': 'core', 'slot': 'previous/core', 'way': 'keep'}]}).encode()); at = len(has(log)); p = subprocess.Popen([sys.executable, '-I', '-B', '-c', 'input()'], stdin=subprocess.PIPE, creationflags=0x08000000)
        rc = subprocess.run([EXE, '--apply', '--install-dir', INS, '--allow-unsigned', '--feed', fd, '--parent-pid', str(p.pid)], capture_output=True, timeout=300, creationflags=0x08000000).returncode; p.stdin.close(); p.wait()
        l = has(log)[at:].decode('utf-8', 'replace'); return rc, os.path.exists(mj), "the parts' newer versions" in l, bool(re.search(r'the parts of \S+ -> ', l))
    off, on = ends(0, b'{"a third": {"files": []}}'), ends(1, b'{"a fourth": {"files": []}}')
    expect('l', f'an exchange that broke off, ended at a player\'s start (exit, still open, the parts looked at, the list gone through): updates off {off}, on {on}', off == (0, False, False, False) and on == (0, False, True, True))
def helper_held():   # row k: VLC, Kodi and mpv have the helper of a player's end loaded out of the filter's part (platform/os/exit_first.h): an update of that part waits, names the player and goes in once it has closed
    home = os.path.join(WORK, 'player'); os.makedirs(home); at = os.path.join(INS, 'filter'); shutil.copy(sys.executable if sys.prefix == sys.base_prefix else os.path.join(sys.base_prefix, 'python.exe'), os.path.join(home, 'vlc.exe'))
    for f in glob.glob(os.path.join(sys.base_prefix, 'python3*.dll')) + glob.glob(os.path.join(sys.base_prefix, 'vcruntime*.dll')): shutil.copy(f, home)
    fd = feed('1.2.0', ('filter',), None); there = lambda: (open(os.path.join(at, 'unit.txt')).read().split()[1], has(os.path.join(at, 'PushMpcExit.dll'))[-5:].decode())
    h = subprocess.Popen([os.path.join(home, 'vlc.exe'), '-B', '-c', f'import ctypes,sys; ctypes.WinDLL({os.path.join(at, "PushMpcExit.dll")!r}); print(1, flush=True); sys.stdin.read()'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env={**os.environ, 'PYTHONHOME': sys.base_prefix}, creationflags=0x08000000)
    loaded = h.stdout.readline().strip() == b'1'; got = upd('--download', fd), upd('--apply', fd); r = reg(); says = r.get('Message', '')
    expect('k', f"the filter's part while VLC has a file of it loaded ({loaded}): exit {got}, {r.get('Status')}, {there()}: {says}", loaded and got == (0, 2) and r.get('Status') == 'Downloaded' and 'in use by vlc' in says and there() == ('1.0.0', '1.0.0'))
    h.stdin.close(); h.wait(); got = upd('--apply', fd); expect('k', f"VLC has closed: exit {got}, {there()}: {reg().get('Message')}", got == 0 and there() == ('1.2.0', '1.2.0'))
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
    draw_pins(); os.makedirs(os.path.join(WORK, 'scripts')); scripts(os.path.join(WORK, 'scripts'))
    load('free')
    for u in ('core', 'filter', 'plexnative'): put(os.path.join(INS, u), u, '1.0.0')
    shutil.copy(EXE, INS); scripts(INS)   # an install has the updater at its root and the script in its app part
    for case, ver, units, bad, mode, rc, after, status, failed, logs, newer, says in (c + ({}, [])[len(c) - 10:] for c in CASES if ROWS in ('a-d', 'e-g') and ROWS[0] <= c[0] <= ROWS[2]):
        if mode == 'setup' and INS == INSES[0]:   # a fresh PC: empty install folder, no status key
            INS = os.path.join(WORK, 'fresh'); INSES.append(INS); os.makedirs(os.path.join(INS, 'logs'))
            subprocess.run(['reg', 'delete', 'HKCU\\' + ROOT, '/f'], capture_output=True)
        fd = stage(ver, bad) if mode == 'setup' else feed(ver, units, bad)
        pj = os.path.join(INS, PENDING)
        if case == 'a':
            p = subprocess.Popen([sys.executable, '-I', '-B', '-c', 'import time; time.sleep(3)'], creationflags=0x08000000)   # a player that closes soon after it asked
            got = upd('--auto', fd, '--force', '--parent-pid', str(p.pid))
            expect(case, f'a player that closes early: exit {got}, no check was made {sorted(reg())}', p.wait() == 0 == got and not {'LastCheck', 'Status'} & set(reg()))
        setup = lambda: script(*SETUP, ps1=os.path.join(fd, 'app', 'pushmpc-install.ps1'))
        if mode == 'setup' and not bad and not newer:   # Setup while a process holds the installed core: refused (-Now), then the repair below
            st0 = reg(); refused(case, holding(setup), st0, [pj] + [os.path.join(INS, 'staging', f'{u}-{ver}') for u in units])
            waiting = [(u, v, os.path.join(INS, 'staging', f'{u}-w')) for u, v in (('filter', '2.0.0w'), ('core', '2.0.2'))]   # then a waiting update
            for u, v, w in waiting: put(w, u, v)
            json.dump([{'name': u, 'version': v, 'staging': w, 'release': '2.0.2'} for u, v, w in waiting], open(pj, 'w'))
        for u, v in newer.items(): put(os.path.join(INS, u), u, v); number(INS, v)
        if mode in ('', 'tamper'):   # a BOM in front, as older installer scripts wrote pending.json
            expect(case, 'download exit 0', upd('--download', fd) == 0); write(pj, b'\xef\xbb\xbf' + open(pj, 'rb').read())
        pkg = os.path.join(INS, 'download', 'plexnative-cache.bin')
        if mode != 'setup':   # a stale plexnative record and package (the per-unit cleanup)
            write(pkg, b'cache'); subprocess.run(['reg', 'add', 'HKCU\\' + KEY + r'\Failed', '/v', 'plexnative', '/d', 'stale', '/f'], capture_output=True)
        if mode == 'tamper':
            st = os.path.join(INS, 'staging', f'plexnative-{ver}', 'unit.txt'); b = bytearray(open(st, 'rb').read()); b[0] ^= 1; write(st, bytes(b))
        entry(); before, log0, apps0 = tree(), os.path.getsize(os.path.join(INS, 'logs', 'updater.log')) if os.path.exists(os.path.join(INS, 'logs', 'updater.log')) else 0, reg(key=APPS)
        r = script('update', '-ReleaseManifest', os.path.join(fd, RJ), '-AllowUnsigned', '-PackageCache', os.path.join(STUBS, 'near'), '-Xess', 'No') if mode == 'script' else (holding(setup) if newer else app_open(setup) if case == 'f' and os.path.exists(os.path.join(INS, APP)) else setup()) if mode == 'setup' else None
        expect(case, f'apply exit {rc}', (r.returncode if r else upd('--apply', fd)) == rc)
        if r: expect(case, '-NoRegister reached the updater: the Apps entry kept its version and size', reg(key=APPS) == apps0)
        log = open(os.path.join(INS, 'logs', 'updater.log'), 'rb').read()[log0:].decode('utf-8', 'replace')   # log0 counts bytes (CRLF lines)
        vers = {u: open(os.path.join(INS, u, 'unit.txt')).read().split()[1] for u in after}
        expect(case, f'units {after}', vers == after)
        expect(case, 'pending.json gone', not os.path.exists(os.path.join(INS, PENDING)))
        msg = reg().get('Message', '')
        expect(case, f'status names {status}: "{msg}"', all(s in msg for s in status))
        fr = reg(r'\Failed'); expect(case, f'Failed = {sorted(failed) or "none"} ({fr})', set(fr) == failed)
        at = [log.find(l) for l in logs]; expect(case, f'log has {logs} in that order', -1 not in at and at == sorted(at))
        if mode == 'setup':   # decision 1: a failed first-install check stays visible (FailedVersion, Error as a warning); a good one clears it
            st = reg(); out = r.stdout.replace('\r', '')
            expect(case, f'Status {st.get("Status")}, FailedVersion {st.get("FailedVersion")}, the message as a {"warning" if bad else "note"}',
                   (st.get('Status') == 'Error') == bool(bad) and st.get('FailedVersion') == (ver if bad else None) and f'@@{"warn" if bad else "info"}|{msg}\n' in out)
            says = says + ['@@info|The filter is not registered in Windows, as chosen']
            expect(case, f'output has {says}', all(l in out for l in says))
        elif mode == 'tamper': expect(case, 'nothing changed: install, stale Failed value, package; no methods asked', tree() == before and os.path.exists(pkg) and ASKED not in log)
        else: expect(case, 'staying units: Failed value cleared, package cleaned', 'plexnative' not in reg(r'\Failed') and not os.path.exists(pkg))
        if case == 'a': upd('--check', fd); expect(case, f'a second automatic run: up to date ("{reg().get("Message")}")', reg().get('Status') == 'UpToDate')
        if case == 'f':
            recs = json.load(open(os.path.join(INS, NAMES['installRoot']['store'] + '.json'), encoding='utf-8-sig'))['records']; want = {f['rel']: f['sha256'] for k in ('runtime', 'helixsr-common', 'helixsr-fg') for f in drawn_files(SHIPPED[k])}
            got = {p: sha(has(os.path.join(INS, p)) or b'').upper() for p in want}; off = sorted(k for k, v in recs.items() if v['status'] not in ('installed', 'removed'))
            expect(case, f'the parts came with Setup, offline ({len(want)} files as drawn; {sum(v["status"] == "installed" for v in recs.values())} installed, neither in nor declined: {off})', got == want and not off)
            a, old = os.path.join(INS, APP), os.path.join(INS, re.sub(r'(\.[^.]*)$', r'.old\1', APP)); new = unit_files('app', ver, None, True)[APP]
            expect(case, f'root copy {APP}: Setup while it runs (exit {r.returncode}) leaves it equal to the app part copy', r.returncode == 0 and has(a) == has(os.path.join(INS, 'app', APP)) == new)
            os.path.exists(a) and os.remove(a); lp = os.path.join(INS, 'logs', 'updater.log'); l2 = os.path.getsize(lp); r2 = setup()
            expect(case, f'root copy {APP}: a repair with every unit installed (exit {r2.returncode}) makes the missing one, no {os.path.basename(old)} left', r2.returncode == 0 and has(a) == new and not os.path.exists(old))
            expect(case, 'a same-version repair says filter and core are already installed and installs no unit', all(f'@@info|{u} {ver} is already installed' in r2.stdout for u in ('filter', 'core'))
                   and not re.search(r'\] installed \w+ \S+\r?$', open(lp, 'rb').read()[l2:].decode('utf-8', 'replace'), re.M))   # the updater's per-unit line (updater.cpp "installed <unit> <version>")
        if bad and mode != 'setup':
            upd('--check', fd); expect(case, 'recheck holds the blamed set', 'waiting for a newer release' in reg().get('Message', ''))
        if mode == 'script':   # the script's rollback (an in-use refusal: Setup's, row f)
            dll = os.path.join(INS, 'core', 'pushcore.dll'); r = script('rollback', '-Component', 'core')
            expect(case, f'rollback exit 0, core back to 1.1.0: "{r.stdout.strip()[-120:]}"', r.returncode == 0 and open(dll.replace('pushcore.dll', 'unit.txt')).read().split()[1] == '1.1.0')
    if ROWS == 'h': clock()
    if ROWS == 'i': ms_files()
    if ROWS == 'l': two_at_once()
    if ROWS == 'o': free_card()
    if ROWS == 'k': no_release(); own_mpv(); helper_held()
    if ROWS == 'm': lost_method(); os.environ.get('PM_E2E_CORE') or after_close()
    if ROWS[0] == 'j': own_record(ROWS[2:], ROWS == 'j-gone')
    expect('all', '--no-register reached every updater run, the script\'s and Setup\'s too: no regsvr32 call', not any('regsvr32' in open(l, encoding='utf-8', errors='replace').read() for i in INSES for l in glob.glob(os.path.join(i, 'logs', 'updater.log'))))
finally:
    subprocess.run(['reg', 'delete', 'HKCU\\' + ROOT, '/f'], capture_output=True)
    if '--keep' not in sys.argv: shutil.rmtree(WORK, ignore_errors=True)
if fails: print(f'{len(fails)} FAILED: ' + '; '.join(fails))
sys.exit(1 if fails else 0)
