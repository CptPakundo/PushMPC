#!/usr/bin/env python3
"""Is a release whole? The finished packages against what they must hold (scripts/release-components.txt), before anything goes out.

  whole.py <folder> [--only <system>...] [--warn] [--signed]

<folder>: the files of a release. The parts are those its list names (release.json, or the packers' parts-<system>-<processor>.json before there is one);
each part's package must be the one its entry names (SHA-256), hold the files its row asks for and, file by file, what its own manifest.txt says. A download for people
must hold the same parts, the same way. No Mac program may ask for a newer macOS than the list says: the machine that built it may be newer than a
user's, and would start it all the same. Without --only also: every file for people is there, and no file that neither the list nor a row names.
--only: the parts and the download of these systems alone, as the job that packs them asks. --warn: say what is missing, but end with 0 (a run that
publishes nothing). --signed: release.json.sig is the release key's (app/updater/release-key.xml). Exit 1: not whole.
"""
import argparse, base64, fnmatch, hashlib, itertools, json, os, re, struct, sys, tarfile, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIST = 'scripts/release-components.txt'
MANIFEST = 'manifest.txt'
SYSTEMS = ('windows-x64', 'windows-arm64', 'linux-x64', 'linux-arm64', 'macos')   # schema/ci.json's, those a package is made for


def text(rel):
    with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
        return f.read()


def sha(data):
    return hashlib.sha256(data).hexdigest().upper()


def names():
    """what {...} stands for in a row: the product's names (schema/names.json) and the version"""
    out = {n['id']: n['value'] for g in json.loads(text('schema/names.json'))['groups'].values() for n in g if isinstance(n.get('value'), str)}
    return {**out, 'ver': text('packaging/version.txt').strip()}


def spread(word, known):
    """a word of a row: {kId} filled in, (a|b) one word each"""
    word = re.sub(r'\{(\w+)\}', lambda m: known[m[1]], word)
    halves = re.split(r'\(([^)]*)\)', word)
    return [''.join(x) for x in itertools.product(*(h.split('|') if i % 2 else [h] for i, h in enumerate(halves)))]


def rows():
    """(name, place, [file], [word]) of each row; place: ['file'], ['download'] or ['oldest'] with the file's names (the version), else the systems of the part"""
    known, out = names(), []
    for line in text(LIST).splitlines():
        words = line.split('#')[0].split()
        if not words:
            continue
        place = [words[1]] if words[1] in ('file', 'download', 'oldest') else [s for s in SYSTEMS if s == words[1] or s.startswith(words[1] + '-')]
        if not place or len(words) < 3:
            sys.exit(f'whole.py: {LIST}: no such place, or nothing asked for: {line}')
        own = place[0] in ('file', 'download', 'oldest')
        out.append((words[0], place, spread(words[2], known) if own else [], [w for x in words[3 if own else 2:] for w in spread(x, known)]))
    return out


def version(said):
    return tuple(int(x) for x in said.split('.'))


def macos_of(data):
    """the oldest macOS a Mac program or library runs on, (13, 3), the newest of its halves; None: it is none, or says nothing"""
    if data[:4] == b'\xca\xfe\xba\xbe':   # one for several processors: a table of where each lies
        starts = [struct.unpack_from('>I', data, 8 + 20 * i + 8)[0] for i in range(struct.unpack_from('>I', data, 4)[0])]
    else:
        starts = [0]
    found = []
    for at in starts:
        if data[at:at + 4] != b'\xcf\xfa\xed\xfe':
            continue
        here = at + 32
        for _ in range(struct.unpack_from('<I', data, at + 16)[0]):
            command, size = struct.unpack_from('<II', data, here)
            if command in (0x32, 0x24):   # LC_BUILD_VERSION, LC_VERSION_MIN_MACOSX
                v = struct.unpack_from('<I', data, here + (12 if command == 0x32 else 8))[0]
                found.append((v >> 16, v >> 8 & 255))
            here += size
    return max(found, default=None)


