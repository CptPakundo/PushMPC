# Release model: PushMPC never ships NVIDIA's files

A PushMPC release contains only PushMPC's own work:

| In the release | What |
|---|---|
| `PushMPC-Setup.exe` | the installer for end users: one file with the `filter` and `core` components (and the optional `vsplugin`) inside |
| `PushMPC-<v>.zip` | the same for a script install: `pushmpc-install.ps1`, `Install-PushMPC.cmd`, `filter\`, `core\` |
| `filter\` | `PushMpcFilter.ax`, `PushMpcExit.dll`, `PushMpcUpdater.exe`, the installer script and `release-key.xml` (used by update, repair and uninstall), `manifest.txt` |
| `core\` | `pushcore.dll` and its compiled shaders, `pushcore_hip_preflight.exe`, `manifest.txt` |
| `vsplugin\` (optional, preview) | the mpv route: `pushmpc_vs.dll`, `pushmpc.vpy`, `mpv-integration.ps1`, `vapoursynth-pin.json`, `manifest.txt`; marked `optional` in `release.json`, installed by Setup only when it finds mpv or SMPlayer |
| `PushMPC-filter-<v>.zip`, `PushMPC-core-<v>.zip`, `PushMPC-vsplugin-<v>.zip` | the components (the updater downloads filter and core; vsplugin is updated by a newer Setup) |
| `release.json`, `release.json.sig` | the release manifest (component versions, relative URLs, SHA-256, Veyra's package reference) and its signature |

The **runtime** (FFmpeg, the NVIDIA or AMD components that pushcore loads, and PushFlow) is never part of a release. It
comes from **Veyra's official runtime package** for the GPU (NVIDIA or AMD, `-Gpu`), the same packages PushFPS's own
installer uses, and PushFlow from PushFPS's own release: reused from an installed PushFPS / Veyra when every file
matches its pinned SHA-256, else downloaded at install time.

| Source | Pinned | Gives |
|---|---|---|
| `Veyra-2.2.5-NVIDIA-win64-portable.zip` (Veyra's release v2.2.5) | zip SHA-256 `33570E69...6ECA5E4E` and every file's SHA-256 | NVIDIA runtime, FidelityFX |
| `Veyra-2.2.5-AMD-win64-portable.zip` (Veyra's release v2.2.5) | zip SHA-256 `64E59F6B...1B5F1B52` and every file's SHA-256 | FidelityFX, AMD Neural Rendering runtimes |
| PushFPS's release zip (its tag, SHA-256 and size: `scripts/runtime-pins.json` PushFlow), or an installed PushFPS (4.2.0 or newer: the same PushFlow files) | every PushFlow file's SHA-256 | PushFlow (ONNX Runtime, DirectML, RIFE models) |
| VapourSynth R82's wheel (PyPI; the one inside its portable zip) and the Python embeddable package its portable installer targets (python.org; versions in `scripts/vapoursynth-pin.json`), only for the mpv route | each archive's and every file's SHA-256 | the component rows `vapoursynth` and `vapoursynth-python` in `%LOCALAPPDATA%\PushMPC\vapoursynth` (the wheel's files in `lib\site-packages`) |

## Install

`PushMPC-Setup.exe` (a small native program, per user, no administrator rights) unpacks its `filter` and `core` into a
temporary folder and runs the bundled `pushmpc-install.ps1` hidden, reading its progress: the script is the one
implementation of the steps below. Setup adds what a script cannot do well: it closes MPC-HC on request, downloads
Veyra's package itself (progress, cancel, resume, SHA-256) before the script runs, writes the Windows Apps entry
(`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC`: name, version, publisher "PushMPC (community)",
icon, size, `UninstallString`) and keeps a copy of itself as `%LOCALAPPDATA%\PushMPC\PushMpcSetup.exe`, which runs as
Repair / Update / Uninstall. The script install still works from the release zip:

    Install-PushMPC.cmd            (or: powershell -File pushmpc-install.ps1 install)

1. The installer names the pinned package: asset, Veyra's release page and its SHA-256 (pinned when this PushMPC release
   was built, as PushFPS pins it).
2. It looks for that zip in `-RuntimePackage <zip>`, then in `-PackageCache <folder>`, then in its own download folder
   (`%LOCALAPPDATA%\PushMPC\download`). Anything found must match the SHA-256; a mismatch is not used.
3. Otherwise it downloads the zip from Veyra's GitHub release (about 760 MB for NVIDIA, 960 MB for AMD; resumable with curl), checks the SHA-256
   and deletes the file on a mismatch.
4. It extracts only the files PushMPC uses (NVIDIA: 20 files and four folders; AMD: 8 files and two folders; plus
   the package's licence texts) into `runtime\`. No other file of the package is unpacked. Before any download it
   looks for an installed PushFPS or Veyra holding exactly these files (`-NoExisting` skips that).
5. Licence handling, as in PushFPS's installer:
   - every NVIDIA file PushMPC needs must be an original with a valid NVIDIA signature, or the installer stops (the
     package is not the expected one);
   - NVIDIA files that are not signed originals (community builds and unlocks, such as the SF Neural Rendering slot for
     RTX 20-50 or the DLSS-G files for RTX 30/40) and the AMD Neural Rendering runtimes are installed by default;
     `-ExperimentalExtras No` leaves them out;
   - the package's `LICENSE`, `THIRD_PARTY_NOTICES.md` and `licenses\` (NVIDIA's licences under `licenses\nvidia-*`)
     go into the runtime folder with the files.
6. `runtime\manifest.txt` records the package (asset, URL, SHA-256), the file-list revision and the extras choice.
   The filter checks it against the core's `requires-runtime` before loading anything.

The runtime is prepared before the filter and core are replaced, so a failed download leaves an installed PushMPC as
it was.

## Update

The updater, `%LOCALAPPDATA%\PushMPC\PushMpcUpdater.exe`, reads the feed:

| Channel | Feed |
|---|---|
| Stable (default) | `https://github.com/CptPakundo/PushMPC/releases/latest/download/release.json` (GitHub's latest release, never a pre-release) |
| Beta | the newest release in GitHub's release list that carries a `release.json`, pre-release or not (tags `vX.Y.Z-beta.N`); if GitHub's API is unavailable, the stable feed |

