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
    module), PushFlow's runtime for this GPU goes into <InstallDir>\pmml (pmml-fetch.ps1 by ml-runtime-pin.json:
    TensorRT-RTX on RTX, OpenVINO on Intel; -Pmml No declines it), Auto's engine choice is logged and saved as
    auto-plan.json, PushFlow's pmml.txt is written from it, AMD
    FSR SDK 2.4 is fetched on Radeon RX 6000 / 7000 / 9000 (-FidelityFx Package declines it), and capture mode
    (pushmpc-capture.ps1, PushFPS's window capture) is switched on only for players without a native route
    (-Capture Auto|On|Off). -NoVlc skips VLC. Tests: PUSHMPC_TEST_GPU="<vendor>:<device>:<name>" stands in for the GPU.
  Test switches: -NoMpcHc (no MPC-HC, MPC-VR or NVIDIA profile change), -NoRegister (no regsvr32), -NoTask (no logon task),
    -NoMpcBe (no MPC-BE change); MPC-BE steps alone against a fake root:
    pushmpc-install.ps1 mpcbe-apply|mpcbe-remove -InstallDir <scratch> -MpcBeRegRoot <HKCU:\...> -MpcBeExe <fake mpc-be64.exe>
                        -MpcBeBackupKey <HKCU:\...> [-DryRun]
    -NoPotPlayer (no PotPlayer change); PotPlayer steps alone against a fake root:
    pushmpc-install.ps1 potplayer-apply|potplayer-remove -InstallDir <scratch> -PotRegRoot <HKCU:\...> -PotPlayerExe <fake PotPlayerMini64.exe> [-DryRun]
    -NoMpv (no mpv / SMPlayer change); the mpv route alone against a fake root (mpv-integration.ps1 -Root):
    pushmpc-install.ps1 mpv-apply|mpv-remove -StageDir <stage> -InstallDir <root>\AppData\Local\PushMPC -MpvRoot <root> [-DryRun]
  mpv route (preview): the optional "vsplugin" component (pushmpc_vs.dll, pushmpc.vpy,
    mpv-integration.ps1, vapoursynth-pin.json) is staged only when pushmpc_vs.dll is built. Install adds it, fetches the
    VapourSynth runtime pinned in vapoursynth-pin.json (skipped while the pins say TODO) and runs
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
    [ValidateSet('stage', 'package', 'install', 'update', 'apply-pending', 'rollback', 'uninstall', 'status', 'plan', 'prepare-runtime', 'mpcbe-apply', 'mpcbe-remove', 'potplayer-apply', 'potplayer-remove', 'mpv-apply', 'mpv-remove', 'autoplan', 'recheck', 'gpu-vendor', 'repack-runtime', 'repack-pushflow')]
    [string]$Action,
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
    [ValidateSet('Ask', 'Yes', 'No')]
    [string]$ExperimentalExtras = 'Yes',   # unlocks and community ports are on by default (No leaves them out)
    [ValidateSet('Auto', 'NVIDIA', 'AMD')]
    [string]$Gpu = 'Auto',
    # where the seven NVIDIA Video Effects files (runtime\nvidia-vfg) come from: Package = Veyra's runtime package (default;
    # byte-identical to NVIDIA's wheel, no extra download), Wheel = NVIDIA's PyPI wheel (scripts\nvidia-vfx-fetch.ps1,
    # pinned). The package's own copy missing: the wheel is used either way.
    [ValidateSet('Package', 'Wheel')]
    [string]$VfxSource = 'Package',
    # AMD's FidelityFX DLLs: Package = the runtime package's SDK 2.3.0 set, Sdk240 = AMD FSR SDK 2.4.0 (upscaler 4.1.2: FSR 4.1 on
    # RX 6000 too; runtime-pins.json FidelityFX, pinned, AMD-signed), Auto = Sdk240 on an AMD GPU unless the unlock Fsr4Int8 is
    # switched off (PUSHMPC_DISABLE_FSR4INT8=1 or HKCU\Software\PushMPC\Unlocks Fsr4Int8 = 0)
    [ValidateSet('Auto', 'Package', 'Sdk240')]
    [string]$FidelityFx = 'Auto',
    # Intel's XeSS DLLs (XeSS SR, XeSS frame generation, XeLL; scripts\xess-fetch.ps1, Intel SDK 3.0.2, pinned, Intel-signed) into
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
    # MPC-BE: skip it; tests: a fake registry root, a fake mpc-be64.exe (counts as installed), the backup key
    [switch]$NoMpcBe,
    [string]$MpcBeRegRoot = 'HKCU:\Software\MPC-BE',
    [string]$MpcBeExe = '',
    [string]$MpcBeBackupKey = 'HKCU:\Software\PushMPC\MpcBeBackup',
    [switch]$NoPotPlayer,
    [string]$PotRegRoot = 'HKCU:\Software\DAUM\PotPlayerMini64',
    [string]$PotPlayerExe = '',
    [string]$PotLavPath = '',
    # mpv route: skip it; tests: a fake root for mpv-integration.ps1 (-Root); stage: the plugin build; the runtime pins
    [switch]$NoMpv,
    [string]$MpvRoot = '',
    [string]$VsPluginDll = '',
    [string]$VsPinFile = '',
    # VLC: skip it; stage: the VLC module build (libpushmpc_plugin.dll; staged as vlc\ with pushmpc-vlc.ps1)
    [switch]$NoVlc,
    [string]$VlcPlugin = '',
    # stage: the VLC module's pushcore bridge (pm_pushcore.dll, vlc-plugin.yml's bridge-win64) and its Direct3D 11 output
    # (libpushmpc_d3d11_plugin.dll; default: next to -VlcPlugin), staged beside the plugin
    [string]$VlcBridge = '',
    [string]$VlcD3d11 = '',
    # stage: the Kodi add-on package (kodi-addon.yml's artifact: kodi21\inputstream.pushmpc, kodi22\inputstream.pushmpc),
    # staged as kodi\ with kodiaddon\install\install.ps1; install: -NoKodi skips it
    [string]$KodiPackage = '',
    [switch]$NoKodi,
    # stage: the Plex proxy build (mpv.yml's plexnative artifact: avfilter-8.dll, pushmpc-avfilter-8.*.dll,
    # pushmpc_engine.dll), staged as plexnative\ with mpvnative\install\pushmpc-plex-native.ps1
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
    [string]$CaptureStartMenu = '',
    # tests: the folder that holds Plex\Plex HTPC and Plex\Plex (default %ProgramFiles%)
    [string]$PlexRoot = '',
    # the pmml runtime folder (PushFlow on other ONNX Runtime EPs); default: PMML_RUNTIME, HKCU MlRuntime, <InstallDir>\pmml
    [string]$PmmlRuntime = '',
    [switch]$Apply,
    # PushFlow's runtime for this GPU (pmml: TensorRT-RTX on RTX, OpenVINO on Intel) into <InstallDir>\pmml: Auto | Yes | No.
    # Auto on a repair or update follows the first install (Use-EarlierChoices); Yes asks for it then
    [ValidateSet('Auto', 'Yes', 'No')]
    [string]$Pmml = 'Auto',
    # the anime upscalers (ArtCNN MIT, CuNNy LGPL-3.0, AnimeSR Apache-2.0) for pmml: their weights from the authors' own
    # release places, pinned by size and SHA-256 (anime-models-fetch.ps1, anime-models-pin.json), into <InstallDir>\pmml\graphs\anime-sr;
    # with them pmml's runtime (DirectML) on GPUs that get no PushFlow runtime. Yes (default) | No
    [ValidateSet('Yes', 'No')]
    [string]$AnimeUpscalers = 'Yes',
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
    # stage: the updater build (default <repo>\updater\build\bin\PushMpcUpdater.exe)
    [string]$UpdaterExe = '',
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
# the pinned downloads (hash, pin check, fetch, unpack), staged beside the names table; the workflows load the same file
$FetchFile = Join-Path (Split-Path -Parent $NamesFile) 'pm_fetch.ps1'
if (-not (Test-Path -LiteralPath $FetchFile)) { Fail "pm_fetch.ps1 is missing next to ${NamesFile}: run the Setup again" }
. $FetchFile
# what travels with this script in every package (flat, beside it; paths from the repo's scripts folder), and Setup's parts,
# loaded here into this scope: the shared part (scripts/pm_install*.ps1) and one part per player route (routes/<host>/install)
$InstallerFiles = @('pushmpc-install.ps1', 'pm_names.ps1', 'pm_players.ps1', 'pm_fetch.ps1', 'runtime-pins.json', 'pm_install.ps1')
foreach ($setupPart in @($InstallerFiles -like '*pm_install*.ps1')) {
    $setupPartFile = @((Join-Path $PSScriptRoot (Split-Path -Leaf $setupPart)), (Join-Path $PSScriptRoot $setupPart)) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $setupPartFile) { Fail "$(Split-Path -Leaf $setupPart) is missing next to ${PSCommandPath}: run the Setup again" }
    . $setupPartFile
}
# the roots from the table: the per-user data root (the -InstallDir default; mpv's NVIDIA runtime lives under it whatever
# -InstallDir says) and the machine-wide root (made elevated: the Plex proxy records)
$PmDataRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kDataRootWin)
$PmMachineRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kMachineRootWin)
if (-not $InstallDir) { $InstallDir = $PmDataRoot }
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
$MpcFiltersKey = 'HKCU:\Software\MPC-HC\MPC-HC\Filters\x64'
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









