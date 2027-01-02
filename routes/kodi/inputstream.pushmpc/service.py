# PushMPC's status text over the film. The engine in this add-on paints it and writes it as picture files with one list that names them and
# their places (platform/os/status_file.h); this service, part of the same add-on, lays them into Kodi's full screen video window and takes them
# away. It knows no word, size, colour or corner of the text. While no film plays it waits inside Kodi: nothing here runs, but once a version of the engine
# for the seconds it takes to measure this device, some quiet minutes behind a film that asked for it (Between).
import hashlib
import math
import os
import threading
import time

import xbmc
import xbmcaddon
import xbmcgui
import xbmcvfs

VIDEO = 12005          # Kodi's full screen video window
LOOK, REST = 0.25, 2   # seconds between two looks for the list: while there is one, while there is none (the text is off)
EAGER = 5              # ... and for so long after a start every look is a near one
QUIET, IDLE = 120, 60  # seconds behind a film, and without anybody at Kodi, before the device is measured
NEAR, WATCH = 5, 0.05  # seconds between two looks whether somebody is there: before it, while it runs
ENDS = 3               # ... and Kodi gives a script five to end
WHERE = 'System.CurrentWindow', 'System.CurrentControlID', 'Container.CurrentItem', 'Container.CurrentPage'   # where the menu stands
START, MOVES = 0.05, 5   # seconds between two looks for a link the add-on leaves to Kodi, while something starts; a list's next film starts sooner than that behind the one before
MARK = 'inputstream', 'kodi'   # the item's property that names the one input stream add-on that may take it: there is none of this name (InputStreamAddon.cpp, Supports)
GRID = 16              # places and sizes in whole units of the skin as well: every so many pixels at the most, else Kodi's scaler has to do


def side(end, what='status'):   # the engine's rule for its files beside a player (platform/os/side_file.h): off Windows the folder this player names, as pushmpc_kodi.cpp tells it
    folder = (os.environ.get('TMP') or os.environ.get('TEMP')) if os.name == 'nt' else xbmcvfs.translatePath('special://temp/')
    return folder and os.path.join(folder, 'pushmpc-%s-%d%s' % (what, os.getpid(), end))


def take(path):
    try:
        os.remove(path)
    except OSError:
        pass


