"""Judge one Kodi test case from kodi.log (debug log with the LOGVIDEO and LOGAVTIMING components) and drive.py output.

usage: analyze.py <kodi.log> <drive.txt> <case> <k> <decode 0|1> <src_fps> <out_w>x<out_h> <summary.md>
Checks (each printed; exit 1 if a required one fails):
  addon     Kodi created the add-on decoder (or, for decode=0, kept its own) for this file
  pictures  the add-on returned k pictures per source frame, timestamps strictly increasing on the 1/k grid
  kodi      Kodi's CAddonVideoCodec accepted them (VC_PICTURE lines with our timestamps and the expected size)
  render    RenderManager presented them: distinct presented pts per second vs min(k x fps, display rate)
  drive     JSON-RPC checks for the case (seek, chapter, subtitles, audio)
"""
import json, re, statistics, sys

log_path, drive_path, case, k, decode, fps, size, summary = sys.argv[1:9]
# --baseline Y,A,B (run_cases.py --baseline-case): Kodi alone on the same host in this run, measured first (A) and last
# (B); Y = the slower of the two, what the host could render at the source rate while the cases ran
base = None
if "--baseline" in sys.argv:
    _b = [float(v) for v in sys.argv[sys.argv.index("--baseline") + 1].split(",")]
    base = {"y": _b[0], "first": _b[1], "last": _b[2]}
# --host (run_cases.py, the two Kodi-only baseline cases): this case is the host's measure, so only the broken-run floor judges
# it (the x86 emulators measured 20.1-24.0/s Kodi alone on the 24 fps source over 62 non-zero values, 11-27 to 12-12: GUARD-7 g15)
host = "--host" in sys.argv
k, decode, fps = int(k), decode == "1", float(fps)
_text0 = open(log_path, encoding="utf-8", errors="replace").read()
if k == 0:  # Auto: take the multiplier the add-on chose
    _m = re.search(r"PushMPC: decoder [^,]*, x(\d+),", _text0)
    k = int(_m.group(1)) if _m else 1
size_any = size in ("*", "up")
size_up = size == "up"
ow, oh = (0, 0) if size_any else (int(v) for v in size.split("x"))
text = open(log_path, encoding="utf-8", errors="replace").read()
drive = open(drive_path, encoding="utf-8", errors="replace").read() if drive_path != "-" else ""
lines = text.splitlines()
res, notes = {}, []

def ts(line):
    m = re.match(r"(\d\d\d\d-\d\d-\d\d) (\d\d):(\d\d):(\d\d)\.(\d+)", line)
    if not m:
        return None
    return int(m.group(2)) * 3600 + int(m.group(3)) * 60 + int(m.group(4)) + float("0." + m.group(5))

# --- addon
ours = [l for l in lines if "PushMPC:" in l]
for l in ours:
    if any(x in l for x in ("video:", "video stays", "decoder ", "engine:", "upscaling", "multiplier:", "frame buffers:", "zero copy", "hdr metadata", "fonts:")):
        notes.append(l.split("PushMPC:", 1)[1].strip())
has_decoder = any("PushMPC: decoder" in l for l in lines)
kodi_codec = [l for l in lines if "Creating video codec" in l or "CAddonVideoCodec" in l and "Failed" in l]
# switched off: every open of the file is off, Kodi's parallel stream-detail probe too (only an open that is on measures interlacing)
res["addon"] = has_decoder if decode else (any("video stays" in l for l in lines) and not (has_decoder or any("PushMPC: interlacing measured" in l for l in lines)))

# --- pictures (the add-on's own log of each returned picture)
out = [(int(m.group(1)), m.group(2) == "1") for m in re.finditer(r"PushMPC: out pts=(-?\d+) real=(\d)", text)]
if decode:
    pts = [p for p, _ in out]
    real = sum(1 for _, r in out if r)
    d = [b - a for a, b in zip(pts, pts[1:])]
    step = 1e6 / (fps * k)
    on_grid = [x for x in d if abs(x - step) <= 1000.0 / k + 1.5]
    back = sum(1 for x in d if x <= 0)
    ratio = len(out) / real if real else 0
    grid_share = len(on_grid) / len(d) if d else 0
    res["pictures"] = bool(out) and back <= 2 and abs(ratio - k) <= 0.15 * k + 0.05 and grid_share >= 0.9
    notes.append(f"add-on returned {len(out)} pictures, {real} real (x{ratio:.2f}), {grid_share*100:.1f}% of steps on the "
                 f"{step/1000:.3f} ms grid, {back} steps back, median step {statistics.median(d)/1000 if d else 0:.3f} ms")