Settings in `HKCU\Software\PushMPC\Update` (all optional): `Enabled` (DWORD, 1), `Channel` (`Stable` / `Beta`),
`FeedUrl` (another feed: a URL, a `file://` URL or a folder), `BetaFeedUrl`, `AllowUnsigned` (DWORD, 0 in release
builds). Status for the property page: `LastCheck` (UTC, ISO 8601), `Status` (`UpToDate`, `Available`, `Downloaded`,
`Error`), `AvailableVersion`, `Message`; also `LatestVersion`, `InstalledVersion`, `LastApply`, `FailedVersion`.

| Command | Does |
|---|---|
| `--check` | fetches `release.json` and `release.json.sig`, verifies the signature with the release key built into the updater, compares the component versions with the installed `manifest.txt` files, writes the status |
| `--download` | `--check`, then each changed component: its zip (relative URLs resolve to `<repository>/releases/download/<tag>/`), resumable, SHA-256 checked, unpacked into `staging\<component>-<version>` and checked file by file against its manifest; a new runtime pin: Veyra's package (resumable, SHA-256), then the release's own installer script builds `staging\runtime-<version>` (`pushmpc-install.ps1 plan` / `prepare-runtime`). What is already staged and whole is taken as it is; a staged component of an older release is removed |
| `--apply` | when no process has a file of `filter`, `core` or `runtime` loaded (MPC-HC, MPC-BE or any other): a new runtime is checked where it is staged (if only a file from Microsoft is missing because it could not be downloaded, nothing is installed, the staged folders stay and the next check fetches that file); then `<component>` to `previous\<component>`, staging to `<component>`, runtime first, filter last; then the filter is registered and loaded once in a child process (`DllGetClassObject`), and the core image is checked; any failure puts all of them back and marks the release as failed. Otherwise the update stays in `pending.json` (the same file `pushmpc-install.ps1 apply-pending` reads) |
| `--auto` | what the filter starts, at most once a day after stable playback, detached and at background priority, with `--parent-pid` of its player: apply a pending update, then (if the last check is 24 h old) check, download, apply. When that player exits, a download is cancelled (it resumes next time) and no install starts; a swap already begun finishes |
| `--sync-task` | registers or removes the logon task below so that it follows `Enabled` (the installer script, Setup and the settings page call it when the setting changes) |