class Box:
    def __init__(self):
        self.shown = {}   # place in the list -> (serial, x, y, w, h), its control
        self.window, self.ask, self.said = None, None, set()

    def say(self, what, level):   # each kind of line once in a film
        if level not in self.said:
            self.said.add(level)
            xbmc.log('PushMPC: ' + what, level)

    def size(self):
        w, h = xbmcgui.getScreenWidth(), xbmcgui.getScreenHeight()
        return w, h, self.window.getWidth(), self.window.getHeight()

    def asks(self):   # the size the text is painted for; true = the list to come is for another one
        w, h, sw, sh = self.size()
        step = max(w // math.gcd(w, sw), h // math.gcd(h, sh)) if sw > 0 and sh > 0 else 1
        ask = '%d %d srgb dds %d end\n' % (w, h, step if step <= GRID else 1)
        if ask == self.ask:
            return
        try:
            with open(side('.ask'), 'w') as f:
                f.write(ask)
        except OSError as e:   # the next look tries again
            return self.say('the status text cannot be asked for yet: %r' % e, xbmc.LOGWARNING)
        self.ask = ask

    def list(self):   # None: there is none, the text is off or no film of ours plays
        try:
            with open(side('.txt'), encoding='utf-8') as f:
                lines = f.read().split('\n')
        except FileNotFoundError:
            return None
        except OSError:   # it is there: Windows refuses it while the engine puts the next one in its place
            return self.before
        if 'end' not in lines:
            return self.before
        parts = []
        for line in lines[:lines.index('end')]:
            n, x, y, w, h, name = line.split(' ', 5)
            parts.append(((int(n), int(x), int(y), int(w), int(h)), os.path.join(os.path.dirname(side('')), name)))
        return parts

    before = []

    def look(self):
        if self.window is None:
            self.window = xbmcgui.Window(VIDEO)
        self.asks()
        parts = self.list()
        self.before = parts or []
        w, h, sw, sh = self.size()
        for i, (at, path) in enumerate(self.before):
            was, control = self.shown.get(i, (None, None))
            if was == at:
                continue
            if control and was[1:] == at[1:]:
                control.setImage(path, False)
            else:
                x, y, cw, ch = at[1] * sw / w, at[2] * sh / h, at[3] * sw / w, at[4] * sh / h
                new = xbmcgui.ControlImage(round(x), round(y), round(cw), round(ch), path)
                self.window.addControl(new)
                self.say('the status text is on the film: %s' % path, xbmc.LOGINFO)
                if control:
                    self.window.removeControl(control)
                control = new
            self.shown[i] = (at, control)
        for i in [i for i in self.shown if i >= len(self.before)]:
            self.window.removeControl(self.shown.pop(i)[1])
        return parts is not None

    def end(self):
        for _, control in self.shown.values():
            try:
                self.window.removeControl(control)
            except RuntimeError:   # Kodi closes: its window is gone
                pass
        self.shown, self.ask, self.window = {}, None, None
        take(side('.ask'))


class Library:   # the add-on's library once more, with nothing of Kodi's in it (routes/kodi/src/between_films.cpp); its work has a thread of its own
    def __init__(self, path):
        import ctypes   # not every Kodi's Python may have it
        self.lib = ctypes.CDLL(path)
        self.lib.pushmpc_between_films_start.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int]
        self.lib.pushmpc_between_films_said.restype = ctypes.c_char_p

    def start(self, note, battery, works):
        return self.lib.pushmpc_between_films_start(note.encode('utf-8'), battery, works)

    def done(self):
        return self.lib.pushmpc_between_films_done()

    def stop(self):
        self.lib.pushmpc_between_films_stop()

    def said(self):
        return self.lib.pushmpc_between_films_said().decode('utf-8', 'replace')

    def close(self):   # an update of the add-on finds no file in use. Only behind done: until then its thread is in there
        import _ctypes
        getattr(_ctypes, 'FreeLibrary' if os.name == 'nt' else 'dlclose')(self.lib._handle)


