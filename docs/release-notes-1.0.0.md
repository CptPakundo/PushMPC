The first release of **PushMPC**: smoother, sharper video in the player you already use. PushMPC brings PushFPS's frame
generation and upscaling to MPC-HC, MPC-BE, PotPlayer, mpv, VLC, Kodi, Plex, Jellyfin, Stremio and more, and sets
itself up for your graphics card and display.

Engine: Veyra 2.2.4 with PushMPC changes (it carries the frame generation and sharpening parts of PushFPS 4.7.1).

## Highlights

- **Smoother motion**, up to 16x on GeForce RTX 50 and 40 cards, so a 24 fps film fills a 120 Hz or 240 Hz screen. On a
  GeForce RTX 5090, MPC-HC played a 1080p film at 10x (240 fps, with Prefer smoothness) on a 4K 240 Hz screen without
  dropping a frame.
- **Quick start:** in MPC-HC the video starts playing as usual, and smooth motion joins in after a short start, even
  for the first video after starting the player. On GeForce cards the first seconds are upscaled with NVIDIA Image
  Scaling; RTX Video Super Resolution takes over a little later, without a pause.
- **Clean scene cuts:** a new shot starts on its own frame, never a smeared blend. A sudden change of light across a
  still picture (a flash to white, a blackout) is held and then switched, while moving pictures stay smooth through
  changes of brightness, also when the light jumps within the same shot. With Flash protection turned on (it is off by
  default), a camera flash or lightning on a still picture, and an impact frame in anime, is shown as it is, never
  blended.
- **Pop-in protection for anime** (on by default): smears and things that pop into view from nowhere are shown as
  drawn instead of being morphed into a blur, while the rest of the picture stays smooth.
- **Steady logos:** channel logos, scoreboards, tickers and other graphics that stay put stay sharp and still while the
  picture behind them moves. It is on by itself (Auto) and only steps in when it finds such a graphic, in every player.
- **A sharper picture** with RTX Video Super Resolution, FSR or NIS, and de-banding for low-quality video with the same
  fine grain every time a scene plays.
- **DLSS 5 Neural Rendering, if you want it (Windows only):** on GeForce RTX cards, and on Radeon RX 7000 and 9000 through community
  builds, AI adds detail and texture. It changes the look of the picture and needs a lot of GPU power, so it is off
  until you turn it on, and the general Auto never turns it on. It has its own setting: Off, Subtle, Balanced,
  Transformative, Maximum or Custom. With the four named choices it decides by what is on screen (on hand-drawn
  animation only Maximum keeps it on); Custom runs it with the strength you choose (Light, Medium or Strong).
- **HDR done right:** HDR10, HDR10+ and HLG stay HDR (in MPC-HC also Dolby Vision: profiles 7 and 8, and profile 5
  converted to HDR10 frame by frame). MPC Video Renderer uses the Dolby Vision data only when its "prefer Dolby
  Vision" option is on; otherwise it shows the HDR10 picture, as plain MPC-HC does. On an SDR display, HDR video is
  converted to fit your screen, and in MPC-HC the HDR10+ and Dolby Vision scene brightness guides it. In mpv 0.39 and newer, PushMPC reads each video's colour (SDR,
  HDR10 or HLG) from its very first frame. On Linux, mpv 0.41 and newer shows ordinary video in HDR while your Wayland desktop's HDR is on, on any
  graphics card with Vulkan, or with RTX Video HDR on an NVIDIA RTX card; this is new, and nobody has judged it on an HDR screen or seen it on an
  NVIDIA card there yet.
- **Made for animation:** in MPC-HC, PushMPC tells cartoons and anime from live action by looking at the picture
  itself and protects what matters in them: signs and credits drawn into the picture stay steady while the camera
  pans. You can also switch on an anime upscaler for them (tested with 1080p video).
- **Auto** picks everything for your card and screen, including G-SYNC, and keeps adjusting while you watch.
- **You choose what comes first, with the Auto preset:** **Prefer visuals** (the default) puts the best picture first: the sharpest
  upscaling and the best frame generation quality, with as many extra frames as that leaves room for. **Prefer
  smoothness** puts the most frames first. Anything you set yourself wins, and a multiplier you choose stays. It is the
  first row on the settings page in MPC-HC and MPC-BE, and every other Windows player follows it; mpv takes
  `auto_preset=visuals` or `auto_preset=smoothness`. On Linux it works with NVIDIA cards; with other cards on Linux and
  on a Mac it isn't available yet.
- **Quicker seeks and changes:** RTX Video Super Resolution and the image model that tells animation from live
  action load once while your player is open and are reused after that, so changes while you watch and seeks in mpv
  no longer wait for them to load again.
