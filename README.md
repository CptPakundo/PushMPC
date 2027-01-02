<div align="center">

<img src="assets/logo/pushmpc-logo-1-clapper-push.svg" width="112" height="112" alt="">

# PushMPC

**Smoother, sharper video in the player you already use.**<br>
PushMPC brings frame generation and upscaling to MPC-HC, mpv, VLC, Kodi, Plex and more,
and sets itself up for your graphics card and display.

<p>
<a href="https://github.com/CptPakundo/PushMPC/releases/latest/download/PushMPC-Setup.exe"><img alt="Download for Windows" src="https://img.shields.io/badge/Download_for_Windows-8EF02E?style=for-the-badge&logo=windows&logoColor=0D1A04&labelColor=8EF02E"></a>
<a href="https://github.com/CptPakundo/PushMPC/releases/latest"><img alt="Download for Linux" src="https://img.shields.io/badge/Download_for_Linux-8EF02E?style=for-the-badge&logo=linux&logoColor=0D1A04&labelColor=8EF02E"></a>
</p>

<p>
<a href="https://github.com/CptPakundo/PushMPC/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/CptPakundo/PushMPC?color=444&label=release"></a>
<a href="LICENSE"><img alt="Licence: GPL-3.0" src="https://img.shields.io/github/license/CptPakundo/PushMPC?color=444"></a>
</p>

</div>

## What you get

- **Smoother motion.** New frames in between the video's own, up to 16x: one frame of the video becomes sixteen, so a
  24 fps film fills a 120 Hz or 240 Hz screen. How far it goes depends on your graphics card.
- **Clean scene cuts.** A new shot nearly always starts on its own frame instead of a smeared blend. A sudden change
  of light across a still picture (a flash to white, a blackout) switches cleanly too. Moving pictures stay smooth through most changes
  of brightness; where the light jumps so much that it could be another shot, the picture switches in one step.
- **Steady logos.** Channel logos, scoreboards, tickers and other graphics that stay put on screen stay sharp and still
  while the picture behind them moves, instead of wobbling in the smoothed frames.
- **A sharper picture.** Video is upscaled to your screen with RTX Video Super Resolution, FSR or NIS.
- **DLSS 5 Neural Rendering, if you want it (Windows only).** On GeForce RTX cards, and on Radeon RX 7000 and 9000 through community
  builds, Neural Rendering uses AI to add detail and texture. It changes the look of the picture rather than restoring
  the original, and it needs a lot of GPU power, so it stays off until you turn it on (the general Auto never does). Pick
  Subtle, Balanced, Transformative or Maximum and it decides by what is on screen, or Custom with the strength you choose.
- **HDR done right.** HDR10, HDR10+ and HLG stay HDR (in MPC-HC also Dolby Vision: profiles 7 and 8, and profile 5
  converted to HDR10). HDR10+ and Dolby Vision films are sent to your screen as HDR10, unless Windows itself runs the
  screen in Dolby Vision (not seen on a screen yet). On an SDR display, HDR video is converted to fit your screen.
