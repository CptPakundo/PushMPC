# A maker's newer version on a PC, the whole way with the real program: PushMpcUpdater.exe --components newest, tested, keep against a local maker (its page and its
# files), with real program files, the load check in a child process and a real process that holds the part; then the same for the list's own newer row, whose old files no list names any more. Every install lies in this run's own folder; nothing is
# registered and no setting is read or written. The rules one by one: tests/contract/newest.cpp.
#   py -3 -I -B tests/e2e/newest.py <PushMpcUpdater.exe>      exit 0 = every row passed
import ctypes, importlib.util, json, os, shutil, subprocess, sys, tempfile

spec = importlib.util.spec_from_file_location('component_fetch', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'component-fetch.py'))
cf = importlib.util.module_from_spec(spec); spec.loader.exec_module(cf)   # its server, its hashes
NAMES = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'schema', 'names.json'), encoding='utf-8'))
LIVE = next(e['value'] for g in NAMES['groups'].values() for e in g if e['id'] == 'kLiveFolder')
STATE, JOURNAL = (next(n for n in NAMES['installRoot']['files'] if n.startswith(x) and n.endswith('.json')) for x in ('components-state', 'moving'))
GOOD = open(os.path.join(os.environ['SystemRoot'], 'System32', 'lz32.dll'), 'rb').read()   # a small program file that loads by itself; bytes behind it change only its hash
PART = {'1.0': GOOD + b'1.0', '1.1': GOOD + b'1.1', '1.2': b'no program at all', '1.3': GOOD + b'1.3', '1.4': GOOD + b'1.4', '1.5': b'and no program either'}
DATA = {v: b'the data of ' + v.encode() for v in PART}
FILES = {f'/{n}-{v}.{x}': t[v] for n, x, t in (('part', 'dll', PART), ('data', 'bin', DATA)) for v in PART}


