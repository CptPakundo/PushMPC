"""vlc-real.py <vlcplugin folder> <bridge folder>: PushMPC in a real VLC 3 on Windows, hidden. What no stand can show: VLC's own C library, its playlist, its decoder on the
graphics card and its quitting, with the filter, the bridge, the core and the video output in one process.
A VLC that lies unpacked in PM_TEST_VLC is read, never written: its own folder of plug-ins is joined by one in this suite's scratch. The films are made here by ffmpeg. The
window is never shown and the sound goes nowhere (tests/support/vlc_real_host.cpp). Each run is one process this script started and, past its time, ends by its own handle.
PM_TEST_CARD_CORE, PMML_RUNTIME: PushMPC's core and its anime models, for the film with the anime upscaler."""
import json, os, re, shutil, subprocess, sys, threading, time
from pathlib import Path

NAME = 'vlc_real_test'
PLUGIN, BRIDGE = (Path(p).resolve() for p in sys.argv[1:3])
sys.stdout.reconfigure(line_buffering=True)   # a run that is cut says how far it came
SCRATCH = Path(os.environ['PM_TEST_SCRATCH']).resolve()
HIDDEN = {'creationflags': subprocess.CREATE_NO_WINDOW} if os.name == 'nt' else {}
LIMIT_S, WAIT = 180, 40000   # one run's clock in seconds; the longest wait for one thing in ms, on a full PC
ENDS_MS = 11500   # the longest of 55 quits with PushMPC's parts on 2026-12-25, RTX 5090, the PC mostly at 100 % load (0.4 to 5 s for most); a stock VLC beside them: 0.05 to 0.25 s. Windows clears up behind the graphics driver
GIF_MS = 10000   # so long VLC shows a GIF, a still picture to it
OFF, PAUSED = 10, 3   # of 255: what two conversions and VLC's own gamma (2.2 for BT.709's curve) may be off; VLC's word for a pause
checks = fails = 0
gone = {}   # by run: from VLC's release of everything to the end of its process, ms


def check(ok, text):
    global checks, fails
    checks += 1
    if not ok: fails += 1; print(f'FAIL {text}')


def ends():   # a person who quits VLC has it gone: as soon as a stock one beside it, and what is known of ours (ENDS_MS)
    print('  the process is gone behind VLC\'s release: ' + ', '.join(f'{run} {ms} ms' for run, ms in gone.items()))
    for run, ms in gone.items(): check(run == 'stock VLC' or ms is not None and ms <= (gone.get('stock VLC') or 0) + ENDS_MS, f'{run}: the process stays {ms} ms, a stock VLC {gone.get("stock VLC")} ms, and {ENDS_MS} ms more are known of ours')


def end():
    if gone: ends(); gone.clear()
    print(f'{NAME}: {checks - fails} checks passed' if not fails else f'{NAME}: {fails} of {checks} checks FAILED', flush=True)
    sys.exit(1 if fails else 0)


FIELD = {'first.mkv': (200, 60, 40), 'second.mkv': (40, 160, 70), 'palette.gif': (60, 70, 200)}   # one place of each film has a colour of its own: red, green, blue


def films(ffmpeg):   # two of one size and other colours, sound and subtitles twice in the first, one with a palette, and two of that size with other rates
    text = SCRATCH / 'text.srt'; text.write_text('1\n00:00:00,100 --> 00:00:30,000\nPushMPC\n', encoding='utf-8')
    field = lambda film, x, y, w, h: 'format=gbrp,drawbox=x={}:y={}:w={}:h={}:color=0x{:02X}{:02X}{:02X}:t=fill'.format(x, y, w, h, *FIELD[film])
    picture = ['-f', 'lavfi', '-i', 'testsrc2=s=1920x1080:r=24000/1001:d=36']; tone = lambda hz: ['-f', 'lavfi', '-i', f'sine={hz}:d=36']
    video = lambda matrix, vf: ['-vf', f'{vf},scale=out_color_matrix={matrix}:out_range=tv,format=yuv420p', '-c:v', 'libx264', '-preset', 'ultrafast', '-g', '48', '-color_range', 'tv', '-colorspace', matrix, '-color_primaries', matrix, '-color_trc', matrix]
    first = [*picture, *tone(440), *tone(880), '-i', str(text), '-i', str(text), *(a for i in range(5) for a in ('-map', str(i))), *video('bt709', field('first.mkv', 0, 0, 480, 270)), '-c:a', 'aac', '-c:s', 'srt']
    second = [*picture, *tone(660), *video('smpte170m', 'negate,' + field('second.mkv', 0, 0, 480, 270)), '-c:a', 'aac']
    third = ['-f', 'lavfi', '-i', 'testsrc2=s=320x240:r=10:d=20', '-vf', field('palette.gif', 80, 60, 160, 120) + ',format=pal8']
    rated = lambda fps, matrix: ['-f', 'lavfi', '-i', f'testsrc2=s=1920x1080:r={fps}:d=30', *video(matrix, 'null')]
    for file, args in (('first.mkv', first), ('second.mkv', second), ('palette.gif', third), ('fast.mkv', rated(60, 'bt709')), ('slow.mkv', rated(10, 'smpte170m'))):
        subprocess.run([ffmpeg, '-v', 'error', '-y', *args, str(SCRATCH / file)], check=True, stdin=subprocess.DEVNULL, **HIDDEN)


