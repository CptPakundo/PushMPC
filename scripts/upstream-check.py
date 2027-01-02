"""upstream-check.py: one report of every pinned component against its maker's newest version.

Reads every scripts/*pin*.json, engines/gpu/gpu-pins.json and routes/browser/flyhigh-pin.json and its "upstream" list: the same entries, pages and rules as the user's PC (logic/components/discover.h, where feed,
form, pattern and tag are described; tests/data/upstream.json holds both readers to one answer). Besides them an entry has
  pinned   "<file>#<JSON pointer>" or "<JSON pointer>" (this file); RFC 6901 (~1 = "/"). "<file>" alone, no pointer: its text, read by
           pinnedPattern. A file is named from scripts/. pinnedPattern (optional with a pointer): a regex
           whose group v takes the version out of the pointed value (e.g. a URL). A pinned tag counts as its version.
  none     a reason why nothing can be checked (shown, never "ok").
  hold     (optional) why the pin stays where it is; the row still shows "behind".
States: ok | behind | hold (behind with a reason) | moved (commit pin, the newest is another) | pin-not-found (the pinned value
is not on its page: the check itself is wrong) | error (no answer, or not the one expected) | n/a (no page to check).
Usage: py -3 -I -B scripts/upstream-check.py [--scripts <dir>] [--out <file.md>] [--json <file.json>]
       --check              the rows and named cases of tests/data/upstream.json, no network: exit 1 = this reader finds another version there
       --record [--whole <file>]   asks the pages of every component row anew and stores what the readers use of them (--whole: there all of it)
GITHUB_TOKEN, if set, goes to api.github.com (without it GitHub answers 60 questions an hour).
"""
import argparse, glob, json, os, re, sys, urllib.error, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, 'tests', 'data', 'upstream.json')
PRE = set(re.search(r'kPreWords = "([a-z|]+)"', open(os.path.join(ROOT, 'logic', 'components', 'discover.h'), encoding='utf-8').read())[1].split('|'))
_pages = {}


def ask(url):
    """(status, text), each page once; 0 = no answer"""
    if url not in _pages:
        head = {'User-Agent': 'upstream-check'}
        if url.startswith('https://api.github.com/') and os.environ.get('GITHUB_TOKEN'): head['Authorization'] = 'Bearer ' + os.environ['GITHUB_TOKEN']
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=head), timeout=60) as r: _pages[url] = r.status, r.read().decode('utf-8', 'replace')
        except urllib.error.HTTPError as e: _pages[url] = e.code, e.read().decode('utf-8', 'replace')
        except OSError as e: _pages[url] = 0, str(e)
    return _pages[url]


def resolve(scripts, here, spec):
    if '#' not in spec and not spec.startswith('/'): return open(os.path.join(scripts, spec), encoding='utf-8').read()
    f, _, ptr = spec.rpartition('#') if '#' in spec else ('', '', spec)
    node = json.load(open(os.path.join(scripts, f) if f else here, encoding='utf-8'))
    for p in ptr.split('/')[1:]:
        p = p.replace('~1', '/').replace('~0', '~')
        node = node[int(p)] if isinstance(node, list) else node[p]
    return str(node)


def order(v):
    """discover.h OrderOf: the leading numbers, before release < release < with a word behind it, that word, its numbers"""
    m = re.match(r'\D*(\d+(?:\.\d+)*)?(.*)', v, re.S)
    lead = [int(x) for x in (m[1] or '').split('.') if x]
    while lead and not lead[-1]: lead.pop()
    words = [w.lower() for w in re.findall('[A-Za-z]+', m[2])]
    return lead, 0 if PRE & set(words) else 2 if m[2] else 1, ''.join(w + ' ' for w in words), [int(x) for x in re.findall(r'\d+', m[2])]


def fill(u, text, v=''):
    return text.replace('{tag}', u.get('tag', '{v}')).replace('{v}', v).replace('{repoId}', str(u.get('repoId', '')))


def links(text):
    """[(file name, link)] of a package index, without those the maker took back"""
    found = [(a, re.search(r'href="([^"]*)"', a)) for a in re.findall(r'<a [^>]*>', text)]
    return [(h[1].split('#')[0].rsplit('/', 1)[-1], a) for a, h in found if h and 'data-yanked' not in a]


