"""check-numbers.py: the bare-number ratchet beside check-size.ps1 (which calls it). Counts, per product source file, the
numeric literals no name explains. Scope: the file types of structure.json "extensions" (the one list, also check-size's and
check-structure's); excluded paths, the benign values and the per-file counts are data in numbers-baseline.json. The total may only fall (numbers may move between existing files); a new file (not in the --base tree, renames excepted) must have none; a base
older than the guard (no numbers-baseline.json there) is judged by the stored total only; a base whose scope lacks a file type
counted here is judged by its stored total plus its own count of those files. Not counted: comments (blanked before the preprocessor pass), strings and char literals (format widths, version strings),
preprocessor lines except a function-like #define's body, named definitions (a const/constexpr declaration's own
initializer; a lambda or block body inside it is code and counted, its own const declarations named again; object-like
#define, enum bodies), static_assert, array sizes/indexes [n], shift counts, hex/binary bit
patterns, numbers next to a *version* name, and the benign values in the JSON (0, 1, 2, 0.5, 2^n, 2^n-1 ranges, powers of
ten as unit conversions). A stored total above the base's is judged against the base tree recounted with today's rule (a
counter that finds more is not a rise; a number added to the product still is). Exit 0 ok, 1 a count rose, 3 baseline
unreadable or base not found.
    py -3 -I -B check-numbers.py [--root R] [--base REF] [--update] [--list FILE (line: literal)]
    py -3 -I -B check-numbers.py [--root R] --base REF --head REF   (the base rule alone on HEAD's committed data, no scan)"""
import json, re, subprocess, sys
from pathlib import Path

LEX = re.compile(r'''(?P<skip>//[^\n]*|/\*.*?\*/|R"(?P<d>[^(\s]{0,16})\(.*?\)(?P=d)"|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])+')'''
                 r'''|(?P<num>(?:0[xX][0-9a-fA-F']+|0[bB][01']+|(?:\d[\d']*\.?[\d']*|\.\d[\d']*)(?:[eEpP][+-]?\d+)?)[uUlLfFzZ]*)'''
                 r'''|(?P<id>[A-Za-z_]\w*)|(?P<op><<=?|>>=?|==|!=|<=|>=|[^\s\w])''', re.S)

def tokens(text):
    out, pp, cont, body = [], [], False, False   # comments first (as C does; a "//" in a string stays text), as blanks
    text = LEX.sub(lambda m: re.sub(r'[^\n]', ' ', m[0]) if m[0][:2] in ('//', '/*') else m[0], text.replace('\r\n', '\n'))
    for line in text.split('\n'):   # preprocessor: only a function-like #define's body is scanned
        s = line.lstrip()
        if cont:   # a directive's continuation line
            line = line if body else ''
        elif s.startswith('#'):
            m = re.match(r'#\s*define\s+\w+\(', s)
            body, line = bool(m), (s[m.end():].split(')', 1)[-1] if m else '')
        cont = (cont or s.startswith('#')) and s.endswith('\\')
        pp.append(line.rstrip('\\'))
    src = '\n'.join(pp)
    for m in LEX.finditer(src):
        if not m.group('skip'):
            out.append((m.lastgroup, m.group(m.lastgroup), m.start()))
    return out, src

def value(tok):
    t = tok.replace("'", '').rstrip('uUlLfFzZ')
    try:
        return float(t)
    except ValueError:
        return None   # hex/binary (bit pattern) or odd form

def benign_values(cfg):
    v = set(cfg['values'])
    v |= {2.0 ** n for n in range(2, 33)} | {2.0 ** n - 1 for n in range(8, 33)}
    v |= {float(f'1e{k}') for k in cfg['powers_of_ten']}
    return v