def play(run, vlc, options, steps, core=None):
    """(what VLC said by name, its log); each run is held to its end: it quits, nothing broke"""
    log = SCRATCH / f'{run}.log'; env = dict(os.environ, PATH=f'{vlc};{os.environ["PATH"]}', VLC_PLUGIN_PATH=str(SCRATCH / 'plugins'))
    if core:
        import winreg
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, os.environ['PUSHMPC_REG_ROOT'] + '\\Filter') as k: winreg.SetValueEx(k, 'CoreFolder', 0, winreg.REG_SZ, str(core))
    steps = [s.replace('play:', f'play:{SCRATCH.as_uri()}/') for s in steps]
    lines, released = [], None
    p = subprocess.Popen([str(SCRATCH / 'host' / 'vlc_real_host.exe'), str(log), '|'.join(options), *steps], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env, **HIDDEN)
    late = threading.Timer(LIMIT_S, p.kill); late.start()
    for raw in p.stdout:
        lines.append(raw.decode('utf-8', 'replace').rstrip())
        if '"say": "quit"' in lines[-1]: released = time.monotonic()
    p.stdout.close(); code = p.wait(); ended = time.monotonic(); cut = not late.is_alive(); late.cancel()
    if cut: code = f'{code}, not ended by itself within {LIMIT_S} s'
    gone[run] = round((ended - released) * 1000) if released else None
    said = {d['say']: d for d in (json.loads(l) for l in lines if l.startswith('{'))}; text = log.read_text(encoding='utf-8', errors='replace') if log.exists() else ''
    for l in lines:
        if not l.startswith('{'): print(f'  {run}: {l}')
    if any('NOT EXERCISED' in l for l in lines): end()
    if code or 'quit' not in said: print('\n'.join(f'    {l}' for l in text.splitlines()[-25:]))
    check(code == 0 and 'quit' in said, f'{run}: VLC ends as it should: exit {code}, said {", ".join(said)}')
    wrong = [l for l in text.splitlines() if re.match(r'\[ *\d+\] 4 .*PushMPC', l)]; check(not wrong, f'{run}: PushMPC says something is wrong: {wrong[:3]}')
    for step in steps:   # a step that said nothing says so in its check
        name = {'say': 1, 'watch': 2, 'look': 2}.get(step.split(':')[0])
        if name: said.setdefault(step.split(':')[name], {})
    return said, text


def coloured(run, said, name, film):   # the window holds the film's own colours at the field, not black and not the last film's
    d = said[name]; rgb = d.get('rgb', [-1, -1, -1]); off = max(abs(a - b) for a, b in zip(rgb, FIELD[film]))
    check(d.get('film') == film and off <= OFF, f'{run}: {name}: {film} shows its own colours: {rgb}, want {FIELD[film]}, in a window of {d.get("window")}')
    return off


def common(run, said, log):   # what holds with PushMPC's parts on and off
    at = lambda name, key: said[name].get(key, -1)
    shown = lambda name, film, least: check(at(name, 'film') == film and at(name, 'shown') >= least and (at(name, 'heard') > 0 or film.endswith('.gif')), f'{run}: {name}: {film} plays, {least} pictures shown: {said[name]}')
    shown('start', 'first.mkv', 10); shown('sought', 'first.mkv', 20); shown('next', 'second.mkv', 10); shown('palette', 'palette.gif', 1)
    looks = [('start picture', 'first.mkv'), ('sought picture', 'first.mkv'), ('next picture', 'second.mkv'), ('palette picture', 'palette.gif'), ('paused picture', 'first.mkv'), ('small picture', 'first.mkv'), ('large picture', 'first.mkv'), ('again picture', 'first.mkv')]
    gif = ''.join(p for p in log.split('processing request item: ')[1:] if p.startswith('palette.gif'))   # its own opening, up to the next film's
    waited = max(map(int, re.findall(r'Decoder wait done in (\d+) ms', gif)), default=0)
    if waited >= GIF_MS and 'rgb' not in said['palette picture']:
        print(f'NOT EXERCISED: {run}: the colours of palette.gif: this PC took {waited} ms to open what shows it, and VLC shows a GIF for {GIF_MS} ms'); looks.remove(('palette picture', 'palette.gif'))
    check(at('sought', 'time') >= 20000, f'{run}: the seek to 20 s: {said["sought"]}')
    off = [coloured(run, said, *x) for x in looks]
    print(f'  {run}: the fields\' colours in the window: {max(off)} of 255 off at most')
    small, large = said['small picture'].get('window', [0]), said['large picture'].get('window', [0]); check(0 < small[0] <= 1000 < large[0], f'{run}: a small window and the large one again: {small}, {large}')
    check(at('paused', 'state') == PAUSED and at('paused', 'on') == 0 and at('goes on', 'on') > 0, f'{run}: a pause stands, and the film goes on behind it: {said["paused"]} {said["goes on"]}')
    check(at('stopped', 'film') == '' and at('third', 'film') == 'first.mkv', f'{run}: a stop ends the film, and it can be played again: {said["stopped"]}')


