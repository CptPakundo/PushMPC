#!/usr/bin/env python3
"""run-tests.py: the ONE way to start the test suites, here and in every CI step. tests/suites.json is the one table of them.

  run-tests.py --tip <tip folder> [<suite or layer>...]    each row's own component tree under that folder (no name = every row that has one), side by side
  run-tests.py --in <build folder>... <suite or layer>...  the programs are found by name in these folders (first on top, else below; two of one name = red)
                                                           a layer takes the suites whose program is there and says how many are not; a suite named here must be there
                                                           at:<component> names every suite of that component of a tip folder (tests/suites.json "at")
  run-tests.py --self-test                                 planted suites: a red, a crashed, an empty, a cut-short, a slow, a skipping and a missing one must end red
Options: --log <folder> keeps each suite's whole output as <suite>.txt; --args="<a b>" replaces the rows' arguments; --via="<program ...>"
starts the suite through a program (another architecture, another shell); --skips="<pattern>": a part that did not run and does not match it is red;
--seed <folder> is copied into each suite's data folder first.

Green = exit 0 AND the suite's verdict line AND at least one check. Each suite has its own clock and a world of its own (app data, scratch, registry root,
deleted after it), so no run reaches the real ones and suites run beside each other. One line per suite, one total; exit 1 = a red one, 2 = a wrong call.
On Windows the line also says the processor seconds of the suite and all it started: many of them beside a short clock is work, few are waiting.
NOT RUN: a part a suite skipped (its row's "unrun" lines) is named with its reason on the suite's line and counted in the total, a suite the tip run leaves out is
named too; neither is ever a bare pass. A suite with no more checks than parts it left out did nothing: it is NOT RUN as a whole, and red in a tip folder, where all it needs belongs."""
import argparse, json, os, re, shutil, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
WIN = os.name == 'nt'
MARK = re.search(rb'kMark\[\] = "(.+)"', (REPO / 'tests/support/own_world.cpp').read_bytes())[1] if WIN else b''   # in every program that starts itself in a world of its own
NOTHING = 'nothing of it ran'
HIDDEN = {'creationflags': subprocess.CREATE_NO_WINDOW} if WIN else {}
SHELLS = {'.js': ['node'], '.py': [sys.executable, '-I', '-B'], '.ps1': ['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File']}


def words(s):
    return [a or b for a, b in re.findall(r'"([^"]*)"|(\S+)', s)]   # "..." holds blanks; a backslash is a character, as in a Windows path


def find(name, row, opt):
    """(the suite's program, None) or (None, why there is none)"""
    file = name + '.exe' if WIN else name
    if 'src' in row: places = [REPO / row['src']]
    elif opt.tip: places = [Path(opt.tip) / row.get('at', '') / file]
    else: places = [Path(d) / file for d in opt.folders]
    hits = [p for p in places if p.is_file()][:1]
    if not hits and 'src' not in row and not opt.tip: hits = sorted({p.resolve() for d in opt.folders for p in Path(d).rglob(file) if p.is_file()})
    if len(hits) == 1: return hits[0].resolve(), None
    return None, f'found {len(hits)} times: {", ".join(map(str, hits))}' if hits else f'missing: {", ".join(map(str, places)) or file}'