function Get-MpcEntries {
    if (-not (Test-Path $MpcFiltersKey)) { return @() }
    @(Get-ChildItem $MpcFiltersKey | Where-Object { $_.PSChildName -match '^\d{4}$' } | ForEach-Object { [pscustomobject]@{ Key = $_.PSPath; Name = $_.PSChildName; Props = (Get-ItemProperty $_.PSPath) } })
}
function Set-MpcHcEntry($state) {
    if ($NoMpcHc) { Info 'MPC-HC entry skipped (-NoMpcHc)'; return }
    foreach ($ini in @((Join-Path $env:APPDATA 'MPC-HC\mpc-hc64.ini'), (Join-Path ${env:ProgramFiles} 'MPC-HC\mpc-hc64.ini'))) {
        if (Test-Path $ini) { Warn "MPC-HC keeps its settings in $ini (INI mode): add PushMPC Filter in Options > External Filters by hand (Prefer)." ; return }
    }
    $entries = Get-MpcEntries
    $ours = $entries | Where-Object { $_.Props.CLSID -eq $FilterClsid } | Select-Object -First 1
    if ($ours) { $key = $ours.Key; $name = $ours.Name; Info "MPC-HC External Filters: updating entry $name" }
    else {
        $n = 0; while ($entries | Where-Object { $_.Name -eq ('{0:D4}' -f $n) }) { $n++ }
        $name = '{0:D4}' -f $n; $key = Join-Path $MpcFiltersKey $name
        Info "MPC-HC External Filters: adding entry $name"
    }
    $types = @('{73646976-0000-0010-8000-00AA00389B71}', '{3231564E-0000-0010-8000-00AA00389B71}', '{73646976-0000-0010-8000-00AA00389B71}', '{30313050-0000-0010-8000-00AA00389B71}')
    if ($DryRun) { Dry "would write $key (PushMPC Filter, Prefer, NV12/P010)" }
    else {
        # MPC-HC's Filters keys this entry creates: uninstall removes them again while they are empty
        $made = @(@((Split-Path $MpcFiltersKey), $MpcFiltersKey) | Where-Object { -not (Test-Path $_) })
        if ($made.Count -and -not (Get-StateValue $state 'mpcCreatedKeys')) { Set-StateValue $state 'mpcCreatedKeys' ($made -join '|'); Write-State $state }   # on disk before the keys are made
        if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse -Force }   # our own entry: rewritten whole
        New-RegKey $key
        New-ItemProperty $key -Name SourceType -PropertyType DWord -Value 0 -Force | Out-Null
        New-ItemProperty $key -Name Enabled -PropertyType DWord -Value 1 -Force | Out-Null
        New-ItemProperty $key -Name Name -PropertyType String -Value 'PushMPC Filter' -Force | Out-Null
        New-ItemProperty $key -Name CLSID -PropertyType String -Value $FilterClsid -Force | Out-Null
        New-ItemProperty $key -Name DisplayName -PropertyType String -Value "@device:sw:{083863F1-70DE-11D0-BD40-00A0C911CE86}\$FilterClsid" -Force | Out-Null
        for ($i = 0; $i -lt $types.Count; $i++) {
            New-ItemProperty $key -Name ('org{0:D4}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null
            New-ItemProperty $key -Name ('mod{0:D4}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null
        }
        New-ItemProperty $key -Name LoadType -PropertyType DWord -Value 0 -Force | Out-Null      # Prefer
        New-ItemProperty $key -Name Merit -PropertyType DWord -Value 0x00200001 -Force | Out-Null
    }
    # SVP's VapourSynth filter interpolates too: frame generation twice would stack. Disabled here (and noted), and
    # enabled again by uninstall only if this installer disabled it.
    $vs = $entries | Where-Object { $_.Props.CLSID -eq $VapourSynthClsid -and $_.Props.Enabled -eq 1 }
    foreach ($e in $vs) {
        Warn "SVP's VapourSynth Filter (entry $($e.Name)) is disabled: SVP's interpolation and PushMPC's frame generation would stack. Tick it again in MPC-HC Options > External Filters to use SVP."
        # the restore record first, on disk: a failed install must not lose that SVP's filter was disabled (S3)
        Set-StateValue $state 'disabledVapourSynth' $e.Name; Write-State $state
        if ($DryRun) { Dry "would set $($e.Key) Enabled=0" } else { Set-ItemProperty $e.Key -Name Enabled -Value 0 }
    }
}
function Remove-MpcHcEntry($state) {
    $entries = Get-MpcEntries
    foreach ($e in ($entries | Where-Object { $_.Props.CLSID -eq $FilterClsid })) {
        if ($DryRun) { Dry "would remove $($e.Key)" } else { Remove-Item $e.Key -Recurse -Force }
        Info "MPC-HC External Filters: entry $($e.Name) removed"
    }
    # the Filters keys the install created, when nothing else is in them now (deepest first)
    $made = "$(Get-StateValue $state 'mpcCreatedKeys')"
    if ($made) {
        foreach ($k in @($made.Split('|') | Sort-Object Length -Descending)) {
            if (-not (Test-Path $k)) { continue }
            if (@(Get-ChildItem $k).Count -or (Get-Item $k).ValueCount) { continue }
            if ($DryRun) { Dry "would remove the empty key $k" } else { Remove-Item $k -Force; Info "MPC-HC: the empty key $k (made by the install) removed" }
        }
    }
    if ($state.disabledVapourSynth) {
        $e = $entries | Where-Object { $_.Name -eq $state.disabledVapourSynth -and $_.Props.CLSID -eq $VapourSynthClsid }
        if ($e -and $e.Props.Enabled -eq 0) {
            if ($DryRun) { Dry "would set $($e.Key) Enabled=1" } else { Set-ItemProperty $e.Key -Name Enabled -Value 1 }
            Info "SVP's VapourSynth Filter enabled again (this installer had disabled it)"
        }
    }
}
# MPC Video Renderer's HDR settings (user-approved): local tone mapping on, type Spline (7). The filter sets HdrDisplayNits
# to the peak of the display it plays on, at each HDR playback (it follows the active Windows HDR profile). The values
# found first are kept in HKCU\Software\PushMPC\MpcVrBackup ("absent" = the value did not exist); uninstall restores the
# tone mapping on/off and type from it, but never HdrDisplayNits: that one belongs to whichever display and HDR profile
# is active at the time, and the value saved at first use can be another display's (user decision 2026-11-29).
$MpcVrKey = 'HKCU:\Software\MPC-BE Filters\MPC Video Renderer'
$MpcVrBackupKey = 'HKCU:\Software\PushMPC\MpcVrBackup'
$MpcVrValues = @('HdrLocalToneMapping', 'HdrLocalToneMappingType', 'HdrDisplayNits')
function Set-MpcVrHdr {
    if ($DryRun) { Dry "would set $MpcVrKey HdrLocalToneMapping=1, HdrLocalToneMappingType=7 (Spline), keeping the old values in $MpcVrBackupKey"; return }
    if (-not (Test-Path $MpcVrKey)) { New-RegKey $MpcVrKey }
    if (-not (Test-Path $MpcVrBackupKey)) {
        New-RegKey $MpcVrBackupKey
        foreach ($n in $MpcVrValues) {
            $v = (Get-ItemProperty -Path $MpcVrKey -Name $n -ErrorAction SilentlyContinue).$n
            if ($null -ne $v) { New-ItemProperty -Path $MpcVrBackupKey -Name $n -Value ([int]$v) -PropertyType DWord -Force | Out-Null }
            else { New-ItemProperty -Path $MpcVrBackupKey -Name $n -Value 'absent' -PropertyType String -Force | Out-Null }
        }
    }
    New-ItemProperty -Path $MpcVrKey -Name 'HdrLocalToneMapping' -Value 1 -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $MpcVrKey -Name 'HdrLocalToneMappingType' -Value 7 -PropertyType DWord -Force | Out-Null
    Info 'MPC Video Renderer: HDR local tone mapping on, type Spline (previous values kept for uninstall)'
}
function Restore-MpcVrHdr {
    if (-not (Test-Path $MpcVrBackupKey)) { return }
    if ($DryRun) { Dry "would restore $MpcVrKey from $MpcVrBackupKey"; return }
    foreach ($n in $MpcVrValues) {
        if ($n -eq 'HdrDisplayNits') { continue }   # display-dependent: left as the active display's profile set it
        $v = (Get-ItemProperty -Path $MpcVrBackupKey -Name $n -ErrorAction SilentlyContinue).$n
        if ($null -eq $v) { continue }
        if ($v -is [string] -and $v -eq 'absent') { Remove-ItemProperty -Path $MpcVrKey -Name $n -ErrorAction SilentlyContinue }
        elseif (Test-Path $MpcVrKey) { New-ItemProperty -Path $MpcVrKey -Name $n -Value ([int]$v) -PropertyType DWord -Force | Out-Null }
    }
    Remove-Item -Path $MpcVrBackupKey -Recurse -Force
    Info 'MPC Video Renderer: HDR settings restored to what they were before PushMPC'
}

# ------------------------------------------------------------------------------------------------ MPC-BE
# MPC-BE (x64) keeps its settings in HKCU\Software\MPC-BE unless mpc-be64.ini exists next to mpc-be64.exe or in
# %APPDATA%\MPC-BE (INI mode: the user adds the filter by hand, as for MPC-HC). External filters are
# ExternalFilters\NNN (3 digits, read in order until the first missing number) with Name, SourceType (0 registered),
# Enabled, CLSID, DisplayName, LoadType (0 Prefer), Merit and MT_000... (major type GUID followed by the subtype GUID).
# Its own MPC Video Decoder defaults to D3D11 native decoding, which cannot feed a filter between it and the renderer
# (it then decodes in software): HwDecoder is set to 2 (D3D11 copy-back), the value found first kept in
# HKCU\Software\PushMPC\MpcBeBackup ("absent" = none) and restored on uninstall unless the user changed it since.
# Nothing is written when MPC-BE is not installed. Tests: -MpcBeRegRoot (a fake root), -MpcBeExe (a fake mpc-be64.exe
# that counts as installed), -MpcBeBackupKey; actions mpcbe-apply / mpcbe-remove run only these steps.
$MpcBeFilters = Join-Path $MpcBeRegRoot 'ExternalFilters'
$MpcBeDecoderKey = Join-Path $MpcBeRegRoot 'Filters\MPC Video Decoder'
# the installed mpc-be64.exe (same rules as the filter's MpcBeInstalled()), or '' when MPC-BE is not here
function Find-MpcBeExe {
    if ($MpcBeExe) { if (Test-Path -LiteralPath $MpcBeExe -PathType Leaf) { return $MpcBeExe }; return '' }
    return "$(Find-PlayerFile 'mpc-be')"
}
function Get-MpcBeIni([string]$exe) {
    foreach ($ini in @((Join-Path (Split-Path -Parent $exe) 'mpc-be64.ini'), $(if (-not $MpcBeExe) { Join-Path $env:APPDATA 'MPC-BE\mpc-be64.ini' }))) {
        if ($ini -and (Test-Path -LiteralPath $ini)) { return $ini }
    }
    return ''
}
function Get-MpcBeEntries {
    if (-not (Test-Path $MpcBeFilters)) { return @() }
    @(Get-ChildItem $MpcBeFilters | Where-Object { $_.PSChildName -match '^\d{3}$' } | Sort-Object PSChildName | ForEach-Object { [pscustomobject]@{ Key = $_.PSPath; Name = $_.PSChildName; Props = (Get-ItemProperty $_.PSPath) } })
}
function Set-MpcBeEntry($state) {
    if ($NoMpcBe) { Info 'MPC-BE skipped (-NoMpcBe)'; return }
    $exe = Find-MpcBeExe
    if (-not $exe) { Info 'MPC-BE is not installed: nothing changed for it'; return }
    $ini = Get-MpcBeIni $exe
    if ($ini) {
        Warn "MPC-BE keeps its settings in $ini (INI mode): add PushMPC Filter in Options > External Filters by hand (Prefer), and set MPC Video Decoder's hardware decoding to D3D11 copy-back."
        return
    }
    $entries = Get-MpcBeEntries
    $ours = $entries | Where-Object { $_.Props.CLSID -eq $FilterClsid } | Select-Object -First 1
    if ($ours) { $key = $ours.Key; $name = $ours.Name; Info "MPC-BE External Filters: updating entry $name" }
    else {
        $n = 0; while ($entries | Where-Object { $_.Name -eq ('{0:D3}' -f $n) }) { $n++ }
        $name = '{0:D3}' -f $n; $key = Join-Path $MpcBeFilters $name
        Info "MPC-BE External Filters: adding entry $name"
    }
    $vids = '{73646976-0000-0010-8000-00AA00389B71}'
    $types = @("$vids{3231564E-0000-0010-8000-00AA00389B71}", "$vids{30313050-0000-0010-8000-00AA00389B71}")   # NV12, P010
    if ($DryRun) { Dry "would write $key (PushMPC Filter, Prefer, NV12/P010)" }
    else {
        if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse -Force }   # our own entry: rewritten whole
        New-RegKey $key
        New-ItemProperty $key -Name Name -PropertyType String -Value 'PushMPC Filter' -Force | Out-Null
        New-ItemProperty $key -Name SourceType -PropertyType DWord -Value 0 -Force | Out-Null
        New-ItemProperty $key -Name Enabled -PropertyType DWord -Value 1 -Force | Out-Null
        New-ItemProperty $key -Name CLSID -PropertyType String -Value $FilterClsid -Force | Out-Null
        New-ItemProperty $key -Name DisplayName -PropertyType String -Value "@device:sw:{083863F1-70DE-11D0-BD40-00A0C911CE86}\$FilterClsid" -Force | Out-Null
        New-ItemProperty $key -Name LoadType -PropertyType DWord -Value 0 -Force | Out-Null      # Prefer
        New-ItemProperty $key -Name Merit -PropertyType DWord -Value 0x00200001 -Force | Out-Null
        for ($i = 0; $i -lt $types.Count; $i++) { New-ItemProperty $key -Name ('MT_{0:D3}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null }
    }
    $vs = $entries | Where-Object { $_.Props.CLSID -eq $VapourSynthClsid -and $_.Props.Enabled -eq 1 }
    foreach ($e in $vs) {
        Warn "SVP's VapourSynth Filter in MPC-BE (entry $($e.Name)) is disabled: SVP's interpolation and PushMPC's frame generation would stack."
        # the restore record first, on disk (a failed install keeps it)
        Set-StateValue $state 'mpcBeDisabledVapourSynth' $e.Name; Write-State $state
        if ($DryRun) { Dry "would set $($e.Key) Enabled=0" } else { Set-ItemProperty $e.Key -Name Enabled -Value 0 }
    }
    Set-MpcBeDecoder
}
function Set-MpcBeDecoder {
    $cur = (Get-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
    if ($DryRun) { Dry "would set $MpcBeDecoderKey HwDecoder=2 (D3D11 copy-back; now $(if ($null -ne $cur) { $cur } else { 'absent' })), keeping the old value in $MpcBeBackupKey"; return }
    if (-not (Test-Path $MpcBeBackupKey)) {
        New-RegKey $MpcBeBackupKey
        if ($null -ne $cur) { New-ItemProperty -Path $MpcBeBackupKey -Name HwDecoder -Value ([int]$cur) -PropertyType DWord -Force | Out-Null }
        else { New-ItemProperty -Path $MpcBeBackupKey -Name HwDecoder -Value 'absent' -PropertyType String -Force | Out-Null }
    }
    if (-not (Test-Path $MpcBeDecoderKey)) { New-RegKey $MpcBeDecoderKey }
    New-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -Value 2 -PropertyType DWord -Force | Out-Null
    Info 'MPC-BE: MPC Video Decoder set to D3D11 copy-back (HwDecoder 2; the previous value is kept for uninstall)'
}
function Remove-MpcBeEntry($state) {
    $entries = Get-MpcBeEntries
    $gone = @()
    foreach ($e in ($entries | Where-Object { $_.Props.CLSID -eq $FilterClsid })) {
        if ($DryRun) { Dry "would remove $($e.Key)" } else { Remove-Item $e.Key -Recurse -Force }
        $gone += [int]$e.Name
        Info "MPC-BE External Filters: entry $($e.Name) removed"
    }
    $vsName = Get-StateValue $state 'mpcBeDisabledVapourSynth'
    if ($gone.Count) {
        # MPC-BE reads the entries until the first missing number: the later ones move down to close the gap
        $next = 0
        foreach ($e in $entries) {
            if ($gone -contains [int]$e.Name) { continue }
            $want = '{0:D3}' -f $next; $next++
            if ($e.Name -ne $want) {
                if ($DryRun) { Dry "would renumber $($e.Name) -> $want" } else { Rename-Item -Path $e.Key -NewName $want }
                if ($vsName -eq $e.Name) { $vsName = $want }
                Info "MPC-BE External Filters: entry $($e.Name) renumbered to $want"
            }
        }
    }
    if ($vsName) {
        $k = Join-Path $MpcBeFilters $vsName
        $p = Get-ItemProperty $k -ErrorAction SilentlyContinue
        if ($p -and $p.CLSID -eq $VapourSynthClsid -and $p.Enabled -eq 0) {
            if ($DryRun) { Dry "would set $k Enabled=1" } else { Set-ItemProperty $k -Name Enabled -Value 1 }
            Info "SVP's VapourSynth Filter in MPC-BE enabled again (this installer had disabled it)"
        }
    }
    Restore-MpcBeDecoder
}
function Restore-MpcBeDecoder {
    if (-not (Test-Path $MpcBeBackupKey)) { return }
    $old = (Get-ItemProperty -Path $MpcBeBackupKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
    $cur = (Get-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
    if ($DryRun) { Dry "would restore $MpcBeDecoderKey HwDecoder to $old (now $cur)"; return }
    if ($null -ne $cur -and [int]$cur -ne 2) { Info "MPC-BE: HwDecoder left at $cur (changed after PushMPC set it)" }
    elseif ($old -is [string] -and $old -eq 'absent') { Remove-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue; Info 'MPC-BE: MPC Video Decoder hardware mode back to its default' }
    elseif ($null -ne $old) { New-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -Value ([int]$old) -PropertyType DWord -Force | Out-Null; Info "MPC-BE: MPC Video Decoder hardware mode restored ($old)" }
    Remove-Item -Path $MpcBeBackupKey -Recurse -Force
}
# ------------------------------------------------------------------------------------------------ PotPlayer
# PotPlayer (x64, PotPlayerMini64.exe) keeps its settings in HKCU\Software\DAUM\PotPlayerMini64 unless
# PotPlayerMini64.ini exists next to the exe (INI mode: the user adds the filter by hand, see docs\user-guide.md).
# Its filter priority list ("Filter control > Filter priority (overall)") is Override\NNNN (4 digits, read in order;
# the last subkey holds only Type = -2, the end marker) with Type (1 = filter file, Path), Name, CLSID, Disabled,
# FilterType (0 = Prefer), Merit, MeritHi and mod0000... (media types: major type and subtype GUIDs in turn). The layout
# is checked on a hosted runner against a real PotPlayer (integrations.yml, job potplayer): with this entry PotPlayer
# loads PushMpcFilter.ax into its graph. Install adds the entry in front of the end marker; uninstall removes it, moves
# the later entries down and puts the end marker back where it was, so the key is as before. SVP's VapourSynth entry
# (when present and enabled) is disabled and enabled again on uninstall. PotPlayer must be closed (it rewrites its
# settings when it closes). The renderer (MPC Video Renderer) and the decoder (copy-back) stay the user's choice:
# Setup tells them (docs\user-guide.md, PotPlayer).
# Tests: -PotRegRoot (a fake root), -PotPlayerExe (a fake PotPlayerMini64.exe that counts as installed); actions
# potplayer-apply / potplayer-remove run only these steps.
$PotOverride = Join-Path $PotRegRoot 'Override'
$PotEndType = -2
function Find-PotPlayerExe {
    if ($PotPlayerExe) { if (Test-Path -LiteralPath $PotPlayerExe -PathType Leaf) { return $PotPlayerExe }; return '' }
    return "$(Find-PlayerFile 'potplayer')"
}
function Get-PotEntries {
    if (-not (Test-Path $PotOverride)) { return @() }
    @(Get-ChildItem $PotOverride | Where-Object { $_.PSChildName -match '^\d{4}$' } | Sort-Object PSChildName | ForEach-Object {
        $p = Get-ItemProperty $_.PSPath
        $t = if ($p.PSObject.Properties['Type']) { [int64]$p.Type } else { $null }
        if ($null -ne $t -and $t -gt 2147483647) { $t -= 4294967296 }   # a DWORD read back unsigned (Windows PowerShell)
        [pscustomobject]@{ Key = $_.PSPath; Name = $_.PSChildName; Props = $p; End = ($t -eq $PotEndType); Clsid = $(if ($p.PSObject.Properties['CLSID']) { [string]$p.CLSID } else { '' }) } })
}
function Set-PotPlayerEntry($state) {
    if ($NoPotPlayer) { Info 'PotPlayer skipped (-NoPotPlayer)'; return }
    $exe = Find-PotPlayerExe
    if (-not $exe) { Info 'PotPlayer is not installed: nothing changed for it'; return }
    $ini = Join-Path (Split-Path -Parent $exe) 'PotPlayerMini64.ini'
    if (Test-Path -LiteralPath $ini) {
        Warn "PotPlayer keeps its settings in $ini (INI mode): add PushMPC Filter by hand (Preferences > Filter control > Filter priority (overall) > Add external filter, Prefer); see docs\user-guide.md."
        return
    }
    $ax = Join-Path $InstallDir 'filter\PushMpcFilter.ax'
    $entries = Get-PotEntries
    $ours = $entries | Where-Object { $_.Clsid -eq $FilterClsid } | Select-Object -First 1
    $created = -not (Test-Path $PotOverride)
    if ($ours) { $key = $ours.Key; $name = $ours.Name; Info "PotPlayer filter priority: updating entry $name" }
    else {
        $end = $entries | Where-Object End | Select-Object -First 1
        if ($end) {
            $name = $end.Name; $key = $end.Key
            $endName = '{0:D4}' -f ([int]$end.Name + 1)
            if ($DryRun) { Dry "would move the end marker $($end.Name) -> $endName" }
            else {
                if (Test-Path (Join-Path $PotOverride $endName)) { Remove-Item (Join-Path $PotOverride $endName) -Recurse -Force }
                Rename-Item -Path $end.Key -NewName $endName
            }
        } else {
            $n = 0; while ($entries | Where-Object { $_.Name -eq ('{0:D4}' -f $n) }) { $n++ }
            $name = '{0:D4}' -f $n; $key = Join-Path $PotOverride $name; $endName = '{0:D4}' -f ($n + 1)
            if ($DryRun) { Dry "would write the end marker $endName" }
            else { $ek = Join-Path $PotOverride $endName; New-RegKey $ek; New-ItemProperty $ek -Name Type -PropertyType DWord -Value $PotEndType -Force | Out-Null }
        }
        Info "PotPlayer filter priority: adding entry $name"
    }
    $vids = '{73646976-0000-0010-8000-00AA00389B71}'
    $types = @($vids, '{3231564E-0000-0010-8000-00AA00389B71}', $vids, '{30313050-0000-0010-8000-00AA00389B71}')   # NV12, P010
    if ($DryRun) { Dry "would write $key (PushMPC Filter, file $ax, Prefer, NV12/P010)" }
    else {
        if (Test-Path $key) { Remove-Item $key -Recurse -Force }
        New-RegKey $key
        New-ItemProperty $key -Name Type -PropertyType DWord -Value 1 -Force | Out-Null           # a filter file
        New-ItemProperty $key -Name Disabled -PropertyType DWord -Value 0 -Force | Out-Null
        New-ItemProperty $key -Name Name -PropertyType String -Value 'PushMPC Filter' -Force | Out-Null
        New-ItemProperty $key -Name CLSID -PropertyType String -Value $FilterClsid -Force | Out-Null
        New-ItemProperty $key -Name Path -PropertyType String -Value $ax -Force | Out-Null
        for ($i = 0; $i -lt $types.Count; $i++) { New-ItemProperty $key -Name ('mod{0:D4}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null }
        New-ItemProperty $key -Name FilterType -PropertyType DWord -Value 0 -Force | Out-Null     # Prefer
        New-ItemProperty $key -Name Merit -PropertyType DWord -Value 0x00200001 -Force | Out-Null
        New-ItemProperty $key -Name MeritHi -PropertyType DWord -Value 0 -Force | Out-Null
    }
    if ($created -and -not (Get-StateValue $state 'potOverrideCreated')) { Set-StateValue $state 'potOverrideCreated' $true }
    $vs = $entries | Where-Object { $_.Clsid -eq $VapourSynthClsid -and $_.Props.PSObject.Properties['Disabled'] -and [int64]$_.Props.Disabled -eq 0 }
    foreach ($e in $vs) {
        Warn "SVP's VapourSynth Filter in PotPlayer (entry $($e.Name)) is disabled: SVP's interpolation and PushMPC's frame generation would stack."
        # the restore record first, on disk (a failed install keeps it)
        Set-StateValue $state 'potDisabledVapourSynth' $e.Name; Write-State $state
        if ($DryRun) { Dry "would set $($e.Key) Disabled=1" } else { Set-ItemProperty $e.Key -Name Disabled -Value 1 }
    }
    Set-PotPlayerLav $state
    Info 'PotPlayer: choose MPC Video Renderer (Preferences > Video > Video renderer) for PushMPC to process video.'
}
# LAV Video as PotPlayer's decoder (a Prefer entry in the same list, after PushMPC's): LAV hands HDR mastering data and
# MaxCLL to the filter as side data, which PotPlayer's built-in decoder does not. Only when LAV Filters is installed
# (registered) and the list has no LAV Video entry of the user's; removed again on uninstall. -PotLavPath overrides the
# registered path (tests).
$PotLavClsid = '{EE30215D-164F-4A92-A4EB-9D4C13390F9F}'
$PotLavValues = [ordered]@{ Type = 1; Disabled = 0; Name = 'LAV Video Decoder'; CLSID = $PotLavClsid; FilterType = 0; Merit = 0x00800003; MeritHi = 0 }   # and Path
foreach ($sub in '34363248', '31435641', '43564548', '31435648', '31305641', '30395056', 'E06D8026-DB46-11CF-B4D1-00805F6CBBEA', '31435657') {   # H264 AVC1 HEVC HVC1 AV01 VP90 MPEG2 WVC1
    foreach ($guid in '{73646976-0000-0010-8000-00AA00389B71}', $(if ($sub.Length -gt 8) { "{$sub}" } else { "{$sub-0000-0010-8000-00AA00389B71}" })) { $PotLavValues['mod{0:D4}' -f ($PotLavValues.Count - 7)] = $guid }
}
# an entry exactly as Setup writes it (a LAV entry PotPlayer's user adds lists every type LAV has)
function Test-PotLavOurs($e) {
    $has = @($e.Props.PSObject.Properties | Where-Object { $_.Name -notlike 'PS*' -and $_.Name -ne 'Path' })
    return $has.Count -eq $PotLavValues.Count -and -not @($has | Where-Object { "$($_.Value)" -ne "$($PotLavValues[$_.Name])" }).Count
}
function Find-LavVideo {
    if ($PotLavPath -eq 'none') { return '' }
    if ($PotLavPath) { return $PotLavPath }
    foreach ($root in @('HKCU:\Software\Classes', 'HKLM:\Software\Classes')) {
        $v = (Get-ItemProperty -Path "$root\CLSID\$PotLavClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
        if ($v -and (Test-Path -LiteralPath $v)) { return $v }
    }
    return ''
}
function Set-PotPlayerLav($state) {
    $entries = Get-PotEntries
    if ($entries | Where-Object { $_.Clsid -eq $PotLavClsid }) { if (-not (Get-StateValue $state 'potLavEntry')) { Info 'PotPlayer: your LAV Video entry is kept as it is' }; return }
    $lav = Find-LavVideo
    if (-not $lav) { Info 'PotPlayer: LAV Filters is not installed. With LAV Video as its decoder PotPlayer passes HDR mastering data to PushMPC: install LAV Filters (github.com/Nevcairiel/LAVFilters), then run setup again.'; return }
    $end = $entries | Where-Object End | Select-Object -First 1
    if (-not $end) { return }
    $name = $end.Name; $key = $end.Key; $endName = '{0:D4}' -f ([int]$end.Name + 1)
    if ($DryRun) { Dry "would add LAV Video ($lav) as PotPlayer's decoder (entry $name, Prefer)"; return }
    if (Test-Path (Join-Path $PotOverride $endName)) { Remove-Item (Join-Path $PotOverride $endName) -Recurse -Force }
    Rename-Item -Path $key -NewName $endName
    $key = Join-Path $PotOverride $name
    New-RegKey $key
    foreach ($n in $PotLavValues.Keys) { New-ItemProperty $key -Name $n -PropertyType $(if ($PotLavValues[$n] -is [int]) { 'DWord' } else { 'String' }) -Value $PotLavValues[$n] -Force | Out-Null }
    New-ItemProperty $key -Name Path -PropertyType String -Value $lav -Force | Out-Null
    Set-StateValue $state 'potLavEntry' $name
    Info "PotPlayer: LAV Video ($lav) set as its decoder (entry $name, Prefer): HDR mastering data reaches PushMPC"
}
function Remove-PotPlayerEntry($state) {
    $entries = Get-PotEntries
    $gone = @()
    $lavName = Get-StateValue $state 'potLavEntry'
    foreach ($e in ($entries | Where-Object { $_.Clsid -eq $FilterClsid -or ($lavName -and $_.Name -eq $lavName -and $_.Clsid -eq $PotLavClsid) })) {
        if ($DryRun) { Dry "would remove $($e.Key)" } else { Remove-Item $e.Key -Recurse -Force }
        $gone += $e.Name
        Info "PotPlayer filter priority: entry $($e.Name) ($($e.Props.Name)) removed"
    }
    $vsName = Get-StateValue $state 'potDisabledVapourSynth'
    if ($gone.Count) {
        if ((Get-StateValue $state 'potOverrideCreated') -and -not ($entries | Where-Object { -not $_.End -and $gone -notcontains $_.Name })) {
            if ($DryRun) { Dry "would remove $PotOverride (PushMPC created it)" } else { Remove-Item $PotOverride -Recurse -Force }
            Info 'PotPlayer filter priority: the list PushMPC created is removed'
        } else {
            # PotPlayer reads the entries until the end marker: the later ones (and the marker) move down to close the gap
            $next = 0
            foreach ($e in $entries) {
                if ($gone -contains $e.Name) { continue }
                $want = '{0:D4}' -f $next; $next++
                if ($e.Name -ne $want) {
                    if ($DryRun) { Dry "would renumber $($e.Name) -> $want" } else { Rename-Item -Path $e.Key -NewName $want }
                    if ($vsName -eq $e.Name) { $vsName = $want }
                }
            }
        }
    }
    if ($vsName) {
        $k = Join-Path $PotOverride $vsName
        $p = Get-ItemProperty $k -ErrorAction SilentlyContinue
        if ($p -and $p.PSObject.Properties['CLSID'] -and $p.CLSID -eq $VapourSynthClsid -and [int64]$p.Disabled -eq 1) {
            if ($DryRun) { Dry "would set $k Disabled=0" } else { Set-ItemProperty $k -Name Disabled -Value 0 }
            Info "SVP's VapourSynth Filter in PotPlayer enabled again (this installer had disabled it)"
        }
    }
}

function Register-Filter([string]$ax, [switch]$Unregister) {
    if ($NoRegister) { Info "regsvr32 skipped (-NoRegister): $ax"; return }
    $rargs = @("/s"); if ($Unregister) { $rargs += "/u" }
    $rargs += "`"$ax`""
    if ($DryRun) { Dry "would run regsvr32 $($rargs -join ' ') (per user: the filter writes HKCU\Software\Classes)"; return }
    $p = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\regsvr32.exe') -ArgumentList $rargs -Wait -PassThru
    if ($p.ExitCode -ne 0) { Fail "regsvr32 failed with exit code $($p.ExitCode) for $ax" }
}

# ------------------------------------------------------------------------------------------------ mpv route (preview)
# The vsplugin component in <InstallDir>\vsplugin, the VapourSynth runtime from vapoursynth-pin.json in
# <LOCALAPPDATA>\PushMPC\vapoursynth (the folder mpv-integration.ps1 puts on the user PATH), and the mpv.conf /
# smplayer.ini changes, which mpv-integration.ps1 makes and records in <LOCALAPPDATA>\PushMPC\mpv-integration.json.
# -MpvRoot: a fake root for all of it (mpv-integration.ps1 -Root), as its own tests use.
$MpvLocal = if ($MpvRoot) { Join-Path $MpvRoot.TrimEnd('\') 'AppData\Local' } else { $env:LOCALAPPDATA }
$MpvData = $PmNames.kDataRootWin.Replace('%LOCALAPPDATA%', $MpvLocal)   # the data root, as mpv-integration.ps1's Get-PmEnv builds it
$VsRuntimeDir = Join-Path $MpvData 'vapoursynth'
$MpvStateFile = Join-Path $MpvData 'mpv-integration.json'
function Get-MpvIntegrationScript {
    foreach ($p in @((Join-Path $InstallDir 'vsplugin\mpv-integration.ps1'), $(if ($StageDir) { Join-Path $StageDir 'vsplugin\mpv-integration.ps1' }), (Join-Path $repo 'integrations\mpv\mpv-integration.ps1'))) {
        if ($p -and (Test-Path -LiteralPath $p)) { return $p }
    }
    return ''
}
# Runs mpv-integration.ps1 in this process (dot-sourced here, so its param variables stay in this function: the
# parameters below must not share their names: Action, Root, ScriptPath, MpvExe, NoSmplayer, RuntimeOnPath).
function Invoke-MpvIntegration([string]$mpvAction, [switch]$onPath, [switch]$noSm) {
    $mi = Get-MpvIntegrationScript
    if (-not $mi) { Warn 'mpv-integration.ps1 not found'; return @() }
    . $mi
    if ($mpvAction -eq 'Detect') { return (Find-PmPlayers (Get-PmEnv $MpvRoot) @()) }
    return @(Invoke-PmMpvIntegration -Action $mpvAction -Root $MpvRoot -ScriptPath (Join-Path $InstallDir 'vsplugin\pushmpc.vpy') -MpvExe @() `
        -NoSmplayer:$noSm -RuntimeOnPath:$onPath -WhatIf:$DryRun)
}
function Test-PinTodo($o) { return ($null -eq $o) -or ("$($o.url) $($o.sha256) $($o.version) $($o.tag)" -match 'TODO') }
# 'ours' (installed or fetched), 'user' (a VapourSynth already on the PATH), 'dry', or '' (not available)
# the folder with VSScript.dll in a runtime folder: its root (older portables) or the wheel's package folder (R7x+)
function Get-VsScriptDir([string]$root) {
    foreach ($d in @($root, (Join-Path $root 'lib\site-packages\vapoursynth'))) { if (Test-Path -LiteralPath (Join-Path $d 'VSScript.dll')) { return $d } }
    return ''
}
# RC2 F5: SVP puts its mpv64 folder (with SVP's own VSScript.dll and Python) on the user PATH. That VapourSynth belongs
# to SVP (its version, its plugins, updated by SVP): it never counts as the user's own; PushMPC fetches its own runtime.
function Test-InSvpFolder([string]$dir) {
    $d = $dir.Trim().Trim('"').TrimEnd('\')
    if (-not $d) { return $false }
    $roots = if ($MpvRoot) { @("$MpvRoot\Program Files\SVP 4", "$MpvRoot\Program Files (x86)\SVP 4") } else { @("$env:ProgramFiles\SVP 4", "${env:ProgramFiles(x86)}\SVP 4") }
    foreach ($r in $roots) { if ($r -and ($d -ieq $r -or $d.StartsWith("$r\", [StringComparison]::OrdinalIgnoreCase))) { return $true } }
    return $d -match '\\SVP ?4(\\|$)'
}
# the PATH searched for a VapourSynth of the user's own: the process PATH; with -MpvRoot (tests) the fake root's
# user-path.txt, as mpv-integration.ps1 keeps it
function Get-VsSearchPath {
    if (-not $MpvRoot) { return @($env:PATH -split ';' | Where-Object { $_ }) }
    $f = Join-Path $MpvRoot 'user-path.txt'
    if (-not (Test-Path -LiteralPath $f)) { return @() }
    return @([IO.File]::ReadAllText($f) -split ';' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}
# our VapourSynth, new or from an earlier Setup, with Microsoft's files: 'ours', or '' when it cannot start on this PC. Starting it
# loads the programs of Python's folder and of the one with VSScript.dll: what these lack must be in Windows' own folder, where the
# loader looks next. A plugin that lacks a file only stays out itself.
function Complete-VapourSynth {
    if (-not (Add-VcFiles $VsRuntimeDir).Error) { return 'ours' }
    $start = @($VsRuntimeDir, (Get-VsScriptDir $VsRuntimeDir) | Sort-Object -Unique | ForEach-Object { Get-ChildItem -LiteralPath $_ -File } | ForEach-Object FullName)
    if (@(Get-VcGaps $start | Where-Object { -not $_.Arch -or -not (Test-Path -LiteralPath "$env:SystemRoot\System32\$($_.Name)") }).Count) { return '' }
    return 'ours'
}
function Get-VapourSynthRuntime {
    if (Get-VsScriptDir $VsRuntimeDir) { Info "VapourSynth runtime: $VsRuntimeDir"; return (Complete-VapourSynth) }
    foreach ($d in (Get-VsSearchPath)) {
        if (-not (Test-Path -LiteralPath (Join-Path $d 'VSScript.dll'))) { continue }
        if ((Join-Path $d '.').TrimEnd('.\') -ieq $VsRuntimeDir.TrimEnd('\')) { continue }
        if (Test-InSvpFolder $d) { Info "VapourSynth on the PATH in $d belongs to SVP (left alone): PushMPC uses its own runtime"; continue }
        Info "VapourSynth runtime: your own installation ($d)"; return 'user'
    }
    $pinPath = @($VsPinFile, (Join-Path $InstallDir 'vsplugin\vapoursynth-pin.json'), $(if ($StageDir) { Join-Path $StageDir 'vsplugin\vapoursynth-pin.json' }), (Join-Path $here 'vapoursynth-pin.json')) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $pinPath) { Warn 'VapourSynth runtime not fetched: vapoursynth-pin.json not found'; return '' }
    $pin = Read-Json $pinPath
    if ((Test-PinTodo $pin.python) -or (Test-PinTodo $pin.vapoursynth)) {
        Warn "VapourSynth runtime not fetched: $pinPath is not filled in yet (its versions, URLs and SHA-256 still say TODO)."
        return ''
    }
    $stage = Join-Path $InstallDir 'staging\vapoursynth'
    if ($DryRun) { Dry "would download $($pin.python.url) and $($pin.vapoursynth.url), check their pinned SHA-256 and unpack them into $VsRuntimeDir"; return 'dry' }
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    New-Item -ItemType Directory -Force $stage, (Join-Path $InstallDir 'download') | Out-Null
    foreach ($part in @($pin.python, $pin.vapoursynth)) {
        $leaf = Split-Path $part.url -Leaf
        $file = @($(if ($PackageCache) { Join-Path $PackageCache $leaf }), (Join-Path $InstallDir "download\$leaf")) | Where-Object { $_ -and (Test-Path -LiteralPath $_) -and (Get-Sha256 $_) -ieq $part.sha256 } | Select-Object -First 1
        if (-not $file) {
            $file = Join-Path $InstallDir "download\$leaf"
            Info "Downloading $($part.url)"
            $err = Save-PinnedUrl $part.url $part.sha256 $file
            if ($err) { Warn "${err}: the mpv route is not set up."; return '' }
        }
        & (Join-Path $env:SystemRoot 'System32\tar.exe') -xf $file -C $stage
        if ($LASTEXITCODE -ne 0) { Warn "$leaf could not be unpacked."; return '' }
    }
    # VapourSynth R7x+ portable: the runtime is a wheel inside the zip, unpacked to lib\site-packages (where its
    # vspipe.bat looks) and that folder added to the embeddable Python's ._pth
    if ($pin.vapoursynth.wheel) {
        $sp = Join-Path $stage ($pin.vapoursynth.wheelTo.Replace('/', '\'))
        New-Item -ItemType Directory -Force $sp | Out-Null
        foreach ($w in @(Get-ChildItem (Join-Path $stage ($pin.vapoursynth.wheel.Replace('/', '\'))) -ErrorAction SilentlyContinue)) {
            & (Join-Path $env:SystemRoot 'System32\tar.exe') -xf $w.FullName -C $sp
            if ($LASTEXITCODE -ne 0) { Warn "$($w.Name) could not be unpacked."; return '' }
        }
        foreach ($pth in @(Get-ChildItem $stage -Filter 'python*._pth')) { Add-Content -LiteralPath $pth.FullName $pin.vapoursynth.wheelTo.Replace('/', '\') }
    }
    if (-not (Get-VsScriptDir $stage)) { Warn 'The VapourSynth runtime has no VSScript.dll after unpacking: not used.'; return '' }
    Write-Manifest $stage @{ component = 'vapoursynth'; version = "$($pin.vapoursynth.tag)+python$($pin.python.version)"; 'vapoursynth-sha256' = $pin.vapoursynth.sha256; 'python-sha256' = $pin.python.sha256 }
    if (Test-Path $VsRuntimeDir) { Remove-Item $VsRuntimeDir -Recurse -Force }
    New-Item -ItemType Directory -Force (Split-Path $VsRuntimeDir) | Out-Null
    Move-Item $stage $VsRuntimeDir
    Info "VapourSynth runtime installed: $VsRuntimeDir"
    return (Complete-VapourSynth)
}
function Install-MpvRoute($state) {
    if ($NoMpv) { Info 'mpv route skipped (-NoMpv)'; return }
    $src = Join-Path $StageDir 'vsplugin'
    if (-not (Read-Manifest $src)) { Info 'mpv route: not in this build (the vsplugin component is not staged; pushmpc_vs.dll is not built yet)'; return }
    $bad = Test-ComponentFiles $src
    if ($bad) { Warn "mpv route skipped: $src is not complete ($bad)"; return }
    $players = @(Invoke-MpvIntegration 'Detect')
    foreach ($p in $players) { Info ("{0}: {1} ({2})" -f $p.Player, $p.Exe, $p.Note) }
    if (-not @($players | Where-Object { $_.Managed }).Count) { Info 'mpv route: no mpv or SMPlayer found, nothing changed (run setup again after installing one)'; return }
    $new = Read-Manifest $src
    $diff = Get-ComponentDifference (Join-Path $InstallDir 'vsplugin') $src
    if (-not $diff) { Info "vsplugin $($new.kv['version']) is already installed (every file matches this setup's)" }
    elseif ((Invoke-UpdaterApply @([pscustomobject]@{ name = 'vsplugin'; version = $new.kv['version']; staging = $src })) -eq 2) { Warn "$UpdMessage Only the files move then: run Setup again afterwards so mpv and SMPlayer use them."; return }
    else { Info "vsplugin $($new.kv['version']) installed" }
    $rt = Get-VapourSynthRuntime
    if (-not $rt) {
        Warn 'PushMPC stays off in mpv and SMPlayer: VapourSynth, which it needs there, cannot start on this PC yet. Run Setup again with an internet connection.'
        if ((Test-Path $MpvStateFile) -and -not $DryRun) { foreach ($r in (Invoke-MpvIntegration 'Uninstall')) { Info ("{0}: {1} ({2})" -f $r.Player, $r.Result, $r.Config) } }   # an earlier Setup had switched it on
        return
    }
    $smRunning = -not $DryRun -and (Get-PlayerProcesses 'smplayer').Count
    if ($smRunning) { Warn 'SMPlayer is running: its smplayer.ini is left alone (SMPlayer rewrites it when it closes); run setup again with SMPlayer closed.' }
    $rows = Invoke-MpvIntegration 'Install' -onPath:($rt -ne 'user') -noSm:$smRunning
    foreach ($r in $rows) { Info ("{0}: {1} ({2}){3}" -f $r.Player, $r.Result, $r.Config, $(if ($r.Note) { "; $($r.Note)" } else { '' })) }
    if (-not $DryRun) { Set-StateValue $state 'mpvRoute' (Get-Date).ToString('s') }
}
function Uninstall-MpvRoute($state) {
    if ($NoMpv) { Info 'mpv and SMPlayer settings left as they are (-NoMpv)'; return }
    $vs = Join-Path $InstallDir 'vsplugin'
    $ours = Read-Manifest $VsRuntimeDir
    $ours = $ours -and $ours.kv['component'] -eq 'vapoursynth'
    if (-not (Test-Path $MpvStateFile) -and -not (Test-Path $vs) -and -not $ours) { return }   # the mpv route was never set up
    if (Get-MpvIntegrationScript) {
        foreach ($r in (Invoke-MpvIntegration 'Uninstall')) { Info ("{0}: {1} ({2})" -f $r.Player, $r.Result, $r.Config) }
    } else { Warn "mpv-integration.ps1 not found: mpv.conf / smplayer.ini changes (recorded in $MpvStateFile) are not undone" }
    foreach ($d in @($vs, $(if ($ours) { $VsRuntimeDir }))) {
        if (-not $d -or -not (Test-Path $d)) { continue }
        $h = @(Get-Holders $d)
        if ($h.Count) { Warn "$d is in use (close $((@($PmPlayers | Where-Object { $_.os -eq 'win' -and @($_.detect.proc | Where-Object { $h.ProcessName -contains $_ }).Count }).name) -join ', ')): not removed"; continue }
        if ($DryRun) { Dry "would remove $d" } else { Remove-Item $d -Recurse -Force; Info "removed $d" }
    }
    if ($state.PSObject.Properties['mpvRoute']) { $state.PSObject.Properties.Remove('mpvRoute') }
}


# ------------------------------------------------------------------------------------------------ VLC (optional component)
# The VLC 3 module (vlcplugin\, staged as vlc\ with libpushmpc_plugin.dll and pushmpc-vlc.ps1) is installed by its own
# installer when VLC is found; when this build has no VLC component, VLC is handed to capture mode.
function Find-VlcExe { "$(Find-PlayerFile 'vlc')" }
# the payload's module first (an update brings the new one), else the installed copy (a repair without a payload)
function Get-VlcInstaller { foreach ($d in @((Join-Path $StageDir 'vlc'), (Join-Path $InstallDir 'vlc'))) { $s = Join-Path $d 'pushmpc-vlc.ps1'; if ((Test-Path -LiteralPath $s) -and (Test-Path -LiteralPath (Join-Path $d 'libpushmpc_plugin.dll'))) { return $d } }; return '' }
function Install-VlcRoute($state) {
    if ($NoVlc) { Info 'VLC skipped (-NoVlc)'; return $true }
    $exe = Find-VlcExe
    if (-not $exe) { return $true }
    $d = Get-VlcInstaller
    if (-not $d) { Info "VLC found ($exe): this build has no VLC module (capture mode covers it)"; return $false }
    $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if ($DryRun) { Dry "would run pushmpc-vlc.ps1 -Action Install -Plugin $d\libpushmpc_plugin.dll"; return $true }
    $pd = Join-Path $InstallDir 'vlc'
    # Windows PowerShell 5.1 turns a child's stderr into a terminating error under Stop: the child's messages are only reported
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $out = @(& $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $d 'pushmpc-vlc.ps1') -Action Install -Plugin (Join-Path $d 'libpushmpc_plugin.dll') -PluginDir $pd 2>&1 | ForEach-Object { "$_" })
    $ErrorActionPreference = $eap
    $rc = $LASTEXITCODE
    foreach ($l in $out) { Info "VLC: $l" }
    # its installer stays beside the plugin (uninstall)
    if ($rc -eq 0) { Copy-Item -LiteralPath (Join-Path $d 'pushmpc-vlc.ps1') $pd -Force -ErrorAction SilentlyContinue; Set-StateValue $state 'vlcRoute' $pd; return $true }
    Warn "VLC: its installer returned $rc (capture mode covers VLC)"; return $false
}
function Uninstall-VlcRoute($state) {
    $d = Get-StateValue $state 'vlcRoute'
    if (-not $d -or $NoVlc) { return }
    $s = Join-Path $d 'pushmpc-vlc.ps1'
    if (-not (Test-Path -LiteralPath $s)) { $s = Join-Path $StageDir 'vlc\pushmpc-vlc.ps1' }
    if (-not (Test-Path -LiteralPath $s)) { Warn 'pushmpc-vlc.ps1 not found: VLC''s settings are not put back'; return }
    if ($DryRun) { Dry 'would run pushmpc-vlc.ps1 -Action Uninstall'; return }
    $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    foreach ($l in @(& $ps -NoProfile -ExecutionPolicy Bypass -File $s -Action Uninstall -PluginDir $d 2>&1 | ForEach-Object { "$_" })) { Info "VLC: $l" }
    $ErrorActionPreference = $eap
    if ((Test-Path -LiteralPath $d) -and -not @(Get-ChildItem -LiteralPath $d -Recurse -File | Where-Object Name -ne 'pushmpc-vlc.ps1').Count) { Remove-Item -LiteralPath $d -Recurse -Force }
    $state.PSObject.Properties.Remove('vlcRoute')
}

# ------------------------------------------------------------------------------------------------ Plex (proxy, or the libmpv swap)
# Plex HTPC / Plex for Windows, two routes, never both:
#  1. the proxy (plexnative component, mpvnative\install\pushmpc-plex-native.ps1): a proxy avfilter-8.dll adds PushMPC's
#     filter to Plex's OWN libmpv; lighter, Plex keeps its player. Its install ends with a self-test through Plex's libmpv.
#  2. the libmpv swap (pushmpc-plex.ps1): only when the proxy is not in this build or its self-test fails; the proxy is
#     uninstalled first.
# Uninstall reverses whichever ran (state plexNative / plexSwap). PUSHMPC_TEST_PLEX_PROXY=fail (tests) treats the proxy's
# result as a failed self-test, so the fallback runs.
function Invoke-PlexNative([string]$dir, [string]$verb, [string[]]$more = @()) {
    $script = Join-Path $dir 'pushmpc-plex-native.ps1'
    # Windows PowerShell 5.1, which every Windows has (a pwsh found on PATH can be the Store's alias stub)
    $exe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $q = { param($x) "'" + ($x -replace "'", "''") + "'" }
    $rf = Join-Path ([IO.Path]::GetTempPath()) "pushmpc-plexnative-$PID.txt"
    if (Test-Path -LiteralPath $rf) { Remove-Item -LiteralPath $rf -Force }
    # an elevated process has no pipes to this one: a wrapper runs the installer as a child (its JSON lines on stdout and
    # its log on stderr are written by [Console], so only a process pipe catches them), into one file, and passes its exit code
    # refresh (new proxy files from an update): uninstall, then install with the new files, in one elevation
    $run = { param($v, $m, $how) "& $(& $q $exe) -NoProfile -ExecutionPolicy Bypass -File $(& $q $script) $v -From $(& $q $dir) -Json $($m -join ' ') 2>&1 | ForEach-Object { [string]`$_ } | $how -Encoding UTF8 -LiteralPath $(& $q $rf)" }
    if ($verb -eq 'refresh') { $wrapped = (& $run 'uninstall' @() 'Set-Content') + '; ' + (& $run 'install' $more 'Add-Content') + "; `$rc = `$LASTEXITCODE" }
    else { $wrapped = (& $run $verb $more 'Set-Content') + "; `$rc = `$LASTEXITCODE" }
    if ($verb -eq 'uninstall') {
        # the installer removes its per-app backup folders; their parents in ProgramData (made elevated) go here when empty
        $pd = $PmMachineRoot
        $wrapped += "; foreach (`$x in $(& $q (Join-Path $pd 'plex-native')), $(& $q $pd)) { if ((Test-Path -LiteralPath `$x) -and -not (Get-ChildItem -LiteralPath `$x -Force)) { Remove-Item -LiteralPath `$x -Force } }"
    }
    $wrapped += "; exit `$rc"
    $argv = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-EncodedCommand', [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($wrapped)))
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    try {
        if ($admin) { $p = Start-Process -FilePath $exe -ArgumentList $argv -WindowStyle Hidden -Wait -PassThru }
        else { $p = Start-Process -FilePath $exe -ArgumentList $argv -Verb RunAs -WindowStyle Hidden -Wait -PassThru }
        $rc = $p.ExitCode
    } catch { Warn 'Plex: administrator permission was not given, so Plex is not changed (capture mode gives it frame generation)'; return @{ rc = -1; rows = @() } }
    $rows = @()
    if (Test-Path -LiteralPath $rf) {
        foreach ($l in @(Get-Content -LiteralPath $rf)) {
            $t = "$l".Trim(); if (-not $t) { continue }
            if ($t.StartsWith('{')) { try { $rows += ($t | ConvertFrom-Json); continue } catch { } }
            Info "Plex: $t"
        }
        Remove-Item -LiteralPath $rf -Force -ErrorAction SilentlyContinue
    }
    foreach ($r in $rows) { Info ("Plex ({0}, {1}): {2}{3}" -f $r.target, $r.action, $r.state, $(if ($r.detail) { " ($($r.detail))" } else { '' })) }
    if ($verb -eq 'refresh') { $rows = @($rows | Where-Object { $_.action -ne 'uninstall' }) }
    return @{ rc = $rc; rows = $rows }
}
function Get-PlexScript { foreach ($p in @((Join-Path $InstallDir 'filter\pushmpc-plex.ps1'), (Join-Path $StageDir 'filter\pushmpc-plex.ps1'), (Join-Path $here 'pushmpc-plex.ps1'))) { if ($p -and (Test-Path -LiteralPath $p)) { return $p } }; return '' }
function Invoke-PlexSwap([string]$verb) {
    $s = Get-PlexScript
    if (-not $s) { if ($verb -eq 'restore') { Warn "pushmpc-plex.ps1 not found: Plex's own libmpv is not put back (its backup is in $InstallDir\plex\backup)" }; return }
    $a = @{ InstallDir = $InstallDir; Machine = $Machine; DryRun = $DryRun }
    if ($PlexRoot) { $a.PlexRoot = $PlexRoot }
    if ($NoTask) { $a.NoTask = $true }
    & $s $verb @a
}
# After a Plex or player update: "pushmpc-install.ps1 recheck", started (hidden, as the user, never elevated) by the
# filter or pushmpc.lua when a PushMPC player starts. Nothing happens while the proxy / swaps are still in place (checked
# without elevation); else they are set up again, and only then Windows asks for administrator permission (a normal UAC
# prompt). When that is declined, recheck-declined.txt keeps it from asking again for a week (Setup's Repair clears it).
# Earlier builds used logon tasks with the highest rights for this; Remove-LegacyTasks takes them out.
$RecheckDeclined = Join-Path $InstallDir 'recheck-declined.txt'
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
# every Plex app with its libmpv still has PushMPC's proxy (the hash its installer recorded), read without elevation
function Test-PlexNativeInPlace {
    $any = $false
    foreach ($a in @(@{ Key = 'htpc'; Dir = "$env:ProgramFiles\Plex\Plex HTPC" }, @{ Key = 'desktop'; Dir = "$env:ProgramFiles\Plex\Plex" })) {
        if (-not (Test-Path -LiteralPath (Join-Path $a.Dir 'libmpv-2.dll'))) { continue }
        $rec = Join-Path $PmMachineRoot "plex-native\$($a.Key)\proxy.sha256"
        if (-not (Test-Path -LiteralPath $rec)) { continue }   # an app the proxy did not take (unsupported)
        $any = $true
        if (-not (Test-Path -LiteralPath (Join-Path $a.Dir 'avfilter-8-plex.dll'))) { return $false }
        if ((Get-Sha256 (Join-Path $a.Dir 'avfilter-8.dll')) -ne (Get-Content -LiteralPath $rec -Raw).Trim().ToUpperInvariant()) { return $false }
    }
    return $any
}
function Get-PlexNativeBuild([string]$dir) { $m = Join-Path $dir 'manifest.txt'; if (Test-Path -LiteralPath $m) { return Get-Sha256 $m }; return '' }
function Invoke-PlexCheck($state) {
    if (-not (Get-StateValue $state 'plexNative')) { return }
    $dst = Join-Path $InstallDir 'plexnative'
    if (-not (Test-Path -LiteralPath (Join-Path $dst 'pushmpc-plex-native.ps1'))) { return }
    # an update brought new proxy files (another plexnative build than the one set up into Plex): refresh
    $refresh = (Get-PlexNativeBuild $dst) -ne (Get-StateValue $state 'plexNativeBuild')
    if (-not $refresh -and (Test-PlexNativeInPlace)) { return }
    if ((Get-PlayerProcesses 'plex', 'plex-htpc').Count) { Info 'Plex is running: the proxy is set up again the next time a PushMPC player starts'; return }
    if (Test-RecheckDeclined) { Info 'Plex: the proxy needs setting up again, but administrator permission was declined recently: run Setup''s Repair'; return }
    # refresh (uninstall, then install) rather than reapply: after a Plex update its installer's record of what it added
    # would otherwise miss the builds still in the folder, and uninstall would leave them
    $r = Invoke-PlexNative $dst 'refresh' @('-AllowBoth')
    if ($r.rc -eq -1) { Set-RecheckDeclined; return }
    $active = @($r.rows | Where-Object { $_.state -eq 'installed' })
    $other = @($r.rows | Where-Object { $_.state -notin 'installed', 'unsupported' })
    if ($active.Count -and -not $other.Count -and $r.rc -in 0, 3) { Set-StateValue $state 'plexNativeBuild' (Get-PlexNativeBuild $dst); Info 'Plex: the proxy is in place (again)'; return }
    if (-not $active.Count -and -not $other.Count) { Info 'Plex: no Plex app the proxy can serve any more'; return }
    # never both: the proxy out, then the swap (re-checked at player start like the proxy)
    Info 'Plex: the proxy does not pass with this Plex version: Plex''s files go back and the libmpv swap is tried'
    $u = Invoke-PlexNative $dst 'uninstall'
    if ($u.rc -ne 0 -and $u.rc -ne 3) { Warn "Plex: the proxy uninstall returned $($u.rc); left as it is"; return }
    Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue
    $state.PSObject.Properties.Remove('plexNative'); if ($state.PSObject.Properties['plexNativeBuild']) { $state.PSObject.Properties.Remove('plexNativeBuild') }
    if (-not (Read-Manifest (Join-Path $InstallDir 'vsplugin'))) { return }
    Invoke-PlexSwap 'apply'
    if (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json')) {
        Set-StateValue $state 'plexSwap' (Get-Date).ToString('s')
        # the swapped libmpv plays through the mpv route's block (mpv-integration's Kind plexvs)
        $rt = Get-VapourSynthRuntime
        if ($rt) { foreach ($x in @(Invoke-MpvIntegration 'Install' -onPath:($rt -ne 'user') -noSm)) { if ($x.Player -like 'Plex*') { Info ("{0}: {1}" -f $x.Player, $x.Result) } } }
    }
}
function Install-PlexRoute($state) {
    if ($PlexSwap -eq 'No') { Info 'Plex: declined (-PlexSwap No): capture mode gives Plex frame generation'; return }
    if ($NoMpv) { Info 'Plex skipped (-NoMpv)'; return }
    $swapOn = (Get-StateValue $state 'plexSwap') -or (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json'))
    $src = Join-Path $StageDir 'plexnative'
    $dst = Join-Path $InstallDir 'plexnative'
    if (-not $swapOn -and -not $PlexRoot -and (Test-Path -LiteralPath (Join-Path $src 'pushmpc-plex-native.ps1'))) {
        if ($DryRun) { Dry "would copy the Plex proxy to $dst and run pushmpc-plex-native.ps1 install"; return }
        if ((Resolve-Path $src).Path -ne (Join-Path (Resolve-Path $InstallDir).Path 'plexnative')) {
            if (Test-Path -LiteralPath $dst) { Remove-Item -LiteralPath $dst -Recurse -Force }
            Copy-Item -LiteralPath $src $dst -Recurse -Force
        }
        # -AllowBoth: the swap is not in place (checked above); the guard would otherwise trip over a block that
        # mpv-integration wrote for Plex earlier (with the proxy in place mpv-integration leaves Plex alone)
        # a repair keeps it (reapply), an update with other proxy files puts the new ones in (refresh)
        $verb = if (-not (Get-StateValue $state 'plexNative')) { 'install' } elseif ((Get-PlexNativeBuild $dst) -ne (Get-StateValue $state 'plexNativeBuild') -or -not (Test-PlexNativeInPlace)) { 'refresh' } else { 'reapply' }
        $r = Invoke-PlexNative $dst $verb @('-AllowBoth')
        if ($r.rc -eq -1) { Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue; return }
        if (@($r.rows | Where-Object { $_.state -eq 'unsupported' -and $_.target -notin 'htpc', 'desktop' }).Count) {
            Info 'Plex HTPC / Plex for Windows: not found'; Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue; return
        }
        $active = @($r.rows | Where-Object { $_.state -eq 'installed' })
        if ($env:PUSHMPC_TEST_PLEX_PROXY -eq 'fail') { Info 'Plex: the proxy result is treated as a failed self-test (PUSHMPC_TEST_PLEX_PROXY)'; $active = @() }
        # an app the proxy cannot serve (no separate FFmpeg DLLs) stays as it is; any other result means the fallback
        $other = @($r.rows | Where-Object { $_.state -notin 'installed', 'unsupported' })
        if ($active.Count -and -not $other.Count -and $r.rc -in 0, 3) {
            Set-StateValue $state 'plexNative' (Get-Date).ToString('s')
            Set-StateValue $state 'plexNativeBuild' (Get-PlexNativeBuild $dst)
            Info "Plex: smoother motion through PushMPC's filter inside Plex's own player (after a Plex update it is set up again when a PushMPC player starts)"
            return
        }
        # never both: the proxy comes out before the swap is tried
        Info "Plex: the proxy did not pass its self-test; Plex's files go back and the libmpv swap is tried instead"
        # only the apps the proxy may have touched (not the ones it refused or could not serve: their files are as before)
        $skip = @($r.rows | Where-Object { $_.state -in 'unsupported', 'refused' } | ForEach-Object { $_.target })
        if (-not $skip.Count) { $u = Invoke-PlexNative $dst 'uninstall' }
        else { $u = @{ rc = 0 }; foreach ($k in @('htpc', 'desktop' | Where-Object { $_ -notin $skip })) { $x = Invoke-PlexNative $dst 'uninstall' @('-App', $k); if ($x.rc -ne 0 -and $x.rc -ne 3) { $u = $x } } }
        if ($u.rc -ne 0 -and $u.rc -ne 3) { Warn "Plex: the proxy uninstall returned $($u.rc); the libmpv swap is not tried"; Set-StateValue $state 'plexNative' (Get-Date).ToString('s'); return }
        Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue
        if ($state.PSObject.Properties['plexNative']) { $state.PSObject.Properties.Remove('plexNative'); if ($state.PSObject.Properties['plexNativeBuild']) { $state.PSObject.Properties.Remove('plexNativeBuild') } }
    }
    if (-not (Read-Manifest (Join-Path $StageDir 'vsplugin'))) { Info 'Plex: this build has no mpv route (vsplugin): Plex is not changed'; return }
    Invoke-PlexSwap 'apply'
    if (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json')) { Set-StateValue $state 'plexSwap' (Get-Date).ToString('s') }
}
function Uninstall-PlexRoute($state) {
    $dst = Join-Path $InstallDir 'plexnative'
    if ((Get-StateValue $state 'plexNative') -or (Test-Path -LiteralPath (Join-Path $dst 'pushmpc-plex-native.ps1'))) {
        if ($DryRun) { Dry 'would run pushmpc-plex-native.ps1 uninstall (Plex''s own avfilter-8.dll back)' }
        else {
            $r = Invoke-PlexNative $dst 'uninstall'
            if ($r.rc -eq 0 -or $r.rc -eq 3) { Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue; if ($state.PSObject.Properties['plexNative']) { $state.PSObject.Properties.Remove('plexNative'); if ($state.PSObject.Properties['plexNativeBuild']) { $state.PSObject.Properties.Remove('plexNativeBuild') } } }
            else { Warn "Plex: the proxy uninstall returned $($r.rc); its files stay in $dst (run Setup's uninstall again)" }
        }
    }
    if ((Get-StateValue $state 'plexSwap') -or (Test-Path -LiteralPath (Join-Path $InstallDir 'plex'))) {
        Invoke-PlexSwap 'restore'
        if ($state.PSObject.Properties['plexSwap']) { $state.PSObject.Properties.Remove('plexSwap') }
    }
}

# ------------------------------------------------------------------------------------------------ Kodi (add-on)
# The PushMPC Kodi add-on plays inside Kodi 21 / 22 itself; its installer (kodiaddon\install\install.ps1) writes the
# marker %APPDATA%\PushMPC\kodi-addon.installed that mpv-integration reads (that Kodi then gets no mpv external player).
function Invoke-KodiInstaller([string]$dir, [string]$verb) {
    $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $keep = $env:PUSHMPC_KODI_DIR; $env:PUSHMPC_KODI_DIR = $dir
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { $out = @(& $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $dir 'install.ps1') $verb 2>&1 | ForEach-Object { "$_" }); $rc = $LASTEXITCODE }
    finally { $ErrorActionPreference = $eap; $env:PUSHMPC_KODI_DIR = $keep }
    foreach ($l in $out) { if ($l.Trim()) { Info "Kodi: $l" } }
    return $rc
}
function Install-KodiRoute($state) {
    if ($NoKodi) { Info 'Kodi add-on skipped (-NoKodi)'; return }
    $src = Join-Path $StageDir 'kodi'
    if (-not (Test-Path -LiteralPath (Join-Path $src 'install.ps1'))) { return }
    $dst = Join-Path $InstallDir 'kodi'
    if ($DryRun) { Dry "would copy the Kodi add-on to $dst and run its install.ps1 install"; return }
    if ((Resolve-Path $src).Path -ne (Join-Path (Resolve-Path $InstallDir).Path 'kodi')) {
        if (Test-Path -LiteralPath $dst) { Remove-Item -LiteralPath $dst -Recurse -Force }
        Copy-Item -LiteralPath $src $dst -Recurse -Force
    }
    $rc = Invoke-KodiInstaller $dst 'install'
    if ($rc -eq 0) { Set-StateValue $state 'kodiAddon' (Get-Date).ToString('s') }
    elseif ($rc -eq 2) { Info 'Kodi add-on: no Kodi 21 / 22 found'; Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue }
    else { Warn "Kodi add-on: its installer returned $rc (Kodi keeps mpv as its external player)" }
}
function Uninstall-KodiRoute($state) {
    $dst = Join-Path $InstallDir 'kodi'
    if (-not (Get-StateValue $state 'kodiAddon') -and -not (Test-Path -LiteralPath $dst)) { return }
    if ($NoKodi) { Info 'Kodi left as it is (-NoKodi)'; return }
    if ($DryRun) { Dry 'would run the Kodi add-on installer''s uninstall'; return }
    if (Test-Path -LiteralPath (Join-Path $dst 'install.ps1')) { [void](Invoke-KodiInstaller $dst 'uninstall') }
    Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue
    if ($state.PSObject.Properties['kodiAddon']) { $state.PSObject.Properties.Remove('kodiAddon') }
}

# ------------------------------------------------------------------------------------------------ PushMPC's own mpv (optional)
# The mpv build from the release (mpvbuild.json in the filter component: URL and SHA-256), installed by
# mpvnative\install\pushmpc-native.ps1 into <InstallDir>\mpv-native, with a Start menu entry "PushMPC mpv". The user's own
# mpv keeps the VapourSynth route.
$MpvLink = Join-Path ([Environment]::GetFolderPath('Programs')) 'PushMPC\PushMPC mpv.lnk'
# an mpv-family player on this PC (MpvBuild Auto): mpv, or a player with its own libmpv
function Test-MpvFamily {
    if (@(Get-Command mpv.exe, mpvnet.exe -ErrorAction SilentlyContinue).Count) { return $true }
    $roots = @("$env:ProgramFiles", ${env:ProgramFiles(x86)}, (Join-Path $env:LOCALAPPDATA 'Programs'), (Join-Path $env:USERPROFILE 'scoop\apps')) | Where-Object { $_ }
    $rel = @('mpv\mpv.exe', 'mpv\current\mpv.exe', 'mpv.net\mpvnet.exe', 'mpv.net\current\mpvnet.exe', 'mpc-qt\mpc-qt.exe', 'mpc-qt\current\mpc-qt.exe',
             'Jellyfin Desktop\Jellyfin Desktop.exe', 'Jellyfin Media Player\JellyfinMediaPlayer.exe', 'Stremio\stremio-shell-ng.exe', 'LNV\Stremio-5\stremio-shell-ng.exe')
    foreach ($r in $roots) { foreach ($x in $rel) { if (Test-Path -LiteralPath (Join-Path $r $x)) { return $true } } }
    return $false
}
# The OS's own architecture (ARM64 / AMD64 / x86), also from an emulated process: an x64 process under Prism sees
# PROCESSOR_ARCHITECTURE=AMD64 and no PROCESSOR_ARCHITEW6432, so IsWow64Process2 first, then the variables, then WMI
function Get-NativeArch {
    try {
        if (-not ('PushMpcArch.Native' -as [type])) {
            Add-Type -Namespace PushMpcArch -Name Native -MemberDefinition '[DllImport("kernel32.dll", SetLastError = true)] public static extern bool IsWow64Process2(IntPtr process, out ushort processMachine, out ushort nativeMachine);' -ErrorAction Stop
        }
        [uint16]$pm = 0; [uint16]$nm = 0
        if ([PushMpcArch.Native]::IsWow64Process2([Diagnostics.Process]::GetCurrentProcess().Handle, [ref]$pm, [ref]$nm)) {
            switch ($nm) { 0xAA64 { return 'ARM64' } 0x8664 { return 'AMD64' } 0x014C { return 'x86' } }
        }
    } catch {}
    $a = if ($env:PROCESSOR_ARCHITEW6432) { $env:PROCESSOR_ARCHITEW6432 } else { $env:PROCESSOR_ARCHITECTURE }
    if ($a -eq 'ARM64') { return 'ARM64' }
    try { if (@(Get-CimInstance Win32_Processor -ErrorAction Stop)[0].Architecture -eq 12) { return 'ARM64' } } catch {}
    return $a
}
# NVIDIA's Video Effects runtime for the ARM64 mpv's NVIDIA engine (RTX Spark): the pinned win_arm64 wheel's files
# (nvidia-vfx-fetch.ps1, next to this installer) in the folder that engine reads; only with an NVIDIA GPU
$MpvVfxDir = Join-Path $PmDataRoot 'runtime\nvidia-vfx'
function Install-MpvVfxArm64($state) {
    $nv = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | Where-Object { $_.Name -match 'NVIDIA' -or $_.AdapterCompatibility -match 'NVIDIA' })
    if (-not $nv.Count) { Info "PushMPC's mpv: no NVIDIA GPU, so no NVIDIA runtime (the portable GPU engine runs on this GPU's Vulkan driver)"; return }
    $fetch = Join-Path $PSScriptRoot 'nvidia-vfx-fetch.ps1'
    if (-not (Test-Path -LiteralPath $fetch)) { Warn "PushMPC's mpv: nvidia-vfx-fetch.ps1 is not next to the installer: no NVIDIA runtime"; return }
    if ($DryRun) { Dry "would fetch NVIDIA's win_arm64 Video Effects runtime into $MpvVfxDir"; return }
    Step "NVIDIA Video Effects runtime for Windows on Arm (NVIDIA's PyPI wheel, pinned SHA-256)"
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $out = @(& $fetch -Dest $MpvVfxDir -Platform win_arm64 -Layout wheel -Cache (Join-Path $InstallDir 'download') -AcceptNvidiaLicense 2>&1 | ForEach-Object { "$_" }); $rc = $LASTEXITCODE
    $ErrorActionPreference = $eap
    foreach ($l in $out) { if ($l.Trim()) { Info "nvidia-vfx: $l" } }
    if ($rc -ne 0) { Warn "PushMPC's mpv: the NVIDIA runtime was not installed (exit $rc): the portable GPU engine runs instead"; return }
    Set-StateValue $state 'mpvBuildVfx' $MpvVfxDir
}
function Install-MpvBuild($state) {
    if ($MpvBuild -eq 'No') { return }
    if ($MpvBuild -eq 'Auto' -and -not (Get-StateValue $state 'mpvBuild') -and -not (Test-MpvFamily)) { Info "PushMPC's mpv: not needed (no mpv-family player found; -MpvBuild Yes installs it anyway)"; return }
    $arm = (Get-NativeArch) -eq 'ARM64'
    $fd = @((Join-Path $StageDir 'filter'), (Join-Path $InstallDir 'filter')) | Where-Object { (Test-Path -LiteralPath (Join-Path $_ 'mpvbuild.json')) -or (Test-Path -LiteralPath (Join-Path $_ 'mpvbuild-arm64.json')) } | Select-Object -First 1
    if (-not $fd -or -not (Test-Path -LiteralPath (Join-Path $fd 'pushmpc-native.ps1'))) { Warn "PushMPC's mpv: this build has none"; return }
    # Windows on Arm: the native ARM64 build when the release has it (else the x64 build under Prism)
    $mbName = if ($arm -and (Test-Path -LiteralPath (Join-Path $fd 'mpvbuild-arm64.json'))) { 'mpvbuild-arm64.json' } else { 'mpvbuild.json' }
    if (-not (Test-Path -LiteralPath (Join-Path $fd $mbName))) { Warn "PushMPC's mpv: this build has none for this Windows"; return }
    if ($arm) { Info "Windows on Arm: $(if ($mbName -eq 'mpvbuild-arm64.json') { "PushMPC's native ARM64 mpv" } else { "the x64 mpv build (emulated): this release has no ARM64 build" })" }
    $mb = Read-Json (Join-Path $fd $mbName)
    # already installed from this very build (a repair, or an update without a new mpv): nothing to download
    if ((Get-StateValue $state 'mpvBuildSha') -ieq $mb.sha256 -and (Test-Path -LiteralPath (Join-Path $InstallDir 'mpv-native\mpv.exe'))) { Info "PushMPC's mpv is installed (this build)"; return }
    $zip = Join-Path $InstallDir "download\$($mb.asset)"
    if ($DryRun) { Dry "would download $($mb.url) (SHA-256 $($mb.sha256)) and install it into $InstallDir\mpv-native"; return }
    New-Item -ItemType Directory -Force (Split-Path $zip) | Out-Null
    # the release asset already on disk: next to the stage, or PUSHMPC_MPVBUILD_ZIP (tests); its SHA-256 is checked either way
    $local = if ($env:PUSHMPC_MPVBUILD_ZIP -and (Test-Path -LiteralPath $env:PUSHMPC_MPVBUILD_ZIP)) { $env:PUSHMPC_MPVBUILD_ZIP } else { Join-Path $StageDir $mb.asset }
    if (Test-Path -LiteralPath $local) { Copy-Item -LiteralPath $local $zip -Force }
    if (-not (Test-PinnedFile $zip $mb.sha256)) { Info "Downloading PushMPC's mpv ($([math]::Round($mb.size / 1MB)) MB)" }
    $err = Save-PinnedUrl $mb.url $mb.sha256 $zip
    if ($err) { Warn "PushMPC's mpv: $err; not installed"; return }
    $x = Join-Path $InstallDir 'staging\mpvbuild'
    if (Test-Path -LiteralPath $x) { Remove-Item -LiteralPath $x -Recurse -Force }
    Expand-Archive -LiteralPath $zip -DestinationPath $x -Force
    $from = (Get-ChildItem -LiteralPath $x -Recurse -Filter 'mpv.exe' | Select-Object -First 1).DirectoryName
    if (-not $from) { Warn "PushMPC's mpv: the archive has no mpv.exe"; return }
    $ni = Join-Path $InstallDir 'mpv-native-installer.ps1'
    Copy-Item -LiteralPath (Join-Path $fd 'pushmpc-native.ps1') $ni -Force
    $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $out = @(& $ps -NoProfile -ExecutionPolicy Bypass -File $ni install -From $from -Dest (Join-Path $InstallDir 'mpv-native') -Json 2>&1 | ForEach-Object { "$_" }); $rc = $LASTEXITCODE
    $ErrorActionPreference = $eap
    Remove-Item -LiteralPath $x, $zip -Recurse -Force -ErrorAction SilentlyContinue
    foreach ($l in $out) { if ($l.Trim()) { Info "mpv: $l" } }
    if ($rc -ne 0) { Warn "PushMPC's mpv: its installer returned $rc"; return }
    $exe = Join-Path $InstallDir 'mpv-native\mpv.exe'
    if (Test-Path -LiteralPath $exe) {
        New-Item -ItemType Directory -Force (Split-Path $MpvLink) | Out-Null
        $sh = (New-Object -ComObject WScript.Shell).CreateShortcut($MpvLink); $sh.TargetPath = $exe; $sh.WorkingDirectory = Split-Path $exe
        $sh.Description = "PushMPC's own mpv player"; $sh.Save()
    }
    Set-StateValue $state 'mpvBuild' (Get-Date).ToString('s')
    Set-StateValue $state 'mpvBuildSha' "$($mb.sha256)"
    Info "PushMPC's mpv is installed (Start menu: PushMPC mpv)"
    if ($mbName -eq 'mpvbuild-arm64.json') { Install-MpvVfxArm64 $state }
}
# Players with their own libmpv (mpv.net, MPC-QT, Jellyfin Desktop, Stremio): PushMPC's libmpv in their folder after a
# self-test there (pushmpc-libmpv.ps1; it keeps its own state; after a player update "recheck" swaps again)
function Get-LibmpvScript { foreach ($p in @((Join-Path $InstallDir 'filter\pushmpc-libmpv.ps1'), (Join-Path $StageDir 'filter\pushmpc-libmpv.ps1'), (Join-Path $here 'pushmpc-libmpv.ps1'))) { if ($p -and (Test-Path -LiteralPath $p)) { return $p } }; return '' }
function Invoke-LibmpvSwap([string]$verb) {
    $s = Get-LibmpvScript
    if (-not $s) { if ($verb -eq 'restore' -and (Test-Path -LiteralPath (Join-Path $InstallDir 'libmpv-swap'))) { Warn "pushmpc-libmpv.ps1 not found: the players' own libmpv is not put back (backups in $InstallDir\libmpv-swap\backup)" }; return }
    $a = @{ InstallDir = $InstallDir; Machine = $Machine; DryRun = $DryRun }
    if ($NoTask) { $a.NoTask = $true }
    $out = & $s $verb @a
    foreach ($l in @($out)) { if ($l) { [Console]::Out.WriteLine($l) } }
}
function Install-LibmpvSwap($state) {
    if ($LibmpvSwap -eq 'No') { if (Test-Path -LiteralPath (Join-Path $InstallDir 'libmpv-swap')) { Invoke-LibmpvSwap 'restore' }; Info 'Players with their own libmpv: left as they are (-LibmpvSwap No)'; return }
    if (-not (Test-Path -LiteralPath (Join-Path $InstallDir 'mpv-native\libmpv-2.dll'))) { return }
    Step "Players with their own libmpv (mpv.net, MPC-QT, Jellyfin Desktop, Stremio)"
    Invoke-LibmpvSwap 'apply'
}
function Uninstall-MpvBuild($state) {
    if (-not (Get-StateValue $state 'mpvBuild') -and -not (Test-Path -LiteralPath (Join-Path $InstallDir 'mpv-native'))) { return }
    if ($DryRun) { Dry "would remove PushMPC's mpv"; return }
    $ni = Join-Path $InstallDir 'mpv-native-installer.ps1'
    if (Test-Path -LiteralPath $ni) {
        $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
        $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        $out = @(& $ps -NoProfile -ExecutionPolicy Bypass -File $ni uninstall -Dest (Join-Path $InstallDir 'mpv-native') 2>&1 | ForEach-Object { "$_" })
        $ErrorActionPreference = $eap
        foreach ($l in $out) { if ($l.Trim()) { Info "mpv: $l" } }
        Remove-Item -LiteralPath $ni -Force -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath (Join-Path $InstallDir 'mpv-native') -Recurse -Force -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $MpvLink) { Remove-Item -LiteralPath $MpvLink -Force }
    $smd = Split-Path $MpvLink; if ((Test-Path -LiteralPath $smd) -and -not @(Get-ChildItem -LiteralPath $smd -Force).Count) { Remove-Item -LiteralPath $smd -Force }
    if ($state.PSObject.Properties['mpvBuild']) { $state.PSObject.Properties.Remove('mpvBuild') }
    # the ARM64 build's NVIDIA runtime, when this installer put it there
    if ($vd = Get-StateValue $state 'mpvBuildVfx') {
        Remove-Item -LiteralPath $vd -Recurse -Force -ErrorAction SilentlyContinue
        $rd = Split-Path $vd; if ((Test-Path -LiteralPath $rd) -and -not @(Get-ChildItem -LiteralPath $rd -Force).Count) { Remove-Item -LiteralPath $rd -Force }
        $state.PSObject.Properties.Remove('mpvBuildVfx')
    }
}

# ------------------------------------------------------------------------------------------------ capture mode (fallback)
# Players with no PushMPC frame generation route: capture mode (pushmpc-capture.ps1, PushFPS's window capture) is
# switched on for them, and only for them. -Capture Auto (default) | On | Off.
# Whether a DirectShow player's own settings list PushMPC Filter (its CLSID or name). Their formats are not documented
# (the CI job dshow-players records them), so this looks in the places they keep settings: their HKCU keys and the
# ini / xml / cfg files next to the exe and in %APPDATA%. Read only.
function Test-DshowPlayerEntry([string]$player, [string]$exe) {
    $pattern = '798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC|PushMPC Filter'
    $keys = switch -Regex ($player) {
        '^KMPlayer' { @('HKCU:\Software\KMPlayer', 'HKCU:\Software\KMPlayer 64X', 'HKCU:\Software\PandoraTV') }
        '^GOM' { @('HKCU:\Software\GRETECH', 'HKCU:\Software\GOM') }
        '^Zoom' { @('HKCU:\Software\VirtuaMedia', 'HKCU:\Software\Inmatrix') }
    }
    foreach ($key in @($keys)) {
        if (-not (Test-Path -LiteralPath $key)) { continue }
        foreach ($item in @(Get-Item -LiteralPath $key) + @(Get-ChildItem -LiteralPath $key -Recurse -ErrorAction SilentlyContinue)) {
            foreach ($n in $item.GetValueNames()) {
                $v = $item.GetValue($n)
                $text = if ($v -is [byte[]]) { [Text.Encoding]::Unicode.GetString($v) + [Text.Encoding]::ASCII.GetString($v) } else { [string]($v -join ' ') }
                if ("$n $text" -match $pattern) { return $true }
            }
        }
    }
    $dirs = @((Split-Path -Parent $exe)) + @(Get-ChildItem -LiteralPath $env:APPDATA -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match ($player -split ' ')[0] } | ForEach-Object FullName)
    foreach ($d in $dirs) {
        foreach ($f in @(Get-ChildItem -LiteralPath $d -Recurse -Include *.ini, *.xml, *.cfg, *.zpl -File -ErrorAction SilentlyContinue | Select-Object -First 200)) {
            if ($f.Length -lt 4MB -and (Select-String -LiteralPath $f.FullName -Pattern $pattern -Quiet -ErrorAction SilentlyContinue)) { return $true }
        }
    }
    return $false
}
function Find-CaptureOnlyPlayers([object[]]$mpvRows) {
    $out = @()
    foreach ($row in @($PmPlayers | Where-Object { $_.os -eq 'win' -and $_.route -eq 'capture' -and $_.detect })) {   # the table's capture-only players
        $k = $row.name; $exe = @(Find-PlayerFiles $row)[0]
        if (-not $exe) { continue }
        if ($k -notmatch '^(KMPlayer|GOM|Zoom)') { $out += $k; continue }
        # DirectShow players where the user added PushMPC Filter by hand (docs/players-directshow.md): the filter runs
        # there, so no capture mode. Checked on every run: Zoom Player's Smart Play Auto-Configure removes user filters,
        # and capture mode then comes back for it.
        if (Test-DshowPlayerEntry $k $exe) { Info "${k}: PushMPC Filter is in its filter settings (the full route; no capture mode for it)" }
        else { $out += $k; Info "${k}: to get the full route instead of capture mode, add PushMPC Filter in its filter settings (docs/players-directshow.md)" }
    }
    # mpv-integration's rows: a player it found but cannot give frame generation (Plex: upscaling only; Stremio before
    # 5.0.28: no config setting)
    foreach ($r in @($mpvRows)) {
        if ($r.Player -eq 'Stremio' -and $r.Exe -and (Test-Path -LiteralPath (Join-Path (Split-Path $r.Exe) 'pushmpc-libmpv.txt'))) { continue }   # PushMPC's libmpv (pushmpc-libmpv.ps1)
        if ($r.Player -match '^(Plex|Stremio)' -and ($r.Kind -in 'plex', 'none')) { $out += "$($r.Player) ($(if ($r.Kind -eq 'plex') { 'native upscaling only' } else { 'no native route' }))" }
        elseif ($r.Kind -in 'kodi', 'shim' -and -not $r.Managed) { $out += "$($r.Player) (needs mpv for the native route)" }
    }
    return @($out | Select-Object -Unique)
}
function Get-CaptureScript { foreach ($p in @((Join-Path $InstallDir 'filter\pushmpc-capture.ps1'), (Join-Path $StageDir 'filter\pushmpc-capture.ps1'), (Join-Path $here 'pushmpc-capture.ps1'))) { if ($p -and (Test-Path -LiteralPath $p)) { return $p } }; return '' }
function Invoke-Capture([string]$act, [string[]]$players) {
    $s = Get-CaptureScript
    if (-not $s) { Warn 'pushmpc-capture.ps1 not found: capture mode not changed'; return }
    $a = @{ InstallDir = $InstallDir; Machine = $Machine; DryRun = $DryRun }
    if ($players) { $a.Players = $players }
    if ($CaptureStartMenu) { $a.StartMenu = $CaptureStartMenu }
    $out = & $s $act @a
    foreach ($l in @($out)) { if ($l) { [Console]::Out.WriteLine($l) } }
}
function Install-CaptureRoute($state, [string[]]$players) {
    if ($Capture -eq 'Off' -or ($Capture -eq 'Auto' -and -not $players.Count)) {
        if (Get-StateValue $state 'capture') { Invoke-Capture 'disable'; $state.PSObject.Properties.Remove('capture') }
        Info $(if ($Capture -eq 'Off') { 'Capture mode: off (-Capture Off)' } else { 'Capture mode: off (every player found has a native PushMPC route)' })
        return
    }
    Info "Players without a native PushMPC route: $(if ($players.Count) { $players -join ', ' } else { 'none (-Capture On)' })"
    Invoke-Capture 'enable' $players
    if (-not $DryRun) { Set-StateValue $state 'capture' ($players -join ', ') }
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
        if (-not $DryRun -and -not $NoMpcHc -and (Get-PlayerProcesses 'mpc-hc' close).Count) { Fail 'MPC-HC is running. Close it, then run the installer again (MPC-HC also rewrites its settings when it closes).' }
        if (-not $DryRun -and -not $NoMpcBe -and (Get-PlayerProcesses 'mpc-be' close).Count) { Fail 'MPC-BE is running. Close it, then run the installer again (MPC-BE also rewrites its settings when it closes).' }
        if (-not $DryRun -and -not $NoPotPlayer -and (Get-PlayerProcesses 'potplayer' close).Count) { Fail 'PotPlayer is running. Close it, then run the installer again (PotPlayer also rewrites its settings when it closes).' }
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
        elseif (($src = Prepare-Runtime) -eq $rtDir) { Info "runtime $($Runtime.Version) (subset $($Runtime.Subset)) is already installed" }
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
        Step 'Registering the filter (per user)'
        Register-Filter (Join-Path $InstallDir 'filter\PushMpcFilter.ax')
        Step 'MPC-HC'
        Progress 95 'Adding PushMPC to MPC-HC'
        Set-MpcHcEntry $state
        if ($NoMpcHc) { Info 'MPC Video Renderer settings skipped (-NoMpcHc)' } else { Set-MpcVrHdr }
        Step 'MPC-BE'
        Set-MpcBeEntry $state
        Step 'PotPlayer'
        Set-PotPlayerEntry $state
        # before the Kodi, Plex and mpv routes: their settings name the anime shaders when they are there
        Step 'Anime upscalers (ArtCNN, CuNNy, AnimeSR)'
        try { Install-ContentModel $state } catch { Warn "content model: not installed ($($_.Exception.Message))" }
        try { Install-AnimeUpscalers $state } catch { Warn "anime upscalers: not installed ($($_.Exception.Message)); RTX VSR / FSR stay the upscalers" }
        Step 'Kodi (the PushMPC add-on)'
        try { Install-KodiRoute $state } catch { Warn "Kodi add-on: not installed ($($_.Exception.Message))" }
        Step 'Plex (smoother motion inside Plex)'
        try { Install-PlexRoute $state } catch { Warn "Plex: not changed ($($_.Exception.Message))" }
        Step 'mpv, SMPlayer, MPC-QT, Stremio, Plex, Jellyfin, Kodi'
        Install-MpvRoute $state
        Step 'VLC'
        $vlcOk = $false; try { $vlcOk = Install-VlcRoute $state } catch { Warn "VLC: not set up ($($_.Exception.Message)); capture mode covers VLC" }
        if ($MpvBuild -ne 'No') { Step "PushMPC's own mpv"; try { Install-MpvBuild $state } catch { Warn "PushMPC's mpv: not installed ($($_.Exception.Message))" } }
        try { Install-LibmpvSwap $state } catch { Warn "Players with their own libmpv: not changed ($($_.Exception.Message))" }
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
        # capture mode only for players without a native route
        Step 'Capture mode (fallback for other players)'
        $mpvRows = @(if (-not $NoMpv -and (Get-MpvIntegrationScript)) { Invoke-MpvIntegration 'Detect' })
        $cap = @(Find-CaptureOnlyPlayers $mpvRows)
        if (-not $vlcOk) { $cap += 'VLC (no VLC module in this build)' }
        try { Install-CaptureRoute $state $cap } catch { Warn "Capture mode: not set up ($($_.Exception.Message))" }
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
        if (-not $DryRun) { Save-Choices $state }
        Set-StateValue $state 'installed' (Get-Date).ToString('s')
        Write-State $state
        Progress 100 'Installed'
        if ($DryRun) { Step 'Dry run: nothing was changed.'; break }
        Step 'PushMPC is installed.'
        Info 'Settings: MPC-HC > Play > Filters > PushMPC Filter (Auto is the default for everything).'
        Info "Remove it with: powershell -File `"$InstallDir\filter\pushmpc-install.ps1`" uninstall"
    }

    'update' {
        if (-not $ReleaseManifest) { Fail "update needs -ReleaseManifest <release.json> (the online feed $UpdateFeed is not used yet)" }
        $rmPath = (Resolve-Path $ReleaseManifest).Path
        # Signature hook: release.json.sig next to it (like PushFPS's SHA256SUMS.txt.sig), RSA-SHA256 over the file
        # bytes, checked with the public key in release-key.xml beside this script once PushMPC publishes one.
        $sig = "$rmPath.sig"; $key = Join-Path $here 'release-key.xml'; if (-not (Test-Path $key)) { $key = Join-Path $repo 'updater\release-key.xml' }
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
                if ($src -eq $rtDir) { Info "runtime $($c.version) is current"; continue }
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

    'apply-pending' { if (-not (Test-Path (Join-Path $InstallDir 'pending.json'))) { Info 'Nothing pending.' } else { $null = Invoke-PendingApply } }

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
        if (-not $DryRun -and -not $NoMpcHc -and (Get-PlayerProcesses 'mpc-hc' close).Count) { Fail 'MPC-HC is running. Close it first.' }
        if (-not $DryRun -and -not $NoMpcBe -and (Get-PlayerProcesses 'mpc-be' close).Count) { Fail 'MPC-BE is running. Close it first.' }
        if (-not $DryRun -and -not $NoPotPlayer -and (Get-PlayerProcesses 'potplayer' close).Count) { Fail 'PotPlayer is running. Close it first.' }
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
        if (Test-Path $ax) { Register-Filter $ax -Unregister }
        if ($NoMpcHc) { Info 'MPC-HC and MPC Video Renderer settings left as they are (-NoMpcHc)' }
        else { Remove-MpcHcEntry $state; Restore-MpcVrHdr }
        if ($NoMpcBe) { Info 'MPC-BE settings left as they are (-NoMpcBe)' } else { Remove-MpcBeEntry $state }
        if ($NoPotPlayer) { Info 'PotPlayer settings left as they are (-NoPotPlayer)' } else { Remove-PotPlayerEntry $state }
        try { Invoke-LibmpvSwap 'restore' } catch { Warn "Players with their own libmpv: not put back ($($_.Exception.Message)); the backups are in $InstallDir\libmpv-swap\backup" }
        try { Uninstall-MpvBuild $state } catch { Warn "PushMPC's mpv: not removed ($($_.Exception.Message))" }
        try { Uninstall-KodiRoute $state } catch { Warn "Kodi add-on: not removed ($($_.Exception.Message))" }
        try { Uninstall-PlexRoute $state } catch { Warn "Plex: its own libmpv was not put back ($($_.Exception.Message)); the backup is in $InstallDir\plex\backup" }
        Uninstall-MpvRoute $state
        Uninstall-VlcRoute $state
        if ((Get-StateValue $state 'capture') -or (Test-Path (Join-Path $InstallDir 'capture'))) { Invoke-Capture 'disable' }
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
        foreach ($u in @($rootUpd, (Join-Path $InstallDir 'PushMpcUpdater.old.exe'))) { if ((Test-Path $u) -and -not $DryRun) { Remove-Item $u -Force -ErrorAction SilentlyContinue } }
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
        foreach ($d in @('filter', 'core', 'runtime', 'previous', 'staging', 'download', 'cache') + @(if (Get-StateValue $state 'pmmlInstalled') { 'pmml' })) {
            $p = Join-Path $InstallDir $d
            if (Test-Path $p) { if ($DryRun) { Dry "would remove $p" } else { Remove-Item $p -Recurse -Force } }
        }
        foreach ($f in @('state.json', 'state.json.new', 'pending.json', 'pending.json.new', 'auto-plan.json', 'recheck-declined.txt')) { $p = Join-Path $InstallDir $f; if ((Test-Path $p) -and -not $DryRun) { Remove-Item $p -Force } }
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
            try { Invoke-PlexCheck $state } catch { Warn "Plex check: $($_.Exception.Message)" }
            if ((Get-StateValue $state 'plexSwap') -and (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json'))) { try { Invoke-PlexSwap 'check' } catch { Warn "Plex libmpv check: $($_.Exception.Message)" } }
            if (Test-Path -LiteralPath (Join-Path $InstallDir 'libmpv-swap\libmpv.json')) { try { Invoke-LibmpvSwap 'check' } catch { Warn "libmpv check: $($_.Exception.Message)" } }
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
        if (Test-RuntimeCurrent (Join-Path $InstallDir 'runtime') $pkg -Package) { $out.runtime = 'current' }   # the overlays: a small fetch by install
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
        if (-not $ReleaseManifest) { Complete-RuntimeVc (Join-Path $InstallDir 'runtime'); break }
        $pkg = Get-ReleaseRuntime (Read-Json (Resolve-Path $ReleaseManifest).Path)
        if (-not $pkg) { Fail 'The release manifest has no runtime for this GPU.' }
        $src = Prepare-Runtime $pkg
        if ($src -eq (Join-Path $InstallDir 'runtime')) { Info "runtime $($pkg.Version) is current"; if ($Machine) { M 'result|current=1' } }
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
        $e = Get-MpcEntries | Where-Object { $_.Props.CLSID -eq $FilterClsid }
        if ($e) { Info "MPC-HC entry: $($e.Name) (enabled $($e.Props.Enabled), load type $($e.Props.LoadType): 0 = Prefer)" } else { Info 'MPC-HC entry: none' }
        if (Test-Path (Join-Path $InstallDir 'pending.json')) { Warn 'An update is waiting for MPC-HC to close (apply-pending).' }
        if ($st.disabledVapourSynth) { Info "SVP's VapourSynth entry $($st.disabledVapourSynth) was disabled by this installer (enabled again on uninstall)." }
        $be = Find-MpcBeExe
        if (-not $be) { Info 'MPC-BE: not installed' }
        else {
            $e = Get-MpcBeEntries | Where-Object { $_.Props.CLSID -eq $FilterClsid }
            if ($e) { Info "MPC-BE entry: $($e.Name) (enabled $($e.Props.Enabled), load type $($e.Props.LoadType): 0 = Prefer)" } else { Info 'MPC-BE entry: none' }
            Info "MPC-BE decoder HwDecoder: $((Get-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder) (2 = D3D11 copy-back)"
        }
        $pot = Find-PotPlayerExe
        if (-not $pot) { Info 'PotPlayer: not installed' }
        else { $e = Get-PotEntries | Where-Object { $_.Clsid -eq $FilterClsid }; if ($e) { Info "PotPlayer entry: $($e.Name) (disabled $($e.Props.Disabled), filter type $($e.Props.FilterType): 0 = Prefer)" } else { Info 'PotPlayer entry: none' } }
        $vs = Join-Path $InstallDir 'vsplugin'
        if (Read-Manifest $vs) {
            $line = Component-Summary $vs; $bad = Test-ComponentFiles $vs -Hash:$Verify; if ($bad) { $line += " - PROBLEM: $bad" }
            Info ("{0,-8} {1}" -f 'vsplugin', $line)
            Info "VapourSynth runtime: $(if (Get-VsScriptDir $VsRuntimeDir) { $VsRuntimeDir } else { 'not installed' })"
            if (Get-MpvIntegrationScript) { foreach ($r in (Invoke-MpvIntegration 'Status')) { Info ("{0}: installed {1} ({2}){3}" -f $r.Player, $r.Installed, $(if ($r.Config) { $r.Config } else { $r.Exe }), $(if ($r.Note) { "; $($r.Note)" } else { '' })) } }
        } else { Info 'vsplugin (mpv route): not installed' }
    }

    'mpv-apply' {
        # test path: only the mpv steps of install (state.json in -InstallDir; use -MpvRoot for a fake root)
        if (-not $DryRun) { New-Item -ItemType Directory -Force $InstallDir | Out-Null }
        $state = Read-State
        $null = Invoke-PendingApply -First
        Install-MpvRoute $state
        Write-State $state
    }
    'mpv-remove' {
        $state = Read-State
        Uninstall-MpvRoute $state
        Write-State $state
    }

    'mpcbe-apply' {
        # test path: only the MPC-BE steps of install (state.json in -InstallDir)
        if (-not $DryRun) { New-Item -ItemType Directory -Force $InstallDir | Out-Null }
        $state = Read-State
        Set-MpcBeEntry $state
        Write-State $state
    }
    'potplayer-apply' {
        # test path: only the PotPlayer steps of install (state.json in -InstallDir)
        if (-not $DryRun) { New-Item -ItemType Directory -Force $InstallDir | Out-Null }
        $state = Read-State
        Set-PotPlayerEntry $state
        Write-State $state
    }
    'potplayer-remove' {
        $state = Read-State
        Remove-PotPlayerEntry $state
        foreach ($n in @('potOverrideCreated', 'potDisabledVapourSynth', 'potLavEntry')) { if ($state.PSObject.Properties[$n]) { $state.PSObject.Properties.Remove($n) } }
        Write-State $state
    }
    'mpcbe-remove' {
        $state = Read-State
        Remove-MpcBeEntry $state
        $state.PSObject.Properties.Remove('mpcBeDisabledVapourSynth')
        Write-State $state
    }
}
exit 0
