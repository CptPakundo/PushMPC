# The component engine's downloads against a local server: the members of a distant zip by address range, and what happens where that does not go.
# Both hosts, the same rows, each a real run of "run --op install" with pins written here: pushmpc-components (curl and tar) and, on Windows,
# PushMpcUpdater.exe --components (WinHTTP). The engine part is logic/components/fetch.h, zip.h and files.h Bring.
# Further the system and the processor that pushmpc-components is told (the updater asks its PC).
#   py -3 -I -B tests/e2e/component-fetch.py <program>...      exit 0 = every row passed
import hashlib, io, json, os, re, shutil, socket, subprocess, sys, tempfile, threading, zipfile
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

TAIL = 22 + 65535 + 20 + 56   # zip.h kTail
ENV = dict(os.environ, PATH=os.path.join(os.environ['SystemRoot'], 'System32') + os.pathsep + os.environ['PATH']) if os.name == 'nt' else None   # Git's tar takes C: for another computer
HIDDEN = {'creationflags': subprocess.CREATE_NO_WINDOW} if os.name == 'nt' else {}
sha = lambda b: hashlib.sha256(b).hexdigest().upper()
noise = lambda n, seed: b''.join(hashlib.sha256(b'%d %d' % (seed, i)).digest() for i in range(n // 32 + 1))[:n]
A, B, C = b'the first member ' * 9000, noise(70000, 1), noise(50000, 2) + b'x' * 90000
FILES = {'a.bin': A, 'b.bin': B, 'c.bin': C}
PARTS = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'schema', 'components.json'), encoding='utf-8'))['components']


def required(pins, folder):
    """(pins with a stand-in for every part that theirs require by the schema: one small file, taken from `folder` on this disk, so that no row's server is asked for it; where those files lie in an install)"""
    pins, places, todo = dict(pins), [], list(pins); os.makedirs(folder, exist_ok=True)
    while todo:
        of = todo.pop()
        for id in {i for p in PARTS if p['id'] == of for r in p['requires'] for i in r.split('/')} - set(pins):
            part = next((p for p in PARTS if p['id'] == id and 'pin' in p['source']), None)
            if not part: continue   # a script or a release sets it up: no list names its files
            data, at, rel = id.encode(), os.path.join(folder, id + '.txt'), part['folder'] + '/stand-in.txt'
            with open(at, 'wb') as f: f.write(data)
            pins[id] = {'files': [{'rel': rel, 'url': 'file:///' + os.path.abspath(at).replace('\\', '/').lstrip('/'), 'sha256': sha(data), 'size': len(data)}]}; places.append(os.path.normpath(rel)); todo.append(id)
    return pins, places


def package(b=B, zip64=False, more=0):   # fill, a and b side by side, fill, c, fill; more: that many small members, for a long directory
    out, limit = io.BytesIO(), zipfile.ZIP64_LIMIT
    if zip64: zipfile.ZIP64_LIMIT = 64
    try:
        with zipfile.ZipFile(out, 'w') as z:
            for name, data, how in [('top/fill0', noise(300000, 3), 0), ('top/a.bin', A, 8), ('top/b.bin', b, 0), ('top/fill1', noise(300000, 4), 0), ('top/c.bin', C, 8), ('top/fill2', noise(300000, 5), 0)] + [
                    ('top/%s/%05d' % ('n' * 80, i), b'', 0) for i in range(more)]:
                z.writestr(zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0)), data, how)
    finally: zipfile.ZIP64_LIMIT = limit
    return out.getvalue()


PLAIN, WRONG, WIDE, LONG = package(), package(noise(70000, 9)), package(zip64=True), package(more=1000)


class Server(ThreadingHTTPServer):
    """files = {path: bytes}; how(request number, path, range or None) may change an answer: {status, data, tag, send (bytes before the line is cut), to}"""
    daemon_threads = True

    def __init__(self, files, how):
        super().__init__(('127.0.0.1', 0), Answers); self.files, self.how, self.seen, self.lock = files, how, [], threading.Lock()
        self.at = f'http://127.0.0.1:{self.server_port}'; threading.Thread(target=self.serve_forever, daemon=True).start()


class Answers(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *a): pass

    def do_GET(self):
        s, path = self.server, self.path; m = re.fullmatch(r'bytes=(\d+)-(\d*)', self.headers.get('Range') or '')
        with s.lock: n = len(s.seen); entry = {'path': path, 'range': m and (int(m[1]), int(m[2] or 0)), 'sent': 0}; s.seen.append(entry)
        how = s.how(n, path, entry['range']) or {}; data = how.get('data', s.files.get(path)); status = how.get('status', 404 if data is None else 206 if m else 200)
        body = b'' if status not in (200, 206) else data[int(m[1]):int(m[2] or len(data) - 1) + 1] if status == 206 else data
        self.send_response(status); self.send_header('Content-Length', str(len(body))); self.send_header('ETag', how.get('tag', '"one"'))
        if status == 206: self.send_header('Content-Range', f'bytes {m[1]}-{int(m[1]) + len(body) - 1}/{len(data)}')
        if 'to' in how: self.send_header('Location', how['to'])
        self.end_headers(); body = body[:how.get('send', len(body))]
        try: self.wfile.write(body); self.wfile.flush()
        except OSError: pass
        entry['sent'] = len(body); self.close_connection = True
        try: self.connection.shutdown(socket.SHUT_WR)
        except OSError: pass