else:
    res["pictures"] = not out

# --- kodi: CAddonVideoCodec accepted the pictures
vc = [(int(m.group(1)), int(m.group(2)), int(m.group(3))) for m in
      re.finditer(r"CAddonVideoCodec: GetPicture::VC_PICTURE with pts (-?\d+) (\d+)x(\d+)", text)]
if decode:
    sizes = {(w, h) for _, w, h in vc}
    size_ok = (len(sizes) == 1 and (not size_up or all(w > 640 and h > 360 for w, h in sizes))) if size_any else sizes == {(ow, oh)}
    res["kodi"] = len(vc) >= 0.75 * len(out) and size_ok
    notes.append(f"Kodi took {len(vc)} add-on pictures, sizes {sorted(sizes)}")
else:
    res["kodi"] = not vc
cfg = [l.split(" - ", 1)[-1] for l in lines if "CRenderManager::Configure" in l or "Invalid framerate" in l
       or "framerate was:" in l or "Display resolution ADJUST" in l]
notes += [f"kodi: {c.strip()}" for c in cfg[:8]]

# --- render: LOGAVTIMING logs every PrepareNextRender call (one per rendered GUI frame) with the pts at the front of the
# render queue. Each picture reaches the front once, so distinct front pts per second = pictures the renderer took in
# (shown, or skipped because a newer one was already due); the loop rate is the GUI's achieved refresh (software GL on
# a runner is slower than the display mode). Pass: >= 85% of min(source x k, loop rate). At the quit Android takes the window
# away and Kodi's last render call comes up to a second later: that is no playing, so the calls count up to there.
# The jump a case asks for (drive.py: a seek; Kodi 22 makes one where the subtitles go on) is no steady playing either: from Kodi's seek to the first
# new picture behind it nothing counts, and that time is judged by itself. It is known by Kodi's own line on it: "dropped N pictures before the
# seek target". Those N lie before the target whatever we do, and they take N pictures' time on this host; JUMP_REST is for the seek itself (0.1 to
# 0.3 s in the cloud's emulators on 12-24). A seek Kodi makes because it is late has no such line, nor has Kodi 21: that counts as ever
JUMP_REST = 0.5
rend = []
gone = max((i for i, l in enumerate(lines) if "CXBMCApp::surfaceDestroyed" in l), default=len(lines))
for l in lines[:gone]:
    m = re.search(r"PrepareNextRender(?:\(\))?: frameOnScreen: (-?[\d.]+) renderPts: (-?[\d.]+) nextFramePts: (-?[\d.]+)", l)
    if m:
        t = ts(l)
        if t is not None:
            rend.append((t, float(m.group(3))))
hz = None
for l in lines:
    m = re.search(r"@ ?([\d.]+) ?Hz", l)
    if m and "Display" in l:
        hz = float(m.group(1))
