"""check-structure.py: the structure guards beside check-size.ps1 (which calls it). The rules are data in structure.json,
the counts of today's exceptions in structure-baseline.json; every count only goes down.
  map     each source file belongs to one part (a module of the target structure, with the folders that hold it today). An
          include of another part needs that edge in "allow"; system headers named in "system" count as parts of their own,
          and a header that is neither ours nor the language's ("standard") is the part "other". An include whose path
          resolves beside the includer to a tracked file takes that file's part, also when "exclude" keeps its text unread.
          An edge outside the map is refused unless the baseline lists it, and then at most that often.
  owners  each job has one owning place; a line outside it that matches the job's marker (comments and strings blanked)
          is a second implementation. Refused beyond the baseline count; a job that is new, or whose marker or owner
          changed against the base, is judged against the base tree's count under today's marker. A region marked as
          generated is its generator's only when that generator writes it there (each marked region of the tree, byte for byte).
          A job's "in" names the only folders it looks at; "strings": its marker reads string literals too (a word's name).
  copies  runs of "tokens" or more tokens that also stand in another file, counted in tokens per part. The total may only
          fall (code may move between parts); the lexer is check-numbers.py's.
  watch   a folder list anywhere in .github (path filter, sparse checkout, hashFiles, a bare-word list of a script) that names
          the folder of a part in "watch" whole also names every entry of each part that part may include (the allow closure),
          so a change there starts the same runs and changes the same keys; a watched part on no list is refused too.
  reach   what a build for old systems compiles never needs a header those systems' compilers lack: every source file the CMake
          files in "from" name for one of "targets" and every file it includes, however deep, as a system that is not Windows
          sees them (a block that only Windows compiles is left out). A header of "not" is refused, with the way to it.
Changing what the guards see (every key of ALONE) is a commit of its own: only the two data files change in it.
A merge (in progress: HEAD and MERGE_HEAD; or --merge M, a merge commit: M^1 and M^2): a count above the baseline is allowed when it
is no higher than the higher parent's count (both scanned with today's data) and every site of it stands, as the same file and line
text, in one parent's version of that file; one site in neither refuses it, copies are refused as always. Take HEAD's structure-baseline.json for a conflict in it, then check-size -Update writes the explained counts.
A base without structure-baseline.json is older than the guard: the stored counts alone judge. Exit 0 ok, 1 over, 3 unreadable or base not found.
    py -3 -I -B check-structure.py [--root R] [--base REF] [--merge M] [--update] [--report]   (--report: every exception line, top copies)
    py -3 -I -B check-structure.py [--root R] --base REF --head REF   (the base rule alone on HEAD's committed data, no scan)"""
