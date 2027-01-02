# vs_stands_test.py <VapourSynth's folder, "-" = Python's own> <the test's copy of the plug-in>: a call into an engine of ours that does not come back (a driver that hangs), in a real VapourSynth. The copy is the
# plug-in with stands_switch.cpp and hosts_stand.cpp more (tests/support): the engine's call named in PUSHMPC_TEST_STANDS stands on its thread, and NVIDIA's engine of Linux and Apple's are stand-ins behind the
# product's own hosts. For those two, the Vulkan engine and the processor's, at an open, in the film and at the close: the player waits once, as long as a film can; then every output comes at once, in the declared size and number, and is the film's own picture; a jump and the close are over at once, the log and
# the app say why. A filter made meanwhile does not get that engine, one made when the call is back does; one made while an engine still ends waits for that and
# has it. On Windows a call that raises a driver's fault is one that never comes back, and the film plays to its end too.
import gc
import glob
import os
import subprocess
import sys
import threading
import time

runtime, plugin = sys.argv[1:3]
if runtime != "-": sys.path.insert(0, runtime)
scratch = os.path.abspath(os.environ.get("PM_TEST_SCRATCH", ".")); logs = os.path.join(scratch, "vs-logs"); os.makedirs(logs, exist_ok=True); os.environ["PUSHMPC_VS_LOG_DIR"] = logs
data = os.environ.setdefault("PUSHMPC_DATA_DIR", scratch)
if os.name != "nt": os.environ["XDG_DATA_HOME"] = data
import vapoursynth as vs  # noqa: E402



class Cores(vs.EnvironmentPolicy):   # VapourSynth's own cores, one after the other, as mpv makes them at every seek
    now = None
    def on_policy_registered(self, api): self.api = api
    def on_policy_cleared(self): pass
    def get_current_environment(self): return self.now
    def set_environment(self, env): old, self.now = self.now, env; return old


def core_goes(called, how, call):   # a program of its own: the core ends with the filter while a call of it stands, a picture's or its end, and unloads the plug-in; the next core has the engine again once the call is back. Or that call raises a driver's fault, and no core has it any more
    cores = Cores(); vs.register_policy(cores)

    def filter():
        env = cores.api.create_environment(); cores.set_environment(env); own = vs.core.core; own.std.LoadPlugin(plugin)
        clip = own.std.Splice([own.std.BlankClip(format=vs.YUV420P8, width=320, height=180, length=1, fpsnum=24, fpsden=1, color=[40 + 4 * n, 100, 150]) for n in range(40)])
        which = {"backend": "portable", "portable_device": "cpu" if called == "portable-cpu" else "auto"} if called.startswith("portable") else {"backend": called}
        return env, own.pushmpc.Enhance(clip, smoother="2", playback=1, matrix=1, transfer=1, primaries=1, range=1, **which)

    def ends(env): cores.set_environment(None); cores.api.destroy_environment(env); gc.collect()
    env, clip = filter(); n = 0
    while n < 20: clip.get_frame(n); n += 1
    os.environ["PUSHMPC_TEST_" + how] = called + " " + call; start = time.monotonic(); most = 10 if how == "FAULTS" else 2   # behind a fault the film plays to its end
    while call != "close" and time.monotonic() - start < most and n < 80: clip.get_frame(n); n += 1
    del clip; ends(env); os.environ["PUSHMPC_TEST_" + how] = ""; time.sleep(2)
    env, clip = filter(); print("the next core: " + str(clip.num_frames) if (n < 80) == (how == "STANDS" or call == "close") else f"{n} outputs came", flush=True); clip.get_frame(30); del clip; ends(env)


if len(sys.argv) > 3: core_goes(*sys.argv[3:]); sys.exit(0)
core = vs.core
core.std.LoadPlugin(plugin)
W, H, N, K, UNKNOWN = 320, 180, 40, 2, 134217727
WAIT, QUICK = 14.0, 1.0   # a film's patience (10 s before an engine has given its first pictures, 4 s behind them) and a full PC's own time
checks = fails = 0


def check(good, row, what=""):
    global checks, fails
    checks += 1
    if not good: fails += 1; print(f"FAIL {row}{': ' + what if what else ''}")


def stands(call): os.environ["PUSHMPC_TEST_STANDS"] = call
def log(of=logs): return "".join(open(p, encoding="utf-8", errors="replace").read() for p in glob.glob(os.path.join(of, "*.log")))


def shared(p, _flags):   # as the app opens a record (platform/os/live_table.h Look): its player, which holds it, may take it away
    import _winapi, msvcrt; return msvcrt.open_osfhandle(_winapi.CreateFile(p, _winapi.GENERIC_READ, 7, 0, _winapi.OPEN_EXISTING, 0, 0), os.O_RDONLY)


def app():   # what the app reads of this process
    said = ""
    for p in glob.glob(os.path.join(data, "**", "*"), recursive=True):
        if os.path.isfile(p) and os.path.getsize(p) < 16384 and not p.endswith(".log"):
            try:
                with open(p, encoding="utf-8", errors="replace", opener=shared if os.name == "nt" else None) as f: said += f.read()
            except OSError: pass
    return said


