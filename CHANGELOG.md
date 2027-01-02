# Changelog

What changed in each PushMPC release.

## 1.0.0

First release. PushMPC brings frame generation and upscaling into the video players people already use, and
sets itself up for your graphics card and display.

### Players

- **Windows:** MPC-HC, mpv, VLC 3 and Kodi 21 and 22 (its own add-on). As a preview (set up the same way, not fully
  tested yet): MPC-BE, PotPlayer, mpv.net, MPC-QT, SMPlayer, Plex for Windows and Plex HTPC, Jellyfin Desktop, the
  Jellyfin and Plex MPV Shims, and Stremio 5.0.28 and newer.
- **PushMPC's own mpv**, with PushMPC built in: for Windows a box in Setup, for 64-bit Linux PCs one file to download (an AppImage).
- **Capture mode** (preview) for every other Windows player (KMPlayer, GOM Player, Emby Theater and more).
- **Linux:** mpv (your distribution's or Flathub's), VLC 3 and Kodi with its add-on, on x86_64 and ARM. As a preview:
  Celluloid, Haruna, SMPlayer, MPC-QT, Plex from Flathub or Snap, Stremio from Flathub, Jellyfin Desktop and the MPV
  Shims.
- **Mac** with one of Apple's chips (preview, installed with Homebrew): mpv, IINA, VLC, Kodi, Plex for Mac and Plex HTPC,
  Stremio, Jellyfin Desktop and capture mode. An Intel Mac can have the upscaling plug-in for IINA.
- **Kodi on a TV box** (Android, LibreELEC and others; preview, not tried on a real device yet): the add-on as a zip for Kodi's
  *Install from zip file*.
- **Links from the web in Kodi**, live ones and HLS lists too: those you open yourself and those another add-on hands to Kodi's own
  player. What PushMPC can't play, Kodi plays by itself, and one switch in the add-on's settings turns it off for every link. So
  far tried in Kodi on Linux only. Protected video and what plays through InputStream Adaptive stay as they are.

### Picture

- Frame generation up to 16x with NVIDIA frame generation or with PushFlow (PushFPS's AI frame generation, which runs on
  graphics cards of every maker, a Radeon too). DLSS frame generation goes up to 6x, Intel's methods up to 4x; AMD's FSR and
  Fluid Motion and NVIDIA Optical Flow double the frame rate. Auto takes what your card runs best. On RTX 20 cards, DLSS frame
  generation comes from a community build (Experimental): PushMPC tries it once and keeps it only if that works.
- VFG High model (community port, Experimental): in mpv and the players on PushMPC's mpv route, NVIDIA's frame
  generation model can run where its files are installed; Auto picks it only when its measurement shows it keeps up.
- On Windows, Setup installs RIFE (its models and runtime) automatically.
- PushMPC measures compression damage in the picture and writes it to its log. It doesn't change any setting yet.
- A scene-cut guard for every method, so a new shot nearly always starts on its own frame. Sudden changes of the picture's
  shape are handled like cuts. A sudden change of light across a picture that is otherwise still (a flash to white, a blackout)
  is held and then switched, never blended; when the camera or the picture moves, new frames keep coming through
  changes of brightness, so the motion stays smooth.
- Upscaling to your screen with RTX Video Super Resolution, FSR or NIS, plus a deband pass for low-quality video, with
  the same fine grain every time a scene plays.
- An anime upscaler for cartoons and anime (ArtCNN, CuNNy and AnimeSR). Auto can use it on video taller than DVD size once the
  picture is measured as drawn, and you can pick it yourself.
- Ordinary video in HDR (SDR to HDR): by itself while Windows HDR is on, in MPC-HC, MPC-BE, mpv, VLC and Kodi 22, with PushMPC's
  own curve on any graphics card or with RTX Video HDR on an RTX card. A preview in mpv and Kodi 22 on Linux, and in VLC on a Mac,
  where it is off until you turn it on.
- Grain removal takes film grain out, and Restore grain can put it back after the picture is enlarged. Off until you turn it on.
- Colour vision assist (Experimental): moves apart the colours that eyes with a red, green or blue weakness mix up, in
  MPC-HC, MPC-BE, mpv, IINA, VLC, Kodi and PushMPC Capture, on Windows, on Linux and on a Mac. Off until you turn it on.
- DLSS 5 Neural Rendering on GeForce RTX cards, and on Radeon RX 7000 and 9000 through community builds: AI adds
  detail and texture. It changes the look of the picture and needs a lot of GPU power, so it is off unless you turn it on.
  It has its own setting: Off (the default), Subtle, Balanced, Transformative, Maximum or Custom. With the four named
  choices it decides by what is on screen: on hand-drawn animation only Maximum keeps it on (in MPC-HC and MPC-BE the
  switch-off waits for the next scene cut). Custom runs it with the strength you choose: Light, Medium or Strong. Settings
  imported from PushFPS keep their exact look.
