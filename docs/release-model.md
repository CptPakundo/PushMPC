# Release model: PushMPC never ships NVIDIA's files

A PushMPC release contains only PushMPC's own work:

| In the release | What |
|---|---|
| `PushMPC-Setup.exe` | the installer for end users: one file with every part below inside, except PushMPC's own mpv |
| `PushMPC-<v>.zip` | the same for a script install: `Install-PushMPC.cmd`, the parts and the signed list |
| `PushMPC-<part>-<n>.zip` | one package per part (`schema/components.json`, release rows), which the updater fetches alone; `<n>` is the release its files last changed in |
| `lists` | data only: what is downloaded and which SHA-256 it must have |
| `auto-data` | data only: Auto's types and presets |
| `core` | `pushcore.dll` and its compiled shaders, `pushcore_hip_preflight.exe`, the anime upscalers' graphs |
| `core-pushflow`, `core-nvidia-vfx`, `core-dml`, `core-amd`, `core-amd-nr` | the engine's modules, beside the core; an install without one of them works, a release has them all |
| `filter` | `PushMpcFilter.ax`, `PushMpcExit.dll` |
| `app` | the companion app, `PushMpcUpdater.exe`, the installer scripts and `release-key.xml` (used by update, repair and uninstall) |
| `vsplugin`, `vlc`, `kodi-addon`, `plexnative` (optional) | one player's module each, installed when Setup finds the player or the Players page connects it |
| `mpv-build` (optional) | PushMPC's own mpv, one package for x64 and one for Windows on Arm, downloaded when wanted |
| `release.json`, `release.json.sig` | the release manifest (the parts, relative URLs, SHA-256) and its signature. An installed copy keeps both: the number PushMPC shows is the list's |

Everything else is a **part** with its own maker: FFmpeg, the NVIDIA, AMD and Intel components pushcore loads, PushFlow, RIFE,
the AI runtimes and models, VapourSynth. None is in a release. The component engine (`PushMpcUpdater.exe --components`,
`logic/components`) brings the parts your graphics card can use:

| Where | What it says |
|---|---|
| `schema/components.json` | the one list of parts: name, folder, what it needs, which cards get it, and whether it comes by itself, on request or with another part |
| `lists\pins.json` (generated from the pin files in `scripts/`) | each file of each part: its addresses, its size and SHA-256, the maker whose signature it must carry |
| `%LOCALAPPDATA%\PushMPC\components-state.json` | what is installed: each part with its files, sizes and hashes, and who wanted it (you or Auto) |

`pushmpc-install.ps1 plan` names the parts for this PC and changes nothing.

## Install

`PushMPC-Setup.exe` (a small native program, per user, no administrator rights) unpacks its parts into a
temporary folder and runs the bundled `pushmpc-install.ps1` hidden, reading its progress: the script is the one
implementation of the steps below. Setup adds what a script cannot do well: it closes MPC-HC on request, shows the
progress, stops while the parts load when you cancel, writes the Windows Apps entry
(`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC`: name, version, publisher "PushMPC (community)",
icon, size, `UninstallString`) and keeps a copy of itself as `%LOCALAPPDATA%\PushMPC\PushMpcSetup.exe`, which runs as
Repair / Update / Uninstall. The script install still works from the release zip:

    Install-PushMPC.cmd            (or: powershell -File app\pushmpc-install.ps1 install)

1. The installer asks the component engine for this PC's plan (the graphics card, the unlocks switched off, your earlier choices).
2. The engine brings every part of the plan, one after the other. A file that lies whole in its place is kept. Else it looks in
   an installed PushFPS or Veyra (`-NoExisting` skips that), in `-PackageCache <folder>` and in its own download folder, and
   then loads it from its maker's address: of a large zip only the members it needs. Every file must match its pinned SHA-256 and,
   where its maker signs it, carry that signature; otherwise nothing of the part is put in place.
   A .7z archive is unpacked with Windows' tar.exe, or with 7-Zip's pinned extractor where tar.exe cannot read it.
3. A part a card does not use is taken away again when Setup put it there, and a part you removed stays away. With no graphics card
   in sight (a driver being changed) nothing is taken away.