def timed(does):
    start = time.monotonic(); r = does(); return r, time.monotonic() - start


def drop():   # the player's filter goes
    del globals()["clip"]; gc.collect()


film = core.std.SetFrameProps(core.std.Splice([core.std.BlankClip(format=vs.YUV420P8, width=W, height=H, length=1, fpsnum=24, fpsden=1, color=[40 + 4 * n, 100 + n, 150 - n]) for n in range(N)]), _Matrix=1, _Transfer=1, _Primaries=1, _Range=0)


def past(n, f):
    if n >= N: raise vs.Error("EOF or filter EOF/reinit")   # as mpv says it
    return f


loop = core.std.Loop(film, 0)[:UNKNOWN]
stream = core.std.ModifyFrame(loop, loop, past)   # a film whose length nobody knows, as mpv hands it over


def new(device, clip=film, k=K, **more): return core.pushmpc.Enhance(clip, backend=device if device in ("nvidia", "apple") else "portable", smoother=str(k), portable_device=device if device == "cpu" else "auto", **{"playback": 1, "matrix": 1, "transfer": 1, "primaries": 1, "range": 1, "upscaler": "off", **more})
def engine(clip):   # who makes its pictures; none: it passes through. NVIDIA's and Apple's hosts write no name
    if clip.num_frames == N: return "none"
    name = clip.get_frame(1).props.get("PushMPCEngine", "a stand-in"); return name if isinstance(name, str) else bytes(name).decode()


