"""Drive a running Kodi over JSON-RPC (TCP 9090, enabled by default for local programs) during a test case:
wait for playback, optionally seek / step a chapter / switch subtitles on, report player properties, then quit.
learn: the film under Auto, stopped; the add-on's service measures the engine some quiet minutes later; the film again.
made: as play, but the clock starts at the add-on's first picture, which Kodi's log (below <home>) names.
usage: drive.py <case> <seconds> [clips dir] [learn's wait] [home]   (case: play, made, seek, chapter, subs, browse, learn)"""
import functools, glob, json, os, socket, sys, time
print = functools.partial(print, flush=True)   # the output survives a kill

def rpc(method, params=None, timeout=5.0):
    """one request; Kodi also pushes notifications (Player.OnPlay ...) on the socket: skip them, return the reply"""
    msg = {"jsonrpc": "2.0", "id": 7, "method": method}
    if params is not None:
        msg["params"] = params
    dec = json.JSONDecoder()
    with socket.create_connection(("127.0.0.1", 9090), timeout=timeout) as s:
        s.sendall(json.dumps(msg).encode())
        s.settimeout(timeout)
        buf = ""
        while True:
            c = s.recv(65536)
            if not c:
                return None
            buf += c.decode("utf-8", "replace")
            while buf.strip():
                buf = buf.lstrip()
                try:
                    obj, end = dec.raw_decode(buf)
                except ValueError:
                    break
                buf = buf[end:]
                if isinstance(obj, dict) and obj.get("id") == 7:
                    return obj

PLAYER = [1]

def props():
    r = rpc("Player.GetProperties", {"playerid": PLAYER[0], "properties": ["time", "totaltime", "speed", "currentaudiostream",
            "currentsubtitle", "subtitleenabled"]})
    if r and "error" in r:
        print("DRIVE rpc error", json.dumps(r["error"]))
    return (r or {}).get("result", {})

def ms(t):
    return ((t.get("hours", 0) * 60 + t.get("minutes", 0)) * 60 + t.get("seconds", 0)) * 1000 + t.get("milliseconds", 0)

case, secs = sys.argv[1], float(sys.argv[2])
if case == "enable":
    # first start: enable the add-on the supported way (an add-on copied in by hand is registered disabled)
    # polled until Kodi answers, up to <seconds> (run_cases.py --first; at least 150 s), then until Kodi reports the
    # add-on enabled (up to 30 s)
    t0 = time.time()
    deadline = t0 + max(150.0, secs)
    while time.time() < deadline:
        try:
            r = rpc("Addons.SetAddonEnabled", {"addonid": "inputstream.pushmpc", "enabled": True})
            if r is not None:
                print(f"DRIVE JSON-RPC answered after {time.time() - t0:.1f} s")
                print("DRIVE enable", json.dumps(r))
                t1 = time.time()
                while True:
                    det = rpc("Addons.GetAddonDetails", {"addonid": "inputstream.pushmpc", "properties": ["enabled", "version"]})
                    if ((det or {}).get("result") or {}).get("addon", {}).get("enabled") or time.time() - t1 > 30:
                        break
                    time.sleep(1)
                print("DRIVE details", json.dumps(det))
                break
        except OSError:
            pass
        time.sleep(2)
    else:
        print(f"DRIVE: JSON-RPC never answered ({time.time() - t0:.0f} s)")
    try:
        rpc("Application.Quit")
    except OSError:
        pass
    sys.exit(0)
if case == "browse":
    # Kodi's Videos window on the clips folder: it extracts thumbnails and stream details of every clip (its probes)
    path = sys.argv[3].rstrip("/\\") + ("\\" if "\\" in sys.argv[3] else "/")
    deadline = time.time() + 120
    up = False
    while time.time() < deadline and not up:
        try:
            up = bool(rpc("JSONRPC.Ping"))
        except OSError:
            pass
        if not up:
            time.sleep(2)
    print("DRIVE up", up)
    print("DRIVE activate", json.dumps(rpc("GUI.ActivateWindow", {"window": "videos", "parameters": [path]}) if up else None))
    alive = up
    end = time.time() + secs
    while alive and time.time() < end:
        time.sleep(3)
        try:
            alive = (rpc("JSONRPC.Ping") or {}).get("result") == "pong"
        except OSError:
            alive = False
    if alive:
        r = rpc("Files.GetDirectory", {"directory": path, "media": "video", "properties": ["thumbnail", "streamdetails"]}, timeout=15)
        for f in ((r or {}).get("result") or {}).get("files") or []:
            sd = (f.get("streamdetails") or {}).get("video") or [{}]
            print("DRIVE file", f.get("label"), "thumbnail", bool(f.get("thumbnail")), "video", json.dumps(sd[0] if sd else {}))
    print("DRIVE browse_ok", alive)
    try:
        rpc("Application.Quit")
    except OSError:
        pass
    sys.exit(0)