- HDR10, HDR10+ and HLG stay HDR, and in MPC-HC Dolby Vision (profiles 7 and 8) keeps its Dolby Vision data;
  profile 5 is converted to HDR10 frame by frame. MPC Video Renderer uses the Dolby Vision data only when its "prefer
  Dolby Vision" option is on; otherwise it shows the HDR10 picture, as plain MPC-HC does. On an SDR display, HDR video
  is converted to fit your screen, and in MPC-HC the HDR10+ and Dolby Vision scene brightness guides it.
- When Windows runs your monitor in Dolby Vision, MPC-HC's status text says so. Not seen on a screen yet.
- Dolby Vision with an HLG picture (profile 8.4): the picture is turned into HDR10 and its Dolby Vision data is left out, because
  it would no longer fit.
- Colours: your own brightness, contrast, saturation and warmth. All four start at Unchanged.
- Motion source: choose what measures motion for new frames, upscaling and Neural Rendering. Auto follows your preset.
- Subtitle Hold keeps subtitles that are burned into the picture steady.
- Steady logos (HUD Lock): channel logos, scoreboards, tickers and other graphics that stay put are taken from the
  real frame in every smoothed frame, so they stay sharp and still while the picture behind them moves. Auto (the
  default) steps in only while it finds such a graphic over a moving picture; on video without one, the picture is
  exactly the same as with it off. In every player; not with Intel XeSS frame generation or Intel VPL frame
  interpolation, which make their frames outside PushMPC.
- Flash protection, in MPC-HC, MPC-BE, PotPlayer, VLC, Kodi and mpv on Windows: off by default, so new frames are made
  through flashes and through most sudden jumps of light within the same shot (where much of the picture changes with the
  light, it switches in one step, as at a scene cut). Turned on, a camera flash, lightning, an impact frame in
  anime or a single inserted frame is shown as it is, never blended into the frames around it, with every Animation
  setting, and a sudden jump of light switches in one step.
- Pop-in protection for cartoons and anime, in the same players: on by default. Smears and things that pop into view
  from nowhere are shown as drawn instead of being morphed into a blur, while the rest of the picture stays smooth. It is
  a setting of its own, so turning Flash protection off does not remove it.
- Protection for cartoons and anime (Animation), in the same players: with Animation on Auto (the default), it turns
  on once PushMPC measures a drawn picture. In hand-drawn animation, signs, captions and credits drawn into the picture
  then stay steady while the camera pans, and de-banding is tuned for drawn pictures. An extra pass that kept outlines
  as strong as in the drawing is off by default, because it smeared characters moving against the camera.
