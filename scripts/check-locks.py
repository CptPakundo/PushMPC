"""check-locks.py: the lock scan beside check-size.ps1 (which calls it). Scope, entry locks and the two ratchets are data in
locks-baseline.json. Members = every m_<name> in the scope's header; body files = every other .cpp/.h in its folder (comments
and string literals stripped). A write = the member (with [..], . or -> chains) before an assignment operator or ++/--, after
++/--, or before a call of a mutating method ("mutators").
  writers: the members written in 2+ body files.
  mixed:   the lockset rule: per member (not atomic, not a mutex), the locks held at each site = the guard scopes around it
           (lock_guard / unique_lock / scoped_lock / CAutoLock until the scope ends or .unlock()) + the function's entry set
           (the intersection over its call sites of the locks held there + the caller's entry set; "entry" rows add a base
           class's lock); a member written somewhere with no lock common to all its sites outside the "ctor" functions.
  CoreOwn: every CoreOwn( site holds m_coreLock.
Both lists may only shrink: a member the scan finds that its list lacks is over; --update writes the lists the scan finds (never
adds: it runs only when nothing is over); --base REF: no list holds a member REF's lacks. The "selftest" rows (code, expected
mixed list) run first; a failing row is exit 3 (the instrument, not the tree).
A try-lock (try_to_lock / defer_lock) is held after `if (!g.owns_lock()) <leave>` and in `if (g.owns_lock() && ...) <then>`; a bare
member argument to a reference parameter of the one function in the scope with that name and argument count counts at its sites of that parameter
(a guard there on a parameter passed a mutex member holds that member). A call inside a thread starter's arguments ("threads")
runs on the new thread: it passes no locks to its callee. Not seen: `x = g.try_lock()`, other lambdas run elsewhere, calls
through pointers.
    py -3 -I -B check-locks.py [--root R] [--base REF] [--update] [--list] [--sites]   (--list: W and X lines; --sites: every site)
    py -3 -I -B check-locks.py [--root R] --base REF --head REF   (the base rule alone on HEAD's committed data, no scan)"""
import sys, re, json, bisect, subprocess
from pathlib import Path

def strip(t):
    t = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), t, flags=re.S)
    t = re.sub(r'"(?:\\.|[^"\\\n])*"', '""', t)
    t = re.sub(r"'(?:\\.|[^'\\\n])'", "''", t)
    return re.sub(r"//[^\n]*", "", t)

CHAIN = r"(?:\s*\[[^\]\n]*\])*(?:\s*(?:\.|->)\s*[A-Za-z_]\w*(?:\s*\[[^\]\n]*\])*)*"
ACQ = re.compile(r"(?:std::)?(?:lock_guard|unique_lock|scoped_lock)\s*<[^;>]*>\s*(\w+)\s*[({]\s*&?\s*([\w.>-]+)\s*(,[^;)]*)?[)}]"
                 r"|CAutoLock\s+(\w+)\s*\(\s*&?\s*([\w.>-]+)\s*\)")

def then_end(t, i):   # i: an opening "(" -> (its ")", the statement after it: start, end)
    d = 0
    for c in range(i, len(t)):
        d += (t[c] == "(") - (t[c] == ")")
        if d == 0: break
    b = c + 1
    while b < len(t) and t[b].isspace(): b += 1
    d = 0
    for e in range(b, len(t)):
        d += (t[e] in "({[") - (t[e] in ")}]")
        if d == 0 and (t[e] == "}" if t[b] == "{" else t[e] == ";"): return c, b, e + 1
    return c, b, len(t)

def args(s):   # a parameter or argument list split at its top-level commas
    out, d, cur = [], 0, ""
    for ch in s.replace("->", ".."):
        d += (ch in "(<[{") - (ch in ")>]}")
        if ch == "," and d == 0: out.append(cur); cur = ""
        else: cur += ch
    return [x.strip() for x in out + [cur]]

def by_ref(t, s, e, defs):   # t[s:e] a bare argument of a call to the one definition of that name and argument count, at a reference parameter
    if not (re.search(r"[(,]\s*$", t[max(0, s - 80):s]) and re.match(r"\s*[,)]", t[e:])): return None
    d, i = 0, s - 1
    while i >= 0:   # the call's "("
        d += (t[i] == ")") - (t[i] == "(")
        if d < 0: break
        i -= 1
    g = re.search(r"(?:^|[^\w.>])(\w+)\s*$", t[:max(i, 0)])
    av = args(t[i + 1:then_end(t, i)[0]]) if i >= 0 else []
    one = [x for x in defs.get(g.group(1), []) if len(x[1]) == len(av)] if g else []
    if len(one) != 1: return None
    ps, k = one[0][1], len(args(t[i + 1:s] + "x")) - 1
    if not ps[k][1] or not ps[k][0]: return None
    return one[0], ps[k][0], {p[0]: a for p, a in zip(ps, av) if re.fullmatch(r"m_\w+", a)}