deadline = time.time() + 90
while time.time() < deadline:
    try:
        r = rpc("Player.GetActivePlayers")
        if r and r.get("result"):
            PLAYER[0] = r["result"][0].get("playerid", 1)
            print("DRIVE players", json.dumps(r["result"]))
            break
    except OSError:
        pass
    time.sleep(1)
else:
    print("DRIVE: no active player"); sys.exit(0)
print("DRIVE: playing")
# the clock starts when Kodi shows the first picture (libass font setup can take seconds on a runner)
for _ in range(60):
    if ms(props().get("time", {})) > 300:
        break
    time.sleep(0.5)
def made():
    return any("PushMPC: out pts=" in open(f, encoding="utf-8", errors="replace").read() for f in glob.glob(os.path.join(sys.argv[5], "**", "kodi.log"), recursive=True))
if case == "made":   # Kodi's clock runs without a picture: Vulkan on a busy runner's processor took 7 s for its first one (run 53214732226), and Kodi was stopped before it was shown
    t0 = time.time()
    while not made() and time.time() - t0 < 30:
        time.sleep(0.5)
    print(f"DRIVE first picture {'there' if made() else 'NOT there'} {time.time() - t0:.1f} s later")
    deadline = time.time() + 90   # the rest below counts from here
time.sleep(min(4.0, secs))
p0 = props(); w0 = time.time(); print("DRIVE props0", json.dumps(p0))
if case in ("seek", "chapter"):
    # One rule for both jumps: the clock must pass the mark and stand where plain playback could not be. Kodi decodes from the
    # keyframe before the mark (a chapter step also shows those pictures), so a slow runner passes it some seconds later (Kodi 22,
    # run 45942669950: 3.0 s): wait for it while the jump is still distinguishable (until plain playback would be 1 s short of the
    # mark), then require the clock inside [mark, mark + 4.5 s] and more than 1 s ahead of plain playback
    mark, method, params = {
        "seek": (12000, "Player.Seek", {"playerid": PLAYER[0], "value": {"time": {"hours": 0, "minutes": 0, "seconds": 12, "milliseconds": 0}}}),
        "chapter": (10000, "Input.ExecuteAction", {"action": "chapterorbigstepforward"}),   # gen_clips.py: chapter 2
    }[case]
    t0 = ms(p0.get("time", {}))
    rpc(method, params)
    ws = time.time()
    while True:
        time.sleep(0.5)
        p1 = props(); t1 = ms(p1.get("time", {}))
        plain = t0 + (time.time() - w0) * 1000.0
        if t1 >= mark or plain >= mark - 1000:
            break
    print("DRIVE props1", json.dumps(p1))
    print(f"DRIVE {case} {t0} -> {t1} ms, {time.time() - ws:.1f} s after the jump; plain playback would be at {plain:.0f} ms")
    print(f"DRIVE {case}_ok", mark <= t1 <= mark + 4500 and t1 > plain + 1000)
elif case == "learn":
    film = (rpc("Player.GetItem", {"playerid": PLAYER[0], "properties": ["file"]}) or {}).get("result", {}).get("item", {}).get("file", "")
    print("DRIVE stop", json.dumps(rpc("Player.Stop", {"playerid": PLAYER[0]})))
    time.sleep(float(sys.argv[4]))   # service.py QUIET, and the work (run_cases.py)
    print("DRIVE again", film, json.dumps(rpc("Player.Open", {"item": {"file": film}}, timeout=20)))
    time.sleep(secs / 2)
    deadline = 0   # the rest below is none
elif case == "subs":
    subs = rpc("Player.GetProperties", {"playerid": PLAYER[0], "properties": ["subtitles"]})
    print("DRIVE subtitles", json.dumps(subs))
    for _ in range(5):   # libass may still be loading fonts: ask again until Kodi takes it
        r = rpc("Player.SetSubtitle", {"playerid": PLAYER[0], "subtitle": 0, "enable": True})
        print("DRIVE setsubtitle", json.dumps(r))
        time.sleep(2)
        p1 = props()
        if p1.get("subtitleenabled") and p1.get("currentsubtitle"):
            break
    print("DRIVE props1", json.dumps(p1))
    print("DRIVE subs_ok", bool(p1.get("subtitleenabled")) and bool(p1.get("currentsubtitle")))
    print("DRIVE audio_ok", bool(p1.get("currentaudiostream")))
rest = max(0.0, secs - (time.time() - (deadline - 90)))
time.sleep(min(rest, secs))
print("DRIVE final", json.dumps(props()))
try:
    rpc("Application.Quit")
except OSError:
    pass