class World:
    """one suite's own app data, scratch and registry root; gone after it"""
    def __init__(self, name, seed):
        self.dir = Path(tempfile.mkdtemp(prefix=f'pm-{name}-')); data = self.dir / 'PushMPC'
        self.scratch = self.dir / 'scratch'; self.scratch.mkdir()
        shutil.copytree(seed, data) if seed else data.mkdir()
        self.parent = re.search(r"^PM_kRegRoot='(.+)'", (REPO / 'scripts/pm_names.sh').read_text(encoding='utf-8'), re.M)[1] + '-run'
        self.key = f'{self.parent}\\{self.dir.name}@{int(time.time())}'   # @<unix time>: how old a killed run's root is
        self.env = dict({k: v for k, v in os.environ.items() if k != 'CURL_HOME'}, LOCALAPPDATA=str(self.dir), PUSHMPC_DATA_DIR=str(data), PUSHMPC_REG_ROOT=self.key, PM_TEST_SCRATCH=str(self.scratch),
                        PUSHMPC_ENGINE_LOG=str(self.scratch / 'engine.log'))   # here: a DLL with its own C runtime never sees a later change. CURL_HOME: a job's rule for its own downloads, never for what a suite judges

    def close(self):
        shutil.rmtree(self.dir, ignore_errors=True)
        if not WIN: return
        import winreg
        subprocess.run(['reg', 'delete', f'HKCU\\{self.key}', '/f'], capture_output=True, **HIDDEN)   # an error = no suite made it
        try: winreg.DeleteKey(winreg.HKEY_CURRENT_USER, self.parent)   # refused while another run's root is in it
        except OSError: pass


class Tree:
    """a started program and all it starts, as one: its processor seconds and its end (a Windows job object, elsewhere the process group)"""
    def __init__(self, p):
        self.p = p
        if not WIN: return
        import ctypes; self.k = ctypes.WinDLL('kernel32', use_last_error=True); self.k.CreateJobObjectW.restype = ctypes.c_void_p
        self.job = ctypes.c_void_p(self.k.CreateJobObjectW(None, None))
        if not self.k.AssignProcessToJobObject(self.job, ctypes.c_void_p(int(p._handle))) and p.poll() is None: p.kill(); raise ctypes.WinError(ctypes.get_last_error())

    def end(self): self.k.TerminateJobObject(self.job, 1) if WIN else os.killpg(self.p.pid, 9)

    def close(self):
        """its processor seconds (user and kernel), None where they are not known"""
        if not WIN: return None
        import ctypes; told = (ctypes.c_int64 * 6)()   # JOBOBJECT_BASIC_ACCOUNTING_INFORMATION: user, kernel, ...
        known = self.k.QueryInformationJobObject(self.job, 1, told, ctypes.sizeof(told), None); self.k.CloseHandle(self.job)
        return (told[0] + told[1]) / 1e7 if known else None


def start(cmd, limit, env, out):
    """(exit code, over its limit, processor seconds or None)"""
    with open(out, 'wb') as f:   # a file, not a pipe: an orphaned child cannot hold the run, and a suite that is cut keeps what it wrote
        p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT, env=env, start_new_session=not WIN, **HIDDEN); tree = Tree(p); cut = False
        try: p.wait(limit)
        except subprocess.TimeoutExpired: tree.end(); cut = True
        return p.wait(), cut, tree.close()


def run(name, row, opt):
    """(why it is red or '', checks or None, seconds, the lines worth printing, the parts that did not run, processor seconds or None); a row's "apart" modules run beside the rest of its suite"""
    if not row.get('apart') or opt.args is not None: return run_one(name, row, opt)
    parts = [('', [a for m in row['apart'] for a in ('--but', m)])] + [(m, ['--module', m]) for m in row['apart']]
    with ThreadPoolExecutor(len(parts)) as pool: done = list(pool.map(lambda p: run_one(name, {**row, 'args': row.get('args', []) + p[1]}, opt, p[0]), parts))
    whys, checks, seconds, lines, off, work = zip(*done)
    idle = [w.startswith(NOTHING) and not opt.tip for w in whys]   # as report judges a whole suite: here the module did not run, which its lines say
    why = whys[0] if all(idle) else '; '.join(f'{m or "the rest"}: {w}' for (m, _), w, i in zip(parts, whys, idle) if w and not i)
    return why, sum(c or 0 for c in checks) or None, max(seconds), sum(lines, []), sum(off, []), None if None in work else sum(work)