if len(rend) > 10:
    first = {}   # each picture's first call
    for t, p in rend:
        first.setdefault(round(p), t)
    jumps = []   # Kodi's seek, the first new picture behind the decoder's reset (None: it never came), the pictures before the target
    over = next((ts(l) for l in lines[gone:gone + 1] + lines if "surfaceDestroyed" in l or "Stopping the application" in l), None) or rend[-1][0]
    for i, l in enumerate(lines[:gone]):
        m = re.search(r"dropped (\d+) pictures before the seek target ([\d.]+)", l)
        if not m or jumps or not re.search(r"DRIVE (setsubtitle|seek) ", drive):
            continue
        seeks = [(n, float(w.group(1))) for n, x in enumerate(lines[:i]) if (w := re.search(r"demuxer seek to: ([\d.]+)$", x))]
        n = next((n for n, to in reversed(seeks) if 0 <= float(m.group(2)) / 1000 - to <= 1000 / fps), None)   # the target is the first picture from there on
        if n is None or not rend[0][0] < ts(lines[n]) < over:
            continue
        reset = next(ts(x) for x in lines[n:] if "GENERAL_SYNCHRONIZE" in x or x is l)
        jumps.append((ts(lines[n]), min((x for x in first.values() if x > reset), default=None), int(m.group(1))))
    def steady(t):
        return not any(a < t <= (b or rend[-1][0]) for a, b, _ in jumps)
    span = rend[-1][0] - rend[0][0] - sum(max(0, (b or rend[-1][0]) - a) for a, b, _ in jumps)
    distinct = sum(1 for t in first.values() if steady(t))
    rate = distinct / span if span > 0 else 0
    loop = sum(1 for t, _ in rend if steady(t)) / span if span > 0 else 0
    want = fps * (k if decode else 1)
    need = 0.85 * min(want, loop)   # without a baseline (and on a healthy host): 85 % of what the source and the loop allow
    floor = 0.6 * need              # whatever the baseline says: below this a run is broken
    if host:
        need = floor
    elif base and base["y"] > 0:
        # the host's capacity, measured with Kodi alone on the x1 source in this run: an x1 case must reach 90 % of it; an xN
        # case the usual 85 % of min(source x k, loop), scaled by how far Kodi alone fell short of the source rate (never
        # raised above the usual requirement: a healthy host is judged as before)
        scale = min(1.0, base["y"] / fps)
        need = max(floor, 0.90 * base["y"] if want <= fps * 1.01 else need * scale)
    took = [((b or over) - a, (n / rate if rate else 0) + JUMP_REST) for a, b, n in jumps]   # and how long it may; one without a picture: up to the film's end
    late = any(lasted > may for lasted, may in took)
    res["render"] = rate >= need and not late
    print(f"render: {rate:.1f}/s vs Kodi-only baseline " + (f"{base['y']:.1f}/s (first {base['first']:.1f}, last {base['last']:.1f})" if base else "this case (the host's measure)" if host else "none") +
          f": need {need:.1f}/s: {'ok' if rate >= need else 'FAIL'}")
    for (a, b, n), (lasted, may) in zip(jumps, took):
        print(f"jump at {a - rend[0][0]:.1f} s: {'the next picture after' if b else 'no new picture up to the end,'} {lasted:.2f} s, {n} before the target, may take {may:.2f} s: {'FAIL' if lasted > may else 'ok'}")
    print(f"render-rate: {rate:.3f}")
    notes.append(f"renderer took {distinct} distinct pictures in {span:.1f} s{' of steady playing' if jumps else ''} = {rate:.1f}/s; render loop {loop:.1f}/s; source x{k if decode else 1} = "
                 f"{want:.1f}/s; display mode {hz or 'unknown'} Hz")
else:
    res["render"] = False
    notes.append("no LOGAVTIMING render lines")
drops = sum(1 for l in lines if "dropped in output" in l)
notes.append(f"VideoPlayer 'dropped in output': {drops}")

# --- drive
for key in ("seek_ok", "chapter_ok", "audio_ok"):
    m = re.search(r"DRIVE " + key + r" (True|False)", drive)
    if m:
        res[key] = m.group(1) == "True"
# subtitles: Kodi's JSON-RPC lists no subtitle streams in this setup even for its own player (subs_kodi), so the check is
# that Kodi opened the add-on's subtitle stream and libass made a track from it
if re.search(r"DRIVE subs_ok", drive):
    # Kodi 22 logs the track, Kodi 21 only libass starting for the subtitle stream
    res["subs"] = any(s in text for s in ("Creating new ASS track", "CDVDOverlayCodec", "Creating m_track", "Added subtitle file", "Creating ASS library structure"))
if "DRIVE: playing" not in drive and drive_path != "-":
    res["playing"] = False