- **One app for all settings (Windows):** the PushMPC app opens on an Overview that shows what is in effect and what you
  set yourself. Motion, upscaling, grain and colours, Neural Rendering, the screen, your players and updates each have a
  page of their own, and you can make your own Auto presets.
- **Every player at once:** Setup finds your players and sets up each one. Uninstalling puts them back as they were.

## What to download

| Your computer | Download |
|---|---|
| Windows 11 (Windows 10 should work too) | **PushMPC-Setup.exe**: run it and click through |
| Linux, 64-bit PC | **pushmpc-linux-x86_64-1.0.0.tar.gz**: unpack it and run `sh setup.sh` |
| Linux, ARM | **pushmpc-linux-aarch64-1.0.0.tar.gz**: the same (without VLC and the Kodi add-on) |
| Mac with one of Apple's chips, M1 or newer (preview) | no download: install with [Homebrew](https://brew.sh), see the [README](https://github.com/CptPakundo/PushMPC#mac) |
| Mac with an Intel processor | only the upscaling plug-in for IINA: **PushMPC-1.0.0.iinaplgz**, open it with IINA |

The other files are parts that Setup and the updater download by themselves: you don't need them.

Windows may say "Windows protected your PC" because Setup isn't code-signed yet. Click **More info**, then
**Run anyway**.

**Updates.** On Windows, PushMPC keeps itself up to date while you watch in MPC-HC, MPC-BE or PotPlayer: it checks at
most once a day during playback and installs the update when the player is closed. mpv, VLC, Kodi, Plex and the other
players don't check by themselves: to update them, run the newest PushMPC-Setup.exe (or Settings > Apps > PushMPC >
Modify > Update). On Linux, run the new release's `setup.sh`; on a Mac, `brew upgrade pushmpc`, then
`pushmpc-setup install`.

## Known limits

- MPC-HC with a GeForce RTX 50 card has had the most testing, by hand. mpv, VLC and Kodi on Windows and Linux are also
  tested automatically: test videos are played through PushMPC and the frames that come out are counted, on test
  machines without a real graphics card. The other players, every other graphics card and the Mac are a preview: set
  up the same way, but not fully tested yet. The [README](https://github.com/CptPakundo/PushMPC#players) marks them
  with 🧪.
- Interlaced video: in mpv and VLC, PushMPC deinterlaces it (and puts film carried in a TV signal back into its
  24 frames) before making it smoother, in PushMPC's own mpv and your Linux distribution's mpv too. In MPC-HC,
  MPC-BE, PotPlayer, Kodi, and VLC with hardware decoding kept on the GPU, it plays without PushMPC. The same goes for
  film carried in a TV signal in MPC-HC, MPC-BE, PotPlayer and Kodi: PushMPC recognises it and lets the player show it
  as usual. When saving a video with mpv (`--o`), PushMPC does not recognise it; in a VapourSynth script of your own
  (vspipe), interlaced video and film in a TV signal pass through unchanged.
- Capture mode (for players PushMPC can't plug into) is a preview. It is a little behind the sound and can't show
  copy-protected video.
- Mac support is a preview.
- Mac noise reduction (off by default) is Experimental: it hasn't run on a real Mac yet.
- Experimental, not yet confirmed on the hardware it is for: DLSS frame generation on RTX 20 (a community build,
  kept only if its first try works), the VFG High model (community port; Auto picks it only when its measurement
  shows it keeps up), and on RTX 40 the faster Low model a late frame can use at High.
- Steady logos is Auto on a Mac and with NVIDIA cards on Linux too, but hasn't been tried on that hardware yet.
- In mpv older than 0.39, the first few frames of each video play without PushMPC.
- When saving a video with mpv (`mpv --o=...`), mpv ignores your `mpv.conf`: add `--include=<path to your mpv.conf>`
  to the command to use PushMPC.
- In MPC-HC the video plays as usual for a short while first, then smooth motion joins in.
- When a 24 fps video (such as some anime) was turned into 29.97 fps by repeating frames, a camera pan can show a
  brief stop or move unevenly.
- While Animation protection is on (Auto turns it on for drawn animation), parts of a new drawing can sometimes look
  slightly changed.

How to use it, settings and troubleshooting: see the
[README](https://github.com/CptPakundo/PushMPC#readme) and the
[user guide](https://github.com/CptPakundo/PushMPC/blob/main/docs/user-guide.md). What's inside:
[changelog](https://github.com/CptPakundo/PushMPC/blob/main/CHANGELOG.md).