def run_one(name, row, opt, part=''):
    """run's answer for one process"""
    program, why = find(name, row, opt)
    if why: return why, None, 0, [], [], None
    if program.suffix == '.exe' and MARK not in program.read_bytes(): return 'started by hand it would use the settings of whoever starts it (tests/support/own_world.cpp is not in it)', None, 0, [], [], None
    world = World(name, opt.seed); out = world.dir / 'out.txt'; began = time.monotonic()
    stub = Path(os.environ.get('PUSHCORE_STUB_DIR') or Path(opt.tip or '.', 'stub/bin/stub')).resolve()
    installed = Path(os.environ.get('LOCALAPPDATA', '.'), 'PushMPC')   # the caller's own, read by the suites that name it
    fill = lambda s: s.format(dir=program.parent, installed=installed, tip=opt.tip or '', exe='.exe' if WIN else '', scratch=world.scratch, stub=stub)
    args = [fill(a) for a in row.get('args', [])] if opt.args is None else words(opt.args)
    for k, v in {**row.get('env', {}), **(row.get('tip_env', {}) if opt.tip else {})}.items(): world.env.setdefault(k, fill(v))
    world.env.setdefault('PMML_RUNTIME', str(world.dir / 'PushMPC' / 'pmml'))   # a set one is the caller's choice of runtime
    try:
        code, cut, work = start((words(opt.via) if opt.via else SHELLS.get(program.suffix, [])) + [str(program)] + args, row['limit'], world.env, out)
        text = out.read_text(encoding='utf-8', errors='replace')
    except OSError as e: return f'did not start: {e}', None, 0, [], [], None
    finally: world.close()
    if opt.log: Path(opt.log, f'{name}{part and "." + part}.txt').write_text(text, encoding='utf-8')
    lines = text.splitlines(); verdict = next((m for m in (re.search(row['ok'].replace('{name}', name), l) for l in reversed(lines)) if m), None)
    off = [l.strip() for l in lines if re.search(row['unrun'], l)]
    checks = int(verdict[1]) if verdict and verdict.re.groups else sum(bool(re.search(r'\[PASS\]|^\s*PASS\b', l)) for l in lines)
    if cut: why = f'over its limit of {row["limit"]} s'
    elif code < 0 or code >= 0xC0000000: why = f'crashed ({code if code < 0 else hex(code)})'
    elif code: why = f'exit {code}'
    elif not verdict: why = 'no verdict line'
    elif off and not row.get('uncounted') and checks <= len(off): why = f'{NOTHING}: {"; ".join(off)}'
    elif not checks and (verdict.re.groups or not row.get('uncounted')): why = 'no check ran'
    elif opt.skips and (more := [l for l in off if not re.search(opt.skips, l)]): why = f'skipped more than allowed: {"; ".join(more)}'
    if not why: return '', checks or None, int(time.monotonic() - began), [l for l in lines if 'show' in row and re.search(row['show'], l)], off, work
    fails = [l for l in lines if re.search(r'\[FAIL\]|^\s*FAIL', l)]
    return why, checks or None, int(time.monotonic() - began), fails + lines[-3:] if fails and not why.startswith('crashed') else lines, off, work   # a crash, or red without a failing row: the whole output


def report(rows, opt):
    sys.stdout.reconfigure(encoding='utf-8')   # a suite's lines hold signs a console's code page lacks
    if opt.log: Path(opt.log).mkdir(parents=True, exist_ok=True)
    red, total, gaps, idle = [], 0, {}, []
    with ThreadPoolExecutor(len(rows) if opt.tip else 1) as pool:
        for name, done in [(n, pool.submit(run, n, r, opt)) for n, r in rows.items()]:
            why, checks, seconds, lines, off, work = done.result(); total += checks or 0; gaps.update({name: len(off)} if off else {})
            if why.startswith(NOTHING) and not opt.tip: print(f'NOT RUN {name}: {why}', flush=True); idle.append(f'{name} ({why})'); continue
            for l in lines: print(f'   {l}')
            print(f'{"RED " if why else "pass"} {name}: {checks or "no count"}{" checks" if checks else ""}, {seconds} s of {rows[name]["limit"]} s{"" if work is None else f", {work:.1f} s of processor"}{": " + why if why else ""}{f"; NOT RUN {len(off)}: " + "; ".join(off) if off else ""}', flush=True)
            if why: red.append(f'{name} ({why})')
    print(f'run-tests: {len(rows)} suites, {total} checks, {len(red)} red{f", {sum(gaps.values())} parts NOT RUN in {len(gaps)} suites ({chr(44).join(gaps)})" if gaps else ""}{f"; NOT RUN: {chr(44).join(idle)}" if idle else ""}')
    if red: print(f'::error::failed: {", ".join(red)}')
    return 1 if red else 0


