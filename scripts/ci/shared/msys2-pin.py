# MSYS2's packages for the Windows builds, by file and SHA-256 (scripts/msys2-pin.json): MSYS2 itself has only "the newest".
#   py -3 -I -B scripts/ci/shared/msys2-pin.py <work folder>   resolves every set's `want` against today's MSYS2 lists and writes the pin:
#       run it on purpose (a raised compiler or library), then build; the parts made with it are built again (schema/ci.json)
# The base installation is not in it: the setup-msys2 action brings a fixed one with the commit it is pinned to.
import json, os, re, subprocess, sys, urllib.request

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..'))
PIN, HOST = os.path.join(ROOT, 'scripts/msys2-pin.json'), 'https://repo.msys2.org/'
work = sys.argv[1]


def packages(repo):   # a repository's list: every package it has, by its name and by what it provides
    d = os.path.join(work, repo.replace('/', '-')); os.makedirs(d, exist_ok=True); db = os.path.join(d, 'db')
    urllib.request.urlretrieve(f'{HOST}{repo}/{repo.split("/")[1] if repo.startswith("mingw") else "msys"}.db', db)
    subprocess.run(['tar', '-xf', db, '-C', d], check=True)
    byname, gives = {}, {}
    for e in sorted(os.listdir(d)):
        f = os.path.join(d, e, 'desc')
        if not os.path.isfile(f): continue
        t = dict((m[1], m[2].split('\n')) for m in re.finditer(r'%(\w+)%\n((?:.+\n?)+)', open(f, encoding='utf-8').read()))
        p = {k: [x for x in v if x] for k, v in t.items()}
        byname[p['NAME'][0]] = (repo, p)
        for g in p.get('PROVIDES', []): gives.setdefault(re.split('[<>=]', g)[0], p['NAME'][0])
    return byname, gives


def closure(want, have, skip=()):
    out, todo = {}, list(want)
    while todo:
        n = re.split('[<>=]', todo.pop())[0]
        n = n if n in have[0] else have[1].get(n)
        if n is None: sys.exit(f'msys2-pin: no package {n or want}')
        if n in out or n in skip: continue
        out[n] = have[0][n]; todo += have[0][n][1].get('DEPENDS', [])
    return out


pin = json.load(open(PIN, encoding='utf-8')); msys = packages('msys/x86_64')
base = closure(['base'], msys)
for s in pin['sets'].values():
    env = packages('mingw/' + s['msystem'].lower())
    got = closure(s['want'], ({**msys[0], **env[0]}, {**msys[1], **env[1]}), base)
    s['files'] = {f'{repo}/{p["FILENAME"][0]}': p['SHA256SUM'][0] for repo, p in sorted(got.values(), key=lambda x: x[1]['FILENAME'][0])}
    print(s['msystem'], len(s['files']), 'packages,', sum(int(p['CSIZE'][0]) for _, p in got.values()) // 1048576, 'MB')
open(PIN, 'w', encoding='utf-8', newline='\n').write(json.dumps(pin, indent=1, ensure_ascii=False) + '\n')