def own(f, n): return abs(f[0][f.height // 2, f.width // 2] - (40 + 4 * n)) <= 1 and abs(f[1][f.height // 4, f.width // 4] - (100 + n)) <= 1


def rest(clip, row, first, size, last=N * K):   # every output from there on: at once, as declared, the film's own picture of its place
    longest = wrong = 0
    for n in range(first, last):
        f, took = timed(lambda n=n: clip.get_frame(n)); longest = max(longest, took); src = n // K
        wrong += (f.width, f.height) != size or not own(f, src) or f.props["PushMPCSource"] != src or f.props["PushMPCFrameKind"] != (2 if n % K else 0) or f.props["_DurationNum"] / f.props["_DurationDen"] != 1 / (24 * K)
    check(not wrong and longest < QUICK, row, f"{wrong} outputs from {first} on are not the film's own as they were declared; {longest:.2f} s at most")
    return longest


ends = 0   # how many of them the log has
for device, name, called in (("auto", "gpu", "portable-vulkan"), ("cpu", "cpu", "portable-cpu"), ("nvidia", "a stand-in", "nvidia"), ("apple", "a stand-in", "apple")):
    other = "cpu" if name == "gpu" else "none"   # what a filter gets while that engine's call stands: the processor's in the card's place, and nothing in the processor's
    if engine(new(device)) != name:
        print(f"NOT RUN: no {name} engine here ({device})"); check(name == "gpu" and os.environ.get("PM_REQUIRE_GPU") != "1", "the engine", f"{device} is required here"); continue

    # a film without a fault: how often its pictures go over the engine's thread. Never more than once an output, and what is ready is handed out without it
    for k in (2, 5):
        calls = os.path.join(scratch, f"calls-{called}-{k}.txt"); clip = new(device, k=k); os.environ["PUSHMPC_TEST_CALLS"] = calls
        for n in range(clip.num_frames): clip.get_frame(n)
        os.environ["PUSHMPC_TEST_CALLS"] = ""; made = open(calls).read().count("make pictures"); del clip
        check(0 < made <= N * k, f"{device}, a film at x{k}", f"{made} calls for {N * k} outputs"); print(f"  {device}, a film at x{k}: {made} calls over the engine's thread for {N} pictures of the film and {N * k} outputs")

    def back(row):
        stands(""); until = time.monotonic() + 20
        while engine(new(device)) != name and time.monotonic() < until: time.sleep(0.05)
        check(engine(new(device)) == name, row, "the call is back, and the engine is not taken again")

    row = f"{device}, its open stands"
    stands(called + " open"); before = log(); clip, took = timed(lambda: new(device)); check(1 < took < WAIT and engine(clip) == other, row, f"{took:.1f} s, then '{engine(clip)}'")
    check("it stands (open has not come back for " in log()[len(before):] and (other == "cpu" or "does not answer" in app()), row, "nobody says why"); print(f"  {row}: held for {took:.1f} s"); del clip; back(row)

    for what, source, size, more in (("in the film", film, (W, H), {}), ("in a stream", stream, (W, H), {}), ("in an enlarged film", film, (2 * W, 2 * H), {"upscaler": "nis", "display_w": 2 * W, "display_h": 2 * H})):
        if more and name != "gpu": continue
        row = f"{device}, a call stands {what}"; at = 20
        clip = new(device, source, **more); check((clip.width, clip.height) == size, row, f"{clip.width}x{clip.height}")
        for n in range(at): check(clip.get_frame(n).props.get("PushMPCEngine", name) in (name, name.encode()) and clip.get_frame(n).props["PushMPCFrameKind"] == n % K, row, f"output {n} is not the engine's")
        before = log(); stands(called + " make pictures"); n = at; held = 0
        while held < QUICK and n < at + 12: _, held = timed(lambda: clip.get_frame(n)); n += 1   # what the engine had ready comes first
        check(3 < held < WAIT, row, f"held for {held:.1f} s at output {n - 1}")
        longest = rest(clip, row, n - 1, size); rest(clip, row + ", behind a jump", 6, size, 12)
        if source is stream:
            try: clip.get_frame(N * K); check(False, row, "an output behind the end")
            except vs.Error as e: check("the stream ended before output" in str(e), row, str(e))
        seen, said = app(), log()[len(before):]
        check("does not answer" in seen and said.count("the engine does not answer (make pictures has not come back for ") == 1, row, f"the app or the log do not say why: {seen[-300:]}")
        beside, opened = timed(lambda: new(device)); check(engine(beside) == other and opened < QUICK, row, f"a filter made meanwhile gets '{engine(beside)}' after {opened:.2f} s"); del beside
        f = None; _, closed = timed(drop); check(closed < QUICK, row, f"the close took {closed:.2f} s")
        print(f"  {row}: held for {held:.1f} s, then at most {longest:.3f} s an output, the close {closed:.2f} s"); back(row)

    row = f"{device}, its close stands"
    clip = new(device); [clip.get_frame(n) for n in range(10)]; stands(called + " close"); _, closed = timed(drop)
    check(log().count("the engine's end is left to itself (close has not come back for ") == (ends := ends + 1), row, "the log does not say it once"); over = threading.Timer(QUICK, lambda: stands("")); over.start()
    beside, opened = timed(lambda: new(device)); check(1 < closed < WAIT and engine(beside) == name and QUICK / 2 < opened < WAIT, row, f"{closed:.1f} s; a filter made then gets '{engine(beside)}' after {opened:.2f} s"); del beside; over.join()
    print(f"  {row}: held for {closed:.1f} s"); back(row)

    for how, call, what in (("STANDS", "make pictures", "the core ends while a call stands"), ("STANDS", "close", "the core ends while the engine's end stands"), ("FAULTS", "make pictures", "a call raises a driver's fault"), ("FAULTS", "close", "the engine's end raises a driver's fault")):
        if how == "FAULTS" and os.name != "nt": continue   # elsewhere nothing catches one
        apart = os.path.join(scratch, f"{how}-{call}-{called}"); os.makedirs(apart, exist_ok=True)   # its log and records are not this program's
        run = subprocess.run([sys.executable, "-I", "-B", __file__, runtime, plugin, called, how, call], capture_output=True, text=True, timeout=120, env={**os.environ, "PM_TEST_SCRATCH": apart, "PUSHMPC_DATA_DIR": apart}, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        its = log(os.path.join(apart, "vs-logs")); gets = 80 if how == "STANDS" or name == "gpu" else 40; said = ("the engine's end is left to itself (" if call == "close" else "the engine does not answer (") + call + (" has not come back for " if how == "STANDS" else " raised 0xC0000005 at ")
        check(run.returncode == 0 and f"the next core: {gets}" in run.stdout and its.count(said) == 1, f"{device}, {what}", f"exit {run.returncode}: {run.stdout[-300:]} {run.stderr[-600:]} {its[:3000]}")

# NVIDIA's engine stays in the process from film to film. One that failed and cannot be drained is let go: the next film of the same shape has a new one, not a refusal
clip = new("nvidia"); clip.get_frame(3); before = log(); os.environ["PUSHMPC_TEST_NVL_DRAIN"] = "fails"; del clip; gc.collect()
try: clip = new("nvidia"); why = ""
except vs.Error as e: clip, why = None, str(e)
os.environ["PUSHMPC_TEST_NVL_DRAIN"] = ""; said = log()[len(before):]
check(clip is not None and engine(clip) == "a stand-in" and "engine open: " in said, "a kept engine that cannot be drained", why or said[-600:]); del clip
before = log(); clip = new("nvidia"); clip.get_frame(3); check("engine reused (warm)" in log()[len(before):], "a sound engine is kept", log()[len(before):][-600:]); del clip
# Colour vision assist is asked of it (the stand-in's pictures are a code lighter then) in real and made pictures alike, over the kept engine; not in a script that nobody watches, nor over Dolby Vision's own colours
light = lambda clip, n: clip.get_frame(n)[0][H // 2, W // 2]
for more, is_lighter in (({}, 0), ({"colour_vision": "GreenWeak"}, 1), ({}, 0), ({"colour_vision": "BlueWeak", "playback": 0}, 0), ({"colour_vision": "RedWeak", "matrix": 2}, 0)):
    clip = new("nvidia", **more); got = [light(clip, n) - (40 + 4 * (n // K)) for n in range(2 * K, 4 * K)]; check(got == [is_lighter] * (2 * K), f"NVIDIA's engine, the assist {more}", f"{got}: {log()[-900:]}"); del clip

if fails: print(log()[-4000:])
print(f"vs_stands_test: {checks} checks, {fails} failed")
sys.stdout.flush()
sys.exit(1 if fails else 0)
