"""Play the test clips in a real Kodi (Linux: Flathub Kodi under Xvfb with Mesa's software GL; Windows: the official
build, portable mode, on WARP) with inputstream.pushmpc installed, and judge each case with analyze.py.

usage: run_cases.py --kodi "<command>" --home <kodi home> --addon <built add-on dir> --clips <dir> --major 21|22
                    --out <dir> [--cases a,b,...]
<kodi home> is the folder holding addons/ and userdata/ (Flathub: ~/.var/app/tv.kodi.Kodi/data; portable Windows:
<kodi>/portable_data). Android (an emulator over adb): <kodi home> is a local mirror; --before pushes it to the device
before every start, --after pulls Kodi's log and add-on database back, and --player-clips is where the clips are on the
device (Kodi and drive.py get that path)."""
import argparse, glob, os, re, shlex, shutil, sqlite3, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--kodi", required=True)
ap.add_argument("--home", required=True)
ap.add_argument("--addon", required=True)
ap.add_argument("--clips", required=True)
ap.add_argument("--major", type=int, required=True)
ap.add_argument("--out", required=True)
ap.add_argument("--cases", default="")
ap.add_argument("--kill", default="", help="command that stops any leftover Kodi")
ap.add_argument("--prime", action="store_true", help="seed Kodi's DRM-PRIME renderer settings (dma-buf frame buffers shown)")
ap.add_argument("--alloc-off", default="", help="command that takes Kodi's dma-buf allocator away (cases marked _noalloc)")
ap.add_argument("--alloc-on", default="", help="command that gives it back")
ap.add_argument("--gpu", action="store_true", help="the GPU engine is expected (Vulkan present)")
ap.add_argument("--play", type=float, default=14.0)
ap.add_argument("--first", type=float, default=25.0, help="seconds for each first start (Kodi registers the add-on)")
ap.add_argument("--threads", type=int, default=0, help="the CPU engine's threads (add-on setting; 0 = its own choice)")
ap.add_argument("--before", default="", help="command run before every Kodi start, after the settings are written")
ap.add_argument("--after", default="", help="command run after every Kodi run (after --kill)")
ap.add_argument("--player-clips", default="", help="the clips folder as Kodi sees it (default: --clips)")
ap.add_argument("--require-enabled", action="store_true", help="one first start (JSON-RPC enable polled up to --first s); stop unless "
                "Kodi answered and its add-on database row reads enabled=1")
ap.add_argument("--diag", default="", help="command run on a harness failure (no answer, no playback, a failed case) with a label and, "
                "for a failed case, its log: prints the diagnostics into the job log")
ap.add_argument("--stack", default="", help="command that prints the stack of Kodi's last crash, where the system keeps one")
ap.add_argument("--baseline-case", default="", help="Kodi alone (a case of the list, 'disabled'): played first and again last; the render check of the "
                "other cases is judged against the slower of the two (a host that slows down while the cases run)")
a = ap.parse_args()
here = os.path.dirname(os.path.abspath(__file__))
pclips = a.player_clips or a.clips
os.makedirs(a.out, exist_ok=True)
summary = os.path.join(a.out, "summary.md")
kodi22 = a.major >= 22

