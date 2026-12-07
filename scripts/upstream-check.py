"""upstream-check.py: one report of every pinned component against its upstream.

Reads every scripts/*pin*.json and its "upstream" list. One rule for every entry, no per-component code:
  pinned   "<file>#<JSON pointer>" or "<JSON pointer>" (this file); RFC 6901 (~1 = "/"). pinnedPattern (optional): a regex
           whose group v takes the version out of the pointed value (e.g. a URL).
  git      a git URL. With pattern: the tags (git ls-remote --tags --refs, once per URL) whose name matches; group v is the
           version. With ref (e.g. HEAD): a commit pin, compared with that ref's commit.
  feed     a URL whose text lists the versions (NuGet index, PyPI simple index, a directory listing); pattern over the text.
  none     a reason why nothing can be checked (shown, never "ok").
  hold     (optional) why the pin stays where it is; the row still shows "behind".
  releasesOnly (optional, GitHub) only tags with a published release count (packages); newer bare tags go in the note.
Pre-releases: GitHub's own flag (one `gh release list` per GitHub repository), else a name rule (a/b/rc/dev/alpha/beta/
  pre/preview/experimental); a pre-release sorts below its release.
States: ok | behind | hold (behind with a reason) | moved (commit pin, the ref has moved) | pin-not-found (the pinned value
is not in the upstream list: the check itself is wrong) | error (network) | n/a (no upstream to check).
Usage: py -3 -I -B scripts/upstream-check.py [--scripts <dir>] [--out <file.md>] [--json <file.json>]
"""
import argparse, glob, json, os, re, subprocess, sys, urllib.request

ENV = dict(os.environ, GIT_TERMINAL_PROMPT='0', GCM_INTERACTIVE='Never', GIT_ASKPASS='echo')
NOWIN = 0x08000000 if os.name == 'nt' else 0   # CREATE_NO_WINDOW: nothing pops up
PRE = re.compile(r'(?i)(?:^|[\d.\-_])(a|b|rc|dev|alpha|beta|pre|preview|experimental)\.?\d*(?:$|[\-_.])')
_cache = {}


def run(args):
    r = subprocess.run(args, capture_output=True, text=True, env=ENV, timeout=90, creationflags=NOWIN)
    if r.returncode: raise RuntimeError((r.stderr or r.stdout).strip()[:200])
    return r.stdout


def cached(key, fn):
    if key not in _cache:
        try: _cache[key] = (fn(), None)
        except Exception as e: _cache[key] = (None, str(e) or type(e).__name__)
    return _cache[key]


def resolve(scripts, here, spec):
    f, _, ptr = spec.rpartition('#') if '#' in spec else ('', '', spec)
    node = json.load(open(os.path.join(scripts, f) if f else here, encoding='utf-8'))
    for p in ptr.split('/')[1:]:
        p = p.replace('~1', '/').replace('~0', '~')
        node = node[int(p)] if isinstance(node, list) else node[p]
    return str(node)


def vkey(v):
    """Numeric tuple; a pre-release sorts below its release (82rc1 < 82)."""
    ints = lambda t: tuple(int(x) for x in re.findall(r'\d+', t))
    m = PRE.search(v)
    pad = lambda t: (t + (0,) * 6)[:6]   # 3 == 3.0.0, so mixed lengths order right
    return pad(ints(v[:m.start(1)])) + (0,) + ints(v[m.start(1):]) if m else pad(ints(v)) + (1,)


def gh_prerelease(url):
    m = re.match(r'https://github\.com/([^/]+/[^/.]+)', url)
    if not m: return {}
    out, _ = cached('gh:' + m[1], lambda: run(['gh', 'release', 'list', '-R', m[1], '--limit', '200', '--json', 'tagName,isPrerelease']))
    return {r['tagName']: r['isPrerelease'] for r in json.loads(out)} if out else {}