Automatic updates start only from the DirectShow filter, so only in MPC-HC, MPC-BE and PotPlayer. The other routes
(mpv, VLC, Kodi, Plex, the Linux and Mac downloads) are updated by a newer Setup (`--repair` / Modify > Update), a new
`setup.sh`, or `brew upgrade pushmpc` and `pushmpc-setup install`.

While automatic updates are on, the per-user task `\PushMPC\Apply pending update` (at logon, least privilege, no
administrator rights) runs `--apply`, so a downloaded update lands even if MPC-HC is rarely opened. With automatic
updates off the task does not exist (and removes itself if it ever runs with them off). The updater replaces itself
from the new `filter\` component. Log: `%LOCALAPPDATA%\PushMPC\logs\updater.log`.

`release.json` (schema 3) lists `filter` and `core` as PushMPC's zips (URL relative to the release + SHA-256) and the
runtime only as a **reference** to Veyra's package, one per GPU vendor:

    { "name": "runtime", "vendor": "NVIDIA", "format": "veyra-package", "version": "veyra-2.2.5-nvidia", "subset": "4",
      "asset": "Veyra-2.2.5-NVIDIA-win64-portable.zip", "repository": "https://github.com/Likely7/Veyra-NRVideo",
      "tag": "v2.2.5", "url": "https://github.com/Likely7/Veyra-NRVideo/releases/download/v2.2.5/...", "sha256": "..." }

Both the updater and `pushmpc-install.ps1 update -ReleaseManifest release.json` refuse a runtime entry that is not
such a reference (format `veyra-package` and a GitHub release URL). The runtime is prepared again only when the package
or the file list changed.

## Signing

`release.json.sig` is the base64 RSA-SHA256 (PKCS#1 v1.5) signature over the exact bytes of `release.json`. The public
key is `app/updater/release-key.xml` (an RSAKeyValue XML), built into `PushMpcUpdater.exe` and copied next to the installer
script. A release build of the updater refuses a manifest without a valid signature (`AllowUnsigned` = 1 allows
unsigned ones for local builds); a manifest whose signature does not match is always refused. The private key never
enters the repository: `scripts\new-signing-key.ps1` writes it to `deps\signing\release-private.xml` (git-ignored) and
the public half to `app\updater\release-key.xml`; GitHub Actions reads the private key from the secret
`PUSHMPC_SIGNING_KEY`. `package` signs with `-SigningKey <xml>`, `PUSHMPC_SIGNING_KEY` or that file, and refuses to
finish if the signature does not verify with `app\updater\release-key.xml`.

The executables are not Authenticode-signed yet (Windows SmartScreen warns on the first run of Setup). The code-signing
hook: `PUSHMPC_CODESIGN` = a command line with `{file}` (for example a `signtool sign ... "{file}"`); `stage` signs the
binaries before their manifests are written and `package` signs `PushMPC-Setup.exe`. In GitHub Actions the optional
secrets `CODESIGN_PFX_BASE64` and `CODESIGN_PFX_PASSWORD` set it up.

## Build pipeline (GitHub Actions)

| Workflow | When | Does |
|---|---|---|
| `release.yml` | a tag `vX.Y.Z` (stable) or `vX.Y.Z-beta.N` (pre-release), by hand, or called by the watch | on `windows-latest`: the engine, Veyra at the tag pinned in `scripts/engine-pin.json` with `patches/engine/` applied and the result checked against the pinned tree (`scripts/engine-tree.ps1`; its dependencies fetched with the pins read from Veyra's own `scripts/ci/fetch-sdks.ps1` at that tag plus the pin file's overrides, `scripts/engine-sdks.ps1`), pushcore, MPC Video Renderer's base classes at the pinned commit, the filter, the updater (release build), `pushmpc_vs.dll` (the optional vsplugin component), `stage` and `package`; then the optional GPU smoke test; then a GitHub release with Setup, the zips, `release.json` and its signature, its body from `docs/release-notes-<version>.md` when that file exists. By hand it runs as a dry run by default (no release, no tag) |
| `pins.yml`, `jobs` = `upstream` | by hand ("Run workflow", optionally with a Veyra and a PushFPS tag; its daily schedule is switched off for now) | compares Veyra's and PushFPS's latest releases with `scripts/engine-pin.json` (`scripts/engine-watch.ps1`): a newer Veyra tag, or a PushFPS release that changes the engine layer's files, opens an issue with the report (the engine patch is carried over by hand; the report marks the rows of the source table `patches/engine/sources.json` whose files changed, so each pick between Veyra's and PushFPS's take on a feature is looked at again); a PushFPS release that changes none of them opens a pull request that moves only the PushFPS pin |

GPU test: hosted runners have no GPU. With the variable `PUSHMPC_GPU_RUNNER` = `true`, a self-hosted Windows runner
labelled `gpu` installs the build into a scratch folder (no MPC-HC change), downloads a public test clip (Big Buck
Bunny, 10 s) and runs `pushcore_gpu_harness` at 2x and 4x; a release is published only if it passes. See
[building](building.md#gpu-runner).

## Release checklist

A release is made from `main`. The README and the release notes link to `blob/main`, `brew tap` reads `Formula/` on
the default branch, and only runs on `main` fill the caches every branch shares, so `main` must hold the released commit.
In this order:

1. **Merge into `main`.** Merge the branch the release was prepared on into `main`, so that `main` is exactly the
   commit to release. Run `scripts\check-public.ps1` (0 findings) before the push: every push is public.
2. **Dry run on `main`.** `gh workflow run release.yml --ref main` (a dry run by default) must build every component;
   its `formula` job shows the formula it would publish. Without the GPU runner (`PUSHMPC_GPU_RUNNER`), its GPU smoke
   test is skipped: no CI job then tests a graphics card's features. Note the run id: the next step tests this build.
3. **CI green on `main`.** A plain push to `main` starts almost nothing (most workflows run on their own branches or by
   hand), and `release.yml` builds the VLC, mpv and Kodi parts without their tests. So dispatch every test workflow on
   `main` (`gh workflow run <file> --ref main`): `core`, `checks`, `integrations`, `mpv`,
   `vlc-plugin`, `kodi-addon`, `vsplugin`, `pmml`, `capture`, `pins` (`verify`, then `resolve`), `vendor`, and
   `apple` (its job metal too when the self-hosted Mac runner is there). Start
   `integrations` with `jobs` = `all` and the dry run's id as `release_run`: without it, its jobs would test another
   build. `apple.yml`'s `homebrew` job (the tap route, built from `main`'s own
   archives) must install and test the formula (`brew install`, `brew test`). Note each run id; all must be green, and
   a skipped job counts as not tested. On a Windows PC with Visual Studio, also run the updater's end-to-end check from
   Git Bash, `py -3 tests/e2e/updater-sandbox.py app/updater/build/bin/PushMpcUpdater.exe` (a throwaway folder and registry
   key; it must print PASS): no CI job runs it.
4. **Tag `main`.** Only with the maintainer's go: tag the commit on `main` that steps 2 and 3 tested (`vX.Y.Z`, or
   `vX.Y.Z-beta.N`) and push the tag. `release.yml` builds and publishes from it. Its Windows on Arm build checks
   itself on the public test clips from the clip cache that step 3's `mpv` and `pmml` runs fill on `main`; a cache
   unused for 7 days is gone, and a cold cache with the clips' host down fails that build, and the release ships without it. So when step 3 is older
   than a few days, dispatch `mpv` (or `pmml`) on `main` again right before tagging.
5. **After publishing.** The `publish` job's step "Homebrew formula on main" commits `Formula/pushmpc.rb` with the
   release's download addresses and SHA-256 values to `main`. It may fail without failing the release (for example
   when `main` is protected), so check that this commit is on `main`. Then install from the published formula on a
   Mac (`brew tap CptPakundo/pushmpc https://github.com/CptPakundo/PushMPC`, `brew install CptPakundo/pushmpc/pushmpc`,
   `pushmpc-setup install`) and open the README's download links, which work only once the release exists.