def chosen(opt):
    table = json.loads((REPO / 'tests/suites.json').read_text(encoding='utf-8')); rows = {n: {**table['default'], **r} for n, r in table['suites'].items()}
    opt.names = [n for w in opt.names for n in ([n for n, r in rows.items() if w == f'at:{r.get("at")}'] or [w])]
    unknown = set(opt.names) - set(rows) - {r['layer'] for r in rows.values()}
    if unknown: wrong(f'no such suite or layer: {", ".join(sorted(unknown))}')
    of_layer = {n for n, r in rows.items() if (r['layer'] in opt.names or not opt.names) and n not in opt.names and 'needs' not in r}
    away = {n for n in of_layer if ('src' in rows[n] or (find(n, rows[n], opt)[1] or '').startswith('missing') if opt.folders else 'at' not in rows[n] and 'src' not in rows[n])}
    picked = {n: r for n, r in rows.items() if n in opt.names or n in of_layer - away}
    if opt.folders and of_layer: print(f'run-tests: {len(away)} of the {len(of_layer)} suites of the layer are not in this folder')
    if opt.tip and not opt.names: print('\n'.join(f'NOT RUN {n}: {"needs " + r["needs"] if "needs" in r else "not in a tip folder, a CI step builds it"}' for n, r in rows.items() if n not in picked))
    if not picked: wrong('no suite of the layer is in this folder')
    return picked


