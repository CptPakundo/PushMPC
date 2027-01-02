"""Links from the web in a real Kodi: made-up streams from a server of this script on 127.0.0.1, one Kodi for all rows, no other network needed. Each row: who has to play the link (PushMPC, or
Kodi's own player behind it), and that nobody sees an error, that the film plays once, its pictures, sound, seek, pause, a setting changed in mid-film, its end, and how often the server was asked.

usage: web_cases.py --kodi "<command>" --home <kodi home> --addon <built add-on dir> --out <dir> [--cases a,b] [--alone]     (run_cases.py's words; needs ffmpeg; --alone: Kodi without the add-on, to compare)"""
import argparse, glob, http.server, json, os, re, shlex, shutil, signal, socket, socketserver, ssl, subprocess, sys, threading, time, urllib.parse

ap = argparse.ArgumentParser()
for a in ("--kodi", "--home", "--addon", "--out"): ap.add_argument(a, required=True)
ap.add_argument("--cases", default=""); ap.add_argument("--kill", default=""); ap.add_argument("--alone", action="store_true"); ap.add_argument("--port", type=int, default=8077)
a = ap.parse_args()
for x in ("home", "addon", "out"): setattr(a, x, os.path.abspath(getattr(a, x)))   # ffmpeg and openssl run in folders of their own
os.makedirs(a.out, exist_ok=True)
CLIPS = os.path.join(a.out, "clips"); HOST = f"http://127.0.0.1:{a.port}"; SAFE = f"https://127.0.0.1:{a.port + 1}"; REF = "|Referer=http%3A%2F%2Fok%2F"

