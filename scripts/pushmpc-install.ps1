<#
  PushMPC installer: per user, no administrator rights, no PushFPS installation needed.

  Usage:
    pushmpc-install.ps1 install   [-StageDir <dir>] [-InstallDir <dir>] [-PackageCache <dir> | -RuntimePackage <zip>]
                                  [-ExperimentalExtras Ask|Yes|No] [-DryRun] [-NoMpcHc]
    pushmpc-install.ps1 update    -ReleaseManifest <release.json> [-PackageCache <dir>] [-AllowUnsigned] [-DryRun]
    pushmpc-install.ps1 apply-pending          (finish an update that waited for MPC-HC to close)
    pushmpc-install.ps1 rollback  -Component filter|core|runtime
      (install, update, apply-pending and rollback all through PushMpcUpdater.exe --apply, the one apply path: checks, self-tests, rollback on failure)
    pushmpc-install.ps1 uninstall [-KeepSettings]
    pushmpc-install.ps1 status    [-Verify]
  Used by PushMPC-Setup.exe and PushMpcUpdater.exe (-Machine: "@@kind|text" lines instead of coloured text):
    pushmpc-install.ps1 plan            [-ReleaseManifest <json>]   what install/update needs from the network (no change)
    pushmpc-install.ps1 prepare-runtime -ReleaseManifest <json> [-PackageCache <dir>]   stage the release's runtime (no manifest: complete the installed one)
    pushmpc-install.ps1 gpu-vendor      which vendor's runtime package this PC takes (a swapped graphics card included)
    pushmpc-install.ps1 autoplan [-Apply]  Auto's engine choice for this PC per player route (-Apply: write auto-plan.json
                                        and pmml.txt as install does, e.g. after a GPU change)
  What install does on its own, with no questions: every player it finds gets PushMPC's native route (MPC-HC, MPC-BE,
    PotPlayer; the mpv family through mpv-integration.ps1, Stremio and Plex included; VLC when the build has the VLC
    module), PushFlow's runtime for this GPU goes into <InstallDir>\pmml (the component rows pmml-<ep>:
    TensorRT-RTX on RTX, OpenVINO on Intel; -Pmml No declines it), Auto's engine choice is logged and saved as
    auto-plan.json, PushFlow's pmml.txt is written from it, AMD
    FSR SDK 2.4 is fetched on Radeon RX 6000 / 7000 / 9000 (-FidelityFx Package declines it), and capture mode
    (pushmpc-capture.ps1, PushFPS's window capture) is switched on only for players without a native route
    (-Capture Auto|On|Off). -NoVlc skips VLC. Tests: PUSHMPC_TEST_GPU="<vendor>:<device>:<name>" stands in for the GPU.
  Test switches: -NoMpcHc (no MPC-HC, MPC-VR or NVIDIA profile change), -NoRegister (no regsvr32), -NoTask (no logon task),
    -NoMpcBe, -NoPotPlayer, -NoMpv (no MPC-BE, PotPlayer, mpv / SMPlayer change). One player's setup step alone against a fake root:
    step-install / step-uninstall (below) with -InstallDir <scratch> [-DryRun]; -PlayerRegRoot <HKCU:\...> puts MPC-HC's, MPC-VR's, MPC-BE's, PotPlayer's and the backup keys
    under a test key; MPC-BE -MpcBeExe <fake mpc-be64.exe>; PotPlayer -PotPlayerExe <fake exe>; the mpv route
    -StageDir <stage> -InstallDir <root>\AppData\Local\PushMPC -MpvRoot <root> (mpv-integration.ps1 -Root)
    pushmpc-install.ps1 step-install | step-uninstall -Part <a players.json setup id> -InstallDir <dir> [-StageDir <dir>]   that one step, for the component engine
  mpv route (preview): the optional "vsplugin" component (pushmpc_vs.dll, pushmpc.vpy,
    mpv-integration.ps1, vapoursynth-pin.json) is staged only when pushmpc_vs.dll is built. Install adds it, fetches the
    catalogue's VapourSynth rows (unless there is one already) and runs
    mpv-integration.ps1 -Action Install -RuntimeOnPath, only when mpv or SMPlayer is found; uninstall reverses it.
  For building releases (from a source checkout):
    pushmpc-install.ps1 stage     [-StageDir <dir>] [-WithRuntime -PackageCache <dir> | -RuntimePackage <zip>] [-RequireNvof]
                                  (-RequireNvof: fail when pushcore.dll is built without NVIDIA optical flow; release.yml)
    pushmpc-install.ps1 package   [-StageDir <dir>] [-ReleaseDir <dir>]
    pushmpc-install.ps1 repack-runtime  -Gpu NVIDIA|AMD -RuntimePackage <Veyra portable zip> -OutDir <dir>
    pushmpc-install.ps1 repack-pushflow -RuntimePackage <PushFPS win64 zip> -OutDir <dir>
                                  the pinned upstream parts as PushMPC's own release assets: only the files PushMPC uses, each
                                  checked against its per-file pin (one that differs or is missing: all listed, nothing written),
                                  read back after writing; pushmpc-parts.json inside, <zip>.sha256 beside it

  Release model: PushMPC never ships NVIDIA's files. A PushMPC release holds the filter, the core and this installer.
  The runtime (FFmpeg and the NVIDIA components pushcore loads) comes from Veyra's official runtime package, which
  this installer downloads from Veyra's own GitHub release at install time, checks against the SHA-256 pinned for
  this release, and from which it extracts only the files PushMPC uses. -PackageCache <dir> (a folder that already
  holds that zip, e.g. from an earlier download) or -RuntimePackage <zip> skips the download; the SHA-256 is checked
  either way. A release manifest refers to the runtime as that Veyra package (url + sha256), never as files of ours.

  Layout (%LOCALAPPDATA%\PushMPC), one versioned component per folder, each with manifest.txt:
    filter\    PushMpcFilter.ax + PushMpcExit.dll           (registered per user from this path)
    core\      pushcore.dll + shaders\*.dxil                (built from the PushFPS source named in its manifest)
    runtime\   the subset of Veyra's official runtime package that pushcore loads (FFmpeg, NVIDIA components)
    previous\<component>\   the version before the last swap (rollback)
    staging\<component>-<version>\   an update waiting for MPC-HC to close (pending.json)
    state.json  what this installer changed outside its folder (MPC-HC / MPC-BE entries, a VapourSynth entry it disabled)
  manifest.txt: key=value lines, then "file <sha256> <size> <relative path>" per file.

  The runtime comes from Veyra's official release package, as PushFPS's own installer gets it: pinned SHA-256,
  verified before use; NVIDIA files that are not NVIDIA-signed originals (community-modified, e.g. the RTX 30 DLSS 5
  Neural Rendering slot) are "experimental extras", left out unless chosen (-ExperimentalExtras Yes, or yes when asked).

  Works with Windows PowerShell 5.1 and PowerShell 7.
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0, Mandatory = $true)]
    [string]$Action,   # checked once the players table is loaded (the test actions come from it)
    [string]$Part = '',   # step-install / step-uninstall: which setup step
    [string]$StageDir = '',
    [string]$InstallDir = '',   # default: the data root from the names table (filled after it loads)
    [string]$RuntimePackage = '',
    # repack-runtime / repack-pushflow: where PushMPC's own release assets are written (release packaging only)
    [string]$OutDir = '',
    # a folder that may already hold Veyra's package zip (checked by SHA-256 before use); no default
    [string]$PackageCache = '',
    # release packaging only: the previous release's runtime folder (or its manifest.txt); the DLLs it lists that the new runtime
    # drops on purpose go into the new manifest's removed= key. No default: never the installed runtime (the updater's drop rule
    # would then accept every missing DLL)
    [string]$PreviousRuntimeManifest = '',
    # stage: also stage the runtime subset (developer builds; a release never contains it)
    [switch]$WithRuntime,
    [string]$ReleaseDir = '',
    # release packaging only: the folder with the release's Linux and macOS downloads (*-<version>.tar.gz), listed in release.json
    [string]$Downloads = '',
    [ValidateSet('Ask', 'Yes', 'No')]
    [string]$ExperimentalExtras = 'Yes',   # unlocks and community ports are on by default (No leaves them out)
    [ValidateSet('Auto', 'NVIDIA', 'AMD')]
    [string]$Gpu = 'Auto',
    # AMD's FidelityFX DLLs: Package = the runtime package's SDK 2.3.0 set, Sdk240 = AMD FSR SDK 2.4.0 (upscaler 4.1.2: FSR 4.1 on
    # RX 6000 too; runtime-pins.json FidelityFX, pinned, AMD-signed), Auto = Sdk240 on an AMD GPU unless the unlock Fsr4Int8 is
    # switched off (PUSHMPC_DISABLE_FSR4INT8=1 or HKCU\Software\PushMPC\Unlocks Fsr4Int8 = 0)
    [ValidateSet('Auto', 'Package', 'Sdk240')]
    [string]$FidelityFx = 'Auto',
    # Intel's XeSS DLLs (XeSS SR, XeSS frame generation, XeLL; the catalogue's xess row, Intel SDK 3.0.2, pinned, Intel-signed) into
    # runtime\runtime_local\intel\experimental: Auto = on an Intel GPU, and on the GPUs without a better frame generation or
    # upscaler (GeForce GTX, Radeon RX 5000 and older, other GPUs; XeSS runs on every Shader Model 6.4 GPU, XeSS SR on DP4a),
    # unless both unlocks XessFg and XessSr are switched off; Yes = on any GPU; No = never. pushcore's self-tests decide.
    [ValidateSet('Auto', 'Yes', 'No')]
    [string]$Xess = 'Auto',
    # reuse an existing PushFPS / Veyra install's files as hard links (same volume) instead of copies
    [switch]$LinkExisting,
    # never reuse an existing install's files (always the package)
    [switch]$NoExisting,
    [string]$ReleaseManifest = '',
    [ValidateSet('filter', 'core', 'runtime', 'vsplugin')]
    [string]$Component = 'filter',
    [switch]$AllowUnsigned,
    [switch]$DryRun,
    [switch]$NoMpcHc,
    # tests: the key every DirectShow player's settings path (players.json setup regRoot, rendererRoot) and Setup's backups
    # of their values are put under
    [string]$PlayerRegRoot = 'HKCU:',
    # MPC-BE: skip it; tests: a fake mpc-be64.exe (counts as installed)
    [switch]$NoMpcBe,
    [string]$MpcBeExe = '',
    [switch]$NoPotPlayer,
    [string]$PotPlayerExe = '',
    [string]$PotLavPath = '',
    # mpv route: skip it; tests: a fake root for mpv-integration.ps1 (-Root); stage: the plugin build
    [switch]$NoMpv,
    [string]$MpvRoot = '',
    [string]$VsPluginDll = '',
    # tests: other pin data than the shipped pins.json for what Setup brings itself
    [string]$PinsFile = '',
    # VLC: skip it; stage: the VLC module build (libpushmpc_plugin.dll; staged as vlc\ with pushmpc-vlc.ps1)
    [switch]$NoVlc,
    [string]$VlcPlugin = '',
    # stage: the VLC module's pushcore bridge (pm_pushcore.dll, vlc-plugin.yml's bridge-win64) and its Direct3D 11 output
    # (libpushmpc_d3d11_plugin.dll; default: next to -VlcPlugin), staged beside the plugin
    [string]$VlcBridge = '',
    [string]$VlcD3d11 = '',
    # stage: the Kodi add-on package (kodi-addon.yml's artifact: kodi21\inputstream.pushmpc, kodi22\inputstream.pushmpc),
    # staged as kodi\ with routes\kodi\install\install.ps1; install: -NoKodi skips it
    [string]$KodiPackage = '',
    [switch]$NoKodi,
    # stage: the Plex proxy build (mpv.yml's plexnative artifact: avfilter-8.dll, pushmpc-avfilter-8.*.dll,
    # pushmpc_engine.dll), staged as plexnative\ with routes\mpv\install\pushmpc-plex-native.ps1
    [string]$PlexNative = '',
    # PushMPC's own mpv build for Windows (mpv.yml): stage: the release asset's zip and its download URL (the
    # filter component gets mpvbuild.json with both and the SHA-256); install: -MpvBuild Auto (default) installs it when
    # an mpv-family player is found (mpv, mpv.net, MPC-QT, Jellyfin Desktop, Stremio), Yes always, No never (Setup's
    # checkbox). Players with their own libmpv then get PushMPC's (-LibmpvSwap Auto | No; pushmpc-libmpv.ps1).
    [string]$MpvBuildZip = '',
    [string]$MpvBuildUrl = '',
    # its Windows on Arm build (mpv.yml (arm64-* jobs)): stage: zip + URL -> filter\mpvbuild-arm64.json; install: taken
    # instead of the x64 build when the OS is ARM64 (also under Prism)
    [string]$MpvBuildArm64Zip = '',
    [string]$MpvBuildArm64Url = '',
    [ValidateSet('Auto', 'No', 'Yes')]
    [string]$MpvBuild = 'Auto',
    [ValidateSet('Auto', 'No')]
    [string]$LibmpvSwap = 'Auto',
    # capture mode, the fallback for players without a native route: Auto = on only when such a player is found
    [ValidateSet('Auto', 'On', 'Off')]
    [string]$Capture = 'Auto',
    # the folder of PushMPC's Start menu entries (pm_install.ps1 Get-StartMenuDir; default the user's Programs\PushMPC; tests and
    # the sandbox Setup pass their own)
    [string]$StartMenu = '',
    # tests: the folder that holds Plex\Plex HTPC and Plex\Plex (default %ProgramFiles%)
    [string]$PlexRoot = '',
    # the pmml runtime folder (PushFlow on other ONNX Runtime EPs); default: PMML_RUNTIME, HKCU MlRuntime, <InstallDir>\pmml
    [string]$PmmlRuntime = '',
    [switch]$Apply,
    # PushFlow's runtime for this GPU (the component rows pmml-<ep>, schema/gpu.json pmmlEp) into <InstallDir>\pmml: Auto | Yes | No.
    # Yes asks for it again after a No. -Pmml, -Xess, -FidelityFx and -ExperimentalExtras No are kept as the component engine's by:user records (Auto at a repair keeps them)
    [ValidateSet('Auto', 'Yes', 'No')]
    [string]$Pmml = 'Auto',
    # the anime upscalers (ArtCNN MIT, CuNNy LGPL-3.0, AnimeSR Apache-2.0) for pmml: their weights from the authors' own
    # release places, pinned by size and SHA-256 (the component rows artcnn, cunny, animesr), into <InstallDir>\pmml\graphs\anime-sr;
    # with them pmml's runtime (DirectML) on GPUs that get no PushFlow runtime. Auto (installed unless an earlier No) | Yes | No
    [ValidateSet('Auto', 'Yes', 'No')]
    [string]$AnimeUpscalers = 'Auto',
    # a choice for any component row by its id (schema/components.json): "id=removed|wanted|auto,...", kept as the user's record
    [string]$ComponentChoice = '',
    # stage: pmml's graphs (make_graphs.py output) to ship for the anime upscalers; default: made with PUSHFLOW_PYTHON
    [string]$PmmlGraphs = '',
    # Plex HTPC / Plex for Windows: a VapourSynth-enabled libmpv in Plex's folder (pushmpc-plex.ps1; asks for
    # administrator permission): Auto (tested Plex versions) | No
    [ValidateSet('Auto', 'Yes', 'No')]
    [string]$PlexSwap = 'Auto',
    [switch]$KeepSettings,
    [switch]$Verify,
    # build outputs for "stage" (default: this repository's build folders; PUSHMPC_BUILD_DIR overrides the build tree)
    [string]$FilterBin = '',
    [string]$CoreDll = '',
    [string]$ShaderDir = '',
    [switch]$RequireNvof,
    # machine-readable output for PushMPC-Setup.exe / PushMpcUpdater.exe
    [switch]$Machine,
    [switch]$NoRegister,
    [switch]$NoTask,
    # stage: the updater build (default <repo>\app\updater\build\bin\PushMpcUpdater.exe)
    [string]$UpdaterExe = '',
    # stage: built programs of the ship list (names.json ship.built) by path, matched by file name (default: their build trees)
    [string[]]$Built = @(),
    # package: release version (tag v<version>; default the filter version), pre-release, signing key, no Setup build
    [string]$ReleaseVersion = '',
    [switch]$Prerelease,
    [string]$SigningKey = '',
    [switch]$NoSetup
)