def candidates(u):
    """[(name, version, is_prerelease)] for a git or feed entry."""
    pat = re.compile(u['pattern'])
    if 'git' in u:
        out, err = cached('tags:' + u['git'], lambda: run(['git', 'ls-remote', '--tags', '--refs', u['git']]))
        if err: raise RuntimeError(err)
        flags = gh_prerelease(u['git'])
        names = [l.split('refs/tags/', 1)[1] for l in out.splitlines() if 'refs/tags/' in l]
        hits = [(n, m['v']) for n in names for m in [pat.fullmatch(n)] if m]
        rows = [(n, v, flags.get(n, bool(PRE.search(v)))) for n, v in hits]
        return [r for r in rows if r[0] in flags] if u.get('releasesOnly') else rows
    text, err = cached('feed:' + u['feed'], lambda: urllib.request.urlopen(urllib.request.Request(u['feed'], headers={'User-Agent': 'upstream-check'}), timeout=60).read().decode('utf-8', 'replace'))
    if err: raise RuntimeError(err)
    vs = {m['v'] for m in pat.finditer(text)}
    return [(v, v, bool(PRE.search(v))) for v in vs]


def check(scripts, here, u):
    row = {'name': u['name'], 'pinned': '', 'newest': '', 'newestPre': '', 'state': '', 'note': u.get('hold') or u.get('none') or u.get('note', '')}
    try:
        if 'none' in u:
            row['pinned'] = resolve(scripts, here, u['pinned']) if 'pinned' in u else ''
            row['state'] = 'n/a'; return row
        pv = resolve(scripts, here, u['pinned'])
        if 'pinnedPattern' in u: pv = re.search(u['pinnedPattern'], pv)['v']
        row['pinned'] = pv
        if 'ref' in u:   # a commit pin
            out, err = cached('ref:' + u['git'] + u['ref'], lambda: run(['git', 'ls-remote', u['git'], u['ref']]))
            if err: raise RuntimeError(err)
            head = out.split()[0]
            row['newest'] = head[:12]; row['pinned'] = pv[:12]
            row['state'] = 'ok' if head == pv else ('hold' if u.get('hold') else 'moved'); return row
        c = candidates(u)
        if u.get('releasesOnly'):   # a newer bare tag (no release with packages yet) is reported, not taken
            tags = candidates(dict(u, releasesOnly=False))
            newer = [t for t in tags if t not in c and vkey(t[1]) > vkey(pv)]
            if newer: row['note'] = 'newer tag without a release: ' + max(newer, key=lambda x: vkey(x[1]))[0]
        if not any(v == pv or n == pv for n, v, _ in c):
            row['state'] = 'pin-not-found'; return row
        stable = [x for x in c if not x[2]]; pre = [x for x in c if x[2]]
        best = max(stable, key=lambda x: vkey(x[1]), default=None)
        bpre = max(pre, key=lambda x: vkey(x[1]), default=None)
        row['newest'] = best[1] if best else ''
        if bpre and (not best or vkey(bpre[1]) > vkey(best[1])): row['newestPre'] = bpre[1]
        behind = best is not None and vkey(best[1]) > vkey(pv)
        row['state'] = ('hold' if u.get('hold') else 'behind') if behind else 'ok'
    except Exception as e:
        row['state'] = 'error'; row['note'] = str(e)[:160]
    return row


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--scripts', default=os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument('--out'); ap.add_argument('--json')
    a = ap.parse_args()
    rows = []
    for f in sorted(glob.glob(os.path.join(a.scripts, '*pin*.json'))):
        ups = json.load(open(f, encoding='utf-8')).get('upstream')
        if not ups:
            rows.append({'file': os.path.basename(f), 'name': '-', 'pinned': '', 'newest': '', 'newestPre': '', 'state': 'no-upstream', 'note': 'no "upstream" described'}); continue
        for u in ups: rows.append(dict(file=os.path.basename(f), **check(a.scripts, f, u)))
    lines = ['| file | component | pinned | newest release | newest pre-release | state | note |', '|---|---|---|---|---|---|---|']
    lines += ['| %s | %s | %s | %s | %s | %s | %s |' % (r['file'], r['name'], r['pinned'], r['newest'], r['newestPre'], r['state'], r['note'].replace('|', '/')) for r in rows]
    text = '\n'.join(lines) + '\n'
    sys.stdout.write(text)
    if a.out: open(a.out, 'w', encoding='utf-8', newline='\n').write(text)
    if a.json: open(a.json, 'w', encoding='utf-8', newline='\n').write(json.dumps(rows, indent=1) + '\n')
    return 1 if any(r['state'] in ('error', 'pin-not-found', 'no-upstream') for r in rows) else 0


if __name__ == '__main__':
    sys.exit(main())