## Files taken from the package

| File | For |
|---|---|
| `avutil-61.dll`, `swscale-10.dll` | FFmpeg (pushcore imports) |
| `runtime_local\amd\fidelityfx\*` (loader, upscaler, frame generation) | FidelityFX: FSR upscaling, FSR frame generation, the optical flow DLSS-G uses (both packages) |
| `runtime\config\ngx-local.json` | NGX project id (NVIDIA) |
| `runtime\experimental\nvngx_vsr.dll` | RTX Video Super Resolution (NVIDIA) |
| `runtime\experimental\nvngx_truehdr.dll` | RTX Video HDR (NVIDIA) |
| `runtime\experimental\nvngx_dlssg.dll`, `dlssg-lite\`, `fallback-dlssg-310.7\`, `dlssg-kernels\` | DLSS frame generation, its performance mode (RTX 50) and the RTX 30/40 unlock files (NVIDIA) |
| `runtime\experimental\nr-original\nvngx_dlssnr.dll`, `nr-ampere\` | DLSS 5 Neural Rendering: NVIDIA's original runtime (RTX 50), the SF build (RTX 20-50) |
| `runtime\nvidia-vfg\*` (7 files) | NVIDIA VFG frame generation and the RTX VSR styles (Video Effects SDK) |
| `runtime\amd-nr\`, `runtime\amd-nr-rdna3\` | Neural Rendering on RX 9000 (lmxxf) and RX 7000 (RedDuke worker process) (AMD) |
| `runtime\amd-vfg\*` (4 files, AMD package: AMD, Intel and other GPUs) | DirectML frame generation: the VFG model DLL with ONNX Runtime 1.24.4 and DirectML 1.15.4 |
| `runtime\vfg-dml\*` (3 files, NVIDIA package) | ONNX Runtime 1.24.4 and DirectML 1.15.4 (the source of `runtime\rife`'s pair on NVIDIA; frame generation stays on the CUDA route) |
| `runtime\rife\*` (5 files, every vendor; 4 when PushFlow's pair is the source) | RIFE frame generation (SDR, 2X / 3X): a copy of the runtime's ONNX Runtime + DirectML pair and vs-mlrt's `rife_v4.26` / `rife_v4.22_lite` models (pinned download) |
| `runtime\experimental\pushflow\*` (20 files, from PushFPS) | PushFlow frame generation (any DirectX 12 GPU) |
| `LICENSE`, `NOTICE.md`, `THIRD_PARTY_NOTICES.md`, `licenses\*` | the package's licence texts |

Microsoft's Visual C++ runtime does not come from the package. Setup takes it from Microsoft (`runtime-pins.json` `VcRuntime`, x64 and
ARM64) and puts the files beside every DLL that needs them (runtime, PushFlow runtime, VapourSynth), because a clean Windows has none.
`pushmpc-install.ps1 status -Verify` lists any that are missing. The names of those whose download failed go into the runtime manifest
(`unfetched=`): an update that fails its load check only for them waits, with nothing swapped and nothing marked as failed, as long as
a whole version is installed (over a broken one it goes in); the next check tries again, for the installed runtime too. A file the
installed runtime already has (`files`, its own pins) is taken from there, so only a new Microsoft file needs Microsoft's server.

## Building a release

    app\updater\build.cmd                          (PushMpcUpdater.exe; it goes into the filter component)
    pushmpc-install.ps1 stage                  (filter + core from the build outputs)
    pushmpc-install.ps1 package [-ReleaseDir <folder>] [-ReleaseVersion 1.0.1] [-Prerelease] [-SigningKey <xml>]

`package` writes the component zips, `release.json` and its signature, and builds `PushMPC-Setup.exe` with the
components inside (`scripts\build-pushmpc.cmd installer` with the payload). It refuses to finish if any file in the release folder carries
NVIDIA's company name. For a developer's own
machine, `stage -WithRuntime -PackageCache <folder>` also stages the runtime from a zip already on disk; that staged
runtime is used by `install` and never packaged.
