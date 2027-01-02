#!/usr/bin/env python3
"""mac_picture.py: the film of mac_pixel_test.sh, and the judge of the pictures of the screen it takes. No module beyond Python's own: GitHub's Mac has no other.
  film <file>        a moving film of 320x180, YUV4MPEG2, a minute long: a mark of another colour in each corner, a bar that moves; everything else stands still
  judge <folder>     every shot the test took: does the film fill its window in its own shape? With and without upscaling, and with HDR, is it the picture it should be?
  self               the judge itself, on pictures made here: right ones pass, small in a corner, stretched and out of the middle do not
"""
import glob, os, re, struct, sys, tempfile

W, H, MARK = 320, 180, 40
MARKS = {"red": (200, 40, 40), "green": (40, 180, 40), "blue": (50, 50, 210), "yellow": (200, 200, 40)}   # left above, right above, left below, right below
CORNER = {"red": (0, 0), "green": (1, 0), "blue": (0, 1), "yellow": (1, 1)}
BAR = (84, 96)                      # the rows it moves in
STILL = (56, 8, 264, 172)           # between the marks: what is compared, without the bar's rows
CHECKS = (56, 8, 264, 76)           # of it the squares: where enlarging shows its edges
STATES = ("window", "larger", "full", "back", "paused", "paused-full", "start-full")