class Pack:
    """an archive, read once from front to back: {path below its one top folder: SHA-256 ('': a link)} of every file that is not empty, its manifests, and the macOS its programs ask for"""
    def __init__(self, path):
        found, lists, self.macos = {}, {}, {}
        for name, data in self.files(path):
            h, held = hashlib.sha256(), []
            while block := data and data.read(1 << 20):
                h.update(block)
                if name.endswith(MANIFEST) or held or block[:4] in (b'\xca\xfe\xba\xbe', b'\xcf\xfa\xed\xfe'):
                    held.append(block)
            name = name.replace('\\', '/').removeprefix('./')
            found[name] = h.hexdigest().upper() if data else ''
            if name.endswith(MANIFEST) and held:
                lists[name] = b''.join(held)
            elif held and (asks := macos_of(b''.join(held))):
                self.macos[name] = asks
        tops = {k.split('/')[0] for k in found}
        cut = len(min(tops)) + 1 if len(tops) == 1 and all('/' in k for k in found) else 0
        self.sha, self.lists = {k[cut:]: v for k, v in found.items()}, {k[cut:]: v for k, v in lists.items()}

    def newer(self, oldest):
        return [f"{name} asks for macOS {'.'.join(map(str, v))}, the oldest a Mac may have is {oldest}" for name, v in sorted(self.macos.items()) if v > version(oldest)]

    @staticmethod
    def files(path):
        if zipfile.is_zipfile(path):
            with zipfile.ZipFile(path) as z:
                yield from ((i.filename, z.open(i)) for i in z.infolist() if not i.is_dir() and i.file_size)
        else:
            with tarfile.open(path, 'r|*') as t:   # a stream: a packed one is never read twice
                yield from ((m.name, t.extractfile(m) if m.isfile() else None) for m in t if m.issym() or m.islnk() or (m.isfile() and m.size))

    def lacks(self, words, below=''):
        """the words no file of it (below a folder) answers; * stays in a folder"""
        there = [k[len(below):] for k in self.sha if k.startswith(below)]
        like = lambda w: re.compile('^' + '[^/]*'.join(re.escape(x) for x in w.split('*')) + '$')
        return [w for w in words if not any(like(w).match(k) for k in there)]

    def part(self, entry, below=''):
        """what is wrong with a part that lies here, by its own list"""
        said = self.lists.get(below + MANIFEST)
        if not said:
            return 'it is not there'
        if sha(said) != entry['manifestSha256'].upper():
            return 'it is another one than the list of the release names'
        for line in said.decode('utf-8-sig').splitlines():
            if line.startswith('file '):
                _, want, size, name = line.split(' ', 3)
                name = below + name.replace('\\', '/')
                if int(size) and self.sha.get(name) != want.upper():
                    return f'{name} is missing or another one'
        return ''


def signed(folder, listed, sig):
    """RSA-SHA256, PKCS#1 v1.5, over the list's bytes, by one of the two keys an updater knows"""
    if not os.path.isfile(os.path.join(folder, sig)):
        return False
    digest = bytes.fromhex('3031300d060960864801650304020105000420') + hashlib.sha256(listed).digest()
    with open(os.path.join(folder, sig), encoding='utf-8') as f:
        s = int.from_bytes(base64.b64decode(f.read()), 'big')
    for key in re.findall(r'<RSAKeyValue>.*?</RSAKeyValue>', text('app/updater/release-key.xml'), re.S)[:2]:
        n, e = (int.from_bytes(base64.b64decode(re.search(f'<{t}>([^<]+)', key)[1]), 'big') for t in ('Modulus', 'Exponent'))
        size = (n.bit_length() + 7) // 8
        if pow(s, e, n).to_bytes(size, 'big') == b'\x00\x01' + b'\xff' * (size - len(digest) - 3) + b'\x00' + digest:
            return True
    return False


def system(entry):
    os_ = (entry.get('os') or ['windows'])[0]
    return os_ if os_ == 'macos' else f"{os_}-{(entry.get('arch') or ['x64'])[0]}"