# name: link, who plays it (ours, or Kodi: "kodi" = at its first try through us, "again" = our service plays it again, "nobody" = Kodi's own error is right), what is done meanwhile and what is asked
# for besides. gets: the most requests for the link itself; h: the quality's height; many: as a list of two films; over: the film ends by itself within the row; part: the list whose pieces are parts of one file: nothing behind a piece's end is asked for; cut: a connection ends within a piece, and the rest is asked for; fields: an interlaced film, which stays with Kodi's decoder whatever is set, and a changed setting does not hold it up; held: the server holds its answer back as the viewer stops, and Kodi's own file layer waits up to 20 s for it, without us too; silent: the server says nothing more in mid-film. Kodi's time, length and whether it can seek then stand as last said, for some 20 s, without us too, and that may be at nothing: the film's own pictures are asked for instead
ROWS = [
    ("mp4", "/f/film.mp4", "ours", dict(seek=1, pause=1, set=1, over=1)),
    ("mp4_no_ending", "/f/film.mp4?as=watch&token=secret", "ours", dict(name="watch", seek=1)),
    ("redirect", "/to/f/film.mp4", "ours", dict(seek=1)),
    ("headers", "/key/f/film.mp4" + REF, "ours", dict(seek=1)),
    ("live_ts", "/live/long.ts", "ours", dict(live=1, pause=1, set=1, gets=1)),
    ("live_ts_one", "/live/one/long.ts", "ours", dict(live=1, set=1, gets=1)),
    ("live_ts_late_key", "/live/late/long.ts", "ours", dict(live=1, gets=1, secs=13)),
    ("live_fields", "/live/close/fields.ts", "ours", dict(live=1, fields=1, gets=1)),
    ("stall", "/stall/film.ts", "ours", dict(secs=16)),
    ("hangs", "/hang/film.ts", "ours", dict(secs=14, held=1, silent=1)),
    ("hls", "/f/film.m3u8", "ours", dict(seek=1, pause=1, set=1, over=1, gets=1)),
    ("hls_no_ending", "/f/film.m3u8?as=play&token=secret", "ours", dict(name="play")),
    ("hls_headers", "/key/f/film.m3u8" + REF, "ours", dict(seek=1)),
    ("hls_redirect", "/to/f/film.m3u8", "ours", dict()),
    ("hls_fmp4", "/f/parts.m3u8", "ours", dict(seek=1)),
    ("hls_ranges", "/f/ranges.m3u8", "ours", dict(seek=1, part="ranges")),
    ("hls_ranges_cut", "/cut/ranges.m3u8", "ours", dict(part="ranges", cut=1)),
    ("hls_options", "/bar/options.m3u8", "ours", dict(seek=1)),   # a list, and a server that sends on, that would have Kodi post something and name a cookie
    ("hls_https", SAFE + "/f/film.m3u8", "ours", dict(seek=1, gets=1)),
    ("hls_live", "/grow/film.m3u8", "ours", dict(live=1, pause=1, set=1)),
    ("hls_missing", "/gap/film.m3u8", "ours", dict(secs=14)),
    ("hls_hangs", "/hang/film.m3u8", "ours", dict(secs=14, silent=1)),
    ("hls_best", "/f/many.m3u8", "ours", dict(h=720)),
    ("hls_slow_line", "/slow/many.m3u8", "ours", dict(h=360, secs=16)),
    ("hls_sounds", "/f/sounds.m3u8", "ours", dict()),
    ("hls_one", "/one/film.m3u8", "ours", dict()),
    ("hls_key", "/f/locked.m3u8", "again", dict(over=1)),
    ("hls_key_headers", "/key/f/locked.m3u8" + REF, "again", dict()),
    ("hls_key_in_list", "/f/locked.m3u8", "again", dict(many=1)),
    ("hls_key_plugin", "plugin:/f/locked.m3u8", "again", dict()),
    ("hls_key_resume", "/f/locked.m3u8", "again", dict(resume=6)),
    ("hls_picky", "/picky/film.m3u8", "again", dict()),
    ("hls_long", "/long/film.m3u8", "again", dict()),
    ("hls_long_many", "/f/long_many.m3u8", "again", dict()),
    ("plugin_mp4", "plugin:/f/film.mp4", "ours", dict()),
    ("song", "/f/song.mp3", "kodi", dict(sound_only=1, over=1)),
    ("unknown", "/f/film.nut", "kodi", dict(seek=1)),
    ("off_mp4", "/f/film.mp4", "kodi", dict(web="false", seek=1)),
    ("off_hls", "/key/f/film.m3u8" + REF, "again", dict(web="false")),
    ("off_live", "/live/long.ts", "kodi", dict(web="false", live=1, gets=1)),
    ("gone", "/f/nothing.mp4", "nobody", dict()),
    ("gone_hls", "/f/nothing.m3u8", "nobody", dict()),
    ("disc", "/f/disc.mp4", "nobody", dict(says="a disc")),   # by its bytes alone: the name .iso Kodi may keep for itself and look into as a folder, as with Flatpak's add-on for SACDs, and then it asks nobody
    ("no_server", "http://127.0.0.1:9/film.mp4", "nobody", dict()),
]


def ff(*args):
    subprocess.run(["ffmpeg", "-v", "error", "-y", *args], check=True, cwd=CLIPS)