- Interlaced video (TV recordings, many DVDs and broadcasts) gets smooth motion too. PushMPC sees the combing in the
  picture itself (never trusting the file's labels), has it turned into whole frames, one per field, and then
  generates from those: in MPC-HC with the player's own LAV Video decoder (in MPC-BE only if you use LAV Video there), in mpv with
  mpv's deinterlacer, in VLC with PushMPC's own. In PotPlayer and Kodi, and in VLC with hardware decoding kept on the GPU,
  PushMPC steps aside.
- Film carried in a TV signal (2:3 pulldown) is put back into its original 24 frames in mpv and VLC, so nothing of the film is
  lost. MPC-HC, MPC-BE, PotPlayer and Kodi recognise it too and show it as they do without PushMPC, instead of in-between
  frames made from its half-mixed pictures.

### Auto

- Every setting picks itself for your graphics card, display, refresh rate (fixed or G-SYNC) and video, and
  keeps adjusting while you watch. It steps down rather than dropping frames.
- **Auto preset** chooses what comes first: **Prefer visuals** (the default) starts from the sharpest upscaling and
  the best frame generation quality and adds as many frames as that leaves room for; **Prefer smoothness** gives as
  many frames as your card and display allow, then picture quality with what is left. Anything you set yourself wins:
  a multiplier you choose stays, and Auto picks a quality that keeps up with it (with Prefer visuals, the best one
  that does). On Windows it is set on the MPC-HC and MPC-BE settings page and every player follows it (mpv also takes
  `auto_preset`). On Linux and on a Mac it is set in the app or as `AutoPreset` in `settings.ini`; it matters there with
  NVIDIA's frame generation on Linux, in Kodi, in capture mode and in mpv through VapourSynth.
- RTX Video Super Resolution and the image model that tells animation from live action load once while the player is
  open and are reused after that, so changes while you watch and seeks in mpv don't wait for them.
- A lighter profile on laptop battery.
- Quick start in MPC-HC: the picture appears sooner, and smooth motion joins in after a short start, even for the
  first video after starting the player. On GeForce cards the first seconds are upscaled with NVIDIA Image Scaling;
  RTX Video Super Resolution takes over a little later, without a pause.

### Setup and updates

- One Setup for Windows, without administrator rights (Windows asks for permission only to change Plex, or mpv.net,
  MPC-QT, Stremio or Jellyfin Desktop installed in Program Files), and one `setup.sh` for Linux. Both find your players
  and set up each one, and uninstalling puts everything back.
- Setup downloads what your graphics card can use by itself: a faster PushFlow for NVIDIA RTX, GTX 16 and Intel cards (and AMD
  on Linux), AMD's FSR with its newest upscaling for Radeon RX 6000 to 9000, and more. Each part can be removed in the app.
- The PushMPC app (a preview on Linux and on a Mac): every setting for all your players in one window. An Overview shows what is in effect and
  what you set yourself, and a page per subject holds the settings. You can name, copy and change presets of your own
  step by step, and install, repair or remove each optional part, or all of them in one go. On Windows, Setup offers to open it on its last page.
- A settings page in MPC-HC and MPC-BE with live "Now:" lines, an on-screen info line, a G-SYNC button and Copy
  diagnostics.
- Automatic updates on Windows, whichever player you watch in: at most one check a day, after a video has started or when
  the app is opened, only changed parts downloaded, installed when no player is using PushMPC and, where a self-test needs
  the graphics card, no other program is using it, and an automatic step back if a new version fails to load. Capture mode doesn't check.
- On Windows, PushMPC runs at sign-in only while automatic updates are on, to install an update that is waiting. While
  one waits for the graphics card, it also runs when nobody is using the PC; with automatic updates off, both happen only
  for something you asked for yourself. After a Plex or player update, PushMPC sets that player up again the next time a player with PushMPC
  starts.

Engine: Veyra with PushMPC changes. It also carries PushFPS's PushFlow frame generation and PushFPS's own versions
of HUD Lock (steady logos) and NIS sharpening.

### Known limits

- Setup isn't code-signed yet, so Windows SmartScreen warns the first time.
- MPC-HC with a GeForce RTX 50 card has had the most testing, by hand. mpv, VLC and Kodi on Windows and Linux are also
  tested automatically: test videos are played through PushMPC and the frames that come out are counted, on test
  machines without a real graphics card. The other players, every other graphics card and the Mac are a preview: set
  up the same way, but not fully tested yet (the README marks them with 🧪).
- Interlaced video plays without PushMPC in PotPlayer and Kodi, in MPC-BE with its own decoder, and in VLC with hardware
  decoding kept on the GPU (the default on Linux and with Direct3D 11 on Windows). Film carried in a TV signal (2:3 pulldown)
  gets no smoother motion in MPC-HC, MPC-BE, PotPlayer and Kodi. In a VapourSynth script you run yourself (for
  example with vspipe), both pass through unchanged.
- In mpv, deinterlacing or restoring film starts a few seconds into the file, once the picture is measured, and not
  when saving a video with mpv (`--o`).
- Mac noise reduction (`NoiseFilter=On`, macOS 26) is Experimental: it hasn't run on a real Mac yet. It is off by default
  and not used in VLC.
- Experimental, not yet confirmed on the hardware it is for: DLSS frame generation on RTX 20 (community build), the
  VFG High model (community port), on RTX 40 the faster Low model a late frame can use at High, and on AMD cards
  FreeSync for the film's screen while it plays (off by default). Colour vision assist is Experimental because nobody with such
  eyes has tried it yet, and nobody has seen it on a Mac or on Windows on Arm; VLC has it only with PushMPC's video output.
- Capture mode is a little behind the sound (set the player's audio delay to about +80 ms) and can't show
  copy-protected video.
- In mpv through VapourSynth, very high multipliers at 4K can be limited by copying frames; PushMPC's own mpv and the
  built-in Linux route are faster.
- Mac support is a preview (install with Homebrew).
- Steady logos is Auto on a Mac and with NVIDIA cards on Linux too, but hasn't been tried on that hardware yet.
- In mpv older than 0.39, the first few frames of each video play without PushMPC.
- In MPC-HC the video plays as usual for a short while first, then smooth motion joins in.
- When a 24 fps video (such as some anime) was turned into 29.97 fps by repeating frames, a camera pan can show a
  brief stop or move unevenly.
- While Animation protection is on (Auto turns it on for drawn animation), parts of a new drawing can sometimes look
  slightly changed.