def scan(hdr, files, cfg):   # hdr: stripped header text; files: {name: stripped text}. -> (writers, mixed {m: (lock, with, without)}, CoreOwn sites without m_coreLock)
    members = sorted(set(re.findall(r"\bm_[A-Za-z0-9_]+\b", hdr)))
    wpat = lambda e: re.compile(rf"\b{e}\b{CHAIN}\s*(?:[-+*/|&^]|<<|>>)?=(?!=)|\b{e}\b{CHAIN}\s*(?:\+\+|--)|(?:\+\+|--)\s*\b{e}\b"
                                rf"|\b{e}\b{CHAIN}\s*(?:\.|->)\s*(?:{cfg['mutators']})\s*\(")
    names = lambda d: set(re.findall(r"\bm_\w+\b", re.sub(r"\{[^{}]*\}|\([^()]*\)|=[^,]*", "", d)))
    atomic = {n for d in re.findall(r"std::atomic\s*<[^;]*?>\s+([^;]*);", hdr) for n in names(d)}
    mutex = {n for d in re.findall(r"(?:std::(?:mutex|recursive_mutex|condition_variable)|CCritSec)\s+([^;]*);", hdr) for n in names(d)}
    entry_rows = {k: set(v) for k, v in cfg.get("entry", {}).items()}
    funcs, defs, parsed = {}, {}, {}   # pass 1: guard scopes per file; defs: function name -> [(file, parameters, body start, end)]
    for name, t in files.items():
        nl = [i for i, c in enumerate(t) if c == "\n"]
        ev = [(m.start(), "a", m) for m in ACQ.finditer(t)] + [(m.start(), "u", m.group(1)) for m in re.finditer(r"\b(\w+)\s*\.\s*unlock\s*\(", t)]
        for m in re.finditer(r"\bif\s*(\()\s*(!\s*)?(\w+)\s*\.\s*owns_lock\s*\(\s*\)\s*(?=&&|\))", t):   # a try-lock checked
            c, b, e = then_end(t, m.start(1))
            if not m.group(2): ev += [(m.end(), "h", m.group(3)), (e, "u", m.group(3))]   # held in the && tail and the then-statement
            elif not t[m.end():c].strip() and re.search(r"(?:^|[;{}])\s*(?:return|continue|break|throw)\b[^;]*;\s*\}?\s*$", t[b:e]): ev.append((e, "h", m.group(3)))   # held after a leave
        ev = sorted(ev + [(i, c, None) for i, c in enumerate(t) if c in "{}"], key=lambda x: x[0])
        spans, stack, fn, last, tries = [], [], None, 0, {}   # spans: (start, end, func, frozenset held); stack frames: {guard: mutex}
        held_now = lambda: frozenset(x for f in stack for x in f.values())
        for pos, k, m in ev:
            if k in "auh":
                if fn is None or not stack: continue
                spans.append((last, pos, fn, held_now())); last = pos
                if k == "u":   # the guard releases its mutex here
                    for f in stack: f.pop(m, None)
                elif k == "h":
                    if m in tries: stack[-1][m] = tries[m]
                else:
                    var, mx, opt = (m.group(1), m.group(2), m.group(3) or "") if m.group(1) else (m.group(4), m.group(5), "")
                    if "try_to_lock" in opt or "defer_lock" in opt: tries[var] = mx   # held only where owns_lock() says so
                    else: stack[-1][var] = mx
            elif k == "{":
                if fn is None:
                    sig = t[max(t.rfind(";", 0, pos), t.rfind("}", 0, pos), t.rfind("{", 0, pos)) + 1:pos]
                    g = re.search(r"(~?\w+)\s*\(", sig)
                    if not g or re.match(r"\s*(?:namespace|struct|class|enum|extern)\b", sig): continue
                    fn, stack, last, tries, fstart, prm = g.group(1), [], pos, {}, pos, sig[g.end():]
                spans.append((last, pos, fn, held_now())); last = pos
                stack.append({})
            else:
                if fn is None or not stack: continue
                spans.append((last, pos, fn, held_now())); last = pos
                stack.pop()
                if not stack:
                    funcs.setdefault(fn, []).append(name)
                    ps = [(re.findall(r"\w+", p.split("=")[0]) or [""])[-1:] + ["&" in p] for p in args(prm[:prm.rfind(")")])]
                    defs.setdefault(fn, []).append((name, ps, fstart, pos)); fn = None
        starts = [s[0] for s in spans]
        def at(i, spans=spans, starts=starts):   # the span around i; none before the first (index -1 would wrap to the last)
            k = bisect.bisect_right(starts, i) - 1
            return spans[k] if k >= 0 and spans[k][1] > i else None
        parsed[name] = (at, lambda i, nl=nl: bisect.bisect_right(nl, i - 1) + 1)
    written, sites, calls, coreown = {}, [], [], []   # pass 2: sites (member, file, line, write, func, lexical held)
    for name, t in files.items():
        at, line = parsed[name]
        for m in members:
            if m not in t: continue
            ws = {x.start() for x in wpat(re.escape(m)).finditer(t)}
            if ws: written.setdefault(m, set()).add(name)
            if m in atomic or m in mutex: continue
            for x in re.finditer(rf"\b{re.escape(m)}\b", t):
                s = at(x.start())
                if not s: continue
                callee = by_ref(t, x.start(), x.end(), defs)   # a bare argument to a reference parameter: the callee's sites of it
                if not callee: sites.append((m, name, line(x.start()), x.start() in ws, s[2], s[3])); continue
                (cf, ps, b, e), pn, argv = callee
                cat, cline = parsed[cf]; ct = files[cf]; cws = {y.start() for y in wpat(re.escape(pn)).finditer(ct, b, e)}
                for y in re.finditer(rf"\b{re.escape(pn)}\b", ct[:e]):
                    cs = cat(y.start()) if y.start() > b else None
                    if cs: sites.append((m, cf, cline(y.start()), y.start() in cws, s[2], s[3] | {argv.get(l, l) for l in cs[3]}))
        runs = [then_end(t, x.end() - 1)[:1] + (x.end(),) for x in re.finditer(rf"\b(?:{cfg['threads']})\s*\(", t)]   # thread starters' argument spans
        for x in re.finditer(r"(?<![\w.>])(?:this\s*->\s*)?(\w+)\s*\(", t):
            s = at(x.start())
            if s and any(b < x.start() < c for c, b in runs): calls.append((x.group(1), "<thread>", frozenset()))   # runs on the new thread: no caller's locks
            elif s: calls.append((x.group(1), s[2], s[3]))
        for x in re.finditer(r"\bCoreOwn\s*\(", t):
            s = at(x.start())
            if s: coreown.append((name, line(x.start()), s[2], s[3]))
    TOP = None   # greatest fixpoint: a function's entry set = intersection over its call sites of (held there + the caller's entry)
    called = {c for c, f, h in calls if c in funcs and c != f}
    entry = {f: (TOP if f in called else set()) for f in funcs}
    while True:   # the sets only shrink, so it ends
        new = {}
        for f in funcs:
            if f not in called: new[f] = set(); continue
            acc = TOP
            for c, g, h in calls:
                if c != f or g == f: continue
                e = entry.get(g, set()); s = None if e is TOP else set(h) | e | entry_rows.get(g, set())
                acc = s if acc is TOP else (acc if s is None else acc & s)
            new[f] = acc
        if new == entry: break
        entry = new
    held = lambda f, h: set(h) | (entry.get(f) or set()) | entry_rows.get(f, set())
    bad = [f"{a}:{b}" for a, b, f, h in coreown if "m_coreLock" not in held(f, h)]
    by = {}
    for m, fl, ln, w, f, h in sites:
        if f not in cfg.get("ctor", []): by.setdefault(m, []).append((fl, ln, w, held(f, h)))
    mixed = {}
    for m in sorted(by):
        ss = by[m]
        if not any(w for _, _, w, _ in ss): continue
        locks = [l for *_, h in ss for l in h if l.startswith("m_")]
        if not locks or set.intersection(*[set(h) for *_, h in ss]): continue   # no lock common to all sites
        L = max(sorted(set(locks)), key=locks.count)
        fmt = lambda c: " ".join(f"{fl.split('.')[0]}:{ln}{'w' if w else 'r'}" for fl, ln, w, h in ss if c(h))
        mixed[m] = (L, fmt(lambda h: L in h), fmt(lambda h: L not in h))
    return {m: sorted(f) for m, f in written.items() if len(f) >= 2}, mixed, bad, [(m, fl, ln, w, f, held(f, h)) for m, fl, ln, w, f, h in sites]