def clips():
    os.makedirs(CLIPS, exist_ok=True)
    if os.path.exists(os.path.join(CLIPS, "done")): return
    def film(name, size, secs, rate): ff("-f", "lavfi", "-i", f"testsrc2=s={size}:r=24", "-f", "lavfi", "-i", "sine=440:r=48000", "-t", str(secs), "-c:v", "libx264", "-preset", "veryfast", "-g", "48", "-b:v", rate, "-maxrate", rate, "-bufsize", rate, "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "64k", name)
    film("film.mp4", "640x360", 24, "600k"); film("long.ts", "640x360", 90, "600k"); film("big.mp4", "1280x720", 24, "2500k"); film("huge.mp4", "1920x1080", 24, "5000k")
    ff("-f", "lavfi", "-i", "testsrc2=s=640x360:r=50", "-f", "lavfi", "-i", "sine=440:r=48000", "-t", "90", "-vf", "tinterlace=interleave_top", "-c:v", "libx264", "-preset", "veryfast", "-flags", "+ilme+ildct", "-g", "25", "-b:v", "600k", "-maxrate", "600k", "-bufsize", "600k", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "64k", "fields.ts")
    ff("-i", "film.mp4", "-c", "copy", "film.ts"); ff("-i", "film.mp4", "-c", "copy", "film.nut"); ff("-i", "film.mp4", "-vn", "-c:a", "libmp3lame", "song.mp3")
    hls = ["-hls_time", "2", "-hls_list_size", "0", "-f", "hls"]
    for n in ("film", "big", "huge"): ff("-i", n + ".mp4", "-c", "copy", *hls, "-hls_segment_filename", n + "%02d.ts", n + ".m3u8")
    ff("-i", "film.mp4", "-c", "copy", *hls, "-hls_segment_type", "fmp4", "-hls_fmp4_init_filename", "init.mp4", "-hls_segment_filename", "part%02d.m4s", "parts.m3u8")
    ff("-i", "film.mp4", "-c", "copy", *hls, "-hls_flags", "single_file", "-hls_segment_filename", "ranges.ts", "ranges.m3u8")
    ff("-i", "film.mp4", "-an", "-c", "copy", *hls, "-hls_segment_filename", "mute%02d.ts", "mute.m3u8"); ff("-i", "film.mp4", "-vn", "-c", "copy", *hls, "-hls_segment_filename", "sound%02d.ts", "sound.m3u8")
    open(os.path.join(CLIPS, "key.bin"), "wb").write(b"0123456789abcdef"); open(os.path.join(CLIPS, "key.txt"), "w").write("key.bin\n" + os.path.join(CLIPS, "key.bin") + "\n")
    ff("-i", "film.mp4", "-c", "copy", *hls, "-hls_key_info_file", "key.txt", "-hls_segment_filename", "locked%02d.ts", "locked.m3u8")
    named = open(os.path.join(CLIPS, "film.m3u8")).read().split("\n")
    open(os.path.join(CLIPS, "options.m3u8"), "w").write("\n".join(l if not l.endswith(".ts") else ("" if l[-4] in "02468" else HOST + "/f/") + l + "|postdata=YQ%3D%3D&Cookie=a%3Db" for l in named))
    tag = '#EXT-X-STREAM-INF:BANDWIDTH=%d,RESOLUTION=%s,CODECS="avc1.64001f,mp4a.40.2"\n%s.m3u8\n'
    open(os.path.join(CLIPS, "many.m3u8"), "w").write("#EXTM3U\n" + tag % (800000, "640x360", "film") + tag % (6000000, "1920x1080", "huge") + tag % (3000000, "1280x720", "big"))
    open(os.path.join(CLIPS, "long_many.m3u8"), "w").write("#EXTM3U\n" + tag % (800000, "640x360", "/long/film"))
    open(os.path.join(CLIPS, "sounds.m3u8"), "w").write('#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="a",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="sound.m3u8"\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="other",NAME="No",URI="nothing.m3u8"\n#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS="avc1.64001f,mp4a.40.2",AUDIO="a"\nmute.m3u8\n')
    open(os.path.join(CLIPS, "disc.mp4"), "wb").write(bytes(0x8001) + b"CD001" + bytes(99999))   # the beginning of one, and nothing in it
    open(os.path.join(CLIPS, "done"), "w").close()


TYPES = {".mp4": "video/mp4", ".ts": "video/mp2t", ".m4s": "video/mp4", ".m3u8": "application/vnd.apple.mpegurl", ".mp3": "audio/mpeg"}
asked, busy, most, began, sent = [], {}, {}, {}, []   # each request of the row; open now, and most at once, by what it asks for; what was given: file, from where, how many bytes


class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *x): pass
    def do_HEAD(self): self.do_GET()
    def do_POST(self): self.close_connection = True; self.do_GET()
    def head(self, code, kind, size=None, **more):
        self.send_response(code); self.send_header("Content-Type", kind)
        if size is None: self.send_header("Connection", "close"); self.close_connection = True
        else: self.send_header("Content-Length", str(size))
        for k, v in more.items(): self.send_header(k.replace("_", "-"), v)
        self.end_headers()
    def give(self, data, pause=0.0, start=0):   # pause: seconds between two bits of 16 KB
        mine = [urllib.parse.urlparse(self.path).path.split("/")[-1], start, 0]; sent.append(mine)
        for at in range(0, len(data), 16384):
            self.wfile.write(data[at:at + 16384]); mine[2] += len(data[at:at + 16384]); time.sleep(pause)
    def do_GET(self):
        u = urllib.parse.urlparse(self.path); way = u.path.split("/")[1:-1]; leaf = urllib.parse.unquote(u.path.split("/")[-1]).split("|")[0]; f = os.path.join(CLIPS, leaf); got = self.command == "GET"
        asked.append((time.time(), self.command, self.path, self.headers.get("Referer"), self.headers.get("User-Agent", ""), self.headers.get("Cookie")))
        what = u.path if got else None
        if got: busy[what] = busy.get(what, 0) + 1; most[what] = max(most.get(what, 0), busy[what])
        try: self.answer(u, way, leaf, f, got)
        except OSError: pass
        finally:
            if got: busy[what] -= 1
    def answer(self, u, way, leaf, f, got):
        kind = TYPES.get(os.path.splitext(leaf)[1], "application/octet-stream")
        if "to" in way: return self.head(302, "text/plain", 0, Location="/" + "/".join(["moved"] + [x for x in way if x != "to"] + [leaf]))
        if "bar" in way: return self.head(302, "text/plain", 0, Location="/f|Cookie=a%3Db/" + leaf)
        if "key" in way and self.headers.get("Referer") != "http://ok/": return self.head(403, "text/plain", 0)
        if "one" in way and got and busy[u.path] > 1: return self.head(503, "text/plain", 0)
        if "picky" in way and not self.headers.get("User-Agent", "").startswith("Kodi") or "picky" in way and leaf.endswith(".ts") and not self.headers.get("Icy-MetaData"): return self.head(403, "text/plain", 0)
        if not os.path.isfile(f) or "gap" in way and leaf == "film03.ts": return self.head(404, "text/plain", 0)
        size = os.path.getsize(f)
        if "live" in way:   # as it is made: two seconds ahead at the start (close: one), no length
            self.head(200, kind)
            data, t, at = open(f, "rb").read(), time.time(), 0; rate = len(data) / 90
            if "late" in way: data = data[int(rate * 8.6) // 188 * 188:]   # in the middle, 1.4 s before a key picture
            while got and at < len(data):
                to = int((time.time() - t + (1 if "close" in way else 2)) * rate) // 188 * 188; self.wfile.write(data[at:to]); at = max(at, to); time.sleep(0.05)
            return
        if "grow" in way and leaf.endswith(".m3u8"):   # a list that gets a piece every two seconds and drops its oldest
            lines = open(f).read().split("\n"); pieces = [(lines[i], lines[i + 1]) for i, l in enumerate(lines) if l.startswith("#EXTINF")]
            n = 4 + int((time.time() - began.setdefault(u.path, time.time())) / 2); first = max(0, n - 6)
            text = f"#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n#EXT-X-MEDIA-SEQUENCE:{first}\n" + "".join(f"{i}\n{p}\n" for i, p in pieces[first:n])
            self.head(200, kind, len(text)); return self.give(text.encode()) if got else None
        if "long" in way and leaf.endswith(".m3u8"):   # nine megabytes of it
            text = open(f, "rb").read() + (b"#" + b"x" * 98 + b"\n") * 90000; self.head(200, kind, len(text)); return self.give(text) if got else None
        m = re.match(r"bytes=(\d*)-(\d*)", self.headers.get("Range") or ""); start, end = 0, size - 1
        if m and m[1]: start, end = int(m[1]), min(int(m[2]) if m[2] else size - 1, size - 1)
        if start >= size: return self.head(416, kind, 0, Content_Range=f"bytes */{size}")
        self.head(206 if m else 200, kind, end - start + 1, Accept_Ranges="bytes", **({"Content_Range": f"bytes {start}-{end}/{size}"} if m else {}))
        if not got: return
        data = open(f, "rb").read()[start:end + 1]
        if "stall" in way and start < size // 2:   # it stops for five seconds, three seconds ahead of the film at most
            n = size // 2 - start; self.give(data[:n]); time.sleep(5); data = data[n:]
        if "hang" in way and (leaf == "film04.ts" or leaf == "film.ts") and start < size // 2:   # nothing comes any more: the viewer presses stop
            self.give(data[:len(data) // 2]); return time.sleep(60)
        if "cut" in way and leaf.endswith(".ts") and start and not most.get("cut"):   # once
            most["cut"] = 1; self.close_connection = True; data = data[:min(len(data), 100000)]
        self.give(data, 16384 * 8 / 1.5e6 if "slow" in way and leaf.endswith(".ts") else 0, start)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    def handle_error(self, *x): pass


class Talk:   # one connection for all of it: Kodi 21 announces to a list of connections while others come and go in it, and ends by that now and then
    wire, buf, n = None, "", 0
def rpc(method, timeout=8, **params):
    try:
        if not Talk.wire: Talk.wire, Talk.buf = socket.create_connection(("127.0.0.1", 9090), timeout), ""
        Talk.n += 1; Talk.wire.sendall(json.dumps({"jsonrpc": "2.0", "id": Talk.n, "method": method, "params": params}).encode()); Talk.wire.settimeout(timeout); dec = json.JSONDecoder()
        while True:
            Talk.buf = Talk.buf.lstrip()
            try: obj, end = dec.raw_decode(Talk.buf)
            except ValueError:
                part = Talk.wire.recv(65536)
                if not part: raise OSError("closed")
                Talk.buf += part.decode("utf-8", "replace"); continue
            Talk.buf = Talk.buf[end:]
            if obj.get("id") == Talk.n: return obj.get("result", obj.get("error"))
    except OSError:
        if Talk.wire: Talk.wire.close()
        Talk.wire = None
        return None


PLUGIN = "plugin://plugin.video.webcases/?"
def helper():   # an add-on that hands Kodi a link without naming an input stream add-on, and sets a setting of ours, which JSON-RPC cannot
    d = os.path.join(a.home, "addons", "plugin.video.webcases"); os.makedirs(d, exist_ok=True)
    open(os.path.join(d, "addon.xml"), "w").write("""<?xml version="1.0" encoding="UTF-8"?>
<addon id="plugin.video.webcases" version="1.0.0" name="Web cases" provider-name="test"><requires><import addon="xbmc.python" version="3.0.0"/></requires>
<extension point="xbmc.python.pluginsource" library="main.py"><provides>video</provides></extension>
<extension point="xbmc.addon.metadata"><platform>all</platform><license>GPL-3.0-or-later</license><summary lang="en_GB">Links for a test</summary></extension></addon>""")
    open(os.path.join(d, "main.py"), "w").write("""import sys, urllib.parse, xbmcaddon, xbmcgui, xbmcplugin
q = dict(urllib.parse.parse_qsl(sys.argv[2][1:]))
if 'set' in q: xbmcaddon.Addon('inputstream.pushmpc').setSetting(q['set'], q['to'])
xbmcplugin.setResolvedUrl(int(sys.argv[1]), 'link' in q, xbmcgui.ListItem(path=q.get('link', '')))
""")
def setting(name, to): rpc("Files.GetDirectory", directory=PLUGIN + urllib.parse.urlencode({"set": name, "to": to}))


def ms(t): return ((t.get("hours", 0) * 60 + t.get("minutes", 0)) * 60 + t.get("seconds", 0)) * 1000 + t.get("milliseconds", 0) if t else -1
def props():
    for p in rpc("Player.GetActivePlayers") or []:
        r = rpc("Player.GetProperties", playerid=p["playerid"], properties=["time", "totaltime", "speed", "canseek", "position", "currentaudiostream", "live"])
        if r and "time" in r: return dict(r, id=p["playerid"])
    return None


def play(name, link, who, do):
    plug = link.startswith("plugin:"); link = link[7:] if plug else link; url = link if "://" in link[:8] else HOST + link
    if do.get("name"): url = url.replace(do["name"], do["name"])   # (the address ends in a word that names no kind of file)
    item = PLUGIN + urllib.parse.urlencode({"link": url}) if plug else url
    asked.clear(); most.clear(); began.clear(); sent.clear(); seen, notes, bad, full = [], [], [], []
    def ask(ok, what): (notes if ok else bad).append(what)
    if "web" in do: setting("web", do["web"])
    start = os.path.getsize(LOG); t0 = time.time(); secs = do.get("secs", 9)
    if do.get("many"):
        rpc("Playlist.Clear", playlistid=1)
        for x in (item, HOST + "/f/film.mp4"): rpc("Playlist.Add", playlistid=1, item={"file": x})
        rpc("Player.Open", item={"playlistid": 1, "position": 0})
    elif do.get("resume"): rpc("Player.Open", item={"file": item}, options={"resume": {"hours": 0, "minutes": 0, "seconds": do["resume"], "milliseconds": 0}})
    else: rpc("Player.Open", timeout=40, item={"file": item})
    def window():
        if (rpc("XBMC.GetInfoBooleans", booleans=["Window.IsVisible(fullscreenvideo)"]) or {}).get("Window.IsVisible(fullscreenvideo)"): full.append(1)
        return ((rpc("GUI.GetProperties", properties=["currentwindow"]) or {}).get("currentwindow") or {}).get("label", "")
    def watch(until, limit):
        t = time.time()
        while time.time() - t < limit:
            w = window(); seen.append(w) if w not in seen else None
            if until(): return True
            time.sleep(0.15)
        return False
    dialog = lambda: "OK dialog" in seen
    if who == "nobody":
        watch(dialog, 30); ask(dialog(), "Kodi's own error"); rpc("Input.ExecuteAction", action="close")
    else:
        by_pictures = do.get("silent") and not a.alone
        def plays(): return max((int(x) for x in re.findall(rb"out pts=(\d+)", open(LOG, "rb").read()[start:])), default=0) > 1e6 if by_pictures else ms((props() or {}).get("time")) > 300   # a second of the film: more than lies ready before its start
        up = watch(lambda: dialog() or plays(), 30); ask(up and not dialog(), f"it plays after {time.time() - t0:.1f} s"); last = []   # what the player said last
        def sounds(): last[:] = [props() or {}]; return dialog() or last[0].get("currentaudiostream")
        ask(watch(sounds, 3) and not dialog(), "sound"); p = last[0]; live = do.get("live")
        if do.get("resume"): ask(do["resume"] - 2.5 <= ms(p.get("time")) / 1000 <= do["resume"] + 4, f"from the viewer's place, {ms(p.get('time')) / 1000:.1f} s")
        watch(dialog, max(1, secs - 6)); now = props() or {}   # not sooner: Kodi, with this add-on and without, shows a film for some 0.3 s before it says its length and that it can seek
        if not by_pictures: ask(bool(now.get("canseek")) != bool(live), f"seek {'refused' if live else 'allowed'}"); ask((ms(now.get("totaltime")) <= 0) == bool(live), f"length {ms(now.get('totaltime')) / 1000:.0f} s")
        if do.get("set"):
            n = len([x for x in asked if x[1] == "GET" and not x[2].endswith((".ts", ".m4s"))]); setting("smoother", "3"); watch(dialog, 3)
            text = open(LOG, "rb").read()[start:].decode("utf-8", "replace"); ask("x3" in text, "a setting changed in mid-film counts"); setting("smoother", "2")
            more = len([x for x in asked if x[1] == "GET" and not x[2].endswith((".ts", ".m4s"))]) - n; ask(more <= (3 if "grow" in link else 0), f"... with {more} more requests")
        if do.get("fields"):   # the picture's clock, looked at while the setting changes: 0.3 to 0.7 s as measured, 2.4 where its fields were measured anew
            setting("smoother", "3"); stood, moved, was, began_at = 0, time.time(), -1, time.time()
            while time.time() - began_at < 8:
                x = ms((props() or {}).get("time")); now = time.time(); stood = max(stood, now - moved)
                if x != was: was, moved = x, now
                time.sleep(0.03)
            setting("smoother", "2"); ask(stood < 1.5, f"a changed setting: the film stands for {stood:.2f} s at most")
        if do.get("pause"):
            rpc("Player.PlayPause", playerid=p.get("id", 1), play=False); time.sleep(0.7); x = ms((props() or {}).get("time")); time.sleep(2); y = ms((props() or {}).get("time")); rpc("Player.PlayPause", playerid=p.get("id", 1), play=True)
            watch(dialog, 2); z = ms((props() or {}).get("time")); ask(abs(y - x) < 200 < z - y, f"a pause stands ({y - x} ms) and goes on ({z - y} ms)")
        if do.get("seek"):
            rpc("Player.Seek", playerid=p.get("id", 1), value={"time": {"hours": 0, "minutes": 0, "seconds": 18, "milliseconds": 0}}); watch(lambda: ms((props() or {}).get("time")) > 18300, 12); x = ms((props() or {}).get("time")); ask(18000 < x < 23000, f"a seek to 18 s plays on at {x / 1000:.1f} s")
        if do.get("over"): ask(watch(lambda: not props(), 26), "the end comes"); time.sleep(1.5); ask(not props(), "once")
        if do.get("many"): ask(watch(lambda: (props() or {}).get("position") == 1 and ms((props() or {}).get("time")) > 300, 40), "the list's next film")
        ask(not dialog(), "no error"); ask(do.get("sound_only") or bool(full), "fills the screen")
        t = time.time(); rpc("Player.Stop", playerid=p.get("id", 1), timeout=40); watch(lambda: not props(), 40); ask(time.time() - t < (25 if do.get("held") else 3), f"stops in {time.time() - t:.1f} s")
    time.sleep(0.5); log = open(LOG, "rb").read()[start:].decode("utf-8", "replace"); open(os.path.join(a.out, name + ".log"), "w", encoding="utf-8").write(log)
    first = log.split("VideoPlayer::OpenFile", 3); mine = len(re.findall(r"out pts=-?\d+ real=1", log)); made = len(re.findall(r"out pts=-?\d+ real=0", log)); back = re.search(r"Kodi's own player takes it: (.*)", log)
    if not a.alone:
        if do.get("fields"): ask(mine == 0 and log.count("interlacing measured") == 1 and not back, f"with Kodi's decoder, its fields measured {log.count('interlacing measured')} times")
        elif who == "ours": ask(mine > 20 and made > 20, f"{mine} pictures and {made} added"); ask(not back, "by PushMPC" + (f", no: {back[1]}" if back else ""))
        elif who != "nobody": ask(mine == 0 or do.get("many"), "by Kodi: " + (back[1] if back else "")); ask((log.count("VideoPlayer::OpenFile") == (3 if do.get("many") else 2)) == (who == "again") or do.get("sound_only"), f"{log.count('VideoPlayer::OpenFile')} starts")
        said = "".join(l for l in log.split("\n") if "PushMPC" in l or "AddOnLog" in l); ask("token" not in said and urllib.parse.urlparse(url.split("|")[0]).path not in said, "no address in full in our log lines")
        if do.get("part"):
            parts = [(int(at), int(n)) for n, at in re.findall(r"#EXT-X-BYTERANGE:(\d+)@(\d+)", open(os.path.join(CLIPS, do["part"] + ".m3u8")).read())]
            gave = [(start, start + n) for leaf, start, n in list(sent) if leaf == do["part"] + ".ts"]; more = [end - next(at + size for at, size in parts if start < at + size) for start, end in gave]
            if not do.get("cut"): ask(more and max(more) <= 0, f"{max(more, default=0)} bytes behind a piece's end at most, in {len(more)} requests")
            else: ask(any(end - start == 100000 and any(b == end for b, _ in gave) for start, end in gave), "what a broken connection left out is asked for")
        if do.get("says"): ask(back and back[1].strip() == do["says"], "found to be " + (back[1].strip() if back else "a film"))
        if do.get("h"): q = re.findall(r"decoder .*?, x\d+, output (\d+)x(\d+)", log); ask(q and int(q[-1][1]) == do["h"], f"quality {q[-1:] }")
    gets = [x for x in asked if x[1] == "GET" and urllib.parse.urlparse(x[2]).path == urllib.parse.urlparse(link.split("|")[0]).path]
    odd = [f"{x[1]} {x[5]}" for x in asked if x[1] not in ("GET", "HEAD") or x[5]]; ask(not odd, f"{len(odd)} requests that post or name a cookie")
    if do.get("gets") and not a.alone: ask(len(gets) <= do["gets"], f"asked {len(gets)} times for the link")
    else: notes.append(f"asked {len(gets)} times for the link")
    notes.append(f"{len([x for x in asked if x[1] == 'GET'])} requests in all, at most {max(most.values(), default=0)} at once for one thing")
    if "web" in do: setting("web", "true")
    print(f"{'PASS' if not bad else 'FAIL'} {name}: " + "; ".join((["NOT: " + "; NOT: ".join(bad)] if bad else []) + notes), flush=True)
    return not bad


clips()
ud = os.path.join(a.home, "userdata"); os.makedirs(os.path.join(ud, "addon_data", "inputstream.pushmpc"), exist_ok=True)
subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=web_cases.py", "-addext", "subjectAltName=IP:127.0.0.1", "-keyout", "own.key", "-out", "own.pem"], check=True, cwd=ud, stderr=subprocess.DEVNULL)
tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); tls.load_cert_chain(os.path.join(ud, "own.pem"), os.path.join(ud, "own.key"))   # the one certificate this Kodi trusts (catrustfile)
for port in (a.port, a.port + 1):
    server = Server(("127.0.0.1", port), Web)
    if port != a.port: server.socket = tls.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)   # each greeting on its own request's thread
    threading.Thread(target=server.serve_forever, daemon=True).start()
dst = os.path.join(a.home, "addons", "inputstream.pushmpc"); shutil.rmtree(dst, ignore_errors=True); shutil.copytree(a.addon, dst); helper()
open(os.path.join(ud, "advancedsettings.xml"), "w").write('<advancedsettings version="1.0"><loglevel hide="true">1</loglevel><network><catrustfile>special://userdata/own.pem</catrustfile></network></advancedsettings>')
open(os.path.join(ud, "guisettings.xml"), "w").write('<settings version="2"><setting id="services.esenabled">true</setting><setting id="videoplayer.adjustrefreshrate">0</setting><setting id="debug.extralogging">true</setting><setting id="debug.setextraloglevel">32768</setting></settings>')
open(os.path.join(ud, "addon_data", "inputstream.pushmpc", "settings.xml"), "w").write('<settings version="2"><setting id="enabled">true</setting><setting id="smoother">2</setting><setting id="upscale">1</setting><setting id="engine">1</setting></settings>')
def logs(): return glob.glob(os.path.join(a.home, "**", "kodi.log"), recursive=True)
for x in logs(): os.remove(x)
kodi = subprocess.Popen(shlex.split(a.kodi), stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, start_new_session=True); failed = []
try:
    t = time.time()
    while rpc("JSONRPC.Ping") != "pong":
        if time.time() - t > 150: sys.exit("Kodi did not answer")
        time.sleep(0.5)
    time.sleep(4); LOG = logs()[0]
    for x in ("plugin.video.webcases", "inputstream.pushmpc"): print(x, rpc("Addons.SetAddonEnabled", addonid=x, enabled=not (a.alone and x.startswith("input"))))
    time.sleep(3); rpc("Input.ExecuteAction", action="close")
    for name, link, who, do in ROWS:
        if a.cases and name not in a.cases.split(","): continue
        if not play(name, link, who, do): failed.append(name)
        if kodi.poll() is not None: sys.exit(f"Kodi is gone behind {name}")
finally:
    rpc("Application.Quit")
    try: kodi.wait(20)
    except subprocess.TimeoutExpired: os.killpg(kodi.pid, signal.SIGKILL)
    if a.kill: subprocess.run(a.kill, shell=True, check=False)
print("web_cases:", f"{len(failed)} FAILED: {failed}" if failed else "all rows pass")
sys.exit(bool(failed))