def whole(s): return [r for r in s.seen if not r['range']]
def sent(s): return sum(r['sent'] for r in s.seen)


def install(program, root, pins):
    """(the result line, the bytes line that came last, what is in the part's folder, what is left over elsewhere or of the file that lay in the way)"""
    place = os.path.join(root, 'pmml', 'content-model'); os.makedirs(place); open(os.path.join(place, 'c.bin'), 'wb').write(b'old')
    pins, others = required(pins, root + '-required')
    with open(os.path.join(root, 'pins.json'), 'w') as f: json.dump(pins, f)
    host = ['--components'] if 'Updater' in os.path.basename(program) else []
    r = subprocess.run([program] + host + ['run', '--op', 'install', '--id', 'content-model', '--json', '--install-dir', root, '--pins', os.path.join(root, 'pins.json'), '--test-loopback'],
                       stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=ENV, timeout=200, **HIDDEN)
    out = r.stdout.decode('utf-8', 'replace'); lines = [json.loads(l) for l in out.splitlines() if l.startswith('{')]
    result = next((l for l in reversed(lines) if 'ok' in l), {'ok': None}); last = next((l for l in reversed(lines) if l.get('step') == 'load'), {})
    there = {n: open(os.path.join(place, n), 'rb').read() for n in sorted(os.listdir(place))}
    found = {os.path.relpath(os.path.join(d, n), root): open(os.path.join(d, n), 'rb').read() for d, _, ns in os.walk(root) for n in ns if not n.startswith('components-state') and n != 'pins.json' and os.path.abspath(d) != os.path.abspath(place)}
    yours = there.pop('c.bin.yours', None)   # the old c.bin is in no list: it lies in the new one's way, so it stays beside it
    left = [f for f in found if f not in others] + ([] if yours == (None if there.get('c.bin') == b'old' else b'old') else ['c.bin.yours'])
    return {**result, 'said': ' / '.join(l for l in out.splitlines() if not l.startswith('{'))[-400:]}, last, there, left


def rows():
    """(name, {path: bytes}, the server's ways, at -> pins of the row, (server, result, last, there) -> {check: holds})"""
    nothing = lambda n, path, rng: None
    def pins(data=PLAIN, hosts=None, names=FILES, **over):
        return lambda at: {**({'hosts': hosts} if hosts else {}), 'content-model': {'url': at + '/p.zip', 'sha256': sha(data), 'files': [{'rel': 'pmml/content-model/' + n, 'from': 'top/' + n, 'sha256': sha(b), 'size': over.get('size', len(b))} for n, b in names.items()]}}
    done = lambda r, there: r['ok'] is True and there == FILES
    refused = lambda r, there, why: r['ok'] is False and r['why'].startswith('content-model: could not be downloaded: ' + why) and there == {'c.bin': b'old'}
    at = {n: PLAIN.index(b'top/' + n.encode()) - 30 for n in FILES}   # where each member starts
    to_c = lambda rng: rng and rng[0] >= at['c.bin'] and rng[1] < len(PLAIN) - TAIL
    yield 'members by range', {'/p.zip': PLAIN}, nothing, pins(), lambda s, r, last, there: {
        'neighbours in one request': done(r, there) and not whole(s) and len(s.seen) == 4 and sent(s) < len(PLAIN) // 2,
        'progress counts what was loaded': last.get('done') == last.get('total') == sent(s)}
    yield 'zip64', {'/p.zip': WIDE}, nothing, pins(WIDE), lambda s, r, last, there: {'zip64': done(r, there) and not whole(s)}
    yield 'a directory longer than the tail', {'/p.zip': LONG}, nothing, pins(LONG), lambda s, r, last, there: {'a directory longer than the tail': done(r, there) and not whole(s)}
    for status in (200, 501):
        yield f'a server that answers {status}', {'/p.zip': PLAIN}, lambda n, path, rng, status=status: {'status': status} if rng else None, pins(), lambda s, r, last, there, status=status: {
            f'a server that answers {status}': done(r, there) and len(whole(s)) == 1 and len(s.seen) == 2}
    cut = []
    def once(n, path, rng):
        if to_c(rng) and not cut: cut.append(rng); return {'send': 20000}
    yield 'a cut answer', {'/p.zip': PLAIN}, once, pins(), lambda s, r, last, there: {
        'a cut answer goes on where it stopped': done(r, there) and not whole(s) and [x['range'][0] for x in s.seen if to_c(x['range'])] == [at['c.bin'], at['c.bin'] + 20000]}
    yield 'cuts without end', {'/p.zip': PLAIN}, lambda n, path, rng: {'send': 10} if to_c(rng) else None, pins(), lambda s, r, last, there: {
        'cuts without end stop after 6 tries': refused(r, there, 'its archive could not be fetched') and not whole(s) and sum(bool(to_c(x['range'])) for x in s.seen) == 6}
    yield 'a file that changes', {'/p.zip': PLAIN}, lambda n, path, rng: {'data': WRONG, 'tag': '"two"'} if n > 1 else None, pins(), lambda s, r, last, there: {
        'a file that changes between two requests': refused(r, there, 'its archive ') and len(whole(s)) == 1}
    yield 'a wrong member', {'/p.zip': WRONG}, nothing, pins(), lambda s, r, last, there: {
        'a wrong member': refused(r, there, 'not the expected file') and not whole(s) and not any(to_c(x['range']) for x in s.seen)}
    def two(main, also):
        return lambda at: {'content-model': {'url': at + '/p.zip', 'sha256': sha(PLAIN), 'files': [{'rel': 'pmml/content-model/b.bin', 'sha256': sha(B), 'size': len(B), **main(at), 'also': [also(at)]}]}}
    direct = lambda load: lambda at: {'url': at + '/b.bin', 'load': load}
    member = lambda load: lambda at: {'from': 'top/b.bin', 'load': load}
    yield 'a wrong member, the next address', {'/p.zip': WRONG, '/b.bin': B}, nothing, two(member(70), direct(90)), lambda s, r, last, there: {
        'a wrong member, the next address': r['ok'] is True and there == {'b.bin': B, 'c.bin': b'old'} and [x['path'] for x in s.seen][-1] == '/b.bin' and s.seen[0]['path'] == '/p.zip'}
    yield 'the smaller address first', {'/p.zip': PLAIN, '/b.bin': B}, nothing, two(member(90), direct(70)), lambda s, r, last, there: {
        'the smaller address first': r['ok'] is True and there == {'b.bin': B, 'c.bin': b'old'} and {x['path'] for x in s.seen} == {'/b.bin'}}
    for hosts in (None, ['localhost']):
        name = 'a redirect to a host that is ' + ('on the list' if hosts else 'not on the list')
        yield name, {'/p.zip': PLAIN, '/there': PLAIN}, lambda n, path, rng: {'status': 302, 'to': f'http://localhost:{PORT.port}/there'} if rng and path == '/p.zip' else None, pins(hosts=hosts), lambda s, r, last, there, hosts=hosts, name=name: {
            name: done(r, there) and any(x['path'] == '/there' for x in s.seen) == bool(hosts) and len(whole(s)) == (0 if hosts else 1)}
    yield 'no room', {'/p.zip': PLAIN}, nothing, pins(size=10 ** 16), lambda s, r, last, there: {'no room': refused(r, there, 'not enough free space: it needs ') and not s.seen}


