# Kodi's side of the status text, of the measuring between films and of the links Kodi's own player takes over (routes/kodi/inputstream.pushmpc/service.py) against a stand-in for Kodi's own modules, in a temp folder of this run's own.
#   py -3 -I -B tests/unit/kodi_status_test.py      exit 0 = every row passed
import os, sys, tempfile, threading, time, types

root = tempfile.mkdtemp(prefix='kodi-status-', dir=os.environ.get('PM_TEST_SCRATCH'))
if os.name == 'nt': os.environ['TMP'] = root
else: os.environ['TMPDIR'] = os.path.join(root, 'nobody looks here')   # Kodi names the folder there
films, at, played, done = [], [-1], [], []
debug, said, logs, screen, skin = [], [], [], [3840, 2160], [1920, 1080]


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
    def isPlaying(self): return self.plays
    url = ''
    def getPlayingFile(self): return self.url
    def getPlayingItem(self): return Item(films[at[0]].path if films and 0 <= at[0] < len(films) else self.url)
    def play(self, what, item=None, startpos=None): played.append((what if item else 'the list', startpos, dict((item or films[at[0]]).marks)))


class Item:   # one of Kodi's list: what is done to it stays in the list
    def __init__(self, path): self.path, self.marks = path, {}
    def getPath(self): return self.path
    def setProperty(self, k, v): self.marks[k] = v


class PlayList:
    def __init__(self, n): assert n == 1
    def size(self): return len(films)
    def getposition(self): return at[0]
    def __getitem__(self, i): return films[i]


class Monitor:
    def waitForAbort(self, *a): said.append('wait %d' % len(a)); return True


kodi = {'full': False, 'busy': False, 'idle': 1000, 'saver': False, 'scans': False, 'enabled': 'true', 'System.BatteryLevel': '0%'}   # what Kodi says: a TV box nobody is at
sys.modules['xbmc'] = types.SimpleNamespace(Player=Player, Monitor=Monitor, log=lambda t, n: logs.append(t) if n else debug.append(t), LOGDEBUG=0, LOGINFO=1, LOGWARNING=2,
                                            getGlobalIdleTime=lambda: kodi['idle'], getInfoLabel=lambda x: kodi.get(x, ''), getCondVisibility=lambda x: {'System.ScreenSaverActive': kodi['saver'], 'Library.IsScanning': kodi['scans'], 'Window.IsVisible(fullscreenvideo)': kodi['full'], 'System.HasActiveModalDialog': kodi['busy']}[x],
                                            PlayList=PlayList, PLAYLIST_VIDEO=1, executebuiltin=done.append)
sys.modules['xbmcaddon'] = types.SimpleNamespace(Addon=lambda: types.SimpleNamespace(getSetting=lambda x: kodi[x]))
sys.modules['xbmcvfs'] = types.SimpleNamespace(translatePath=lambda p: {'special://temp/': os.path.join(root, '')}[p])
sys.modules['xbmcgui'] = types.SimpleNamespace(Window=Window, ControlImage=Image, getScreenWidth=lambda: screen[0], getScreenHeight=lambda: screen[1])
src = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'routes', 'kodi', 'inputstream.pushmpc', 'service.py')
s = types.ModuleType('service'); code = compile(open(src, encoding='utf-8').read(), src, 'exec'); exec(code, s.__dict__)
s.LOOK, s.QUIET = 0.02, s.IDLE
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
row(said[-1].startswith('remove') and ask() == 'none' and until(lambda: threading.active_count() == 1), 'the end: no picture, no question, no thread', said)
row(len(logs) == 2 and 'being replaced' in logs[1], 'the log: the one line and the refused question', logs)

# between films: a stand-in for the library. Its work goes on for `works` looks, or until it is told to end; `leaves`: the looks its thread then still takes to be out of it
note = os.path.join(root, 'pushmpc-measure-%d.txt' % os.getpid())
calls, lib = [], types.SimpleNamespace(works=3, began=1, ends=1, leaves=0, fails=None)