import fnmatch, functools, importlib.util, json, re, subprocess, sys
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location('check_numbers', HERE / 'check-numbers.py')
numbers = importlib.util.module_from_spec(_spec); _spec.loader.exec_module(numbers)
ALONE = ('parts', 'allow', 'system', 'standard', 'outside', 'exclude', 'extensions', 'owners', 'owners_skip', 'copies', 'watch', 'reach')
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*(["<])([^">\n]+)[">]', re.M)
NEED = ('parts', 'allow', 'system', 'outside', 'owners', 'owners_skip', 'copies', 'exclude', 'extensions', 'exceptions')   # structure.json keys the check reads

@functools.cache   # every job of owners asks for the same few texts of a file
def blank(text, strings=True):   # comments, strings and char literals (strings false: only comments) as blanks, line numbers kept
    return numbers.LEX.sub(lambda m: re.sub(r'[^\n]', ' ', m[0]) if m.group('skip') and (strings or m[0][:2] in ('//', '/*')) else m[0], text)

def part_of(f, parts):   # the part with the longest folder that holds f
    best = max(((len(d), p) for p, ds in parts.items() for d in ds if f.startswith(d)), default=(0, None))
    return best[1]

def check_map(cfg, src, text, hits, tracked=frozenset()):
    parts, allow, n = cfg['parts'], cfg['allow'], Counter()
    system = {k: re.compile(v) for k, v in cfg['system'].items()}
    by_tail = defaultdict(set)   # "a/b.h" -> files ending in it
    for f in src:
        seg = f.split('/')
        for i in range(len(seg)): by_tail['/'.join(seg[i:])].add(f)
    for f in src:
        me = part_of(f, parts)
        if me is None: n['no part: ' + f.split('/')[0]] += 1; hits.append(f'{f} : in no part of the map'); continue
        for m in INCLUDE.finditer(blank_includes(text[f])):
            inc = m[2].strip().replace('\\', '/'); seg = []
            for s in (f.rsplit('/', 1)[0] + '/' + inc).split('/'):   # beside the includer first
                if s == '..' and seg: seg.pop()
                elif s not in ('.', '..'): seg.append(s)
            tail = re.sub(r'^(\.\./|\./)+', '', inc)
            at = '/'.join(seg)
            to = {part_of(t, parts) for t in ([at] if (at in text or at in tracked) and m[1] == '"' else by_tail.get(tail, ()))}
            if re.search(cfg['outside'], inc): to = set()   # a file of the host's tree (ffmpeg, VLC), not ours
            if not to: to = {k for k, r in system.items() if r.search(inc)}
            if not to and not re.search(cfg.get('standard', ''), inc): to = {'other'}   # nothing is left unplaced: not ours, not the language's
            elif len(to) > 1 and me in to: to = {me}
            elif len(to) > 1: n['ambiguous'] += 1; hits.append(f'{f}:{line(text[f], m)} : {inc} is in {sorted(map(str, to))}'); continue
            for t in to - {me, None}:
                if t not in allow.get(me, ()) and '*' not in allow.get(me, ()):
                    n[f'{me} > {t}'] += 1; hits.append(f'{f}:{line(text[f], m)} : {me} > {t} ({inc})')
    return n

def blank_includes(t):   # block comments out, so a commented-out include does not count
    return re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m[0]), t, flags=re.S)

def line(t, m):
    return t.count('\n', 0, m.start()) + 1

def exts(cfg, o=None):   # the source files' endings; a job's own "ext" (e.g. .ps1) adds files only its owners scan reads
    return tuple(cfg['extensions']) + tuple(e for j in ([o] if o else cfg['owners'].values()) for e in j.get('ext', ()))

GENERATED = re.compile(r'GENERATED by (\S+) .*?end of the generated', re.S)   # every text claiming to be a generated region, any line shape

def check_owners(cfg, src, text, hits):   # a match in a generated region is its generator's: an owner when the job names it
    n = Counter()
    for job, o in cfg['owners'].items():
        mark, n[job] = re.compile(o['marker']), 0
        for f in src:
            if not f.endswith(exts(cfg, o)) or not f.startswith(tuple(o.get('in', ('',)))) or f.startswith(tuple(o['owner'])) or re.search(cfg['owners_skip'], f): continue
            gen = [g.span() for g in GENERATED.finditer(text[f]) if g[1] in o['owner']]
            for m in (m for m in mark.finditer(blank(text[f], not o.get('strings'))) if not any(a <= m.start() < b for a, b in gen)):
                n[job] += 1; hits.append(f'{f}:{line(text[f], m)} : {job} ({m[0][:60]}) belongs in {o["owner"][0]}')
    return n

def check_generated(root, src, text):   # a marked region its named generator does not write there (node <it> --regions) is hand-written: a line each
    for g in sorted({m[1] for f in src for m in GENERATED.finditer(text[f])}):
        r = subprocess.run(['node', str(root / g), '--regions'], capture_output=True); made = json.loads(r.stdout) if r.returncode == 0 else {}
        for f in src:
            for x in (Counter(m[0] for m in GENERATED.finditer(text[f]) if m[1] == g) - Counter(m[0] for t in made.get(f, ()) for m in GENERATED.finditer(t))).elements():
                yield f'{f}:{text[f].count(chr(10), 0, text[f].index(x)) + 1} : a region marked GENERATED by {g} that {g} does not write there'

def closure(allow, p):   # the parts p may include, through every edge of the map
    seen, todo = set(), list(allow.get(p, ()))
    while todo:
        q = todo.pop()
        if q not in seen: seen.add(q); todo += allow.get(q, ())
    return seen