# name: clip, settings, expected k (0 = Auto), decode expected, output size, drive case
CASES = [
    ("h264_x2", "h264.mkv", {"smoother": 2}, 2, True, "640x360", "subs"),
    ("subs_kodi", "h264.mkv", {"enabled": "false"}, 1, False, "640x360", "subs"),   # the subtitle check through Kodi alone
    ("h264_x4", "h264.mkv", {"smoother": 4}, 4, True, "640x360", "play"),
    ("h264_x5", "h264.mp4", {"smoother": 5}, 5, True, "640x360", "play"),
    ("h264_x10", "h264.mp4", {"smoother": 10}, 10, True, "640x360", "play"),
    ("auto", "h264.mp4", {"smoother": 0, "upscale": 0, "engine": 0}, 0, True, "*", "play"),
    ("nis", "h264.mp4", {"smoother": 1, "upscale": 3, "engine": 0}, 1, True, "up" if a.gpu else "640x360", "play"),
    ("gpu_x2", "h264.mp4", {"smoother": 2, "upscale": 1, "engine": 0}, 2, True, "640x360", "play"),
    ("cpu_engine", "h264.mp4", {"smoother": 2, "engine": 1, "upscale": 1}, 2, True, "640x360", "play"),
    ("off", "h264.mp4", {"smoother": 1}, 1, True, "640x360", "play"),
    ("upscale2", "h264.mp4", {"smoother": 2, "upscale": 2}, 2, True, "1280x720", "play"),
    ("hevc_x2", "hevc.mkv", {"smoother": 2}, 2, True, "640x360", "play"),
    ("mpeg2_x2", "mpeg2.ts", {"smoother": 2}, 2, True, "640x360", "play"),
    ("hdr10_x2", "hdr10.mkv", {"smoother": 2}, 2, kodi22, "640x360", "play"),
    ("hdr10_kodi", "hdr10.mkv", {"enabled": "false"}, 1, False, "640x360", "play"),   # the same file through Kodi alone
    ("fonts", "styled.mkv", {"smoother": 2}, 2, True, "640x360", "subs"),
    ("seek", "h264.mkv", {"smoother": 2}, 2, True, "640x360", "seek"),
    ("chapter", "h264.mkv", {"smoother": 2}, 2, True, "640x360", "chapter"),
    ("disabled", "h264.mp4", {"enabled": "false"}, 1, False, "640x360", "play"),
]
# run only when named, before all others (kodi-android): Auto on a processor nobody has measured. The first film adds nothing, the add-on's service measures the engine between the films
# (service.py Between: two quiet minutes, then some seconds), and the second film has its figure
LEARN, LEARN_WAIT = ("learn", "h264.mp4", {"smoother": 0, "engine": 1, "upscale": 1}, 0, True, "640x360", "learn"), 180
# run only when named (kodi-wayland): the GPU engine with Kodi's frame buffers, dma-buf or system memory
EXTRA = [("zerocopy", "h264.mp4", {"smoother": 2, "engine": 0, "upscale": 1}, 2, True, "640x360", "made"),
         ("zerocopy10", "hdr10.mkv", {"smoother": 2, "engine": 0, "upscale": 1}, 2, kodi22, "640x360", "made"),   # P010
         # without a dma-buf allocator (Kodi's probes then crash if they reach an add-on decoder): the HDR file, whose
         # stream details Kodi probes from a decoded frame at play start, and a Videos listing of every clip, where Kodi
         # extracts thumbnails and stream details
         ("hdr10_noalloc", "hdr10.mkv", {"smoother": 2, "_noalloc": 1}, 2, kodi22, "640x360", "play"),
         ("browse_noalloc", None, {"smoother": 2, "_noalloc": 1}, 1, False, "*", "browse"),
         # Windows: pushcore (engine 3) through pm_pushcore.dll with the stub core on WARP ($PUSHMPC_CORE_DIR)
         ("pushcore_x2", "h264.mp4", {"smoother": 2, "engine": 3, "upscale": 0}, 2, True, "640x360", "play"),
         # Kodi alone on a 48 fps clip: its own output at the rate the x2 cases ask of it (a baseline for their render
         # check on slow renderers: the Android emulator's software GL)
         ("native48", "h264_48.mkv", {"enabled": "false"}, 1, False, "640x360", "play")]
if a.cases:
    keep = set(a.cases.split(","))
    CASES = [c for c in [LEARN] + CASES + EXTRA if c[0] in keep]
# the Kodi-only baseline: first, and once more (as <name>_last) after every other case
BASE = [c for c in CASES if c[0] == a.baseline_case] if a.baseline_case else []
if BASE:
    CASES = BASE + [c for c in CASES if c[0] != a.baseline_case] + [(BASE[0][0] + "_last",) + tuple(BASE[0][1:])]

def learned(name, log):
    """what the log of the case learn says: the service's line, and what each of the two films planned with"""
    text = open(log, encoding="utf-8", errors="replace").read()
    between = re.findall(r"PushMPC: (this device .*?between (?:two )?films.*)", text)
    plans = re.findall(r"multiplier: (.*)", text)
    ok = len(plans) >= 2 and "not measured on this PC yet" in plans[0] and "not measured on this PC yet" not in plans[-1] and any("was measured between two films: " in b for b in between)
    lines = [f"service: {b.strip()}" for b in between] + [f"film {i + 1}: {p.strip()}" for i, p in enumerate(plans)]
    print(f"{name}: {'ok' if ok else 'FAIL'}\n  " + "\n  ".join(lines), flush=True)
    with open(summary, "a", encoding="utf-8") as f:
        f.write(f"## {name}: {'ok' if ok else 'FAIL'}\n\n" + "".join(f"- {l}\n" for l in lines) + "\n")
    return ok

