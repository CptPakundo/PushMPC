# vs_film_test.py <VapourSynth's folder> <pushmpc_vs.dll> <core folder>: a drawn film through a real VapourSynth and the Windows core's host
# (pushmpc_vs.cpp) with the REAL core, hidden: played, sought forward and back in the same filter, and gone on with in a new filter, as mpv makes one at a seek
# (the core stays warm). A bar stands 6 pixels further right in every picture, so each output says itself which picture it is: a source picture its own place, a
# made one a place between its two. A picture of before the seek, one that comes twice and one that is missing are read off the picture and its properties, never
# off a clock or a stored hash. The stub core of core_test and of CI's probes knows none of the core's own queues, resets and look-ahead.
# Needs a graphics card: the core takes no software adapter.
import glob
import os
import sys
import time

runtime, plugin, core_dir = sys.argv[1:4]
sys.path.insert(0, runtime)
logs = os.path.join(os.environ.get("PM_TEST_SCRATCH", "."), "vs-logs"); os.makedirs(logs, exist_ok=True); os.environ["PUSHMPC_VS_LOG_DIR"] = logs
import vapoursynth as vs  # noqa: E402

core = vs.core
core.std.LoadPlugin(plugin)
W, H, N, K, BAR, STEP, LEFT = 960, 540, 120, 2, 48, 6, 60
SOURCE, MADE = 0, 1   # PushMPCFrameKind; 2: the picture before, shown again because one is missing
checks = fails = 0


def check(good, row, what=""):
    global checks, fails
    checks += 1
    if not good:
        fails += 1; print(f"FAIL {row}{': ' + what if what else ''}")


def box(w, h, y): return core.std.BlankClip(format=vs.YUV420P8, width=w, height=h, length=1, fpsnum=24, fpsden=1, color=[y, 128, 128])


def picture(n):   # a quiet ground of steps, so that motion has something to hold on to, and the bar over a band in the middle
    x = LEFT + STEP * n
    ground = core.std.StackHorizontal([box(32, 60, 60 + 7 * (i % 5)) for i in range(W // 32)])
    band = core.std.StackHorizontal([box(x, 60, 50), box(BAR, 60, 215), box(W - x - BAR, 60, 50)])
    return core.std.StackVertical([ground] * 3 + [band] * 3 + [ground] * 3)


film = core.std.SetFrameProps(core.std.Splice([picture(n) for n in range(N)]), _Matrix=1, _Transfer=1, _Primaries=1, _Range=0)


def shown(f):
    """which picture stands there, by its bar: the middle of what is brighter than half way, over rows of the band's inside; -1: no bar"""
    y, mid = memoryview(f[0]), []
    for r in range(200, 341, 20):
        bright = [x for x in range(f.width) if y[r, x] > 132]
        if bright: mid.append((bright[0] + bright[-1] + 1 - BAR) / 2)
    return (sorted(mid)[len(mid) // 2] - LEFT) / STEP if len(mid) > 4 else -1


def new():   # wait_ms: the longest the plug-in knows, so that a slow PC gives no missing picture
    return core.pushmpc.Enhance(film, smoother=str(K), sharper="off", cleanup="off", chroma="420", core_dir=core_dir, wait_ms=120000, matrix=1, transfer=1, primaries=1, range=1)


def play(clip, row, first, last):
    for n in range(first, last + 1):
        f = clip.get_frame(n); src, sub = divmod(n, K); kind, at = f.props["PushMPCFrameKind"], shown(f)
        low, high = (src - 1 / 6, src + 1 / 6) if sub == 0 else (src + 1 / 6, src + 5 / 6)   # a pixel either way; a made one: not the one before nor the one behind it
        check(kind == (SOURCE if sub == 0 else MADE), row, f"output {n} is of kind {kind}")
        check(low <= at <= high, row, f"output {n} shows picture {at:.2f}, not {src}{'' if sub == 0 else f' to {src + 1}'}")
    print(f"  {row}: outputs {first} to {last}")


clip = new()
check(clip.num_frames == N * K and (clip.width, clip.height) == (W, H), "the clip", f"{clip.num_frames} outputs of {clip.width}x{clip.height}")
play(clip, "from the start", 0, 59)
play(clip, "after a seek forward", 160, 199)
play(clip, "after a seek back", 40, 79)
clip = new()
play(clip, "in a new filter from the middle", 120, 169)


def log(): return "".join(open(p, encoding="utf-8", errors="replace").read() for p in glob.glob(os.path.join(logs, "vsplugin-*.log")))


until = time.monotonic() + 60   # the image model's thread speaks when its session stands or does not
while "content: image model" not in log() and time.monotonic() < until: time.sleep(0.1)
del clip
said = log()
model = [x for x in said.splitlines() if "content: image model" in x]
check(model, "the log says what became of the image model")
if model: print("  " + model[0])
at = said.find("Auto: x")
check(at >= 0 and os.path.isdir(os.path.join(core_dir, "modules")), "the real core made them", core_dir)
print("  " + (said[at:].splitlines()[0] if at >= 0 else "no plan in the log"))
if fails: print(said[-6000:])
print(f"vs_film_test: {checks} checks, {fails} failed")
sys.exit(1 if fails else 0)