def check_watch(cfg, root, files, hits):   # every folder list in .github (filters, sparse checkouts, hashFiles, bare words)
    n, parts, tok = Counter(), cfg['parts'], re.compile(r"[\w.*-][\w./*-]*")   # that names a watched part's folder whole
    lists = []   # (file, line, the list's text): the line; one item (YAML "- x" or a bare word) with its neighbours of the same
    for f in (f for f in files if f.startswith('.github/') and (root / f).is_file()):   # indent; an unquoted line with its
        lines = (root / f).read_text('utf-8', 'replace').splitlines()                     # backslash continuations (one command)
        ind, one = (lambda s: len(s) - len(s.lstrip())), (lambda s: re.fullmatch(r'\s*(- )?\S+', s))
        cont = lambda s: s.rstrip().endswith('\\') and not re.search('["\']', s)
        for i, l in enumerate(lines):
            if not l.strip() or l.lstrip().startswith('#'): continue
            j = k = i
            if one(l):
                while j > 0 and one(lines[j - 1]) and ind(lines[j - 1]) == ind(l): j -= 1
                while k + 1 < len(lines) and one(lines[k + 1]) and ind(lines[k + 1]) == ind(l): k += 1
            elif not re.search('["\']', l):
                while j > 0 and cont(lines[j - 1]): j -= 1
                while k + 1 < len(lines) and cont(lines[k]): k += 1
            lists.append((f, i, l, '\n'.join(lines[j:k + 1])))
    def covers(t, e):   # a token names a map entry: its folder holds it or a glob spans it (one file of a name prefix does not)
        s = t.split('*', 1)[0]; d = s.rstrip('/')
        return bool(d) and (e.rstrip('/') == d or e.startswith(d + '/') or '*' in t and e.startswith(s))
    for p in (w.rstrip('/') for w in cfg.get('watch', ())):
        whole, need, sites = {d.rstrip('/') for d in parts[p] if d.endswith('/')}, sorted(closure(cfg['allow'], p) & set(parts)), 0
        for f, i, l, text in lists:
            if not any(t.strip('/*') in whole for t in tok.findall(l)): continue
            sites += 1; ts = tok.findall(text)
            for q in need:
                if not all(any(covers(t, e) for t in ts) for e in parts[q]):
                    n[f'{p} without {q}'] += 1; hits.append(f'{f}:{i + 1} : {p} without {q}')
        if not sites: n[f'{p} matches no site'] += 1; hits.append(f'.github : {p} matches no site (the rule checks nothing)')
    return n

def elsewhere(text):   # the includes a system that is not Windows compiles: (line, "<" or a quote, name)
    out, stack, lines = [], [], blank_includes(text).split('\n')   # stack: per open #if (this branch: 0 no, 1 maybe, 2 yes; a branch before was surely taken)
    def truth(c):   # 0 never, 2 always, 1: it hangs on something other than Windows
        c = re.sub(r'//.*', '', c); c = re.sub(r'\bdefined\s*\(?\s*(?:_WIN32|_WIN64|_MSC_VER)\b\s*\)?', ' 0 ', c); c = re.sub(r'\b(?:_WIN32|_WIN64|_MSC_VER)\b', ' 0 ', c)
        if re.fullmatch(r'[\s0-9()!&|]*', c) is None:   # what else it asks may be either; a Windows part of an && still says no
            parts = [truth(p) for p in c.split('&&')] if '||' not in c and '&&' in c else [1]
            return 0 if 0 in parts else 1
        return 2 if eval(c.replace('&&', ' and ').replace('||', ' or ').replace('!', ' not ')) else 0
    for i, l in enumerate(lines):
        if m := re.match(r'\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)', l):
            k, c = m[1], m[2]
            if k in ('ifdef', 'ifndef'): k, c = 'if', ('' if k == 'ifdef' else '!') + f'defined({c.split("//")[0].strip()})'
            if k == 'if': t = truth(c); stack.append([t, t == 2])
            elif k == 'endif': stack and stack.pop()
            elif stack: t = 0 if stack[-1][1] else truth(c) if k == 'elif' else 2; stack[-1] = [t, stack[-1][1] or t == 2]
        elif (m := INCLUDE.match(l)) and all(t for t, _ in stack): out.append((i + 1, m[1], m[2].strip()))
    return out