class Between(xbmc.Monitor):   # the device measured between films: a film's engine leaves a note: the library's file, from how
    # many percent of the processor on somebody else's work counts, and what the film ran with
    player = None   # Film: Kodi's classes take no words of ours when they are made

    def __init__(self):
        super().__init__()
        self.off, self.work = None, None
        self.where, self.sign, self.told, self.spent = None, time.monotonic(), set(), (0, 0)

    def say(self, what, once):   # each such line once: in Kodi's life, or in one wait (run)
        if once not in self.told:
            self.told.add(once)
            xbmc.log('PushMPC: ' + what, xbmc.LOGINFO)

    def onNotification(self, sender, method, data):   # somebody (a remote that wakes the screen, a web interface) or something is at work, though no key was pressed
        if method not in ('GUI.OnScreensaverActivated', 'GUI.OnDPMSActivated'):
            self.sign = time.monotonic()

    def works(self):   # how much of the processor Kodi itself took since the look before, in percent: pictures for its library, a screen saver that draws
        was, self.spent = self.spent, (time.monotonic(), time.process_time())
        return 100 * (self.spent[1] - was[1]) / max(self.spent[0] - was[0], 0.001) / (os.cpu_count() or 1)

    def saver(self):
        return xbmc.getCondVisibility('System.ScreenSaverActive')

    def taken(self):   # why not now: something plays, Kodi looks through its library, or somebody is there. '': nobody is
        where = [xbmc.getInfoLabel(x) for x in WHERE]   # a finger moves the menu, and Kodi's idle time does not count it
        if where != self.where:
            self.where, self.sign = where, time.monotonic()
        if self.player.isPlaying():
            return 'something plays'
        if xbmc.getCondVisibility('Library.IsScanning'):
            return 'Kodi looks through its library'
        here = min(time.monotonic() - self.sign, xbmc.getGlobalIdleTime()) < IDLE and not self.saver()
        return 'somebody was at Kodi less than a minute ago' if here else ''

    def ended(self):   # a film has
        self.stop()
        self.off = threading.Event()
        self.work = threading.Thread(target=self.run, args=(self.off,), daemon=True)
        self.work.start()

    def stop(self, wait=None):
        if self.off:
            self.off.set()
        if wait and self.work:
            self.work.join(wait)

    def run(self, off):
        note = side('.txt', 'measure')
        try:
            if not off.wait(QUIET - IDLE) and note and os.path.exists(note):
                with open(note, encoding='utf-8') as f:
                    text = f.read()
                if text == 'app\n':
                    take(note)
                    return self.say('how fast this PC is the PushMPC app measures, so Kodi does not', 'app')
                share, late = map(int, text.split('\n')[1].split())
                self.told -= {x for x in self.told if x.startswith('waits: ')}
                self.taken()
                off.wait(IDLE - NEAR)
                self.works()
                while not off.wait(NEAR):
                    own = self.works()
                    # its own work is mostly over soon. A screen saver's is not, nor that of a weak device: beside those it is measured all the same, and counts as beside other programs
                    why = self.taken() or ('Kodi itself is at work' if own >= share and not late and not self.saver() else '')
                    if why:
                        self.say('this device was not measured yet, so Auto may add no pictures here', 'yet')
                        self.say('the measuring waits: %s%s' % (why, ' (%d %% of the processor)' % own if why.endswith('at work') else ''), 'waits: ' + why)
                    elif not self.sit(off, note, text, own >= share):
                        break
        except Exception as e:   # no ctypes, a system that does not let the library load, Kodi's end
            self.say('this device cannot be measured between films (%r): Auto adds no pictures until a film ran with a number of your own' % e, 'cannot')

    def sit(self, off, note, text, works):   # True: somebody came back, so once more when it is quiet again. Another film's end asks again too
        battery = xbmc.getInfoLabel('System.BatteryLevel')   # '80%'; another word: Kodi is still asking the system
        if not battery.endswith('%'):
            return True
        if xbmcaddon.Addon().getSetting('enabled') == 'false':
            return False
        lib = Library(text.split('\n')[0])
        began = lib.start(text, int(battery[:-1]), works)
        cut = False
        try:
            while lib.done() < 0 and not off.is_set() and not cut:
                cut = bool(self.taken())
                time.sleep(WATCH)
        finally:
            while lib.done() < 0:
                lib.stop()
                time.sleep(WATCH)
        measured, said = began == 1 and lib.done() == 1, lib.said()
        lib.close()
        if measured or began == 0:
            take(note)
        if said:
            xbmc.log('PushMPC: ' + ('this device was measured between two films: ' if measured else 'this device is not measured yet: ') + said, xbmc.LOGINFO)
        return cut and not measured