class Library:
    def __init__(self, path):
        if lib.fails: raise lib.fails
        calls.append('load ' + path); self.left, self.told = -1, False
    def start(self, text, battery, works):
        calls.append('start %d' % battery + (' beside its work' if works else '')); self.left = lib.works if lib.began == 1 else -1
        return lib.began
    def done(self):   # as the library: -1 while its thread is in it
        if self.left < 0: return lib.ends if lib.began == 1 and not self.told else 0
        self.left -= 1
        return -1
    def stop(self):
        if not self.told: calls.append('stop'); self.told, self.left = True, lib.leaves
    def said(self): return 'as it says'
    def close(self): calls.append('close' if self.left < 0 else 'close under its thread')


s.Library, s.QUIET, s.IDLE, s.NEAR, s.WATCH, LIMIT = Library, 0.5, 0.25, 0.05, 0.005, 20
late = [0]   # 1: three films have asked in vain
spent = [0.0, 0.0]   # Kodi's own work: the processor seconds so far, and how much of the whole processor it takes
clock = [time.monotonic()]
def process_time():
    now = time.monotonic(); spent[0] += (now - clock[0]) * spent[1] * os.cpu_count(); clock[0] = now
    return spent[0]
s.time = types.SimpleNamespace(monotonic=time.monotonic, sleep=time.sleep, process_time=process_time)
alone = lambda: not [t for t in threading.enumerate() if t is not threading.main_thread() and t.name != 'again']   # which looks for a link while a film starts
measured = lambda: [x for x in logs if 'was measured between two films' in x]
waits = lambda: [x for x in logs if x.startswith('PushMPC: the measuring waits: ')]
WHOLE = ['load /where/kodi has/it.so', 'start 0', 'close']
def ends(lacks=True):   # a film that ends
    calls.clear(); logs.clear(); debug.clear(); lib.__dict__.update(works=3, began=1, ends=1, leaves=0, fails=None); Player.plays = True; film.onPlayBackStarted(); film.onAVStarted()
    if lacks: open(note, 'w', encoding='utf-8').write('/where/kodi has/it.so\n%d %d\n1920 1080 8 0 1\nend\n' % (LIMIT, late[0]))
    Player.plays = False; film.onPlayBackStopped()
    return time.monotonic()
def quiet(): return until(lambda: 'close' in calls and alone())


os.remove(base + '.txt')   # no status text from here on
open(note, 'w').close(); film = s.Film(); time.sleep(0.7); row(not calls and alone(), 'before a first film: nothing', calls); os.remove(note)
began = ends(); until(lambda: calls); waited = time.monotonic() - began
row(quiet() and calls == WHOLE and waited >= s.QUIET and logs == ['PushMPC: this device was measured between two films: as it says'] and not os.path.exists(note), 'two quiet minutes behind a film: once, a line in the log, the note gone', (calls, waited, logs))
ends(lacks=False); until(alone); row(not calls and not logs, 'a film that lacked nothing: the library is not even loaded', (calls, logs))
yet = []   # how often the log says that nothing was measured yet: once in all
for what, there, away in (('a key or a remote', lambda: kodi.update(idle=0), lambda: kodi.update(idle=1000)),
                          ('a web interface', lambda: film.between.onNotification('xbmc', 'Application.OnVolumeChanged', '{}'), lambda: None),
                          ('a finger moves the menu', lambda: kodi.update({'Container.CurrentItem': kodi.get('Container.CurrentItem', '') + '1'}), lambda: None),
                          ('Kodi looks through its library', lambda: kodi.update(scans=True), lambda: kodi.update(scans=False)),
                          ('music plays', lambda: setattr(Player, 'plays', True), lambda: setattr(Player, 'plays', False))):
    began = ends(); t = time.time()
    while time.monotonic() - began < 1: there(); time.sleep(0.01)
    yet += [x for x in logs if 'so Auto may add no pictures here' in x]; row(not calls and len(waits()) == 1 and len(yet) == 1, what + ': not now, and the log says why, and once that nothing is measured yet', (calls, logs, yet)); away(); row(quiet() and calls == WHOLE, what + ': later', calls)
    lib.works = 10 ** 6; ends(); lib.works = 10 ** 6; until(lambda: 'start 0' in calls); there(); told = until(lambda: 'stop' in calls); lib.works = 3; away()
    row(told and until(lambda: calls.count('close') == 2 and alone()) and calls == WHOLE[:2] + ['stop', 'close'] + WHOLE and len(measured()) == 1 and len([x for x in logs if x.endswith('is not measured yet: as it says')]) == 1, what + ' in the middle: it ends, and is made again when it is quiet; the log says so once', (calls, logs, debug))