def built(root, cmake, targets, files):   # the files a CMake file names for the targets whose name matches, but in a block for Windows alone
    here, out, skip, lines = cmake.rsplit('/', 1)[0], set(), [], []
    def norm(p):   # from the repository's root
        seg = []
        for s in p.split('/'):
            if s == '..' and seg: seg.pop()
            elif s not in ('.', '..', ''): seg.append(s)
        return '/'.join(seg)
    def told(f):   # its lines, with those of each file of ours it includes in their place, as CMake reads them
        for l in re.sub(r'(?m)#.*$', '', (root / f).read_text('utf-8')).splitlines():
            if f != cmake: l = l.replace('${CMAKE_CURRENT_LIST_DIR}', here + '/' + '../' * (here.count('/') + 1) + f.rsplit('/', 1)[0])
            yield l
            if m := re.match(r'\s*include\s*\(\s*"?([^")]+)', l):
                at = re.sub(r'\$\{CMAKE_\w+_DIR\}', here, m[1]); at = norm(at if at.startswith(here + '/') else here + '/' + at)
                if at in files: yield from told(at)
    for l in told(cmake):   # skip: per open if(), whether this branch is Windows's
        m = re.match(r'\s*(if|elseif|else|endif)\s*\((.*)', l)
        windows = lambda c: bool(re.match(r'\s*(WIN32|MSVC)\b', c)) and ' OR ' not in c
        if m and m[1] == 'if': skip.append(windows(m[2]))
        elif m and m[1] == 'endif': skip and skip.pop()
        elif m and skip: skip[-1] = m[1] == 'elseif' and windows(m[2])
        elif not any(skip): lines.append(l)
    t, words = '\n'.join(lines), lambda s: [w.strip('"') for w in re.findall(r'"[^"]*"|[^\s"]+', s)]
    var = {m[1]: words(m[2]) for m in re.finditer(r'(?<!\w)set\((\w+) ([^()]*)\)', t)} | dict.fromkeys(('CMAKE_CURRENT_SOURCE_DIR', 'CMAKE_CURRENT_LIST_DIR', 'CMAKE_SOURCE_DIR'), [here])
    def full(w, deep=4):   # a word with its variables put in: a list where one stands for several
        m = re.search(r'\$\{(\w+)\}', w)
        return [w] if not m or not deep or m[1] not in var else [x for v in var[m[1]] for x in full(w[:m.start()] + v + w[m.end():], deep - 1)]
    for m in re.finditer(r'\b(add_library|add_executable|target_sources|pm_folder_sources)\s*\(\s*([\w.-]+)([^()]*)\)', t):
        if not re.search(targets, m[2]): continue
        names, _, less = m[3].partition(' EXCEPT ')
        for w in (x for w in words(names) for x in full(w)):
            p = norm(w if m[1] == 'pm_folder_sources' or w.startswith(here + '/') else here + '/' + w)
            out |= {f for f in files if f.count('/') == p.count('/') and fnmatch.fnmatchcase(f, p) and f.rsplit('/', 1)[1].split('.')[0] not in less.split()} if '*' in p else {p} & set(files)
    return out

def check_reach(cfg, root, files, hits):
    n, read = Counter(), {}
    files = {f for f in files if f and (root / f).is_file()}
    by_tail = defaultdict(set)
    for f in files:
        if f.endswith(tuple(cfg['extensions'])):
            seg = f.split('/')
            for i in range(len(seg)): by_tail['/'.join(seg[i:])].add(f)
    def includes(f):
        if f not in read: read[f] = elsewhere((root / f).read_text('utf-8', 'replace').replace('\r\n', '\n'))
        return read[f]
    for name, r in cfg.get('reach', {}).items():
        no, came = re.compile(r['not']), {f: None for c in r['from'] for f in built(root, c, r['targets'], files)}   # file -> who includes it
        n[name], todo = 0, sorted(came)
        if not todo: n[name] += 1; hits.append(f'{r["from"][0]} : {name}: no source file found (the rule checks nothing)')
        for f in todo:   # todo grows while it is read: breadth first, so a way told is a shortest one
            for i, q, inc in includes(f):
                if q == '<' and no.search(inc):
                    way, g = [f], f
                    while came[g]: g = came[g]; way.append(g)
                    n[name] += 1; hits.append(f'{f}:{i} : {name}: <{inc}>, reached by ' + ' < '.join(way)); continue
                seg = []
                for s in (f.rsplit('/', 1)[0] + '/' + inc).split('/'):
                    if s == '..' and seg: seg.pop()
                    elif s not in ('.', '..'): seg.append(s)
                at = '/'.join(seg)
                for t in sorted([at] if q == '"' and at in files else by_tail.get(re.sub(r'^(\.\./|\./)+', '', inc), ())):
                    if t not in came: came[t] = f; todo.append(t)
    return n

