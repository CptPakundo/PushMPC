# PushMPC user guide

This guide goes a step further than the [README](../README.md): what Setup does, how each player is set up, what every
setting means, and what to do when something doesn't look right.

- [Installing on Windows](#installing-on-windows)
- [Installing on Linux](#installing-on-linux)
- [Installing on a Mac](#installing-on-a-mac)
- [Players](#players)
- [Capture mode](#capture-mode)
- [Graphics cards](#graphics-cards)
- [Settings](#settings)
- [HDR, scene cuts and G-SYNC](#hdr-scene-cuts-and-g-sync)
- [Updates](#updates)
- [Repair and uninstall](#repair-and-uninstall)
- [Troubleshooting](#troubleshooting)

## Installing on Windows

Download **PushMPC-Setup.exe** from the [latest release](https://github.com/CptPakundo/PushMPC/releases/latest) and run
it. It installs for your Windows account only, without administrator rights. Windows asks for permission only when
Setup changes a player that is installed for all users: Plex, and mpv.net, MPC-QT, Stremio or Jellyfin Desktop when
they are in Program Files (see [Plex](#plex) and [Stremio, Jellyfin and the MPV Shims](#stremio-jellyfin-and-the-mpv-shims)).

Setup isn't code-signed yet, so Windows may show "Windows protected your PC" the first time: click **More info**, then
**Run anyway**.

The first page lists the players Setup found and how it will handle each one. A few boxes let you choose, depending on
your PC:

| Box | When you see it | What it does |
|---|---|---|
| Download faster AI frame generation | NVIDIA RTX, GTX 16 and Intel cards | a faster version of PushFlow for your card (about 220-255 MB) |
| Give Plex smoother motion | Plex is installed | sets up Plex (see [Plex](#plex)); Windows asks for permission once. Unticked, Plex is left as it is, or put back if PushMPC had set it up, and stays out until you tick it again |
| PushMPC's own mpv (also for mpv.net, MPC-QT, Jellyfin Desktop and Stremio) | always (on by default) | when Setup finds an mpv-based player: a ready-made mpv with PushMPC built in (Start menu: **PushMPC mpv**), and mpv.net, MPC-QT, Jellyfin Desktop and Stremio then use its player library instead of their own (theirs is kept and put back when you uninstall; for one in Program Files, Windows asks for permission) |
| Check for updates automatically | always | at most once a day, while a player with PushMPC plays a video or when you open the PushMPC app (see [Updates](#updates)) |

Then Setup downloads what your graphics card needs (between 700 MB and 1.2 GB the first time), without asking about each
part: for example AMD's FSR, which brings the newest upscaling to the Radeon RX 6000, 7000 and 9000, or Intel's XeSS. The download
shows its progress and can be cancelled; what is already there is not downloaded again when you run Setup again. If an
installed PushFPS or Veyra has the same files, Setup takes them from there instead. A part you don't want can be removed
in the PushMPC app (*Updates and help*, **Components**), and it stays out.

Afterwards the **PushMPC app** is in the Start menu.

If MPC-HC, MPC-BE or PotPlayer is open, Setup offers to close it first, because they save their settings when they
close. MPC-HC must have been started and closed once before, so it has settings PushMPC can be added to.

**Installed a new player later?** Run Setup again (or Settings > Apps > PushMPC > Modify > Repair) and it sets that one
up too. Repair keeps the choices you made the first time.

## Installing on Linux

Download `pushmpc-linux-x86_64-<version>.tar.gz` (or `aarch64`) from the
[latest release](https://github.com/CptPakundo/PushMPC/releases/latest), unpack it and run:

```sh
sh setup.sh
```

Setup installs for your user only, never touches anything outside your home folder and doesn't need `sudo`. It finds
your graphics card and your players and sets each one up. It only asks when a download needs your yes:

- **mpv from Flathub**, when your distribution's mpv can't run PushMPC (Ubuntu and Debian);
- **NVIDIA's video effects**, on NVIDIA cards, because NVIDIA's licence has to be accepted.

On KDE Plasma (Wayland) it also asks once whether your players may use variable refresh in a window, not just in full
screen. It does that with a KDE window rule for each player, and removes the rules again with PushMPC.
To change the answer later, run `sh install.sh --kde-vrr yes` (or `no`) in the folder you unpacked; `install.sh` lies there
beside `setup.sh`.

`sh setup.sh --yes` answers yes to both downloads ahead of time. Other options: `--no-pmml` skips the PushFlow download, `plan`
shows what Setup would choose without changing anything, and `status` shows what is set up. Setup remembers a No and a
part you removed; `--pmml`, `--flatpak yes` or `--nvidia-vfx yes` brings that part back.

What Setup sets up:

- mpv (your distribution's or Flathub's), Celluloid, Haruna, SMPlayer, MPC-QT, Jellyfin Desktop and the Jellyfin and
  Plex MPV Shims;
- VLC 3 (also from Flathub or Snap) and the Kodi add-on;
- Plex and Plex HTPC from Flathub or Snap, Stremio from Flathub;
- capture mode (preview) for players PushMPC can't plug into, such as Celluloid from Flathub, see
  [capture mode on Linux and Mac](#capture-mode-on-linux-and-mac);
- PushFlow for your card: NVIDIA RTX, Intel, and AMD (with or without ROCm).

The **PushMPC app** is in your desktop's menu afterwards, among the sound and video programs.

To remove everything: `sh ~/.local/share/pushmpc/setup.sh uninstall`. To update: download the new release and run
`sh setup.sh` again.

PushMPC's settings on Linux live in `~/.config/pushmpc/settings.ini`, which the app writes for you. By hand it is one line
for a setting, for example `Smoother=Auto` (or `Off`, or `2` to `16`) for **Frame generation**. The
[tables of settings](#settings) show the name of each one in this file, in the last column.

**PushMPC's own mpv as one file.** If you would rather not change the mpv you have, download
`PushMPC-mpv-linux-x86_64-<version>.AppImage` from the same page, make it executable and start it: an mpv with PushMPC built in, for
64-bit PCs. Setup doesn't need it and doesn't update it.

## Installing on a Mac

PushMPC on the Mac is a preview, for Macs with one of Apple's chips (M1 or newer). It sets itself up in mpv, IINA, VLC,
Kodi, Plex (Plex for Mac and Plex HTPC), Stremio and Jellyfin Desktop, and capture mode covers other apps. You also need
[Homebrew](https://brew.sh). Open Terminal and run:

```sh
brew tap CptPakundo/pushmpc https://github.com/CptPakundo/PushMPC
brew install CptPakundo/pushmpc/pushmpc
pushmpc-setup install
```

`pushmpc-setup install` adds PushMPC to mpv, and to every other player it finds in your Applications folder. Each one
gets a short test picture to check that PushMPC really makes extra frames there:

- **Plex for Mac and Plex HTPC:** PushMPC goes into Plex's own player, and Setup keeps a copy of what it changed. When
  Plex updates itself, PushMPC sets itself up again the next time a player with PushMPC starts (or run
  `pushmpc-setup install`). Quit Plex for that, and before you remove PushMPC: an open Plex is left alone.
- **IINA:** Setup adds the PushMPC plugin to IINA and switches it on. Inside IINA it makes extra frames for smoother
  motion, and upscales with shaders picked for your Mac's chip. IINA itself isn't changed, so its updates keep PushMPC.
  The plugin has a **PushMPC** menu in IINA's **Plugin** menu.
- **VLC:** Setup adds PushMPC's frame generation to VLC, plus a video output that upscales with FSR. VLC itself isn't
  changed. PushMPC's settings are in VLC's preferences (*Show All*), under **Video > Filters > PushMPC**.

Good to know:

- **The PushMPC app** is in the Applications folder inside your home folder.
- If macOS says Terminal isn't allowed to change Plex, open **System Settings > Privacy & Security > App Management**,
  turn Terminal on, and run `pushmpc-setup install` again.
- In mpv, IINA, VLC and Plex, PushMPC uses Apple's own frame interpolation (macOS 15.4 or newer) when your Mac can run
  it. Otherwise it uses the graphics chip, and if that isn't possible, the processor.
- **Auto preset** (Prefer visuals or Prefer smoothness) matters on a Mac in Kodi, and in capture mode when it runs on
  PushMPC's own engine. With Apple's engine, and in VLC, both choices give you the same.
- Noise reduction (Experimental, off by default): on macOS 26, mpv, IINA and Plex can use Apple's own video noise
  filter. Turn it on with `NoiseFilter=On` in `~/.config/pushmpc/settings.ini`; `NoiseFilterStrength=Subtle`, `Balanced` (the
  default) or `Strong` sets how hard it works. It stays off unless you turn it on, because film grain is part of the
  picture. It hasn't run on a real Mac yet. VLC doesn't use it, and neither does IINA when it plays without hardware
  decoding.
- To remove everything: `pushmpc-setup uninstall`, then `brew uninstall pushmpc`. Plex, IINA, VLC and your mpv
  settings go back exactly as they were.
- To update: `brew upgrade pushmpc`, then `pushmpc-setup install` again.

### On an Intel Mac

You can have one part of PushMPC there: its upscaling plug-in for IINA (1.4 or newer). Download
`PushMPC-<version>.iinaplgz` from the [latest release](https://github.com/CptPakundo/PushMPC/releases/latest) and open it
with IINA. It upscales with shaders and shows each frame for its exact share of the screen's refreshes; it makes no extra
frames. The rest of PushMPC needs one of Apple's chips, and the install above says so and stops.


## Players

PushMPC needs nothing from you in most players: Setup sets them up and Auto does the rest.

✅ means tested: MPC-HC and PushMPC's own mpv by hand on a GeForce RTX 50 card, and mpv, VLC and Kodi on Windows and
Linux in automatic tests that play videos through PushMPC and count the frames that come out (on test machines
without a real graphics card). 🧪 means preview: set up the same way and expected to work, but tested much less.
Mac here means a Mac with one of Apple's chips (M1 or newer). On an Intel Mac you can have PushMPC's upscaling plug-in
for IINA, see [below](#on-an-intel-mac).

| Player | Windows | Linux | Mac | Notes |
|---|:-:|:-:|:-:|---|
| MPC-HC | ✅ | – | – | the most complete: settings page and on-screen info |
| MPC-BE | 🧪 | – | – | the same settings page and on-screen info as MPC-HC |
| PotPlayer | 🧪 | – | – | needs MPC Video Renderer, see [below](#potplayer) |
| mpv | ✅ | ✅ | 🧪 | see [mpv and mpv-based players](players-mpv.md) for details |
| mpv.net | 🧪 | – | – | |
| MPC-QT | 🧪 | 🧪 | – | |
| SMPlayer | 🧪 | 🧪 | – | |
| PushMPC's own mpv | ✅ | ✅ | – | Windows: a box in Setup; Linux: [one file to download](#installing-on-linux), and your distribution's mpv gets the same built-in route |
| Celluloid, Haruna | – | 🧪 | – | your distribution's Celluloid; Flathub's goes through [capture mode](#capture-mode-on-linux-and-mac) |
| VLC 3 | ✅ | ✅ | 🧪 | see [VLC](#vlc) |
| IINA | – | – | 🧪 | see [Installing on a Mac](#installing-on-a-mac) |
| Kodi 21 and 22 | ✅ | ✅ | 🧪 | see [Kodi](#kodi); on a TV box it is a preview, see [Kodi on a TV box](#kodi-on-a-tv-box) |
| Plex for Windows, Plex HTPC, Plex for Mac | 🧪 | 🧪 | 🧪 | on Linux from Flathub or Snap; see [Plex](#plex) |
| Jellyfin Desktop | 🧪 | 🧪 | 🧪 | |
| Jellyfin MPV Shim | 🧪 | 🧪 | 🧪 | plays through mpv |
| Plex MPV Shim | 🧪 | 🧪 | 🧪 | plays through mpv |
| Stremio | 🧪 | 🧪 | 🧪 | Windows: 5.0.28 and newer (older versions: [capture mode](#capture-mode)); Linux: from Flathub |
| KMPlayer, GOM Player, Zoom Player | 🧪 | – | – | [capture mode](#capture-mode), or [added by hand](players-directshow.md) |
| Emby Theater, other players | 🧪 | 🧪 | 🧪 | [capture mode](#capture-mode) |
| SVP's own mpv | – | – | – | left alone: SVP manages it |

### MPC-HC and MPC-BE

Setup adds PushMPC to the player and sets up MPC Video Renderer's HDR options; in MPC-BE it also switches the video
decoder to **D3D11 copy-back**, which PushMPC needs. Everything is put back when you uninstall.

PushMPC works with MPC Video Renderer (the default in both players). With another renderer, the video plays as
before, without PushMPC.

If MPC-BE keeps its settings in an INI file instead of the registry, Setup leaves it alone and says so. Add PushMPC by
hand: Options > External Filters > Add Filter > **PushMPC Filter**, set to Prefer; and Options > Internal Filters > MPC
Video Decoder > hardware decoding: **D3D11 copy-back**. 32-bit MPC-BE can't load PushMPC.

### PotPlayer

Setup adds PushMPC to PotPlayer's filter list. If LAV Filters is installed, it also adds LAV Video Decoder, which passes
HDR information on to PushMPC. Close PotPlayer before running Setup.

Three choices stay yours, because they change how PotPlayer plays everything:

1. **Renderer.** Preferences (F5) > Video > Video Renderer: **MPC Video Renderer**. PotPlayer doesn't include it:
   install it (for example the copy that comes with MPC-HC). With PotPlayer's own renderers or madVR, PushMPC stays out
   of the way.
2. **Decoder.** Preferences > Filter Control > Video Decoder: the built-in decoder with **D3D11 (or DXVA2) copy-back**,
   or LAV Video in a copy-back mode.
3. **PotPlayer's own frame interpolation:** turn it off, so the two don't stack.

If PotPlayer keeps its settings in an INI file, add PushMPC yourself: Preferences > Filter Control > Filter Priority
(Overall) > Add external filter, pick `%LOCALAPPDATA%\PushMPC\filter\PushMpcFilter.ax`, set to **Prefer**.

### VLC

Setup adds PushMPC to VLC 3 and checks that it loads. Its settings are under **Tools > Preferences**, *Show settings:
All*, **Video > Filters > PushMPC**. On Linux, Setup also tests VLC's hardware decoding with PushMPC and keeps the
fastest setting that works. On a Mac, `pushmpc-setup install` sets VLC up (preview), see
[Installing on a Mac](#installing-on-a-mac).

VLC has no **Auto preset** setting of its own: on Windows it follows the choice in the app and on MPC-HC's settings page
(see [Settings](#settings)). On Linux and on a Mac both choices give you the same in VLC, because the added frames and the
upscaling are decided separately there.

On Windows, PushMPC's video output for VLC enlarges the video with your graphics driver's own Super Resolution when the
driver really does it, otherwise with NVIDIA Image Scaling; the status text names the one that runs. On an NVIDIA RTX card,
switch *RTX Video Super Resolution* on in the NVIDIA app or the NVIDIA Control Panel; the next video uses it. With **Upscaling** on
Off in PushMPC's settings VLC enlarges the video by itself, whatever is picked in VLC; a change counts within a few seconds.
That holds on Linux and on a Mac too, where PushMPC's video output enlarges with AMD FSR 1.

The **anime upscaler** works in VLC on Windows as well, beside added frames and grain removal. It needs hardware
decoding and PushMPC's own video output, which Setup switches on, an SDR video in HD of up to 1080 lines, a screen
larger than the video and a window that isn't smaller than it. A cropped video and one in standard definition, such as a
DVD, keep your driver's Super Resolution or NVIDIA Image Scaling. It starts once PushMPC has seen that the picture is
hand-drawn. Where your card can't do both, **Auto preset** decides: *Prefer visuals* keeps the anime upscaler and adds
fewer frames, *Prefer smoothness* keeps the frames. If you use one of VLC's own picture filters, such as its colour
adjustments, your driver's Super Resolution or NVIDIA Image Scaling enlarges the picture instead.

If the graphics driver restarts while a video plays, the picture goes away for a moment and comes back by itself. The
sound, the tracks you chose, the speed and a pause stay as they are; a crop, a zoom or an aspect ratio you picked in VLC
for that video goes back to VLC's own. If it happens again within a minute, open the video again yourself.

**Grain removal** and **Restore grain** work in VLC on Windows with hardware decoding as well, right on the graphics card.
Each picture waits for the next one before it is cleaned, but VLC still shows it at its own time, so sound and picture
stay together. A film recognised as a cartoon or anime can end a little early in VLC on Windows: about the last half second isn't
shown, because PushMPC looks that far ahead in drawn films and VLC doesn't tell it that the film is over. The very last picture of a film isn't shown while grain removal is on; with added frames that is so anyway.
With PushMPC's Vulkan engine, or the processor's, it is the last two. Without PushMPC's filter in VLC, its video output
alone can't wait for the next picture, so the grain stays.

### Kodi

On Windows and Linux, Setup installs the **PushMPC** add-on into Kodi 21 or 22 and switches it on. It plays your video
files with smoother motion, and links from the web too, while audio, subtitles, chapters and seeking stay Kodi's. Its settings are in Kodi
under Add-ons > My add-ons > VideoPlayer InputStream > PushMPC. On a Mac, `pushmpc-setup install` puts the add-on into
Kodi too (preview). Without the add-on, Kodi can still use mpv as its external player, and Setup sets
that up when mpv is installed.

#### Links from the web in Kodi

PushMPC takes the links you open yourself and those another add-on hands to Kodi's own player. A live link can be paused, but it has no
length and can't be wound back. What PushMPC can't play, Kodi plays by itself, just as it would without the add-on. If you want that for
every link, switch off **Enhance video from the web too** in the add-on's settings. So far this has been tried in Kodi on Linux only.

Many web videos and most live channels are HLS lists (`.m3u8`), often with several qualities. PushMPC picks one as the film starts: the
smallest that fills your screen, or a lighter one when your connection is too slow for it. It keeps that one until you open the link again.

These always stay with Kodi: whatever plays through InputStream Adaptive (many streaming services), encrypted and protected streams, and
most live TV from a TV server. In a playlist file of your own you can ask for PushMPC by name, with this line above the link:
`#KODIPROP:inputstream=inputstream.pushmpc`.

#### Kodi on a TV box

For Android, LibreELEC, CoreELEC, OSMC and the like you install the add-on yourself. This is a preview: nobody has tried it on a
real device yet.

1. On the [latest release](https://github.com/CptPakundo/PushMPC/releases/latest), look for
   `inputstream.pushmpc-<version>-<device>-<Kodi>.zip`. The device is `android-arm64` or `android-armv7` for most Android boxes
   (`android-x86` for a few), `linux-aarch64` for a Raspberry Pi 4 or 5 and other 64-bit systems, `linux-armv7` for an older Raspberry Pi, OSMC and
   many CoreELEC boxes, and `linux-x86_64` for a PC. The end is `kodi21` or `kodi22`, as your Kodi says under Settings > System information.
2. Copy the zip to the device or to a folder it can reach.
3. In Kodi: **Settings > Add-ons > Install from zip file**, and pick it. Kodi asks you once to allow add-ons from unknown sources.

If Kodi refuses the file, check the device and the Kodi version in its name. A newer version goes in the same way; the add-on
doesn't update itself there.

On a device without the PushMPC app (a TV box, for example) the add-on finds out by itself, once for each version of
its engine, how much the processor can do: for a few seconds, about two minutes after a film, when nobody has used Kodi
for a minute and nothing plays or is being scanned. Until then Auto may add no pictures there; where the PushMPC app is
installed, the app does the measuring.

The add-on has no **Auto preset** setting of its own: it follows the choice in the app, on Windows also the one on
MPC-HC's settings page (see [Settings](#settings)), and on Linux and on a Mac `AutoPreset` in
`~/.config/pushmpc/settings.ini`.

### Plex

Plex for Windows and Plex HTPC get smoother motion too. Setup adds PushMPC to Plex's own player and plays a short test
picture through Plex to check that it works. Plex's files are backed up first and put back exactly as they were when
you uninstall. Because Plex is installed for all users, Windows asks for permission once.

- If the test fails, Setup takes its files out again and tries a second way: it swaps in a player library that PushMPC
  can work with (on Plex versions it knows). It never does both.
- When Plex updates itself, PushMPC sets it up again the next time a player with PushMPC starts (Windows asks for
  permission again then). Nothing of PushMPC runs when you sign in for this.
- Close Plex before you set PushMPC up or remove it. Setup never closes it: while it is open Setup leaves Plex as it is and
  says so, and PushMPC can't be removed until you have closed it: Setup asks for that before it changes anything.
- Don't want this? Untick the Plex box on Setup's first page.
- On Linux, `setup.sh` does the same for Plex and Plex HTPC from Flathub or Snap, without changing anything inside
  Plex.
- On a Mac, `pushmpc-setup install` does the same for Plex for Mac and Plex HTPC (preview), see
  [Installing on a Mac](#installing-on-a-mac).

### Stremio, Jellyfin and the MPV Shims

Stremio 5.0.28 and newer reads an mpv settings file, which Setup fills in. Jellyfin Desktop is set up the same way. On
Linux, `setup.sh` sets up Stremio and Jellyfin Desktop from Flathub; on a Mac, `pushmpc-setup install` sets up both
(preview). The
Jellyfin and Plex MPV Shims play through your installed mpv, so they need mpv (Setup tells you if it's missing).

On Windows, when PushMPC's own mpv is installed, Stremio, Jellyfin Desktop, mpv.net and MPC-QT play through its player
library (`libmpv-2.dll`) instead of their own, so the picture can stay on the graphics card. Setup swaps it only after a
short test picture works in that player; the player's own library is kept and put back when you uninstall. For a
player installed in Program Files, Windows asks for permission; say no and that player keeps its own library and still
gets PushMPC, just not its fastest route. When such a player updates itself and brings its own library back, PushMPC
swaps again the next time a player with PushMPC starts.

### KMPlayer, GOM Player and Zoom Player (by hand)

Setup gives these players capture mode. They can also load PushMPC's filter directly if they let you choose MPC Video Renderer.
You add it once in the player's own settings: [the steps for each of them](players-directshow.md). Not tested yet.

## Capture mode

Capture mode (preview) is for players PushMPC can't plug into, such as KMPlayer, GOM Player or Emby Theater. On
Windows, Setup turns it on only if you have one of those players, and adds **PushMPC Capture** to the Start menu.

1. Start your player and play a video.
2. Open **PushMPC Capture** from the Start menu.
3. A second window shows the video with smoother motion. Put it fullscreen.

Good to know:

- The first time, PushMPC Capture asks to download PushFPS (about 130 MB), which does the capturing. It goes into
  PushMPC's own folder; a PushFPS you already have isn't touched.
- The picture comes about 1/20 of a second after the player's sound. If the sound seems early, set your player's audio
  delay to about +80 ms (KMPlayer and GOM: audio settings; VLC: Tools > Track Synchronization).
- Copy-protected video (Netflix and similar) stays black.
- A player PushMPC plugs into directly always looks better than capture mode.

### Capture mode on Linux and Mac

Capture mode on Linux and Mac is a preview too. The player plays as usual, and PushMPC shows its picture, made
smoother, in a window right over it that lets every click through.

- **Linux:** `setup.sh` adds a menu entry "*Player* with PushMPC" for each player it finds that PushMPC can't plug
  into (for example Celluloid from Flathub, Totem or Clapper). It works on X11, and on Wayland through your desktop's
  screen sharing (your desktop asks once which window to capture). For a browser, add an entry yourself:
  `sh ~/.local/share/pushmpc/capture/pushmpc-capture.sh enable firefox`.
- **Mac:** after installing with Homebrew, start it with `pushmpc-capture --player <app>`, for example for QuickTime
  Player, Infuse or a browser. macOS asks once for the Screen Recording permission (for "PushMPC Capture").
- **On-screen status:** the same box as in the other players, over the picture in the same corner: what runs, for a few
  seconds at the start and after a change. While no engine runs it says that the video plays as it is, and why. The settings are the same three, `Osd` (`Brief`, `Always`, `Off`),
  `OsdDetail` (`Basic`, `Detailed`, `Stats`) and `OsdCorner` (`TopLeft`, `TopRight`) in `~/.config/pushmpc/settings.ini`;
  a change shows while the video plays.
- **Grain removal** works where PushMPC's own engine makes the pictures, on the graphics card or, for small videos, on the
  processor. With NVIDIA's, Apple's or the machine-learning engine, capture mode takes no grain out yet.
- Copy-protected video shows black to any capture; capture mode then steps aside and the player's own picture stays.

## Graphics cards

Auto tries the methods in this order and uses the best one your card keeps up with:

<!-- GENERATED by schema/gen.js from schema/auto/types.json, schema/auto/needs.json, schema/gpu.json - do not edit; edit the JSON and regenerate. -->

| Graphics card | Smoother motion | Sharper picture | Neural Rendering (if you turn it on) |
|---|---|---|---|
| GeForce RTX 50, GeForce RTX 40 🧪, GeForce RTX 30 🧪 | NVIDIA Frame Generation (VFG), DLSS Frame Generation, PushFlow, NVIDIA Optical Flow FG†, AMD FSR Frame Generation | Anime upscaler†, RTX VSR, FSR, NIS | yes |
| GeForce RTX 20 🧪 | DirectML VFG (Experimental)†, DLSS Frame Generation†, PushFlow, NVIDIA Optical Flow FG†, AMD FSR Frame Generation | Anime upscaler†, RTX VSR, FSR, NIS | yes |
| GeForce GTX 1660, 1650 Super 🧪 | DirectML VFG (Experimental)†, Intel XeSS Frame Generation†, DLSS Frame Generation†, PushFlow, HelixSR Frame Generation†, NVIDIA Optical Flow FG†, AMD FSR Frame Generation | Anime upscaler†, RTX VSR†, XeSS SR (Intel)†, FSR, NIS | – |
| GeForce GTX 1650 🧪 | DirectML VFG (Experimental)†, Intel XeSS Frame Generation†, DLSS Frame Generation†, PushFlow, HelixSR Frame Generation†, AMD FSR Frame Generation | Anime upscaler†, RTX VSR†, XeSS SR (Intel)†, FSR, NIS | – |
| GeForce GTX 10 🧪 | DirectML VFG (Experimental)†, Intel XeSS Frame Generation†, PushFlow, HelixSR Frame Generation†, AMD FSR Frame Generation | Anime upscaler†, XeSS SR (Intel)†, FSR, NIS | – |
| Radeon RX 9000 🧪, Radeon RX 7000 🧪 | DirectML VFG (Experimental)†, PushFlow, HelixSR Frame Generation†, AMD FSR Frame Generation, AMD Fluid Motion | Anime upscaler†, RTX VSR†, FSR, NIS | yes |
| Radeon RX 6000 🧪 | DirectML VFG (Experimental)†, PushFlow, HelixSR Frame Generation†, AMD FSR Frame Generation, AMD Fluid Motion | Anime upscaler†, FSR, NIS | – |
| Radeon RX 5000 🧪, older Radeon 🧪 | DirectML VFG (Experimental)†, Intel XeSS Frame Generation†, PushFlow, HelixSR Frame Generation†, AMD FSR Frame Generation, AMD Fluid Motion | Anime upscaler†, XeSS SR (Intel)†, FSR, NIS | – |
| Intel Arc 🧪, Intel graphics without Arc 🧪 | DirectML VFG (Experimental)†, Intel XeSS Frame Generation†, PushFlow, Intel VPL Frame Interpolation†, HelixSR Frame Generation†, AMD FSR Frame Generation | Anime upscaler†, Intel VSR†, XeSS SR (Intel)†, FSR, NIS | – |

The most each one makes: NVIDIA Frame Generation (VFG), PushFlow: 16x; DirectML VFG (Experimental): 8x; DLSS Frame Generation, HelixSR Frame Generation: 6x; Intel XeSS Frame Generation, Intel VPL Frame Interpolation: 4x; NVIDIA Optical Flow FG, AMD FSR Frame Generation, AMD Fluid Motion: 2x.

<!-- end of the generated tables -->

† Auto uses it once it has passed a test on your card. The anime upscaler is for drawn videos only. A method your card turns out not to
run is passed over.

So far PushMPC has been tried by hand only on a GeForce RTX 50 card, on Windows. The cards marked 🧪 are a preview:
Auto checks what your card runs well and picks from that, but PushMPC hasn't been tried on such a card yet.

Experimental means built in, but not yet confirmed on the hardware, or by the people, it is for:

- **DLSS frame generation on RTX 20** comes from a community build that Setup installs. PushMPC tries it once and keeps
  it only if that first try works; otherwise it uses the next method in the list.
- **RTX 40, NVIDIA frame generation at High:** a late frame can use the faster Low model. Not yet tried on an RTX 40
  card.
- **VFG High model (community port):** in mpv and the players that use PushMPC's mpv route, PushMPC can run NVIDIA's
  frame generation model through a community port, where its files are installed. Auto picks it only when its
  measurement shows it keeps up with your video.
- **FreeSync during films on AMD cards:** off until you choose it; see [G-SYNC](#hdr-scene-cuts-and-g-sync).
- **Colour vision assist:** off until you choose it. Our measurements say that it does what it should, but nobody with such
  eyes has tried it yet; see [Colour vision assist](#colour-vision-assist).

Auto never turns Neural Rendering on by itself (see [Settings](#settings)). It is for Windows only and needs PushMPC's main engine, which every
player uses there. On Linux, on a Mac, and where PushMPC's own engine (Vulkan or the processor) or PushFlow alone has to do the work, it is
not available. GeForce RTX 50 cards
can use NVIDIA's own version; RTX 20 to 40 and the Radeon cards use community builds, which Setup installs. It is
heavy on every card.

On Linux, NVIDIA RTX cards use NVIDIA's frame generation and Super Resolution when NVIDIA's own driver offers them, and
other cards use PushFlow or PushMPC's own engine with NIS or FSR upscaling. On Linux every card is a preview for now.

Some things a player cannot do, whatever your card:

<!-- GENERATED by schema/gen.js from schema/settings.json - do not edit; edit the JSON and regenerate. -->

- **VapourSynth by itself**: no Colour vision assist (Experimental), the changed colours would stay in a video you make with it; in mpv it works.
- **VLC with another video output**: no Upscaling, a VLC filter keeps the video's size, PushMPC's video output for VLC enlarges it.
- **VLC with another video output**: no Colour vision assist (Experimental), PushMPC's video output for VLC draws it, over every picture it shows.
- **VLC**: no Upscale in two steps, PushMPC's video output for VLC enlarges in one step, with the graphics driver's own Super Resolution or NIS.
- **VLC**: no Supersampling, PushMPC's video output for VLC enlarges in one step, with the graphics driver's own Super Resolution or NIS.
- **Kodi 21**: no SDR to HDR, Kodi 21 shows every picture of an add-on as ordinary video.
- **VLC on Linux**: no SDR to HDR, VLC's own window there cannot show HDR; Kodi 22 can.
- **Kodi on a Mac**: no SDR to HDR, Kodi's own window there never shows HDR.

<!-- end of the generated tables -->

## Settings

**The PushMPC app** holds every setting for all your players. It is there on Windows, and as a preview on Linux and on a
Mac: it starts and reads your settings there in our automatic tests, but nobody has used it by hand on those systems yet.
On Linux, Setup tells you if the app needs a package from your distribution. Its pages stand in a list on
the left; in a narrow window, a drop-down at the top takes the list's place. What is playing now stands above every page.
Where something you switched on doesn't run for that video, it says so there, with the reason: this PC has no time for the
upscaling, the installed core is older than the player's part of PushMPC, or VLC shows the video through another video
output than PushMPC's (Colour vision assist). On Linux it also says when NVIDIA's engine can't run because the driver's
CUDA library (`libcuda.so.1`) is missing.

- **Overview.** Switch PushMPC on or off, choose the **Auto preset**, and see what is in effect on each of the next five
  pages. What you set yourself is named there; click a line to open its page.
- **Motion.** Frame generation, animation, subtitles and logos.
- **Upscaling.** How much, with which engine, and the settings of RTX VSR.
- **Grain and colours.** Deband, film grain, brightness, contrast, saturation and warmth.
- **Neural Rendering.** Off unless you turn it on.
- **Screen.** SDR to HDR, HDR video, your screens, variable refresh (VRR), Colour vision assist and the on-screen status.
- **Players.** Connect, repair or install a player.
- **Updates and help.** Updates, help for when something is wrong, and the components.

A setting you changed has a bold name with a dot; point at it to read what it would be otherwise. Everything takes effect
at once.

Two things no player's own page has:

- **Your own presets.** On the Overview, pick a preset and choose **Edit**. Copy a built-in one, give it a name and change
  the order in which Auto steps down, its limits, the order of its methods, how long it waits before it goes back up, and
  its numbers. *Show what this PC can't run* also lists the methods for other graphics cards.
- **Components,** at the end of *Updates and help*. Every optional part with its state. **Set up all parts** installs or repairs what suits your PC in one
  go and says how it ended. What you removed stays out.

**To open it:** on Windows, **PushMPC** in the Start menu (Setup offers it on its last page too); on Linux, your desktop's menu;
on a Mac, the Applications folder inside your home folder.

In MPC-HC and MPC-BE the most used settings are also under **Play > Filters > PushMPC Filter**, the rarer ones of them behind
**Show advanced settings**. The "Now:" lines there show what Auto chose and why it stopped where it did. That page also has
**Turn on G-SYNC for MPC-HC** (see [G-SYNC](#hdr-scene-cuts-and-g-sync)) and, when PushFPS is installed, **Import my PushFPS
settings**. On Windows, the players built on mpv use the same settings.

### Every setting

The tables have the app's pages in the app's order. The default is in **bold**. The last column says where a setting
counts:

- **Windows** means PushMPC's main engine, in MPC-HC, MPC-BE, PotPlayer, mpv and the players built on it, VLC and Kodi.
  PushMPC's own mpv for Windows on Arm uses other engines, which is why it is named apart.
- Elsewhere other engines do the work: NVIDIA's own on Linux with an RTX card, PushMPC's Vulkan engine on other graphics cards,
  Apple's on a Mac, PushFlow, or one that runs on the processor.
- The word in brackets is the setting's name in `settings.ini` on Linux and on a Mac.

<!-- GENERATED by schema/gen.js from schema/settings.json, schema/layout.json - do not edit; edit the JSON and regenerate. -->

### Overview

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Enable PushMPC | Off, **On** | Off: players show their own picture. On again: VLC takes PushMPC back with the next video, Kodi after about ten seconds. | everywhere (`Enable`) |
| Auto preset | **Prefer visuals**, Prefer smoothness, or a preset of your own | What Auto spends the card on first. Prefer visuals: picture quality, then more frames. Prefer smoothness: more frames, then quality. Prefer visuals starts with RTX Video Super Resolution at level 4 and NVIDIA's frame generation at High, and adds as many frames as that leaves room for. If High can't at least double the frame rate, upscaling steps down first, then the quality goes to Medium and to Low. If nothing fits, no frames are added. What you set yourself always wins. On Linux and on a Mac the choice matters with NVIDIA's engine, in Kodi, in capture mode and in mpv through VapourSynth; in VLC there, and with Apple's engine, both give you the same. | everywhere (`AutoPreset`) |
| On battery | **Light**, Same as plugged in | Light: at most 2x frames, lighter upscaling, no Neural Rendering or deband on battery. Same as plugged in: nothing changes. | Windows |

### Motion

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Frame generation | **Auto**, Off, 2x to 16x | Adds frames between the video's own. Auto picks the most this card and screen can keep up with. 4x: four frames for each one in the video. On a screen with a fixed refresh rate an even rhythm wins a tie. A number you choose stays: Auto then picks a quality that keeps up with it. Not every engine goes that far, see [how far each one goes](#graphics-cards). | everywhere (`Smoother`) |
| Frame generation quality | **Auto**, Low, Medium, High | How carefully the added frames are drawn; High costs the most. Auto picks what the card can keep up with. With Prefer visuals that is High, and Medium or Low on a card too slow for it; with Prefer smoothness it is whatever gives the most frames. | Windows; also NVIDIA's engine on Linux and Windows on Arm (`FgQuality`) |
| Frame generation engine | **Auto**, NVIDIA Frame Generation (VFG), DLSS Frame Generation, PushFlow, AMD FSR Frame Generation, AMD Fluid Motion, NVIDIA Optical Flow FG, Intel XeSS Frame Generation, Intel VPL Frame Interpolation, HelixSR Frame Generation | The engine that draws the added frames. Auto picks by card. One your card cannot run is not used. | Windows; also NVIDIA's engine on Linux, Windows on Arm and PushFlow alone; a Mac in mpv (`FgMethod`) |

**Animation**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Animation | **Auto**, Off, On | Tuning for cartoons and anime: signs and credits stay steady while the camera moves. Auto: when the picture is found to be animation. De-banding is tuned for drawn pictures as well. | Windows |
| Drawn motion | **Auto**, Full, Camera only, Off | Full: everything moves smoothly. Camera only: camera moves are smooth, drawings change as drawn. Auto goes by the show. | Windows |
| Line contrast | **Auto**, Off, On | Anime: keeps lines in added frames as dark as in the drawing. Auto leaves it off. The reason: it smeared characters that move against the camera. | Windows |
| Pop-in protection | **Auto**, Off, On | Anime: smears and things that pop into view appear as drawn, not blended. Auto leaves it on. Frame generation can't follow them and would turn them into a blur; everything around them stays smooth. | Windows |
| Flash protection | **Auto**, Off, On | On: camera flashes and anime impact frames are shown as they are, not smoothed. Auto leaves it off. Off: new frames are made through them, so the motion keeps going. On: the frames next to a flash are repeated, so the motion pauses there for a moment (in films and series only while the picture is otherwise still), and a sudden jump of light switches in one step, as at a cut. It works with every Animation setting. | Windows; also the Vulkan engine in VapourSynth and mpv; the processor's engine in VapourSynth, not in PushMPC Capture (`HoldTransients`) |

**Subtitles and logos**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Steady subtitles | **Auto**, Off, On | Keeps subtitles that are part of the picture steady in added frames. Auto: only while some are found. Subtitles that the player draws itself never need it. | Windows; also the Vulkan engine and the processor's engine in VapourSynth, not in PushMPC Capture (`SubtitleHold`) |
| Steady logos | **Auto**, Off, On | Keeps channel logos, scores and other fixed graphics steady in added frames. Auto steps in only when it finds one. Graphics you can see through, such as a faint watermark, change with the picture and are left as they are. See [Steady logos in every player](#steady-logos-in-every-player). | everywhere (`HudLock`) |
| Areas left alone | **Off**, Top left, Top right, Bottom left, Bottom right, My areas | Parts of the picture that added frames leave as they are, such as a channel logo. Draw the area tight: things moving across its edge can show a step. Try Steady logos first, it finds most logos by itself. | everywhere (`Areas`) |
| Areas drawn | up to four areas | The parts of the picture you marked yourself, for every video, until you change them. With My areas the app shows a frame to draw them in. | everywhere (`AreaList`) |

<details><summary>Motion details</summary>

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Motion source | **Auto**, Same maker, Fastest, NVIDIA Optical Flow, AMD FidelityFX | What measures motion for added frames, upscaling and Neural Rendering. Auto: as the preset says. The better source always wins; this decides between two that are equally good. The built-in presets keep the same maker as the engine that uses it. Fastest takes AMD FidelityFX, which took about 3.5 ms less for each 4K frame than NVIDIA Optical Flow in our measurement. | Windows |
| Motion quality | **Auto**, Performance, Balanced, Quality | How carefully the engine measures motion. Auto: Balanced. | Windows |
| VFG motion size, Medium | **Auto**, 540, 720, 864, 1080 | NVIDIA VFG at Medium quality: the picture height at which motion is measured. Auto: 540. | Windows |
| VFG motion size, High | **Auto**, 540, 480, 448, 416, 384 | NVIDIA VFG at High quality: the picture height at which motion is measured. Auto: 540. | Windows |
| VFG mixed quality | **Auto**, Off, On | NVIDIA VFG may mix quality levels within one group of added frames. | Windows |
| VFG fast model | **Auto**, Off, On | NVIDIA VFG may use its lighter model when the card runs short. | Windows |
| Motion grid | **Auto**, 1 pixel, 2 pixels, 4 pixels | NVIDIA Optical Flow: the size of one measured block. Auto: 4 pixels. | Windows |
| Half-size motion | **Auto**, Off, On | AMD: measures motion at half size. Auto: off. | Windows |
| Edge guard | **Auto**, Off, On | Repairs the edges of added frames during camera moves. Helps mostly with DLSS Frame Generation; with NVIDIA Frame Generation (VFG) it usually makes them worse. PushFlow (but for its RIFE version), Intel XeSS and Intel VPL have no such step. Auto: off. | Windows |
| Sharpen added frames | **Auto**, Off, On | Makes added frames crisper, closer to the video's own. Mistakes in fast scenes stand out more. PushFlow (but for its RIFE version), Intel XeSS and Intel VPL have no such step. Auto: off. | Windows |
| Steady crosshair | **Auto**, Off, On | Keeps a thin crosshair in the exact middle of a game recording steady in added frames. In busy scenes a few wrong pixels can show around it. Intel XeSS and Intel VPL have no such step. Auto: off. | Windows |
| Steady logos engine | **Auto**; PushFPS; Veyra; Veyra, dynamic | Which engine keeps logos steady. Auto picks. | Windows |
| Steady subtitles engine | **Auto**, PushFPS, Veyra | Which engine keeps subtitles steady. Auto picks. | Windows |
| PushFlow version | **Auto**, PushFlow, RIFE (DirectML) | Which version of the PushFlow method draws the frames. Auto picks. | Windows |

</details>

### Upscaling

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Upscaling | **Auto**, Off, 1 to 4 | How much work RTX Video Super Resolution does; 4 is the best and the heaviest. Auto picks what the card can keep up with. Off: PushMPC enlarges nothing, whichever engine is picked, and the player does it. Kodi switches it on with the next video. This counts also where VLC or Kodi have a choice of their own. PushMPC's Vulkan engine knows only Auto and Off, not the levels. | Windows; also NVIDIA's engine on Linux and Windows on Arm; the Vulkan engine in VapourSynth, mpv, PushMPC Capture and Kodi; VLC on Linux; VLC on a Mac, not in VLC with another video output (`Sharper`) |
| Upscaling engine | **Auto**, RTX VSR, DLSS SR, FSR, NIS, XeSS SR (Intel), Intel VSR, Anime upscaler | The engine that enlarges the picture. Auto picks by card and by content. One your card cannot run is not used. On cartoons and anime taller than DVD size Auto may take the Anime upscaler instead of RTX VSR. If that would cost added frames, Prefer visuals keeps the anime upscaler and Prefer smoothness keeps the frames. DLSS SR is NVIDIA's upscaler for games, for RTX cards; Auto never picks it. | Windows; also the Vulkan engine in VapourSynth, mpv and PushMPC Capture; the processor's engine in VapourSynth and PushMPC Capture (`Upscaler`) |
| Upscale to | **Screen**, 1440p, 4K, 5K | The size the picture is enlarged to. Screen: the size your screen shows. | Windows; also NVIDIA's engine on Linux in mpv, VapourSynth and PushMPC Capture; Windows on Arm; the Vulkan engine in VapourSynth and mpv; the processor's engine in VapourSynth, not in VLC and Kodi (`UpscaleTarget`) |
| Anime model | **Auto**, or one of the ArtCNN, CuNNy and AnimeSR models by name | Which anime upscaler runs when the anime upscaler is in use. Auto: the best one that fits the video and the card. | Windows, not in VLC and Kodi |
| Upscale in two steps | **Off**, On | Enlarges small videos twice: to a size in between, then to the screen size. For videos enlarged more than 2 times, such as DVDs on a 4K screen. Costs a little more graphics power. Not compared with one step yet. | Windows; also NVIDIA's engine on Linux and Windows on Arm; the Vulkan engine in VapourSynth, mpv, PushMPC Capture and Kodi, not in VLC (`TwoSteps`) |
| Supersampling | **Off**, On | Enlarges beyond the screen size and shrinks the result. Works with RTX Video Super Resolution. Edges look softer and more natural. Needs more graphics memory and some graphics power, so Auto may add fewer frames; the status line then says so. | Windows; also NVIDIA's engine on Linux and Windows on Arm, not in VLC (`Supersampling`) |

**RTX VSR**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| RTX VSR style | **Auto**, Standard, Keep detail, Clean hard | RTX VSR only. Keep detail keeps clean detail, as on Blu-ray; Clean hard cleans up web video the most. Auto uses Keep detail where your card can run it, else Standard. | Windows; also NVIDIA's engine on Linux and Windows on Arm (`VsrStyle`) |
| RTX VSR strength | **Auto**, 0 to 100 % | How strongly RTX VSR changes the picture. Auto keeps the engine's default, 100 %. | Windows |
| Smart upscaling | **Auto**, Off, On | Needs RTX VSR on an NVIDIA RTX card. Auto keeps the engine's default. | Windows |
| Deblur | **Auto**, Off, 1 to 4 | RTX VSR sharpens a soft video at its own size first; 4 is the strongest. Needs an NVIDIA RTX card. | Windows |

<details><summary>Upscaling details</summary>

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Sharpening | **Auto**, 0 to 100 % | Extra sharpening after FSR or NIS. Auto: off; 25 % where you picked NIS yourself. | Windows |
| Denoise | **Auto**, Off, On | The engine's own noise filter. Auto keeps the engine's default. | Windows |
| NIS version | **Auto**, PushFPS, Veyra | Which version of the NIS upscaler runs. Auto picks. | Windows |

</details>

### Grain and colours

**Deband**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Deband | **Auto**, Off, On | Smooths the visible steps in skies and dark gradients. Auto turns it on for video with a low or medium bitrate and for hand-drawn animation. The fine grain it adds is the same every time a scene plays. | Windows |
| Deband strength | Low, **Medium**, High | How strongly Deband smooths. | Windows |

**Grain**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Grain removal | **Auto**, Off, On | Takes film grain out. Auto leaves it off for now; choose On to use it. Grain is part of the picture. When it is on, Auto counts the time it takes and adds fewer frames where needed. Where it is too slow for your PC it goes off and the log says why; it is tried again until three films have shown it. Where the graphics card can't do it in time, the processor does it if it is fast enough, usually for films in DVD size. | everywhere (`GrainRemoval`) |
| Grain strength | 0.05 to 2 (**0.5**) | How much of the measured grain is taken out: higher takes out more. | everywhere (`GrainStrength`) |
| Restore grain | **Off**, On | Puts film grain back after the picture is enlarged and smoothed, as strong and as fine as what was taken out. | everywhere (`GrainRestore`) |

**Colours**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Brightness | **Unchanged**, 50 to 200 % | Makes the whole picture lighter or darker: 200 % is twice the light. | Windows |
| Contrast | **Unchanged**, 0 to 200 % | Sets dark and bright parts further apart, or brings them closer. | Windows |
| Saturation | **Unchanged**, 0 to 200 % | Makes colours stronger or weaker. 0 % is close to black and white. | Windows |
| Warmth | **Unchanged**, 0 to 200 % | Above 100 % the picture gets warmer (more orange), below it cooler (more blue). | Windows |

### Neural Rendering

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Neural Rendering | **Off**, Auto, Custom | Redraws light and detail with NVIDIA's model; the heaviest setting here. Windows only, where PushMPC's main engine runs. Custom uses your own strength; the other choices go by what is on screen, with the look you pick. It uses AI to add detail and texture, so it changes the look of the picture instead of restoring the original. Here Auto means that it is on and decides by what is on screen, with the Look below. Auto presets never turn it on. On the page in MPC-HC the four looks stand in this same list. | Windows |
| Look | Subtle, **Balanced**, Transformative, Maximum | Neural Rendering on Auto: how far it may go from the original picture. The four go from a light touch to the strongest change. On hand-drawn animation only Maximum keeps Neural Rendering on; with the others it goes off, in MPC-HC and MPC-BE at the next scene cut. | Windows |
| Priority | **Visuals**, Performance | Visuals: Neural Rendering keeps its full size and other Auto settings give way first. Performance: its size drops before the frame rate does. | Windows |
| Neural Rendering strength | Light, Medium, **Strong** | Neural Rendering on Custom: how strongly it works on the picture. Settings imported from PushFPS keep their exact look until you pick another strength. | Windows |
| Tone | **Auto**, 0 to 1 | Neural Rendering on Custom: the exact tone, 0 to 1. Auto takes it from the strength. | Windows |
| Structure | **Auto**, 0 to 1 | Neural Rendering on Custom: the exact structure, 0 to 1. Auto takes it from the strength. | Windows |
| Keep HDR highlights | **Auto (off)**, Off, On | Neural Rendering on HDR video. On: the brightest areas stay as the video has them. Off: it works on the whole picture. Auto: the default, which is Off. The brightest areas are those above about 150 nits, and strongly saturated colours. | Windows |

### Screen

**SDR video**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| SDR to HDR | **Auto**, Off, On | Shows ordinary video in HDR on an HDR screen. Auto: on while Windows HDR is on; in Kodi on Linux where Kodi switches the screen by itself; in mpv on Linux where mpv says that the screen shows HDR; not in VLC on a Mac, where On switches it on. | Windows; also NVIDIA's engine on Linux and Windows on Arm; the Vulkan engine in mpv and Kodi; VLC on a Mac, not in Kodi 21, VLC on Linux and Kodi on a Mac (`SdrToHdr`) |
| HDR boost | **Auto**, Off, Low, Medium, High | SDR to HDR: how bright the highlights get. Off keeps ordinary brightness. Low, Medium and High lift highlights up to 2, 3.2 or 5 times, never above what your screen can show. Auto: High for clean video, Medium for web video, Low for low-quality video. | Windows; also the Vulkan engine in mpv and Kodi; VLC on a Mac, not in PushMPC Capture (`HdrBoost`) |
| HDR method | **Auto (PushMPC curve)**, RTX Video HDR | SDR to HDR: Auto (PushMPC curve) uses our own curve on every card. RTX Video HDR needs an NVIDIA RTX card. | Windows |
| Limit bright scenes | Off, **On** | SDR to HDR: holds the brightness back in scenes that are bright all over. | Windows; also the Vulkan engine in mpv and Kodi; VLC on a Mac, not in PushMPC Capture (`HdrLimit`) |

**HDR video**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| HDR curve | **Off**, or one of Veyra's curves by name | Veyra's brightness curve for HDR video on an HDR screen. Off leaves the picture exactly as it is. The presets lift dark scenes, suit a bright or dark room, or soften very bright highlights, scaled to your screen's peak brightness. Needs PushMPC's core installed. | Windows |

**Screens**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Peak brightness | **Auto**, 100 to 10000 nits | The brightest your screen gets, in nits. Auto asks Windows. Set it by hand when the screen reports the wrong figure. | Windows; also NVIDIA's engine on Linux and Windows on Arm; the Vulkan engine in mpv and Kodi; VLC on a Mac (`DisplayPeak`) |
| HDR10+ Gaming | **Auto**, Off | For HDR video on a TV with HDR10+ Gaming: the TV shows the highlights as they are sent instead of fitting them itself. It needs an NVIDIA card, HDMI and the TV's Game Mode. Not released yet: it stays off until it has been tried on a TV. | Windows |
| HDR calibration | Off, Use for PushMPC only, **Use everywhere** | Keeps each screen on the HDR calibration profile you pick for it in the app; without a pick nothing is changed. Use everywhere: Windows uses it in every app, as soon as a player is open. Use for PushMPC only: PushMPC takes the profile's brightness, Windows stays as it is. | Windows |
| VRR on this screen | **Auto**, Assume VRR, Assume fixed | G-SYNC, FreeSync or another variable refresh rate. Auto asks the screen; Assume VRR and Assume fixed tell Auto what you have. | Windows |
| Turn on VRR for players | **Off**; On; On, with Experimental | Switches G-SYNC or Adaptive Sync on for your video players alone, in a window too. On an AMD card, Experimental turns FreeSync on for the screen that shows the film, for every program on it, while the film plays. Off puts everything back. On uses what was tried on a real card; Experimental also uses what was not. Restart the player after a change. More under [G-SYNC](#hdr-scene-cuts-and-g-sync). | Windows |

**Colour vision**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Colour vision assist (Experimental) | **Off**, Red-weak, Green-weak, Blue-weak | For eyes that mix up some colours: moves them apart, so differences you would miss can be seen. Experimental: our measurements say it does so, but nobody with such eyes has tried it yet. Red and green look alike: try Green-weak first, then Red-weak, and keep the one that tells more things apart. Blue and green or yellow and grey look alike: Blue-weak. Greys stay as they are, subtitles too; in PushMPC Capture the player's subtitles and menus are part of the picture and change with it. Others who watch see the changed colours. HDR10+ and Dolby Vision films then play as HDR10. | everywhere, not in VapourSynth by itself and VLC with another video output (`ColourVision`) |
| Assist strength | 25 to 100 % (**100 %**) | How far the colours move. Less keeps them closer to the film. | everywhere (`ColourVisionStrength`) |

**Status on the picture**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| On-screen status | Off, **Brief at start**, Always | What runs right now, in the corner of the picture. Brief at start: a few seconds at the start and after a change. Always: after a while without news the text dims, its dark box stays. | everywhere (`Osd`) |
| Status detail | **Basic**, Detailed, Detailed + stats | Basic: the main facts. Detailed: every step. Detailed + stats: figures as well. Detailed has for example the source and the output, the graphics card's time and the frames dropped in the last 10 seconds. | everywhere (`OsdDetail`) |
| Status corner | **Top left**, Top right | Where the status sits. | everywhere (`OsdCorner`) |

### Updates and help

**Help**

| Setting | Choices | What it does | Where it counts |
|---|---|---|---|
| Frame log | **Off**, On | For finding faults: writes the timing of every frame to a file, about 150 kB a minute. Turn it on only when somebody asks for one in a bug report. | Windows, only in MPC-HC and MPC-BE |

<!-- end of the generated tables -->

### Steady logos in every player

It works wherever PushMPC makes new frames, and is Auto everywhere unless you change it:
MPC-HC, MPC-BE, PotPlayer and the Windows versions of mpv, VLC and Kodi use the setting above (VLC's and Kodi's own
On or Off, below, overrides it there); mpv and VapourSynth scripts take `hud_lock`
(`auto`, `on`, `off`); in VLC it is the PushMPC filter's **Steady logos and on-screen graphics**
(`--pushmpc-hud-lock`); in Kodi it is **Steady logos and on-screen graphics** in the add-on's settings; capture mode takes `--hud-lock auto|on|off`; on Linux and Mac the shared setting is `HudLock` in
`~/.config/pushmpc/settings.ini`. It does not run with Intel XeSS frame generation or Intel VPL frame interpolation.

### Flash and pop-in protection in every player

For flash protection, MPC-HC, MPC-BE, PotPlayer and the Windows versions of mpv, VLC and Kodi use the setting above; mpv and
VapourSynth scripts take `flash_protection` (`on`, `off`); on Linux and a Mac the shared setting is `HoldTransients` in
`~/.config/pushmpc/settings.ini` (`On` or `Off`).

Pop-in protection works in MPC-HC, MPC-BE, PotPlayer and the Windows versions of mpv, VLC and Kodi, from the setting
above; mpv and VapourSynth scripts on Windows take `popin_protection` (`on`, `off`). The Linux and Mac engines do not
have it.

## HDR, scene cuts and G-SYNC

**HDR video.** HDR10, HDR10+ and HLG stay HDR; HDR10+ films are sent to your screen as HDR10. In MPC-HC, Dolby Vision profiles 7 and 8 are processed
through the standard HDR picture inside them, and profile 5 is converted to HDR10 frame by frame. MPC Video Renderer
uses the Dolby Vision data only when its "prefer Dolby Vision" option is on; otherwise it shows the HDR10 picture, just
as MPC-HC does without PushMPC. Setup sets MPC Video Renderer so that only content brighter than your display is toned down, and puts your old settings back
when you uninstall.

**Dolby Vision to the screen.** Dolby Vision films normally reach the screen as HDR10. With a monitor that is certified for Dolby
Vision, Windows can run the whole screen in Dolby Vision (Settings > System > Display > HDR, *Use Dolby Vision mode*), and then the film goes out that way as well. There
is nothing to set in PushMPC. In MPC-HC the status text says what Windows sends: *sent as Dolby Vision (low latency, by Windows)*, or
that it sends HDR10. Don't expect more light from it: some monitors are less bright in this mode than in their own HDR10 mode. This is new and nobody has seen it on a screen yet; Windows may go back to HDR10 while a
film plays. Many TVs take Dolby Vision only in another form, with the film's own data inside the picture. Windows has no
setting that sends that, so they get HDR10.

**Ordinary video on an HDR display.** While Windows HDR is on, PushMPC shows ordinary (SDR) video in HDR, with the same
curve in MPC-HC, MPC-BE, mpv, VLC (with PushMPC's video output) and Kodi 22. Kodi 21 can't show HDR pictures from an
add-on, so ordinary video stays as it is there. It stays so in VLC on Linux too, whose own window can't show HDR (Kodi 22 can), and
in Kodi on a Mac. *SDR to HDR* in the settings turns it off. In VLC on Windows the video
output does it, so it works on any graphics card and whichever engine adds the pictures. VLC also follows while a
video plays, within a few seconds: when Windows HDR is switched, when the window moves to another screen, and when you
change these settings.

In mpv on Linux it works on any graphics card with Vulkan, by itself from mpv 0.41 on, while your Wayland desktop's HDR is on:
see [mpv and mpv-based players](players-mpv.md#ordinary-video-in-hdr-on-linux). mpv on the Mac doesn't say whether the screen shows HDR, so it isn't
offered there.

In VLC on a Mac it is a preview, and off until you set *SDR to HDR* to On: nobody has seen it on a Mac with an HDR screen yet, so Auto leaves
the video alone. PushMPC's video output for VLC then shows ordinary video in HDR on any screen that can get brighter than white; on another one the video stays as it
is, and the app says why. A Mac doesn't tell how bright its screen gets in nits: PushMPC takes 600, and *Peak brightness* sets it by hand.
Subtitles keep ordinary white. A change counts within a few seconds, also when the window moves to another screen.

In Kodi 22 on Linux this is a preview, and it works on any graphics card with Vulkan: with the same curve, or with RTX Video HDR where
NVIDIA's own engine runs. On Android ordinary video is not shown in HDR. What it does on Linux depends on how Kodi runs:

- **Without a desktop** (LibreELEC and the like): Kodi switches the screen to HDR for each film. Auto turns SDR to HDR on
  when the driver, the screen and Kodi's own setting *Use display HDR capabilities* allow it. If Kodi doesn't switch the screen
  to HDR after all, the film goes back to ordinary pictures within a few seconds, and Auto leaves it off until your
  screen, its connector, the graphics driver or Kodi changes. Setting it to On in the add-on's settings
  tries again. PushMPC can tell whether Kodi switched HDR on, not what your screen makes of it: if a film looks washed out,
  set it to Off.
- **On a Wayland desktop**: Kodi can't tell whether the screen shows HDR right now, so Auto leaves it off. Set *SDR to HDR*
  to On in the add-on's settings while your desktop's HDR is on. Kodi's menus and subtitles get very bright then; that is how Kodi
  shows every HDR film there.
- **With X11**: Kodi can't show HDR. The setting is grey there, and wherever else Kodi sees no HDR screen.

On Windows the add-on has no *SDR to HDR* of its own: PushMPC's counts, Auto, On and Off, as in MPC-HC. Where the Vulkan engine runs
there, a film goes back to ordinary pictures within seconds when Windows HDR is switched off while it plays; switched on, it counts
from the next film. On Linux only the add-on's
own switches it on where Auto wouldn't, and Off in PushMPC's own settings counts there too. Setting it to Off
works within seconds while a film plays; On counts from the next film. *HDR boost*, *Limit bright scenes* and
*Peak brightness* count here too, but for RTX Video HDR, which knows the peak brightness alone. HDR costs a little time for each
picture: the added pictures make room for it, and Auto leaves it out, or ends it once while the film plays, only where not even the
film's own pictures would keep up. The log says so, and on Windows PushMPC's window too. On stays, whatever it takes. While a film is shown in HDR,
*Grain removal* takes the grain out as always; *Restore grain* puts it back, but not with NVIDIA's own engine.

**HDR video on an SDR display.** MPC Video Renderer converts it to fit your screen. In MPC-HC, PushMPC passes on
how bright each scene is (from HDR10+ or Dolby Vision), so the conversion follows each scene. In mpv 0.39 and newer, PushMPC
reads each video's colour (SDR, HDR10 or HLG) from its very first frame.

**Scene cuts.** At a hard cut, frame generation would blend two shots into a smear. PushMPC spots nearly all cuts and lets
the new shot start on its own frame. Some are still missed, above all between two shots that look alike or are both very
dark; there a mixed frame shows for a moment. Fast pans, zooms, small flashes and fades are left alone. When the light changes
suddenly across a picture that is otherwise still (a flash to white, a blackout), the old frame is held and then the
new one shown, instead of a blend. When the camera or the picture moves, new frames keep coming through changes of
brightness, so the motion stays smooth. A single bright frame (a camera flash, lightning, an anime impact frame) gets new
frames made through it, so the motion keeps going. When the light jumps suddenly and the picture stays much the same
(a scene a little brighter or darker), new frames are made through that too. Where much of the picture changes with the
light, PushMPC takes it for a new shot and switches in one step, as at a cut. So fewer cuts get mixed, but now and then
a change of light within one shot jumps once. With **Flash protection** turned on, such a jump switches in
one step, and a single bright
frame on a picture that is otherwise still is shown as it is, never blended into the frames around it, and anime impact
frames are shown as drawn. When a film switches between
two picture shapes (for example a taller picture in some scenes), that change is treated like a cut too. Large effects
like fire or energy beams can still look a little torn with every method.

**When a film falls behind.** Auto gives something up only when frames really come late, not just when the graphics card
looks busy. What goes first is the order of your **Auto preset**. With both built-in presets the upscaling gets lighter
first, then de-banding goes, and only then does Auto add fewer frames, down to none if it has to. *Prefer visuals* keeps
the anime upscaler to the very end, *Prefer smoothness* gives it up first. Where PushMPC can only change the number of
added frames, as in VLC on Linux, that goes down straight away. What was given up comes back by itself during the film,
after about 20 seconds with time to spare, and also when you jump or pause. If the added frames didn't hold, Auto waits
a minute before it tries them again, then two, four and eight minutes, and 16 at most; a picture step that didn't hold
waits five minutes each time.
What you set yourself stays: a frame rate you chose is never lowered.

**G-SYNC.** Auto reads whether variable refresh is on for the player and picks the frame rate to match. If
your NVIDIA display supports G-SYNC but it's off for your players, the settings page offers to turn it on. It only
changes the players' own profiles in the NVIDIA driver, keeps a backup, and uninstalling puts it back.

The PushMPC app has the same switch for every player on the PC, on the *Screen* page: **Turn on VRR for players**.

| Choice | What it does |
|---|---|
| Off (default) | changes nothing, and puts back what the switch changed before |
| On | uses what was tried on a real card: G-SYNC on NVIDIA |
| On, with Experimental | also Intel's setting for a program, FreeSync on AMD while a film plays (see below), and on AMD and Intel Windows 11's *Optimizations for windowed games* for the player. Not yet tried on a real card |

Restart the player after a change. Windows' setting helps only a player that still copies its picture to the screen. mpv,
VLC and MPC Video Renderer already show it the newer way.

**FreeSync on an AMD card (Experimental).** AMD's driver switches FreeSync for a whole screen, not for one program. With
*On, with Experimental*, FreeSync goes on for the screen that shows the film, for every program on it, while a player
with PushMPC plays there. A few seconds after the film, or when the window moves to another screen, it goes back to what
it was, so the next file of a playlist finds it on; with two films on one screen, when the last one ends. If the player
crashes, it still goes back. A screen that is unplugged during the film gets its old setting back when it is connected
again and a player with PushMPC is open or starts; after a restart of the PC AMD's driver has forgotten the change by
itself. A screen that has FreeSync on already is left alone, and so is a change you make in AMD Software during the
film. The screen may go dark for a moment at the switch. While the film plays, the app's box at the top says that
FreeSync is on for this screen, or that it could not be switched on; so do MPC-HC's status text (*Detailed*) and the
*Status* box of its PushMPC page. Nobody has tried this on an AMD card yet.

**Interlaced video and film in a TV signal.** PushMPC measures in the picture whether a video is interlaced (two
half-pictures from different moments in each frame) or film carried in a TV signal (2:3 pulldown), whatever the file
says about itself.

Interlaced video is turned into whole frames, one for each half-picture, and frame generation runs on those:

- **MPC-HC:** after the first second or two, once PushMPC has measured it, the player reopens the file. Its video decoder
  (LAV Video) then makes the whole frames, and PushMPC adds its own. The decoder's settings come back afterwards.
- **MPC-BE:** the same, but only with LAV Video as the decoder. With its own decoder, which Setup sets up, the video plays
  without PushMPC.
- **mpv** (also PushMPC's own mpv and, on Linux, your distribution's mpv with the built-in route Setup installs): with mpv's
  own deinterlacer. Your deinterlace setting comes back at the end of the file.
- **VLC:** with PushMPC's own deinterlacer. With hardware decoding kept on the GPU, PushMPC steps aside and VLC deinterlaces
  as before.
- **PotPlayer and Kodi:** PushMPC steps aside, and the video plays as it does without it.

Film in a TV signal is put back into its original 24 frames in mpv and VLC, exactly as it was filmed; if the film pattern
breaks (a video section, an edit), PushMPC deinterlaces from there. MPC-HC, MPC-BE, PotPlayer and Kodi show such a film
just as they do without PushMPC: no smoother motion, but no in-between frames made from half-mixed pictures either.

In a VapourSynth script you run yourself (for example with vspipe to save a video), both pass through unchanged. A fixed
frame generation setting keeps the frame rate it gives: 4x on 30 interlaced frames a second is still 120 frames a second.

**Picture and sound stay in sync.** Every frame, real or generated, keeps its own timestamp. After a seek, the first
generated frame appears in about 1/20 of a second.

## Colour vision assist

For eyes that mix up some colours. It moves those colours apart, so you can see differences in a film that you would otherwise miss.
Greys stay exactly as they are. It is off until you choose it: in PushMPC's window under *Screen*, *Colour vision assist (Experimental)*.

It is Experimental because we have only measured it: the colours move the way they should, but nobody with such eyes has tried it yet.
If you do, please [tell us](https://github.com/CptPakundo/PushMPC/issues) whether it helps, and with which choice.

**Which one is yours?** Play a scene with red and green in it, such as fruit, a football match or traffic lights, and try them in turn:

- **Green-weak**: red and green look alike, and reds look about as bright as others say. This is by far the most common, so start here.
- **Red-weak**: red and green look alike, and reds look dark, some of them nearly black.
- **Blue-weak**: blue and green look alike, or yellow and light grey do. This one is rare.

Keep the one that tells more things apart. *Assist strength* says how far the colours move: at 100 % you see the most differences, with
less the film stays closer to its own colours. A change shows within a few seconds while a film plays.

Good to know:

- Everybody who watches with you sees the changed colours. With Green-weak and Red-weak faces look a little pinker, for example.
- It works in MPC-HC and MPC-BE, mpv, IINA, Kodi, VLC with PushMPC's video output, and PushMPC Capture, on Windows, on Linux and on
  a Mac, whichever of PushMPC's engines makes the pictures. Nobody has seen it on a Mac or on Windows on Arm yet.
- Subtitles and the player's own menus keep their colours. Only in PushMPC Capture they change with the film, because they are part
  of the picture it captures.
- PushMPC Capture on Windows leaves the colours to PushFPS, which does the capturing. It has a formula of its own, so they should come
  out a little different there; we haven't tried it yet. A change shows when you next start PushMPC Capture.
- HDR10+ and Dolby Vision films play as HDR10 while it is on. Kodi plays Dolby Vision films by itself, without the assist, and so does
  mpv where it uses VapourSynth. Outside PushMPC's main engine for Windows, films with Dolby Vision's own colours (profile 5, which
  some streaming services use) play without it in mpv and IINA.
- A video you save with mpv, or with a VapourSynth script of your own, keeps its colours.
- Only you switch it on, so it stays on. If your PC has little time for it, added frames give way first. Outside PushMPC's main engine
  for Windows, Auto's enlarging and Auto's HDR give way too, and if not even the film's own pictures keep up, PushMPC's window says
  that your PC is too slow for both and that switching it off helps. PushMPC Capture, and VLC on Linux and on a Mac, don't count the
  time it takes, so there nothing gives way for it.

## Updates

On Windows, the **About** tab of the settings page shows the update status. **Check for updates** checks now;
**Automatic updates** lets PushMPC check at most once a day; **Channel** picks Stable or Beta. The app has the same on its
*Updates and help* page.

The check comes with every player PushMPC works in: MPC-HC, MPC-BE, PotPlayer, mpv and the players built on it, VLC, Kodi
and Plex. It starts a little after the video does, so it never delays the start. Opening the app checks too. PushMPC asks
GitHub for its own newer version, and the makers' sites for newer versions of the parts it uses. Nothing about you or your
videos is sent.

Updates download only what changed, are checked against the release's signature, and install when no player is using
PushMPC. Some parts are tested on your graphics card first. That begins only while no other program is using the card and
stops when one starts to; until then the parts you have go on working. If they have waited for a week, the app says so and
offers to try them now. Setup finishes either way and tells you when a test is still to come. If you close the player
before a download has finished, it carries on the next time.

While automatic updates are on, PushMPC also looks when you sign in whether an update is waiting, and installs it then if
it can. One that waits for the graphics card is tried again when a player closes, when you sign in, and when Windows says
that nobody is using the PC. With automatic updates off, nothing of PushMPC runs at those moments, except while something
you asked for yourself, such as an update, still waits for the graphics card. The previous version is kept: if a new one fails to load, PushMPC goes back to it by itself.

Capture mode doesn't check for updates. If you use nothing else, open the app now and then, run a newer PushMPC-Setup.exe,
or use Settings > Apps > PushMPC > Modify > Update. On Linux and on a Mac, PushMPC never looks for updates by itself. On
Linux, download the new release and run `sh setup.sh` again. On a Mac: `brew upgrade pushmpc`, then
`pushmpc-setup install`.

## Repair and uninstall

- **Repair, update or uninstall on Windows:** Settings > Apps > Installed apps > PushMPC > Modify, or Uninstall.
  Uninstalling removes PushMPC and puts back what it changed: the players' settings, MPC Video Renderer's HDR settings
  (its display brightness stays as your current display set it), SVP's filter (if PushMPC had switched it off),
  the players' variable refresh settings, and Plex's files. Your logs stay in `%LOCALAPPDATA%\PushMPC\logs`.
- **Uninstall on Linux:** `sh ~/.local/share/pushmpc/setup.sh uninstall`.
- **Uninstall on a Mac:** `pushmpc-setup uninstall`, then `brew uninstall pushmpc`.

## Troubleshooting

**The video plays, but nothing changes.** The settings page's "Now:" lines and status say why PushMPC is resting. The
usual reasons:

- another video renderer than MPC Video Renderer is in use;
- the decoder is in a "native" hardware mode: choose a copy-back mode;
- it is film carried in a TV signal, or interlaced video in a player where PushMPC can't make whole frames of it (see
  [HDR, scene cuts and G-SYNC](#hdr-scene-cuts-and-g-sync), *Interlaced video*);
- the player was installed after PushMPC: run Setup again.

If a frame generation method doesn't start on your card, PushMPC moves on to the next one and says so.

**Copy diagnostics.** About > Copy diagnostics puts a report (versions, graphics card, displays, settings, recent log)
on the clipboard and saves it in the logs folder. Your user name, folders and video file names are removed. Paste it
into a [bug report](https://github.com/CptPakundo/PushMPC/issues).

**Logs.** Windows: `%LOCALAPPDATA%\PushMPC\logs` (Setup's log is `setup.log` there). Linux: `~/.local/state/pushmpc/logs`, and Setup's notes in
`~/.local/share/pushmpc`.

**Stuttering.** Check that your display runs at its full refresh rate, and close other heavy GPU programs. Auto steps
down when your card can't keep up, so a lower multiplier than you expected usually means it's working as intended.
The "Now:" line says where it stopped.

**SmartScreen.** "Windows protected your PC" appears because Setup isn't code-signed yet. Click **More info**, then
**Run anyway**.