kodi.update(idle=0, saver=True); began = ends(); until(lambda: calls); waited = time.monotonic() - began; row(quiet() and calls == WHOLE and waited >= s.QUIET, 'a screen saver runs: nobody is there, and two minutes are two minutes', (calls, waited))
spent[1] = 0.5; ends(); row(quiet() and calls == [WHOLE[0], 'start 0 beside its work', 'close'], 'one that draws: as other programs\' work', calls); spent[1] = 0.0
ends(); lib.works = 10 ** 6; until(lambda: 'start 0' in calls); kodi.update(saver=False); film.between.onNotification('xbmc', 'GUI.OnScreensaverDeactivated', '{}'); row(until(lambda: 'stop' in calls), 'a remote wakes the screen: somebody is there', calls)
film.onPlayBackStarted(); kodi.update(idle=1000); until(alone)
spent[1] = 0.5; ends(); time.sleep(0.8); row(not calls and len(waits()) == 1 and 'Kodi itself is at work (' in waits()[0], 'Kodi itself is at work, pictures for its library: not now, and the log says how much', (calls, logs)); spent[1] = 0.05; row(quiet() and calls == WHOLE, '... later, and a little of it is no matter', calls); late[0] = 1; spent[1] = 0.5; ends(); row(quiet() and calls == [WHOLE[0], 'start 0 beside its work', 'close'] and not waits(), 'a weak device, whose menu alone takes so much: after three films it is measured beside it', (calls, logs)); late[0] = 0; spent[1] = 0.0
for i in range(2): ends(lacks=False); open(note, 'w').write('app\n'); until(alone); row(not calls and not os.path.exists(note) and len(logs) == (i == 0), 'our app is on this PC: it measures, and the log says so once', (calls, logs))
ends(); lib.works, lib.leaves = 10 ** 6, 20; until(lambda: 'start 0' in calls); t = time.monotonic(); film.onPlayBackStarted(); took = time.monotonic() - t
row(quiet() and calls == WHOLE[:2] + ['stop', 'close'] and took < 1 and os.path.exists(note) and not measured(), 'a film starts: told to end, the film waits for nothing, and the library is let go behind its thread', (calls, took, logs))
ends(); lib.began, lib.ends = -1, 0; row(quiet() and calls == WHOLE and not measured() and os.path.exists(note), 'not now (battery, another run): nothing is said to be measured, another film asks again', (calls, logs))
ends(); lib.ends = 0; row(quiet() and calls == WHOLE and not measured() and os.path.exists(note), 'other programs were at work beside it: not at once again, another film asks', (calls, logs))
ends(); lib.began, lib.ends = 0, 0; row(quiet() and not measured() and not os.path.exists(note), 'nothing to measure any more: the note goes', (calls, logs))
kodi['System.BatteryLevel'] = 'Busy'; ends(); time.sleep(0.8); row(not calls, 'Kodi still asks for the battery: not yet', calls); kodi['System.BatteryLevel'] = '80%'; row(quiet() and 'start 80' in calls, '... then what it says', calls); kodi['System.BatteryLevel'] = '0%'
kodi['enabled'] = 'false'; ends(); until(alone); row(not calls, 'switched off behind the film: nothing', calls); kodi['enabled'] = 'true'
ends(); film.between.stop(wait=20); row(alone() and not calls, 'the add-on ends while it waits: no thread stays', calls)
ends(); lib.works = 10 ** 6; until(lambda: 'start 0' in calls); film.between.stop(wait=20); row(alone() and calls[-1] == 'close', 'the add-on ends in the middle: the library is let go before it', calls)
for i in range(2): ends(); lib.fails = ImportError("No module named 'ctypes'"); until(alone); row(len(logs) == (i == 0) and not calls, 'no ctypes: one line, once', (calls, logs))
# a link the add-on leaves to Kodi's own player (link.cpp asks by a file with the address' digest): played again at its place, marked, and never round in a circle
import hashlib
again, LINK = os.path.join(root, 'pushmpc-again-%d.txt' % os.getpid()), 'http://somewhere/list.m3u8?token=secret|Referer=x'
def link(starts=True, url=LINK):   # it starts, and the library asks; what the service did
    played.clear(); done.clear(); logs.clear(); Player.url = LINK
    with open(again, 'w') as f: f.write(hashlib.md5(url.encode()).hexdigest())
    if starts: film.onPlayBackStarted()
    until(lambda: played or logs) if url == LINK else time.sleep(0.3)
    return list(played), os.path.exists(again)