def rates(run, log):   # VLC opens the filter anew for the next film of the same size, with the format of the first: each has its own colours and rate, and pictures made at it
    opened = [(m, round(float(r))) for m, r in re.findall(r'PushMPC \S+: .*? BT\.(\d+) ([\d.]+) fps, display', log)]; closed = [(int(n) - int(r), int(m)) for n, m, r in re.findall(r'PushMPC: close, in=(\d+) out=\d+ generated=(\d+) .*? restarts=(\d+)', log)]   # a picture that stands long comes through the filter again: no pair
    print(f'  {run}: the filter opened for matrix and rate {opened}; at each end pairs and pictures made: {closed}')
    check(set(opened[:-1]) == {('709', 60)} and opened[-1] == ('601', 10), f'{run}: the filter opens for each film as it is: {opened}')
    check(closed[-1][1] >= 20 and closed[-1][1] * 2 > closed[-1][0], f'{run}: the second film has made pictures: {closed}')


def restart(run, said):   # the graphics device is lost: the picture comes back on a new one, and nothing the user chose changes
    a, b, w = said['chosen'], said['again'], said['back']; keep = ('film', 'state', 'rate', 'sound', 'subtitles', 'sound_delay', 'subtitles_delay')
    print(f'  {run}: a lost device: pictures {a.get("shown")}, then {b.get("shown")}; the clock stood {w.get("stood")} ms, stepped {w.get("on")} ms on, {w.get("back")} ms back; devices {a.get("devices")}, then {b.get("devices")}')
    check(all(a.get(k) == b.get(k) for k in keep) and a.get('rate') == 1.25 and a.get('sound') != said['third'].get('sound'), f'{run}: the user\'s choices stay: {[(k, a.get(k), b.get(k)) for k in keep]}')
    check(b.get('devices') == a.get('devices', 0) + 1 and b.get('shown', 0) > a.get('shown', 0) + 20, f'{run}: a new device and new pictures: {a} {b}')
    check(w.get('back', 9999) < 1000 and w.get('on', 9999) < 3000, f'{run}: the film goes on where it was: {w}')


def built_against():   # VLC's package for Windows holds the SDK in the program's own folder: the one the plug-in's build record names
    m = re.search(r'^VLC_PLUGIN_INCLUDE:\w+=(.+)/sdk/include/vlc/plugins/?$', (PLUGIN / 'CMakeCache.txt').read_text(encoding='utf-8', errors='replace'), re.M) if (PLUGIN / 'CMakeCache.txt').is_file() else None
    return m[1] if m else 'none'