def self_test(opt):
    """planted suites (name -> program text, the reason it must be red for; '' = green), through the same report"""
    table = json.loads((REPO / 'tests/suites.json').read_text(encoding='utf-8')); layers = json.loads((REPO / 'schema/ci.json').read_text(encoding='utf-8'))['layers']
    home = "import os; d = os.environ['PUSHMPC_DATA_DIR']; open(d + '/mine', 'x').close(); open(os.environ['PM_PLANT'], 'x').close(); "
    plants = {'green': (home + "print('green: 2 checks, 0 failed')", ''), 'failing': ("print('FAIL row'); print('failing: 2 checks, 1 failed'); raise SystemExit(1)", 'exit 1'),
              'crash': ("import faulthandler; print('crash: 2 checks, 0 failed', flush=True); faulthandler._read_null()", 'crashed'),
              'empty': ("print('empty: 0 checks, 0 failed')", 'no check ran'), 'short': ("print('PASS one')", 'no verdict line'), 'slow': ("import time; time.sleep(60)", 'over its limit'),
              'idle': ("print('NOT EXERCISED: no player here'); print('idle: 1 checks, 0 failed')", 'nothing of it ran: NOT EXERCISED: no player here'),
              'half': ("print('  skipped 2: no clip'); print('half: 2 checks, 0 failed')", 'skipped more'), 'skipper': ("print('a row: skipped (no file)'); print('skipper: 2 checks, 0 failed')", 'skipped more'),
              'worker': ("import subprocess, sys, time; c = 'import time\\nwhile time.process_time() < 1: pass'; subprocess.run([sys.executable, '-c', c]); time.sleep(1); print('worker: 1 checks, 0 failed')", ''),
              'split': ("import sys; red = sys.argv[1:] == ['--module', 'b']; print(f'split: 2 checks, {red:d} failed'); raise SystemExit(red)", 'b: exit 1'),
              'beside': ("import sys; no = sys.argv[1:] == ['--module', 'b']; print('  skipped 1: no card' if no else ''); print(f'beside: {0 if no else 2} checks, 0 failed')", ''), 'absent': (None, 'missing')}
    bad = [f'{n}: layer {r["layer"]} is not in schema/ci.json' for n, r in table['suites'].items() if r['layer'] not in layers]
    bad += [f'{n}: a lone pass row counts as its verdict' for n, r in table['suites'].items() if any(re.search(r.get('ok', table['default']['ok']).replace('{name}', n), l) for l in ('PASS x', '[PASS] x'))]
    before = set(Path(tempfile.gettempdir()).glob('pm-*'))
    with tempfile.TemporaryDirectory() as d:
        for file, want in (('', 'a wrong call'), ('sched_test', ['sched_test'])):   # a layer in a folder: only what lies there
            if file: Path(d, file + '.exe' if WIN else file).touch()
            try: got = list(chosen(argparse.Namespace(names=['unit'], folders=[d], tip=None)))
            except SystemExit: got = 'a wrong call'
            print(f'layer in a folder with {file or "none of it"}: {got}'); bad += [f'layer in a folder with {file or "none of it"}: {got}, want {want}'] if got != want else []
        filters = [n for n, r in table['suites'].items() if r.get('at') == 'filter']; opt_at = argparse.Namespace(names=['at:filter'], folders=[d], tip=None)
        got = list(chosen(opt_at)); lost = sum((find(n, r, opt_at)[1] or '').startswith('missing') for n, r in chosen(opt_at).items())
        print(f'at:filter: {len(got)} suites, {lost} missing in a folder without them'); bad += [f'at:filter: {got}, {lost} missing'] if got != filters or lost != len(got) or not got else []
        for n, (code, want) in plants.items():
            if code: Path(d, n + '.py').write_text(code, encoding='utf-8')
            row = {**table['default'], 'src': str(Path(d, n + '.py')), 'limit': 2 if n == 'slow' else 60, 'env': {'PM_PLANT': '{scratch}/mine'}, **({'apart': ['a', 'b']} if n in ('split', 'beside') else {})}
            why, *_, off, work = run(n, row, argparse.Namespace(**{**vars(opt), 'skips': '^allowed'}))
            print(f'{n}: {why or "green"}{", NOT RUN " + off[0] if off else ""}'); bad += [f'{n}: {len(off)} parts not run'] if len(off) != (n in ('half', 'skipper', 'idle', 'beside')) else []
            bad += [f'{n}: {work} s of processor, want the one second of its child and not the one it waits'] if WIN and n == 'worker' and not 1 <= (work or 0) < 1.9 else []
            bad += [f'{n}: "{why}", want "{want or "green"}"'] if not (why.startswith(want) if want else not why) else []
    bad += [f'left behind: {p}' for p in set(Path(tempfile.gettempdir()).glob('pm-*')) - before if p.name.split('-')[1] in plants]
    print(f'run-tests self-test: {len(plants)} plants, {len(bad)} wrong'); [print(f'::error::{b}') for b in bad]
    return 1 if bad else 0


def wrong(why):
    print(f'run-tests: {why}', file=sys.stderr); sys.exit(2)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('names', nargs='*'); ap.add_argument('--tip'); ap.add_argument('--in', dest='folders', action='append', default=[])
    for o in ('--log', '--args', '--via', '--skips', '--seed'): ap.add_argument(o)
    ap.add_argument('--self-test', action='store_true'); opt = ap.parse_args()
    if not opt.self_test and not opt.names and not opt.tip: wrong('name a suite or a layer, or give --tip')
    sys.exit(self_test(opt) if opt.self_test else report(chosen(opt), opt))