s.MOVES = 0.5; time.sleep(0.6); films[:] = [Item('one'), Item('plugin://two'), Item('three')]; at[0] = 1; marked = {'inputstream': 'kodi'}
got = link(); row(got == ([('the list', 1, marked)], False) and not films[0].marks and not films[2].marks, 'a link in a list: played again at its place, the item marked, the file gone', got)
got = link(); row(got == ([], True) and len(logs) == 1 and 'not once more' in logs[0] and 'secret' not in logs[0], 'it comes back though it was marked: not again, the log says so, without the address', (got, logs))
film.onPlayBackStopped(); got = link(); row(got[0] and not got[1], 'somebody starts it anew later: again', got)
film.onPlayBackStarted(); film.onAVStarted(); film.onPlayBackStopped(); time.sleep(0.6); link(); film.onPlayBackStarted(); kodi['busy'] = True; film.onAVStarted(); time.sleep(0.2); early = list(done); kodi['busy'] = False; row(until(lambda: done) and done == ['ActivateWindow(fullscreenvideo)'] and not early, 'the first of a list fills the screen, as Kodi does, once its busy sign is gone', (early, done))
film.onPlayBackEnded(); link(); film.onPlayBackStarted(); film.onAVStarted(); time.sleep(0.2); row(not done, 'the next one behind a film the viewer had made small: it stays so', done)
kodi['full'] = True; time.sleep(0.6); film.onPlayBackStopped(); time.sleep(0.6); link(); film.onPlayBackStarted(); film.onAVStarted(); time.sleep(0.2); row(not done, 'the screen is full already: left alone', done)
films.clear(); at[0] = -1; film.onPlayBackStopped(); got = link(); row(got == ([(LINK, None, marked)], False), 'a link in no list: by itself, marked', got)
film.onPlayBackStopped(); films[:] = [Item('pvr://channels/tv/1.pvr')]; at[0] = 0; got = link(starts=False); film.onPlayBackStarted(); time.sleep(0.3); row(not played and os.path.exists(again), 'a TV channel: it stays one', played); films.clear(); at[0] = -1
film.onPlayBackStopped(); got = link(url='http://elsewhere/'); row(got == ([], True), 'a file that asks about another address: left alone', got)
film.onPlayBackStopped(); os.remove(again); row(until(lambda: threading.active_count() == 1), 'nothing looks for a link any more', threading.enumerate())
for f in os.listdir(root): os.remove(os.path.join(root, f))
os.rmdir(root)
print('kodi_status_test: %d of %d rows pass' % (rows[1], rows[0]))
sys.exit(rows[0] != rows[1])