PORT = threading.local()   # the server's port, for the answers that name it


def run(program, row, work):
    name, files, how, pins, check = row
    def ways(n, path, rng): PORT.port = server.server_port; return how(n, path, rng)
    server = Server(files, ways); root = tempfile.mkdtemp(dir=work)   # a short name: tar on Windows ends at 260 characters
    try: result, last, there, left = install(program, root, pins(server.at))
    finally: server.shutdown(); server.server_close()
    note = f"{result.get('why')!r}, {len(server.seen)} requests, {sent(server)} bytes, left {left}, said {result['said']!r}"
    return [(f'{os.path.basename(program)}: {what}', ok and not left, note) for what, ok in check(server, result, last, there).items()]


def told(program):
    """a part for one kind of processor only is planned for that kind, by --arch"""
    out = {}
    for arch in ('x64', 'arm64'):
        r = subprocess.run([program, 'plan', '--json', '--gpu', '8086:56A0:Intel(R) Arc(TM) A770 Graphics', '--os', 'windows', '--arch', arch], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=ENV, timeout=60, **HIDDEN)
        out[arch] = r.stdout.decode('utf-8', 'replace')
    no = 'not for this processor (arm64)'
    return [(f'{os.path.basename(program)}: a part for another processor is left out', no in out['arm64'] and 'not for this processor' not in out['x64'] and 'pmml-openvino' in out['x64'], f"x64: {out['x64'][:300]!r}, arm64: {out['arm64'][:300]!r}")]


if __name__ == '__main__':
    work = tempfile.mkdtemp(prefix='component-fetch-', dir=os.environ.get('PM_TEST_SCRATCH')); jobs = [(os.path.abspath(p), row) for p in sys.argv[1:] for row in rows()]
    try:
        with ThreadPoolExecutor(8) as pool: got = [x for l in pool.map(lambda j: run(*j, work), jobs) for x in l]
    finally: shutil.rmtree(work, ignore_errors=True)
    for p in sys.argv[1:]:
        if 'Updater' not in os.path.basename(p): got += told(os.path.abspath(p))
    for what, ok, note in got: print(f"{'[PASS]' if ok else '[FAIL]'} {what}{'' if ok else ': ' + note}")
    bad = sum(not ok for _, ok, _ in got); print(f'component_fetch_test: {len(got) - bad} of {len(got)} rows pass'); sys.exit(bool(bad or not got))