# the status text (Brief unless the case says otherwise): service.py's own line, once a film, when the first picture the engine wrote is laid on Kodi's window: both
# halves have met in one folder then. Its warnings say why there is none
text_on = [l.split("PushMPC: ", 1)[1].strip() for l in lines if "PushMPC: the status text" in l]
notes.append("status text: " + ("; ".join(text_on) or "none"))
if decode and k > 1:
    res["status"] = any(l.startswith("the status text is on the film: ") for l in text_on)
audio = any("Creating audio thread" in l or "CVideoPlayerAudio::OpenStream" in l for l in lines)
notes.append(f"audio stream opened by Kodi: {audio}")
errors = [l for l in lines if re.search(r"ERROR <general>.*(VideoPlayer|CAddonVideoCodec|InputStream|RenderManager|PushMPC)", l)]
notes += ["ERROR: " + e.split("ERROR <general>:", 1)[-1].strip() for e in errors[:6]]

if case == "fonts":
    res["fonts"] = "fonts: 1 attachment(s) written" in text
if case == "hdr10_x2" and decode:
    res["hdrmeta"] = bool(re.search(r"hdr metadata: mastering yes \(max 1000\.0, min 0\.0001 cd/m2\).*MaxCLL 1000, MaxFALL 400", text))
if case.startswith("zerocopy"):
    # Kodi chose the frame buffers (dma-buf only when its renderer takes them); playback must work either way, and
    # where the add-on found Kodi's DRM-PRIME renderer the GPU engine must write into the dma-bufs in place
    res["buffers"] = "PushMPC: frame buffers:" in text
    if "PushMPC: frame buffers: dma-buf allowed" in text:
        res["inplace"] = "zero copy: the engine writes into Kodi's dma-buf" in text and "layout differs" not in text
    notes.append("zero copy used: " + str("zero copy: the engine writes into Kodi" in text))
if case.startswith("browse"):
    # Kodi's thumbnail and stream-detail probes: Kodi stays up, the add-on opens the files, its decoder is never asked for
    res = {"alive": bool(re.search(r"DRIVE browse_ok True", drive)),
           "probed": sum(1 for l in lines if "PushMPC: colour:" in l) >= 2,
           "kodi_decoder": not has_decoder and "a probe asked for the add-on's decoder" not in text}
    notes = [l.strip() for l in drive.splitlines() if l.startswith("DRIVE file")] + [
        f"add-on opened {sum(1 for l in lines if 'PushMPC: colour:' in l)} files for Kodi's probes"]
if case.startswith("pushcore"):
    # Windows: the pushcore route (pm_pushcore.dll and the stub core on WARP) produced the pictures
    res["pushcore"] = "engine: pushcore:" in text
    notes.append("pushcore frames: " + "; ".join(l.split("PushMPC:", 1)[1].strip() for l in lines if "PushMPC: pushcore" in l)[:400])
if case == "nis" and size == "up":
    res["gpu"] = "engine: GPU" in text
# a seek or chapter jump pauses the clock while Kodi refills: the render rate is judged on plain playback only
# zerocopy (Wayland, software Vulkan) checks the buffer path only: the GPU engine is far below real time there
required = ["addon", "pictures"] + ([] if case.startswith("zerocopy") else ["kodi"]) + ([] if case in ("seek", "chapter") or case.startswith("zerocopy") else ["render"]) + (["gpu"] if "gpu" in res else []) + (["pushcore"] if "pushcore" in res else []) + [x for x in ("buffers", "inplace") if x in res] + [x for x in ("fonts", "hdrmeta", "status") if x in res] + [x for x in ("seek_ok", "chapter_ok", "subs", "audio_ok", "playing") if x in res]
if case.startswith("browse"):
    required = ["alive", "probed", "kodi_decoder"]
ok = all(res.get(x) for x in required)
with open(summary, "a", encoding="utf-8") as f:
    f.write(f"### {case}: {'PASS' if ok else 'FAIL'}\n")
    f.write("checks: " + ", ".join(f"{x}={'ok' if res.get(x) else 'FAIL'}" for x in required) + "\n\n")
    for n in notes:
        f.write(f"- {n}\n")
    f.write("\n")
print(json.dumps({"case": case, "ok": ok, "checks": res}, indent=1))
print("\n".join(notes))
sys.exit(0 if ok else 1)