def check(folder, only, sig_too):
    bad, known, asked, there = [], names(), rows(), sorted(os.listdir(folder))
    want = only or list(SYSTEMS)
    at = lambda n: os.path.join(folder, n)
    listed = b''
    if known['kAssetReleaseJson'] in there:
        with open(at(known['kAssetReleaseJson']), 'rb') as f:
            listed = f.read()
        said = json.loads(listed.decode('utf-8-sig'))
        entries, more = said['components'], said.get('downloads') or []
    else:
        entries, more = [], []
        for n in fnmatch.filter(there, 'parts-*-*.json'):
            with open(at(n), encoding='utf-8') as f:
                entries += json.load(f)['parts']
        if not only:
            bad.append(f"{known['kAssetReleaseJson']}: the release has no list")
    oldest = next(words[0] for _, place, words, _ in asked if place == ['oldest'])
    asked = [r for r in asked if r[1] != ['oldest']]
    ours = {}   # (part, system) -> its entry
    for e in entries:
        ours[e['name'], system(e)] = e
        if system(e) not in want:
            continue
        name = f"{e['name']} ({system(e)})"
        if e['url'] not in there:
            bad.append(f"{name}: the list names {e['url']}, which is not there")
            continue
        with open(at(e['url']), 'rb') as f:
            if sha(f.read()) != e['sha256'].upper():
                bad.append(f"{name}: {e['url']} is not the package the list names")
                continue
        pack = Pack(at(e['url']))
        if why := pack.part(e):
            bad.append(f"{name}: {e['url']}: {why}")
        lacks = pack.lacks([w for n, place, _, words in asked if n == e['name'] and system(e) in place for w in words])
        bad += [f'{name}: no {w} in {e["url"]}' for w in lacks] + [f'{name}: {x}' for x in pack.newer(oldest)]
    bad += [f'{n} ({s}): the release has no such part' for n, s in dict.fromkeys((n, s) for n, place, _, _ in asked for s in place) if s in want and (n, s) not in ours]
    known_files = {e['url'] for e in entries}
    for e in more:   # the downloads the list names beside the parts
        known_files.add(e['url'])
        if only:
            continue
        if e['url'] not in there:
            bad.append(f"the list names {e['url']}, which is not there")
            continue
        with open(at(e['url']), 'rb') as f:
            if sha(f.read()) != e['sha256'].upper():
                bad.append(f"{e['url']} is not the file the list names")
    for n, place, files, words in asked:
        known_files.update(files)
        for f in files if n in want or not only and place == ['file'] else []:
            if f not in there:
                bad.append(f'{n}: no {f}')
                continue
            pack = Pack(at(f)) if words else None
            bad += [f'{n}: {x}' for x in ([f'no {w} in {f}' for w in pack.lacks(words)] + pack.newer(oldest) if pack else [])]
            for (part, s), e in ours.items() if place == ['download'] else []:   # a Windows part of one processor is a package apart (pm_install.ps1 Get-StageDir)
                if s == n and not (s.startswith('windows') and e.get('arch')) and (why := pack.part(e, e['folder'] + '/')):
                    bad.append(f'{part} ({s}) in {f}: {why}')
    if not only:
        bad += [f'{f}: neither the list of the release nor {LIST} names it' for f in there if f not in known_files]
    if sig_too and not signed(folder, listed, known['kAssetReleaseSig']):
        bad.append(f"{known['kAssetReleaseSig']}: not the release key's signature of this list")
    return bad, len(entries)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder')
    ap.add_argument('--only', nargs='+', choices=SYSTEMS)
    ap.add_argument('--warn', action='store_true')
    ap.add_argument('--signed', action='store_true')
    a = ap.parse_args()
    bad, count = check(a.folder, a.only, a.signed)
    of = ', '.join(a.only) if a.only else 'the release'
    for b in bad:
        print(f"::{'warning' if a.warn else 'error'} title=Not whole::{b}")
    print(f'whole.py: {of}: {count} parts, {len(bad)} missing or wrong')
    if bad and os.environ.get('GITHUB_STEP_SUMMARY'):
        with open(os.environ['GITHUB_STEP_SUMMARY'], 'a', encoding='utf-8') as f:
            f.write(f'## Not whole: {of}\n\n' + ''.join(f'- {b}\n' for b in bad))
    sys.exit(1 if bad and not a.warn else 0)