- **Ordinary video in HDR.** While HDR is on in Windows, PushMPC shows ordinary (SDR) video in HDR as well, by itself, in
  MPC-HC, MPC-BE, mpv, VLC and Kodi 22. One setting turns it off. On Linux (mpv and Kodi 22) and on a Mac (VLC) it is a
  [preview](docs/user-guide.md#hdr-scene-cuts-and-g-sync).
- **Less film grain, if you want that.** Grain removal takes the grain out of a film. It is off until you turn it on.
- **Made for animation.** PushMPC tells cartoons and anime from live action by looking at the picture itself, on Windows, on
  Linux and on a Mac. On Windows (MPC-HC, MPC-BE, mpv, VLC and Kodi) it then protects what matters in them: signs and
  credits drawn into the picture stay steady while the camera pans. On video taller than DVD size, Auto can use an anime upscaler for them in place of the
  graphics driver's Super Resolution, and you can always switch it on yourself (tested with 1080p video). If it would cost
  added frames, Prefer visuals keeps the anime upscaler and Prefer smoothness keeps the frames.
- **Colour vision assist (Experimental).** For eyes that mix up red and green, or blue and yellow: it moves those colours
  apart in MPC-HC, MPC-BE, mpv, IINA, VLC, Kodi and PushMPC Capture, on Windows, on Linux and on a Mac. Off until you
  turn it on; nobody with such eyes has tried it yet, and nobody has seen it on a Mac yet.
- **No fiddling.** Auto picks every setting for your graphics card and screen, and keeps adjusting while you watch.
  One choice, **Auto preset**, says whether the best picture (Prefer visuals, the default) or the most frames
  (Prefer smoothness) comes first. You can still change anything.
- **Your player stays your player.** PushMPC plugs into it, and uninstalling puts its settings back the way they were.

## Players

| Player | Windows | Linux | Mac |
|---|:-:|:-:|:-:|
| MPC-HC | ✅ | – | – |
| MPC-BE | 🧪 | – | – |
| PotPlayer | 🧪 | – | – |
| mpv | ✅ | ✅ | 🧪 |
| PushMPC's own mpv, ready to use (on Linux one file, an AppImage) | ✅ | ✅ | – |
| mpv.net | 🧪 | – | – |
| MPC-QT | 🧪 | 🧪 | – |
| SMPlayer | 🧪 | 🧪 | – |
| Celluloid (your distribution's), Haruna | – | 🧪 | – |
| IINA | – | – | 🧪 |
| VLC 3 | ✅ | ✅ | 🧪 |
| Kodi 21 and 22 | ✅ | ✅ | 🧪 |
| Plex (Plex for Windows, Plex HTPC, Plex for Mac; on Linux from Flathub or Snap) | 🧪 | 🧪 | 🧪 |
| Jellyfin Desktop | 🧪 | 🧪 | 🧪 |
| Jellyfin MPV Shim | 🧪 | 🧪 | 🧪 |
| Plex MPV Shim | 🧪 | 🧪 | 🧪 |
| Stremio (on Windows 5.0.28 and newer; on Linux from Flathub) | 🧪 | 🧪 | 🧪 |
| Any other player (KMPlayer, GOM, Emby Theater, ...) through **capture mode** | 🧪 | 🧪 | 🧪 |

✅ Tested · 🧪 Preview: set up the same way and expected to work, not fully tested yet · – not available

Mac here means a Mac with one of Apple's chips (M1 or newer). On an Intel Mac you can have PushMPC's upscaling plug-in
for IINA, see [below](#mac). Kodi on a TV box (Android, LibreELEC and others) is a preview too: you install the add-on by
hand, see [Kodi on a TV box](docs/user-guide.md#kodi-on-a-tv-box).

Setup finds the players on your PC and sets up each one. MPC-HC has had the most testing, by hand on a GeForce RTX 50
card. mpv, VLC and Kodi are also tested automatically on Windows and Linux: test videos are played through PushMPC and
the frames that come out are counted (on test machines without a real graphics card). In Kodi, PushMPC takes links from
the web too, so far tried on Linux only: see [the user guide](docs/user-guide.md#links-from-the-web-in-kodi). The players marked 🧪 are set up
the same way, but have been tested much less.

**Capture mode** covers players PushMPC can't plug into. It shows the player's picture, made smoother, in a second
window. It is a little behind the sound, and copy-protected video (Netflix and the like) stays black, so a player from
the list above always looks better. On Windows, Setup adds **PushMPC Capture** to the Start menu; on Linux, Setup adds
menu entries named "*Player* with PushMPC"; on a Mac, run `pushmpc-capture --player <app>` (macOS asks once for the
Screen Recording permission). See [capture mode](docs/user-guide.md#capture-mode).

## Graphics cards

PushMPC works on any graphics card that runs DirectX 12 (Windows) or Vulkan (Linux). What you get depends on the card:

| Graphics card | Smoother motion | Sharper picture |
|---|---|---|
| **GeForce RTX 50** | NVIDIA frame generation up to 16x | RTX Video Super Resolution |
| **GeForce RTX 40** 🧪 | NVIDIA frame generation up to 16x | RTX Video Super Resolution |
| **GeForce RTX 30 / 20** 🧪 | NVIDIA frame generation (RTX 30), DLSS frame generation (on RTX 20 through a community build, Experimental), PushFlow | RTX Video Super Resolution |
| **GeForce GTX 16 / 10** 🧪 | PushFlow, FSR | RTX Video Super Resolution (GTX 16) or NIS |
| **Radeon RX 5000 to 9000** 🧪 | PushFlow up to 16x, FSR, AMD Fluid Motion | FSR |
| **Intel Arc, Snapdragon X** 🧪 | PushFlow, FSR | FSR or NIS |

PushFlow is PushFPS's AI frame generation. It runs on graphics cards of every maker and can go up to 16x; AMD's FSR and Fluid
Motion double the frame rate. How many frames you really get depends on how fast your card is. If your card can run a
feature, you get it; Auto picks the best mix. On RTX 20
cards, DLSS frame generation comes from a community build: PushMPC tries it once and keeps it only if that first try
works, otherwise it uses PushFlow. In mpv, PushMPC can also run the VFG High model, a community port of NVIDIA's frame
generation model, where its files are installed; Auto picks it only when its measurement shows it keeps up. Both are Experimental:
built in, but not yet confirmed on the hardware they are for. So far
PushMPC has been tried by hand only on a GeForce RTX 50 card, on Windows. The cards marked 🧪 are a preview: Auto
checks what your card runs well and picks from that, but PushMPC hasn't been tried on such a card yet. On Linux, RTX
cards use NVIDIA's frame generation and Super Resolution when the driver offers them, and other cards get PushFlow or
PushMPC's own engine; on Linux every card is a preview for now.

## Install

### Windows

1. Download **[PushMPC-Setup.exe](https://github.com/CptPakundo/PushMPC/releases/latest/download/PushMPC-Setup.exe)**
   and run it.
2. If Windows says "Windows protected your PC", click **More info**, then **Run anyway**. (Setup isn't code-signed
   yet.)
3. Click through the pages. Setup sets up every player it finds and downloads what your graphics card needs
   (between 700 MB and 1.2 GB the first time). Files an installed PushFPS or Veyra already has are not downloaded again.
   The last page offers to open the PushMPC app; later you find it in the Start menu.

PushMPC itself needs no administrator rights. Windows asks for permission only when Setup changes a player that is
installed for all users: Plex, and mpv.net, MPC-QT, Stremio or Jellyfin Desktop when they are in Program Files (if you
say no, those players still get PushMPC, just not its fastest route). After such a player updates itself, Windows may
ask again the next time a player with PushMPC starts. PushMPC is tested on Windows 11; Windows 10 should work too.

### Linux

1. Download `pushmpc-linux-x86_64-<version>.tar.gz` (or `aarch64` for ARM) from the
   [latest release](https://github.com/CptPakundo/PushMPC/releases/latest).
2. Unpack it and run Setup from the folder:

   ```sh
   tar xf pushmpc-linux-x86_64-*.tar.gz
   cd pushmpc-linux-x86_64-*/
   sh setup.sh
   ```

Setup installs for your user only and sets up every player it finds. It asks at most three questions: whether to install
mpv from Flathub (Ubuntu and Debian need it), on NVIDIA cards whether to accept NVIDIA's licence for their video effects,
and on KDE Plasma whether your players may use variable refresh in a window too. VLC and the Kodi add-on are part of both
downloads. The PushMPC app is in your desktop's menu afterwards.

### Mac

Preview, for Macs with one of Apple's chips (M1 or newer): mpv, IINA, VLC, Kodi, Plex (Plex for Mac and Plex HTPC),
Stremio, Jellyfin Desktop and capture mode. You also need [Homebrew](https://brew.sh). In Terminal:

```sh
brew tap CptPakundo/pushmpc https://github.com/CptPakundo/PushMPC
brew install CptPakundo/pushmpc/pushmpc
pushmpc-setup install
```

The PushMPC app is then in the Applications folder inside your home folder. To remove everything: `pushmpc-setup uninstall`,
then `brew uninstall pushmpc`. More in the [user guide](docs/user-guide.md#installing-on-a-mac).

**On an Intel Mac** you can have one part of PushMPC, its upscaling plug-in for IINA: download
`PushMPC-<version>.iinaplgz` from the [latest release](https://github.com/CptPakundo/PushMPC/releases/latest) and open it
with IINA 1.4 or newer. It sharpens the picture and evens out the motion, but makes no extra frames.

## Use

Just open a video in your player. PushMPC switches on by itself.

- **On-screen info.** In MPC-HC, MPC-BE, PotPlayer, mpv, VLC and Kodi, a small line in the top-left corner shows what
  PushMPC is doing for the first few seconds, for example `PushMPC · 4x High · VSR 4 · 96 fps · VRR`.
- **The PushMPC app.** Every setting in one place, for all your players: the Auto preset, your own presets, the picture,
  the on-screen info and the optional parts. You open it from the Start menu on Windows, from your desktop's menu on Linux
  and from the Applications folder in your home folder on a Mac. On Linux and on a Mac the app is a preview: it starts and
  reads your settings in our automatic tests, but nobody has used it there by hand yet.
- **Settings in the player.** In MPC-HC and MPC-BE: **Play > Filters > PushMPC Filter**. In Kodi: the PushMPC add-on's settings. In
  VLC: **Tools > Preferences > All > Video > Filters > PushMPC**. Everything starts on Auto. On the MPC-HC and MPC-BE
  page, the first row, **Auto preset**, is Prefer visuals (the default) or Prefer smoothness; on Windows every other
  player (VLC and Kodi too) follows that choice. In mpv it is `auto_preset=visuals` or `smoothness` (see
  [mpv](docs/players-mpv.md#settings)). On Linux and on a Mac you make the choice in the app or with
  `AutoPreset=visuals` or `smoothness` in `settings.ini`. There it matters where Auto has to weigh upscaling against
  added frames: with NVIDIA's frame generation on Linux, in Kodi, in capture mode and in mpv through VapourSynth. In VLC
  there, and with Apple's own engine on a Mac, both choices give you the same.
- **Plex, mpv and the others** use Auto with the same rules and need nothing from you. On Windows they follow the
  settings you make in the app or on MPC-HC's settings page; on Linux and on a Mac, settings live in
  `~/.config/pushmpc/settings.ini` (for example `Smoother=Auto` for frame generation; `Off` and `2` to `16` work too).

The [user guide](docs/user-guide.md) explains every setting.

## Troubleshooting and FAQ

<details><summary><b>Nothing seems to change in my player.</b></summary>

Open the settings page (MPC-HC: Play > Filters > PushMPC Filter). Its "Now:" lines say what PushMPC is doing, or why
it is resting: for example another video renderer, film carried in a TV signal, or a hardware decoder mode that leaves no room for
PushMPC. In PotPlayer, choose MPC Video Renderer and a "copy-back" decoder (see the
[user guide](docs/user-guide.md#potplayer)). After installing a new player, run Setup again so it sets that one up too.
</details>

<details><summary><b>Do I need an HDR display?</b></summary>

No. On an SDR display you get smoother motion and upscaling, and HDR video is converted to fit your screen. PushMPC
keeps HDR10, HDR10+ and HLG in HDR (HDR10+ films are sent to your screen as HDR10), and in MPC-HC also Dolby Vision
(profiles 7 and 8, and profile 5 converted to HDR10). Dolby Vision films reach the screen as HDR10 too, unless Windows itself runs your
monitor in Dolby Vision, as it does with monitors certified for it (not seen on a screen yet); the status text in MPC-HC says which it is. MPC Video Renderer uses the Dolby Vision data only with its "prefer Dolby Vision" option on; otherwise it
shows the HDR10 picture, as plain MPC-HC does. In mpv 0.39 and newer,
PushMPC reads each video's colour (SDR, HDR10 or HLG) from its very first frame, so HDR is recognised from the start.
</details>

<details><summary><b>G-SYNC and VRR</b></summary>

PushMPC reads whether G-SYNC is on for your player and chooses the frame rate to match. While you watch, Auto gives
something up only when frames really come late, in the order your Auto preset sets: with both built-in presets the
upscaling gets lighter first, where the player lets PushMPC change it, and the number of added frames goes down after
that. What it gave up comes back by itself after about 20 seconds with time to spare, and also when you jump or pause.
If the added frames didn't hold, Auto waits a minute before it tries them again, and twice as long after each further
try, 16 minutes at most. A number of frames you chose yourself stays. If your screen
supports variable refresh but it is off for your players, the MPC settings page and the PushMPC app (*Turn on VRR
for players*) can switch it on, and uninstalling puts everything back. On NVIDIA that is G-SYNC in the players' own
driver profiles, for the players alone. On Intel and AMD it is Experimental (not yet tried on a real card). AMD has no
such setting for one program, so there FreeSync goes on for the whole screen that shows the film, for every program on
it, and back to what it was when the film ends.
</details>

<details><summary><b>The sound is early in capture mode.</b></summary>

Capture mode shows the picture about 1/20 of a second after the player. Set your player's audio delay to about
+80 ms (KMPlayer and GOM: audio settings; VLC: Tools > Track Synchronization). This only affects capture mode; every other player keeps picture and sound in sync.
</details>

<details><summary><b>How do I uninstall?</b></summary>

- **Windows:** Settings > Apps > Installed apps > PushMPC > Uninstall.
- **Linux:** `sh ~/.local/share/pushmpc/setup.sh uninstall`
- **Mac:** `pushmpc-setup uninstall`, then `brew uninstall pushmpc`.

Your players' settings go back to how they were before PushMPC.
</details>

<details><summary><b>Where are the logs?</b></summary>

- **Windows:** `%LOCALAPPDATA%\PushMPC\logs` (paste that into the Explorer address bar). The settings page's About tab
  opens the folder, and **Copy diagnostics** puts a report on the clipboard with your user name, folders and file
  names removed. Attach it to a bug report.
- **Linux:** `~/.local/state/pushmpc/logs`. Setup keeps its notes in `~/.local/share/pushmpc`.
- **Mac:** `~/Library/Logs/PushMPC`.
</details>

<details><summary><b>Does it send anything over the internet?</b></summary>

Nothing about you or what you watch, and there is no tracking of any kind. PushMPC goes online only to fetch its own
parts:

- **When you run Setup.** It downloads what your graphics card and your players need, from GitHub and the makers' own
  download sites.
- **To look for updates, on Windows, at most once a day:** shortly after a video starts in a player with PushMPC, whichever
  player that is, or when you open the PushMPC app. It asks GitHub for a newer PushMPC and the makers' sites for newer
  parts. After an update, parts that belong to it may still be fetched when a player starts or when you sign in.
- **When you ask for it,** for example with **Check now** or by installing a player from the app.

You can switch automatic updates off in the app (*Updates and help*) or on the settings page's About tab. On Linux and on
a Mac, PushMPC never looks for updates by itself.
</details>

<details><summary><b>How do updates work?</b></summary>

On Windows, PushMPC updates itself, whichever of your players you use: it checks at most once a day, while you watch or
when you open the app, downloads only what changed, and installs it when no player is using it. A new version is tested on
your graphics card first, and waits with that until no other program is using the card. If a new version doesn't
work, it goes back to the previous one by itself. (Capture mode doesn't check; open the app now and then if you use
nothing else.) To update right away, press **Check now** in the app or run the newest PushMPC-Setup.exe. To update on
Linux, download the new release and run `sh setup.sh` again. On a Mac: `brew upgrade pushmpc`, then `pushmpc-setup install`.
</details>

<details><summary><b>Do I need PushFPS or SVP?</b></summary>

No. PushMPC brings everything it needs. If an installed PushFPS or Veyra has exactly the runtime files PushMPC uses
(the same Veyra runtime version), Setup takes them from there and skips the download; otherwise it downloads them.
PushMPC leaves SVP's own mpv alone. If SVP's filter is on in MPC-HC, Setup switches it off so the two don't stack, and
uninstalling turns it back on.
</details>

## Known limits

- **mpv older than 0.39:** the first few frames of each video play without PushMPC. From mpv 0.39 on, PushMPC
  starts with the very first frame.
- **Saving a video with mpv** (`mpv --o=...`): mpv ignores your `mpv.conf` when it saves, so add
  `--include=<path to your mpv.conf>` to the command to use PushMPC.
- **Interlaced video** (TV recordings, many DVDs): in MPC-HC, mpv and VLC, PushMPC makes whole frames of it and adds its
  own to them. MPC-BE does that only with LAV Video as its decoder. In PotPlayer, Kodi, and VLC with hardware decoding kept
  on the GPU, it plays without PushMPC.
- **The end of a cartoon or anime in VLC on Windows:** about the last half second may not be shown, because VLC doesn't
  tell PushMPC that the film is over.
- **A short start:** in MPC-HC the video plays as usual for a short while first, then smooth motion joins in.
- **Pans in video made from 24 fps:** when a 24 fps video (such as some anime) was turned into 29.97 fps by repeating
  frames, a camera pan can show a brief stop or move unevenly.
- **Animation protection:** while it is on (Auto turns it on for drawn animation), parts of a new drawing can
  sometimes look slightly changed.

More in the [changelog](CHANGELOG.md).

## Credits

PushMPC stands on the work of others:

- **[Veyra](https://github.com/Likely7/Veyra-NRVideo)** by Likely7: the video engine at PushMPC's heart, with PushMPC
  changes, FFmpeg and several community parts (GPL-3.0). Setup downloads them from Veyra's own release.
- **[PushFPS](https://github.com/DosukaSOL/PushFPS)** by DosukaSOL: PushFlow frame generation, PushFPS's own versions of HUD
  Lock (steady logos) and NIS sharpening that the engine carries next to Veyra's, and capture mode (GPL-3.0).
- **[MPC-HC](https://github.com/clsid2/mpc-hc)**, **[MPC Video Renderer](https://github.com/Aleksoid1978/VideoRenderer)**,
  **[LAV Filters](https://github.com/Nevcairiel/LAVFilters)**, **[mpv](https://mpv.io)**, **[VLC](https://www.videolan.org)**,
  **[Kodi](https://kodi.tv)** and **[VapourSynth](https://www.vapoursynth.com)**: the players and tools PushMPC plugs
  into.
- **[FFmpeg](https://ffmpeg.org)**, **[ONNX Runtime](https://onnxruntime.ai)**, **[ncnn](https://github.com/Tencent/ncnn)**,
  the RIFE models, **NVIDIA Image Scaling**, **AMD FidelityFX**, **Intel XeSS**, **HelixSR**, and the community's DLSS
  frame generation ports for older GeForce cards.
- The anime upscaling models **ArtCNN**, **CuNNy** and **AnimeSR**, and OpenAI's **CLIP** image model.

PushMPC was written with the help of AI (Claude, by Anthropic).

## Licence

PushMPC is free software under the [GPL-3.0-or-later](LICENSE). The NVIDIA and AMD runtimes keep their own licences:
PushMPC doesn't ship them, Setup downloads them. Details: [licences](docs/licences.md).

---

Developers: see [building PushMPC](docs/building.md) for how to build it, how Setup works and how releases are made.
