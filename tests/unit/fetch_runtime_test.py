# pmml/scripts/fetch_runtime.py's one download against a server of this run's own (127.0.0.1): what is asked again, how often, and what never is.
#   py -3 -I -B tests/unit/fetch_runtime_test.py      exit 0 = every row passed
import contextlib, hashlib, http.server, importlib.util, io, os, pathlib, sys, tempfile, threading, types

path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'pmml', 'scripts', 'fetch_runtime.py')
spec = importlib.util.spec_from_file_location('fetch_runtime', path); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
slept = []; m.time = types.SimpleNamespace(sleep=slept.append)   # the pauses, not waited for
BODY = bytes(range(256)) * 9000; RIGHT = hashlib.sha256(BODY).hexdigest()
plan, asked = [], []


class Server(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        what = plan[min(len(asked), len(plan) - 1)]; asked.append(what)
        if what == 'nothing': self.close_connection = True; return   # the connection ends without a word
        self.send_response(what if isinstance(what, int) else 200)
        self.send_header('Content-Length', str(len(BODY))); self.end_headers()
        self.wfile.write({'half': BODY[:len(BODY) // 2], 'wrong': BODY[::-1]}.get(what, BODY))
    def log_message(self, *a): pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Server); threading.Thread(target=server.serve_forever, daemon=True).start()
ALL = len(m.PAUSES) + 1
ROWS = [('there', ['whole'], 1, ''), ('busy twice', [503, 503, 'whole'], 3, ''), ('too often once', [429, 'whole'], 2, ''), ('a connection that breaks', ['half', 'whole'], 2, ''),
        ('no answer', ['nothing', 'whole'], 2, ''), ('busy for good', [503], ALL, 'HTTP 503'), ('not there', [404, 'whole'], 1, 'HTTP 404'), ('a wrong hash', ['wrong', 'whole'], 1, 'does not match')]
bad = 0
for name, plan[:], want, says in ROWS:
    asked.clear(); slept.clear()
    with tempfile.TemporaryDirectory(dir=os.environ.get('PM_TEST_SCRATCH')) as d:
        cache = pathlib.Path(d); end = ''
        with contextlib.redirect_stdout(io.StringIO()):
            try: got, _ = m.download('http://127.0.0.1:%d/x.bin' % server.server_port, RIGHT, cache, False, name='a__x.bin')
            except SystemExit as e: end = str(e.code)
        left = sorted(p.name for p in cache.iterdir()); whole = left == ['a__x.bin'] and (cache / 'a__x.bin').read_bytes() == BODY
    ok = len(asked) == want and slept == list(m.PAUSES[:want - 1]) and (whole and not end if not says else end.startswith('::error::') and says in end and not left)
    bad += not ok
    if not ok: print('FAIL fetch_runtime_test: %s: asked %d times and not %d, pauses %s, left %s, said "%s"' % (name, len(asked), want, slept, left, end))
print('fetch_runtime_test: %d of %d rows pass' % (len(ROWS) - bad, len(ROWS)))
sys.exit(1 if bad else 0)