def count(text, ok, hits=None):
    (toks, src), n, depth, paren, named, allow_to, enum_wait, enum_to, sa = tokens(text), 0, 0, 0, False, None, False, None, None
    brk, lam_brk, lam_wait, lam = 0, None, None, []   # a lambda / block body is code, not its declaration's initialiser
    for i, (kind, t, pos) in enumerate(toks):
        if kind == 'op':
            if lam_wait == paren and t in (';', '=', '}', ')'):
                lam_wait = None   # not a body: [obj msg]; a [i] = designator; a ^ b
            if t == '(':
                paren, enum_wait = paren + 1, False   # enum in a cast or parameter: no body follows
            elif t == ')':
                paren -= 1
                if sa is not None and paren < sa: sa = None
            elif t == '[':   # a lambda introducer follows an operator, not a name, ')' or ']' (a subscript)
                if lam_brk is None and i and toks[i - 1][0] == 'op' and toks[i - 1][1] not in (')', ']', '['): lam_brk = brk
                brk += 1
            elif t == ']':
                brk -= 1
                if lam_brk == brk: lam_brk, lam_wait = None, paren
            elif t == '^':   # an Objective-C block
                lam_wait = paren
            elif t == '{':
                depth += 1
                if lam_wait == paren:   # the body: the enclosing initialiser's allowance and the call's parentheses wait until its '}'
                    lam.append((depth, allow_to, paren)); allow_to, lam_wait, paren = None, None, 0
                if enum_wait: enum_to, enum_wait = depth, False
                if allow_to is None: named = False
            elif t == '}':
                if enum_to == depth: enum_to = None
                if lam and lam[-1][0] == depth: allow_to, paren = lam.pop()[1:]
                depth -= 1
                if allow_to is None: named = False
            elif t == ';':
                if allow_to == depth: allow_to = None
                if allow_to is None: named, enum_wait = False, False
            elif t == '=' and named and paren == 0 and allow_to is None:
                allow_to = depth
        elif kind == 'id':
            if t in ('const', 'constexpr', 'constinit', 'consteval') and paren == 0 and toks[i - 1][1] != ')':
                named = True   # not a parameter's const, not a method qualifier
            elif t == 'enum':
                enum_wait = True
            elif t == 'static_assert':
                sa = paren + 1
        elif kind == 'num':
            prev, nxt = toks[i - 1][1] if i else '', toks[i + 1][1] if i + 1 < len(toks) else ''
            near = ' '.join(x for _, x, _ in toks[max(0, i - 3):i]).lower()
            v = value(t)
            if allow_to is not None or enum_to is not None or sa is not None or v is None or v in ok \
                    or (prev == '[' and nxt == ']') or prev in ('<<', '>>', '<<=', '>>=') or 'version' in near:
                continue
            n += 1
            if hits is not None: hits.append(f'{src.count(chr(10), 0, pos) + 1}: {t}')
    return n

def scan(root, cfg, exts):
    ok = benign_values(cfg)
    ex = [re.compile(p) for p in cfg['exclude']]
    files = subprocess.run(['git', '-C', str(root), '-c', 'core.quotepath=off', 'ls-files', '-z', '--cached', '--others',
                            '--exclude-standard'], capture_output=True, check=True).stdout.decode('utf-8').split('\0')
    res = {}
    for f in sorted(files):
        if f.endswith(exts) and not any(r.search(f) for r in ex) and (root / f).is_file():
            c = count((root / f).read_text('utf-8', 'replace'), ok)
            if c: res[f] = c
    return res

def selftest(bl):   # each row: code and the count the rule must give (numbers-baseline.json "selftest"); a failing row = the instrument
    ok = benign_values(bl)
    return [f"check-numbers: self-test row {i} ({r['why']}) failed: {count(r['code'], ok)}, expected {r['count']}"
            for i, r in enumerate(bl.get('selftest', [])) if count(r['code'], ok) != r['count']]

def recount(git, ref, bl, exts):   # the base tree counted with today's rule, scope and values (a wider scope or a sharper counter)
    ok, ex = benign_values(bl), [re.compile(x) for x in bl['exclude']]
    return sum(count(git('show', f'{ref}:{f}').stdout.decode('utf-8', 'replace'), ok) for f in git('ls-tree', '-r', '--name-only', '-z', ref)
               .stdout.decode('utf-8').split(chr(0)) if f.endswith(tuple(exts)) and not any(r.search(f) for r in ex))

def raised(git, ref, bl, exts):   # the committed total only goes down: the line when it rose against ref
    r = git('show', ref + ':scripts/numbers-baseline.json')
    if r.returncode: return []   # a base older than the guard: the stored baseline alone judges
    was, now = sum(json.loads(r.stdout.decode('utf-8'))['files'].values()), sum(bl['files'].values())
    if now > was: was = recount(git, ref, bl, exts)   # above the base's stored total: the base as today's rule counts it judges
    return [f'numbers : baseline total raised {was} -> {now} (vs {ref}, recounted)'] if now > was else []

