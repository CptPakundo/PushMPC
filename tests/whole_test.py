"""whole_test: packaging/whole.py on a made-up release that holds what scripts/release-components.txt asks for, every file a few bytes; the parts of the Linux
and Mac downloads are packed by the real packaging/parts.py. Whole: it passes. Then one fault after the other, for every system: each must be named.
Usage: py -3 -I -B tests/whole_test.py   (exit 0 = all pass)"""
import contextlib, importlib.util, io, json, os, shutil, struct, sys, tarfile, tempfile, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def module(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(ROOT, 'packaging', name + '.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


whole, parts = module('whole'), module('parts')
NAMES, ROWS = whole.names(), [r for r in whole.rows() if r[1] != ['oldest']]
OLDEST = next(words[0] for _, place, words, _ in whole.rows() if place == ['oldest'])
VER, LIST, SIG = NAMES['ver'], NAMES['kAssetReleaseJson'], NAMES['kAssetReleaseSig']
FOLDER = {(r['id'], os_): r['folder'] for r in json.loads(whole.text('schema/components.json'))['components'] if 'folder' in r
          for os_ in ((r.get('applies') or {}).get('os') or ['windows'])}
PACKED = {'linux-x64': 'x86_64', 'linux-arm64': 'aarch64', 'macos': 'any'}
count = fail = 0


def put(folder, name, data=None):
    path = os.path.join(folder, *name.replace('*', 'x').split('/'))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write((name if data is None else data).encode())


def pack(src, to):
    if to.endswith('.tar.gz'):
        with tarfile.open(to, 'w:gz') as t:
            t.add(src, os.path.basename(to)[:-7])
    else:
        with zipfile.ZipFile(to, 'w') as z:
            for d, _, fs in os.walk(src):
                for f in fs:
                    z.write(os.path.join(d, f), os.path.relpath(os.path.join(d, f), src))


def release(work, left=(), edit=None, only=None):
    """a whole release below work (only: what these systems' jobs have of it); left: the (part or name, file) that are not made; edit(<the list>)"""
    out, entries = os.path.join(work, 'release'), []
    os.makedirs(out)
    asks = lambda name, s: [w for n, place, _, words in ROWS if n == name and s in place for w in words if (name, w) not in left and (name, s) not in left]
    for system in only or whole.SYSTEMS:
        top, os_ = os.path.join(work, system), system.split('-')[0]
        for name in dict.fromkeys(n for n, place, _, _ in ROWS if system in place):
            for w in asks(name, system):
                put(os.path.join(top, FOLDER[name, os_]), w)
        if os_ == 'windows':
            for name in dict.fromkeys(n for n, place, _, _ in ROWS if system in place and (n, system) not in left):
                at, own = os.path.join(top, FOLDER[name, os_]), system.endswith('arm64') or name == 'mpv-build'
                said = ('# made up\r\n' + ''.join(f"file {whole.sha(parts.read(os.path.join(at, f)))} {os.path.getsize(os.path.join(at, f))} {f}\r\n".replace('/', '\\') for f in parts.below(at)))
                put(at, whole.MANIFEST, said)
                url = f"PushMPC-{name}{'-' + system.split('-')[1] if own else ''}-{VER}.zip"
                pack(at, os.path.join(out, url))
                entries.append({'name': name, 'folder': FOLDER[name, os_], 'url': url, 'sha256': whole.sha(parts.read(os.path.join(out, url))), 'manifestSha256': whole.sha(said.encode()),
                                **({'arch': [system.split('-')[1]]} if own else {})})
                if own:
                    shutil.rmtree(at)
        else:
            with contextlib.redirect_stdout(io.StringIO()):
                parts.main(top, os_, PACKED[system], VER, out)
            with open(os.path.join(out, f'parts-{os_}-{PACKED[system]}.json'), encoding='utf-8') as f:
                entries += json.load(f)['parts']
    said = {'components': entries, 'downloads': []}
    for n, place, files, words in ROWS:
        for f in files:
            if (only and n not in only) or (n, f) in left or os.path.exists(os.path.join(out, f)) or f in (LIST, SIG):
                continue
            at = os.path.join(work, n) if place == ['download'] else os.path.join(work, 'file', f)
            for w in words:
                if (n, w) not in left and not os.path.lexists(os.path.join(at, *w.split('/'))):
                    put(at, w)
            pack(at, os.path.join(out, f)) if words else put(out, f)
            if place == ['download'] and f.endswith('.tar.gz'):
                said['downloads'].append({'name': n, 'url': f, 'sha256': whole.sha(parts.read(os.path.join(out, f)))})
    if edit:
        edit(said, out)
    put(out, LIST, json.dumps(said))
    put(out, SIG, 'AAAA')
    return out


def row(name, want, only=None, sig=False, **how):
    """want: words of the one thing (or more) that is wrong; '' = whole"""
    global count, fail
    count += 1
    with tempfile.TemporaryDirectory(prefix='pm-whole-') as work:
        bad, _ = whole.check(release(work, only=only, **how), only, sig)
    if (not want and bad) or (want and not (bad and all(want in b for b in bad))):
        fail += 1
        print(f'FAIL {name}: {bad[:4]}, wanted {want or "nothing"}')


def gone(name):
    return lambda said, out: os.remove(os.path.join(out, name))


def other(name):
    return lambda said, out: put(out, name, 'x')


def swap(said, out):   # a download whose part is another one than the list's
    e = next(e for e in said['components'] if e['name'] == 'vlc' and e.get('arch') == ['arm64'])
    e['manifestSha256'] = '0' * 64


def mac(*halves, old=False):   # a Mac program of so many halves in VLC's download, each made for that macOS, as compilers say it (old: as those before 2018 did)
    def one(v):
        n = v[0] << 16 | v[1] << 8
        command = struct.pack('<4I', 0x24, 16, n, n) if old else struct.pack('<6I', 0x32, 24, 1, n, n, 0)
        return struct.pack('<8I', 0xfeedfacf, 0, 0, 6, 2, 8 + len(command), 0, 0) + struct.pack('<2I', 0x1b, 8) + command
    made = [one(v) for v in halves]
    table = struct.pack('>2I', 0xcafebabe, len(made)) + b''.join(struct.pack('>5I', 0, 0, 4096 * (i + 1), len(m), 12) for i, m in enumerate(made))
    data = made[0] if len(made) == 1 else table + b''.join(b'\0' * (4096 * (i + 1) - (len(table) if not i else 4096 * i + len(made[i - 1]))) + m for i, m in enumerate(made))

    def edit(said, out):
        with zipfile.ZipFile(os.path.join(out, f'pushmpc-vlc-macos-{VER}.zip'), 'a') as z:
            z.writestr('helper', data)
    return edit


row('a whole release', '')
last = whole.version(OLDEST)
row('Mac programs for the oldest macOS and older', '', edit=mac((11, 0), last))
row('one half of a Mac program for a newer macOS', 'helper asks for macOS 26.0', edit=mac((11, 0), (26, 0)))
row('a Mac program for a newer macOS, said the old way', f'helper asks for macOS {last[0]}.{last[1] + 1}', edit=mac((last[0], last[1] + 1), old=True))
row('a part missing', 'capture (linux-arm64)', left=[('capture', 'linux-arm64')])
for s in whole.SYSTEMS:
    row(f'{s} alone', '', only=[s])
    part = next(n for n, place, _, _ in ROWS if s in place and n not in ('lists', 'setup'))
    row(f'{s}: a part missing', f'{part} ({s})', only=[s], left=[(part, s)])
for name, file, s in (('vlc', 'pushmpc_content.dll', 'windows-x64'), ('vlc', 'libpushmpc_gl_plugin.so', 'linux-arm64'), ('vlc', 'libpushmpc_macosx_plugin.dylib', 'macos'), ('mpv-engine', 'libpushmpc_engine_nvl.so', 'linux-x64'),
                      ('mpv-build', 'pmml_cli.exe', 'windows-arm64'), ('mpv-players', 'pushmpc-status.lua', 'linux-x64'), ('macos', 'iina/*.iinaplgz', 'macos'), ('linux-arm64', 'bundle.json', 'linux-arm64'), ('iina', 'main.js', None)):
    row(f'{name} without {file}', f'no {file}', only=s and [s], left=[(name, file)])
for name, file in (('setup', NAMES['kSetupBuildExe']), ('mpv-build', f'PushMPC-mpv-linux-x86_64-{VER}.AppImage'), ('kodi-addon', f'inputstream.pushmpc-{VER}-android-arm64-kodi22.zip'), ('iina', f'PushMPC-{VER}.iinaplgz')):
    row(f'no {file}', f'no {file}', left=[(name, file)])
row('a name of the list without its file', f'names PushMPC-filter-{VER}.zip, which is not there', edit=gone(f'PushMPC-filter-{VER}.zip'))
row('another file under a name of the list', 'is not the package the list names', edit=other(f'pushmpc-app-linux-x86_64-{VER}.tar.gz'))
row('a file nobody names', 'names it', edit=other('stray.bin'))
row('a part that is another one in the download', 'another one than the list of the release names', edit=swap)
row('a signature that is not the key\'s', 'not the release key', sig=True)
print(f'whole_test: {count} checks, {fail} failed')
sys.exit(1 if fail else 0)