def main():
    vlc = Path(os.environ.get('PM_TEST_VLC') or built_against()); ffmpeg = shutil.which('ffmpeg')
    if not (vlc / 'libvlc.dll').is_file(): print(f'NOT EXERCISED: no VLC 3 for Windows in {vlc} (PM_TEST_VLC names another)'); end()
    if not ffmpeg: print('NOT EXERCISED: no ffmpeg here makes the films'); end()
    plugins, host = SCRATCH / 'plugins', SCRATCH / 'host'
    for d in (plugins, host): d.mkdir()
    shutil.copy(PLUGIN / 'vlc_real_host.exe', host)
    for file in (PLUGIN / 'libpushmpc_plugin.dll', PLUGIN / 'libpushmpc_d3d11_plugin.dll', BRIDGE / 'pm_pushcore.dll'): shutil.copy(file, plugins)   # one folder, as Setup does it
    films(ffmpeg)
    shows = lambda film, n: f'until:{film}:{n}:{WAIT}'
    look = lambda name, x=125, y=125: f'look:{WAIT}:{name} picture:{x}:{y}'   # the field lies there
    more = ['play:second.mkv', shows('second.mkv', 30), 'say:next', look('next'), 'play:palette.gif', shows('palette.gif', 1), 'say:palette', look('palette', 500, 500),   # VLC shows a GIF as a still picture, for ten seconds
            'play:first.mkv', shows('first.mkv', 30), 'pause', 'wait:500', look('paused'), 'watch:1500:paused', 'resume', 'watch:1500:goes on', 'size:960:540', 'wait:1500', look('small'), 'size:3840:2160', 'wait:1500', look('large'),
            'stop', 'wait:1500', 'say:stopped']
    base = ['play:first.mkv', shows('first.mkv', 40), 'say:start', look('start'), 'seek:20000', shows('first.mkv', 80), 'say:sought', look('sought'), *more]
    lost = ['play:first.mkv', shows('first.mkv', 40), 'say:third', 'choose', 'wait:1500', 'say:chosen', 'lose', f'till:{WAIT}:starts anew on a new graphics device', 'watch:2500:back', shows('first.mkv', 250), 'say:again', look('again')]
    play('stock VLC', vlc, ['--vout=direct3d11', '--avcodec-hw=d3d11va'], ['play:first.mkv', shows('first.mkv', 40), 'wait:3000', 'say:start'])   # what the ends of the others are held against
    # PushMPC's output alone, and with the filter on its own engine: no core is named
    said, log = play('the output alone', vlc, ['--vout=pushmpc_d3d11', '--avcodec-hw=d3d11va'], base + lost); common('the output alone', said, log); restart('the output alone', said)
    said, log = play('the filter', vlc, ['--vout=pushmpc_d3d11', '--avcodec-hw=d3d11va', '--video-filter=pushmpc', '--pushmpc-smoother=2'], base + lost)
    common('the filter', said, log); restart('the filter', said); check('PushMPC' in log and 'using video filter module "pushmpc"' in log, 'the filter: VLC takes PushMPC\'s filter')
    said, log = play('another rate', vlc, ['--vout=pushmpc_d3d11', '--avcodec-hw=d3d11va', '--video-filter=pushmpc', '--pushmpc-smoother=2'], ['play:fast.mkv', shows('fast.mkv', 60), 'play:slow.mkv', shows('slow.mkv', 60), 'say:end'])
    rates('another rate', log)
    # everything at once: made pictures and the anime upscaler, one graph of the core's
    core = Path(os.environ.get('PM_TEST_CARD_CORE') or 'none')
    if not core.is_dir(): print('NOT EXERCISED: no core here for the anime upscaler beside made pictures (PM_TEST_CARD_CORE)'); end()
    if not list(Path(os.environ.get('PMML_RUNTIME') or 'none').glob('graphs/anime-sr/*.onnx')): print('NOT EXERCISED: no anime models here (PMML_RUNTIME)'); end()
    upscales = f'till:{WAIT}:; upscaler artcnn'   # the core's own words for its graph (the output names the model earlier): the graph with the upscaler has taken over; the scaler's word follows it after 24 pictures
    steps = ['play:first.mkv', upscales, 'wait:3000', shows('first.mkv', 40), 'say:start', look('start'), *(s for i in range(12) for s in (f'seek:{4000 + 1000 * i}', 'wait:150')), 'seek:20000', 'wait:3000', shows('first.mkv', 80), 'say:sought', look('sought'), *more, *lost, 'wait:9000', 'say:end']
    said, log = play('with the core', vlc, ['--vout=pushmpc_d3d11', '--avcodec-hw=d3d11va', '--video-filter=pushmpc', '--pushmpc-smoother=2', '--pushmpc-d3d11-upscale=anime'], steps, core)
    common('with the core', said, log); restart('with the core', said)
    runs = re.findall(r'pushcore runs from here, up to x(\d+): (.*)', log); left = re.findall(r'lag mode: (\d+) pictures, (\d+) not delivered \(.*?; (\d+) times', log)
    picked = any('; upscaler artcnn' in w for _, w in runs); check(picked, f'the core and its anime models are here, and none runs beside made pictures: {runs[-1:] or "the core did not start"}')
    if not picked: end()
    for all_, missing, still in left: print(f'  with the core: {all_} pictures, {missing} not delivered in time, for {still} of them the enlarged one before stayed on')
    check(int(runs[-1][0]) >= 2 and all(said[n].get('scaler') == 0 for n in ('start', 'sought', 'end')), f'the anime upscaler beside made pictures: {runs[-1][0]} pictures a frame; what else enlarged: {[said[n].get("scaler") for n in ("start", "sought", "end")]}')
    end()


if __name__ == '__main__': main()