$ErrorActionPreference = 'Stop'
if ($Machine) { try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { } }
function M([string]$t) { [Console]::Out.WriteLine("@@$t"); [Console]::Out.Flush() }
function Step([string]$t) { if ($Machine) { M "step|$t"; return }; Write-Host ''; Write-Host "  $t" -ForegroundColor Green }
function Info([string]$t) { if ($Machine) { M "info|$t"; return }; Write-Host "    $t" }
function Warn([string]$t) { if ($Machine) { M "warn|$t"; return }; Write-Host "    $t" -ForegroundColor Yellow }
function Fail([string]$t) { if ($Machine) { M "fail|$t"; exit 1 }; Write-Host ''; Write-Host "  $t" -ForegroundColor Red; exit 1 }
function Dry([string]$t) { if ($DryRun) { if ($Machine) { M "dry|$t"; return }; Write-Host "    [dry run] $t" -ForegroundColor Cyan } }
# the names table (schema/gen.js): beside this script in every package, else the repo's scripts folder (in-place runs)
$NamesFile = @("$PSScriptRoot\pm_names.ps1", "$PSScriptRoot\..\..\scripts\pm_names.ps1") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $NamesFile) { Fail "pm_names.ps1 is missing next to ${PSCommandPath} (and no repo scripts folder): run the Setup again" }
. $NamesFile
# the players table (schema/players.json via gen.js), staged beside the names table: how every player is found
$PlayersFile = Join-Path (Split-Path -Parent $NamesFile) 'pm_players.ps1'
if (-not (Test-Path -LiteralPath $PlayersFile)) { Fail "pm_players.ps1 is missing next to ${NamesFile}: run the Setup again" }
. $PlayersFile
$Actions = @('stage', 'package', 'install', 'update', 'apply-pending', 'rollback', 'uninstall', 'status', 'plan', 'prepare-runtime', 'autoplan', 'recheck', 'gpu-vendor', 'repack-runtime', 'repack-pushflow', 'step-install', 'step-uninstall')
if ($Action -notin $Actions) { Fail "${Action}: not an action of this script (one of $($Actions -join ', '))" }
$OneStep = $PmSetupSteps | Where-Object { $_.id -eq $Part }
if ($Action -like 'step-*' -and -not $OneStep) { Fail "${Action}: -Part names no setup step (one of $(($PmSetupSteps | ForEach-Object { $_.id }) -join ', '))" }
# the GPU family table (schema/gpu.json via gen.js, the core's own rows), staged beside the names table: Get-GpuFamily
$GpuFile = Join-Path (Split-Path -Parent $NamesFile) 'pm_gpu.ps1'
if (-not (Test-Path -LiteralPath $GpuFile)) { Fail "pm_gpu.ps1 is missing next to ${NamesFile}: run the Setup again" }
. $GpuFile
# the pinned downloads (hash, pin check, fetch, unpack), staged beside the names table; the workflows load the same file
$FetchFile = Join-Path (Split-Path -Parent $NamesFile) 'pm_fetch.ps1'
if (-not (Test-Path -LiteralPath $FetchFile)) { Fail "pm_fetch.ps1 is missing next to ${NamesFile}: run the Setup again" }
. $FetchFile
# Setup's parts from what travels with this script in every package (pm_names.ps1 $PmShipFiles: flat beside it, paths from the
# repo's scripts folder), loaded here into this scope: the shared part (scripts/pm_install*.ps1) and one part per player route
foreach ($setupPart in @($PmShipFiles -like '*pm_install*.ps1')) {
    $setupPartFile = @((Join-Path $PSScriptRoot (Split-Path -Leaf $setupPart)), (Join-Path $PSScriptRoot $setupPart)) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $setupPartFile) { Fail "$(Split-Path -Leaf $setupPart) is missing next to ${PSCommandPath}: run the Setup again" }
    . $setupPartFile
}
# the roots from the table: the per-user data root (the -InstallDir default; mpv's NVIDIA runtime lives under it whatever
# -InstallDir says) and the machine-wide root (made elevated: the Plex proxy records)
$PmDataRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kDataRootWin)
$PmMachineRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kMachineRootWin)
if (-not $InstallDir) { $InstallDir = $PmDataRoot }
$StartMenu = Get-StartMenuDir $StartMenu
# Setup's own settings key (MlRuntime, MlModels, Unlocks): the one registry root (pm_names.ps1: env PUSHMPC_REG_ROOT, else the
# table's), so a test run on its own root never sees (or changes) this PC's own values; the updater inherits the env.
$PmKey = "HKCU:\$PmRegRoot"
$UpdKey = "$PmKey\$($PmNames.kRegSubUpdate)"   # the updater's status key
$ProgressPreference = 'SilentlyContinue'