def check_copies(cfg, src, text, hits):
    N, ids, seqs, MOD, MUL = cfg['copies']['tokens'], {}, {}, (1 << 61) - 1, 1000003   # MUL above every token's number, or two different runs can hash alike
    skip, top = re.compile(cfg['copies']['skip']), pow(MUL, cfg['copies']['tokens'], MOD)
    for f in src:
        if skip.search(f): continue
        toks, s = numbers.tokens(text[f])
        seqs[f] = ([ids.setdefault(t, len(ids) + 1) for _, t, _ in toks], [p for _, _, p in toks], s)
    def windows(seq):   # a rolling hash of every run of N tokens
        h = 0
        for i, t in enumerate(seq):
            h = (h * MUL + t) % MOD
            if i >= N: h = (h - seq[i - N] * top) % MOD
            if i >= N - 1: yield i - N + 1, h
    seen = {}   # hash -> its one file, or None once a second file has it
    for f, (seq, _, _) in seqs.items():
        for _, h in windows(seq):
            if seen.setdefault(h, f) != f: seen[h] = None
    n, where, pairs = Counter(), defaultdict(list), Counter()
    for f, (seq, pos, s) in seqs.items():
        end = 0
        for i, h in windows(seq):
            if seen[h] is None:
                n[part_of(f, cfg['parts']) or '-'] += i + N - max(end, i); end = i + N
                where[h].append((f, s.count('\n', 0, pos[i]) + 1))
    for fs in where.values():   # a pair of files, heaviest first, with where the shared text starts
        for a in range(len(fs)):
            for b in range(a + 1, min(len(fs), a + 4)):
                if fs[a][0] != fs[b][0]: pairs[(fs[a][0], fs[b][0])] += 1; hits.setdefault((fs[a][0], fs[b][0]), (fs[a][1], fs[b][1]))
    return n, pairs

def total(d): return sum(v for k, v in d.items() if k.startswith('copies: '))

def explained(git, merge, key, now, text, hits):   # merge mode: every site of key stands, as (file, line text), in a parent's file
    name, at, have = key.split(': ', 1)[1], [], Counter()
    for h in hits:
        if (m := re.match(r'(.+?):(\d+) : ', h)) and f' : {name} (' in h: at.append((m[1], int(m[2])))
    if len(at) != now.get(key, 0): return False   # a site without file and line (no part, ambiguous) is never explained
    need = Counter((f, text[f].split('\n')[i - 1].strip()) for f, i in set(at))   # a line, however many matches it holds
    for f in {f for f, _ in need}:
        for r in (git('show', f'{ref}:{f}') for ref in merge):
            if r.returncode == 0: have |= Counter((f, l.strip()) for l in r.stdout.decode('utf-8', 'replace').replace('\r\n', '\n').split('\n'))
    return not need - have

def tree(git, ref, cfg):   # a commit's source files and their text, by the working tree's file rule
    ex = re.compile(cfg['exclude'])
    src = [f for f in sorted(git('ls-tree', '-r', '-z', '--name-only', ref).stdout.decode('utf-8').split('\0'))
           if f.endswith(exts(cfg)) and not ex.search(f)]
    out, text, i = git('cat-file', '--batch', i=''.join(f'{ref}:{f}\n' for f in src).encode('utf-8')).stdout, {}, 0
    for f in src:
        head = out[i:out.index(b'\n', i)].split(); i = out.index(b'\n', i) + 1
        if len(head) == 3 and head[1] == b'blob': text[f] = out[i:i + int(head[2])].decode('utf-8', 'replace').replace('\r\n', '\n')
        if len(head) == 3: i += int(head[2]) + 1
    return [f for f in src if f in text], text

