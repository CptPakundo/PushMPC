# CI proof from the real workflow files (one map: schema/ci.json through schema/ci.js). Two uses:
#   ci-proof.py --root <tree> [--update]     (checks.yml's linux job; rounds run it before a commit)
#       lint: a push may carry only branches ['**'], a pull_request no branch filter; a workflow's token reads, and only the jobs of ci.json "writes" ask
#       for more; a called workflow asks for no more than the job that calls it has (GitHub starts neither then); no checkout leaves the token in the
#       folder; an action of others than GitHub (actions/*, by their version) stands at a commit; every job's curl finds .github/curl/.curlrc; then which jobs each change set below
#       starts on every ref of scripts/ci/sim-table.txt (tag:<name> = a tag push: GitHub skips paths there), the jobs' `if`
#       and needs evaluated, pick steps answered by schema/ci.js itself. rc 1 on a finding or a row that differs from the
#       table (--update writes the table)
#   ci-proof.py equal <old tree> <new tree>
#       jobs and keys equal except `on` (generated) and run values moved to exactly `. ./scripts/ci/<file>` whose text is the
#       old run text byte for byte; lines per workflow (OVER above 800) and the CI line total; rc 1 on any DIFF
import sys, os, re, glob, json, itertools, argparse, subprocess, yaml

SETS = {'logic-only': ['logic/auto/policy.h'], 'route-vlc-only': ['routes/vlc/src/pushmpc_vlc.c'],
        'route-mpv-only': ['routes/mpv/scripts/pushmpc.lua'], 'schema-only': ['schema/settings.json'],
        'engine-only': ['engine/src/PushCoreGpu.cpp'], 'docs-only': ['docs/guide.md', 'README.md'],
        'workflow-only': ['.github/workflows/vsplugin.yml'], 'app-nested': ['app/ui/pages/main.js'], 'platform-only': ['platform/os/os.h']}
RUN = re.compile(r'\. \./(scripts/ci/[A-Za-z0-9_./-]+)')

def gh(g):  # GitHub filter pattern: * stays in a folder, ** crosses
    return re.compile('^' + re.escape(g).replace(r'\*\*/', '(?:.*/)?').replace(r'\*\*', '.*').replace(r'\*', '[^/]*') + '$')
def workflows(tree): return sorted(glob.glob(os.path.join(tree, '.github/workflows/*.yml')))
def load(f): return yaml.safe_load(open(f, encoding='utf-8'))

def triggered(on, files, tag, ref):
    if not isinstance(on, dict) or 'push' not in on: return False
    p = on['push'] or {}
    if tag: return any(gh(t).match(ref) for t in p['tags']) if 'tags' in p else 'branches' not in p
    if 'branches' in p and not any(gh(b).match(ref) for b in p['branches']): return False
    if 'branches' not in p and 'tags' in p: return False   # tags only: no branch push
    return 'paths' not in p or any(gh(g).match(f) for g in p['paths'] for f in files)

def run_text(tree, s):   # a run of exactly `. ./scripts/ci/<file>` is that file's text (what the shell runs)
    r = s.get('run', ''); m = RUN.fullmatch(r.strip())
    return open(os.path.join(tree, m[1]), encoding='utf-8').read() if m else r

