"""arc-move.py [--check] [repo]: the folder layout move, driven by scripts/arc-move-map.txt (one generic path rewrite).

1. git mv every "<old> -> <new>" of the map whose old folder still exists (idempotent: a second run moves nothing), merged
   into a target that already holds files; a file tracked at both paths stops the run.
2. Rewrites every path token in tracked text files (includes, CMake lists, workflows, scripts, baselines, docs) that
   resolves to an OLD tracked path, from the repo root or from the file's own (old) folder; the new token is the mapped
   path, re-made relative to the file's new folder when it was relative. Paths that do not resolve to a tracked file or
   folder (build outputs such as <build>/pushmpc/pushcore.dll) are left alone and listed for review.
3. "literal" map rules apply exact replacements for bare folder names; "loose" globs rewrite untracked paths too.
4. "anchor <prefix> root|dir": a token behind a listed shell variable or mount resolves only from the repo root or only from the
   file's own folder (the root itself counts, so a moved script's way back to the root is re-made); behind any other $NAME/ it is a
   variable, not a path. "cut <char>": a token ending at that char (a glob, a variable) names tracked files by prefix.
5. Only a path is rewritten: a bare folder name (no separator inside) is a product, log or install name and goes to the review
   list unless an anchor, a bare context, a cut or a loose file makes it a path; a token keeps its own escaping (all-doubled
   backslashes stay doubled, mixed separators go to review). "rootcall <name>": the arguments of that helper are root paths.
   A variable set to a path (set(NAME "..."), set "NAME=...", NAME=...) keeps its uses: ${NAME}/x, %NAME%/x (either separator), $NAME/x resolve
   against the value's old path and are re-made relative to its new one when x left it. Quoted parts given to join(...)
   that name a tracked path ("vsplugin", "tools") become the new path's parts.
6. Every tracked text file is scanned unless a map "skip <glob> <reason>" names it; a $NAME/<old folder> token behind an unlisted
   variable is listed (a map anchor makes it a path). A "bare" context ending in a space is an argument, so it also matches
   quoted (-S "old") and in a quoted argument list ("-S", "old"); every quoted whole old top name left as it is gets listed.
--check: change nothing; print what would be rewritten (0 after a complete move) with each bare-context rewrite's line, the
review list, the unlisted variables, the quoted old names, every tracked file not scanned with its reason, and every
Formula line over brew audit's line limit. Exit 1 if a rewrite or an over-long Formula line is left.
"""
import fnmatch, os, posixpath, re, subprocess, sys

ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
CHECK = "--check" in sys.argv
REPO = os.path.abspath(ARGS[0] if ARGS else os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
MAP = "scripts/arc-move-map.txt"
SELF = {MAP, "scripts/arc-move.py"}


def git(*a):
    return subprocess.run(["git", "-C", REPO, *a], check=True, capture_output=True, text=True).stdout


moves, loose, literal, outs, bares, bases, anchors, cuts, rootcalls, skips = [], [], [], [], [], [], [], set(), [], []
for ln in open(os.path.join(REPO, MAP), encoding="utf-8"):
    ln = ln.split("#", 1)[0].strip() if not ln.lstrip().startswith("#") else ""
    if not ln:
        continue
    if ln.startswith("loose "):
        loose.append(ln[6:].strip())
    elif ln.startswith("skip "):  # skip <glob> <reason>: a tracked text file left as it is (every other one is scanned)
        skips.append(ln[5:].split()[0])
    elif ln.startswith("base "):  # base <old file glob> <old dir>: an included file resolves against its includer
        bases.append(tuple(ln[5:].split()))
    elif ln.startswith("out "):
        outs.append(ln[4:].strip())
    elif ln.startswith("bare "):
        bares.append(ln[5:].rstrip("|") if ln.endswith("|") else ln[5:])
    elif ln.startswith("anchor "):
        a, kind = ln[7:].rsplit(" ", 1)  # each anchor in both separators (repo/ and repo\, $PSScriptRoot/ and $PSScriptRoot\)
        anchors += [(v.encode(), kind) for v in dict.fromkeys([a, a.replace("/", "\\")])]
    elif ln.startswith("rootcall "):
        rootcalls.append(ln[9:].strip().encode())
    elif ln.startswith("cut "):
        cuts.add(ln[4:].strip().encode())
    elif ln.startswith("literal "):
        g, rest = ln[8:].split(" ", 1)
        o, n = rest.split(" => ")
        literal.append((g, o, n))
    elif " -> " in ln:
        o, n = ln.split(" -> ")
        moves.append((o.strip(), n.strip()))
moves.sort(key=lambda m: -len(m[0]))
inverse = sorted(((n, o) for o, n in moves), key=lambda m: -len(m[0]))


def remap(p, table):
    for o, n in table:
        if p == o or p.startswith(o + "/"):
            return n + p[len(o):]
    return p


def moved(p):
    return any(p == o or p.startswith(o + "/") for o, _ in moves)


# old tracked set (before or after the move: new paths are mapped back)
files = git("ls-files", "-z").split("\0")[:-1]
PRE = set(files)
old_files = {remap(f, inverse) for f in files}
old_all = set(old_files)
old_all.add(".")  # the repo root: a moved file's relative way back to it changes
for f in old_files:
    d = posixpath.dirname(f)
    while d and d not in old_all:
        old_all.add(d)
        d = posixpath.dirname(d)

# 1. moves (deepest first so vsplugin/engines leaves before vsplugin)
PENDING = [(o, n) for o, n in moves if git("ls-files", o).strip()]  # none: the tree is already in the new layout


def merge_move(o, n):  # a missing target takes the entry whole; an existing one (a split landed there) is entered and merged
    if not os.path.exists(os.path.join(REPO, n)):
        os.makedirs(os.path.dirname(os.path.join(REPO, n)) or REPO, exist_ok=True)
        return git("mv", o, n)
    for e in sorted({f[len(o) + 1:].split("/")[0] for f in git("ls-files", o).splitlines()}):
        merge_move(f"{o}/{e}", f"{n}/{e}")


for o, n in PENDING:  # only a file tracked at both paths stops the move (untracked build output in the target does not)
    both = {f[len(o):] for f in git("ls-files", o).splitlines()} & {f[len(n):] for f in git("ls-files", n).splitlines()}
    if both:
        sys.exit(f"arc-move: {o} and {n} both hold {min(both)[1:]}")
    print(f"move {o} -> {n}")
    if not CHECK:
        merge_move(o, n)
if not CHECK:
    files = git("ls-files", "-z").split("\0")[:-1]
cur_all = {d for f in files for d in [f] + [f.rsplit("/", k)[0] for k in range(1, f.count("/") + 1)]}

TOKEN = re.compile(rb"[A-Za-z0-9_.\-/\\]+")
# a variable set to a path (CMake set(NAME "..."), cmd set "NAME=...", shell NAME=...) and its uses ${NAME}/ %NAME%\ $NAME/
VARDEF = re.compile(rb'set\(\s*(\w+)\s+"([^"\n]*)"|set\s+"(\w+)=([^"\n]*)"|(?m:^[ \t]*(?:export[ \t]+)?)(\w+)="?([^"\s;]*)')
VARUSE = re.compile(rb"\$\{(\w+)\}$|%(\w+)%$")
PARTS = re.compile(rb"(join\([^\n]*?)((['\"])[\w.\-]+\3(?:\s*,\s*\3[\w.\-]+\3)+)")
TOP = {o.split("/")[0] for o, _ in moves}
PFX = b"|".join([re.escape(a) for a, k in anchors if k == "root"] + [b""])  # a split glob may sit behind a root anchor
changed, review, hits = [], [], 0


def known(r, is_loose, from_moved=False, glob=False):
    if from_moved and r in old_all:  # a relative path out of a moved folder changes even when its target stays
        return True
    if not moved(r):
        return False
    if r in old_all or is_loose or any(fnmatch.fnmatch(r, g) for g in outs):
        return True
    if glob and any(f.startswith(r) for f in old_files):  # a glob such as dir/tool_name* names tracked files by prefix
        return True
    return any(r == o for o, _ in moves)


RESOLVED = [None]  # the old tracked path the last rewrite_token call resolved (a variable's value), else None


def rewrite_token(tok, f_old, f_new, is_loose, glob=False, anchor=None, psep="/", var=None):
    RESOLVED[0] = None
    t = tok.decode("latin-1")
    tail = ""
    while t and t[-1] in ".,-" and not t.endswith(".."):
        tail, t = t[-1] + tail, t[:-1]
    if "/" not in t and "\\" not in t and not anchor:
        return None
    runs = {len(x) for x in re.findall(r"\\+", t)}  # a string's own escaping: all-doubled backslashes stay doubled
    if len(runs) > 1 or (runs and "/" in t):
        review.append((f_new, t))
        return None
    sep = ("\\" * runs.pop()) if runs else ("\\" if psep == "\\" and t else "/")
    u = t.replace(sep, "/") if sep != "/" else t
    lead = u[: len(u) - len(u.lstrip("/"))]
    body = u[len(lead):]
    trail = body[len(body.rstrip("/")):]
    body = body.rstrip("/")
    if not body:
        return None
    if "/" not in body and body not in (".", "..") and not (anchor or (glob and trail and not tail) or is_loose or var):  # a bare folder name is a product, log or install name
        if body.split("/")[0] in TOP:
            review.append((f_new, t))
        return None
    if var is not None:  # a use ${NAME}/x of a variable whose value named old path var: rewritten only when x leaves it
        r = posixpath.normpath(posixpath.join(var, body))
        RESOLVED[0] = r
        new, vnew = remap(r, moves), remap(var, moves)
        if not moved(r) or new == vnew or new.startswith(vnew + "/") or (r not in old_all and not glob):
            return None
        res = lead + posixpath.relpath(new, vnew) + trail
        return (res.replace("/", sep) + tail).encode("latin-1")
    if not PENDING and anchor != "dir" and not body.startswith(".") and posixpath.normpath(body) in cur_all:
        return None  # already moved: a token naming a current tracked path from the root is final (idempotent rerun)
    cands = []
    b_old = next((d for g, d in bases if fnmatch.fnmatch(f_old, g)), posixpath.dirname(f_old))
    rel = posixpath.normpath(posixpath.join(b_old, body))
    root = posixpath.normpath(body)
    if anchor:
        cands = [("root" if anchor == "root" else "rel", root if anchor == "root" else rel)]
    elif body.startswith("."):
        cands = [("rel", rel), ("root", root)]
    else:
        cands = [("root", root), ("rel", rel)]
    for kind, r in cands:
        if r.startswith("..") or not known(r, is_loose, kind == "rel" and remap(b_old, moves) != b_old, glob):
            continue
        RESOLVED[0] = r
        new = remap(r, moves)
        if kind == "rel":
            b_new = remap(b_old, moves) if b_old != posixpath.dirname(f_old) else posixpath.dirname(f_new)
            out = posixpath.relpath(new, b_new or ".")
            if body.startswith("./") and not out.startswith("."):
                out = "./" + out
        else:
            out = new
        if out == body:
            return None
        res = (lead + out + trail).replace("/", sep)
        return (res + tail).encode("latin-1") if res != t else None
    first = root.split("/")[0]
    if first in TOP and not root.startswith(".."):
        review.append((f_new, t))
    return None


skipped, unlisted = [], []  # every tracked file not scanned, with its reason; unlisted $NAME/<old folder> tokens
NL, bare_rows, quoted = b"\n", [], []  # bare-context rewrites (file:line); quoted whole-string old top names left as they are
QUOTED = re.compile(rb"([\"'])(" + b"|".join(re.escape(t.encode()) for t in sorted(TOP)) + rb")\1")
for f in files:
    why = "the tool" if f in SELF else next((f"map skip {g}" for g in skips if fnmatch.fnmatch(f, g)), None)
    path = os.path.join(REPO, f)
    try:
        data = open(path, "rb").read() if why is None else b""
    except OSError:
        why = "unreadable"
    if why is None and b"\0" in data[:8192]:
        why = "binary"
    if why:
        skipped.append((f, why))
        continue
    f_old = f if f in PRE else remap(f, inverse)  # a file that sat at a target before the move (a split landed there) did not move
    is_loose = any(fnmatch.fnmatch(f, g) for g in loose)

    def sub(m):
        global hits
        tok, s, pre, kind = m.group(0), m.start(), b"", None
        for a, k in anchors:  # the anchor may end before the token ($ROOT/ -> "ROOT/...", ${ROOT}/ -> "/...") or start it (/w/)
            i = next((i for i in range(len(a) + 1) if data_now[max(s - i, 0):s] == a[:i] and tok.startswith(a[i:])), None)
            if i is not None and not (i == 0 and data_now[s - 1:s] == b"$"):  # $repo/ is a variable, not the anchor repo/
                pre, kind = a[i:], k
                break
        if kind is None and any(a <= s < b for a, b in spans):
            kind = "root"  # inside a rootcall helper's argument list
        use = VARUSE.search(data_now[max(s - 64, 0):s]) if kind is None else None
        var = vals.get(next(g for g in use.groups() if g).decode()) if use else None
        if kind is None and data_now[s - 1:s] == b"$" and re.split(rb"[/\\]", tok)[0].decode() in vals:
            pre = re.split(rb"[/\\]", tok)[0]  # $NAME/x: the name is part of the token
            var = vals[pre.decode()]
        if kind is None and var is None and data_now[s - 1:s] == b"$" and (b"/" in tok or b"\\" in tok):
            if re.split(rb"[/\\]", tok)[1].decode("latin-1") in TOP:  # $NAME/<old folder>: listed, an anchor decides
                unlisted.append((f, tok.decode("latin-1")))
            return tok  # $NAME/... or $NAME\...: an unlisted variable, not a path
        psep = "\\" if pre.endswith(b"\\") or (use and use.group(0).endswith(b"\\")) else "/"
        r = rewrite_token(tok[len(pre):], f_old, f, is_loose, data_now[m.end():m.end() + 1] in cuts, kind, psep, var)
        name = next((n for e, n in defs if e == m.end()), None)
        if name and RESOLVED[0]:  # a variable whose value names a tracked path: its uses resolve against that path
            vals[name.decode()] = RESOLVED[0]
        if r is None:
            return tok
        hits += 1
        return pre + r

    new = data
    for o, n in moves:  # a quoted whole-folder glob over a folder that is split by the map names every new part (behind a root anchor too)
        parts = [n] + [n2 for o2, n2 in moves if o2.startswith(o + "/")]
        if len(parts) > 1:
            rx = re.compile(rb"(['\"])(" + PFX + rb")" + re.escape(o.encode()) + rb"/\*\*\1")
            new, k = rx.subn(lambda m: b", ".join(m.group(1) + m.group(2) + p.encode() + b"/**" + m.group(1) for p in parts), new)
            hits += k
            for o2 in (o2 for o2, _ in moves if o2.startswith(o + "/")):  # a JSON scope row {"dir": old} gets one row per part
                rx = re.compile(rb'\{[^{}]*"dir": "' + re.escape(o.encode()) + rb'"[^{}]*\}')
                new, k = rx.subn(lambda m: m.group(0) + b", " + m.group(0).replace(b'"dir": "' + o.encode() + b'"', b'"dir": "' + o2.encode() + b'"'), new)
                hits += k
    def join_parts(m):  # quoted parts given to a join(...) ("vsplugin", "tools") that name a tracked path of two or more parts
        global hits
        q, parts = m.group(3), re.findall(rb"[\"']([^\"']*)[\"']", m.group(2))
        p = b"/".join(parts).decode("latin-1")
        if p not in old_all or not moved(p):
            return m.group(0)
        hits += 1
        return m.group(1) + b", ".join(q + x.encode() + q for x in remap(p, moves).split("/"))

    new = PARTS.sub(join_parts, new)
    data_now = new
    spans = [(i.end(), new.find(b")", i.end())) for c in rootcalls for i in re.finditer(re.escape(c) + rb"\(", new)]
    defs = [(d.end(k + 1), d.group(k)) for d in VARDEF.finditer(new) for k in (1, 3, 5) if d.group(k)]
    vals = {}
    new = TOKEN.sub(sub, new)
    def bare_hit(m, nn):  # the name's own span is replaced; every rewrite is listed with its line
        bare_rows.append(f"{f}:{m.string.count(NL, 0, m.start()) + 1}: {m.group('old').decode()} -> {nn}")
        return m.group(0)[: m.start("old") - m.start()] + nn.encode()
    for ctx in bares:  # a bare top-level folder name after a known context (cmake -S, working-directory:, cd)
        c = ctx.encode()  # a context ending in a space is an argument: also quoted (-S "old") or in a quoted list ("-S", "old")
        c = rb"(?:" + re.escape(c) + rb"[\"']?|(?P<q>[\"'])" + re.escape(c.rstrip()) + rb"(?P=q)\s*,\s*(?P=q))" if c.endswith(b" ") else re.escape(c)
        for o, n in moves:
            if "/" in o:
                continue
            rx = re.compile(c + rb"(?P<old>" + re.escape(o.encode()) + rb")(?![A-Za-z0-9_.\-/\\])")
            nn = n.replace("/", "\\") if f.endswith((".cmd", ".bat")) else n
            new, k = rx.subn(lambda m: bare_hit(m, nn), new)
            hits += k
    quoted += [(f, new.count(b"\n", 0, q.start()) + 1, q.group(2).decode()) for q in QUOTED.finditer(new)]
    for g, o, n in literal:
        if fnmatch.fnmatch(f, g) and o.encode() in new:
            hits += new.count(o.encode())
            new = new.replace(o.encode(), n.encode())
    if new != data:
        changed.append(f)
        if not CHECK:
            open(path, "wb").write(new)

print(f"arc-move: {len(changed)} files, {hits} path tokens {'to rewrite' if CHECK else 'rewritten'}")
for f in changed if CHECK else []:
    print("  would change", f)
for r in bare_rows:
    print("  bare", r)
print(f"review (old folder names that resolve to no tracked path, left as they are): {len(review)}")
for f, t in sorted(set(review)):
    print(f"  {f}: {t}")
print(f"unlisted variables ($NAME/<old folder>, not rewritten; a map anchor makes one a path): {len(unlisted)}")
for f, t in unlisted:
    print(f"  {f}: ${t}")
print(f"quoted old names (a whole quoted old top folder name, left as a product, install or stage name; read them): {len(quoted)}")
for f, ln, t in quoted:
    print(f"  {f}:{ln}: \"{t}\"")
print(f"not scanned (tracked files left as they are): {len(skipped)}")
for f, why in skipped:
    print(f"  {f}: {why}")
# a rewrite can push a formula line past brew audit's limit (apple run 49160300620): Homebrew's Library/.rubocop.yml
# Layout/LineLength (Max 118, its AllowedPatterns) with rubocop's AllowHeredoc and AllowURI defaults
RB_ALLOWED = ('#: ', ' url "', ' mirror "', ' plist_options ', ' executable: "', ' font "', ' homepage "', ' name "', ' pkg "',
              ' pkgutil: "', '    sha256 cellar: ', '    sha256  ', '#{language}', '#{version.', ' "/Library/Application Support/',
              '"/Library/Caches/', '"/Library/PreferencePanes/', ' "~/Library/Application Support/', '"~/Library/Caches/',
              '"~/Library/Containers', '"~/Application Support')
wide = []
for f in (f for f in git("ls-files", "-z").split("\0")[:-1] if fnmatch.fnmatch(f, "Formula/*.rb")):
    end = None  # inside a heredoc body: its closing word
    for ln, line in enumerate(open(os.path.join(REPO, f), encoding="utf-8").read().split("\n"), 1):
        if end:
            end = None if line.strip() == end else end
            continue
        if len(line) > 118 and not any(p in line for p in RB_ALLOWED) and not re.search(r"https?://\S*$", line):
            wide.append(f"{f}:{ln}: {len(line)}/118")
        m = re.search(r"<<[~-]?([A-Z_]+)\b", line)
        end = m.group(1) if m else None
print(f"over the line limit (brew audit, Formula): {len(wide)}")
for w in wide:
    print("  width", w)
sys.exit(1 if CHECK and (hits or wide) else 0)
