# vs_seen_test.py <VapourSynth's folder, "-" = Python's own> <the test's copy of the plug-in (vs_stands_test.py)> <seen_truth>: Colour vision assist in a real VapourSynth, on every host of our own engines.
# A film of many colours runs twice, without it and with it; seen_truth (tests/support/seen_truth.cpp) holds each picture of the second run, made and real, against the truth of the first one.
#   By itself VapourSynth may be making a video: there the pictures stay, to the bit; and where mpv alone makes colours of the film (Dolby Vision's own).
import glob
import os
import subprocess
import sys

runtime, plugin, truth = sys.argv[1:4]
if runtime != "-": sys.path.insert(0, runtime)
scratch = os.path.abspath(os.environ.get("PM_TEST_SCRATCH", ".")); logs = os.path.join(scratch, "vs-logs"); os.makedirs(logs, exist_ok=True); os.environ["PUSHMPC_VS_LOG_DIR"] = logs
data = os.environ.setdefault("PUSHMPC_DATA_DIR", scratch)
if os.name != "nt": os.environ["XDG_DATA_HOME"] = data
import vapoursynth as vs  # noqa: E402

core = vs.core
core.std.LoadPlugin(plugin)
W, H, N, KIND = 320, 180, 8, {"RedWeak": 1, "GreenWeak": 2, "BlueWeak": 3}
checks = fails = 0


def check(good, row, what=""):
    global checks, fails
    checks += 1
    if not good: fails += 1; print(f"FAIL {row}{': ' + what if what else ''}")


def log(): return "".join(open(p, encoding="utf-8", errors="replace").read() for p in glob.glob(os.path.join(logs, "*.log")))


def film(form):   # 10 x 6 fields of other colours, every seventh a grey; each picture is the one before, a field on
    up = form.bits_per_sample - 8
    def field(i): grey = i % 7 == 0; return core.std.BlankClip(format=form, width=32, height=30, length=1, fpsnum=24, fpsden=1, color=[30 + i * 37 % 200 << up, (128 if grey else 50 + i * 53 % 156) << up, (128 if grey else 50 + i * 29 % 156) << up])
    return core.std.Splice([core.std.StackVertical([core.std.StackHorizontal([field(n + x + 10 * y) for x in range(10)]) for y in range(6)]) for n in range(N)])


def run(clip, name):
    path = os.path.join(scratch, name + ".yuv")
    with open(path, "wb") as f:
        for n in range(clip.num_frames):
            p = clip.get_frame(n)
            for i in range(3): f.write(p[i].tobytes())
    return path


def same(a, b): return open(a, "rb").read() == open(b, "rb").read()


HOSTS = {"gpu": {"backend": "portable"}, "cpu": {"backend": "portable", "portable_device": "cpu"}, "apple": {"backend": "apple"}, "ml": {"backend": "ml", "test_pair_ms": 0.01, "test_picture_ms": 0.01}}   # apple: its stand-in behind the product's own host (tests/support/hosts_stand.cpp); ml: PushFlow, where PMML_RUNTIME names a runtime
SDR, PQ, HLG = {"matrix": 1, "transfer": 1, "primaries": 1, "range": 1}, {"matrix": 9, "transfer": 16, "primaries": 9, "range": 1}, {"matrix": 9, "transfer": 18, "primaries": 9, "range": 1}
NAMED = os.environ.get("PM_SEEN_HOSTS", "").split()
for host in NAMED or HOSTS:
    worst = 0
    for row, form, colours, k, eye, percent in (("an ordinary film", vs.YUV420P8, SDR, 2, "GreenWeak", 100), ("... with nothing else to do", vs.YUV420P8, SDR, 1, "RedWeak", 50), ("... of BT.601 in full range", vs.YUV420P10, {**SDR, "matrix": 6, "range": 0}, 2, "BlueWeak", 100),
                                                ("a PQ film", vs.YUV420P10, PQ, 2, "GreenWeak", 100), ("an HLG film", vs.YUV420P10, HLG, 1, "RedWeak", 100)):
        if host == "apple" and form != vs.YUV420P8: continue   # the stand-in knows 8 bits alone
        source = film(core.get_video_format(form)); bits = source.format.bits_per_sample; eyes = {"colour_vision": eye, "colour_vision_strength": str(percent)}
        def new(**more): return core.pushmpc.Enhance(source, smoother=str(k), hud_lock="off", dedup="off", **HOSTS[host], **colours, **{"playback": 1, **more})
        begun = len(log()); off, on = new(), new(**eyes)
        if k > 1 and off.num_frames == N: print(f"NOT RUN: no {host} engine here"); check(host not in NAMED and host != "cpu" and (host != "gpu" or os.environ.get("PM_REQUIRE_GPU") != "1"), host, "it is required here"); break   # the processor is there always
        check(off.num_frames == on.num_frames == N * k and ("PushMPCFrameKind" in off.get_frame(0).props) == (k > 1 or host == "apple") and "PushMPCFrameKind" in on.get_frame(0).props, f"{host}, {row}", f"{off.num_frames} and {on.num_frames} outputs; the engine made them {'PushMPCFrameKind' in on.get_frame(0).props}")
        plain, seen = run(off, "without"), run(on, "with")
        if host == "ml" and k > 1 and log()[begun:].count("ml: output YUV") != 2:   # one that is not in this build, has no runtime or refuses the clip hands it to the next
            print("NOT RUN: another engine made the pictures of ml"); check(host not in NAMED, f"{host}, {row}", "it is asked for by name"); break
        r = subprocess.run([truth, str(W), str(H), str(bits), plain, seen, str(KIND[eye]), str(percent), str(colours["matrix"]), str(colours["transfer"]), "2" if colours["range"] == 0 else "1"], capture_output=True, text=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        check(r.returncode == 0 and f"{N * k} pictures" in r.stdout, f"{host}, {row}", r.stdout.strip() + r.stderr[-300:]); worst = max(worst, float(r.stdout.split("off ")[1].split()[0]) if "off " in r.stdout else 9999)
        if colours is SDR and k == 1:
            check(same(run(new(playback=0, **eyes), "alone"), plain), f"{host}, {row}, VapourSynth by itself", "its pictures were changed")
        if colours is PQ:
            def foreign(name, **more): return run(core.pushmpc.Enhance(source, smoother="2", hud_lock="off", dedup="off", **HOSTS[host], **{**colours, "matrix": 2}, playback=1, **more), name)
            bare, before = foreign("bare"), log(); kept = foreign("foreign", **eyes)
            check(same(kept, bare) and "becomes colours only in the player (Dolby Vision)" in log()[len(before):], f"{host}, {row} of Dolby Vision's own colours", "changed, or nobody says why")
    else: print(f"  the assist, {host}: {worst:.2f} codes off at most")

if fails: print(log()[-4000:])
print(f"vs_seen_test: {checks} checks, {fails} failed")
sys.stdout.flush()
sys.exit(1 if fails else 0)