def main(updater):
    rows, versions, status = [], ['1.0'], [200]
    page = lambda: ''.join(f'<a href="{p}#sha256={cf.sha(b).lower()}">{p[1:]}</a>\n' for p, b in FILES.items() if p[6:9] in versions).encode()
    server = cf.Server(FILES, lambda n, path, rng: {'data': page(), 'status': status[0]} if path == '/list' else None)
    root = tempfile.mkdtemp(prefix='newest-', dir=os.environ.get('PM_TEST_SCRATCH')); place = os.path.join(root, 'pmml', 'content-model'); data = os.environ['PUSHMPC_DATA_DIR'] = tempfile.mkdtemp(prefix='newest-data-', dir=os.environ.get('PM_TEST_SCRATCH')); pins = os.path.join(root, 'pins.json')
    of = lambda name, x, b: {'rel': f'pmml/content-model/{name}.{x}', 'url': f'{server.at}/{name}-1.0.{x}', 'sha256': cf.sha(b), 'size': len(b)}
    load = os.environ['PUSHMPC_TEST_LOAD'] = os.path.join(data, 'load.txt'); open(load, 'w').write('free')   # nobody else has the graphics card, whatever this PC does just now (updater selftest.cpp ToldProbe)
    others = []   # where the stand-ins of the parts it requires lie

    def write(p):
        p, more = cf.required(p, os.path.join(data, 'required')); others.extend(more)
        with open(pins, 'w') as f: json.dump(p, f)
    write({'content-model': {'version': '1.0', 'accepts': '>=1 <2', 'files': [of('part', 'dll', PART['1.0']), of('data', 'bin', DATA['1.0'])]}, 'blocked': [], 'upstream': [
            {'name': 'the maker', 'rows': ['content-model'], 'trust': 'hash', 'feed': server.at + '/list', 'form': 'links', 'pattern': r'^(?:part|data)-(?P<v>[\d.]+)\.(?:dll|bin)$',
             'templates': {'part': server.at + '/part-{v}.dll', 'data': server.at + '/data-{v}.bin'}}]})

    def run(*args):
        del server.seen[:]
        r = subprocess.run([updater, '--components', *args, '--install-dir', root, '--pins', pins, '--test-loopback'], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300, **cf.HIDDEN)
        out = r.stdout.decode('utf-8', 'replace'); return r.returncode, out

    def there():   # the one version both files are of
        got = {n: open(os.path.join(place, n), 'rb').read() for n in sorted(os.listdir(place)) if n != 'held.dll'}
        return next((v for v in PART if got == {'part.dll': PART[v], 'data.bin': DATA[v]}), 'mixed: ' + ', '.join(got))

    def row(what, result, rc, version, state=None, asked=None):
        now = json.loads(run_list()); one = next(r for r in now['rows'] if r['id'] == 'content-model'); found = one.get('found', {}).get('state'); paths = asked_paths
        ok = (result[0], there(), found) == (rc, version, state) and (asked is None or paths == asked)
        rows.append(ok); print(f"{'[PASS]' if ok else '[FAIL]'} {what}" + ('' if ok else f": exit {result[0]}, {there()}, found {one.get('found')}, asked {paths}, said {result[1][-700:]!r}"))
        return one, now

    def run_list():
        nonlocal asked_paths
        asked_paths = [s['path'] for s in server.seen]; return next(l for l in run('list')[1].splitlines() if l.startswith('{'))
    asked_paths = []; both = lambda v: [f'/part-{v}.dll', f'/data-{v}.bin']
    try:
        row("the list's version", run('run', '--op', 'install', '--id', 'content-model'), 0, '1.0', None, both('1.0'))
        versions.append('1.1')
        one, now = row('a newer version that passes is kept', run('newest'), 0, '1.1', None, ['/list'] + both('1.1'))
        rows.append(one['taken'] and not one['proven'] and one['trying'] and one['listed'] == '1.0' and now['newest']['on'] and bool(now['newest']['looked'])); print('[PASS]' if rows[-1] else f'[FAIL] {one} {now["newest"]}', 'and the page reads so')
        versions.append('1.2')
        row('one that fails goes back by itself, from what this PC holds', run('newest'), 1, '1.1', 'failed', ['/list'] + both('1.2'))
        row('and is not offered again', run('newest'), 0, '1.1', 'failed', ['/list'])
        versions.append('1.3'); player = ctypes.WinDLL(os.path.join(place, 'part.dll'))
        row('a player holds the part: it waits', run('newest'), 2, '1.1', 'ready', ['/list'] + both('1.3'))
        kernel = ctypes.WinDLL('kernel32'); kernel.FreeLibrary.argtypes = [ctypes.c_void_p]; kernel.FreeLibrary(player._handle)
        row('the player closed: in, without a request', run('newest', '--put'), 0, '1.3', None, [])
        os.remove(os.path.join(place, 'data.bin'))
        row('Repair brings the same version', run('run', '--op', 'repair', '--id', 'content-model'), 0, '1.3', None, ['/data-1.3.bin'])
        row("back to the tested set: the list's hashes", run('tested'), 0, '1.0')
        row('and nobody is asked', run('newest'), 0, '1.0', None, [])
        row('newer versions again', run('tested', '--off'), 0, '1.0', None, [])
        row('keep this version', run('keep', '--id', 'content-model'), 0, '1.0', None, []); row('nobody is asked about it', run('newest'), 0, '1.0', None, [])
        run('keep', '--id', 'content-model', '--off'); status[0] = 429
        row('a server that says "too often" is asked once', run('newest'), 0, '1.0', None, ['/list']); status[0] = 200
        row('it follows its maker again', run('newest'), 0, '1.3')
        # a load check that its clock ends (--test-check: no time at all) says nothing: of the new files they stay out, on the second evening for good; of the installed ones, a fault of the new ones may be an old one
        def evening():   # it goes by
            at = os.path.join(root, STATE); j = json.load(open(at, encoding='utf-8-sig')); [c.update({'from': c['from'] - 26 * 3600, 'last': c['last'] - 26 * 3600, 'day': '2000-01-01'}) for c in j['newest']['cut'].values()]; json.dump(j, open(at, 'w'))
        cut = ('newest', '--test-check', 'runtime=0,0'); versions.append('1.4')
        row('its load check does not end in time: it stays out', run(*cut), 2, '1.3', 'later', ['/list'] + both('1.4')); row('and once more that evening', run(*cut), 2, '1.3', 'later', ['/list'])
        evening(); row('on another evening that is an answer', run(*cut), 1, '1.3', 'unfinished', ['/list'])
        versions.append('1.5'); row("the installed files' check does not end, and the new ones have a fault: no verdict", run('newest', '--test-check', 'runtime-installed=0,0'), 2, '1.3', 'later', ['/list'] + both('1.5'))
        row('it ends: the fault is the new ones\'', run('newest'), 1, '1.3', 'failed', ['/list'])
        # the list's own newer version, and nothing newer at its maker: 1.2 is no program at all. A repair by the run for a new list, which nobody asked for, does not bring it either
        def lists(v):
            j = json.load(open(pins)); j['content-model'].update(version=v, files=[{**of('part', 'dll', PART[v]), 'url': f'{server.at}/part-{v}.dll'}, {**of('data', 'bin', DATA[v]), 'url': f'{server.at}/data-{v}.bin'}]); write(j)
        run('tested'); run('tested', '--off'); versions[:] = ['1.0']; repair = ('run', '--op', 'repair', '--id', 'content-model', '--by', 'auto')
        lists('1.2'); row("the list's newer version fails: the old one is back whole", run('newest'), 1, '1.0', 'failed', ['/list'] + both('1.2'))
        row('a repair keeps the old one', run(*repair), 0, '1.0', 'failed', [])
        row('and so does the run for a new list, which the updater starts right after it', run('provision', '--gpu', '10DE:2B85:NVIDIA GeForce RTX 5090', '--by', 'auto'), 0, '1.0', 'failed', [])
        one, now = row('the next check says it again, and loads nothing', run('newest'), 0, '1.0', 'failed', ['/list'])
        rows.append(one['behind'] and not one['taken'] and one['version'] == '1.0' and not one['newer']); print('[PASS]' if rows[-1] else f'[FAIL] {one}', 'and the page reads so')
        lists('1.1'); player = ctypes.WinDLL(os.path.join(place, 'part.dll')); row('the next list, a player holds the part: it waits', run('newest'), 2, '1.0', 'ready', ['/list'] + both('1.1'))
        row('a repair does not bring it untried', run(*repair), 2, '1.0', 'ready'); kernel.FreeLibrary(player._handle)
        # every way a program can hold a file, each in a process of its own: nothing moves, and the program is named
        api = ('import ctypes; K = ctypes.WinDLL("kernel32"); V = ctypes.c_void_p; K.CreateFileW.restype = K.CreateFileMappingW.restype = K.MapViewOfFile.restype = V; '
               'opened = lambda: K.CreateFileW(p, 0x80000000, 7, None, 3, 0, None); ')
        for what, name, code in (('open, others may write and delete it', 'data.bin', 'h = opened()'), ('open, shared for reading alone', 'data.bin', 'h = open(p, "rb")'),
                                 ('mapped, its handle closed', 'data.bin', 'h = opened(); m = K.CreateFileMappingW(V(h), None, 2, 0, 0, None); v = K.MapViewOfFile(V(m), 4, 0, 0, 0); assert v; K.CloseHandle(V(m)); K.CloseHandle(V(h))'),
                                 ('loaded', 'part.dll', 'h = ctypes.WinDLL(p)'), ('loaded as data', 'part.dll', 'K.LoadLibraryExW.restype = V; h = K.LoadLibraryExW(p, None, 0x22); assert h')):
            h = subprocess.Popen([sys.executable, '-I', '-B', '-c', api + f'import sys; p = sys.argv[1]; {code}; print(1, flush=True); sys.stdin.read()', os.path.join(place, name)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, **cf.HIDDEN)
            up = h.stdout.readline().strip() == b'1'; got = run('newest', '--put'); names = f'in use by {os.path.basename(sys.executable)} (pid {h.pid})'.lower() in got[1].lower(); h.stdin.close(); h.wait()
            row(f'a program has a file of the part {what}: it stays' + ('' if up and names else f' (held {up}, named {names})'), got, 2, '1.0', 'ready'); rows.append(up and names); rows[-1] or print('[FAIL] and is named')
        # a player that has none of the part's files open: one that has loaded a program file of the engine, and one that only has the record of a video (platform/os/live_table.h)
        core = os.path.join(root, 'core', 'player.dll'); os.makedirs(os.path.dirname(core)); open(core, 'wb').write(GOOD); live = os.path.join(data, LIVE); os.makedirs(live, exist_ok=True)
        film = "h = V(K.CreateFileW(os.path.join(p, '%d-0' % os.getpid()), 0x40010000, 5, None, 1, 0x04000100, None)); n = ctypes.c_ulong(); t = b'{\"player\": \"kodi\"}'; K.WriteFile(h, t, len(t), ctypes.byref(n), None)"
        for what, at, code, name in (('has loaded the engine', core, 'h = ctypes.WinDLL(p)', os.path.basename(sys.executable)), ('plays a video by its record', live, film, 'kodi')):
            h = subprocess.Popen([sys.executable, '-I', '-B', '-c', api + f'import os, sys; p = sys.argv[1]; {code}; print(1, flush=True); sys.stdin.read()', at], stdin=subprocess.PIPE, stdout=subprocess.PIPE, **cf.HIDDEN)
            up = h.stdout.readline().strip() == b'1'; got = run('newest', '--put'); names = f'in use by {name} (pid {h.pid})'.lower() in got[1].lower(); h.stdin.close(); h.wait()
            row(f'a player {what}: no trial beside it' + ('' if up and names else f' (up {up}, named {names})'), got, 2, '1.0', 'ready'); rows.append(up and names); rows[-1] or print('[FAIL] and is named')
        shutil.rmtree(os.path.dirname(core))
        row('the player closed: in', run('newest', '--put'), 0, '1.1', None, []); lists('1.0')
        # a part the list names and this PC lacks, while a process holds a file in its folder: loaded beside it, in once the folder is free
        for n in os.listdir(root): n.startswith('components-state') and os.remove(os.path.join(root, n))
        shutil.rmtree(os.path.join(root, 'previous')); shutil.rmtree(place); os.makedirs(place); held = os.path.join(place, 'held.dll'); open(held, 'wb').write(GOOD); player = ctypes.WinDLL(held)
        row('a missing part, its folder held: loaded, not put in', run('newest', '--gpu', '10DE:2B85:NVIDIA GeForce RTX 5090'), 2, 'mixed: ', None, both('1.0'))
        kernel.FreeLibrary(player._handle); os.remove(held)
        row('its folder is free: in, without a request', run('newest', '--put'), 0, '1.0', None, [])
        # the PC went off with two exchanges in the journal: a program has a file of the first one open, the second one is another part's. That one ends by itself, the first waits; then both are in
        far = os.path.join(root, 'vapoursynth', 'python.exe'); state = lambda: json.load(open(os.path.join(root, STATE), encoding='utf-8-sig'))['records']; journal = os.path.join(root, JOURNAL)
        with open(pins, encoding='utf-8') as f: known = json.load(f)
        write({**known, 'vapoursynth-python': {'version': '1.0', 'files': [{'rel': 'vapoursynth/python.exe', 'url': server.at + '/part-1.0.dll', 'sha256': cf.sha(PART['1.0']), 'size': len(PART['1.0'])}]}})
        run('run', '--op', 'install', '--id', 'vapoursynth-python'); tmp = os.path.join(root, 'download', 'parts'); os.makedirs(tmp, exist_ok=True); legs = []
        for i, (part, rel) in enumerate((('content-model', 'pmml/content-model/part.dll'), ('vapoursynth-python', 'vapoursynth/python.exe'))):
            open(os.path.join(tmp, f'new{i}'), 'wb').write(PART['1.1']); legs.append({'id': part, 'version': '', 'way': 'in', **({'turn': i} if i else {}), 'base': '', 'slot': 'previous/' + part, 'dir': '', 'asks': [rel.rsplit('/', 1)[0]], 'out': [rel], 'drop': [], 'yours': [], 'in': [{'rel': rel, 'sha256': cf.sha(PART['1.1']), 'from': f'download/parts/new{i}'}]})
        json.dump({'legs': legs}, open(journal, 'w')); bytes_ = lambda p: next((v for v in PART if open(p, 'rb').read() == PART[v]), 'mixed') if os.path.exists(p) else 'none'
        is_ = lambda: {'first': bytes_(os.path.join(place, 'part.dll')), 'second': bytes_(far), 'moving': [i for i, r in state().items() if r.get('moving')], 'open': os.path.exists(journal)}
        def two(what, got, want): rows.append(got == want); print('[PASS]' if rows[-1] else '[FAIL]', what + ('' if rows[-1] else f': {got}, want {want}'))
        player = ctypes.WinDLL(os.path.join(place, 'part.dll')); run('newest', '--put'); now = is_(); kernel.FreeLibrary(player._handle)
        two('two exchanges broke off, a program holds the first: the second ends by itself', now, {'first': '1.0', 'second': '1.1', 'moving': ['content-model'], 'open': True})
        run('newest', '--put'); two('the program closed: both are in, whole', is_(), {'first': '1.1', 'second': '1.1', 'moving': [], 'open': False})
        shutil.rmtree(os.path.dirname(far))
        left = [os.path.relpath(os.path.join(d, n), root) for d, _, ns in os.walk(root) for n in ns if not n.startswith('components-state') and n != 'pins.json' and os.path.abspath(d) != place and not os.path.relpath(d, root).startswith('previous') and os.path.relpath(os.path.join(d, n), root) not in others]
        rows.append(not left); print('[PASS] nothing is left over' if not left else f'[FAIL] left over: {left}')
    finally: server.shutdown(); server.server_close(); shutil.rmtree(root, ignore_errors=True); shutil.rmtree(data, ignore_errors=True)
    print(f'newest_test: {sum(rows)} of {len(rows)} rows pass'); return not all(rows)


if __name__ == '__main__': sys.exit(main(os.path.abspath(sys.argv[1])))
