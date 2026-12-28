# Kodi's side of the status text (routes/kodi/inputstream.pushmpc/service.py) against a stand-in for Kodi's own modules, in a temp folder of this run's own.
#   py -3 -I -B tests/unit/kodi_status_test.py      exit 0 = every row passed
import os, sys, tempfile, threading, time, types

root = tempfile.mkdtemp(prefix='kodi-status-', dir=os.environ.get('PM_TEST_SCRATCH'))
if os.name == 'nt': os.environ['TMP'] = root
else: os.environ['TMPDIR'] = os.path.join(root, 'nobody looks here')   # Kodi names the folder there
said, logs, screen, skin = [], [], [3840, 2160], [1920, 1080]


class Image:
    def __init__(self, x, y, w, h, path): self.name = os.path.basename(path); self.at = (x, y, w, h)
    def setImage(self, path, cache=True): said.append('set ' + os.path.basename(path) + (' cached' if cache else ''))


class Window:
    def __init__(self, n): self.n = n
    def getWidth(self): return skin[0]
    def getHeight(self): return skin[1]
    def addControl(self, c): said.append('add %d %s %d %d %d %d' % ((self.n, c.name) + c.at))
    def removeControl(self, c): said.append('remove ' + c.name)


class Player:
    plays = False
    def isPlayingVideo(self): return self.plays


class Monitor:
    def waitForAbort(self, *a): said.append('wait %d' % len(a)); return True


sys.modules['xbmc'] = types.SimpleNamespace(Player=Player, Monitor=Monitor, log=lambda t, n: logs.append(t), LOGINFO=1, LOGWARNING=2)
sys.modules['xbmcvfs'] = types.SimpleNamespace(translatePath=lambda p: {'special://temp/': os.path.join(root, '')}[p])
sys.modules['xbmcgui'] = types.SimpleNamespace(Window=Window, ControlImage=Image, getScreenWidth=lambda: screen[0], getScreenHeight=lambda: screen[1])
src = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'routes', 'kodi', 'inputstream.pushmpc', 'service.py')
s = types.ModuleType('service'); code = compile(open(src, encoding='utf-8').read(), src, 'exec'); exec(code, s.__dict__)
s.LOOK = 0.02
base = os.path.join(root, 'pushmpc-status-%d' % os.getpid())
rows = [0, 0]


def row(ok, name, got):
    rows[0] += 1; rows[1] += bool(ok)
    if not ok: print('FAIL kodi_status_test: %s: %s' % (name, got))


def put(*parts):
    with open(base + '.new', 'w') as f: f.write(''.join('%d %d %d %d %d %s-%d.dds\n' % (p + (os.path.basename(base), p[0])) for p in parts) + 'end\n')
    for i in range(200):
        try: os.replace(base + '.new', base + '.txt'); return
        except PermissionError: time.sleep(0.005)   # the service reads it


def until(ok):   # a bound for a busy machine, not a judgement
    t = time.time()
    while not ok() and time.time() - t < 20: time.sleep(0.01)
    return ok()


refused = []   # the ends of files whose next opening is refused once, as Windows does while a file is replaced
def refusing(path, *a, **k):
    for end in refused:
        if str(path).endswith(end): refused.remove(end); raise PermissionError(13, 'being replaced', path)
    return open(path, *a, **k)
s.open = refusing


def ask(): return open(base + '.ask').read() if os.path.exists(base + '.ask') else 'none'


name = lambda n: '%s-%d.dds' % (os.path.basename(base), n)
put((1, 0, 0, 16, 16)); exec(code, {'__name__': '__main__'}); Player.plays = True
row(not os.path.exists(base + '.txt'), 'a list from before the first film is an earlier process\'s: away', os.listdir(root))
row(said == ['wait 0'] and threading.active_count() == 1, 'while nothing plays it waits inside Kodi, without a time and without a thread', said)
said.clear(); film = s.Film(); film.onAVStarted()
row(until(lambda: ask() == '3840 2160 srgb dds 2 end\n'), 'the question: the screen, and the step on which the skin is whole', ask())
put((5, 40, 30, 600, 90), (6, 40, 120, 600, 200)); until(lambda: len(said) == 2)
row(said == ['add 12005 %s 20 15 300 45' % name(5), 'add 12005 %s 20 60 300 100' % name(6)], 'both parts in the video window, in the skin\'s units', said)
row(len(logs) == 1 and name(5) in logs[0] and root in logs[0], 'the log says once that the text is on the film, and from where', logs)
said.clear(); time.sleep(0.2); row(not said, 'the same list: nothing', said)
refused.append('.txt'); until(lambda: not refused); time.sleep(0.2); row(not said, 'a list that cannot be opened for a moment: what is shown stays', said)
put((5, 40, 30, 600, 90), (7, 40, 120, 600, 200)); until(lambda: said); row(said == ['set ' + name(7)], 'a new picture in the same place: that one, past Kodi\'s picture cache', said)
said.clear(); put((8, 40, 30, 640, 90), (7, 40, 120, 600, 200)); until(lambda: len(said) == 2)
row(said == ['add 12005 %s 20 15 320 45' % name(8), 'remove ' + name(5)], 'another size: the new one stands before the old one goes', said)
said.clear(); put(); until(lambda: len(said) == 2); row(len(said) == 2 and all(x.startswith('remove') for x in said), 'Brief is over: gone', said)
said.clear(); put((9, 40, 30, 600, 90)); until(lambda: said); os.remove(base + '.txt'); until(lambda: len(said) == 2)
row(len(said) == 2 and said[1].startswith('remove'), 'Off: gone', said)
refused.append('.ask'); screen[:] = [2560, 1440]; row(until(lambda: ask() == '2560 1440 srgb dds 4 end\n'), 'another screen is asked for, also when the first try is refused', ask())
put((10, 40, 28, 600, 88)); said.clear(); until(lambda: said); film.onPlayBackStopped()
row(said[-1].startswith('remove') and ask() == 'none' and threading.active_count() == 1, 'the end: no picture, no question, no thread', said)
row(len(logs) == 2 and 'being replaced' in logs[1], 'the log: the one line and the refused question', logs)
for f in os.listdir(root): os.remove(os.path.join(root, f))
os.rmdir(root)
print('kodi_status_test: %d of %d rows pass' % (rows[1], rows[0]))
sys.exit(rows[0] != rows[1])