def still():
    """the film without its bar, rows of (r, g, b)"""
    rows = []
    for y in range(H):
        row = []
        for x in range(W):
            v = 200 if ((x // 8 + y // 8) & 1) else 60
            if y >= BAR[0]: v = 16 if y < BAR[1] else 16 + 219 * x // (W - 1)
            if abs(x - y * W // H) < 1: v = 235
            row.append((v, v, v))
        rows.append(row)
    for name, (right, low) in CORNER.items():
        for y in range(MARK):
            for x in range(MARK): rows[y + low * (H - MARK)][x + right * (W - MARK)] = MARKS[name]
    return rows


def film(path):
    rows = still()
    byte = lambda v: max(0, min(255, int(v + 0.5)))
    luma = [bytes(byte(16 + (65.481 * r + 128.553 * g + 24.966 * b) / 255) for r, g, b in row) for row in rows]
    cb = b"".join(bytes(byte(128 + (-37.797 * r - 74.203 * g + 112 * b) / 255) for r, g, b in row[::2]) for row in rows[::2])
    cr = b"".join(bytes(byte(128 + (112 * r - 93.786 * g - 18.214 * b) / 255) for r, g, b in row[::2]) for row in rows[::2])
    head, tail, dark, light = b"".join(luma[:BAR[0]]), b"".join(luma[BAR[1]:]), bytes([30]) * W, bytes([220]) * 24
    with open(path, "wb") as f:
        f.write(b"YUV4MPEG2 W320 H180 F10:1 Ip A1:1 C420\n")
        for n in range(600):
            x = n * 5 % (W - 24)
            f.write(b"FRAME\n" + head + (dark[:x] + light + dark[x + 24:]) * (BAR[1] - BAR[0]) + tail + cb + cr)


class Shot:
    def __init__(self, w, h, rows): self.w, self.h, self.rows = w, h, rows    # rows of bytes, b g r and what follows, n a pixel
    n = 4

    def at(self, x, y): r, i = self.rows[y], x * self.n; return r[i + 2], r[i + 1], r[i]

    @classmethod
    def load(cls, path):
        with open(path, "rb") as f: b = f.read()
        off, = struct.unpack_from("<I", b, 10); w, h, _, bits = struct.unpack_from("<iiHH", b, 18)
        n = bits // 8; pitch = (w * n + 3) & ~3; rows = [b[off + y * pitch: off + y * pitch + w * n] for y in range(abs(h))]
        s = cls(w, abs(h), rows if h < 0 else rows[::-1]); s.n = n
        return s


def is_mark(name, c):
    """by which colours lead, not by how much: a film in HDR shows other numbers"""
    r, g, b = c
    return {"red": r > 90 and r > 1.8 * g and r > 1.8 * b, "green": g > 80 and g > 1.6 * r and g > 1.6 * b,
            "blue": b > 90 and b > 1.6 * r and b > 1.6 * g, "yellow": r > 90 and g > 90 and min(r, g) > 1.6 * b and max(r, g) < 1.6 * min(r, g)}[name]


def largest(shot, name, area):
    """the largest patch of a mark's colour in the window: left, top, right, bottom (the ends not in it), or None"""
    x0, y0, x1, y1 = area; seen = set(); best = (0, None)
    for y in range(y0 + 2, y1, 5):
        for x in range(x0 + 2, x1, 5):
            if (x, y) in seen or not is_mark(name, shot.at(x, y)): continue
            stack = [(x, y)]; seen.add((x, y)); n = 0; l = r = x; t = b = y
            while stack:
                u, v = stack.pop(); n += 1; l = min(l, u); r = max(r, u); t = min(t, v); b = max(b, v)
                for p in ((u + 1, v), (u - 1, v), (u, v + 1), (u, v - 1)):
                    if x0 <= p[0] < x1 and y0 <= p[1] < y1 and p not in seen and is_mark(name, shot.at(*p)): seen.add(p); stack.append(p)
            if n > best[0]: best = (n, (l, t, r + 1, b + 1))
    return best[1]


def place(shot, window, view):
    """where the film stands, and what is wrong with that. window: x, y, w, h on the screen; view: the size the output was told last, None: not known"""
    x, y, w, h = window
    area = max(0, x), max(0, y), min(shot.w, x + w), min(shot.h, y + h)
    m = {name: largest(shot, name, area) for name in MARKS}
    gone = [name for name in MARKS if not m[name]]
    if gone: return None, ["the film is not seen whole: no " + ", ".join(gone) + " mark in the window"]
    l, r = min(m["red"][0], m["blue"][0]), max(m["green"][2], m["yellow"][2])
    t, b = min(m["red"][1], m["green"][1]), max(m["blue"][3], m["yellow"][3])
    fw, fh = r - l, b - t; bad = []; near = 3 + fw // 200
    if abs(fw * H - fh * W) > near * W: bad.append(f"not in its shape: {fw}x{fh}, {fw / fh:.3f} for {W / H:.3f}")
    for name, (a, c, d, e) in m.items():
        if abs((d - a) - (e - c)) > 3 + (d - a) // 10: bad.append(f"the {name} mark is {d - a}x{e - c}, not square"); break
    if abs((l + r) - (2 * x + w)) > 2 * near: bad.append(f"not in the middle of its window: {l - x} left of it, {x + w - r} right")
    if fw < w - near and view is None: bad.append(f"{fw} wide in a window of {w}, and nobody said how large the view is")
    if view:
        if abs(view[0] - w) > near: bad.append(f"the output was told {view[0]}x{view[1]}, the window is {w} wide")
        s = min(view[0] / W, view[1] / H)
        if abs(fw - W * s) > near: bad.append(f"{fw}x{fh} in a view of {view[0]}x{view[1]}: it would fill it at {W * s:.0f}x{H * s:.0f}")
        if not y + view[1] / 2 - near <= (t + b) / 2 <= y + h - view[1] / 2 + near: bad.append(f"too high or too low: its middle at {(t + b) / 2 - y:.0f} in a window {h} high")
    return (l, t, r, b), bad


def told(folder, name):
    """what the test wrote beside a shot: the window, the view's size the output was told last, the size the layer drew last"""
    screen = window = view = layer = None
    with open(f"{folder}/{name}.sizes", errors="replace") as f:
        for line in f:
            v = [int(float(n)) for n in re.findall(r"-?\d+(?:\.\d+)?", line.split(":")[-1])]
            if line.startswith("screen "): screen = v
            elif line.startswith("window "): window = v[:4] if window is None or v[2] * v[3] > window[2] * window[3] else window
            elif "'resize'" in line: view = v[-2:]
            elif "the layer draws" in line: layer = [int(n) for n in re.search(r"draws (\d+)x(\d+)", line).groups()]
    return screen, window, view, layer


def covered(window, others):
    """a question or a window of another program over the film's: whose; "": none. others: left, top, width, height, level, program. The Dock, the menu bar and what draws them lie higher (20 and up)
    and over every window's edge; the programs that ask in the system's name do so at any level"""
    for x, y, w, h, level, who in others:
        across, down = min(x + w, window[0] + window[2]) - max(x, window[0]), min(y + h, window[1] + window[3]) - max(y, window[1])
        if min(w, h) >= 60 and min(across, down) >= 20 and (0 <= level < 20 or who in ("UserNotificationCenter", "CoreServicesUIAgent", "SecurityAgent")): return f"covered by a window of {who}, {w}x{h}"
    return ""


def late(folder, name):
    """why a shot says nothing of the film: its state did not come in its time, or something lies over it; "": it does"""
    with open(f"{folder}/{name}.sizes", errors="replace") as f: lines = [line.strip() for line in f]
    others = [(*map(int, v[1:6]), v[6]) for v in (line.split(" ", 6) for line in lines if line.startswith("other ")) if len(v) == 7]
    window = told(folder, name)[1]
    return next((line for line in lines if line.startswith("not reached")), "") or (covered(window, others) if window else "")


def fault(name, bad, waited, vlc):
    """whose it is. waited: the states that did not come: a picture taken there says nothing of any output, ours or VLC's; vlc: VLC's own shot of the same state"""
    if waited.get(name): return f"{name}: {waited[name]}: the picture is not judged"
    return f"{name}: {'; '.join(bad[name])}" + (": VLC's own output was not seen there" if vlc not in bad or waited.get(vlc) else ": VLC's own output is wrong there too, so VLC or this Mac" if bad[vlc] else ": VLC's own output is right there, so OURS")


def moved(folder, output, names):
    """did the run go through its states at all? Else six pictures of one window would all be right. By the windows on the screen, and for our outputs by the view's own word in the log too"""
    size = {s: told(folder, f"{output}-{s}")[:3] for s in STATES[:-1] if f"{output}-{s}" in names}
    if len(size) < len(STATES) - 1 or not all(all(v) for v in size.values()): return [f"{output}: a state is missing, or its window, or the view's word"]
    bad = []
    for what, of in (("window", lambda s: s[1][2:4]), ("view", lambda s: s[2])):
        if what == "view" and output == "vlc": continue
        is_ = {s: of(v) for s, v in size.items()}; screen = size["window"][0][:2]
        if is_["larger"][0] <= is_["window"][0]: bad.append(f"{output}-larger: not reached, the {what} is {is_['larger']} after {is_['window']}")
        if is_["paused"] == is_["back"]: bad.append(f"{output}-paused: not reached, the {what} is {is_['paused']} as before")
        bad += [f"{output}-{s}: not reached, the {what} is {is_[s]} on a screen of {screen}" for s in ("full", "paused-full") if is_[s] != screen]
        bad += [f"{output}-{s}: not reached, the {what} still has the whole screen" for s in ("back", "paused") if is_[s] == screen]
    return bad


def left_out(log):
    """what the output says when Auto leaves the enlarging out: its time for a picture, and the film's"""
    with open(log, errors="replace") as f: said = re.findall(r"left out, VLC enlarges: it takes ([\d.]+) ms for a picture of \d+x\d+, the film has ([\d.]+) ms", f.read())
    return tuple(float(v) for v in said[-1]) if said else None


def shows(view, layer, at):
    """the red mark of the view's picture and of the layer's: another colour, or it is the view that is seen"""
    inside = (10, 10, 30, 30); p, q = mean(view, at[0], inside), mean(layer, at[1], inside)
    return max(abs(i - j) for i, j in zip(p, q)) >= 2, p, q


def assisted(shot, plain, at):
    """the film with Colour vision assist for eyes that see green weakly, beside the one without it: what is wrong. Red gets bluer, green loses its blue, a grey stays"""
    bad = []
    for name, x, way in (("red", 10, 1), ("green", W - 30, -1)):
        p, q = (mean(s, a, (x, 10, x + 20, 30))[2] for s, a in zip((shot, plain), at))
        if way * (p - q) < 15: bad.append(f"the {name} mark's blue is {p:.1f}, {q:.1f} without the assist")
    m, most = apart(shot, plain, at[1])
    if m > 0.5: bad.append(f"its greys moved, {m:.2f} on average, {most} at most")
    return bad


def mean(shot, at, area, step=1):
    """a part of the film, given in the film's own points: its mean colour"""
    l, t, r, b = at; k = (r - l) / W; j = (b - t) / H; x0, y0, x1, y1 = area; c = [0, 0, 0]; n = 0
    for y in range(int(t + y0 * j), int(t + y1 * j), step):
        for x in range(int(l + x0 * k), int(l + x1 * k), step):
            p = shot.at(x, y); n += 1
            for i in range(3): c[i] += p[i]
    return [v / n for v in c]


def apart(a, b, at):
    """two shots of the film at one place, without the bar: the mean and the largest difference"""
    l, t, r, bottom = at; k = (r - l) / W; total = n = most = 0
    for y in range(int(t + STILL[1] * k), int(t + STILL[3] * k)):
        if BAR[0] - 3 <= (y - t) / k <= BAR[1] + 3: continue
        for x in range(int(l + STILL[0] * k), int(l + STILL[2] * k)):
            for p, q in zip(a.at(x, y), b.at(x, y)): d = abs(p - q); total += d; n += 1; most = max(most, d)
    return total / n, most


def edges(shot, at):
    l, t, r, _ = at; k = (r - l) / W; s = n = 0
    for y in range(int(t + CHECKS[1] * k), int(t + CHECKS[3] * k)):
        for x in range(int(l + CHECKS[0] * k) + 1, int(l + CHECKS[2] * k)): s += abs(shot.at(x, y)[1] - shot.at(x - 1, y)[1]); n += 1
    return s / n


def judge(folder):
    """vlc-*: VLC's own output, built beside ours; ours-*: PushMPC's; fsr-*: ours with Upscaling on by hand; hdr-*: with SDR to HDR on. off, set-off, eyes (Colour vision assist), hdr-asked: full screen from the start, as start-full"""
    shots, at, bad, waited = {}, {}, {}, {}
    names = sorted(os.path.basename(p)[:-4] for p in glob.glob(f"{folder}/*.bmp") if os.path.exists(p[:-4] + ".sizes"))
    for name in names:
        shot = shots[name] = Shot.load(f"{folder}/{name}.bmp"); screen, window, view, layer = told(folder, name); waited[name] = late(folder, name)
        if waited[name]: bad[name] = [waited[name]]; print(f"{name:18} {waited[name]}"); continue
        if not window: bad[name] = ["no window of VLC on the screen"]; continue
        scale = shot.w / screen[0] if screen else 1
        at[name], bad[name] = place(shot, [round(v * scale) for v in window], view)
        if name.startswith("hdr-") and name != "hdr-asked" and layer != view: bad[name].append(f"the layer draws {layer}, the output was told {view}")
        print(f"{name:18} window {window}, view {view}, layer {layer}, the film at {at[name]}: {'; '.join(bad[name]) or 'right'}")
    errors, notes = [], []
    want = [f"{o}-{s}" for o in ("vlc", "ours", "fsr", "hdr") for s in STATES] + ["off", "set-off", "eyes", "hdr-asked"]
    for name in want:
        output, _, state = name.partition("-"); vlc = f"vlc-{state if output in ('ours', 'fsr', 'hdr') and state in STATES else 'start-full'}"
        if name not in shots:
            (notes if output == "vlc" or os.path.exists(f"{folder}/{output}.not-run") else errors).append(f"{name}: NOT RUN, there is no such picture"); continue
        if not bad[name]: continue
        if output == "vlc" and not waited[name]: notes.append(f"{name}: {'; '.join(bad[name])} (VLC's own output)")
        else: errors.append(fault(name, bad, waited, vlc))
    for output in ("vlc", "ours", "fsr", "hdr"):
        if any(n.startswith(output + "-") for n in names if n not in ("hdr-asked",)): errors += moved(folder, output, names)
    full = lambda name: name in shots and not bad[name]
    def same(a, b, limit, what):
        if not (full(a) and full(b)): notes.append(f"NOT COMPARED: {a} with {b}, one does not stand at its place"); return
        m, most = apart(shots[a], shots[b], at[b]); print(f"{a} beside {b}: {m:.3f} on average, {most} at most")
        if m > limit: errors.append(f"{what} ({m:.2f} on average)")
    same("off", "vlc-start-full", 0.5, "our output with its upscaling off is not VLC's picture")
    same("set-off", "off", 0.5, "Upscaling: Off in PushMPC's settings is not VLC enlarging by itself")
    if full("eyes") and full("set-off"):
        wrong = assisted(shots["eyes"], shots["set-off"], (at["eyes"], at["set-off"])); print(f"eyes: {'; '.join(wrong) or 'the colours move apart, the greys stay'}"); errors += [f"Colour vision assist: {w}" for w in wrong]
    else: notes.append("NOT COMPARED: eyes with set-off, one does not stand at its place")
    log = f"{folder}/hdr-asked.log"; may = os.path.exists(log) and "no HDR" not in open(log, errors="replace").read()   # a screen that may show it: then the film is in HDR already
    if may: notes.append("NOT COMPARED: hdr-asked, this screen may show HDR")
    else: same("hdr-asked", "fsr-start-full", 0.5, "the film changed though the screen shows no HDR")
    for b in ("fsr-start-full", "ours-start-full"):
        if not (full("off") and full(b)): notes.append(f"NOT COMPARED: {b} with VLC's enlarging"); continue
        a = "off"; e, f = edges(shots[a], at[a]), edges(shots[b], at[b]); m, n = (mean(shots[i], at[i], CHECKS)[1] for i in (a, b))
        print(f"{b}: its edges {100 * (f / e - 1):+.1f} % beside VLC's enlarging, its mean {n:.2f} for {m:.2f}")
        slow = left_out(f"{folder}/ours-start.log") if b == "ours-start-full" else None
        if slow: print(f"{b}: enlarging left out, {slow[0]} ms a picture of the film's {slow[1]}")
        if f < e * 1.03 and not (slow and slow[0] > slow[1]): errors.append(f"{b}: FSR is not sharper than VLC's enlarging" + (", and no times in the log say that it is too slow" if b.startswith("ours") else ""))
        if abs(n - m) > 0.02 * m + 1: errors.append(f"{b}: FSR changed the mean level")
    for s in STATES:
        a, b = f"ours-{s}", f"hdr-{s}"
        if not (full(a) and full(b)): continue
        seen, p, q = shows(shots[a], shots[b], (at[a], at[b]))
        print(f"{s}: the red mark in the view {[round(v, 1) for v in p]}, on the HDR layer {[round(v, 1) for v in q]}")
        if not seen: errors.append(f"{b}: the film's red is the view's: the layer does not show")
    for n in notes: print(f"::warning::{n}")
    for e in errors: print(f"::error::{e}")
    print(f"mac_picture: {len(names)} shots, {sum(1 for n in names if not bad[n])} right, {len(errors)} errors")
    return 1 if errors else 0


def made(window, at, size=(1024, 768), other=lambda c: c):
    """a screen with a window and the film in it at a place, as nearest points; other: a colour of the film as it is shown"""
    rows = [[other(c) for c in row] for row in still()]; x, y, w, h = window; l, t, r, b = at; out = []
    for v in range(size[1]):
        line = bytearray()
        for u in range(size[0]):
            c = (90, 120, 160)
            if x <= u < x + w and y <= v < y + h: c = (0, 0, 0)
            if x + 8 <= u < x + 20 and y + 8 <= v < y + 20: c = (255, 90, 80)     # a window's own red button
            if l <= u < r and t <= v < b: c = rows[(v - t) * H // (b - t)][(u - l) * W // (r - l)]
            line += bytes((c[2], c[1], c[0], 255))
        out.append(bytes(line))
    return Shot(size[0], size[1], out)


def self_test():
    screen, window = [0, 0, 1024, 768], [100, 80, 640, 420]                       # a title of 28 and controls of 32: the view is 640x360
    cases = [("full screen", screen, [1024, 768], (0, 96, 1024, 672), True), ("a window", window, [640, 360], (100, 108, 740, 468), True),
             ("a wide window, bars at the sides", [100, 80, 720, 420], [720, 360], (140, 108, 780, 468), True),
             ("small in a corner, told the film's size", screen, [320, 180], (0, 588, 320, 768), False), ("small in a corner", screen, [1024, 768], (0, 588, 320, 768), False),
             ("stretched", screen, [1024, 768], (0, 0, 1024, 768), False), ("small in the middle", screen, [1024, 768], (352, 294, 672, 474), False),
             ("too low", screen, [1024, 768], (0, 192, 1024, 768), False), ("cut off at the right", screen, [1024, 768], (200, 96, 1224, 672), False),
             ("in a window, small in its corner", window, [640, 360], (100, 288, 420, 468), False)]
    wrong = 0
    for name, win, view, at, right in cases:
        shot = made(win, at); got = place(shot, win, view)[1]; ok = (not got) == right; wrong += not ok
        print(f"{'ok' if ok else 'FAIL'}: {name}: {'; '.join(got) or 'right'}")
    a, b = made(screen, (0, 96, 1024, 672)), made(screen, (0, 96, 1024, 672)); m = apart(a, b, (0, 96, 1024, 672))[0]
    b.rows = [bytes(min(255, v + 2) for v in r) for r in b.rows]; n = apart(a, b, (0, 96, 1024, 672))[0]; ok = m == 0 and n > 0.5; wrong += not ok
    print(f"{'ok' if ok else 'FAIL'}: the same picture {m:.2f} apart, two codes brighter {n:.2f}")
    full = (0, 96, 1024, 672); view, copy, lit = (made(screen, full) for _ in range(3)); lit.rows = [bytes(min(255, v + 12) for v in r) for r in lit.rows]
    ok = not shows(view, copy, (full, full))[0] and shows(view, lit, (full, full))[0]; wrong += not ok
    print(f"{'ok' if ok else 'FAIL'}: a copy of the view is not the layer, a picture of other colours is")
    green_weak = {MARKS["red"]: (200, 59, 82), MARKS["green"]: (40, 174, 0), MARKS["blue"]: (50, 62, 214), MARKS["yellow"]: (200, 198, 0)}   # by logic/picture/colour_vision.h, strength 25
    eyes = [("the assist as it should be", lambda c: green_weak.get(c, c), True), ("no assist at all", lambda c: c, False), ("an assist that tints the greys", lambda c: green_weak.get(c, (c[0], c[1], min(255, c[2] + 4))), False)]
    for what, other, right in eyes:
        shot = made(screen, full, other=other); said = place(shot, screen, [1024, 768])[1] + assisted(shot, view, (full, full)); ok = (not said) == right; wrong += not ok
        print(f"{'ok' if ok else 'FAIL'}: {what}: {'; '.join(said) or 'right'}")
    whose = [("a state that did not come is nobody's fault", {"fsr-back": ["small"], "vlc-back": []}, {"fsr-back": "not reached in 40 s"}, "not judged"),
             ("a wrong place at rest is ours", {"fsr-back": ["small"], "vlc-back": []}, {}, "OURS"), ("as wrong as VLC's own", {"fsr-back": ["small"], "vlc-back": ["small"]}, {}, "VLC or this Mac"),
             ("VLC's own state did not come: it excuses nothing", {"fsr-back": ["small"], "vlc-back": ["late"]}, {"vlc-back": "not reached in 40 s"}, "not seen there")]
    for what, bad, waited, want in whose:
        said = fault("fsr-back", bad, waited, "vlc-back"); ok = said.endswith(want); wrong += not ok; print(f"{'ok' if ok else 'FAIL'}: {what}: {said}")
    # the windows in front of VLC's, as the test writes them; the first as GitHub's macOS 26 showed it
    over = [("a question of the system over the film", "other 382 119 260 250 8 UserNotificationCenter", True), ("the same at the level of the menus", "other 382 119 260 250 101 UserNotificationCenter", True),
            ("another program's window", "other 300 100 500 400 0 Installer", True), ("the Dock and the menu bar", "other 0 0 1024 768 20 Dock\nother 0 0 1024 30 24 Window Server", False),
            ("a question beside the film", "other 700 500 260 250 8 UserNotificationCenter", False), ("nothing", "", False)]
    with tempfile.TemporaryDirectory() as d:
        for what, lines, want in over:
            with open(f"{d}/x.sizes", "w") as f: f.write(f"screen 1024 768\nwindow 53 56 604 244 0\n{lines}\n")
            said = late(d, "x"); ok = bool(said) == want; wrong += not ok; print(f"{'ok' if ok else 'FAIL'}: {what}: {said or 'judged'}")
    rows = len(cases) + 2 + len(eyes) + len(whose) + len(over); print(f"mac_picture self: {rows - wrong} of {rows} rows pass")
    return 1 if wrong else 0


if __name__ == "__main__":
    what = sys.argv[1:]
    if what[:1] == ["film"] and len(what) == 2: film(what[1])
    elif what[:1] == ["judge"] and len(what) == 2: sys.exit(judge(what[1]))
    elif what == ["self"]: sys.exit(self_test())
    else: sys.exit(__doc__)