4. Community builds (the SF Neural Rendering slot for RTX 20-50, the DLSS-G files for RTX 30/40, the AMD Neural Rendering
   runtimes and others) are installed by default; `-ExperimentalExtras No` leaves them out. The licence texts come with their parts.
5. Setup adds Microsoft's Visual C++ files beside the programs that need them (below).

The parts come before PushMPC's own are replaced: when one that the core cannot do without does not arrive, an installed
PushMPC stays as it was. Any other missing part is named at the end, and Repair tries again. Each part can also be installed,
repaired, reinstalled and removed alone: `PushMpcUpdater.exe --components run --op install|repair|reinstall|uninstall --id <part>
--install-dir <folder>`.

An install from before the parts (one `runtime` folder with its own `manifest.txt`) becomes this form at the next Setup or Repair:
whole files stay where they are, files no part names any more go.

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
| `--download` | `--check`, then each changed component: its zip (relative URLs resolve to `<repository>/releases/download/<tag>/`), resumable, SHA-256 checked, unpacked into `staging\<component>-<version>` and checked file by file against its manifest. |
| `--apply` | when no process has a file of `filter`, `core` or `runtime` loaded (MPC-HC, MPC-BE or any other): `<component>` to `previous\<component>`, staging to `<component>`, filter last; then the new core and filter are tested, and a failure puts the previous version back. What is tested on the graphics card waits until no other program uses it (exit code 5; `logic/update/card_wait.h`); `--beside` tries it all the same, which only a person asks for. A new core is also tried with the methods that worked with the old one on this PC (DLSS, frame generation, RTX Video, the upscalers): one that no longer works counts as a failure |
| `--auto` | what every start of a player and of the app starts, after stable playback, detached and at background priority, with `--parent-pid` of its player: apply a pending update, then (if the last check is 24 h old) check, download, apply. Then the parts: the makers' newer versions and what a new version's list names are loaded and checked beside the files the film runs on, and go in at the next run that finds nobody using them (another `--auto`, or the logon task's `--apply`). When that player exits, a download is cancelled (it resumes next time) and no install starts; a swap already begun finishes. `--auto --put`, which the open app starts when the last player closes, puts in what is loaded and looks for nothing |
| `--sync-task` | registers or removes the logon task below so that it follows `Enabled` (the installer script, Setup and the settings page call it when the setting changes) |

One updater works at a time. A command that waited two minutes for another one ends with exit code 4 and says so; `--auto` ends at once, without a word.

On Windows every player route asks for the automatic check when a video starts (`platform/os/live_show.h`), and so does the
app when its window opens (`platform/os/updates.h`). Capture mode there runs PushFPS and asks nothing. Linux and macOS have
no automatic check: they are updated by a new `setup.sh`, or by `brew upgrade pushmpc` and `pushmpc-setup install`.

While automatic updates are on, the per-user task `\PushMPC\Apply pending update` (at logon, least privilege, no
administrator rights) runs `--apply`, so a downloaded update lands even if MPC-HC is rarely opened. While something waits for
the graphics card, the task also runs when Windows calls the PC idle. With automatic updates off the task exists only while
something a person asked for waits for the card (else it removes itself if it ever runs with them off). The updater replaces itself
from the new `filter\` component. Log: `%LOCALAPPDATA%\PushMPC\logs\updater.log`.

`release.json` (schema 3) lists `filter` and `core` as PushMPC's zips (URL relative to the release + SHA-256), each with what it needs and
speaks. The parts are not in it: each version's own `lists\pins.json` names them.

An entry of our own parts may carry `inputs`: one hash over the files the part was made from, its pins and the versions of
its compilers and build images (`scripts/toolchain-pin.json`). `node schema/parts.js plan release.json parts.json` compares
it with the sources and says which parts changed; `parts.js record` writes it, with `parts.json`, after a build. What goes
into a part is what its last build read (ninja's records), and for the rest the map in `schema/ci.json` (`parts`). The maps are held by the
builds themselves: each job that builds such a part runs `node schema/parts.js check <name>=<build folder>`, which ends the job when the compiler
read a file the part's map does not name; each job that packs parts runs it on them (`packed=<folder>`), for the files a script only copies, for
who makes each program and library in it (a target, a source or a build script that the part's row names; another maker's file is
listed, not judged), and for the engines a module must have (it says in its own file what it was built with, `ci.json` `has` says what it must have); and
`parts_test` looks at what needs no build (a line that matches nothing, a file no part owns, a source of a plain compiler call and what it includes,
what a Python script imports, a workflow that a part's workflow calls, a folder no job hands over). A part with sources that nothing holds is built anew in every release. The core job's
cache key comes from the same data (`parts.js key`).

A release builds only the parts that changed (`scripts/ci/shared/release-plan.js`, the first job of `release.yml`). The package of
an unchanged part is taken from the last release, must have the SHA-256 its signed list names, and goes into the new release
byte for byte, with its old entry and version number. A new Veyra is an input of every part of the engine, so all of them are built;
one whose finished files then equal those of its last package (`parts.js same`: apart from link time, checksum, signature and our build
stamp) keeps that package, and only its `inputs` are the new ones. The same holds for the parts of the Linux and macOS downloads: `packaging/parts.py`
packs each as an archive of its own, or takes the last release's where it did not change. `package` stops when such a package or the last list is not the signed one,
and when a part of the last release was neither built nor copied. Before it is published, the whole set is installed and loaded
together (`scripts/ci/shared/release-install.ps1`).

What a release holds is one list for every system, `scripts/release-components.txt`: the files of each part, the downloads for people
and every other file. `packaging/whole.py` asks it of the finished packages: each is the one `release.json` names (SHA-256), holds
its files, and lies in the downloads as it is; no name is without its file, and no file without a name. Each job that packs asks
for its system. The job `whole` gathers everything and asks for all of it, in a dry run too, and `publish` puts out exactly that
folder. A new part needs its row there (`release_test` holds the list against `schema/ci.json`).

## Signing

`release.json.sig` is the base64 RSA-SHA256 (PKCS#1 v1.5) signature over the exact bytes of `release.json`. The public
key is `app/updater/release-key.xml` (an RSAKeyValue XML), built into `PushMpcUpdater.exe` and copied next to the installer
script. A release build of the updater refuses a manifest without a valid signature (`AllowUnsigned` = 1 allows
unsigned ones for local builds); a manifest whose signature does not match is always refused. The private key never
enters the repository: `scripts\new-signing-key.ps1` writes it to `deps\signing\release-private.xml` (git-ignored) and
the public half to `app\updater\release-key.xml`; GitHub Actions reads the private key from the secret
`PUSHMPC_SIGNING_KEY`, and only in a run that publishes: a dry run and a test build sign with a key they make for themselves,
which only that build accepts. `package` signs with `-SigningKey <xml>`, `PUSHMPC_SIGNING_KEY` or that file, and refuses to
finish if the signature does not verify with `app\updater\release-key.xml`.

The executables are not Authenticode-signed yet (Windows SmartScreen warns on the first run of Setup). The code-signing
hook: `PUSHMPC_CODESIGN` = a command line with `{file}` (for example a `signtool sign ... "{file}"`); `stage` signs the
binaries before their manifests are written and `package` signs `PushMPC-Setup.exe`. In GitHub Actions the optional
secrets `CODESIGN_PFX_BASE64` and `CODESIGN_PFX_PASSWORD` set it up in a run that publishes.

## Build pipeline (GitHub Actions)

| Workflow | When | Does |
|---|---|---|
| `release.yml` | by hand with the tag to release as, `vX.Y.Z` (stable) or `vX.Y.Z-beta.N` (pre-release); a pushed tag of that form; or called by `integrations.yml` | on `windows-latest`: the engine, Veyra at the tag pinned in `scripts/engine-pin.json` with `patches/engine/` applied and the result checked against the pinned tree (`scripts/engine-tree.ps1`; its dependencies fetched with the pins read from Veyra's own `scripts/ci/fetch-sdks.ps1` at that tag plus the pin file's overrides, `scripts/engine-sdks.ps1`), pushcore, MPC Video Renderer's base classes at the pinned commit, the filter, the updater (release build), `pushmpc_vs.dll` (the optional vsplugin component), `stage` and `package`; then the whole set installed and loaded together, and the optional GPU smoke test; then a GitHub release with Setup, the zips, `release.json` and its signature, its body from `docs/release-notes-<version>.md`, or the newest page's downloads when there is none (`scripts/ci/shared/release-notes.sh`). By hand it runs as a dry run by default (no release, no tag) |
| `pins.yml`, `jobs` = `upstream` | by hand ("Run workflow", optionally with a Veyra and a PushFPS tag; its daily schedule is switched off for now) | compares Veyra's and PushFPS's latest releases with `scripts/engine-pin.json` (`scripts/engine-watch.ps1`): a newer Veyra tag, or a PushFPS release that changes the engine layer's files, opens an issue with the report (the engine patch is carried over by hand; the report marks the rows of the source table `patches/engine/sources.json` whose files changed, so each pick between Veyra's and PushFPS's take on a feature is looked at again). The report also says per engine part whether our patch still applies, and each part it applies to is built and started against the new release in the same run, as a trial; a PushFPS release that changes none of them opens a pull request that moves only the PushFPS pin |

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
   its `whole` job must be green (nothing would be missing), and its `formula` job shows the package files it would commit. It
   does not try the release key: whether the secret fits `release-key.xml` shows only in the release, which stops when it does not. Without the GPU runner (`PUSHMPC_GPU_RUNNER`), its GPU smoke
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
   Git Bash, `py -3 tests/e2e/updater-sandbox.py build/updater/bin/PushMpcUpdater.exe` (a throwaway folder and registry
   key; it must print PASS): no CI job runs it.
4. **Release from `main`, started by hand.** Only with the maintainer's go, and while `main` is still the commit that steps 2 and 3
   tested: `gh workflow run release.yml --ref main -f release_tag=vX.Y.Z -f dry_run=false` (or `vX.Y.Z-beta.N`; `dry_run` is on
   unless you say so). The run builds the commit `main` stands on at the start, and its job `publish` makes the tag on that commit
   together with the release: don't make the tag yourself. A tag that is there already is taken only if it stands on
   that commit; else the run stops before it builds. Don't count on pushing a tag instead: the workflow listens for one, but our
   commits say `[skip ci]`, and GitHub may then start nothing for a push whose newest commit says so (not tried with a tag). Its
   Windows on Arm build checks
   itself on the public test clips from the clip cache that step 3's `mpv` and `pmml` runs fill on `main`; a cache
   unused for 7 days is gone, and a cold cache with the clips' host down fails that build, and with it the release. So when step 3 is older
   than a few days, dispatch `mpv` (or `pmml`) on `main` again right before the release.
5. **After publishing.** The `publish` job's last step commits `Formula/pushmpc.rb` and the AUR's, Scoop's and winget's files
   (`packaging/`) with the release's download addresses and SHA-256 values to `main`. When it fails (for example because `main`
   is protected), the release is out all the same and the run is red: run `scripts/update-packages.py release` by hand and
   commit. Then install from the published formula on a
   Mac (`brew tap CptPakundo/pushmpc https://github.com/CptPakundo/PushMPC`, `brew install CptPakundo/pushmpc/pushmpc`,
   `pushmpc-setup install`) and open the README's download links, which work only once the release exists.

## Microsoft's Visual C++ files

Setup takes Microsoft's Visual C++ runtime from Microsoft (`runtime-pins.json` `VcRuntime`, x64 and
ARM64) and puts the files beside every DLL that needs them (`runtime`, `pmml`, VapourSynth), because a clean Windows has none.
`pushmpc-install.ps1 status -Verify` lists any that are missing, `pushmpc-install.ps1 vc-files` adds them (the updater runs it after it
brought parts). A file that could not be downloaded is a warning, and the next Setup tries again. A file the install already has
(`files`, its own pins) is taken from there, so only a new Microsoft file needs Microsoft's server.

## Building a release

    app\updater\build.cmd                          (PushMpcUpdater.exe; it goes into the app part)
    pushmpc-install.ps1 stage                  (every part from the build outputs)
    pushmpc-install.ps1 package [-ReleaseDir <folder>] [-ReleaseVersion 1.0.1] [-Prerelease] [-SigningKey <xml>]

`package` writes the parts' zips, `release.json` and its signature, and builds `PushMPC-Setup.exe` with the
parts inside (`scripts\build-pushmpc.cmd installer` with the payload). It refuses to finish if any file in the release folder carries
NVIDIA's company name.