def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)

ud = os.path.join(a.home, "userdata")

def kodi_settings():
    # written before every start: Kodi rewrites guisettings.xml when it quits
    write(os.path.join(ud, "advancedsettings.xml"),
          "<advancedsettings version=\"1.0\">\n  <loglevel hide=\"true\">1</loglevel>\n</advancedsettings>\n")
    write(os.path.join(ud, "guisettings.xml"), """<settings version="2">
        <setting id="debug.showloginfo">true</setting>
        <setting id="debug.extralogging">true</setting>
        <setting id="debug.setextraloglevel">32768,262144</setting>
        <setting id="videoplayer.adjustrefreshrate">0</setting>
        <setting id="services.esenabled">true</setting>
        <setting id="filelists.showparentdiritems">true</setting>
        <setting id="myvideos.extractthumb">true</setting>
        <setting id="myvideos.extractflags">true</setting>
    """ + ("""        <setting id="videoplayer.useprimedecoder">true</setting>
        <setting id="videoplayer.useprimerenderer">1</setting>
    """ if a.prime else "") + """</settings>
    """)

dst = os.path.join(a.home, "addons", "inputstream.pushmpc")
shutil.rmtree(dst, ignore_errors=True)
shutil.copytree(a.addon, dst)
print("installed", dst, os.listdir(dst), flush=True)

def find_log():
    c = glob.glob(os.path.join(a.home, "**", "kodi.log"), recursive=True)
    return max(c, key=os.path.getmtime) if c else None

def launch(args, seconds, drive_case=None, drive_out=None, stdout_path=None):
    cmd = shlex.split(a.kodi, posix=(os.name != "nt")) + args
    print("+", cmd, flush=True)
    log = find_log()
    if log:
        os.remove(log)
    kodi_settings()
    if a.before:
        subprocess.run(a.before, shell=True, check=False)
    env = dict(os.environ, PM_KODI_MAX=str(int(os.environ.get("PM_KODI_MAX", "120")) + LEARN_WAIT)) if drive_case == LEARN[-1] else None   # android-kodi.sh
    p = subprocess.Popen(cmd, stdout=open(stdout_path, "w") if stdout_path else subprocess.DEVNULL, stderr=subprocess.STDOUT, env=env)
    d = None
    if drive_case:
        d = subprocess.Popen([sys.executable, os.path.join(here, "drive.py"), drive_case, str(seconds), pclips, str(LEARN_WAIT), a.home],
                             stdout=open(drive_out, "w"), stderr=subprocess.STDOUT)
    try:
        p.wait(timeout=seconds + 100 + (LEARN_WAIT if drive_case == LEARN[-1] else 0))
    except subprocess.TimeoutExpired:
        print("kodi did not quit: killing", flush=True)
        p.kill()
        p.wait()
    if d:
        try:
            d.wait(timeout=10)
        except subprocess.TimeoutExpired:
            d.kill()
    if a.kill:
        subprocess.run(a.kill, shell=True, check=False)
    if a.after:
        subprocess.run(a.after, shell=True, check=False)
    time.sleep(2)

def diag(label, log=None):
    """--diag: print what explains a harness failure (Kodi's log tail, the device's logcat) into the job log"""
    if a.diag:
        subprocess.run(a.diag + " " + shlex.quote(label) + (" " + shlex.quote(log) if log else ""), shell=True, check=False)

again = []   # the cases whose Kodi was started a second time, and whether a stack says why
def may_start_again(name):
    """a Kodi that died before its log's first line: not where our add-on is in the stack, and never in silence"""
    stack = subprocess.run(a.stack, shell=True, capture_output=True, text=True, errors="replace").stdout if a.stack else ""
    frames = [l.strip() for l in stack.split("\n") if re.search(r"#\d+ +pc ", l)]
    ours = [l for l in frames if "pushmpc" in l.lower()]
    if ours:
        print(f"::error title=Kodi start::{name}: Kodi died in our add-on before it wrote a log, and is not started again: {ours[0]}", flush=True)
        return False
    again.append((name, bool(frames)))
    print(f"::warning title=Kodi start::{name}: Kodi died before it wrote a log and is started once more: {frames[0] if frames else 'no stack says why'}", flush=True)
    return True

