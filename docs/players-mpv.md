# PushMPC in mpv and mpv-based players

PushMPC's engine also runs outside MPC-HC, as a VapourSynth filter (`pushmpc.Enhance`) for players built on mpv. It is
the same engine as in MPC-HC (RTX Video Super Resolution, NVIDIA frame generation and the other frame generation
methods, the scene-cut guard, the colour chain), with the same settings and the same Auto rules.

Setup sets this up by itself for every mpv-based player it finds. This page explains what it does and how to fine-tune
it; you don't need any of it to get started.

## Supported players

| Player | How | Setup |
|---|---|---|
| mpv (Windows builds with VapourSynth, e.g. shinchiro's) | `vf=vapoursynth` in `mpv.conf` | automatic |
| mpv.net 🧪 | the same block in mpv.net's own `mpv.conf` (its bundled libmpv has VapourSynth) | automatic |
| SMPlayer (with its bundled mpv) 🧪 | extra mpv options in SMPlayer's settings | automatic (experimental) |
| MPC-QT 🧪 | libmpv; its Options > Tweaks "mpv options file" | automatic |
| Kodi | PushMPC's own add-on plays inside Kodi 21 and 22 (see the [user guide](user-guide.md#kodi)). Only without it do videos play in mpv, as Kodi's external player (`playercorefactory.xml`) | automatic; the way through mpv when mpv is installed |
| Jellyfin MPV Shim, Plex-MPV-Shim 🧪 | their bundled mpv has no VapourSynth on Windows: they are switched to the installed mpv (`conf.json` `mpv_ext`) with the block in their `mpv.conf` | automatic when mpv is installed |
| Jellyfin Desktop 2.x 🧪 | its libmpv (shinchiro's build on Windows) reads `mpv.conf` in each profile folder | automatic |
| Plex for Windows, Plex HTPC 🧪 | Plex's own libmpv has no VapourSynth, so Setup adds PushMPC's filter through a proxy library, or on tested Plex versions swaps in a libmpv that has it (a backup is kept; undone on uninstall): frame generation and upscaling, plus RTX (or Intel) Video Super Resolution through mpv's `d3d11vpp` | automatic (one administrator prompt: Plex lives in Program Files) |
| legacy Emby Theater | reads `%APPDATA%\mpv\mpv.conf` with a libmpv without VapourSynth | nothing written for it; PushMPC's block there is safe for it (see below) |
| Stremio 5.0.28 and newer 🧪 | its "mpv config file" setting | automatic |
| Stremio before 5.0.28 🧪 | no config file setting | by hand: play in mpv, see below |
| SVP's own mpv | | left alone: SVP manages it. Do not run both filters at once |

🧪 Preview: set up the same way and expected to work, not fully tested yet.

The mpv build must include VapourSynth support. Most Windows builds do; `mpv --vf=help` lists `vapoursynth` when it is
there.

## Setup

PushMPC's installer does this when it finds mpv or SMPlayer (without one, it changes nothing for this route; run Setup
again after installing one):

1. It installs the filter (`pushmpc_vs.dll`, `pushmpc.vpy`) in `%LOCALAPPDATA%\PushMPC\vsplugin`.
2. It installs a portable VapourSynth runtime (VapourSynth R82 portable plus Python 3.12's embeddable package) in
   `vapoursynth` in the install folder (`%LOCALAPPDATA%\PushMPC` unless you chose another), unless you already have VapourSynth on your PATH, and puts its VSScript folder
   (`vapoursynth\lib\site-packages\vapoursynth`, where R82 keeps `VSScript.dll`) on your user PATH so mpv finds it. The
   installer downloads the official packages and checks each against a pinned SHA-256, as it does for the
   runtime. Uninstalling removes the folder and the PATH entry.
3. It adds a marked block to the top of each `mpv.conf` (mpv's `portable_config` folder when mpv has one, else
   `%APPDATA%\mpv`):

   ```
   # >>> PushMPC managed: do not edit between these lines (PushMPC uninstall removes them)
   scripts-append=<path>/pushmpc.lua
   script-opts-append=pushmpc-vpy=<path>/pushmpc.vpy
   script-opts-append=pushmpc-buffered=8
   script-opts-append=pushmpc-concurrent=2
   hwdec=auto-copy
   hr-seek-framedrop=no
   interpolation=no
   # <<< PushMPC managed
   ```

   - `pushmpc.lua` (installed next to `pushmpc.vpy`) adds the filter once the video runs, with mpv's `vf append`
     command. If the filter cannot start (an mpv without VapourSynth, a missing runtime), mpv logs a warning and
     plays without it. A `vf=` line in `mpv.conf` would instead make that mpv refuse to play every file, which also
     matters for other players that read the same file (legacy Emby Theater reads `%APPDATA%\mpv\mpv.conf`). The
     script also adds the filter back when a player resets the filter list (Stremio).
   - `hwdec=auto-copy`: VapourSynth only takes frames in system memory, so hardware decoding must copy back.
   - `hr-seek-framedrop=no`: no frames are dropped around a seek.
   - `interpolation=no`: mpv's own frame blending would fight the generated frames.

   Your `mpv.conf` is first copied to `mpv.conf.pushmpc-backup`. Uninstalling removes the block. If you did not change
   the file since, it is then byte-identical to the backup.

Before it changes an mpv's settings, the installer runs that mpv once with the filter on a generated picture. If the
filter cannot start (for example VSScript.dll is not found), mpv would refuse to play every file, so that mpv (and Kodi or
a shim that would start it) is left unchanged and setup says why.

To switch PushMPC off and on while a film plays, bind a key in `input.conf`: `P vf toggle @pushmpc`. Off stays off in
that mpv window, through the next files, full screen and another screen, until you press the key again. `vf remove @pushmpc`
switches it off too, and the same key brings it back.

To start a film without PushMPC, use `mpv --script-opts-append=pushmpc-enable=no film.mkv`; the key then switches it on.
(`--vf-remove=@pushmpc` cannot do that: mpv reads it before the filter is there.) This is the same with the VapourSynth
filter, with PushMPC's own mpv and with your Linux distribution's mpv.

### SMPlayer

The installer appends the same options to SMPlayer's *Preferences → Advanced → Options* field
(`mplayer_additional_options` in `smplayer.ini`). Start SMPlayer once before installing, so that the file exists.

### mpv.net

mpv.net reads its own folder, `%APPDATA%\mpv.net\mpv.conf` (or `portable_config\mpv.conf` next to `mpvnet.exe`). The
installer puts the same block there, with the same backup.

### MPC-QT

MPC-QT uses libmpv and does not read `mpv.conf`, but it can load an options file (Options > Tweaks > "mpv options
file"). The installer turns that on and points it at `%LOCALAPPDATA%\PushMPC\mpc-qt-mpv.conf`, which holds the block.
If you already use an options file, the block goes into yours instead. MPC-QT must be closed during setup (it saves its
settings, `%APPDATA%\mpc-qt\settings.json`, when it closes); uninstalling puts both settings back. MPC-QT splits that
file at spaces, so the path of `pushmpc.vpy` must not contain one.

### Kodi

In Kodi 21 and 22, PushMPC's add-on plays videos inside Kodi itself, and nothing here applies. Where the add-on isn't
installed but mpv is, the installer makes mpv Kodi's external player for videos: `%APPDATA%\Kodi\userdata\playercorefactory.xml` gets a player "PushMPC mpv" (fullscreen) and a rule that
sends every video to it, both between `PushMPC managed` comments. Your own players and rules stay. mpv then plays with
its `mpv.conf`, so PushMPC runs. Kodi's interface is not shown while mpv plays; closing mpv returns to Kodi.
Uninstalling removes the marked parts (and the file, if PushMPC created it).

### Jellyfin MPV Shim and Plex-MPV-Shim

Their bundled mpv has no VapourSynth on Windows. When mpv is installed, the installer sets `mpv_ext` = true and
`mpv_ext_path` = that mpv in the shim's `conf.json` (`%APPDATA%\jellyfin-mpv-shim` or `%APPDATA%\plex-mpv-shim`), and
puts the block in the `mpv.conf` beside it. Close the shim first. Uninstalling puts both files back.

### Jellyfin Desktop

Jellyfin Desktop 2.x plays through libmpv (on Windows the same shinchiro build as mpv, with VapourSynth) and reads an
`mpv.conf` in each profile folder: `%LOCALAPPDATA%\Jellyfin Desktop\profiles\<id>\` on Windows,
`~/.local/share/jellyfin-desktop/profiles/<id>/` on Linux. The installer puts the block into each profile's `mpv.conf`
(created when there is none) and takes it out again on uninstall. Run setup again after adding a profile. The Flatpak
build has its own mpv and is left alone.

### Stremio

Stremio 5.0.28 added an "mpv config file" setting (its path is kept in `%APPDATA%\Stremio\mpv-config.txt`). When no
file is chosen there, the installer sets `%LOCALAPPDATA%\PushMPC\stremio\mpv.conf` (the block alone); when you chose
one, the block goes into your file. Stremio sets its video filter list itself whenever the display state changes;
`pushmpc.lua` adds PushMPC's filter again after each change (one short hitch on a resolution or monitor change), and
removes Stremio's own `d3d11vpp` (its "GPU video processing") while PushMPC's filter runs, because PushMPC upscales
itself. Close Stremio during setup. Uninstalling puts `mpv-config.txt` back as it was.

Older Stremio versions have no such setting: play in mpv instead (Stremio's external player setting, or copy the stream
link into mpv).

### Plex for Windows and Plex HTPC

Plex gets smoother motion and upscaling inside its own player: Setup adds PushMPC's filter to Plex's player and checks
it with a test picture, or, if that fails on your Plex version, swaps in a player library with VapourSynth. Both are
undone on uninstall. See the [user guide](user-guide.md#plex). When neither works, the installer still adds RTX Video
Super Resolution (NVIDIA RTX) or Intel's video super resolution to Plex's `mpv.conf` through mpv's `d3d11vpp` (keep
hardware decoding on in Plex), or PushMPC's ArtCNN upscaling shaders.

### Upscaling shaders (fallback)

PushMPC ships ArtCNN (MIT) luma-doubling shaders as mpv fragment passes, generated from the upstream model weights,
next to `pushmpc.vpy` (`shaders\`). `pushmpc.lua` adds them for every video on PCs where nothing better upscales
(no NVIDIA RTX for PushMPC's own upscaler), and elsewhere only when PushMPC's filter cannot start. The heavier C4F32 is
used on discrete NVIDIA, AMD and Intel Arc GPUs, C4F16 on integrated GPUs. They run only when the video is shown at
least 1.3 times its size.

## Settings

The filter reads PushMPC's own settings (the same as the MPC-HC filter's settings page). The script's `user-data` can
override them for mpv alone, for example `...:user-data=[smoother=4,sharper=2]`. The keys are `auto_preset` (`visuals`, the default, or `smoothness`), `smoother`, `sharper`,
`neural_rendering` (the menu in one word: `off`, `custom`, or one of the four choices `subtle`, `balanced`,
`transformative`, `maximum`, also written as `auto-maximum` and so on; `on` means `custom`; `auto` keeps the choice saved
in the settings, Balanced if there is none; the old name `cleanup` still works, with `on` and `off`, and an old `auto`
there means off), `neural_rendering_preset` (`subtle`, `balanced`, `transformative` or `maximum`: picks which of the
four is used, without turning Neural Rendering on or off), `neural_rendering_strength` (Custom's strength: `light`, `medium` or `strong`; the older words
`subtle` and `balanced` still work here and mean `light` and `medium`), `neural_rendering_tone` and `neural_rendering_structure`
(exact values from 0 to 1 for `custom`, in place of the strength's), `sdr_to_hdr`, `deband`, `subtitle_hold`, `hud_lock`, `flash_protection`, `popin_protection`, `fg_quality`,
`fg_method`, `vrr`, `upscaler`, `target`, `vsr_style`, `two_steps`, `supersampling`, `areas`, `area_list`, `chroma`
(`auto`/`444`/`420`) and `display_hdr`.

**Areas left alone, Upscale in two steps, Supersampling.** All three are off unless you turn them on. Which engine takes
which, in mpv and in VapourSynth:

| Engine | `areas` | `two_steps` | `supersampling` |
|---|---|---|---|
| PushMPC's engine on Windows | yes | yes | yes, with RTX Video Super Resolution |
| NVIDIA Video Effects (Linux, Windows on Arm) | yes | yes | yes |
| Vulkan | yes | yes | no, it needs RTX Video Super Resolution |
| CPU, machine learning, the Mac's own engine | yes | no, they don't enlarge the picture | no |

- `areas` names the part of the picture that added frames leave as it is, such as a channel logo: `off`, `topleft`,
  `topright`, `bottomleft`, `bottomright`, or `mine` for the areas in `area_list`: up to four, with `;` between them, each
  a corner's word, or left, top, width and height in percent of the picture (`85,4,11,8`). Numbers hold commas, which
  `user-data` splits at: set those in the app on Windows, or as `AreaList` in `~/.config/pushmpc/settings.ini`.
- `two_steps=on` enlarges small videos twice: to a size in between, then to the screen's size. It only does so for videos
  enlarged more than 2 times.
- `supersampling=on` enlarges beyond the screen's size and shrinks the result.

### Ordinary video in HDR on Linux

With the built-in route (your distribution's mpv set up by PushMPC's installer, or PushMPC's own mpv), ordinary video is shown in HDR where
mpv says that the screen shows HDR now. This is new, and nobody has judged it on an HDR screen yet.

- **mpv 0.41 or newer on a Wayland desktop with HDR switched on:** it goes by itself. The desktop has to support colour management for
  apps; mpv's own output (`vo=gpu-next`, its default) is needed.
- **mpv 0.40 and older:** mpv can't say what the screen shows, so Auto leaves it off. Set *SDR to HDR* to On (`sdr_to_hdr=on`), and
  `target-colorspace-hint=yes` in mpv.conf, while your desktop's HDR is on.
- **X11:** mpv shows no HDR there, so ordinary video stays as it is; mpv 0.41 and newer say so, also when *SDR to HDR* is On. An older mpv
  can't say it, so leave *SDR to HDR* at Auto or Off there: with On, PushMPC makes HDR and mpv turns it back into ordinary video.
- mpv names the screen only once a film plays. PushMPC remembers the answer for the next film: after you switch your desktop's HDR on,
  the film that plays stays as it is and the next one has it. After you switch it off, the film that plays goes back to ordinary pictures.
- With an NVIDIA RTX card and NVIDIA's own engine, RTX Video HDR makes the HDR. It now hears from mpv whether the screen shows HDR, too. Nobody has
  seen this on an NVIDIA card on Linux yet; *SDR to HDR* set to Off keeps ordinary video as it was.
- Behind another video filter in the same `lavfi` graph, 8-bit video that isn't on the graphics card stays as it is.
- *HDR boost*, *Limit bright scenes* and *Peak brightness* count here too. HDR costs a little time for each picture: the added pictures make
  room for it, and Auto ends it, once in a film, only where not even the film's own pictures would keep up. On stays, whatever it takes.

`auto_preset` (**Auto preset** in the app and on the settings page, `AutoPreset` in `~/.config/pushmpc/settings.ini` on Linux
and on a Mac) is read by every engine. It changes something where Auto weighs upscaling against added frames: with PushMPC's
engine on Windows, with NVIDIA's on Linux, and with the Vulkan engine in VapourSynth, which enlarges by itself. In your
distribution's mpv with the built-in route on other cards, and with Apple's engine on a Mac, both choices give the same.

**Auto** chooses the multiplier from the display's refresh rate (mpv's `display_fps`) and the GPU budget, with the same
rules as in MPC-HC.

**VRR:** when mpv runs in its own window, G-SYNC is detected as in MPC-HC. When the filter cannot see the player's window
(SMPlayer and MPC-QT embed mpv), it assumes a fixed refresh rate. Set `Vrr` to `On` if you use G-SYNC there.

## Costs and limits

- **Copies.** mpv hands VapourSynth CPU frames. Each frame is uploaded to the GPU, enhanced, and read back, and mpv then
  uploads it again to draw it. This costs PCIe and memory bandwidth that MPC-HC's GPU-only path does not:

  | Output | Readback (one direction) |
  |---|---|
  | 1080p at 120 fps, SDR | 0.75 GB/s |
  | 4K at 120 fps, SDR | 3.0 GB/s |
  | 4K at 120 fps, HDR (10-bit 4:4:4) | 6.0 GB/s |
  | 4K at 240 fps, HDR (10-bit 4:4:4) | 11.9 GB/s |

  Above about 6 GB/s, Auto converts the output to 4:2:0 on the GPU before the readback, which halves the bandwidth at a
  small chroma cost (`chroma=444` keeps full chroma). The log says which it chose.
- **Latency.** The filter buffers a few frames (mpv's `buffered-frames`, plus one source pair for frame generation):
  about 150–250 ms at 24 fps. On Windows, with Animation on Auto or On, it also looks up to six frames ahead (for
  drawings held over several frames, and for flashes when Flash protection is on): up to about 250 ms more. This is fine for films; there is no lip-sync issue, because mpv times audio against the
  filter's output.
- **Seeking.** mpv reloads the script on every seek. The engine stays loaded in the player's process, so a seek only
  flushes it. The first file after starting the player takes longer, while the models load.
- **On-screen status.** The same box as in MPC-HC, with the same settings. In HLG video it does not show with `vo=gpu-next`
  in mpv 0.37 to 0.41. It leaves about two seconds after you switch it off.
- **SDR to HDR.** On Windows, while Windows HDR is on, ordinary video is shown in HDR with PushMPC's own curve, as in
  MPC-HC. *HDR method* picks RTX Video HDR instead, on an RTX card. mpv 0.41 and newer pass the HDR on by themselves; an
  older mpv needs `target-colorspace-hint=yes` in `mpv.conf`, or it turns the picture back into ordinary video.
- **HDR.** HDR sources come out as 10-bit PQ BT.2020 (RGB, or 4:2:0 at high rates). Use mpv's
  `target-colorspace-hint=yes` with Windows HDR on for HDR passthrough.
- **Frame drops.** A generated frame that isn't ready in time is replaced by the nearest real frame, and mpv drops frames as
  usual. When that goes on, Auto gives something up in the order of your **Auto preset** and brings it back once there is
  time to spare (see [the user guide](user-guide.md#hdr-scene-cuts-and-g-sync)). With the VapourSynth filter, another number
  of frames counts from the next seek on for most files, because mpv is told the rate when the filter starts.

## Logs

`%LOCALAPPDATA%\PushMPC\logs\vsplugin-*.log` (one per player process) records the settings, the display, Auto's choice
(with what Neural Rendering does and why, for example that an older engine runs its own default look), the output format and the bandwidth decision, the warm-core reuse on each seek, and frame counts. The engine's own log
is `pushcore-engine-vsplugin.log` in the same folder.

## Other GPUs, Linux and macOS

Where PushMPC's own engine can't run, `pushmpc.Enhance` still generates frames, with another one. `pushmpc.vpy` picks it for
you:

| Backend | What it is | Where | Quality and cost |
|---|---|---|---|
| `nvidia` | PushMPC's engine (everything above); on Linux, NVIDIA's own video effects | Windows: NVIDIA RTX, and AMD, Intel and older NVIDIA cards with the methods it has for them; Linux: NVIDIA RTX | best; GPU |
| `apple` | Apple's own frame interpolation | Macs with one of Apple's chips, macOS 15.4 or newer | not tried on a Mac by hand yet |
| `ml` | PushFlow | Linux, once Setup has installed it | GPU |
| `rife` | vs-rife-ncnn-vulkan, **if you have it installed** (PushMPC never downloads it) | any Vulkan GPU: AMD, Intel, Apple (MoltenVK), NVIDIA | very good; GPU, heavy at 4K |
| `portable` | PushFPS's motion-compensated frame generation on the GPU through Vulkan (any vendor; MoltenVK on macOS), with NIS or FSR1 upscaling; on the CPU when there is no Vulkan GPU | anything: Windows with AMD or Intel, Linux, macOS | good; light on a GPU, CPU-bound without one (see below) |

**Auto:** on Windows any graphics card that PushMPC's engine has a frame generation method for gets `nvidia` (the name is
older than that rule): every NVIDIA RTX card, and AMD, Intel and older NVIDIA cards with PushFlow or AMD's methods installed.
On a Mac it is `apple` where the Mac offers it, unless the community VFG model is installed and was measured fast enough
(`ml`). Otherwise `ml` where PushFlow is installed, then `rife` when the `rife`
plugin is loaded in VapourSynth, and `portable` when neither is there. To choose yourself, add `backend=portable` (or `rife`, `nvidia`) to the
`user-data` of the vf line, or set `Backend` in the settings.

### What the portable backend does

- **Engine.** On the best Vulkan GPU it finds (a discrete card first), the GPU engine runs; without one (or with
  `PortableDevice = cpu`) the CPU engine. The log says which, and why; every frame carries `PushMPCEngine` = `gpu` or `cpu`.
- Motion both ways between two real frames, computed once per pair and used for every generated frame of it: PushFPS's
  block matcher on the GPU (16 px vectors by default; `portable_quality=high` uses 8 px ones, a little better on fast pans).
  On a card with NVIDIA's optical-flow hardware (`VK_NV_optical_flow`, RTX) the flow's vectors are offered to the block
  matcher as well, which picks the better match (a little better and faster than the block matcher alone);
  `motion=blocks` turns that off, `motion=nvof` uses the flow's field alone. The generated frames sit at 1/k, 2/k, ... between the real ones.
- **Occlusions and texture:** where the forward and backward motion disagree (something appears or disappears), a
  generated pixel falls back to the nearer real frame; where they agree but the picture cannot be predicted (water,
  fire, grain), the two motion-compensated frames are averaged, which is the closer guess. At motion boundaries the
  neighbouring blocks' vectors are tried too.
- **Cuts, dissolves, fades and flashes:** a cut shows the nearer real frame (no blend across it). A dissolve or a fade is
  blended, as it is in the film. A single bright frame (a camera flash, lightning) is interpolated like any other frame;
  with `flash_protection=on` (or `HoldTransients = On` in the settings) it is held as one frame instead of being spread
  over the generated frames.
- **Anime on twos and threes (Dedup, on by default):** a repeated frame is recognised (PushFPS's rule) and the generated
  frames are spread between the different drawings, so a drawing held for two or three frames moves smoothly instead of
  stepping. The plugin looks two source frames ahead for this (`dedup=0` turns it off).
- **Subtitle Hold (on by default in this engine):** burned-in subtitles stay sharp and in place while the picture behind
  them moves (PushFPS's rule; `subtitle_hold=0` turns it off). Soft subtitles are drawn by mpv afterwards anyway.
- **Steady logos (`hud_lock`, Auto by default):** channel logos, scoreboards, tickers and other graphics that stay put are
  taken from the real frame, so they stay sharp and still while the picture behind them moves. Auto steps in only while
  it finds such a graphic; `hud_lock=on` always, `hud_lock=off` never.
- **Upscaling (GPU engine):** to the screen when mpv passes its size (or `target=1440p|4K|5K`), with NVIDIA Image Scaling (NIS) by
  default or AMD FSR1 (`upscaler=fsr`); `upscaler=off` leaves scaling to mpv. Chroma is scaled bicubic. Every picture
  that is shown has to be enlarged, the film's own and the added ones. Where your card has no time for both, Prefer visuals adds
  fewer pictures and leaves the scaling to mpv only if there would be none; Prefer smoothness leaves it to mpv for the most
  pictures (first by an estimate, then by what your card really took). An upscaler you named stays. The log says so.
- The output keeps the source's format and colour (YUV 4:2:0, 8 or 10 bit, SDR or HDR). Without upscaling, real frames
  are passed through unchanged. No RTX features.
- **Auto and the GPU.** Auto goes by what this engine took on your card before, and by a first estimate for the card until
  it has been measured. It picks the largest multiplier the display wants that fits in the time a source frame lasts, with some
  time left free (*Graphics time Auto may use* in your own preset).
- **Auto and the CPU.** The same, but without a first estimate: until the engine has been measured on your PC, Auto adds
  no frames. Above 1080p, it goes no higher than x2. On a 16-thread desktop CPU, 1080p at 24 fps gets about x2; 4K stays at x1 (the
  CPU is too slow for 4K). `smoother=4` forces x4 even when the CPU cannot keep up (mpv then drops frames). The log
  records the measurement and the choice.

### With the rife backend

Install vs-rife-ncnn-vulkan in your VapourSynth (your distribution's package, the AUR, or its release page) so that
`core.rife` exists, and optionally VapourSynth's `misc` plugin for scene-change detection. `pushmpc.vpy` then converts to
RGB, runs RIFE at the multiplier from the display (or `smoother=N`), and converts back. Options: `rife_model=N`,
`rife_gpu=N`.

### Windows with an AMD or Intel GPU

Same setup as above (`mpv-integration.ps1`). Auto picks PushMPC's engine when it has a frame generation method for your
card; otherwise it chooses as described above.

### Linux

Download `pushmpc-linux-x86_64-<version>.tar.gz` (or `-aarch64-`), unpack it and run its Setup as your user (no
administrator password; nothing outside your home folder changes):

```sh
sh setup.sh                                  # every player found, the engine for your GPU (VLC too when included)
sh setup.sh plan                             # only show the engine Auto starts with, per player route
sh ~/.local/share/pushmpc/setup.sh status
sh ~/.local/share/pushmpc/setup.sh uninstall # puts every changed file back
```

`setup.sh` sets up every player it finds and picks the best settings for your graphics card. For your distribution's
mpv it uses PushMPC's own connection when that works with your mpv, and the VapourSynth filter otherwise. Both handle
interlaced video and film in a TV signal as PushMPC's own mpv does: mpv's deinterlacer, or the film put back into its
24 frames, before the in-between frames are made. On NVIDIA RTX,
Intel and AMD graphics cards it also downloads a faster version of PushFlow, PushMPC's AI frame generation
(about 300 MB; `--no-pmml` skips it). It only asks before downloads that need your yes: mpv from Flathub, and
NVIDIA's video effects (their licence). `--yes` says yes to both.

mpv needs VapourSynth. Arch, Manjaro and EndeavourOS build mpv with it (Arch users can also use the AUR package
`pushmpc` and run `pushmpc-setup`). **Ubuntu, Debian and Mint build mpv without it**: the installer then offers, once,
to install mpv from Flathub for your user (`io.mpv.Mpv`, which bundles VapourSynth; about 400 MB the first time). Answer
ahead with `--flatpak yes` or `--flatpak no`. A Flathub mpv that PushMPC installed is removed again by the uninstall
(`--keep-flatpak-mpv` keeps it).

What the installer sets up, each with a backup:

- **mpv** (only when it has VapourSynth): the block in `~/.config/mpv/mpv.conf`. With VapourSynth R73 or newer the
  installer also runs `vapoursynth config`, which tells VapourSynth's script library inside mpv where Python is
  (`~/.config/vapoursynth/vapoursynth.toml`; without it mpv stops with "Python executable and library path couldn't be
  determined").
- **Flathub mpv**: the block in `~/.var/app/io.mpv.Mpv/config/mpv/mpv.conf`, and a Flatpak override that lets it read
  `~/.local/share/pushmpc` (read-only). Its settings file is `~/.var/app/io.mpv.Mpv/config/pushmpc/settings.ini`.
- **Celluloid:** its "Load mpv configuration file" setting, pointed at `~/.config/mpv/mpv.conf`.
- **Haruna:** startup custom commands (Settings > Custom commands, `PushMPC_1` to `PushMPC_4`) that add the filter.
- **SMPlayer:** its mpv options (`~/.config/smplayer/smplayer.ini`; start SMPlayer once first).
- **MPC-QT:** its "mpv options file" (`~/.config/mpc-qt/settings.json`).
- **Jellyfin MPV Shim, Plex-MPV-Shim:** the block in the `mpv.conf` beside their `conf.json`.
- **Kodi** (native package): only where PushMPC's add-on isn't installed, mpv, or the Flathub mpv, as Kodi's external player
  for videos.
- Celluloid, Haruna, SMPlayer and MPC-QT use the system's mpv library, so they need the distribution's mpv to have
  VapourSynth. Flatpak versions of these players and Flatpak Kodi cannot load the plugin and are left alone.
- Settings: `~/.config/pushmpc/settings.ini` with the same names as on Windows, for example:

  ```ini
  [PushMPC]
  Smoother=Auto        ; Auto, Off or 2..16
  Backend=auto         ; auto, portable, rife
  PortableQuality=balanced   ; or fast
  PortableThreads=0    ; 0 = all
  ```
- Logs: `~/.local/state/pushmpc/logs/` (or `$XDG_STATE_HOME/pushmpc/logs`).

### macOS 🧪

The Mac version comes through Homebrew, for Macs with one of Apple's chips (M1 or newer; a preview: set up the same way as
the other systems, not fully tested yet). An Intel Mac can have
[the upscaling plug-in for IINA](user-guide.md#on-an-intel-mac) only.

    brew tap CptPakundo/pushmpc https://github.com/CptPakundo/PushMPC
    brew install CptPakundo/pushmpc/pushmpc
    pushmpc-setup install

It installs Homebrew's mpv (built with VapourSynth), `pushmpc_vs.dylib` and `pushmpc.vpy`. `pushmpc-setup install` puts
PushMPC's block into `~/.config/mpv/mpv.conf` and also sets up the players it finds in `/Applications`: Plex for Mac
and Plex HTPC, IINA (its PushMPC plugin; IINA keeps its own player), VLC, Kodi, and the Stremio / Jellyfin apps. Each
has a self-test, and `pushmpc-setup uninstall` gives everything back as it was. After a Plex or app update, PushMPC
checks the setup each time one of its players starts and puts it back if needed; nothing runs in the background.
VLC is the one exception: a small LaunchAgent sets `VLC_PLUGIN_PATH` at login so VLC finds PushMPC's module; uninstall
removes it.

- **mpv:** `~/.config/mpv/mpv.conf`, set up by `pushmpc-setup`.
- Settings: `~/.config/pushmpc/settings.ini`. Logs: `~/Library/Logs/PushMPC/`.
