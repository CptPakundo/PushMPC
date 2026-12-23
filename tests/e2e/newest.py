# A maker's newer version on a PC, the whole way with the real program: PushMpcUpdater.exe --components newest, tested, keep against a local maker (its page and its
# files), with real program files, the load check in a child process and a real process that holds the part. Every install lies in this run's own folder; nothing is
# registered and no setting is read or written. The rules one by one: tests/contract/newest.cpp.
#   py -3 -I -B tests/e2e/newest.py <PushMpcUpdater.exe>      exit 0 = every row passed
import ctypes, importlib.util, json, os, shutil, subprocess, sys, tempfile

spec = importlib.util.spec_from_file_location('component_fetch', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'component-fetch.py'))
cf = importlib.util.module_from_spec(spec); spec.loader.exec_module(cf)   # its server, its hashes
GOOD = open(os.path.join(os.environ['SystemRoot'], 'System32', 'lz32.dll'), 'rb').read()   # a small program file that loads by itself; bytes behind it change only its hash
PART = {'1.0': GOOD + b'1.0', '1.1': GOOD + b'1.1', '1.2': b'no program at all', '1.3': GOOD + b'1.3'}
DATA = {v: b'the data of ' + v.encode() for v in PART}
FILES = {f'/{n}-{v}.{x}': t[v] for n, x, t in (('part', 'dll', PART), ('data', 'bin', DATA)) for v in PART}


def main(updater):
    rows, versions, status = [], ['1.0'], [200]
    page = lambda: ''.join(f'<a href="{p}#sha256={cf.sha(b).lower()}">{p[1:]}</a>\n' for p, b in FILES.items() if p[6:9] in versions).encode()
    server = cf.Server(FILES, lambda n, path, rng: {'data': page(), 'status': status[0]} if path == '/list' else None)
    root = tempfile.mkdtemp(prefix='newest-', dir=os.environ.get('PM_TEST_SCRATCH')); place = os.path.join(root, 'pmml', 'content-model'); pins = os.path.join(root, 'pins.json')
    of = lambda name, x, b: {'rel': f'pmml/content-model/{name}.{x}', 'url': f'{server.at}/{name}-1.0.{x}', 'sha256': cf.sha(b), 'size': len(b)}
    with open(pins, 'w') as f:
        json.dump({'content-model': {'version': '1.0', 'accepts': '>=1 <2', 'files': [of('part', 'dll', PART['1.0']), of('data', 'bin', DATA['1.0'])]}, 'blocked': [], 'upstream': [
            {'name': 'the maker', 'rows': ['content-model'], 'trust': 'hash', 'feed': server.at + '/list', 'form': 'links', 'pattern': r'^(?:part|data)-(?P<v>[\d.]+)\.(?:dll|bin)$',
             'templates': {'part': server.at + '/part-{v}.dll', 'data': server.at + '/data-{v}.bin'}}]}, f)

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
        # a part the list names and this PC lacks, while a process holds a file in its folder: loaded beside it, in once the folder is free
        for n in os.listdir(root): n.startswith('components-state') and os.remove(os.path.join(root, n))
        shutil.rmtree(place); os.makedirs(place); held = os.path.join(place, 'held.dll'); open(held, 'wb').write(GOOD); player = ctypes.WinDLL(held)
        row('a missing part, its folder held: loaded, not put in', run('newest', '--gpu', '10DE:2B85:NVIDIA GeForce RTX 5090'), 2, 'mixed: ', None, both('1.0'))
        kernel.FreeLibrary(player._handle); os.remove(held)
        row('its folder is free: in, without a request', run('newest', '--put'), 0, '1.0', None, [])
        left = [os.path.relpath(os.path.join(d, n), root) for d, _, ns in os.walk(root) for n in ns if not n.startswith('components-state') and n != 'pins.json' and os.path.abspath(d) != place and not os.path.relpath(d, root).startswith('previous')]
        rows.append(not left); print('[PASS] nothing is left over' if not left else f'[FAIL] left over: {left}')
    finally: server.shutdown(); server.server_close(); shutil.rmtree(root, ignore_errors=True)
    print(f'newest_test: {sum(rows)} of {len(rows)} rows pass'); return not all(rows)


if __name__ == '__main__': sys.exit(main(os.path.abspath(sys.argv[1])))