def versions(u, status, text):
    """[(version, tag, is a pre-release)], the newest first"""
    if status != 200: raise RuntimeError('no answer' if not status else f'answered {status}')
    pat, form, out = re.compile(u.get('pattern', '')), u['form'], {}
    add = lambda v, tag=None, pre=False: out.__setitem__(v, (v, tag or fill(u, '{tag}', v), pre or order(v)[1] == 0))
    wrong = RuntimeError('answered with something else than its list of versions')
    if form == 'text':
        for m in pat.finditer(text): add(m['v'])
    elif form == 'links':
        if not links(text): raise wrong
        for m in filter(None, (pat.search(n) for n, _ in links(text))): add(m['v'])
    else:
        try: page = json.loads(text)
        except ValueError: raise wrong from None
        if form == 'commit':
            if not isinstance(page, dict) or not page.get('sha'): raise wrong
            return [(page['sha'], page['sha'], False)]
        key = {'releases': 'tag_name', 'tags': 'ref'}.get(form)
        if not key or not isinstance(page, list) or any(not r.get(key) for r in page): raise wrong
        for r in page:
            tag = r[key].removeprefix('refs/tags/'); m = pat.fullmatch(tag)
            if m and not r.get('draft'): add(m['v'], tag, bool(r.get('prerelease')))
    if not out: raise RuntimeError('lists no version of this part') if form != 'text' else wrong
    return sorted(out.values(), key=lambda x: order(x[0]), reverse=True)


def check(scripts, here, u):
    row = {'name': u['name'], 'pinned': '', 'newest': '', 'newestPre': '', 'state': '', 'note': u.get('hold') or u.get('none') or u.get('note', '')}
    try:
        if 'none' in u:
            row['pinned'] = resolve(scripts, here, u['pinned']) if 'pinned' in u else ''
            row['state'] = 'n/a'; return row
        pv = resolve(scripts, here, u['pinned'])
        if 'pinnedPattern' in u: pv = re.search(u['pinnedPattern'], pv)['v']
        row['pinned'] = pv
        c = versions(u, *ask(fill(u, u['feed'])))
        if u['form'] == 'commit':
            row['newest'] = c[0][0][:12]; row['pinned'] = pv[:12]
            row['state'] = 'ok' if c[0][0] == pv else 'hold' if u.get('hold') else 'moved'; return row
        best = next((x for x in c if not x[2]), None); pre = next((x for x in c if x[2]), None)
        row['newest'] = best[0] if best else ''
        if pre and (not best or order(pre[0]) > order(best[0])): row['newestPre'] = pre[0]
        at = next((v for v, tag, _ in c if pv in (v, tag)), None)
        if at is None: row['state'] = 'pin-not-found'; return row
        row['state'] = 'ok' if not best or order(best[0]) <= order(at) else 'hold' if u.get('hold') else 'behind'
    except Exception as e:
        row['state'] = 'error'; row['note'] = str(e)[:160]
    return row


def entries(scripts):
    for f in sorted(set(glob.glob(os.path.join(scripts, '*pin*.json'))) - {os.path.join(scripts, 'pins.json')}) + [f for p in (('engines', 'gpu', 'gpu-pins.json'), ('routes', 'browser', 'flyhigh-pin.json')) for f in glob.glob(os.path.join(scripts, '..', *p))]: yield f, json.load(open(f, encoding='utf-8')).get('upstream')


def trim(u, text, keep):
    """what the readers use of a page: its newest versions and the pinned ones (keep), the named fields; a short page as it is"""
    if len(text) < 4096: return text
    form, pat = u['form'], re.compile(u.get('pattern', ''))
    if form == 'text': return '\n'.join(m[0] for m in pat.finditer(text))
    def new():   # the three newest releases, the newest pre-release, the pinned one
        c = versions(u, 200, text)
        return [x for x in c if x in [r for r in c if not r[2]][:3] + [r for r in c if r[2]][:1] or x[0] in keep]
    if form == 'links':
        top = {v for v, _, _ in new()}
        return '\n'.join(re.sub(r'\s(?!href=)[\w-]+="[^"]*"', '', a) + n + '</a>' for n, a in links(text) if pat.search(n) and pat.search(n)['v'] in top)
    page = json.loads(text); part = lambda o, *keys: {k: o[k] for k in keys if k in o}
    if form == 'tree': return json.dumps({'tree': [part(x, 'path', 'type', 'sha') for x in page['tree'] if x['type'] == 'blob']})
    if form == 'commit': return json.dumps({'sha': page['sha'], 'siblings': [part(s, 'rfilename', 'blobId', 'lfs') for s in page.get('siblings', [])]})
    top = {t for _, t, _ in new()}
    if form == 'tags': return json.dumps([part(r, 'ref') for r in page if r['ref'].removeprefix('refs/tags/') in top])
    return json.dumps([dict(part(r, 'tag_name', 'draft', 'prerelease'), assets=[part(a, 'name', 'digest', 'browser_download_url') for a in r['assets']]) for r in page if r['tag_name'] in top])