class Again:   # a link the add-on leaves to Kodi's own player, which has to be the one that opens it: its item is played again at its place, marked so that no add-on takes it. The add-on's
    # library (routes/kodi/src/link.cpp) asks by a file with the address' digest and takes the file's going away for the answer
    def __init__(self, player):
        self.player, self.over = player, threading.Event()
        self.given, self.mine = None, False   # what was played again last, and that the next start is that one: so a link never goes round, whatever became of its mark
        self.ended, self.fills = -MOVES, False

    def starts(self):   # something does
        if not self.mine:
            self.given = None
        self.mine = False
        self.over.set()
        self.over = threading.Event()
        threading.Thread(target=self.look, args=(self.over,), daemon=True, name='again').start()

    def begun(self):   # its first picture or sound is there
        self.over.set()
        if self.fills:
            self.fills = False
            threading.Thread(target=self.fill, daemon=True, name='again').start()

    def fill(self):
        for _ in range(int(MOVES / START)):   # Kodi opens no window while its busy sign is still there
            if not xbmc.getCondVisibility('System.HasActiveModalDialog'):
                return xbmc.executebuiltin('ActivateWindow(fullscreenvideo)')
            time.sleep(START)

    def stop(self, ended=False):   # ended: by itself, and a list goes on
        self.over.set()
        self.ended, self.fills = time.monotonic() if ended else -MOVES, False

    def look(self, over):
        note = side('.txt', 'again')
        try:
            while note and not over.wait(START):
                if os.path.exists(note) and not self.play(note):
                    break
        except Exception as e:   # the library sees the file still lie there, and finds another way
            xbmc.log('PushMPC: a link cannot be given to Kodi\'s own player: %r' % e, xbmc.LOGWARNING)

    def play(self, note):   # True: it is not about this film; look on
        with open(note, encoding='utf-8') as f:
            asked = f.read()
        url = self.player.getPlayingFile()
        if hashlib.md5(url.encode('utf-8', 'surrogateescape')).hexdigest() != asked:
            return True
        if asked == self.given:
            xbmc.log('PushMPC: a link came back though Kodi\'s own player was to play it: not once more', xbmc.LOGWARNING)
            return False
        item, films = self.player.getPlayingItem(), xbmc.PlayList(xbmc.PLAYLIST_VIDEO)
        if item.getPath().startswith('pvr:'):   # a channel: played by its address it would be one no more
            return False
        at = films.getposition()
        listed = 0 <= at < films.size() and films[at].getPath() == item.getPath()
        os.remove(note)   # from here on the library waits for Kodi
        self.given, self.mine = asked, True
        # Kodi fills the screen for the first film of a list; that start was the one before this
        self.fills = listed and films.size() > 1 and time.monotonic() - self.ended > MOVES and not xbmc.getCondVisibility('Window.IsVisible(fullscreenvideo)')
        if listed:   # by itself it would lose its place, and the list begin anew behind it
            films[at].setProperty(*MARK)
            self.player.play(films, startpos=at)
        else:
            item.setProperty(*MARK)
            self.player.play(url, item)
        return False


class Film(xbmc.Player):   # Kodi calls these; a film has a thread of its own that looks, until it ends
    def __init__(self):
        super().__init__()
        self.over, self.looks = threading.Event(), None
        self.between = Between()
        self.between.player = self
        self.again = Again(self)

    def onPlayBackStarted(self):   # before its decoder opens
        self.between.stop()
        self.again.starts()

    def onAVStarted(self):
        self.between.stop()
        self.again.begun()
        self.stop()
        if self.isPlayingVideo() and side(''):
            self.over = threading.Event()
            self.looks = threading.Thread(target=self.run, args=(self.over,), daemon=True)
            self.looks.start()

    def onPlayBackEnded(self, ended=True):
        self.again.stop(ended)
        self.stop()
        self.between.ended()

    def onPlayBackStopped(self):   # by somebody
        self.onPlayBackEnded(ended=False)

    onPlayBackError = onPlayBackStopped

    def run(self, over):
        box, left = Box(), EAGER / LOOK
        try:
            while True:
                near = box.look()
                left -= 1
                if over.wait(LOOK if near or left > 0 else REST):
                    break
        except Exception as e:   # a text that cannot be shown costs the text, never the film
            xbmc.log('PushMPC: the status text ends for this film: %r' % e, xbmc.LOGWARNING)
        box.end()

    def stop(self):
        self.over.set()
        if self.looks:
            self.looks.join()
            self.looks = None


if __name__ == '__main__':
    for left in side('.ask'), side('.txt', 'measure'), side('.txt', 'again'):   # an earlier process with this number may have left them
        take(left or '')
    film = Film()
    if not film.isPlayingVideo():
        take(side('.txt') or '')   # its list too: before a film no engine of this process wrote one
    film.between.waitForAbort()
    film.stop()
    film.again.stop()
    film.between.stop(wait=ENDS)
    take(side('.txt', 'measure') or '')