def pick(tree, wf, job, files):   # the pick step answered by the real module (tag: no files = unknown base = every group)
    if 'schema/ci.js pick' not in ' '.join(run_text(tree, s) for s in job.get('steps', [])): return None
    env = {k: v for k, v in os.environ.items() if k not in ('PUSH_BEFORE', 'PR_BASE', 'GITHUB_OUTPUT', 'GITHUB_EVENT_NAME')}
    r = subprocess.run(['node', os.path.join(tree, 'schema/ci.js'), 'pick', wf] + (files or []), capture_output=True, text=True,
                       env=env, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    if r.returncode: raise SystemExit('pick failed: ' + r.stderr)
    return dict(l.split('=') for l in r.stdout.split())

def evaluate(expr, ctx, nr):
    e = str(expr).strip()
    if e.startswith('${{'): e = e[3:-2].strip()
    status = bool(re.search(r'\b(cancelled|always|success|failure)\(', e))
    e = e.replace('needs.*.result', '_results')   # every job it waits for, as a list
    e = re.sub(r"\b((?:github|inputs|needs|vars|env)(?:\.[A-Za-z0-9_-]+)+)", lambda m: f"_c({m[1]!r})", e)
    e = re.sub(r'!(?!=)', ' not ', e.replace('&&', ' and ').replace('||', ' or '))
    e = re.sub(r"(?<!')\btrue\b(?!')", 'True', e); e = re.sub(r"(?<!')\bfalse\b(?!')", 'False', e)
    env = {'_c': ctx, 'cancelled': lambda: False, 'always': lambda: True, 'success': lambda: all(v == 'success' for v in nr.values()),
           'failure': lambda: False, '_results': list(nr.values()), 'contains': lambda a, b: b in a if isinstance(a, list) else str(b) in str(a), 'format': lambda f, *a: f.format(*a),
           'startsWith': lambda a, b: str(a).startswith(str(b))}
    return eval(e, env), status

def started(tree, wf, d, files, tag, ref):
    J = d['jobs']; res = {}; outs = {}
    gctx = {'event_name': 'push', 'workflow': d.get('name', wf), 'ref': ('refs/tags/' if tag else 'refs/heads/') + ref,
            'ref_name': ref, 'ref_type': 'tag' if tag else 'branch'}
    def run(j):
        if j in res: return res[j]
        needs = J[j].get('needs', []); needs = [needs] if isinstance(needs, str) else needs
        nr = {n: run(n) for n in needs}
        def ctx(path):
            p = path.split('.')
            if p[0] == 'github': return gctx.get(p[1], '')
            if p[0] == 'needs' and p[2] == 'result': return nr.get(p[1], 'skipped')
            if p[0] == 'needs' and p[2] == 'outputs': return (outs.get(p[1]) or {}).get(p[3], '')
            return ''
        ok = all(v == 'success' for v in nr.values())
        if J[j].get('if') is not None:
            v, status = evaluate(J[j]['if'], ctx, nr); ok = bool(v) and (status or ok)
        res[j] = 'success' if ok else 'skipped'
        if ok and (o := pick(tree, wf, J[j], files)) is not None: outs[j] = o
        return res[j]
    for j in J: run(j)
    return [j for j in J if res[j] == 'success']

def rows(tree, refs):
    out, loaded = [], [(os.path.basename(f)[:-4], load(f)) for f in workflows(tree)]
    for r in refs:
        tag = r.startswith('tag:'); ref = r[4:] if tag else r
        for s, files in ({'tag-push': None} if tag else SETS).items():
            jobs = [f'{wf}/{j}' for wf, d in loaded if triggered(d.get('on', d.get(True)), files, tag, ref) for j in started(tree, wf, d, files, tag, ref)]
            out.append(f'{r} {s}: {len(jobs)} jobs: {" ".join(jobs) or "-"}')
    return out

def lint(tree):
    bad = 0
    for f in workflows(tree):
        on = load(f); on = on.get('on', on.get(True)) if isinstance(on, dict) else None
        for ev in ('push', 'pull_request'):
            b = on.get(ev) if isinstance(on, dict) else None
            if not isinstance(b, dict): continue
            ok = 'branches-ignore' not in b and ('branches' not in b if ev == 'pull_request' else b.get('branches', ['**']) == ['**'])
            if not ok: print(f'LINT branch trigger: {os.path.basename(f)} {ev}'); bad += 1
    return bad + rights(tree) + curls(tree)

def curls(tree):
    bad = []
    for f in workflows(tree):
        d = load(f)
        for j, job in d['jobs'].items():
            steps = job.get('steps', []); own = [s.get('with') or {} for s in steps if s.get('uses', '').startswith('actions/checkout@') and 'repository' not in (s.get('with') or {})]
            if not own: continue   # nothing of ours is there
            at = (own[0]['path'] + '/' if 'path' in own[0] else '') + '.github/curl'
            if 'container' in job: ok = any(s.get('run', '').strip() == f'echo "CURL_HOME=$GITHUB_WORKSPACE/{at}" >> "$GITHUB_ENV"' for s in steps)
            else: ok = {**(d.get('env') or {}), **(job.get('env') or {})}.get('CURL_HOME') == '${{ github.workspace }}/' + at
            if not ok: bad.append(f'{os.path.basename(f)[:-4]}/{j}: CURL_HOME does not name {at}' + (' in a step (a container: the folder has another name there)' if 'container' in job else ''))
    for b in bad: print(f'LINT curl: {b}')
    return len(bad)

def rights(tree):
    bad, may, D = [], {k: v for k, v in json.load(open(os.path.join(tree, 'schema/ci.json'), encoding='utf-8'))['writes'].items() if k != 'note'}, {os.path.basename(f)[:-4]: load(f) for f in workflows(tree)}
    asks = lambda p: {s: r for s, r in (p or {}).items() if r != 'none'} if isinstance(p or {}, dict) else {'everything': p}
    own = lambda wf, j: asks(j['permissions'] if 'permissions' in j else D[wf].get('permissions'))
    writes = lambda p: sorted(s for s, r in p.items() if 'write' in r)
    steps = [(f'{wf}/{j}', s) for wf, d in D.items() for j, job in d['jobs'].items() for s in job.get('steps', [])]
    for f in glob.glob(os.path.join(tree, '.github/actions/*/action.yml')): steps += [(os.path.basename(os.path.dirname(f)), s) for s in load(f)['runs'].get('steps', [])]
    for wf, d in D.items():
        if 'permissions' not in d or writes(asks(d['permissions'])): bad.append(f'{wf}: its token must be said to read alone at the top (permissions: contents: read)')
        for j, job in d['jobs'].items():
            if writes(own(wf, job) if 'permissions' in job else {}) != sorted(may.get(f'{wf}/{j}', [])): bad.append(f'{wf}/{j}: writes {writes(own(wf, job))}, ci.json writes says {sorted(may.get(f"{wf}/{j}", []))}')
            to = re.fullmatch(r'\./\.github/workflows/(.+)\.yml', job.get('uses', ''))
            if to: bad += [f'{wf}/{j}: {to[1]}/{k} asks for {s}: {r}, its caller has less' for k, c in D[to[1]]['jobs'].items() for s, r in own(to[1], c).items() if own(wf, job).get(s) not in (r, 'write')]
    bad += [f'ci.json writes: no job {k}' for k in may if k.split('/')[1] not in D.get(k.split('/')[0], {}).get('jobs', {})]
    for at, s in steps:
        u = s.get('uses', '')
        if u.startswith('actions/checkout@') and (s.get('with') or {}).get('persist-credentials') is not False: bad.append(f'{at}: its checkout keeps the token (persist-credentials: false)')
        if u and not u.startswith(('./', 'actions/')) and not re.search(r'@[0-9a-f]{40}$', u): bad.append(f'{at}: {u} stands at no commit')
    for b in bad: print(f'LINT rights: {b}')
    return len(bad)

def ci_lines(t):
    fs = glob.glob(os.path.join(t, '.github/**/*'), recursive=True) + glob.glob(os.path.join(t, 'scripts/ci/**/*'), recursive=True)
    return sum(open(f, 'rb').read().count(b'\n') for f in fs + [os.path.join(t, 'schema/ci.js'), os.path.join(t, 'schema/ci.json')] if os.path.isfile(f))

def equal(old, new):
    bad = moved = 0
    for f in workflows(new):
        n = os.path.basename(f); A = load(os.path.join(old, '.github/workflows', n)); B = load(f)
        for k in set(A) | set(B):
            if k not in ('on', True, 'jobs') and A.get(k) != B.get(k): print(f'DIFF {n} top key {k}'); bad += 1
        if list(A['jobs']) != list(B['jobs']): print(f'DIFF {n} job list'); bad += 1; continue
        for j in A['jobs']:
            ja, jb = dict(A['jobs'][j]), dict(B['jobs'][j]); sa, sb = ja.pop('steps', []), jb.pop('steps', [])
            if ja != jb: print(f'DIFF {n}/{j} job keys'); bad += 1
            if len(sa) != len(sb): print(f'DIFF {n}/{j} step count'); bad += 1; continue
            for i, (x, y) in enumerate(zip(sa, sb)):
                if x == y: continue
                xr, yr = dict(x), dict(y); ra, rb = xr.pop('run', None), yr.pop('run', None); m = RUN.fullmatch(rb or '')
                if xr != yr or not m: print(f'DIFF {n}/{j}/{i} step keys or run line'); bad += 1; continue
                p = os.path.join(new, m[1]); body = open(p, encoding='utf-8', newline='').read() if os.path.isfile(p) else None
                if body != ra: print(f'DIFF {n}/{j}/{i} {m[1]} body differs from the old run text'); bad += 1; continue
                moved += 1; print(f'MOVED {n}/{j}/{i} {ra.count(chr(10))} lines = {m[1]}')
        lines = open(f, 'rb').read().count(b'\n'); print(f'LINES {n} {lines}{" OVER" if lines > 800 else ""}')
    print(f'CI total old {ci_lines(old)} new {ci_lines(new)}; moved {moved}; DIFF {bad}')
    return bad

def gate(a):
    table = os.path.join(a.root, 'scripts/ci/sim-table.txt'); want = open(table, encoding='utf-8').read().splitlines()
    bad, got = lint(a.root), rows(a.root, list(dict.fromkeys(r.split(' ')[0] for r in want)))
    if a.update: open(table, 'w', encoding='utf-8', newline='\n').write('\n'.join(got) + '\n'); print(f'ci-proof: table written ({len(got)} rows)'); return bad
    for w, g in itertools.zip_longest(want, got, fillvalue=''):
        if w != g: print(f'DIFF {w[:60] or g[:60]}\n  table: {w}\n  now:   {g}'); bad += 1
    print(f'ci-proof: {len(got)} rows, {bad} findings')
    return bad

if __name__ == '__main__':
    if sys.argv[1:2] == ['equal']: sys.exit(1 if equal(sys.argv[2], sys.argv[3]) else 0)
    ap = argparse.ArgumentParser(); ap.add_argument('--root', required=True); ap.add_argument('--update', action='store_true')
    sys.exit(1 if gate(ap.parse_args()) else 0)
