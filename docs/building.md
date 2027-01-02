# Building PushMPC

This page is for developers: how PushMPC is put together, how to build it, how Setup and the updater work, and how
releases are made. For using PushMPC, see the [README](../README.md) and the [user guide](user-guide.md).

- [Architecture](#architecture)
- [Building on Windows](#building-on-windows)
- [The signing key](#the-signing-key)
- [GitHub Actions](#github-actions)
- [How Setup works](#how-setup-works)
- [Setup and script options](#setup-and-script-options)
- [What Setup changes in each player](#what-setup-changes-in-each-player)
- [The updater](#the-updater)
- [Linux and macOS](#linux-and-macos)

## Architecture

| Folder | What |
|---|---|
| `engine/` | **pushcore**: the engine (Veyra with PushMPC changes) behind a C interface, built inside the engine's CMake tree. The engine is Veyra at the tag pinned in `scripts/engine-pin.json` plus one patch, `patches/engine/`, that carries PushFPS's engine parts (PushFlow frame generation, NIS sharpening, HUD and subtitle hold) and PushMPC's changes |
| `routes/dshow/` | the DirectShow filter for MPC-HC, MPC-BE and PotPlayer (settings page, on-screen status, Auto) |
| `routes/vapoursynth/` | `pushmpc.Enhance`, the VapourSynth filter for the mpv family, with its backends: pushcore (Windows), NVIDIA Video Effects (Linux), the portable CPU and Vulkan engines (`engines/`), the ML backend (pmml), Apple VideoToolbox |
| `routes/mpv/` | the native mpv route: `vf_pushmpc` in PushMPC's own mpv build (Windows) and a runtime hook for distro mpv and Plex's libmpv (Linux, Windows proxy, macOS) |
| `routes/vlc/` | the VLC 3 module (Windows, Linux, macOS) |
| `routes/browser/` | the extension for Chrome and Edge (in no release yet, and in no download): added frames and enlarging in the page with WebGPU. `node routes/browser/pack.js` builds the folder to load, `build/browser/extension`, and fetches the engine FlyHigh by the hashes of `flyhigh-pin.json` |
| `routes/kodi/` | `inputstream.pushmpc`, the Kodi 21/22 add-on |
| `engines/ahead/` | `PushMpcAhead.exe` (in no release yet, and in no download): reads a film ahead of MPC-HC or MPC-BE and tells the scene-cut guard which pictures are surely the last of a shot. Without it beside the filter nothing starts, and the guard decides alone. `build-pushmpc.cmd ahead` builds it; the network it asks, TransNetV2, is not in this repository |
| `pmml/` | the ML runtime layer for PushFlow (ONNX Runtime with the best execution provider per GPU, or ncnn on Vulkan) |
| `app/installer/`, `app/updater/`, `scripts/` | Setup (`PushMPC-Setup.exe`), `PushMpcUpdater.exe`, the PowerShell installer and helpers |
| `integrations/` | Linux `setup.sh` / `install.sh`, mpv configuration writers, the IINA bridge |
| `packaging/` | the Linux tarball, the Homebrew formula, AUR, Scoop and winget manifests |
| `tests/` | cross-component tests |

Auto's rules (multiplier from the GPU's measured 95th-percentile cost and the display cadence or VRR, then quality,
upscaling with the time left; Neural Rendering only when the user turns it on) are the same on every route;
`tests/contract/` checks them, with Auto's plans for sample sources, displays and GPUs, without a GPU.

## Building on Windows

Clone into a folder **without spaces** in its path (FFmpeg/vcpkg and MSYS tools break on spaces). Layout:

    <repo>\build\engine       the engine source: Veyra at the tag pinned in scripts\engine-pin.json, with patches\engine applied (made and checked by
                              scripts\engine-tree.ps1, which the build runs)
    <repo>\build\<component>  what scripts\build-pushmpc.cmd <component> builds; git ignores the whole build folder
    <repo>\deps\mpcvr-<commit8>  MPC Video Renderer source (DirectShow base classes and interfaces) at the commit pinned in
                              scripts\engine-pin.json: fetched by `build-pushmpc.cmd filter` (scripts\engine-sdks.ps1) when missing;
                              PUSHMPC_MPCVR_DIR names a checkout of your own instead (it must hold that commit, unchanged)
    <repo>\pushmpc            pushcore (C ABI, built inside the engine's CMake tree)
    <repo>\filter             the DirectShow filter
    <repo>\updater            PushMpcUpdater.exe (and the helpers Setup shares), release-key.xml (the public release key)
    <repo>\installer          PushMPC-Setup.exe
    <repo>\deps               the engine's dependencies (vcpkg FFmpeg, SDKs): scripts\engine-sdks.ps1 -EngineRoot build\engine lists the pins
    <repo>\scripts            build and install scripts

Tools: Visual Studio 2022 or newer with C++ (found with vswhere; `PUSHMPC_VS` overrides), CMake and Ninja (bundled with VS).

    scripts\build-pushmpc.cmd core            (the shaders, pushcore.dll, its helpers and checks; no engine app)
    scripts\build-pushmpc.cmd filter          (PushMpcFilter.ax, PushMpcExit.dll, the filter's test executables)
    scripts\build-pushmpc.cmd contract        (logic_test.exe: the contract checks of every logic/ and platform/ module)
    scriptsuild-pushmpc.cmd installer       (PushMPC-Setup.exe without components: repair, update, uninstall only)
    scripts\build-pushmpc.cmd bridge | stub   (pm_pushcore.dll, the portable bridge, with its tests | the test stand-in for pushcore.dll)
    app\updater\build.cmd                         (PushMpcUpdater.exe; developer build: unsigned feeds allowed)
    powershell -File scripts\pushmpc-install.ps1 stage
    powershell -File scripts\pushmpc-install.ps1 install -DryRun            (shows the download of Veyra's package)
    powershell -File scripts\pushmpc-install.ps1 package                    (release\: PushMPC-Setup.exe, zips, release.json + .sig)

`scripts\build-pushmpc.cmd <targets>` builds single targets (for example `pushcore_dll`). `scripts\build-pushfps.cmd`
builds the whole engine app (with Qt and its streaming clients) and is only needed for that.

The build scripts are incremental: CMake runs only for a new build tree or changed options, and Visual Studio's
environment is set up once and then reused (kept in `%TEMP%`). For faster rebuilds, install [ccache](https://ccache.dev):
on `PATH`, or with `PUSHMPC_COMPILER_CACHE` set to its exe, the scripts use it (`PUSHMPC_COMPILER_CACHE=off`
turns it off). Several checkouts share what it holds, since each has its build trees in its own `build` folder (one build
of every component takes about 0.6 GB in it). After a new Visual Studio or a new version of a dependency, build once with
`CCACHE_RECACHE=1`: ccache does not notice a header that now stands in front of an old one there (in the repository it does,
`scripts\header-names.ps1`). `PUSHMPC_JOBS` sets the parallel compile jobs, `PUSHMPC_LOAD` makes the build wait while the machine is busier than that (useful with two
builds at once). Your own settings can go into a `pushmpc-build-env.cmd` in the repository folder or next to it; the
scripts run it first.

Every MSVC build uses `/d2NoLUR` (`cmake/msvc-loop-guard.cmake`, also passed to the engine app's build): it turns off a loop
unroller in MSVC (19.44, 19.52) that can silently drop loop iterations at `/O2`; `tests/msvc-loop-guard.cpp` checks it
on each configure and in CI. The same file sets `/pathmap`: a program names its sources from the root of the checkout, never
the folder of the PC that built it.

`package` builds Setup itself (`scripts\build-pushmpc.cmd installer` with the payload; `-NoSetup` skips it) and signs `release.json` with
`-SigningKey <xml>`, the environment variable `PUSHMPC_SIGNING_KEY` (the key's XML text) or
`deps\signing\release-private.xml`. A release build of the updater: `set PUSHMPC_UPDATER_CMAKE_ARGS=-DPUSHMPC_UPDATER_DEV=OFF`
before `app\updater\build.cmd`. Code signing of the exes: set `PUSHMPC_CODESIGN` (see [release model](release-model.md#signing)).

Test switches that keep a test install away from your real one: `pushmpc-install.ps1 install|uninstall -InstallDir <scratch>
-NoMpcHc -NoRegister -NoTask -KeepSettings`; `PushMPC-Setup.exe --sandbox --install-dir <scratch>` (the same, with its own
settings key `Software\PushMPC-Sandbox`, the entry for Windows' apps below it); `PushMpcUpdater.exe --install-dir <scratch>
--no-register --feed <folder or http://127.0.0.1:...>`. Any of them on a test registry root: set `PUSHMPC_REG_ROOT=Software\PushMPC-Test`
(the one registry override; child processes follow it).

## The signing key

    powershell -File scripts\new-signing-key.ps1

writes the private key to `deps\signing\release-private.xml` (git-ignored; keep a backup somewhere safe: an updater in
the field trusts only this key's public half) and the public key to `app\updater\release-key.xml`, which is committed and
built into the updater. For GitHub Actions, copy the private XML's text into the repository secret
`PUSHMPC_SIGNING_KEY`. Replacing the key later means every installed updater refuses new releases until it is updated
with a release signed by the old key that ships the new public key.

## GitHub Actions

`.github/workflows/release.yml` builds a release on `windows-latest`, started by hand with the tag it goes out as (`v1.0.1`, or `v1.0.1-beta.1` for the
Beta channel) and publishes it; `pins.yml` (input `jobs` = `upstream`) follows Veyra's and PushFPS's releases when started by hand (see
[release model](release-model.md#build-pipeline-github-actions)). The steps of a release, from the merge into `main`
on: [release checklist](release-model.md#release-checklist). Repository settings they use:

| Kind | Name | What |
|---|---|---|
| secret | `PUSHMPC_SIGNING_KEY` | the private release key (XML), required to publish |
| secret | `NVOF_SDK_HEADERS` | required for a release, as in PushFPS's CI: base64 of a zip with NVIDIA's Optical Flow SDK 5 headers. Without it the core has no NVIDIA optical flow and NVIDIA VFG cannot start: a release run fails, a dry run warns in its summary (core manifest `nvof=0`) |
| secret | `CODESIGN_PFX_BASE64`, `CODESIGN_PFX_PASSWORD` | optional Authenticode certificate |
| variable | `PUSHMPC_GPU_RUNNER` | `true` runs the GPU smoke test on a self-hosted runner labelled `gpu` |

Workflow permissions (Settings > Actions > General): "Read and write permissions" and "Allow GitHub Actions to create
and approve pull requests", for the watch's branch and pull request.

### Workflows

| Workflow | What it checks or builds |
|---|---|
| `release.yml` | the release: Windows build, Setup, component zips, signed manifest, Linux tarballs, and the separate downloads (VLC for macOS, the mpv AppImage, Kodi for Android, Plex for Mac); builds the VLC, mpv-native and Kodi pieces through their workflows (build jobs and one smoke test each; their full test suites run on their own pushes) |
| `core.yml` | the Windows core build (pushcore, filter, updater, VapourSynth plugin), for `release.yml` and `vendor.yml`, and on its own a quick Windows test build (below); with its input `parts` (a JSON list such as `["core-dml"]`) it builds single engine parts, as `scripts\build-pushmpc.cmd core-<name>` does locally; its steps are the `pushmpc-core` and `pushmpc-package` actions |
| `checks.yml` | the checks: the Auto rows, every module's contract checks, generated files and size limits, the vendors' pinned files (NVIDIA's wheels when started by hand) |
| `vendor.yml` | the Intel methods and the HUD Lock on Windows' software graphics adapter, on `core.yml`'s build |
| `integrations.yml` | by its input `jobs`: `players`, the configuration writers, the players themselves and the Linux, winget and Scoop packages; `setup`, Setup on Windows and `setup.sh` on Linux with real players, including a clean uninstall; `apps`, the players that bundle their own mpv |
| `vsplugin*.yml` | the VapourSynth route: the pushcore, portable CPU, Vulkan and Linux NVIDIA backends |
| `mpv.yml` | PushMPC's own mpv build, the distro-mpv hook for every FFmpeg 6.0-9.1 release, the Plex proxies |
| `vlc-plugin.yml`, `kodi-addon.yml` | the VLC module and the Kodi add-on, built and played headless |
| `pmml.yml` | the PushFlow runtime layer |
| `apple.yml`, `apple-metal.yml` | the Homebrew formula, IINA bridge and Apple backends on macOS |
| `pins.yml` | by its input `jobs`: `verify` (also on a push that changes a pin) fetches every file of another maker that Setup and the updater fetch, as they do it, from its official address, and holds it against its pin, and the browser extension's engine with them; `resolve` finds the newest VapourSynth, Python and mpv; `upstream` follows Veyra's and PushFPS's releases: a new Veyra tag, or PushFPS changes in the engine layer's files, opens an issue (the engine patch is carried over by hand; the bump commit also refreshes `tests/contract/hdr_curve.ref.txt` from the `hdr_curve.out.txt` the contract checks write, once its diff is reviewed); a PushFPS release that leaves those files alone opens a pull request that moves the pin |

Hosted runners have no GPU, so these run on synthetic clips, stand-in GPUs or software Vulkan (lavapipe); the real-GPU
checks run on a self-hosted runner (below) or by hand.

### Test builds

For a Windows build to try out, use `core.yml` on its own, not a release dry run. It builds pushcore, the filter, the
updater, the VapourSynth plugin and `PushMPC-Setup.exe` with the same steps as a release (the
`pushmpc-core` and `pushmpc-package` actions in `.github/actions`), in one Windows job, without the VLC, mpv, Plex, Kodi
and Linux pieces. It takes about 3 minutes with a warm compiler cache, and less when nothing that goes into the core
changed. It runs on every push to a `track/**` branch that touches the Windows build, or by hand:
`gh workflow run core.yml --ref <branch>`. The result is the `pushmpc-release` artifact (Setup, the component
zips, `release.json`), the same as a dry run's: `gh run download <run id> -n pushmpc-release`.

The caches are keyed by what goes into them (pins, build scripts, sources) and saved right after each build step.
Caches made on `main` are the ones every branch can restore: a release dry run builds the dependencies there
(`gh workflow run release.yml --ref main`, after a pin or a dependency build script changed). A tag build compiles PushMPC's own code fresh (no cached core or
compiler output), with MSVC's reproducible-output switch (`/Brepro`), so its binaries can be compared with a dry run's.

### GPU runner

Hosted runners have no GPU, so the GPU smoke test needs your own Windows PC with an NVIDIA RTX card:

1. Repository > Settings > Actions > Runners > New self-hosted runner > Windows x64; follow the shown commands in a
   folder without spaces (they download the runner and register it with a one-time token).
2. When `config.cmd` asks for labels, add `gpu` (the runner also has `self-hosted` and `windows`).
3. Run it as a service or with `run.cmd` while you want tests to run. It needs Git, PowerShell, an NVIDIA driver and
   internet access (the parts for its card are downloaded at each run; the test clip once into the runner's tool cache).
4. Set the repository variable `PUSHMPC_GPU_RUNNER` = `true`.

The job installs the build into a scratch folder with `-NoMpcHc -NoRegister -NoTask` (nothing of the PC's MPC-HC or
PushMPC changes), downloads a public test clip (Big Buck Bunny, 10 s, 1080p) and runs `pushcore_gpu_harness` with
VFG at 2x and 4x; it fails on any count, order, timestamp or size error. A self-hosted runner runs code from the
repository's workflows: keep it for this repository only and do not enable it for forks' pull requests.

A release never contains the other makers' parts; see [release model](release-model.md). `install -PackageCache <folder>` takes
their downloads from a folder that has them already.

NVIDIA's Optical Flow SDK interface headers (`NvOFInterface\nvOpticalFlowCommon.h`, `nvOpticalFlowD3D12.h`, the version
the engine's `scripts/ci/fetch-sdks.ps1` names; from NVIDIA's developer site) in `deps\nvof-sdk` or `PUSHMPC_NVOF_SDK`
build the engine's hardware optical flow in. NVIDIA VFG needs it: without it VFG fails with "failed backend 2" and Auto falls back to
DLSS-G. `pushmpc-install.ps1 stage` records it in the core manifest (`nvof=1` or `nvof=0`; `pushcore.dll`'s version
resource has `PushCoreFeatures` = `nvof` or `no-nvof`), and `stage -RequireNvof` refuses a core without it. The
headers are never published.

Environment overrides: `PUSHMPC_DEPS`, `PUSHMPC_PUSHFPS_SRC`, `PUSHMPC_BUILD_DIR`.

Before publishing anything: `scripts\check-public.ps1` (needs a local `scripts\check-public.patterns.local`, never
published) scans every file git tracks (`git ls-files`, so run it after `git add`) for personal data. The whole
branch is public, so this is everything a push publishes.

## How Setup works

Setup (`PushMPC-Setup.exe`) runs `scripts/pushmpc-install.ps1 install` from its payload; on Linux `setup.sh` runs
`install.sh` and the other installers. What they do besides the player settings:

- **Auto plan:** the GPU family (pushcore's rules), the frame generation order and upscaler per route, logged and saved
  as `auto-plan.json` (`pushmpc-install.ps1 autoplan [-Apply]`; Linux `setup.sh plan`, `auto-plan.txt`).
  `PUSHMPC_TEST_GPU="<vendor>:<device>:<name>"` stands in for the GPU in tests.
- **PushFlow runtime (pmml):** the component engine (Windows) and `pmml/scripts/fetch_runtime.py` (Linux) fetch ONNX
  Runtime and the execution provider for the GPU by the pins in `scripts/ml-runtime-pin.json` (nuget.org, pypi.org,
  SHA-256 checked) into `%LOCALAPPDATA%\PushMPC\pmml` / `~/.local/share/pushmpc/pmml`: TensorRT-RTX on RTX, OpenVINO on
  Intel, MIGraphX on Linux AMD with ROCm. Other GPUs keep DirectML. `pmml.txt` in the runtime's
  `runtime\experimental\pushflow` folder tells pushcore which provider to use (a measurement in `pmml-autobench.json`
  wins). Switches: `-Pmml No`, `--no-pmml`.
- **The other makers' parts:** the component engine brings what this card can use; see [release model](release-model.md#install).
- **Repair and update keep the first install's choices:** choices about parts are the component engine's records, the others (`choices`: plex, mpvbuild, libmpv) are in Setup's
  state; a later run whose options are still `Auto` (Setup's Repair and Update, quiet or not) follows them, so it never
  adds a download the first install did not have. `-Pmml Yes` / `-PlexSwap Yes` ask for one explicitly.
- **Plex:** two routes, never both (state `plexNative` / `plexSwap`). First the proxy: the optional `plexnative`
  component (mpv.yml's `plexnative` artifact: proxy `avfilter-8.dll`, `pushmpc-avfilter-8.*.dll`,
  `pushmpc_engine.dll`, staged with `-PlexNative`) installed by `routes/mpv/install/pushmpc-plex-native.ps1 install -Json
  -AllowBoth` (elevated once), which renames Plex's `avfilter-8.dll`, writes its own `mpv.conf` block and self-tests
  through Plex's own libmpv; mpv-integration then leaves that Plex alone. If the self-test fails, the proxy is
  uninstalled and `scripts/pushmpc-plex.ps1` replaces Plex's `libmpv-2.dll` with a VapourSynth-enabled libmpv
  (shinchiro's mpv build, SHA-256 pinned) after its own self-test, on tested Plex versions only (`$Tested`), with a
  backup; after a Plex update, `pushmpc-install.ps1 recheck` (started hidden, as the user, when a PushMPC player
  starts: the filter or `pushmpc.lua`; a UAC prompt only when a route must go back in; no logon task) re-applies
  whichever route was installed, and the libmpv swaps of the other players the same way; mpv-integration then writes
  PushMPC's block and `tls-ca-file=<Plex>\resources\cacert.pem` into Plex's `mpv.conf`. Uninstall reverses whichever
  ran. `-PlexSwap No` declines both; `PUSHMPC_TEST_PLEX_PROXY=fail` forces the fallback in tests.
- **Plex on Linux (Flathub):** the tarball's `plex/` holds `pushmpc_preload.so` and `pushmpc-plex-selftest` (built in
  the release's manylinux job from `routes/mpv/hook/pushmpc_preload.c` and `libmpv_host.c`), `pushmpc-plex-linux.sh`, and
  symlinks to the native hook's `libpushmpc-avfilter-8.*.so` and `libpushmpc_engine.so` (`PUSHMPC_PLEX_DIR` for
  make-tarball.sh). setup.sh runs `pushmpc-plex-linux.sh install --from plex --json` when a Plex Flatpak is installed;
  a target that is not `installed` is uninstalled again; state `plex`. Snap Plex is skipped.
- **VLC, Kodi:** optional `vlc` and `kodi` components (`stage -VlcPlugin`, `-KodiPackage`), installed by
  `routes/vlc/install/pushmpc-vlc.ps1` and `routes/kodi/install/install.ps1` when the player is found.
- **Linux mpv:** `setup.sh` tries the native hook first (`routes/mpv/install/pushmpc-native.sh`); when it does not activate
  in the distro's mpv, the VapourSynth route (`install.sh`) is used instead, never both.
- **Capture mode:** `scripts/pushmpc-capture.ps1` installs its own PushFPS into `%LOCALAPPDATA%\PushMPC\capture\PushFPS`
  (PushFPS's installer with `-InstallDir`, `-NoShortcuts` and its own TEMP), so logs, caches and `runtime_local` stay in
  that folder; it starts PushFPS with `--data-dir`, `--no-update-check`, `QML_DISK_CACHE_PATH` and TEMP inside it, and
  opens the player's window directly (`screen:0:<hwnd>:0:0:2:0:0:0:0`) on tested PushFPS versions. `-Capture On|Off`.
- **CI:** `.github/workflows/integrations.yml` (`jobs` = `setup`) runs Setup headless on windows-2025 and `setup.sh` in Arch with players from
  their packages, and checks that uninstall leaves nothing behind.
- **Community unlocks:** the unlocks and ports (the SF Neural Rendering build for RTX 20-50, the DLSS-G
  unlocks for RTX 30/40, the AMD Neural Rendering runtimes) are installed by default; `-ExperimentalExtras No` leaves them
  out.

## Setup and script options

Setup runs the same steps as the script install, which also works from a release zip: `Install-PushMPC.cmd`, or
`powershell -ExecutionPolicy Bypass -File pushmpc-install.ps1 install`.

`PushMPC-Setup.exe` options for scripted installs: `--quiet` (no window), `--install-dir <folder>`,
`--package-cache <folder>` (a folder that already holds the parts' downloads), `--no-existing` (never take files from an installed
PushFPS or Veyra), `--repair`, `--uninstall`, `--dry-run`, `--mpv-build`; `--gpu` prints the graphics card Setup plans for and what its parts weigh, and exits.

Script options about parts: `-Pmml`, `-Xess`, `-AnimeUpscalers`, `-ExperimentalExtras`, `-ComponentChoice "<part>=removed|wanted|auto"`,
`-PackageCache <folder>`, `-NoExisting`. See [release model](release-model.md#install).

Install layout, all under `%LOCALAPPDATA%\PushMPC`:

| Folder | What |
|---|---|
| `filter` | `PushMpcFilter.ax`, `PushMpcExit.dll`, the installer script and helpers |
| (top level) | `PushMpcUpdater.exe`, `PushMpcSetup.exe` (repair, update, uninstall from Windows Apps), `auto-plan.json` |
| `core` | `pushcore.dll`, its shaders, `pushcore_hip_preflight.exe` (AMD) |
| `runtime` | the parts pushcore loads: FFmpeg, the NVIDIA, AMD and Intel components, PushFlow, RIFE |
| `pmml` | the AI runtimes and models the parts share |
| `vsplugin`, `vapoursynth` | the VapourSynth filter and VapourSynth (only when an mpv-family player was found) |
| `vlc`, `mpv-native`, `plex`, `capture` | the VLC module, PushMPC's own mpv, Plex backups, capture mode's own PushFPS |
| `previous` | the version before the last update (rollback) |
| `logs` | logs (kept on uninstall; the last 20 playbacks, at most 50 MB) |

Other script actions: `status [-Verify]`, `update -ReleaseManifest release.json`, `uninstall [-KeepSettings]`,
`rollback -Component filter|core`, `plan`, `vc-files`, `autoplan [-Apply]`.

## What Setup changes in each player

- **MPC-HC:** "PushMPC Filter" in External Filters (Prefer). MPC Video Renderer's HDR options (local tone mapping on,
  type Spline, display nits = the peak of the display it plays on), with the previous values kept in `MpcVrBackup`;
  uninstall restores the tone mapping on/off and type, and leaves the display nits as the active HDR profile set them; `ManageMpcVr` = 0 (DWORD) under `HKCU\Software\PushMPC` stops PushMPC from managing them. SVP's VapourSynth
  filter is disabled while PushMPC is installed (its interpolation would stack) and enabled again on uninstall.
- **MPC-BE:** `HKCU\Software\MPC-BE\ExternalFilters\NNN` "PushMPC Filter" (Prefer, NV12 and P010 inputs), and MPC Video
  Decoder's `HwDecoder` = 2 (D3D11 copy-back; D3D11 native leaves no room for a filter) under
  `HKCU\Software\MPC-BE\Filters\MPC Video Decoder`, previous value restored on uninstall unless changed since. INI mode
  (`mpc-be64.ini`) is detected and left alone. MPC-HC and MPC-BE share one MPC Video Renderer registration.
- **PotPlayer:** "PushMPC Filter" in `HKCU\Software\DAUM\PotPlayerMini64\Override` (Prefer) in front of the list's end
  marker, plus LAV Video Decoder after it when LAV Filters is installed (it passes HDR mastering data and MaxCLL on).
  Uninstall restores the list exactly. INI mode (`PotPlayerMini64.ini`) is left alone. PushMPC cannot ask PotPlayer to
  reopen a file, and the G-SYNC button covers MPC-HC and MPC-BE only.
- **mpv family:** see [mpv and mpv-based players](players-mpv.md).
- **Variable refresh for the players:** one switch (`logic/vrr/switch.h`, the setting `VrrSwitch`) with a back end per
  driver or system (`schema/vrr.json`): NVIDIA's profiles of the players, Intel's per-program feature, Windows' entry
  of a program. A row marked `film` (AMD's FreeSync, which is a whole
  screen's) is on only while a film plays on that screen (`logic/vrr/film.h`, run by the player's screen host).
  Each keeps the old value before it writes; `PushMpcUpdater.exe --vrr-off` puts all of them back, which
  is what the uninstaller runs.

## The updater

`PushMpcUpdater.exe` reads the release list of this repository, checks `release.json` against `release.json.sig` with
the public key built into it, and downloads only the components whose version changed (and Veyra's package when a
release pins a new one), each checked by SHA-256 and resumable. It installs at once when no player has PushMPC loaded;
otherwise the task `\PushMPC\Apply pending update` (current user only; it exists only while automatic updates are on)
installs it when the player is closed or at the next sign-in. A new filter is registered and loaded once as a test; if
that fails, the previous version in `previous\` is put back and that release is not tried again. Automatic updates
start from the DirectShow filter only (MPC-HC, MPC-BE, PotPlayer); the filter passes its player's process
(`--parent-pid`), and the updater stops when that player exits.

    PushMpcUpdater.exe --check | --download | --apply | --status | --sync-task

Settings and status under `HKCU\Software\PushMPC\Update`: `Enabled` (DWORD, 0 = off), `Status`, `Message`,
`AvailableVersion`, `LastCheck`; log `%LOCALAPPDATA%\PushMPC\logs\updater.log`.

## Linux and macOS

- **Linux tarball:** `packaging/linux/make-tarball.sh` (built by release.yml in manylinux_2_28 for x86_64 and aarch64).
  `setup.sh --help` lists its actions; `PUSHMPC_TEST_GPU`, `PUSHMPC_TEST_VULKAN`, `PUSHMPC_TEST_NVIDIA_DRIVER` and
  `PUSHMPC_TEST_UNAME` (with `PUSHMPC_TEST_MAC_ARCH`) stand in for the hardware in tests (`integrations/linux/tests/setup.tests.sh`).
- **VLC on Linux, hardware decoding:** the installer tests VLC's hardware decoding with PushMPC and writes the result to
  `hw-selftest.txt` in the plugin folder (`pushmpc-vlc.sh selftest-hw` runs it again). Zero-copy VA-API display needs
  Mesa 25.1 or newer, or an X server with DRI3; otherwise the installer sets `avcodec-hw=vaapi_drm`; if no hardware path
  passes, software decoding stays on.
- **macOS (Homebrew):** this repository is the tap; `Formula/pushmpc.rb` builds the VapourSynth plugin with the
  VideoToolbox and ML backends, the mpv helper, the IINA bridge and `pushmpc-setup`, and carries the Plex for Mac
  archive. The release fills in its asset URLs (`scripts/update-packages.py`); `.github/workflows/apple.yml` (job
  `homebrew`) tests the tap route from the checkout; see [packaging/homebrew/README.md](../packaging/homebrew/README.md).