def missing(tool, git, what, ref):   # a base or head git cannot find: no verdict (exit 3), never a pass against nothing
    if git('rev-parse', '--verify', '-q', ref + '^{commit}').returncode: print(f'{tool}: {what} {ref} not found'); return 3

def head_mode(tool, git, h, judge):   # --head: the base rule alone on commit h's committed data, no scan; data h lacks: nothing to judge
    if missing(tool, git, 'head', h): return 3
    def at(n):
        r = git('show', f'{h}:scripts/{n}'); return json.loads(r.stdout.decode('utf-8')) if r.returncode == 0 else None
    try:
        out = judge(at)
    except (ValueError, KeyError, TypeError, AttributeError) as e:
        print(f'{tool}: cannot read the data at {h} ({e})'); return 3
    print('\n'.join(out + [f'{tool}: verdict {len(out)} raised'])); return 1 if out else 0

def main(a):
    root = Path(a[a.index('--root') + 1] if '--root' in a else Path(__file__).resolve().parents[1])
    git = lambda *c: subprocess.run(['git', '-C', str(root), *c], capture_output=True)
    ref = a[a.index('--base') + 1] if '--base' in a else 'HEAD'   # new = not in the base (HEAD) tree
    if missing('check-numbers', git, 'base', ref): return 3
    if '--head' in a:   # check-size -Head asks it per commit
        def judge(at):
            bl = at('numbers-baseline.json')
            return raised(git, ref, bl, (at('structure.json') or bl).get('extensions', ())) if bl else []
        return head_mode('check-numbers', git, a[a.index('--head') + 1], judge)
    bl_path = root / 'scripts' / 'numbers-baseline.json'
    try:
        bl, exts = json.loads(bl_path.read_text('utf-8')), tuple(json.loads((root / 'scripts' / 'structure.json').read_text('utf-8'))['extensions'])
    except (OSError, ValueError, KeyError) as e:   # KeyError: structure.json without "extensions"
        print(f'check-numbers: cannot read the data ({e!r})'); return 3
    fails = selftest(bl)
    if fails: print('\n'.join(fails)); return 3
    if '--list' in a:   # where a file's bare numbers are (line: literal)
        hits = []; count((root / a[a.index('--list') + 1]).read_text('utf-8', 'replace'), benign_values(bl), hits)
        print('\n'.join(hits)); return 0
    now, files, bad = scan(root, bl, exts), bl['files'], 0
    r = git('show', ref + ':scripts/numbers-baseline.json')   # absent: the guard did not exist at the base, so only the
    old = set(git('ls-tree', '-r', '--name-only', '-z', ref).stdout.decode('utf-8').split(chr(0)))   # stored baseline judges
    old |= set(git('diff', '-M', '--name-only', '--diff-filter=R', '-z', ref).stdout.decode('utf-8').split(chr(0)))   # a renamed file is not new
    for f, c in now.items():   # a new file starts clean; an existing one may take numbers as long as the total falls
        if r.returncode == 0 and f not in old:
            print(f'{f} : {c} bare numbers in a new file: name them'); bad += 1
    cap = sum(files.values())   # --update replaces the stored total: the base recounted with today's rule caps it then
    if sum(now.values()) > cap and '--update' in a and r.returncode == 0: cap = recount(git, ref, bl, exts)
    if sum(now.values()) > cap:
        print(f'total {sum(now.values())} > baseline total {cap}'); bad += 1
    for x in raised(git, ref, bl, exts): print(x); bad += 1
    if bad:
        print(f'check-numbers: {bad} over'); return 1
    if '--update' in a:   # the total never rises; an entry may (numbers moved between files): each one that does is named
        for f in now:
            if now[f] > files.get(f, 0): print(f'{f} : entry {files.get(f, 0)} -> {now[f]}')
        bl['files'] = {f: now[f] for f in sorted(now)}
        bl_path.write_bytes((json.dumps(bl, indent=2) + '\n').encode('utf-8'))
        print(f'check-numbers: baseline updated (total {sum(now.values())})'); return 0
    lower = sum(1 for f, c in files.items() if now.get(f, 0) < c)
    print(f'check-numbers: ok ({len(now)} files, {sum(now.values())} bare numbers'
          + (f'; {lower} went down: run check-size -Update to lower the baseline)' if lower else ')'))
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