def addon_row():
    dbs = sorted(glob.glob(os.path.join(ud, "Database", "Addons*.db")))
    if not dbs:
        return dbs, None
    con = sqlite3.connect(dbs[-1])
    try:
        return dbs, con.execute("SELECT addonID, enabled FROM installed WHERE addonID='inputstream.pushmpc'").fetchone()
    except sqlite3.Error as e:
        print("add-on database:", e, flush=True)
        return dbs, None
    finally:
        con.close()

# first start: Kodi registers the add-on (disabled, as for any add-on copied in by hand); enable it in the database
# a slow first start (Wayland, a cold Flatpak) may end before Kodi wrote its add-on database: start again then.
# --require-enabled (Android): one start whose JSON-RPC enable is polled up to --first seconds; without the answer and
# the database row at enabled=1 the run stops here with the diagnostics (no cases on a Kodi that never got going)
for attempt in range(1 if a.require_enabled else 3):
    launch([], a.first, "enable", os.path.join(a.out, f"first-start-{attempt}.txt"))
    print(open(os.path.join(a.out, f"first-start-{attempt}.txt"), encoding="utf-8", errors="replace").read(), flush=True)
    dbs, row = addon_row()
    # Kodi's JSON-RPC answered the enable (drive.py prints DRIVE lines); without an answer Kodi may not have got as far as
    # its add-ons (kodi-android 21 job 140985967868: no DRIVE line, the add-on left disabled, nothing played): start again
    answered = "DRIVE enable" in open(os.path.join(a.out, f"first-start-{attempt}.txt"), encoding="utf-8", errors="replace").read()
    if dbs and answered and (row and row[1] == 1 or not a.require_enabled):
        break
    if dbs:
        print(f"first start {attempt + 1}: Kodi's JSON-RPC did not answer the enable: starting again", flush=True)
print("databases:", dbs, flush=True)
if a.require_enabled:
    print("installed row:", row, flush=True)
    if not (dbs and answered and row and row[1] == 1):
        why = ("Kodi's JSON-RPC did not answer the enable" if not answered else
               "no add-on database" if not dbs else f"the add-on's database row is {row}, not enabled=1")
        print(f"::error title=Kodi first start::{why} (first start, {a.first:.0f} s cap): no case is run", flush=True)
        diag("first start: " + why)
        with open(summary, "a", encoding="utf-8") as f:
            f.write(f"**harness:** first start failed: {why}; no case was run\n\n")
        sys.exit(1)
if dbs:
    con = sqlite3.connect(dbs[-1])
    cur = con.cursor()
    cur.execute("SELECT addonID, enabled FROM installed WHERE addonID='inputstream.pushmpc'")
    row = cur.fetchone()
    print("installed row:", row, flush=True)
    if row:
        cur.execute("UPDATE installed SET enabled=1, disabledReason=0 WHERE addonID='inputstream.pushmpc'")
    else:
        cur.execute("INSERT INTO installed (addonID, enabled, installDate, origin, disabledReason) VALUES "
                    "('inputstream.pushmpc', 1, datetime('now'), '', 0)")
    con.commit()
    con.close()
log = find_log()
if log:
    shutil.copy(log, os.path.join(a.out, "first-start.log"))

def addon_settings(settings):
    """the add-on's settings.xml for a case; returns whether the case wants Kodi's dma-buf allocator away"""
    s = {"enabled": "true", "smoother": 0, "quality": 1, "hdr": "true", "upscale": 0, "engine": 0, "displayhz": 0, "threads": a.threads}
    if a.gpu:
        s.update({"engine": 1, "upscale": 1})
    s.update(settings)
    noalloc = bool(s.pop("_noalloc", 0))
    write(os.path.join(ud, "addon_data", "inputstream.pushmpc", "settings.xml"),
          "<settings version=\"2\">\n" + "".join(f"    <setting id=\"{k_}\">{v}</setting>\n" for k_, v in s.items()) + "</settings>\n")
    return noalloc