def lines(data):
    """one line per row, case and answer"""
    def block(x):
        if isinstance(x, dict): return '{\n' + ',\n'.join('  %s: %s' % (json.dumps(k), json.dumps(v)) for k, v in x.items()) + '\n }'
        return '[\n' + ',\n'.join('  ' + json.dumps(v) for v in x) + '\n ]' if isinstance(x, list) else json.dumps(x)
    return '{\n' + ',\n'.join(' %s: %s' % (json.dumps(k), block(v)) for k, v in data.items()) + '\n}\n'


def record(scripts, whole):
    data = json.load(open(DATA, encoding='utf-8')); short, full = {}, {}
    for f, ups in entries(scripts):
        for u in (u for u in ups or [] if u.get('rows') and 'feed' in u):
            r = check(scripts, f, u); pv = resolve(scripts, f, u['pinned']); pv = re.search(u['pinnedPattern'], pv)['v'] if 'pinnedPattern' in u else pv
            page = fill(u, u['feed']); status, text = ask(page); c = versions(u, status, text); at = next((v for v, tag, _ in c if pv in (v, tag)), pv)
            full[page] = {'status': status, 'body': text}; short[page] = {'status': status, 'body': trim(u, text, {at})}
            for v in {at, next(v for v, _, pre in c if not pre)} if 'digests' in u else ():
                url = fill(u, u['digests']['feed'], v); status, text = ask(url)
                full[url] = {'status': status, 'body': text}; short[url] = {'status': status, 'body': trim(u['digests'], text, set())}
            print(r['name'], r['newest'], r['newestPre'], r['state'], r['note'][:60])
    for file, answers in ((DATA, short), (whole, full)):
        if file: open(file, 'w', encoding='utf-8', newline='\n').write(lines(dict(data, answers=answers)))


def selfcheck(scripts, file):
    data = json.load(open(file, encoding='utf-8')); bad = n = 0
    _pages.update({k: (a['status'], a['body']) for k, a in data['answers'].items()})
    def same(label, u, status, text, want):
        nonlocal bad, n; n += 1
        try:
            c = versions(u, status, text); best = next((x for x in c if not x[2]), None); pre = next((x for x in c if x[2]), None)
            got = [best[0] if best else '', pre[0] if pre and (not best or order(pre[0]) > order(best[0])) else '']
        except RuntimeError as e: got = ['', '']
        if got != want: bad += 1; print(f'FAIL {label}: got {got}, want {want}')
    for f, ups in entries(scripts):
        for u in ups or []:
            for row in u.get('rows', []):
                want = data['rows'].get(row)
                if want is None: bad += 1; print(f'FAIL {row}: no version to expect in {os.path.basename(file)}'); continue
                if 'none' in u: same(row, dict(u, form='none'), 0, '', want); continue
                same(row, u, *_pages.get(fill(u, u['feed']), (0, '')), want)
    for c in data['cases']: same(c['label'], c['entry'], c['status'], c['body'], [c.get('newest', ''), c.get('pre', '')])
    print(f'upstream_check: {n} checks passed' if not bad else f'upstream_check: {bad} of {n} FAILED')
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--scripts', default=os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument('--out'); ap.add_argument('--json')
    ap.add_argument('--check', nargs='?', const=DATA); ap.add_argument('--record', action='store_true'); ap.add_argument('--whole')
    a = ap.parse_args()
    if a.check: return selfcheck(a.scripts, a.check)
    if a.record: return record(a.scripts, a.whole)
    rows = []
    for f, ups in entries(a.scripts):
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