# ------------------------------------------------------------------------------------------------ constants
$PushMpcRepo = 'https://github.com/CptPakundo/PushMPC'
# Future update feed (not used yet: "update" takes a local -ReleaseManifest for now).
$UpdateFeed = "$PushMpcRepo/releases/latest/download/release.json"
# Veyra's runtime packages, tag v2.2.5, pinned like PushFPS's installer pins them (package SHA-256 = the digest of Veyra's
# GitHub release asset; per-file pins and their provenance in runtime-pins.json). 2.2.5 against 2.2.4: every NVIDIA file
# PushMPC takes is byte-identical; on AMD only the RX 7000 NR worker (runtime\amd-nr-rdna3\veyra_amd_nr_worker.exe) and its
# manifest changed. PushMPC takes the AMD package's runtime\amd-vfg and NVIDIA's runtime\vfg-dml (ONNX Runtime 1.24.4 +
# DirectML 1.15.4, subset 4; NVIDIA frame generation stays on the CUDA route by default); either pair is also copied into
# runtime\rife for RIFE (Add-RifeRuntime). The package's program sits under Veyra-<version>-<vendor>-win64-portable\app\
# (versions\<version>\ before 2.2.4): the root is found by veyra_qml_ui.exe, and an installed PushFPS has the program flat
# in its folder. The runtime component's version IS this package reference; Subset counts
# the revisions of the file list below (an installed runtime from an older list is extracted again from the same package).
# -Gpu picks the package as PushFPS's installer does (Auto: NVIDIA when a video controller's name says NVIDIA, else AMD;
# the AMD package also serves Intel and other GPUs: FSR, PushFlow and AMD FRC need no vendor files).
$Packages = @{
    NVIDIA = @{
        Version = 'veyra-2.2.5-nvidia'; Vendor = 'NVIDIA'
        Repo    = 'Likely7/Veyra-NRVideo'
        Tag     = 'v2.2.5'
        Asset   = 'Veyra-2.2.5-NVIDIA-win64-portable.zip'
        Url     = 'https://github.com/Likely7/Veyra-NRVideo/releases/download/v2.2.5/Veyra-2.2.5-NVIDIA-win64-portable.zip'
        Sha256  = '33570E6958582FC73304F470EC5E0D1B88C1D7225CB042A5EE521B286ECA5E4E'   # 801,517,967 B
        Subset  = '5'   # 1: first list; 2: + VSR styles; 3: + DLSS-G (and its RTX 30/40 unlock files), FidelityFX, PushFlow; 4: + runtime\vfg-dml, runtime\rife; 5: VC++ runtime from Microsoft, beside each DLL
    }
    AMD = @{
        Version = 'veyra-2.2.5-amd'; Vendor = 'AMD'
        Repo    = 'Likely7/Veyra-NRVideo'
        Tag     = 'v2.2.5'
        Asset   = 'Veyra-2.2.5-AMD-win64-portable.zip'
        Url     = 'https://github.com/Likely7/Veyra-NRVideo/releases/download/v2.2.5/Veyra-2.2.5-AMD-win64-portable.zip'
        Sha256  = '64E59F6B8CDDC4E131EF4B3237A3198965FFE9F8728FC97E6F1B4C491B5F1B52'   # 987,337,062 B
        Subset  = '6'   # as NVIDIA's 1-3; 4: + runtime\amd-vfg (AMD DirectML frame generation on AMD, Intel and other GPUs); 5: its model DLL required, + runtime\rife; 6: as NVIDIA's 5
    }
}
# The runtime package's vendor: NVIDIA's package when an NVIDIA card is there, else AMD's (it serves AMD, Intel and others).
# An installed runtime keeps its vendor while a card of that vendor is still there (a laptop with NVIDIA and AMD keeps the one
# it has); after a swap to the other vendor (no card of the installed vendor left) an update or repair takes the new one.
$GpuVendorChange = ''; $GpuCards = ''
$GpuVendor = Resolve-GpuVendor
$Runtime = $Packages[$GpuVendor]
# What pushcore loads from the runtime root. Paths relative to the
# package's root folder (the one holding veyra_qml_ui.exe). Required files must be in the package; the folders in
# $RuntimeDirs are taken whole when the package has them.
$RuntimeFilesByVendor = @{
    NVIDIA = @(
        'avutil-61.dll', 'swscale-10.dll',                                   # FFmpeg, imported by pushcore.dll
        'runtime\config\ngx-local.json',                                     # NGX project id (required by the NGX core)
        'runtime\experimental\nvngx_vsr.dll',                                # RTX Video Super Resolution, standard family (NGX)
        'runtime\experimental\nvngx_truehdr.dll',                            # RTX Video HDR (NGX)
        'runtime\experimental\nvngx_dlss.dll',                               # DLSS Super Resolution (Veyra 2.2.5's package: 310.9.16, the same file as runtime-pins.json overlay's)
        'runtime\experimental\nvngx_dlssg.dll',                              # DLSS frame generation 310.9.1 (the fallback / high-multiplier method)
        'runtime\experimental\nr-original\nvngx_dlssnr.dll',                 # DLSS 5 Neural Rendering (NVIDIA's original NR runtime, RTX 50)
        'runtime\nvidia-vfg\NVVideoEffects.dll', 'runtime\nvidia-vfg\NVCVImage.dll', 'runtime\nvidia-vfg\nvngxruntime.dll',
        'runtime\nvidia-vfg\cudart64_12.dll', 'runtime\nvidia-vfg\nvVFXVideoFrameGeneration.dll',  # NVIDIA VFG (Video Effects SDK; models inside)
        'runtime\nvidia-vfg\nvVFXVideoSuperRes.dll', 'runtime\nvidia-vfg\nvngx_vsr.dll',           # RTX VSR high bitrate / streaming styles
        'runtime_local\amd\fidelityfx\amd_fidelityfx_loader_dx12.dll',      # FidelityFX: the optical flow DLSS-G uses, FSR upscaling and FSR FG
        'runtime_local\amd\fidelityfx\amd_fidelityfx_upscaler_dx12.dll',
        'runtime_local\amd\fidelityfx\amd_fidelityfx_framegeneration_dx12.dll'
    )
    AMD = @(
        'avutil-61.dll', 'swscale-10.dll',
        'runtime\amd-vfg\nvVFXVideoFrameGeneration.dll',                     # DirectML frame generation's model DLL (required: an existing install without it is not reused)
        'runtime_local\amd\fidelityfx\amd_fidelityfx_loader_dx12.dll',      # FSR 4.1 / 3.1 upscaling, FSR 3.1 / FSR 4 ML frame generation
        'runtime_local\amd\fidelityfx\amd_fidelityfx_upscaler_dx12.dll',
        'runtime_local\amd\fidelityfx\amd_fidelityfx_framegeneration_dx12.dll'
    )
}
# Runtime DLLs this release drops on purpose (relative paths as in the manifest): written into removed= so the updater does not
# roll the update back for them. A release that drops a DLL adds it here. These two: nothing in the runtime's root needs them (Add-VcFiles).
$RuntimeRemovedDlls = @('msvcp140.dll', 'vcruntime140_1.dll')
$RuntimeDirsByVendor = @{
    NVIDIA = @('runtime\experimental\nr-ampere',              # Neural Rendering (NR): the community SF build (RTX 20-50), PushFPS's default slot
               'runtime\experimental\dlssg-lite',             # DLSS-G performance mode (RTX 50)
               'runtime\experimental\fallback-dlssg-310.7',   # DLSS-G 310.7 for AdaMfgUnlock / AmpereMfgUnlock (RTX 40 / 30)
               'runtime\experimental\dlssg-kernels',          # DlssgTransfusion's kernels (RTX 30 / 40 DLSS-G)
               'runtime\vfg-dml')                             # ONNX Runtime 1.24.4 + DirectML 1.15.4 (Veyra 2.2.4+): runtime\rife's pair; frame generation stays on CUDA
    AMD    = @('runtime\amd-nr',                              # NR on RX 9000 (lmxxf, HIP)
               'runtime\amd-nr-rdna3',                        # NR on RX 7000 (RedDuke ZLUDA worker process)
               'runtime\amd-vfg')                             # DirectML frame generation: nvVFXVideoFrameGeneration.dll + ONNX Runtime 1.24.4 + DirectML
}
$RuntimeFiles = $RuntimeFilesByVendor[$GpuVendor]
$RuntimeDirs = $RuntimeDirsByVendor[$GpuVendor]
# The Veyra runtime packages' per-file pins (SHA-256 and size; provenance in the file): runtime-pins.json, which travels next
# to this script. Files reused from an existing PushFPS / Veyra install, and files extracted from a package, must match.
$PinsFile = "$PSScriptRoot\runtime-pins.json"
if (-not (Test-Path -LiteralPath $PinsFile)) { Fail "runtime-pins.json is missing next to ${PSCommandPath}: run the Setup again" }
$pinsJson = Read-Json $PinsFile
$RuntimePins = @{}   # vendor -> @{ 'runtime\...' = '<SHA-256> <size>' } (@{}: case-insensitive keys, as Windows paths)
foreach ($pv in 'NVIDIA', 'AMD') { $RuntimePins[$pv] = @{}; foreach ($pp in $pinsJson.$pv.PSObject.Properties) { $RuntimePins[$pv][$pp.Name.Replace('/', '\')] = $pp.Value } }
$RuntimeFileHashesNvidia = $RuntimePins.NVIDIA; $RuntimeFileHashesAmd = $RuntimePins.AMD
$RuntimeFileHashes = if ($GpuVendor -eq 'AMD') { $RuntimeFileHashesAmd } else { $RuntimeFileHashesNvidia }
# PushFlow (PushFPS's own frame generation: ONNX Runtime + DirectML and the RIFE models). Not in Veyra's packages: PushFPS's
# release ships it in PushFPS-files\runtime\experimental\pushflow. Its zip and per-file pins (provenance in the file): runtime-pins.json
# PushFlow, the one home. Sources, in order: an installed PushFPS, a PushFPS-<v>-win64.zip in -PackageCache or the own download
# folder, else PushFPS's GitHub release.
$pfPin = $pinsJson.PushFlow
if (-not $pfPin.zip.tag -or -not $pfPin.zip.sha256 -or -not $pfPin.files) { Fail "runtime-pins.json has no PushFlow pin (zip tag, SHA-256, files): run the Setup again" }
$pfAsset = "PushFPS-$($pfPin.zip.tag -replace '^v', '')-win64.zip"
$PushFlow = @{ Asset = $pfAsset; Url = "https://github.com/$($pfPin.zip.repository)/releases/download/$($pfPin.zip.tag)/$pfAsset"; Sha256 = [string]$pfPin.zip.sha256
               Size = [int64]$pfPin.zip.size; Rel = $pfPin.rel.Replace('/', '\'); Files = @{} }
foreach ($pp in $pfPin.files.PSObject.Properties) { $PushFlow.Files[$pp.Name.Replace('/', '\')] = $pp.Value }
# Upstream overlays (runtime-pins.json "overlay", the one home; Add-UpstreamOverlay): newer official files laid over the package's copies
$Overlays = @(foreach ($pp in $pinsJson.overlay.PSObject.Properties) { @{ Rel = $pp.Name.Replace('/', '\'); Name = $pp.Value.component; Url = $pp.Value.url; Pin = $pp.Value.pin } })
# Candidates that are experimental extras when not NVIDIA-signed (checked, not assumed)
$ExtraCandidates = @()    # (the community SF NR slot is in $RuntimeDirs now, kept by default)
# Licence texts that go with the package's files
$RuntimeNotices = @('LICENSE', 'NOTICE.md', 'THIRD_PARTY_NOTICES.md')
$RuntimeNoticeDirs = @('licenses')

$FilterClsid = '{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}'
$VapourSynthClsid = '{3AB7506B-FC4A-4144-8EE3-A97FAB4F9CB3}'
$Components = @('filter', 'core', 'runtime')

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
# Run from an unpacked release (filter\ and core\ beside this script): that is the stage. From a source checkout:
# <repo>\stage\PushMPC.
if (-not $StageDir) {
    if ((Test-Path (Join-Path $here 'filter\manifest.txt')) -and (Test-Path (Join-Path $here 'core\manifest.txt'))) { $StageDir = $here }
    else { $StageDir = Join-Path $repo 'stage\PushMPC' }
}
if (-not $ReleaseDir) { $ReleaseDir = Join-Path $repo 'release' }

if ($GpuVendorChange -and $Action -in @('plan', 'gpu-vendor', 'install', 'update', 'prepare-runtime', 'status')) { Info $GpuVendorChange }












# ------------------------------------------------------------------------------------------------ mpv route (preview)
# The vsplugin component in <InstallDir>\vsplugin, the catalogue's VapourSynth rows in
# <LOCALAPPDATA>\PushMPC\vapoursynth (the folder mpv-integration.ps1 puts on the user PATH), and the mpv.conf /
# smplayer.ini changes, which mpv-integration.ps1 makes and records in <LOCALAPPDATA>\PushMPC\mpv-integration.json.
# -MpvRoot: a fake root for all of it (mpv-integration.ps1 -Root), as its own tests use.
$MpvLocal = if ($MpvRoot) { Join-Path $MpvRoot.TrimEnd('\') 'AppData\Local' } else { $env:LOCALAPPDATA }
$MpvData = $PmNames.kDataRootWin.Replace('%LOCALAPPDATA%', $MpvLocal)   # the data root, as mpv-integration.ps1's Get-PmEnv builds it
$VsRuntimeDir = Join-Path $MpvData 'vapoursynth'
$MpvStateFile = Join-Path $MpvData 'mpv-integration.json'
# After a Plex or player update: "pushmpc-install.ps1 recheck", started (hidden, as the user, never elevated) by the
# filter or pushmpc.lua when a PushMPC player starts. Nothing happens while the proxy / swaps are still in place (checked
# without elevation); else they are set up again, and only then Windows asks for administrator permission (a normal UAC
# prompt). When that is declined, recheck-declined.txt keeps it from asking again for a week (Setup's Repair clears it).
# Earlier builds used logon tasks with the highest rights for this; Remove-LegacyTasks takes them out.
$RecheckDeclined = Join-Path $InstallDir $PmInstallRoot.kRecheckDeclinedTxt
function Test-RecheckDeclined { (Test-Path -LiteralPath $RecheckDeclined) -and ((Get-Item -LiteralPath $RecheckDeclined).LastWriteTime -gt (Get-Date).AddDays(-7)) }
function Set-RecheckDeclined { if (-not $DryRun) { try { Set-Content -LiteralPath $RecheckDeclined -Value (Get-Date).ToString('s') -Encoding ASCII } catch { } } }
# the logon tasks of earlier builds (highest rights, a script in this user-writable folder): removed at install and
# uninstall; when this process may not delete them, one administrator prompt does
$LegacyTasks = @('Plex proxy check', 'Plex libmpv check', 'libmpv check')
# returns the names still registered afterwards (uninstall stops on them: see there)
function Remove-LegacyTasks {
    if ($NoTask) { return @() }
    $left = @()
    foreach ($n in $LegacyTasks) {
        $t = Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName $n -ErrorAction SilentlyContinue
        if (-not $t) { continue }
        if ($DryRun) { Dry "would remove the old logon task \PushMPC\$n"; continue }
        Unregister-ScheduledTask -TaskPath '\PushMPC\' -TaskName $n -Confirm:$false -ErrorAction SilentlyContinue
        if (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName $n -ErrorAction SilentlyContinue) { $left += $n } else { Info "old logon task \PushMPC\$n removed" }
    }
    if (-not $left.Count) { return @() }
    $cmd = ($left | ForEach-Object { "schtasks.exe /Delete /TN `"\PushMPC\$_`" /F" }) -join ' & '
    try { Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\cmd.exe') -ArgumentList @('/d', '/c', $cmd) -Verb RunAs -WindowStyle Hidden -Wait | Out-Null } catch { }
    $still = @()
    foreach ($n in $left) {
        if (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName $n -ErrorAction SilentlyContinue) { $still += $n; Warn "the old logon task \PushMPC\$n is still there (administrator permission was not given): remove it in Task Scheduler" }
        else { Info "old logon task \PushMPC\$n removed" }
    }
    return $still
}

# ------------------------------------------------------------------------------------------------ actions
switch ($Action) {
    'stage' { Invoke-Stage }

    'package' { Invoke-Package }

    'install' {
        Write-Host ''; Write-Host '  PushMPC installer' -ForegroundColor Green; Write-Host "  $PushMpcRepo"
        Write-Host "  Runtime: Veyra's package $($Runtime.Asset) (https://github.com/$($Runtime.Repo)/releases/tag/$($Runtime.Tag)), SHA-256 $($Runtime.Sha256)"
        foreach ($n in @('filter', 'core')) { $bad = Test-ComponentFiles (Join-Path $StageDir $n); if ($bad) { Fail "$StageDir\$n is not complete ($bad). From a source checkout run: pushmpc-install.ps1 stage" } }
        Show-Selection $StageDir
        Assert-PlayersClosed install
        Progress 2 'Preparing the runtime'
        Step "Installing to $InstallDir"
        if (-not $DryRun) { New-Item -ItemType Directory -Force $InstallDir, (Join-Path $InstallDir 'logs') | Out-Null }
        $state = Read-State
        Use-EarlierChoices $state
        # the updater installs: its exe first (a fresh PC has none), then what is waiting, then one list labelled with the product version
        $upd = Join-Path $StageDir 'filter\PushMpcUpdater.exe'; $rootUpd = Join-Path $InstallDir 'PushMpcUpdater.exe'
        if ((Test-Path $upd) -and -not $DryRun) { Copy-Item $upd $rootUpd -Force }
        $own = (@('filter', 'core' | ForEach-Object { "$_=$((Read-Manifest (Join-Path $StageDir $_)).kv['version'])" }) + "runtime=$($Runtime.Version)") -join '|'
        $null = Invoke-PendingApply -First -Setup $own
        # the update module's keep-or-take rule (as an update's plan), before anything is fetched: a kept unit stays as installed
        $kept = @(if (Test-Path $rootUpd) { & $rootUpd --kept $own --install-dir $InstallDir | ForEach-Object Trim })
        $rel = (Read-Manifest (Join-Path $StageDir 'filter')).kv['version']; $units = @()
        # the runtime first: a download that fails leaves the installed filter and core untouched
        $rtDir = Join-Path $InstallDir 'runtime'
        if ($kept -contains 'runtime') { Info "runtime $((Read-Manifest $rtDir).kv['version']) stays (the installed PushMPC that uses it is newer than this setup's)" }
        elseif (($src = Prepare-Runtime) -eq $rtDir) { Info "runtime $($Runtime.Version) (subset $($Runtime.Subset)) $(Get-RuntimeWord 'is already installed')" }
        elseif ($src) { $units += [pscustomobject]@{ name = 'runtime'; version = $Runtime.Version; staging = $src; release = $rel } }
        elseif (-not $DryRun) { Fail 'The runtime could not be prepared.' }
        foreach ($n in @('filter', 'core')) {
            if ($kept -contains $n) { Info "$n $((Read-Manifest (Join-Path $InstallDir $n)).kv['version']) stays (newer than this setup's)"; continue }
            $new = Read-Manifest (Join-Path $StageDir $n)
            $diff = Get-ComponentDifference (Join-Path $InstallDir $n) (Join-Path $StageDir $n)
            if (-not $diff) { Info "$n $($new.kv['version']) is already installed (every file matches this setup's)"; continue }
            Info "$n : $diff"
            $units += [pscustomobject]@{ name = $n; version = $new.kv['version']; staging = (Join-Path $StageDir $n); release = $rel }
        }
        Progress 88 'Installing the runtime, the filter and the core'
        if ((Invoke-UpdaterApply $units -Now -Install) -eq 0) {   # nothing to install: every installed unit is checked
            if ((Get-ItemProperty $UpdKey -Name Status -ErrorAction SilentlyContinue).Status -eq 'Error') { Warn $UpdMessage } else { Info $UpdMessage }
        }
        Progress 92 'Registering the filter'
        # the players' steps (players.json setup; the first registers the filter), in three groups around Setup's own steps
        Progress 95 'Adding PushMPC to the players'
        $done = [ordered]@{}
        Invoke-SetupSteps install filter $state $done
        # before the steps that follow "models": their settings name the anime shaders when they are there
        Step 'Anime upscalers (ArtCNN, CuNNy, AnimeSR) and the PushFlow runtime'
        Progress 93 'Installing the anime upscalers and PushFlow''s runtime for this GPU'
        try { Install-ComponentRows $state } catch { Warn "anime upscalers, content model and PushFlow runtime: not installed ($($_.Exception.Message)); RTX VSR / FSR stay the upscalers, PushFlow runs on DirectML" }
        Invoke-SetupSteps install models $state $done
        Step 'PushFlow runtime for this GPU (pmml)'
        try { Install-PmmlRuntime $state } catch { Warn "PushFlow runtime: not installed ($($_.Exception.Message)); PushFlow runs on DirectML" }
        [void](Add-VcFiles (Join-Path $InstallDir 'pmml'))
        # Auto's engine for this PC (logged; auto-plan.json; PushFlow's pmml.txt from it)
        Step 'Auto: the engine for this PC'
        Progress 96 'Choosing the engine'
        $plan = Get-AutoPlan
        Show-AutoPlan $plan
        Write-PmmlChoice $plan $state
        Save-AutoPlan $plan
        Invoke-SetupSteps install plan $state $done
        # the Start menu entries whose target is installed (the app's root copy, PushMPC's mpv)
        if (-not $DryRun) { foreach ($r in @($PmStartMenu.Keys | Where-Object { $PmStartMenu[$_].Target })) { Set-StartMenuEntry $StartMenu $r (Join-Path $InstallDir $PmStartMenu[$r].Target) } }
        # the elevated logon tasks of earlier builds go (re-checks now run when a PushMPC player starts); a Repair may ask again
        $null = Remove-LegacyTasks
        if (-not $DryRun -and (Test-Path -LiteralPath $RecheckDeclined)) { Remove-Item -LiteralPath $RecheckDeclined -Force -ErrorAction SilentlyContinue }
        # the updater: <InstallDir>\PushMpcUpdater.exe (the filter starts "--auto" at most once a day, and stops it when the
        # player closes) and, ONLY while automatic updates are on, the logon task \PushMPC\Apply pending update (installs a
        # downloaded update when MPC-HC is not running). "--sync-task" registers or removes it from the setting; Setup and
        # the settings page call it again whenever the setting is written.
        if (Test-Path $upd) {
            Progress 97 'Setting up updates'
            if ($DryRun) { Dry "would register the logon task \PushMPC\Apply pending update when automatic updates are on" }
            else {
                if ($NoTask) { Info 'Logon task skipped (-NoTask)' }
                else {
                    $auto = (Get-ItemProperty $UpdKey -Name Enabled -ErrorAction SilentlyContinue).Enabled -ne 0
                    $p = Start-Process -FilePath $rootUpd -ArgumentList @('--sync-task', '--install-dir', "`"$InstallDir`"") -Wait -PassThru -WindowStyle Hidden
                    if ($p.ExitCode -ne 0) { Warn "The logon task could not be set up (exit $($p.ExitCode)); updates still install when the filter next checks." }
                    elseif ($auto) { Info 'Updates: PushMpcUpdater.exe and the logon task \PushMPC\Apply pending update (automatic updates are on)' }
                    else { Info 'Updates: PushMpcUpdater.exe; automatic updates are off, so no logon task' }
                }
            }
        }
        if (-not $DryRun) { $null = Get-ComponentPlan -Save; Save-Choices $state }   # the user's choices: the engine's records, the rest in state.json
        Set-StateValue $state 'installed' (Get-Date).ToString('s')
        Write-State $state
        Progress 100 'Installed'
        if ($DryRun) { Step 'Dry run: nothing was changed.'; break }
        Step 'PushMPC is installed.'
        Info 'Settings: MPC-HC > Play > Filters > PushMPC Filter (Auto is the default for everything).'
        Info "Remove it with: powershell -File `"$InstallDir\filter\pushmpc-install.ps1`" uninstall"
        if ($AbsentParts) { if ($Machine) { M "plan|absent=$($AbsentParts -join ', ')" }; Warn "not installed: $($AbsentParts -join ', '); run Repair to try again"; exit 1 }
    }

    'update' {
        if (-not $ReleaseManifest) { Fail "update needs -ReleaseManifest <release.json> (the online feed $UpdateFeed is not used yet)" }
        $rmPath = (Resolve-Path $ReleaseManifest).Path
        # Signature hook: release.json.sig next to it (like PushFPS's SHA256SUMS.txt.sig), RSA-SHA256 over the file
        # bytes, checked with the public key in release-key.xml beside this script once PushMPC publishes one.
        $sig = "$rmPath.sig"; $key = Join-Path $here 'release-key.xml'; if (-not (Test-Path $key)) { $key = Join-Path $repo 'app\updater\release-key.xml' }
        if ((Test-Path $sig) -and (Test-Path $key)) {
            $rsa = New-Object System.Security.Cryptography.RSACryptoServiceProvider; $rsa.FromXmlString([IO.File]::ReadAllText($key))
            $ok = $rsa.VerifyData([IO.File]::ReadAllBytes($rmPath), 'SHA256', [Convert]::FromBase64String([IO.File]::ReadAllText($sig).Trim()))
            if (-not $ok) { Fail 'The release manifest signature does not verify: not updated.' }
            Info 'Release manifest signature verified.'
        } elseif (-not $AllowUnsigned) { Fail 'The release manifest is not signed (no .sig or no release key): pass -AllowUnsigned for a local build.' }
        else { Warn 'Unsigned release manifest accepted (-AllowUnsigned).' }
        $rel = Read-Json $rmPath
        Step "Release $($rel.release)"
        $pending = @(); $plexNew = $false
        # the runtime first (a failed download leaves filter and core as they are)
        $relRuntime = Get-ReleaseRuntime $rel
        if (-not $relRuntime -and @($rel.components | Where-Object { $_.name -eq 'runtime' }).Count) { Info "this release has no $GpuVendor runtime package for this PC's graphics card: the installed runtime stays" }
        if ($relRuntime) { Set-ChoicesVendor }
        $comps = @($rel.components | Where-Object { $_.name -ne 'runtime' })
        if ($relRuntime) { $comps = @(($rel.components | Where-Object { $_.name -eq 'runtime' -and (-not $_.vendor -or $_.vendor -eq $GpuVendor) } | Select-Object -First 1)) + $comps }
        foreach ($c in $comps) {
            $cur = Read-Manifest (Join-Path $InstallDir $c.name)
            $curVer = ''; if ($cur) { $curVer = $cur.kv['version'] }
            # an optional component (the mpv route, the Plex proxy) is updated where it is installed, never added
            if ($c.optional -and -not $cur) { Info "$($c.name): not installed here, not added by an update"; continue }
            # the runtime is always a reference to Veyra's package: PushMPC hosts no NVIDIA file
            if ($c.name -eq 'runtime') {
                if ($c.format -ne 'veyra-package' -or $c.url -notmatch '^https://github\.com/[^/]+/[^/]+/releases/download/') {
                    Fail 'The release manifest''s runtime is not a Veyra package reference (format veyra-package, a GitHub release URL): refused.'
                }
                $pkg = $relRuntime
                $rtDir = Join-Path $InstallDir 'runtime'
                $src = Prepare-Runtime $pkg
                if ($src -eq $rtDir) { Info "runtime $($c.version) $(Get-RuntimeWord 'is current')"; continue }
                if (-not $src) { continue }   # dry run
                Info "runtime: $(if ($curVer -eq $c.version) { "$curVer with $((@($Overlays | Where-Object { $RuntimeFileHashes.ContainsKey($_.Rel) }) | ForEach-Object Name) -join ', ') laid over the package's copy" } else { "$curVer -> $($c.version) (Veyra's package $($pkg.Asset))" })"
                $pending += [pscustomobject]@{ name = 'runtime'; version = $c.version; staging = $src; release = "$($rel.release)" }
                continue
            }
            if ($curVer -eq $c.version) {
                # RC2 F3: the same version built again (other files) is not current. release.json carries the SHA-256 of
                # each component's manifest.txt (manifestSha256, since 0.6.0); an older feed compares versions only.
                $have = Join-Path $InstallDir "$($c.name)\manifest.txt"
                $same = -not $c.manifestSha256 -or ((Test-Path $have) -and (Get-Sha256 $have) -ieq $c.manifestSha256)
                if ($same -and -not (Test-ComponentFiles (Join-Path $InstallDir $c.name) -Hash)) { Info "$($c.name) $curVer is current"; continue }
                Info "$($c.name) $curVer : the installed files differ from the release's, replaced"
            } else { Info "$($c.name): $curVer -> $($c.version)" }
            $staging = Join-Path $InstallDir "staging\$($c.name)-$($c.version)"
            if ($DryRun) { Dry "would fetch $($c.url), verify SHA-256 $($c.sha256), unpack to $staging and swap"; continue }
            if (Test-Path $staging) { Remove-Item $staging -Recurse -Force }
            New-Item -ItemType Directory -Force $staging | Out-Null
            $src = $c.url
            if ($src -match '^https?://') {
                $dl = Join-Path $InstallDir "download\$(Split-Path $src -Leaf)"
                $err = Save-PinnedUrl $src $c.sha256 $dl
                if ($err) { Fail "$err." }
                $src = $dl
            } elseif (-not [IO.Path]::IsPathRooted($src)) { $src = Join-Path (Split-Path $rmPath) $src }
            if ((Get-Sha256 $src) -ine $c.sha256) { Fail "$src does not match its SHA-256 in the release manifest." }
            Expand-Archive -Path $src -DestinationPath $staging -Force
            $bad = Test-ComponentFiles $staging -Hash
            if ($bad) { Fail "$($c.name) package check failed: $bad" }
            if ($c.manifestSha256 -and (Get-Sha256 (Join-Path $staging 'manifest.txt')) -ine $c.manifestSha256) { Fail "$($c.name) package: its manifest.txt does not match manifestSha256 in the release manifest." }
            $pending += [pscustomobject]@{ name = $c.name; version = $c.version; staging = $staging; release = "$($rel.release)" }
            $plexNew = $plexNew -or $c.name -eq 'plexnative'
        }
        # every staged unit in one --apply (all or nothing; exit 2: pending.json stays until the holder closes)
        if (-not $pending.Count) { break }
        $rc = Invoke-UpdaterApply $pending
        if ($rc -eq 2) { Warn $UpdMessage } elseif ($rc -eq 0) { Info $UpdMessage }
        # new proxy files: "recheck" puts them into Plex the next time a PushMPC player starts (it sees the new build)
        if ($plexNew -and $rc -eq 0) { Info 'Plex: the new proxy files go into Plex the next time a PushMPC player starts' }
    }

    'apply-pending' { if (-not (Test-Path (Join-Path $InstallDir $PmInstallRoot.kPendingJson))) { Info 'Nothing pending.' } else { $null = Invoke-PendingApply } }

    'rollback' {
        $prev = Join-Path $InstallDir "previous\$Component"
        if (-not (Test-Path $prev)) { Fail "No previous $Component to go back to." }
        # the previous version goes in as a pending update (the current one becomes previous\, as before)
        $v = (Read-Manifest $prev).kv['version']
        # -Now: in use = not left pending (the logon task would roll back later), the status as it was (no "Downloaded")
        $rc = Invoke-UpdaterApply @([pscustomobject]@{ name = $Component; version = $v; staging = $prev }) -Alone -Now
        if ($rc -eq 3) { Fail 'An update is waiting to be installed: run apply-pending first, then roll back.' }
        if ($rc -eq 0) { Info "$Component rolled back to $((Read-Manifest (Join-Path $InstallDir $Component)).kv['version'])" }
    }

    'uninstall' {
        Assert-PlayersClosed uninstall
        # the elevated logon tasks of earlier builds (Plex proxy, Plex libmpv, libmpv checks) go first: if one stays
        # (administrator prompt declined), stop before anything changes, so none is left running a deleted script
        $leftTasks = @(Remove-LegacyTasks)
        if ($leftTasks.Count) { Fail "An old PushMPC logon task with administrator rights is still there (\PushMPC\$($leftTasks -join ', \PushMPC\')). Nothing was changed. Run the uninstall again and allow the administrator prompt, or delete the task in Task Scheduler first." }
        $state = Read-State
        $ax = Join-Path $InstallDir 'filter\PushMpcFilter.ax'
        Progress 5 'Restoring the MPC-HC settings'
        # The players' NVIDIA driver profiles (G-SYNC; MPC-HC, MPC-BE, PotPlayer, mpv, mpv.net, VLC), if the filter changed
        # them: restored first, by the filter itself (every backup in HKCU\Software\PushMPC\NvBackup, which the restore
        # removes); not tied to -NoMpcHc, since the backup may hold the other players
        if ((Test-Path $ax) -and (Test-Path "$PmKey\NvBackup")) {
            if ($DryRun) { Dry "would run rundll32 $ax,RestoreNvProfile" }
            else {
                $p = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\rundll32.exe') -ArgumentList @("`"$ax`",RestoreNvProfile") -Wait -PassThru
                if ($p.ExitCode -eq 0) { Info 'NVIDIA profiles of the players restored (G-SYNC setting as before PushMPC)' } else { Warn "The NVIDIA profile restore returned $($p.ExitCode); its backup stays in HKCU\Software\PushMPC\NvBackup" }
            }
        }
        # Windows' HDR calibration profiles per screen, where PushMPC pinned one: given back by the filter itself (it removes each
        # restored screen's record, a line "R..." in HdrPinStore; a record that stays is kept below)
        $pinLeft = { (Get-ItemProperty $PmKey -Name HdrPinStore -ErrorAction SilentlyContinue).HdrPinStore | Where-Object { $_ -match '(?m)^R\t' } }
        if ((Test-Path $ax) -and (& $pinLeft)) {
            if ($DryRun) { Dry "would run rundll32 $ax,RestoreHdrProfiles" }
            else {
                Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\rundll32.exe') -ArgumentList @("`"$ax`",RestoreHdrProfiles") -Wait
                if (& $pinLeft) { Warn 'A screen did not get its earlier HDR calibration profile back; its record is kept' } else { Info "Windows' HDR calibration profiles given back" }
            }
        }
        $pinKeep = & $pinLeft
        # the players' steps (players.json setup; the first unregisters the filter), in its uninstall order (setupUndo)
        Invoke-SetupSteps uninstall '' $state
        # the PushFlow models path Setup gave the ARM64 mpv's ml engine (G15; only when Setup set it)
        Clear-OwnValue $state 'MlModels' 'mlModelsSet'
        # the pmml runtime path Setup gave the mpv route (only when Setup set it)
        Clear-OwnValue $state 'MlRuntime' 'mlRuntimeSet'
        # the updater and its logon task (the elevated tasks of earlier builds went at the start)
        Progress 40 'Removing the updater'
        $rootUpd = Join-Path $InstallDir 'PushMpcUpdater.exe'
        if (-not $NoTask) {
            $tool = @($rootUpd, (Join-Path $InstallDir 'filter\PushMpcUpdater.exe')) | Where-Object { Test-Path $_ } | Select-Object -First 1
            if ($DryRun) { Dry 'would remove the logon task \PushMPC\Apply pending update' }
            elseif ($tool) { Start-Process -FilePath $tool -ArgumentList @('--unregister-task', '--install-dir', "`"$InstallDir`"") -Wait -WindowStyle Hidden | Out-Null }
            # without the updater (or if it failed) the task goes here: it runs with the user's own rights, so no prompt
            if (-not $DryRun -and (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Apply pending update' -ErrorAction SilentlyContinue)) {
                Unregister-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Apply pending update' -Confirm:$false -ErrorAction SilentlyContinue
            }
            if (-not $DryRun) {
                if (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Apply pending update' -ErrorAction SilentlyContinue) { Warn 'The logon task \PushMPC\Apply pending update is still there: delete it in Task Scheduler' }
                else { Info 'Logon task removed' }
                # the empty \PushMPC\ folder in Task Scheduler
                try {
                    $svc = New-Object -ComObject Schedule.Service; $svc.Connect()
                    $f = $svc.GetFolder('\PushMPC')
                    if ($f.GetTasks(1).Count -eq 0 -and $f.GetFolders(0).Count -eq 0) { $svc.GetFolder('\').DeleteFolder('PushMPC', 0) }
                } catch { }
            }
        }
        # the programs run from the install root (pm_names.ps1 $PmShipRoot) and what an update renamed of them (<stem>.old<ext>)
        foreach ($u in @($PmShipRoot | ForEach-Object { $_; $_ -replace '(\.[^.]*)$', '.old$1' })) { $p = Join-Path $InstallDir $u; if ((Test-Path $p) -and -not $DryRun) { Remove-Item $p -Force -ErrorAction SilentlyContinue } }
        # every Start menu entry of the table (pm_names.ps1 $PmStartMenu), then their folder when nothing else is in it
        if (-not $DryRun) { [void](Remove-StartMenuEntry $StartMenu @($PmStartMenu.Keys)) }
        if (-not $NoRegister -and -not $DryRun -and (Test-Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC')) {
            Remove-Item 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC' -Recurse -Force; Info 'Windows Apps entry removed'
        }
        if (-not $KeepSettings) {
            if ($DryRun) { Dry "would remove HKCU\$PmRegRoot" }
            elseif (Test-Path $PmKey) { Invoke-SettingsWrite 'Removing the settings' {
                # an NVIDIA profile backup that could not be restored stays (after a restore it is gone already)
                if (Test-Path "$PmKey\NvBackup") {
                    Get-ChildItem $PmKey | Where-Object { $_.PSChildName -ne 'NvBackup' } | Remove-Item -Recurse -Force
                    Get-Item $PmKey | Select-Object -ExpandProperty Property | ForEach-Object { Remove-ItemProperty $PmKey -Name $_ }
                    Warn "Settings removed; HKCU\$PmRegRoot\NvBackup kept (the NVIDIA profile was not restored)"
                } else { Remove-Item $PmKey -Recurse -Force; Info 'Settings removed' }
                if ($pinKeep) { New-RegKey $PmKey; Set-ItemProperty $PmKey -Name HdrPinStore -Value $pinKeep }
            } }
        }
        Progress 60 'Removing the files'
        # pmml: the PushFlow runtime Setup installed (a folder someone else put there stays); cache: the filter's compiled shaders
        foreach ($d in @('filter', 'core', 'runtime', 'previous', 'staging', 'download', 'cache') + @(if (@(Get-StateValue $state 'fetched') -like 'pmml\*') { 'pmml' })) {
            $p = Join-Path $InstallDir $d
            if (Test-Path $p) { if ($DryRun) { Dry "would remove $p" } else { Remove-Item $p -Recurse -Force } }
        }
        # + the files PushMPC writes in the install root, exactly those (pm_names.ps1 $PmInstallFiles; a foreign file there stays)
        foreach ($f in $PmInstallFiles) { $p = Join-Path $InstallDir $f; if ((Test-Path $p) -and -not $DryRun) { Remove-Item $p -Force } }
        # the companion app's data (the browser part's folder; no setting is in it) and the folder above it once empty
        $appData = [Environment]::ExpandEnvironmentVariables($PmNames.kAppDataWin)
        if ($DryRun) { if (Test-Path -LiteralPath $appData) { Dry "would remove $appData" } }
        elseif (Test-Path -LiteralPath $appData) {
            try {
                Remove-Item -LiteralPath $appData -Recurse -Force
                $up = Split-Path $appData
                if (-not @(Get-ChildItem -LiteralPath $up -Force).Count) { Remove-Item -LiteralPath $up -Force }
            } catch { Warn "The companion app's data was not all removed ($($_.Exception.Message)): close the app, then delete $appData" }
        }
        # U-1: early builds (2026-11-22) kept a copy of MPC Video Renderer's file in backup\; nothing uses it any more
        $bk = Join-Path $InstallDir 'backup'
        if (Test-Path -LiteralPath $bk) {
            foreach ($f in @(Get-ChildItem -LiteralPath $bk -Filter 'MpcVideoRenderer*.ax' -File -ErrorAction SilentlyContinue)) { if ($DryRun) { Dry "would remove $($f.FullName)" } else { Remove-Item -LiteralPath $f.FullName -Force } }
            if (-not $DryRun -and -not @(Get-ChildItem -LiteralPath $bk -Force).Count) { Remove-Item -LiteralPath $bk -Force }
        }
        Progress 100 'Removed'
        Info "Removed (logs are kept in $InstallDir\logs)."
    }

    'recheck' {
        # started hidden (as the user, not elevated) when a PushMPC player starts: after a Plex or player update, the
        # proxy / libmpv swaps go back in; administrator permission is asked (UAC) only when something must change
        $mx = New-Object Threading.Mutex($false, 'Local\PushMpcRecheck')
        $own = $false; try { $own = $mx.WaitOne(0) } catch [Threading.AbandonedMutexException] { $own = $true }
        if (-not $own) { break }
        try {
            # its own log (it runs hidden): logs\recheck.log, kept short
            $pl = Join-Path $InstallDir 'logs\recheck.log'
            if (-not $DryRun) { try { if ((Test-Path -LiteralPath $pl) -and (Get-Item -LiteralPath $pl).Length -gt 256KB) { Remove-Item -LiteralPath $pl -Force }; Start-Transcript -LiteralPath $pl -Append | Out-Null } catch { } }
            $state = Read-State
            Invoke-SetupSteps check '' $state
            if (-not $DryRun) { Write-State $state }
            try { Stop-Transcript | Out-Null } catch { }
        } finally { $mx.ReleaseMutex(); $mx.Dispose() }
    }
    'repack-runtime' { Invoke-RepackRuntime }
    'repack-pushflow' { Invoke-RepackPushFlow }
    'gpu-vendor' {
        # which vendor's runtime package this PC takes (Resolve-GpuVendor); nothing is changed. -Machine: "@@plan|vendor=X",
        # after a card change also "@@plan|cards=<vendors present>" (e.g. "Intel", "Intel+NVIDIA") for the updater's log line
        if ($Machine) { M "plan|vendor=$GpuVendor"; if ($GpuVendorChange -and $GpuCards) { M "plan|cards=$($GpuCards -replace ' \+ ', '+')" } } else { Info "runtime package: $GpuVendor" }
    }
    'autoplan' {
        # Auto's engine choice for this PC (nothing is changed); with -Machine "@@plan|key=value" lines
        $p = Get-AutoPlan
        if ($Machine) { foreach ($pr in $p.PSObject.Properties) { M "plan|$($pr.Name)=$($pr.Value)" } } else { Show-AutoPlan $p }
        # -Apply: what install does with it (auto-plan.json, pmml.txt), e.g. after a GPU change
        if ($Apply) { $state = Read-State; Write-PmmlChoice $p $state; Save-AutoPlan $p; Write-State $state }
    }

    'plan' {
        # What install (or an update to -ReleaseManifest) needs; nothing is changed. Lines "@@plan|key=value" with -Machine.
        $pkg = $Runtime
        if ($ReleaseManifest) { $r = Get-ReleaseRuntime (Read-Json (Resolve-Path $ReleaseManifest).Path); if ($r) { $pkg = $r } }
        $out = [ordered]@{ vendor = $GpuVendor; 'runtime-version' = $pkg.Version; 'runtime-asset' = $pkg.Asset; 'runtime-url' = $pkg.Url; 'runtime-sha256' = $pkg.Sha256
                           'runtime-file' = (Join-Path $InstallDir "download\$($pkg.Asset)") }
        if (Test-RuntimeCurrent (Join-Path $InstallDir 'runtime') $pkg -Package) { $out.runtime = 'current' }   # the overlays and add-ons: a small fetch by install
        elseif ((Test-RuntimeCurrent (Get-StagedRuntime $pkg) $pkg) -or (Test-RuntimeCurrent (Join-Path $StageDir 'runtime') $pkg -Package)) { $out.runtime = 'staged' }
        else {
            $ex = Find-ExistingRuntimeDir
            if ($ex) { $out.runtime = 'existing'; $out['runtime-existing'] = $ex }
            else {
                $found = ''
                foreach ($zip in @($RuntimePackage, $(if ($PackageCache) { Join-Path $PackageCache $pkg.Asset }), $out['runtime-file'])) {
                    if ($zip -and (Test-Path $zip) -and (Get-Sha256 $zip) -ieq $pkg.Sha256) { $found = $zip; break }
                }
                if ($found) { $out.runtime = 'package'; $out['runtime-package'] = $found } else { $out.runtime = 'download' }
            }
            $out.pushflow = Find-PushFlowSource
            $out['pushflow-url'] = $PushFlow.Url
            $out['pushflow-sha256'] = $PushFlow.Sha256
            $out['pushflow-file'] = (Join-Path $InstallDir "download\$($PushFlow.Asset)")
        }
        $ap = Get-AutoPlan
        $out['gpu'] = $ap.gpu; $out['gpu-family'] = $ap.family; $out['engine'] = $ap.directshow; $out['fsr-sdk240'] = $ap.fsrSdk240
        foreach ($k in $out.Keys) { if ($Machine) { M "plan|$k=$($out[$k])" } else { Info ("{0,-18} {1}" -f $k, $out[$k]) } }
    }

    'prepare-runtime' {
        # For PushMpcUpdater.exe: the release's runtime in staging\runtime-<version> (the updater swaps it in later).
        # Without one: only what Microsoft's server did not deliver for the installed runtime (its unfetched=), in place.
        # Answers staging=<folder> or current=1, and overlay=failed when a newer file could not be fetched (then never current=1).
        if (-not $ReleaseManifest) { Complete-RuntimeVc (Join-Path $InstallDir 'runtime'); break }
        $pkg = Get-ReleaseRuntime (Read-Json (Resolve-Path $ReleaseManifest).Path)
        if (-not $pkg) { Fail 'The release manifest has no runtime for this GPU.' }
        $src = Prepare-Runtime $pkg
        if ($OverlayLate -and $Machine) { M 'result|overlay=failed' }
        if ($src -eq (Join-Path $InstallDir 'runtime')) { Info "runtime $($pkg.Version) $(Get-RuntimeWord 'is current')"; if ($Machine -and -not $OverlayLate) { M 'result|current=1' } }
        elseif ($src) { Set-ChoicesVendor; Info "runtime staged in $src"; if ($Machine) { M "result|staging=$src" } }
        elseif (-not $DryRun) { Fail 'The runtime could not be prepared.' }
    }

    'status' {
        Step "PushMPC in $InstallDir"
        $st = Read-State
        # the components, then every folder state.json says a fetch step filled (one check: its manifest's files)
        foreach ($n in @($Components) + @(@(Get-StateValue $st 'fetched') | Where-Object { $_ })) {
            $d = Join-Path $InstallDir $n
            $m = Read-Manifest $d; $comp = $n -in $Components
            $line = if ($comp) { Component-Summary $d } else { "fetched, $(if ($m) { @($m.files).Count } else { 0 }) files" }
            if ($m -or -not $comp) { $bad = Test-ComponentFiles $d -Hash:$Verify; if ($bad) { $line += " - PROBLEM: $bad" } elseif ($Verify) { $line += ' - all hashes match' } }
            Info ("{0,-8} {1}" -f $n, $line)
            $pv = Join-Path $InstallDir "previous\$n"
            if (Test-Path $pv) { Info ("         previous: {0}" -f (Component-Summary $pv)) }
        }
        if ($Verify) {   # every program file in the install folder: does it start on a PC without Microsoft's Visual C++ runtime?
            $gaps = @(Get-VcGaps @(Get-ChildItem -LiteralPath $InstallDir | Where-Object { $_.Name -notin 'previous', 'backup', 'staging', 'download' } | ForEach-Object FullName))
            foreach ($g in $gaps) { Warn "Visual C++ runtime: $($g.Text)" }
            if (-not $gaps.Count) { Info 'Visual C++ runtime: complete' }
        }
        $core = Read-Manifest (Join-Path $InstallDir 'core'); $run = Read-Manifest (Join-Path $InstallDir 'runtime')
        if ($core -and $run -and ($core.kv['requires-runtime'] -split '\|') -notcontains $run.kv['version']) { Warn "The core needs runtime $($core.kv['requires-runtime']) but $($run.kv['version']) is installed." }
        $reg = "HKCU:\Software\Classes\CLSID\$FilterClsid\InprocServer32"
        if (Test-Path $reg) { Info "registered: $((Get-ItemProperty $reg).'(default)')" } else { Info 'registered: no' }
        if (Test-Path (Join-Path $InstallDir $PmInstallRoot.kPendingJson)) { Warn 'An update is waiting for MPC-HC to close (apply-pending).' }
        Invoke-SetupSteps status '' $st   # each player step's own lines (players.json setup status)
    }

    { $_ -like 'step-*' } {
        $inst = $Action -eq 'step-install'   # state.json in -InstallDir; fake roots: see the usage
        if ($inst -and -not $DryRun) { New-Item -ItemType Directory -Force $InstallDir | Out-Null }
        $state = Read-State
        foreach ($f in $OneStep[$(if ($inst) { 'fn' } else { 'undo' })]) { & $f $state }
        Write-State $state
    }
}
exit 0