def selftest(cfg):   # each row: a header, body files and the mixed list the scan must give
    fails = []
    for i, r in enumerate(cfg.get("selftest", [])):
        _, mixed, _, _ = scan(strip(r["header"]), {n: strip(t) for n, t in r["files"].items()}, {**cfg, **r.get("cfg", {})})
        if sorted(mixed) != sorted(r["mixed"]): fails.append(f"check-locks: self-test row {i} ({r['why']}) failed: mixed {sorted(mixed)}, expected {sorted(r['mixed'])}")
    return fails

def raised(git, ref, bl):   # no list holds a member the base's lacks; a base older than the gate: the stored lists alone judge
    r = git("show", ref + ":scripts/locks-baseline.json")
    if r.returncode: return []
    then = json.loads(r.stdout.decode("utf-8"))
    return [f"{m} : on the {k} list, not on it in {ref}" for k in ("writers", "mixed") for m in sorted(set(bl[k]) - set(then[k]))]

def main(a):
    root = Path(a[a.index("--root") + 1] if "--root" in a else Path(__file__).resolve().parents[1])
    git = lambda *c: subprocess.run(["git", "-C", str(root), *c], capture_output=True)
    ref = a[a.index("--base") + 1] if "--base" in a else "HEAD"
    if "--head" in a:   # check-size -Head asks it per commit
        h = a[a.index("--head") + 1]
        if git("rev-parse", "--verify", "-q", h + "^{commit}").returncode: print(f"check-locks: head {h} not found"); return 3
        r = git("show", f"{h}:scripts/locks-baseline.json")
        try: out = raised(git, ref, json.loads(r.stdout.decode("utf-8"))) if r.returncode == 0 else []
        except (ValueError, KeyError) as e: print(f"check-locks: cannot read the data at {h} ({e})"); return 3
        print("\n".join(out + [f"check-locks: verdict {len(out)} raised"])); return 1 if out else 0
    bl_path = root / "scripts" / "locks-baseline.json"
    try:
        bl = json.loads(bl_path.read_text("utf-8")); src = root / bl["scope"]["dir"]; hdr_name = bl["scope"]["header"]
        hdr = strip((src / hdr_name).read_text("utf-8", "replace"))
        files = {p.name: strip(p.read_text("utf-8", "replace")) for p in sorted(src.iterdir()) if p.suffix in (".cpp", ".h") and p.name != hdr_name}
    except (OSError, ValueError, KeyError) as e:
        print(f"check-locks: cannot read the data ({e!r})"); return 3
    fails = selftest(bl)
    if fails: print("\n".join(fails)); return 3
    writers, mixed, bad, sites = scan(hdr, files, bl)
    if "--list" in a:
        for m, f in sorted(writers.items()): print("W", m, " ".join(f))
        for m, (L, w, wo) in mixed.items(): print(f"X {m} {L}  with: {w}  without: {wo}")
    if "--sites" in a:   # every member site: file:line, write or read, function, the locks held there
        for m, fl, ln, w, f, h in sites: print("S", m, f"{fl}:{ln}", "w" if w else "r", f, ",".join(sorted(h)) or "-")
    out = [f"{m} : written by 2+ files, not in the baseline" for m in sorted(set(writers) - set(bl["writers"]))]
    out += [f"{m} : mixed, not in the baseline" for m in sorted(set(mixed) - set(bl["mixed"]))]
    out += [f"{s} : CoreOwn without m_coreLock" for s in bad]
    if git("rev-parse", "--verify", "-q", ref + "^{commit}").returncode: print(f"check-locks: base {ref} not found"); return 3
    out += raised(git, ref, bl)
    if out:
        print("\n".join(out + [f"check-locks: {len(out)} over"])); return 1
    if "--update" in a:
        bl["writers"], bl["mixed"] = sorted(writers), sorted(mixed)
        bl_path.write_bytes((json.dumps(bl, indent=2) + "\n").encode("utf-8"))
        print(f"check-locks: baseline updated (writers {len(writers)}, mixed {len(mixed)})"); return 0
    lower = len(bl["writers"]) - len(writers) + len(bl["mixed"]) - len(mixed)
    print(f"check-locks: ok (writers {len(writers)}, mixed {len(mixed)}, CoreOwn {len(bad)} unheld"
          + (f"; {lower} went down: run check-size -Update to lower the baseline)" if lower else ")"))
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
