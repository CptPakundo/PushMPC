# PushMPC's status text over the film. The engine in this add-on paints it and writes it as picture files with one list that names them and
# their places (platform/os/status_file.h); this service, part of the same add-on, lays them into Kodi's full screen video window and takes them
# away. It knows no word, size, colour or corner of the text. While no film plays it waits inside Kodi: nothing here runs.
import math
import os
import threading

import xbmc
import xbmcgui
import xbmcvfs

VIDEO = 12005          # Kodi's full screen video window
LOOK, REST = 0.25, 2   # seconds between two looks for the list: while there is one, while there is none (the text is off)
EAGER = 5              # ... and for so long after a start every look is a near one
GRID = 16              # places and sizes in whole units of the skin as well: every so many pixels at the most, else Kodi's scaler has to do


def side(end):   # the engine's rule for its files beside a player (platform/os/side_file.h): off Windows the folder this player names, as pushmpc_kodi.cpp tells it
    folder = (os.environ.get('TMP') or os.environ.get('TEMP')) if os.name == 'nt' else xbmcvfs.translatePath('special://temp/')
    return folder and os.path.join(folder, 'pushmpc-status-%d%s' % (os.getpid(), end))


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


class Film(xbmc.Player):   # Kodi calls these; a film has a thread of its own that looks, until it ends
    def __init__(self):
        super().__init__()
        self.over, self.looks = threading.Event(), None

    def onAVStarted(self):
        self.stop()
        if self.isPlayingVideo() and side(''):
            self.over = threading.Event()
            self.looks = threading.Thread(target=self.run, args=(self.over,), daemon=True)
            self.looks.start()

    def onPlayBackEnded(self):
        self.stop()

    onPlayBackStopped = onPlayBackError = onPlayBackEnded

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
    take(side('.ask') or '')   # an earlier process with this number may have left it
    film = Film()
    if not film.isPlayingVideo():
        take(side('.txt') or '')   # its list too: before a film no engine of this process wrote one
    xbmc.Monitor().waitForAbort()
    film.stop()