failed, judged = [], []
for name, clip, settings, k, decode, size, drive_case in CASES:
    noalloc = addon_settings(settings)
    drive_out = os.path.join(a.out, f"{name}.drive.txt")
    if noalloc and a.alloc_off:
        subprocess.run(a.alloc_off, shell=True, check=False)
    # a start that never got as far as Kodi's log (the previous Flatpak instance still going away) is tried once more, unless it was ours
    for attempt in range(2):
        launch([(pclips.rstrip("/") + "/" + clip) if a.player_clips else os.path.join(a.clips, clip)] if clip else [], a.play * 2 if drive_case == "browse" else a.play, drive_case, drive_out,
               os.path.join(a.out, f"{name}.stdout.txt"))
        log = find_log()
        if log and os.path.getsize(log) > 0:
            break
        print(f"{name}: Kodi wrote no log (start {attempt + 1}); its output:", flush=True)
        print(open(os.path.join(a.out, f"{name}.stdout.txt"), encoding="utf-8", errors="replace").read()[-3000:], flush=True)
        diag(f"{name}: Kodi wrote no log (start {attempt + 1})")
        if attempt or not may_start_again(name):
            break
        time.sleep(5)
    if a.diag:   # the start's readiness lines (android-kodi.sh: when Kodi's process was up and gone)
        print(f"{name}:", " | ".join(open(os.path.join(a.out, f"{name}.stdout.txt"), encoding="utf-8", errors="replace").read().split("\n")[-4:]).strip(" |"), flush=True)
        if drive_case != "browse" and "DRIVE: playing" not in open(drive_out, encoding="utf-8", errors="replace").read():
            diag(f"{name}: no playback (JSON-RPC showed no active player)")
    if noalloc and a.alloc_on:
        subprocess.run(a.alloc_on, shell=True, check=False)
    log = find_log()
    lp = os.path.join(a.out, f"{name}.log")
    if log:
        shutil.copy(log, lp)
    else:
        write(lp, "")
    if drive_case == LEARN[-1]:
        if not learned(name, lp):
            failed.append(name)
        continue
    args = [sys.executable, os.path.join(here, "analyze.py"), lp, drive_out, name, str(k), "1" if decode else "0",
            str((48000 if clip and "_48" in clip else 24000) / 1001), size, summary]
    if BASE:   # judged once the last baseline ran
        judged.append((name, args))
        continue
    r = subprocess.run(args)
    if r.returncode:
        failed.append(name)
if BASE:
    def analyze(args):
        r = subprocess.run(args, capture_output=True, text=True)
        print(r.stdout, end="", flush=True)
        if r.stderr:
            print(r.stderr, end="", file=sys.stderr, flush=True)
        m = re.search(r"^render-rate: ([\d.]+)", r.stdout, re.M)
        return r.returncode, float(m.group(1)) if m else 0.0
    rates = {}
    for name, args in judged:
        if name in (BASE[0][0], BASE[0][0] + "_last"):
            rc, rates[name] = analyze(args + ["--host"])
            if rc:
                failed.append(name)
    first, last = rates.get(BASE[0][0], 0.0), rates.get(BASE[0][0] + "_last", 0.0)
    y = min(v for v in (first, last) if v > 0) if (first > 0 or last > 0) else 0.0
    print(f"Kodi-only baseline: first {first:.1f}/s, last {last:.1f}/s: the cases are judged against {y:.1f}/s", flush=True)
    with open(summary, "a", encoding="utf-8") as f:
        f.write(f"Kodi-only baseline ({BASE[0][0]}): first {first:.1f}/s, last {last:.1f}/s; render judged against {y:.1f}/s\n\n")
    for name, args in judged:
        if name in (BASE[0][0], BASE[0][0] + "_last"):
            continue
        rc, _ = analyze(args + (["--baseline", f"{y:.3f},{first:.3f},{last:.3f}"] if y > 0 else []))
        if rc:
            failed.append(name)
# the HDR file through Kodi alone is the reference: when Kodi itself cannot show it on this runner (no 10-bit / HDR path
# in software GL), the add-on's HDR case is not judged
if "hdr10_kodi" in failed:
    failed = [f for f in failed if f not in ("hdr10_kodi", "hdr10_x2")]
    with open(summary, "a", encoding="utf-8") as f:
        f.write("Note: Kodi itself cannot play the HDR10 clip on this runner (hdr10_kodi failed), so hdr10_x2 is not judged here.\n\n")
for name in failed if a.diag else []:   # the failed cases' own Kodi logs, filtered, into the job log
    diag(f"{name} failed", os.path.join(a.out, f"{name}.log"))
if again:
    print(f"::warning title=Kodi start::{len(again)} cases had a second start, {sum(not known for _, known in again)} of them without a stack: {', '.join(name for name, _ in again)}", flush=True)
print("failed cases:", failed or "none")
sys.exit(1 if failed else 0)