def scan(cfg, src, text, hm=None, ho=None, tracked=frozenset()):   # the map and owners counts of one tree
    code = [f for f in src if f.endswith(tuple(cfg['extensions']))]   # the map reads includes: source files only
    now = {f'map: {k}': v for k, v in check_map(cfg, code, text, [] if hm is None else hm, tracked).items()}
    return now | {f'owner: {k}': v for k, v in check_owners(cfg, src, text, [] if ho is None else ho).items()}

def against(git, ref, cfg, counts):   # what counts are judged by: ref's stored counts, and the jobs new or changed since, judged by ref's tree under today's marker
    r, c = git('show', ref + ':scripts/structure-baseline.json'), git('show', ref + ':scripts/structure.json')
    if r.returncode: return None, []   # a base older than the guard: the stored counts alone judge
    then, job = json.loads(r.stdout.decode('utf-8'))['counts'], lambda o: o and [o.get(k) for k in ('marker', 'owner', 'in', 'strings')]
    was = json.loads(c.stdout.decode('utf-8')).get('owners', {}) if c.returncode == 0 else {}
    if new := [k for k in counts if k.startswith('owner: ') and job(was.get(k[7:])) != job(cfg.get('owners', {}).get(k[7:]))]:
        base = scan(cfg, *tree(git, ref, cfg)); then.update({k: base.get(k, 0) for k in new})   # a job new or changed: ref's tree, today's marker
    return then, new

def raised(git, ref, cfg, counts, fine=lambda k, v: False):   # the committed counts only go down: one line per count raised against ref
    then, _ = against(git, ref, cfg, counts)
    if then is None: return []
    out = [f'{k} : baseline raised {then.get(k, 0)} -> {v}' for k, v in sorted(counts.items())
           if not k.startswith('copies: ') and v > then.get(k, 0) and not fine(k, v)]
    return out + ([f'copies : baseline total raised {total(then)} -> {total(counts)}'] if total(counts) > total(then) else [])

def main(a):
    root = Path(a[a.index('--root') + 1] if '--root' in a else HERE.parent)
    git = lambda *c, i=None: subprocess.run(['git', '-C', str(root), '-c', 'core.quotepath=off', *c], input=i, capture_output=True)
    ref = a[a.index('--base') + 1] if '--base' in a else 'HEAD'
    if numbers.missing('check-structure', git, 'base', ref): return 3
    if '--head' in a:   # the verdict on one commit's committed data alone (check-size -Head asks it per commit)
        return numbers.head_mode('check-structure', git, a[a.index('--head') + 1],
                                 lambda at: raised(git, ref, at('structure.json'), at('structure-baseline.json')['counts']) if at('structure-baseline.json') else [])
    cfg_path, bl_path = root / 'scripts' / 'structure.json', root / 'scripts' / 'structure-baseline.json'
    try:
        cfg, bl = json.loads(cfg_path.read_text('utf-8')), json.loads(bl_path.read_text('utf-8'))
        if miss := [k for k in NEED if k not in cfg]: raise ValueError(f"structure.json lacks {', '.join(miss)}")
    except (OSError, ValueError) as e:
        print(f'check-structure: cannot read the data ({e})'); return 3
    files = git('ls-files', '-z', '--cached', '--others', '--exclude-standard').stdout.decode('utf-8').split('\0')
    ex = re.compile(cfg['exclude'])
    src = [f for f in sorted(files) if f.endswith(exts(cfg)) and not ex.search(f) and (root / f).is_file()]
    text = {f: (root / f).read_text('utf-8', 'replace').replace('\r\n', '\n') for f in src}
    hm, ho, hc = [], [], {}
    now = scan(cfg, src, text, hm, ho, frozenset(files))
    now.update({f'watch: {k}': v for k, v in check_watch(cfg, root, files, ho).items()})
    now.update({f'reach: {k}': v for k, v in check_reach(cfg, root, files, ho).items()})
    copies, pairs = check_copies(cfg, [f for f in src if f.endswith(tuple(cfg['extensions']))], text, hc)
    now.update({f'copies: {k}': v for k, v in copies.items()})
    if '--report' in a:
        print('\n'.join(hm + ho))
        for (x, y), c in pairs.most_common(cfg['copies']['report']):
            print(f'copy: {x}:{hc[(x, y)][0]} = {y}:{hc[(x, y)][1]} : {c + cfg["copies"]["tokens"] - 1}+ tokens')
    old, bad, why = bl['counts'], 0, {}
    for h in check_generated(root, src, text): print(h); bad += 1
    m = a[a.index('--merge') + 1] if '--merge' in a else None   # the two parents: never the merged tree itself, which holds every site
    merge = (m + '^1', m + '^2') if m else None if git('rev-parse', '-q', '--verify', 'MERGE_HEAD').returncode else ('HEAD', 'MERGE_HEAD')
    side = {}   # merge mode: each parent's counts under today's data
    def fine(k, v):   # merge mode, three-way: a raise up to today's count, no higher than the higher parent's, every site in a parent's file
        if merge and not side: side.update({p: scan(cfg, *tree(git, p, cfg)) for p in merge})
        if merge and k not in why: why[k] = now.get(k, 0) <= max(side[p].get(k, 0) for p in merge) and explained(git, merge, k, now, text, hm + ho)
        return bool(merge) and v <= now.get(k, 0) and why[k]
    new = {k: now[k] for k in sorted(now) if now[k]}   # what --update writes: it judges these, not a stale stored count (S22)
    if '--update' in a:   # a job changed since HEAD: the stored count is of another marker, HEAD's tree under today's stands in for it
        then, jobs = against(git, 'HEAD', cfg, new); old = {**old, **{k: then[k] for k in jobs}}
    for k, v in sorted(now.items()):
        if k.startswith('copies: '): continue
        if v > old.get(k, 0) and fine(k, v): print(f'{k} : {v}, baseline {old.get(k, 0)}: every site stands in {merge[0]} or {merge[1]}, the higher has {max(side[p].get(k, 0) for p in merge)}')
        elif v > old.get(k, 0):
            print(f'{k} : {v}, baseline {old.get(k, 0)}' + ''.join('\n    ' + h for h in (hm + ho) if k.split(': ', 1)[1] in h)[:1500]); bad += 1
    for k in sorted(k for k in now if k.startswith('map: ') and k not in cfg['exceptions']):
        print(f'{k} : no line under exceptions in structure.json (the plan row that ends it)'); bad += 1
    if total(now) > total(old):
        print(f'copies : {total(now)} copied tokens, baseline {total(old)} (--report lists the pairs)'); bad += 1
    for x in raised(git, ref, cfg, new if '--update' in a else old, fine): print(x); bad += 1
    h = git('show', 'HEAD:scripts/structure.json')   # what the guards see changes alone
    if h.returncode == 0 and git('rev-parse', '-q', '--verify', 'MERGE_HEAD').returncode:
        was = json.loads(h.stdout.decode('utf-8'))
        other = [l[3:] for l in git('status', '--porcelain').stdout.decode('utf-8').splitlines() if l[3:].strip('"') not in ('scripts/structure.json', 'scripts/structure-baseline.json')]
        if any(was.get(k) != cfg.get(k) for k in ALONE) and other:
            print(f'the guard data changes ({", ".join(k for k in ALONE if was.get(k) != cfg.get(k))}): commit the structure data alone, not with {other[0]}'); bad += 1
    if bad:
        print(f'check-structure: {bad} over'); return 1
    lower = sorted(k for k, v in old.items() if now.get(k, 0) < v)
    if '--update' in a:
        for k in now:
            if now[k] > bl['counts'].get(k, 0): print(f'{k} : entry {bl["counts"].get(k, 0)} -> {now[k]}')   # copies moved between parts, a changed marker
        bl['counts'] = new
        bl_path.write_bytes((json.dumps(bl, indent=2) + '\n').encode('utf-8'))
        print(f'check-structure: baseline updated ({len(lower)} lowered)'); return 0
    print(f'check-structure: ok ({len(src)} files; edges outside the map {sum(v for k, v in now.items() if k.startswith("map: "))}, '
          f'second owners {sum(v for k, v in now.items() if k.startswith("owner: "))}, copied tokens {total(now)}'
          + (f'; {len(lower)} went down: run check-size -Update to lower the baseline)' if lower else ')'))
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
