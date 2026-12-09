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
    pushmpc-install.ps1 prepare-runtime -ReleaseManifest <json> [-PackageCache <dir>]   stage the release's runtime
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
# Every place a player can be, in the table's order (the rule is in schema/gen.js, DETECT_KEYS); the first is the one used
function Find-PlayerFiles($row) {
    $d = $row.detect; if (-not $d) { return @() }
    $expand = { param($s)
        $all = switch -Regex ($s) {
            '^%PATH%$' { @($env:PATH -split ';') }
            '^%Programs%' { foreach ($r in @($env:ProgramFiles, ${env:ProgramFiles(x86)}, $(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA 'Programs' }))) { if ($r) { $r + $s.Substring(10) } } }
            default { [Environment]::ExpandEnvironmentVariables($s) } }
        foreach ($e in @($all)) { if ($e -and $e -notmatch '%') { $e.TrimEnd('\', '/') } } }
    $uninst = { param($pre)
        foreach ($u in 'HKCU:', 'HKLM:') { foreach ($w in '', 'WOW6432Node\') {
            foreach ($k in @(Get-ChildItem "$u\Software\${w}Microsoft\Windows\CurrentVersion\Uninstall" -ErrorAction SilentlyContinue)) {
                $pr = Get-ItemProperty $k.PSPath -ErrorAction SilentlyContinue
                if (-not ($pr.PSObject.Properties['DisplayName'] -and $pr.DisplayName -like "$pre*")) { continue }
                if ($pr.PSObject.Properties['InstallLocation'] -and $pr.InstallLocation) { $pr.InstallLocation }
                elseif ($pr.PSObject.Properties['UninstallString'] -and $pr.UninstallString) { Split-Path -Parent $pr.UninstallString.Trim('"') } } } } }
    $cands = @(foreach ($g in @($d.reg)) { if ($g) { $k, $v = $g -split '\|'; (Get-ItemProperty -Path ($k -replace '^(HK..)\\', '$1:\') -Name $v -ErrorAction SilentlyContinue).$v } }) +
        @(foreach ($pre in @($d.uninstall)) { if ($pre) { & $uninst $pre } }) + @(foreach ($s in @($d.path)) { if ($s) { & $expand $s } })
    $skip = @(foreach ($s in @($d.skip)) { if ($s) { & $expand $s } })
    $hits = @(foreach ($f in $(if ($d.file) { @($d.file) } else { @('') })) { foreach ($c in $cands) {
        if (-not $c -or $skip -contains $c.TrimEnd('\')) { continue }
        if ($f -and (Split-Path -Leaf $c) -eq $f -and (Test-Path -LiteralPath $c -PathType Leaf)) { $c }
        elseif ($f -and (Test-Path -LiteralPath (Join-Path $c $f) -PathType Leaf)) { Join-Path $c $f }
        elseif (-not $f -and (Test-Path -LiteralPath $c)) { $c } } })
    $hits += @(foreach ($a in @($d.appx)) { if ($a -and (Get-AppxPackage -Name $a -ErrorAction SilentlyContinue)) { "appx:$a" } })
    return @($hits | Select-Object -Unique)
}
function Find-PlayerFile([string]$id) { @(Find-PlayerFiles ($PmPlayers | Where-Object { $_.player -eq $id -and $_.os -eq 'win' }))[0] }
# the roots from the table: the per-user data root (the -InstallDir default; mpv's NVIDIA runtime lives under it whatever
# -InstallDir says) and the machine-wide root (made elevated: the Plex proxy records)
$PmDataRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kDataRootWin)
$PmMachineRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kMachineRootWin)
if (-not $InstallDir) { $InstallDir = $PmDataRoot }
# A registry key, created only when it is missing: New-Item -Force on an existing key replaces it with an EMPTY key
# (every value and subkey goes; R-REG1 wiped HKCU\Software\PushMPC this way). Never call New-Item -Force on a key directly.
function New-RegKey([string]$Key) { if (-not (Test-Path -LiteralPath $Key)) { New-Item -Path $Key -Force | Out-Null } }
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
        Subset  = '4'   # 1: first list; 2: + VSR styles; 3: + DLSS-G (and its RTX 30/40 unlock files), FidelityFX, PushFlow; 4: + runtime\vfg-dml, runtime\rife
    }
    AMD = @{
        Version = 'veyra-2.2.5-amd'; Vendor = 'AMD'
        Repo    = 'Likely7/Veyra-NRVideo'
        Tag     = 'v2.2.5'
        Asset   = 'Veyra-2.2.5-AMD-win64-portable.zip'
        Url     = 'https://github.com/Likely7/Veyra-NRVideo/releases/download/v2.2.5/Veyra-2.2.5-AMD-win64-portable.zip'
        Sha256  = '64E59F6B8CDDC4E131EF4B3237A3198965FFE9F8728FC97E6F1B4C491B5F1B52'   # 987,337,062 B
        Subset  = '5'   # as NVIDIA's 1-3; 4: + runtime\amd-vfg (AMD DirectML frame generation on AMD, Intel and other GPUs); 5: its model DLL required, + runtime\rife
    }
}
# The video controllers' vendors (NVIDIA, AMD, Intel, Other), from the PCI vendor id or the name.
# Tests: PUSHMPC_TEST_CONTROLLERS="<vendor hex>:<device hex>:<name>[;...]" stands in for them (';' alone: none).
function Get-GpuVendorsPresent {
    $list = if ($env:PUSHMPC_TEST_CONTROLLERS) {
        @($env:PUSHMPC_TEST_CONTROLLERS.Split(';') | Where-Object { $_ } | ForEach-Object { $p = $_.Split(':', 3); [pscustomobject]@{ Ven = $p[0]; Name = "$($p[2])" } })
    } else {
        @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object {
            $ven = if ("$($_.PNPDeviceID)" -match 'VEN_([0-9A-Fa-f]{4})') { $Matches[1] } else { '' }
            [pscustomobject]@{ Ven = $ven; Name = "$($_.Name) $($_.AdapterCompatibility)" } })
    }
    @($list | ForEach-Object {
        if ($_.Ven -eq '10DE' -or $_.Name -match 'NVIDIA') { 'NVIDIA' }
        elseif ($_.Ven -eq '1002' -or $_.Name -match '\bAMD\b|Radeon|Advanced Micro Devices') { 'AMD' }
        elseif ($_.Ven -eq '8086' -or $_.Name -match 'Intel') { 'Intel' }
        elseif ($_.Ven -eq '1414' -or $_.Name -match 'Microsoft Basic') { }   # a software adapter is no card
        else { 'Other' } } | Sort-Object -Unique)
}
# The runtime package's vendor: NVIDIA's package when an NVIDIA card is there, else AMD's (it serves AMD, Intel and others).
# An installed runtime keeps its vendor while a card of that vendor is still there (a laptop with NVIDIA and AMD keeps the one
# it has); after a swap to the other vendor (no card of the installed vendor left) an update or repair takes the new one.
$GpuVendorChange = ''; $GpuCards = ''
function Resolve-GpuVendor {
    if ($Gpu -ne 'Auto') { return $Gpu }
    $have = @(Get-GpuVendorsPresent)
    $fresh = if ($have -contains 'NVIDIA') { 'NVIDIA' } else { 'AMD' }
    $installed = Join-Path $InstallDir 'runtime\manifest.txt'
    $old = ''
    if (Test-Path $installed) { $v = (Select-String -Path $installed -Pattern '^vendor=(.+)$' | Select-Object -First 1); if ($v -and $v.Matches[0].Groups[1].Value -in @('NVIDIA', 'AMD')) { $old = $v.Matches[0].Groups[1].Value } }
    if (-not $old) { return $fresh }
    if (-not @($have | Where-Object { $_ -ne 'Other' }).Count) { return $old }   # no known card found: keep what is installed
    $keep = if ($old -eq 'NVIDIA') { $have -contains 'NVIDIA' } else { $have -contains 'AMD' -or $have -notcontains 'NVIDIA' }
    if ($keep) { return $old }
    # named by the cards present now (the old card is not known, only the old package); AMD's package also serves Intel and others
    $script:GpuCards = @($have | Where-Object { $_ -ne 'Other' }) -join ' + '
    $serves = if ($fresh -eq 'AMD' -and $have -notcontains 'AMD') { "; it also serves $script:GpuCards graphics cards" } else { '' }
    $script:GpuVendorChange = "graphics card changed (now $script:GpuCards): the $fresh runtime package replaces the $old one$serves"
    return $fresh
}
$GpuVendor = Resolve-GpuVendor
$Runtime = $Packages[$GpuVendor]
# What pushcore loads from the runtime root. Paths relative to the
# package's root folder (the one holding veyra_qml_ui.exe). Required files must be in the package; the folders in
# $RuntimeDirs are taken whole when the package has them.
$RuntimeFilesByVendor = @{
    NVIDIA = @(
        'avutil-61.dll', 'swscale-10.dll',                                   # FFmpeg, imported by pushcore.dll
        'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll',            # VC++ runtime for FFmpeg and the NVIDIA Video Effects DLLs (fallback when the system has none)
        'runtime\config\ngx-local.json',                                     # NGX project id (required by the NGX core)
        'runtime\experimental\nvngx_vsr.dll',                                # RTX Video Super Resolution, standard family (NGX)
        'runtime\experimental\nvngx_truehdr.dll',                            # RTX Video HDR (NGX)
        'runtime\experimental\nvngx_dlss.dll',                               # DLSS Super Resolution (package 310.7; NVIDIA's newer file laid over it: runtime-pins.json overlay)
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
        'avutil-61.dll', 'swscale-10.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll',
        'runtime\amd-vfg\nvVFXVideoFrameGeneration.dll',                     # DirectML frame generation's model DLL (required: an existing install without it is not reused)
        'runtime_local\amd\fidelityfx\amd_fidelityfx_loader_dx12.dll',      # FSR 4.1 / 3.1 upscaling, FSR 3.1 / FSR 4 ML frame generation
        'runtime_local\amd\fidelityfx\amd_fidelityfx_upscaler_dx12.dll',
        'runtime_local\amd\fidelityfx\amd_fidelityfx_framegeneration_dx12.dll'
    )
}
# Runtime DLLs this release drops on purpose (relative paths as in the manifest): written into removed= so the updater does not
# roll the update back for them. A release that drops a DLL adds it here; empty for 1.0.0.
$RuntimeRemovedDlls = @()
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
$pinsJson = Get-Content -LiteralPath $PinsFile -Raw | ConvertFrom-Json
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
# progress of this script's own work, 0..100 (PushMPC-Setup.exe maps it into its bar)
function Progress([int]$pct, [string]$t) { if ($Machine) { M "progress|$pct|$t" } }

function Get-Sha256([string]$path) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $s = [System.IO.File]::OpenRead($path)
    try { return ([System.BitConverter]::ToString($sha.ComputeHash($s))).Replace('-', '') } finally { $s.Dispose(); $sha.Dispose() }
}

# ------------------------------------------------------------------------------------------------ manifests
function Read-Manifest([string]$dir) {
    $p = Join-Path $dir 'manifest.txt'
    if (-not (Test-Path $p)) { return $null }
    $m = @{ kv = @{}; files = @() }
    foreach ($line in [IO.File]::ReadAllLines($p)) {
        if (-not $line -or $line.StartsWith('#')) { continue }
        if ($line.StartsWith('file ')) {
            $parts = $line.Substring(5).Split(' ', 3)
            $m.files += [pscustomobject]@{ Sha = $parts[0]; Size = [int64]$parts[1]; Rel = $parts[2] }
        } elseif ($line.Contains('=')) {
            $i = $line.IndexOf('='); $m.kv[$line.Substring(0, $i)] = $line.Substring($i + 1)
        }
    }
    return $m
}
function Write-Manifest([string]$dir, [hashtable]$kv) {
    $lines = @('# PushMPC component manifest: key=value, then "file <sha256> <size> <relative path>"')
    foreach ($k in ($kv.Keys | Sort-Object)) { $lines += "$k=$($kv[$k])" }
    $root = (Resolve-Path $dir).Path.TrimEnd('\')
    foreach ($f in (Get-ChildItem $dir -Recurse -File | Where-Object { $_.Name -ne 'manifest.txt' } | Sort-Object FullName)) {
        $rel = $f.FullName.Substring($root.Length + 1)
        $lines += "file $(Get-Sha256 $f.FullName) $($f.Length) $rel"
    }
    [IO.File]::WriteAllLines((Join-Path $dir 'manifest.txt'), $lines, (New-Object System.Text.UTF8Encoding($false)))
}
function Test-ComponentFiles([string]$dir, [switch]$Hash) {
    $m = Read-Manifest $dir
    if (-not $m) { return 'no manifest.txt' }
    $bad = @()
    foreach ($f in $m.files) {
        $p = Join-Path $dir $f.Rel
        if (-not (Test-Path $p)) { $bad += "$($f.Rel) missing"; continue }
        if ((Get-Item $p).Length -ne $f.Size) { $bad += "$($f.Rel) size"; continue }
        if ($Hash -and (Get-Sha256 $p) -ne $f.Sha) { $bad += "$($f.Rel) hash" }
    }
    if ($bad.Count) { return ($bad -join ', ') }
    return ''
}
# RC2 F3: a repair / update compares the FILES, not only the version: an installed component counts as current only when
# its manifest lists the same files (SHA-256, size, path) as the payload's and every installed file matches its hash.
# A rebuilt same-version release (another filter build, another key, another core) is then replaced.
function Get-ManifestFileSet($m) { if (-not $m) { return '' }; return (@($m.files | ForEach-Object { "$($_.Sha.ToUpperInvariant()) $($_.Size) $($_.Rel.ToLowerInvariant())" } | Sort-Object) -join "`n") }
function Get-ComponentDifference([string]$installedDir, [string]$payloadDir) {
    $cur = Read-Manifest $installedDir; $new = Read-Manifest $payloadDir
    if (-not $cur) { return 'not installed' }
    if (-not $new) { return '' }
    if ($cur.kv['version'] -ne $new.kv['version']) { return "version $($cur.kv['version']) -> $($new.kv['version'])" }
    if ((Get-ManifestFileSet $cur) -ne (Get-ManifestFileSet $new)) {
        $a = @{}; foreach ($f in $cur.files) { $a[$f.Rel.ToLowerInvariant()] = $f.Sha.ToUpperInvariant() }
        $newRels = @($new.files | ForEach-Object { $_.Rel.ToLowerInvariant() })
        $list = @(foreach ($f in $new.files) { if ($a[$f.Rel.ToLowerInvariant()] -ne $f.Sha.ToUpperInvariant()) { $f.Rel } })
        $list += @($cur.files | Where-Object { $newRels -notcontains $_.Rel.ToLowerInvariant() } | ForEach-Object { "$($_.Rel) (not in this setup)" })
        $more = if ($list.Count -gt 4) { " and $($list.Count - 4) more" } else { '' }
        return "same version $($new.kv['version']), but the files differ from this setup's: $((@($list | Select-Object -First 4)) -join ', ')$more"
    }
    $bad = Test-ComponentFiles $installedDir -Hash
    if ($bad) { return "the installed files do not match their manifest: $bad" }
    return ''
}
function Component-Summary([string]$dir) {
    $m = Read-Manifest $dir
    if (-not $m) { return 'not installed' }
    $s = "version $($m.kv['version'])"
    if ($m.kv['engine']) { $s += ", engine $($m.kv['engine'])" } elseif ($m.kv['pushfps']) { $s += ", PushFPS $($m.kv['pushfps'])" }
    if ($m.kv['requires-runtime']) { $s += ", needs runtime $($m.kv['requires-runtime'])" }
    if ($m.kv['package']) { $s += ", from $($m.kv['package']) (SHA-256 $($m.kv['package-sha256']))" }
    if ($m.kv['subset']) { $s += ", file list $($m.kv['subset'])" }
    if ($m.kv['extras']) { $s += ", extras: $($m.kv['extras'])" }
    return "$s, $($m.files.Count) files, $([math]::Round((($m.files | Measure-Object Size -Sum).Sum) / 1MB, 1)) MB"
}

# ------------------------------------------------------------------------------------------------ existing installs
# PushFPS or Veyra already on this PC: folders that may hold the same files (never written to; files are copied, or
# hard-linked with -LinkExisting when on the same volume).
function Find-ExistingInstalls {
    $dirs = @()
    foreach ($root in @('HKCU:', 'HKLM:')) {
        foreach ($view in @('Software\Microsoft\Windows\CurrentVersion\Uninstall', 'Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall')) {
            $k = "$root\$view"
            if (-not (Test-Path $k)) { continue }
            foreach ($e in Get-ChildItem $k -ErrorAction SilentlyContinue) {
                $p = Get-ItemProperty $e.PSPath -ErrorAction SilentlyContinue
                if (-not $p -or $p.DisplayName -notmatch '^(PushFPS|Veyra)') { continue }
                foreach ($v in @($p.InstallLocation, $p.DisplayIcon)) {
                    if (-not $v) { continue }
                    $d = ($v -replace '"', '') -replace ',\d+$', ''
                    if ($d -like '*.exe') { $d = Split-Path $d }
                    if (Test-Path $d) { $dirs += $d }
                }
            }
        }
    }
    foreach ($d in @((Join-Path $env:LOCALAPPDATA 'Programs\PushFPS'), (Join-Path $env:LOCALAPPDATA 'Programs\Veyra'))) { if (Test-Path $d) { $dirs += $d } }
    return @($dirs | ForEach-Object { (Resolve-Path $_).Path.TrimEnd('\') } | Select-Object -Unique)
}
function Test-PinnedFile([string]$path, [string]$pin) {
    if (-not (Test-Path $path -PathType Leaf)) { return $false }
    $sha, $size = $pin.Split(' ')   # '<SHA-256> <size>' or '<SHA-256>'
    if ($size -and (Get-Item $path).Length -ne [int64]$size) { return $false }
    return (Get-Sha256 $path) -ieq $sha
}
# The ONE download of a pinned file: $url through <out>.part (resumable) to $out, moved into place only when it matches $pin
# (Test-PinnedFile's form); a mismatch deletes it. Returns '' or one error line; the caller decides Fail or Warn.
function Save-PinnedUrl([string]$url, [string]$pin, [string]$out) {
    if (Test-PinnedFile $out $pin) { return '' }
    New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
    $part = "$out.part"; $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'   # Windows PowerShell 5.1: curl's stderr is no error
    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    try {
        if (Test-Path $curl) { & $curl -L --fail --retry 3 --retry-delay 5 $(if ($Machine) { '-sS' } else { '-#' }) -C - -o $part $url; $rc = "curl exit $LASTEXITCODE" }
        else { try { Invoke-WebRequest -Uri $url -OutFile $part -UseBasicParsing; $rc = 'curl exit 0' } catch { $rc = $_.Exception.Message } }
    } finally { $ErrorActionPreference = $eap }
    if ($rc -ne 'curl exit 0') { return "Download of $url failed ($rc)" }
    if (-not (Test-PinnedFile $part $pin)) { Remove-Item -LiteralPath $part -Force; return "$url does not match its pinned SHA-256 / size (deleted)" }
    Move-Item -LiteralPath $part $out -Force
    return ''
}
# Pinned members ($row: Members { '<path under dest>' = pin }, optional From { same path = source } (default: the same path), optional
# Signer = a subject pattern its DLLs / EXEs must be validly signed by; Url + Pin = an archive whose entries the sources are, else
# each source is the member's own URL): every download through Save-PinnedUrl into $cache, the members into <dest>.new, each
# checked, then <dest> replaced as a whole; all members already at pin = nothing to do. Returns '' or one error line.
function Save-PinnedMembers($row, [string]$dest, [string]$cache) {
    if (-not @($row.Members.Keys | Where-Object { -not (Test-PinnedFile (Join-Path $dest $_) $row.Members[$_]) }).Count) { return '' }
    $z = $null
    if ($row.Url) {
        $zip = Join-Path $cache (Split-Path $row.Url -Leaf)
        $err = Save-PinnedUrl $row.Url $row.Pin $zip
        if ($err) { return $err }
        Add-Type -AssemblyName System.IO.Compression.FileSystem; $z = [IO.Compression.ZipFile]::OpenRead($zip)
    }
    $tmp = "$dest.new"; Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    try {
        foreach ($m in $row.Members.Keys) {
            $src = if ($row.From) { $row.From[$m] } else { $m }; $out = Join-Path $tmp $m
            New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
            if ($z) { $e = $z.GetEntry($src); if (-not $e) { $err = "$zip has no $m"; break }; [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $out, $true) }
            else { $f = Join-Path $cache (Split-Path $src -Leaf); $err = Save-PinnedUrl $src $row.Members[$m] $f; if ($err) { break }; Copy-Item -LiteralPath $f $out }
            if (-not (Test-PinnedFile $out $row.Members[$m])) { $err = "$m does not match its pin"; break }
            $s = if ($row.Signer -and $m -match '\.(dll|exe)$') { Get-AuthenticodeSignature -FilePath $out }
            if ($s -and ($s.Status -ne 'Valid' -or $s.SignerCertificate.Subject -notmatch $row.Signer)) { $err = "$m is not validly signed by $($row.Signer) ($($s.Status))"; break }
        }
    } finally { if ($z) { $z.Dispose() } }
    if ($err) { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue; return $err }
    # <dest> moves aside whole (members may be hard links: never written through, never half-deleted); Windows refuses the move
    # while a file in it is open (a player holding a DLL): then nothing changes and the line says so
    $old = "$dest.old"; Remove-Item -LiteralPath $old -Recurse -Force -ErrorAction SilentlyContinue
    try {
        if (Test-Path -LiteralPath $old) { throw "$old is left from an earlier run and in use" }
        if (Test-Path -LiteralPath $dest) { [IO.Directory]::Move($dest, $old) }
        try { [IO.Directory]::Move($tmp, $dest) } catch { if (Test-Path -LiteralPath $old) { [IO.Directory]::Move($old, $dest) }; throw }
    } catch { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue; return "$dest could not be replaced ($($_.Exception.GetBaseException().Message.Trim())): left as it was" }
    Remove-Item -LiteralPath $old -Recurse -Force -ErrorAction SilentlyContinue
    return ''
}
# A Save-PinnedMembers row from a runtime-pins.json entry (url / pin of an archive if any, signer) and its file sets { <path> = [<source>, pin] }
function Get-PinnedRow($j, $sets) {
    $row = @{ Url = $j.url; Pin = $j.pin; Signer = $j.signer; Members = @{}; From = @{} }
    foreach ($f in @($sets | ForEach-Object { $_.PSObject.Properties })) { $row.Members[$f.Name] = $f.Value[1]; $row.From[$f.Name] = $f.Value[0] }
    $row
}
# A self-test record (Setup's own checks): $PmKey\SelfTest\<name> { Key, Result pass / fail, Reason, When (UTC) }
function Set-SelfTestRecord([string]$name, [string]$key, [bool]$pass, [string]$why) {
    $k = "$PmKey\SelfTest\$name"; if (-not (Test-Path -LiteralPath $k)) { New-Item -Force $k | Out-Null }   # never -Force on an existing key: it would empty it
    @{ Key = $key; Result = $(if ($pass) { 'pass' } else { 'fail' }); Reason = $why; When = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ') }.GetEnumerator() | ForEach-Object { Set-ItemProperty -LiteralPath $k $_.Key $_.Value }
}
# Upstream overlays: each row whose path is in this vendor's pin table and not yet at its pin is fetched (the download cache
# first), checked and laid over the package's copy (-FetchOnly: into the cache only); any failure keeps the package's copy (one
# line). Returns the number of rows that failed.
function Add-UpstreamOverlay([string]$dest, [switch]$FetchOnly) {
    $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
    $failed = 0
    foreach ($o in @($Overlays | Where-Object { $RuntimeFileHashes.ContainsKey($_.Rel) })) {
        $to = Join-Path $dest $o.Rel
        if (Test-PinnedFile $to $o.Pin) { continue }   # e.g. an existing Veyra / PushFPS install that already has it
        if ($DryRun) { Dry "would lay $($o.Name) from $($o.Url) over $($o.Rel) (pinned)"; continue }
        $file = Join-Path $cache ("overlay-$($o.Pin.Substring(0, 12))\" + (Split-Path $o.Rel -Leaf))
        $err = Save-PinnedUrl $o.Url $o.Pin $file
        if ($err) { Warn "$($o.Name): $err; the package's copy stays"; $failed++; continue }
        if ($FetchOnly) { continue }
        Remove-Item -LiteralPath $to -Force -ErrorAction SilentlyContinue   # may be a hard link into an existing install (Copy-Existing): never write through it
        Copy-Item -LiteralPath $file $to -Force
        $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + $($o.Name) $($o.Url)"
    }
    return $failed
}
# The overlay rows a runtime carries ('<path> <pin>' of a vendor's rows, '|'-joined): with a folder, the rows whose file there
# matches its pin (Write-RuntimeManifest records it as overlay=); without, every row (what a current runtime's manifest must record,
# and the release's runtime entry "overlay": part of the updater's runtime identity)
function Get-OverlayPins([string]$dir, $hashes = $RuntimeFileHashes) {
    (@($Overlays | Where-Object { $hashes.ContainsKey($_.Rel) -and (-not $dir -or (Test-PinnedFile (Join-Path $dir $_.Rel) $_.Pin)) } | ForEach-Object { "$($_.Rel) $($_.Pin)" }) -join '|')
}
# A runtime file as pinned: the package's pin, or for an overlay path the overlay's (an install that already has the newer file)
function Test-RuntimeFile([string]$root, [string]$rel) {
    if ($RuntimeFileHashes.ContainsKey($rel) -and (Test-PinnedFile (Join-Path $root $rel) $RuntimeFileHashes[$rel])) { return $true }
    return [bool](@($Overlays | Where-Object { $_.Rel -eq $rel -and (Test-PinnedFile (Join-Path $root $rel) $_.Pin) }).Count)
}
function Copy-Existing([string]$from, [string]$to) {
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    if ($LinkExisting -and ([IO.Path]::GetPathRoot($from) -ieq [IO.Path]::GetPathRoot($to))) {
        if (Test-Path $to) { Remove-Item $to -Force }
        New-Item -ItemType HardLink -Path $to -Target $from | Out-Null
    } else { Copy-Item $from $to -Force }
}
# The runtime subset from an existing install: every required file must match its pinned SHA-256; the folders in
# $RuntimeDirs (files with a pin must match it) and the licence texts come along when present. Returns $true when $dest was filled.
function Get-ExistingRuntime([string]$dest, $pkg = $Runtime) {
    $dir = Find-ExistingRuntimeDir
    if ($dir) {
        Step "Runtime files from the existing install $dir ($(if ($LinkExisting) { 'hard links where possible' } else { 'copied' }); every file checked)"
        if ($DryRun) { Dry "would take $($RuntimeFiles.Count) files and $($RuntimeDirs -join ', ') from $dir"; return $true }
        $i = 0
        foreach ($r in $RuntimeFiles) { $i++; Progress ([int](5 + 60 * $i / $RuntimeFiles.Count)) "Copying $r"; Copy-Existing (Join-Path $dir $r) (Join-Path $dest $r) }
        Progress 70 'Copying the runtime folders'
        foreach ($d in $RuntimeDirs) {
            $src = Join-Path $dir $d
            if (-not (Test-Path $src)) { continue }
            foreach ($f in Get-ChildItem $src -Recurse -File) {
                $rel = $f.FullName.Substring($dir.Length + 1)
                if ($RuntimeFileHashes.ContainsKey($rel) -and -not (Test-RuntimeFile $dir $rel)) { Warn "$rel differs from the package: not taken"; continue }
                Copy-Existing $f.FullName (Join-Path $dest $rel)
            }
        }
        foreach ($n in $RuntimeNotices) { $p = Join-Path $dir $n; if (Test-Path $p) { Copy-Item $p (Join-Path $dest $n) -Force } }
        foreach ($d in $RuntimeNoticeDirs) { $p = Join-Path $dir $d; if (Test-Path $p) { Copy-Item $p $dest -Recurse -Force } }
        $script:RuntimeSource = "existing install $dir"
        return $true
    }
    return $false
}
# PushFlow's runtime into <dest>\runtime\experimental\pushflow (every file checked against its pinned SHA-256)
function Add-PushFlow([string]$dest) {
    $target = Join-Path $dest $PushFlow.Rel
    $check = { param($root) foreach ($k in $PushFlow.Files.Keys) { if (-not (Test-PinnedFile (Join-Path $root $k) $PushFlow.Files[$k])) { return $false } }; return $true }
    # 1. an installed PushFPS
    if (-not $NoExisting) {
        foreach ($dir in (Find-ExistingInstalls)) {
            $src = Join-Path $dir $PushFlow.Rel
            if (-not (Test-Path $src) -or -not (& $check $src)) { continue }
            Info "PushFlow: from the existing install $dir"
            if ($DryRun) { Dry "would copy $($PushFlow.Files.Count) PushFlow files from $src"; return "existing install $dir" }
            foreach ($k in $PushFlow.Files.Keys) { Copy-Existing (Join-Path $src $k) (Join-Path $target $k) }
            return "existing install $dir"
        }
    }
    # 2. a PushFPS release zip on disk (any version with the same PushFlow files), else 3. PushFPS's GitHub release
    $zips = @()
    if ($PackageCache) { $zips += @(Get-ChildItem $PackageCache -Filter 'PushFPS-*-win64.zip' -ErrorAction SilentlyContinue | ForEach-Object FullName) }
    $own = Join-Path $InstallDir "download\$($PushFlow.Asset)"
    if (Test-Path $own) { $zips += $own }
    if (-not $zips.Count) {
        if ($DryRun) { Dry "would download $($PushFlow.Url) (PushFPS's release, for PushFlow only) and check every PushFlow file's SHA-256"; return "download $($PushFlow.Url)" }
        Step "Downloading PushFPS's release for PushFlow's runtime"
        Info $PushFlow.Url
        $err = Save-PinnedUrl $PushFlow.Url "$($PushFlow.Sha256) $($PushFlow.Size)" $own
        if ($err) { Warn "PushFlow: $err; PushFlow stays unavailable"; return '' }
        $zips += $own
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    foreach ($zip in $zips) {
        if ($DryRun) { Dry "would take PushFlow from $zip (every file checked)"; return $zip }
        # the pinned release zip (Setup's or this script's own download) must be exactly the pinned file; a zip of another
        # PushFPS version in -PackageCache is checked file by file below
        if ($zip -eq $own -and (Get-Sha256 $own) -ine $PushFlow.Sha256) {
            Warn "$own does not match the pinned SHA-256 of PushFPS's release: removed (not used)"
            Remove-Item -LiteralPath $own -Force -ErrorAction SilentlyContinue; continue
        }
        $tmp = Join-Path $InstallDir ("staging\pushflow-" + [guid]::NewGuid().ToString('N'))
        $root = [IO.Path]::GetFullPath($tmp).TrimEnd('\') + '\'
        $z = [IO.Compression.ZipFile]::OpenRead($zip)
        try {
            foreach ($e in $z.Entries) {
                $m = [regex]::Match($e.FullName, '(?i)(^|/)runtime/experimental/pushflow/(.+)$')
                if (-not $m.Success -or -not $e.Name) { continue }
                # zip-slip: an entry whose path leaves the staging folder ("..", a rooted or drive path) is never written
                $out = $null
                try { $out = [IO.Path]::GetFullPath((Join-Path $tmp ($m.Groups[2].Value.Replace('/', '\')))) } catch { }
                if (-not $out -or -not $out.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { Warn "$zip : the entry $($e.FullName) points outside the staging folder (skipped)"; continue }
                New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
                [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $out, $true)
            }
        } finally { $z.Dispose() }
        if (& $check $tmp) {
            foreach ($k in $PushFlow.Files.Keys) { $o = Join-Path $target $k; New-Item -ItemType Directory -Force (Split-Path $o) | Out-Null; Move-Item (Join-Path $tmp $k) $o -Force }
            Remove-Item $tmp -Recurse -Force
            Info "PushFlow: from $zip (every file matches)"
            return (Split-Path $zip -Leaf)
        }
        Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
        Warn "$zip : its PushFlow files do not match the pinned ones (not used)"
    }
    Warn 'PushFlow: no matching runtime found; PushFlow stays unavailable (the other methods are not affected)'
    return ''
}

# ------------------------------------------------------------------------------------------------ the runtime package
# Veyra's package: -RuntimePackage <zip>, else <PackageCache>\<asset>, else our own download folder
# (<InstallDir>\download), else downloaded from Veyra's GitHub release into that folder. Whatever is found must match
# the pinned SHA-256 ($pkg: Asset, Url, Sha256; the update flow passes the release manifest's values).
function Get-RuntimePackage($pkg = $Runtime) {
    $candidates = @()
    if ($RuntimePackage) { $candidates += $RuntimePackage }
    if ($PackageCache) { $candidates += (Join-Path $PackageCache $pkg.Asset) }
    $own = Join-Path $InstallDir "download\$($pkg.Asset)"
    $candidates += $own
    foreach ($zip in $candidates) {
        if (-not (Test-Path $zip)) { continue }
        if ((Get-Sha256 $zip) -ieq $pkg.Sha256) { Info "Runtime package: $zip (SHA-256 verified: $($pkg.Sha256))"; return $zip }
        Warn "$zip does not match the pinned SHA-256: not used"
    }
    if ($DryRun) {
        Dry "would download $($pkg.Url)"
        Dry "  to $own (resumable; about $(if ($pkg.Vendor -eq 'AMD') { '990' } else { '800' }) MB), then check SHA-256 $($pkg.Sha256) and delete it on a mismatch"
        return $null
    }
    Step "Downloading Veyra's runtime package (about $(if ($pkg.Vendor -eq 'AMD') { '990' } else { '800' }) MB) from Veyra's GitHub release"
    Info $pkg.Url
    $err = Save-PinnedUrl $pkg.Url $pkg.Sha256 $own
    if ($err) { Fail "$err. Check the internet connection and run the installer again; it continues where it stopped." }
    Info "SHA-256 verified: $($pkg.Sha256)"
    return $own
}
function Test-NvidiaOriginal([string]$path) {
    $vi = (Get-Item $path).VersionInfo
    if ($vi.CompanyName -notmatch 'NVIDIA') { return $true }   # not an NVIDIA file: not an NVIDIA licence question
    $sig = Get-AuthenticodeSignature -FilePath $path
    $signer = ''
    if ($sig.SignerCertificate) { $signer = $sig.SignerCertificate.Subject }
    return ($sig.Status -eq 'Valid' -and $signer -match 'NVIDIA')
}
# Extracts the runtime subset into $dest (only the selected entries are read from the zip).
function Expand-RuntimeSubset([string]$zip, [string]$dest) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $z = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        $exe = $z.Entries | Where-Object { $_.FullName -match '(^|/)veyra_qml_ui\.exe$' } | Select-Object -First 1
        if (-not $exe) { Fail 'The runtime package has an unexpected layout (veyra_qml_ui.exe not found).' }
        $prefix = $exe.FullName.Substring(0, $exe.FullName.Length - 'veyra_qml_ui.exe'.Length)
        $want = @{}
        foreach ($r in ($RuntimeFiles + $ExtraCandidates + $RuntimeNotices)) { $want[($prefix + $r.Replace('\', '/')).ToLowerInvariant()] = $r }
        $got = @{}
        $todo = @()
        foreach ($e in $z.Entries) {
            $key = $e.FullName.ToLowerInvariant()
            $rel = $null
            if ($want.ContainsKey($key)) { $rel = $want[$key] }
            else { foreach ($d in ($RuntimeNoticeDirs + $RuntimeDirs)) { if ($key.StartsWith(($prefix + $d.Replace('\', '/') + '/').ToLowerInvariant()) -and $e.Name) { $rel = $e.FullName.Substring($prefix.Length).Replace('/', '\') } } }
            if ($rel) { $todo += [pscustomobject]@{ E = $e; Rel = $rel } }
        }
        $total = [double](($todo | ForEach-Object { $_.E.Length } | Measure-Object -Sum).Sum); if ($total -le 0) { $total = 1 }
        $doneBytes = 0.0
        foreach ($t in $todo) {
            $e = $t.E; $rel = $t.Rel
            $doneBytes += $e.Length
            Progress ([int](5 + 75 * $doneBytes / $total)) "Extracting $rel"
            $out = Join-Path $dest $rel
            New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $out, $true)
            $got[$rel] = $true
        }
        # NVIDIA's Video Effects files from NVIDIA's own wheel (pinned, the same SHA-256 as $RuntimeFileHashes): when asked
        # for (-VfxSource Wheel) or when the package does not carry them
        $vfx = @($RuntimeFiles | Where-Object { $_ -like 'runtime\nvidia-vfg\*' })
        $vfxMissing = @($vfx | Where-Object { -not $got.ContainsKey($_) })
        if ($vfx.Count -and ($VfxSource -eq 'Wheel' -or $vfxMissing.Count)) {
            $fetch = Join-Path $PSScriptRoot 'nvidia-vfx-fetch.ps1'
            if (-not (Test-Path $fetch)) { Fail "The runtime package lacks $($vfxMissing -join ', ') and nvidia-vfx-fetch.ps1 is not next to the installer." }
            Step "NVIDIA Video Effects files from NVIDIA's PyPI wheel (pinned SHA-256)"
            $names = @($vfx | ForEach-Object { Split-Path $_ -Leaf })
            $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
            & $fetch -Dest (Join-Path $dest 'runtime\nvidia-vfg') -Cache $cache -Only $names -AcceptNvidiaLicense
            if ($LASTEXITCODE -ne 0) { Fail "nvidia-vfx-fetch.ps1 failed (exit $LASTEXITCODE)." }
            foreach ($r in $vfx) { $got[$r] = $true }
            $script:RuntimeSource = "$($Runtime.Asset) + nvidia-vfx $VfxSource"
        }
        foreach ($r in $RuntimeFiles) { if (-not $got.ContainsKey($r)) { Fail "The runtime package lacks $r." } }
        foreach ($r in $got.Keys) { if ($RuntimeFileHashes.ContainsKey($r) -and -not (Test-PinnedFile (Join-Path $dest $r) $RuntimeFileHashes[$r])) { Fail "$r does not match its pinned SHA-256." } }
    } finally { $z.Dispose() }
}
# ------------------------------------------------------------------------------------------------ own release assets (repack)
# PushMPC's own copies of the pinned upstream parts (release packaging, CI). $sel: the entries to take, each
# { E = source zip entry; Rel = path in the new zip ('/'); Pin = '<SHA-256> <size>' or ''; Notice = licence text (unpinned,
# its SHA-256 recorded) }. Pass 1 hashes every selected source entry and lists every pinned file that differs or is missing
# and every non-licence file without a pin; only with an empty list is the zip written (sorted entries, the source's times),
# and pass 3 reads every written entry back against what pass 1 measured. No staging folder, nothing extracted to disk.
# The NVIDIA signature check stays where it is (install, after extraction); here the per-file SHA-256 pin is the check.
function Get-StreamSha256($stream) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { return ([System.BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '') } finally { $sha.Dispose(); $stream.Dispose() }
}
function Write-PartsZip([string]$name, $sel, [string[]]$missing, [string]$root, $source) {
    $bad = @($missing | Where-Object { $_ } | ForEach-Object { "missing: $_" })
    $files = @()
    foreach ($s in $sel) {
        $h = Get-StreamSha256 $s.E.Open()
        if ($s.Pin) {
            $psha, $psize = $s.Pin.Split(' ')
            if ($h -ine $psha -or $s.E.Length -ne [int64]$psize) { $bad += "differs: $($s.Rel) ($h $($s.E.Length); pinned $($s.Pin))"; continue }
        } elseif (-not $s.Notice) { $bad += "unpinned: $($s.Rel)"; continue }
        $files += [pscustomobject]@{ Rel = $s.Rel; Sha = $h.ToUpperInvariant(); Size = [int64]$s.E.Length; Pinned = [bool]$s.Pin; E = $s.E }
    }
    if ($bad.Count) { foreach ($b in $bad) { Warn "$name : $b" }; Fail "$name not written: $($bad.Count) file(s) differ from their pins, are missing or have no pin." }
    $files = @($files | Sort-Object { $_.Rel.ToLowerInvariant() })
    $mf = [ordered]@{
        format = 1; asset = $name; source = $source
        files  = @($files | ForEach-Object { [ordered]@{ path = $_.Rel; sha256 = $_.Sha; size = $_.Size; pinned = $_.Pinned } })
    }
    $mfBytes = (New-Object System.Text.UTF8Encoding($false)).GetBytes(($mf | ConvertTo-Json -Depth 6))
    New-Item -ItemType Directory -Force $OutDir | Out-Null
    $zp = Join-Path $OutDir $name
    $part = "$zp.part"
    if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Force }
    $stamp = ($files | ForEach-Object { $_.E.LastWriteTime } | Sort-Object | Select-Object -Last 1)
    $fs = [IO.File]::Open($part, [IO.FileMode]::CreateNew)
    $za = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $i = 0
        foreach ($f in $files) {
            $i++; Progress ([int](100 * $i / $files.Count)) "Packing $($f.Rel)"
            $ne = $za.CreateEntry($f.Rel, [IO.Compression.CompressionLevel]::Optimal); $ne.LastWriteTime = $f.E.LastWriteTime
            $in = $f.E.Open(); $o = $ne.Open()
            try { $in.CopyTo($o) } finally { $o.Dispose(); $in.Dispose() }
        }
        $ne = $za.CreateEntry("$($root)pushmpc-parts.json", [IO.Compression.CompressionLevel]::Optimal); $ne.LastWriteTime = $stamp
        $o = $ne.Open(); try { $o.Write($mfBytes, 0, $mfBytes.Length) } finally { $o.Dispose() }
    } finally { $za.Dispose(); $fs.Dispose() }
    # pass 3: read back
    $rz = [IO.Compression.ZipFile]::OpenRead($part)
    try {
        $by = @{}; foreach ($e in $rz.Entries) { $by[$e.FullName] = $e }
        if ($rz.Entries.Count -ne $files.Count + 1) { Fail "$name : $($rz.Entries.Count) entries read back, $($files.Count + 1) written." }
        foreach ($f in $files) {
            $e = $by[$f.Rel]
            if (-not $e -or $e.Length -ne $f.Size -or (Get-StreamSha256 $e.Open()) -ine $f.Sha) { Fail "$name : $($f.Rel) does not read back as written." }
        }
        $packed = [int64](($rz.Entries | ForEach-Object { $_.CompressedLength } | Measure-Object -Sum).Sum)
    } finally { $rz.Dispose() }
    if (Test-Path -LiteralPath $zp) { Remove-Item -LiteralPath $zp -Force }
    Move-Item -LiteralPath $part -Destination $zp
    $zsha = (Get-Sha256 $zp).ToLowerInvariant(); $zsize = (Get-Item -LiteralPath $zp).Length
    [IO.File]::WriteAllText("$zp.sha256", "$zsha  $name`n", (New-Object System.Text.UTF8Encoding($false)))
    $unpacked = [int64](($files | Measure-Object -Property Size -Sum).Sum)
    $pinned = @($files | Where-Object { $_.Pinned }).Count
    Info ("{0}: {1} files ({2} pinned, {3} licence texts), {4:N1} MiB unpacked, {5:N1} MiB packed ({6:N0} B zip), every file read back" -f $name, $files.Count, $pinned, ($files.Count - $pinned), ($unpacked / 1MB), ($packed / 1MB), $zsize)
    Info "  SHA-256 $zsha"
    if ($Machine) { M "repack|$name|files=$($files.Count)|pinned=$pinned|unpacked=$unpacked|zip=$zsize|sha256=$zsha" }
}
# repack-runtime: PushMPC-runtime-<vendor>-<Veyra version>.zip, laid out as the package root ($RuntimeFilesByVendor,
# $RuntimeDirsByVendor, the licence texts); pushmpc-parts.json at its root
function Invoke-RepackRuntime {
    if ($Gpu -notin @('NVIDIA', 'AMD')) { Fail 'repack-runtime needs -Gpu NVIDIA or -Gpu AMD.' }
    if (-not $RuntimePackage -or -not (Test-Path -LiteralPath $RuntimePackage -PathType Leaf)) { Fail 'repack-runtime needs -RuntimePackage <Veyra portable zip>.' }
    if (-not $OutDir) { Fail 'repack-runtime needs -OutDir <dir>.' }
    $pkg = $Packages[$Gpu]
    $pins = if ($Gpu -eq 'AMD') { $RuntimeFileHashesAmd } else { $RuntimeFileHashesNvidia }
    $files = $RuntimeFilesByVendor[$Gpu]; $dirs = $RuntimeDirsByVendor[$Gpu]
    $zipSha = Get-Sha256 $RuntimePackage
    $isPinned = $zipSha -ieq $pkg.Sha256
    if (-not $isPinned) { Warn "$(Split-Path $RuntimePackage -Leaf) is not the pinned $($pkg.Asset): every file is checked against its pin" }
    $name = "PushMPC-runtime-$($Gpu.ToLowerInvariant())-$($pkg.Tag.TrimStart('v')).zip"
    Step "Repacking PushMPC's $Gpu runtime subset into $name"
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $z = [IO.Compression.ZipFile]::OpenRead($RuntimePackage)
    try {
        $exe = $z.Entries | Where-Object { $_.FullName.Replace('\', '/') -match '(^|/)veyra_qml_ui\.exe$' } | Select-Object -First 1
        if (-not $exe) { Fail 'The runtime package has an unexpected layout (veyra_qml_ui.exe not found).' }
        $full = $exe.FullName.Replace('\', '/'); $prefix = $full.Substring(0, $full.Length - 'veyra_qml_ui.exe'.Length)
        $sel = @(); $seen = @{}
        foreach ($e in $z.Entries) {
            $p = $e.FullName.Replace('\', '/')
            if (-not $e.Name -or -not $p.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { continue }
            $rel = $p.Substring($prefix.Length).Replace('/', '\')
            $take = ($files -contains $rel); $notice = $false
            if (-not $take -and $RuntimeNotices -contains $rel) { $take = $true; $notice = $true }
            if (-not $take) { foreach ($d in $dirs) { if ($rel.StartsWith("$d\", [StringComparison]::OrdinalIgnoreCase)) { $take = $true } } }
            if (-not $take) { foreach ($d in $RuntimeNoticeDirs) { if ($rel.StartsWith("$d\", [StringComparison]::OrdinalIgnoreCase)) { $take = $true; $notice = $true } } }
            if (-not $take) { continue }
            $pin = ''; if ($pins.ContainsKey($rel)) { $pin = $pins[$rel]; $seen[$rel] = $true }
            $sel += [pscustomobject]@{ E = $e; Rel = $rel.Replace('\', '/'); Pin = $pin; Notice = $notice }
        }
        $missing = @($pins.Keys | Where-Object { -not $seen.ContainsKey($_) } | Sort-Object)
        $took = @{}; foreach ($s in $sel) { $took[$s.Rel] = $true }
        $missing += @($files | Where-Object { -not $pins.ContainsKey($_) -and -not $took.ContainsKey($_.Replace('\', '/')) })
        $source = [ordered]@{ asset = $pkg.Asset; url = $pkg.Url; sha256 = $zipSha.ToUpperInvariant(); pinnedPackage = $isPinned; vendor = $Gpu; subset = $pkg.Subset }
        Write-PartsZip $name $sel $missing '' $source
    } finally { $z.Dispose() }
}
# repack-pushflow: PushMPC-pushflow-<PushFPS version>.zip (Windows: the 20 pinned PushFlow files) and
# PushMPC-pushflow-models-<version>.zip (Linux / Mac: the two RIFE models pushflow-<role>.onnx, their .onnx.txt
# settings, models.json and RIFE's licence: setup.sh's and pmml-models.py's keep list). Both under one top folder, at
# <top>/runtime/experimental/pushflow/ as in PushFPS's zip, so the existing extractors (Add-PushFlow, setup.sh,
# pmml-models.py) find them as they find PushFPS's.
function Invoke-RepackPushFlow {
    if (-not $RuntimePackage -or -not (Test-Path -LiteralPath $RuntimePackage -PathType Leaf)) { Fail 'repack-pushflow needs -RuntimePackage <PushFPS win64 zip>.' }
    if (-not $OutDir) { Fail 'repack-pushflow needs -OutDir <dir>.' }
    if ($PushFlow.Asset -notmatch '^PushFPS-(.+)-win64\.zip$') { Fail "Unexpected PushFlow asset name $($PushFlow.Asset)." }
    $ver = $Matches[1]
    $zipSha = Get-Sha256 $RuntimePackage
    $isPinned = $zipSha -ieq $PushFlow.Sha256
    if (-not $isPinned) { Warn "$(Split-Path $RuntimePackage -Leaf) is not the pinned $($PushFlow.Asset): every file is checked against its pin" }
    $source = [ordered]@{ asset = $PushFlow.Asset; url = $PushFlow.Url; sha256 = $zipSha.ToUpperInvariant(); pinnedPackage = $isPinned }
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $z = [IO.Compression.ZipFile]::OpenRead($RuntimePackage)
    try {
        $all = @{}
        foreach ($e in $z.Entries) {
            $m = [regex]::Match($e.FullName.Replace('\', '/'), '(?i)(^|/)runtime/experimental/pushflow/(.+)$')
            if ($m.Success -and $e.Name) { $all[$m.Groups[2].Value.Replace('/', '\')] = $e }
        }
        # a model row missing from the pins fails in Write-PartsZip ("unpinned"), as every other file does
        $models = @('fast', 'quality' | ForEach-Object { "models\pushflow-$_.onnx", "models\pushflow-$_.onnx.txt" }) + 'models.json', 'licenses\RIFE_LICENSE.txt'
        foreach ($set in @(@{ Name = "PushMPC-pushflow-$ver.zip"; Keys = @($PushFlow.Files.Keys) }, @{ Name = "PushMPC-pushflow-models-$ver.zip"; Keys = $models })) {
            $root = "$($set.Name -replace '\.zip$', '')/"
            Step "Repacking PushFlow ($($set.Keys.Count) files) into $($set.Name)"
            $sel = @($set.Keys | Where-Object { $all.ContainsKey($_) } | ForEach-Object { [pscustomobject]@{ E = $all[$_]; Rel = "$($root)runtime/experimental/pushflow/$($_.Replace('\', '/'))"; Pin = $PushFlow.Files[$_]; Notice = $false } })
            $missing = @($set.Keys | Where-Object { -not $all.ContainsKey($_) })
            Write-PartsZip $set.Name $sel $missing $root $source
        }
    } finally { $z.Dispose() }
}
# The runtime component in $dest from the package: the subset, then the licence rule of PushFPS's installer:
#  - NVIDIA's files only as NVIDIA ships them: every NVIDIA file PushMPC needs must be an NVIDIA-signed original
#    (else the package is not the expected one: stop);
#  - an NVIDIA file that is not a signed original (a community-modified build) is an "experimental extra": left out
#    unless chosen (-ExperimentalExtras Yes, or yes when asked in a console);
#  - the package's licence texts (LICENSE, NOTICE, THIRD_PARTY_NOTICES, licenses\*) go with the files.
function Build-RuntimeComponent([string]$zip, [string]$dest, $pkg = $Runtime) {
    Step "Extracting PushMPC's subset of $($pkg.Asset)"
    Expand-RuntimeSubset $zip $dest
    foreach ($x in ($RuntimeFiles | Where-Object { $_ -like '*.dll' })) {
        if (-not (Test-NvidiaOriginal (Join-Path $dest $x))) { Fail "$x claims to be NVIDIA's but is not an NVIDIA-signed original: the package is not the expected one." }
    }
    $extras = @()
    foreach ($f in (Get-ChildItem $dest -Recurse -File -Include *.dll, *.exe)) {
        $rel = $f.FullName.Substring((Resolve-Path $dest).Path.TrimEnd('\').Length + 1)
        if ($RuntimeFiles -contains $rel) { continue }
        if (-not (Test-NvidiaOriginal $f.FullName)) { $extras += $rel }
    }
    $keep = $false
    if ($extras.Count) {
        if ($ExperimentalExtras -eq 'Yes') { $keep = $true }
        elseif ($ExperimentalExtras -eq 'Ask' -and -not [Console]::IsInputRedirected -and -not $DryRun) {
            Step "Optional: Veyra's experimental extras"
            foreach ($x in $extras) { Info "- $x (community-modified NVIDIA file: PushFPS's default DLSS 5 Neural Rendering slot, for RTX 20-40)" }
            Info 'They use NVIDIA files outside the terms NVIDIA licenses them under, so PushMPC leaves them out unless you choose them.'
            Info "Without them, DLSS 5 Neural Rendering uses NVIDIA's original runtime (RTX 50 only)."
            $keep = (Read-Host '    Install the experimental extras too? [y/N]') -match '^(y|yes|j|ja)$'
        }
    }
    foreach ($x in $extras) {
        if ($keep) { Info "Experimental extra kept by your choice: $x" } else { Remove-Item (Join-Path $dest $x) -Force; Info "Not installed: $x (install with -ExperimentalExtras Yes)" }
    }
    Get-ChildItem $dest -Recurse -Directory | Sort-Object FullName -Descending | Where-Object { -not (Get-ChildItem $_.FullName -Force) } | Remove-Item -Force
    Complete-Runtime $dest $pkg $(if ($keep -and $extras.Count) { $extras -join ';' } else { 'none' })
    Info 'Licences: the package''s licence texts are in the runtime folder (LICENSE, THIRD_PARTY_NOTICES.md, licenses\).'
}
# After the package's files (from the package or an existing install): the upstream overlays, the add-ons, the manifest
function Complete-Runtime([string]$dest, $pkg, [string]$extraNote) {
    $baseDlls = @(Get-RuntimeDlls $dest)   # the package's DLLs: required; what the add-ons below bring is optional
    [void](Add-UpstreamOverlay $dest)
    Add-FidelityFxSdk $dest; Add-XessSdk $dest; Add-ZludaVsrFile $dest; Add-DlssgPort $dest; Add-HelixSr $dest
    $pf = Add-PushFlow $dest
    Add-RifeRuntime $dest
    Write-RuntimeManifest $dest $pkg $extraNote $pf $baseDlls
}
# AMD FSR SDK 2.4.0's signed DLLs (runtime-pins.json "FidelityFX") over the package's 2.3.0 set (unlock Fsr4Int8; the self-test is
# the pin and AMD-signature check, recorded in SelfTest\Fsr4Int8). A failure keeps the package's set.
function Add-FidelityFxSdk([string]$dest) {
    $want = $FidelityFx
    if ($want -eq 'Auto') {
        $off = $env:PUSHMPC_DISABLE_FSR4INT8 -match '^(1|true|yes|on)$'
        try { if ((Get-ItemProperty "$PmKey\Unlocks" -Name Fsr4Int8 -ErrorAction Stop).Fsr4Int8 -eq 0) { $off = $true } } catch {}
        $want = if ($GpuVendor -eq 'AMD' -and -not $off) { 'Sdk240' } else { 'Package' }
        if ($GpuVendor -eq 'AMD' -and $off) { Info 'FSR SDK 2.4.0: switched off (unlock Fsr4Int8): the package''s FidelityFX 2.3.0 stays' }
    }
    if ($want -ne 'Sdk240') { return }
    $x = $pinsJson.FidelityFX
    if ($DryRun) { Dry "would replace runtime_local\amd\fidelityfx with AMD FSR SDK $($x.version)'s signed DLLs (pinned)"; return }
    Step 'AMD FSR SDK 2.4.0 (FSR 4.1 upscaling on RX 6000 / 7000 / 9000), from AMD''s repository, pinned'
    $err = Save-PinnedMembers (Get-PinnedRow $x $x.files) (Join-Path $dest 'runtime_local\amd\fidelityfx') (Join-Path $(if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }) "fidelityfx-v$($x.version)")
    Set-SelfTestRecord Fsr4Int8 "fidelityfx-v$($x.version)" (-not $err) $(if ($err) { $err } else { "AMD FSR SDK v$($x.version): upscaler 4.1.2.4555, frame generation 4.0.2.4555, loader 2.3.0.4555 (pinned, AMD-signed)" })
    if ($err) { Warn "FSR SDK 2.4.0 not installed ($err): the package's FidelityFX 2.3.0 stays" }
    else { $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + FidelityFX SDK 2.4.0" }
}
# Intel's XeSS DLLs (G10: XeSS SR, XeSS frame generation): fetched pinned and checked by xess-fetch.ps1; pushcore decides
# per GPU and driver by their self-tests. A failure leaves them out (XeSS then says "not installed"; everything else runs).
function Test-XessWanted {
    if ($Xess -eq 'No') { return $false }
    if ($Xess -eq 'Yes') { return $true }
    $off = 0
    foreach ($u in 'XessFg', 'XessSr') {
        $o = [Environment]::GetEnvironmentVariable("PUSHMPC_DISABLE_$($u.ToUpper())") -match '^(1|true|yes|on)$'
        try { if ((Get-ItemProperty "$PmKey\Unlocks" -Name $u -ErrorAction Stop).$u -eq 0) { $o = $true } } catch {}
        if ($o) { $off++ }
    }
    if ($off -ge 2) { return $false }
    if ($GpuVendor -eq 'Intel') { return $true }
    # no RTX (DLSS-G / VFG / RTX VSR) and no RX 6000+ (FSR 4.1 upscaling): XeSS is a candidate there, measured by Auto
    return (Get-GpuFamily (Get-GpuInfo)) -in @('GTX', 'RX 5000', 'Radeon', 'other')
}
function Add-XessSdk([string]$dest) {
    if (-not (Test-XessWanted)) { return }
    $fetch = Join-Path $PSScriptRoot 'xess-fetch.ps1'
    if (-not (Test-Path $fetch)) { Warn 'xess-fetch.ps1 is not next to the installer: Intel XeSS is left out'; return }
    if ($DryRun) { Dry "would add Intel's XeSS SDK 3.0.2 DLLs to runtime_local\intel\experimental (xess-fetch.ps1, about 100 MB)"; return }
    Step 'Intel XeSS (super resolution and frame generation; on Intel and on GPUs without a better method), from Intel''s repository, pinned'
    $cache = if ($PackageCache) { Join-Path $PackageCache 'xess-v3.0.2' } else { Join-Path $InstallDir 'download\xess-v3.0.2' }
    & $fetch -Dest (Join-Path $dest 'runtime_local\intel\experimental') -Cache $cache -Licenses (Join-Path $dest 'licenses\intel-xess')
    if ($LASTEXITCODE -ne 0) { Warn "Intel XeSS not installed (xess-fetch.ps1 exit $LASTEXITCODE): XeSS SR and XeSS frame generation stay off" }
    else { $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + Intel XeSS SDK 3.0.2" }
}
# G11: RTX Video Super Resolution on AMD RX 7000 / 9000 through ZLUDA (pushcore's unlock ZludaVsr): NVIDIA's nvngx_vsr.dll
# from NVIDIA's own wheel (pinned, as for NVIDIA cards) into runtime\zluda-vsr; ZLUDA itself is the RX 7000 NR worker's
# (runtime\amd-nr-rdna3\zluda). pushcore self-tests the route before it uses it (FSR until then). Off switch: Unlocks
# ZludaVsr = 0 / PUSHMPC_DISABLE_ZLUDAVSR=1 (then nothing is fetched).
function Add-ZludaVsrFile([string]$dest) {
    if ($GpuVendor -ne 'AMD') { return }
    $fam = Get-GpuFamily (Get-GpuInfo)
    if ($fam -notin 'RX 7000', 'RX 9000') { return }
    $off = $env:PUSHMPC_DISABLE_ZLUDAVSR -match '^(1|true|yes|on)$'
    try { if ((Get-ItemProperty "$PmKey\Unlocks" -Name ZludaVsr -ErrorAction Stop).ZludaVsr -eq 0) { $off = $true } } catch {}
    if ($off) { Info 'RTX VSR on AMD (ZLUDA): switched off (unlock ZludaVsr)'; return }
    $fetch = Join-Path $PSScriptRoot 'nvidia-vfx-fetch.ps1'
    if (-not (Test-Path $fetch)) { Warn 'nvidia-vfx-fetch.ps1 is not next to the installer: RTX VSR on AMD is not installed (FSR upscaling)'; return }
    if ($DryRun) { Dry "would fetch nvngx_vsr.dll from NVIDIA's wheel into runtime\zluda-vsr (RTX VSR on $fam through ZLUDA)"; return }
    Step "RTX Video Super Resolution on $fam (through ZLUDA): nvngx_vsr.dll from NVIDIA's PyPI wheel (pinned SHA-256)"
    $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
    & $fetch -Dest (Join-Path $dest 'runtime\zluda-vsr') -Cache $cache -Only 'nvngx_vsr.dll' -AcceptNvidiaLicense
    if ($LASTEXITCODE -ne 0) { Warn "RTX VSR on AMD not installed (nvidia-vfx-fetch.ps1 exit $LASTEXITCODE): FSR upscaling stays" }
    else { $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + nvngx_vsr (ZLUDA VSR)" }
}
# DLSS frame generation through the community port sdli1995/dlssg_for_sm86 on RTX 20 and GTX 16 (TU116 / TU117; unlock
# TuringDlssg) and on RTX 30 (unlock AmpereDlssg: next to DlssgTransfusion, pushcore picks one per open from what it
# measured; also FG Lite): the port's own files from its GitHub release (Save-PinnedMembers), into
# runtime\experimental\community\dlssg-sm75 (pins, version, folder: scripts\dlssg-port-pin.json), where pushcore looks for it; it runs on
# the runtime package's dlssg-lite DLSS-G runtime. pushcore's first DLSS-G open on the port is the
# self-test; a failure falls back to the next method. Off: -ExperimentalExtras No, PUSHMPC_DISABLE_TURINGDLSSG=1 /
# PUSHMPC_DISABLE_AMPEREDLSSG=1, or HKCU\Software\PushMPC\Unlocks TuringDlssg / AmpereDlssg = 0.
function Add-DlssgPort([string]$dest) {
    if ($GpuVendor -ne 'NVIDIA') { return }
    # RTX 20, the GTX 16 chips (TU116 / TU117: the same Turing instruction set; pushcore's self-test decides) and RTX 30
    $gi = Get-GpuInfo
    $fam = Get-GpuFamily $gi
    $tu11x = ($gi.Device -ge 0x2180 -and $gi.Device -le 0x21DF) -or ($gi.Device -ge 0x1F80 -and $gi.Device -le 0x1FBF)
    if ($fam -ne 'RTX 20' -and $fam -ne 'RTX 30' -and -not $tu11x) { return }
    $unlock = if ($fam -eq 'RTX 30') { 'AmpereDlssg' } else { 'TuringDlssg' }
    $off = $ExperimentalExtras -eq 'No' -or [Environment]::GetEnvironmentVariable("PUSHMPC_DISABLE_$($unlock.ToUpperInvariant())") -match '^(1|true|yes|on)$'
    try { if ((Get-ItemProperty "$PmKey\Unlocks" -Name $unlock -ErrorAction Stop).$unlock -eq 0) { $off = $true } } catch {}
    if ($off) { Info "DLSS-G port: switched off (unlock $unlock or -ExperimentalExtras No)"; return }
    $pinFile = Join-Path $PSScriptRoot 'dlssg-port-pin.json'
    if (-not (Test-Path $pinFile)) { Warn 'dlssg-port-pin.json is not next to the installer: no DLSS-G on this card'; return }
    $pin = Get-Content -LiteralPath $pinFile -Raw | ConvertFrom-Json
    $port = "community port $($pin.repo) $($pin.version)"
    $exp = Join-Path $dest 'runtime\experimental'
    $target = Join-Path $exp ($pin.folder -replace '/', '\')
    if ($DryRun) { Dry "would add the $port (pinned) in $target"; return }
    # the port runs on the runtime package's dlssg-lite DLSS-G runtime (checked against the pin table above; pushcore checks the same row)
    $rt = Join-Path $exp ($pin.runtime.path -replace '/', '\')
    if (-not (Test-Path -LiteralPath $rt)) { Warn "The $port is not installed: it needs the DLSS-G runtime $($pin.runtime.version) in $rt, which this runtime package lacks"; return }
    Step "DLSS frame generation for RTX 20 / GTX 16 / RTX 30 ($port), from its GitHub release, pinned"
    $cache = Join-Path $(if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }) "dlssg-port-$($pin.version)"
    $row = @{ Url = $pin.zip.url; Pin = "$($pin.zip.sha256) $($pin.zip.size)"; Members = @{} }   # the port's own files (the pin's backend, kernels, texts)
    foreach ($f in @($pin.backend, $pin.kernels) + @($pin.texts)) { $row.Members[$f.path] = "$($f.sha256) $($f.size)" }
    $err = Save-PinnedMembers $row $target $cache
    if ($err) { Warn "Community DLSS-G port not installed ($err): the other frame generation methods stay" }
    else {
        Info 'The community DLSS-G port turns on after a self-test on your card (during the first videos with DLSS-G)'
        $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + community DLSS-G port $($pin.version)"
    }
}
# HelixSR 3.4.1 (community, HelixSR Freeware License: free use; PushMPC does not redistribute it, Setup fetches the official
# release on this PC, its pinned files only: runtime-pins.json HelixSR) into runtime_local\community\helixsr:
#   its frame generation (2x-6x) on GPUs without DLSS-G / VFG (GTX, Radeon, Intel; unlock HelixFg);
#   HLX FSR 4 (AMD's FSR 4 network as compute shaders) as the FSR upscaler on RX 5000 (Full) and GTX (Lite; unlock HlxFsr4).
# pushcore runs each only after its self-test on the card; a failure falls back (FSR FG / PushFlow; AMD's FSR 3.1).
# Off: -ExperimentalExtras No, PUSHMPC_DISABLE_HELIXFG=1 / PUSHMPC_DISABLE_HLXFSR4=1, or HKCU\Software\PushMPC\Unlocks HelixFg / HlxFsr4 = 0.
# RIFE (Veyra's DirectML RIFE, SDR, 2X / 3X): the engine looks for DirectML.dll + onnxruntime.dll and the models only in
# <userData>\components\rife and <appRoot>\runtime\rife (RifeDmlBackend.cpp); no Veyra package ships them (Veyra's own UI downloads
# them, RifeDownload.cpp). PushMPC fills runtime\rife: the runtime's own ONNX Runtime 1.24.4 + DirectML 1.15.4 trio (AMD package:
# runtime\amd-vfg; NVIDIA package: runtime\vfg-dml; both checked against their pins on extraction), and the two models Veyra uses
# from vs-mlrt's external-models release (archive and model SHA-256 = RifeDownload.cpp's pins): 2X rife_v4.26, 3X rife_v4.22_lite.
# Unpacked (LZMA 7z) by, in order: Windows' tar.exe (bsdtar, as Veyra does; reads 7z only where it was built with liblzma: this
# Windows 11 build's does; older Windows 10 / Server 2022 / Windows 11 builds are believed not to), an installed 7-Zip, else the official 7-Zip console extractor 7zr.exe
# (the 7-Zip project's GitHub release, which 7-zip.org links; pinned below, SHA-256 checked before it runs), fetched into the
# installer's staging folder, used only here and deleted afterwards; 7-Zip is never installed. PUSHMPC_RIFE_UNPACK=tar|7zip|7zr
# forces that one tool (tests and CI). A failure leaves RIFE unavailable; nothing else changes.
$SevenZr = @{ Url = 'https://github.com/ip7z/7zip/releases/download/26.06/7zr.exe'   # its banner: "7-Zip (r) 26.06 (x86)", 2026-11-06
              Pin = 'E80DB2DAD715A6C5ADABE292D31ED54E11F4E9B99CA349827B50573B175891BC 600064' }
$script:SevenZrDir = ''
$RifeModels = @(
    @{ File = 'rife_v4.26.onnx'; Asset = 'rife_v4.26.7z'; Member = 'rife_v2/rife_v4.26.onnx'
       Url = 'https://github.com/AmusementClub/vs-mlrt/releases/download/external-models/rife_v4.26.7z'
       Sha256 = 'DFDABD84A2A3DB773F87604B8CC255E94A6A72F13550D910CCD3B4EE2606CD4F'   # 19,591,599 B
       Pin = 'AF25762DFEC02A4BBB949DECEA63988B01FA56C46C0FF9DC66AC8E2F12CBB661 22748049' }
    @{ File = 'rife_v4.22_lite.onnx'; Asset = 'rife_v4.22_lite.7z'; Member = 'rife_v2/rife_v4.22_lite.onnx'
       Url = 'https://github.com/AmusementClub/vs-mlrt/releases/download/external-models/rife_v4.22_lite.7z'
       Sha256 = 'E7C3872FD217663911F0B89A5940BDC314F5A061FD5FA8639FD1674D31D2F1CF'   # 16,745,789 B
       Pin = '2A1ECA144923E6F5D9B10C07F8355883361AE378D67539E50BBA1616EFFAA0CC 19539632' }
)
$RifeDlls = @('DirectML.dll', 'onnxruntime.dll', 'onnxruntime_providers_shared.dll')
# The trio's sources in order: Veyra's ONNX Runtime 1.24.4 + DirectML 1.15.4 (pins: runtime-pins.json = Veyra's
# RifeDownload.cpp manifest). The runtime always ships Veyra's pinned files (the updater keeps it matched to the core), so
# there is no other source. The first source whose pinned files all match is used; the files it copies are those.
$RifeDllSources = @(@{ Dir = 'runtime\amd-vfg'; Vendor = 'AMD' }, @{ Dir = 'runtime\vfg-dml'; Vendor = 'NVIDIA' })
function Get-RifeDllSource([string]$dest) {
    foreach ($r in $RifeDllSources) {
        $pins = @{}; foreach ($n in $RifeDlls) { $p = $RuntimePins[$r.Vendor]["$($r.Dir)\$n"]; if ($p) { $pins[$n] = $p } }
        if ($pins.Count -ge 2 -and -not @($pins.Keys | Where-Object { -not (Test-PinnedFile (Join-Path (Join-Path $dest $r.Dir) $_) $pins[$_]) }).Count) { return @{ Dir = $r.Dir; Files = @($pins.Keys) } }
    }
    return $null
}
function Get-SevenZr {
    # the pinned official 7zr.exe in a private staging folder (fetched once per run; Remove-SevenZr deletes it); '' when unavailable
    if (-not $script:SevenZrDir) { $script:SevenZrDir = Join-Path $InstallDir ('staging\7zr-' + [guid]::NewGuid().ToString('N')) }
    $e = Join-Path $script:SevenZrDir '7zr.exe'
    if (Test-PinnedFile $e $SevenZr.Pin) { return $e }
    Step 'Downloading 7-Zip''s console extractor 7zr.exe to unpack the RIFE models (official release, pinned; removed afterwards)'
    $err = Save-PinnedUrl $SevenZr.Url $SevenZr.Pin $e
    if ($err) { Warn "7zr.exe: $err; not run"; return '' }
    return $e
}
function Remove-SevenZr {
    if ($script:SevenZrDir) { Remove-Item $script:SevenZrDir -Recurse -Force -ErrorAction SilentlyContinue; $script:SevenZrDir = '' }
}
function Expand-RifeModel($m, [string]$arc, [string]$out) {
    $x = Join-Path $InstallDir ('staging\rife-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Force $x | Out-Null
    try {
        $ErrorActionPreference = 'Continue'   # Windows PowerShell 5.1 turns a native tool's stderr into a terminating error
        $force = "$env:PUSHMPC_RIFE_UNPACK".Trim().ToLowerInvariant()   # tar | 7zip | 7zr: only that tool (tests, CI)
        $f = Join-Path $x $m.Member.Replace('/', '\')
        if (-not $force -or $force -eq 'tar') {
            try { & (Join-Path $env:SystemRoot 'System32\tar.exe') -xf $arc -C $x $m.Member 2>&1 | Out-Null } catch { }
        }
        if (-not (Test-Path $f) -and (-not $force -or $force -eq '7zip')) {
            $sz = @("$env:ProgramFiles\7-Zip\7z.exe", "${env:ProgramFiles(x86)}\7-Zip\7z.exe") | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
            if ($sz) { try { & $sz x -y "-o$x" $arc $m.Member 2>&1 | Out-Null } catch { } }   # no -bso/-bsp: 7-Zip 9.20 lacks them
        }
        if (-not (Test-Path $f) -and (-not $force -or $force -eq '7zr')) {
            $zr = Get-SevenZr
            if ($zr) { try { & $zr x -y -bso0 -bsp0 "-o$x" $arc $m.Member 2>&1 | Out-Null } catch { } }
        }
        $ErrorActionPreference = 'Stop'
        if (-not (Test-PinnedFile $f $m.Pin)) { return $false }
        New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
        Move-Item $f $out -Force
        return $true
    } finally { $ErrorActionPreference = 'Stop'; Remove-Item $x -Recurse -Force -ErrorAction SilentlyContinue }
}
function Add-RifeRuntime([string]$dest) {
    $target = Join-Path $dest 'runtime\rife'
    if ($DryRun) { Dry "would fill runtime\rife: ONNX Runtime + DirectML from the runtime's own pair, $(@($RifeModels | ForEach-Object { $_.File }) -join ' + ') from vs-mlrt's release (pinned)"; return }
    $src = Get-RifeDllSource $dest
    if (-not $src) { Warn 'RIFE: the runtime has no pinned ONNX Runtime + DirectML pair; RIFE stays unavailable'; return }
    foreach ($n in $src.Files) { Copy-Existing (Join-Path (Join-Path $dest $src.Dir) $n) (Join-Path $target $n) }
    $cache = if ($PackageCache) { Join-Path $PackageCache 'rife-models' } else { Join-Path $InstallDir 'download\rife-models' }
    $prev = Join-Path $InstallDir 'runtime\runtime\rife'
    $ok = 0
    try { foreach ($m in $RifeModels) {
        $out = Join-Path $target $m.File
        $old = Join-Path $prev $m.File
        if ((Test-Path $old) -and (Test-PinnedFile $old $m.Pin)) { Copy-Item $old $out -Force; $ok++; continue }   # repair / update: the installed copy
        $arc = Join-Path $cache $m.Asset
        if (-not (Test-PinnedFile $arc $m.Sha256)) { Step "Downloading the RIFE model $($m.Asset) (vs-mlrt's release, pinned)" }
        $err = Save-PinnedUrl $m.Url $m.Sha256 $arc
        if ($err) { Warn "RIFE model: $err"; continue }
        if (Expand-RifeModel $m $arc $out) { $ok++ } else { Warn "$($m.Asset): $($m.File) could not be unpacked or does not match its pin" }
    } } finally { Remove-SevenZr }
    if ($ok -eq $RifeModels.Count) { Info "RIFE: runtime\rife ready (ONNX Runtime + DirectML from $($src.Dir); RIFE 4.26 for 2X, 4.22 lite for 3X)" }
    else { Warn "RIFE: $ok of $($RifeModels.Count) models in place; RIFE stays unavailable for the missing multiplier until the runtime is built again (its next update)" }
}
function Add-HelixSr([string]$dest) {
    if ($ExperimentalExtras -eq 'No') { return }
    $gi = Get-GpuInfo
    $fam = Get-GpuFamily $gi
    $isOff = { param($u) ([Environment]::GetEnvironmentVariable("PUSHMPC_DISABLE_$($u.ToUpperInvariant())") -match '^(1|true|yes|on)$') -or
                         ($(try { (Get-ItemProperty "$PmKey\Unlocks" -Name $u -ErrorAction Stop).$u -eq 0 } catch { $false })) }
    $parts = @()
    if ($fam -in 'GTX', 'RX 9000', 'RX 7000', 'RX 6000', 'RX 5000', 'Radeon', 'Intel', 'other' -and -not (& $isOff 'HelixFg')) { $parts += 'Fg' }
    if (-not (& $isOff 'HlxFsr4')) { if ($fam -eq 'RX 5000') { $parts += 'Fsr4Full' } elseif ($fam -eq 'GTX') { $parts += 'Fsr4Lite' } }
    if (-not $parts.Count) { return }
    $h = $pinsJson.HelixSR
    $target = Join-Path $dest 'runtime_local\community\helixsr'
    $loader = Join-Path $dest 'runtime_local\amd\fidelityfx\amd_fidelityfx_loader_dx12.dll'   # goes next to each HLX FSR 4 DLL
    if ($DryRun) { Dry "would add HelixSR $($h.version) ($($parts -join ', '); pinned) in $target"; return }
    if (@($parts -match '^Fsr4').Count -and -not (Test-Path -LiteralPath $loader)) { Warn "HelixSR not installed (HLX FSR 4 needs AMD's FidelityFX loader, $loader): the other methods stay"; return }
    Step "HelixSR $($h.version) ($($parts -join ', ')), community work, from its GitHub release, pinned"
    $err = Save-PinnedMembers (Get-PinnedRow $h @(@('Common') + $parts | ForEach-Object { $h.parts.$_ })) $target (Join-Path $(if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }) "helixsr-$($h.version)")
    foreach ($d in @('fsr4-full', 'fsr4' | Where-Object { -not $err -and (Test-Path -LiteralPath (Join-Path $target $_)) })) {   # the loader follows the runtime's copy
        $to = Join-Path $target "$d\amd_fidelityfx_loader_dx12.dll"
        if (-not (Test-PinnedFile $to (Get-Sha256 $loader))) { try { Copy-Item -LiteralPath $loader $to -Force -ErrorAction Stop } catch { $err = "AMD's loader could not be placed in $d" } }
    }
    if ($err) { Warn "HelixSR not installed ($err): the other methods stay" }
    else {
        Info 'HelixSR turns on after a self-test on your card (during the first videos that use it)'
        $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + HelixSR $($h.version)"
    }
}
function Get-RuntimeDlls([string]$dir) {
    if (-not (Test-Path -LiteralPath $dir)) { return @() }
    $root = (Resolve-Path -LiteralPath $dir).Path.TrimEnd('\')
    @(Get-ChildItem -LiteralPath $root -Recurse -File -Filter *.dll | ForEach-Object { $_.FullName.Substring($root.Length + 1) })
}
# The runtime manifest's two lists for the updater's drop rule (|-separated relative paths):
#  optional = the DLLs the add-ons brought (present now, not in the package's set $Base): an add-on whose download fails or
#             that this PC skips may be missing from a later runtime, so the updater never counts such a DLL as dropped;
#  vendor-only = the package's DLLs that are not in every vendor's file list ($Common): the updater exempts them only when
#             the new runtime names another GPU vendor (a vendor change swaps them on purpose); same vendor -> still guarded;
#  removed  = DLLs of the previous release's runtime manifest ($Prev, a Read-Manifest result) that the new runtime does not
#             have and that neither marks optional (nor vendor-only when $Prev is another vendor's), plus this release's
#             deliberate drops ($Dropped = $RuntimeRemovedDlls) that are absent now: dropped on purpose (a required file that is
#             missing fails the packaging).
# The DLLs every vendor's runtime has (FFmpeg, the VC++ runtime, FidelityFX).
function Get-CommonRuntimeDlls([hashtable]$ByVendor) {
    $common = $null
    foreach ($list in $ByVendor.Values) {
        $d = @($list | Where-Object { $_ -like '*.dll' })
        $common = if ($null -eq $common) { $d } else { @($common | Where-Object { $d -contains $_ }) }
    }
    @($common)
}
function Get-RuntimeManifestLists([string[]]$Now, [string[]]$Base, $Prev, [string[]]$Common, [string]$Vendor, [string[]]$Dropped) {
    $optional = @($Now | Where-Object { $Base -notcontains $_ } | Sort-Object)
    $vendorOnly = @($Now | Where-Object { $Base -contains $_ -and $Common -notcontains $_ } | Sort-Object)
    $removed = @()
    if ($Prev) {
        $prevOpt = @(if ($Prev.kv['optional']) { $Prev.kv['optional'].Split('|') })
        $prevVendor = if ($Prev.kv['vendor']) { $Prev.kv['vendor'] } else { 'NVIDIA' }
        $otherVendor = $Vendor -and $prevVendor -ne $Vendor
        foreach ($f in $Prev.files) {
            $r = $f.Rel
            if ($r -notlike '*.dll' -or $Now -contains $r -or $prevOpt -contains $r -or $optional -contains $r) { continue }
            if ($otherVendor -and $Common -notcontains $r) { continue }   # the other vendor's own DLLs: the updater's vendor rule
            $removed += $r
        }
    }
    foreach ($r in @($Dropped)) { if ($r -and $Now -notcontains $r -and $removed -notcontains $r) { $removed += $r } }
    [pscustomobject]@{ Optional = ($optional -join '|'); VendorOnly = ($vendorOnly -join '|'); Removed = (@($removed | Sort-Object) -join '|') }
}
function Write-RuntimeManifest([string]$dest, $pkg, [string]$extraNote, [string]$pushflow, [string[]]$baseDlls) {
    $src = if ($script:RuntimeSource) { $script:RuntimeSource } else { $pkg.Asset }
    $pfNote = if ($pushflow) { $pushflow } else { 'not installed' }
    $prev = $null
    if ($PreviousRuntimeManifest) {
        $pd = if (Test-Path -LiteralPath $PreviousRuntimeManifest -PathType Leaf) { Split-Path -Parent $PreviousRuntimeManifest } else { $PreviousRuntimeManifest }
        $prev = Read-Manifest $pd
        if (-not $prev) { Fail "-PreviousRuntimeManifest: no manifest.txt in $pd" }
    }
    $lists = Get-RuntimeManifestLists -Now @(Get-RuntimeDlls $dest) -Base $baseDlls -Prev $prev -Common (Get-CommonRuntimeDlls $RuntimeFilesByVendor) -Vendor $pkg.Vendor -Dropped $RuntimeRemovedDlls
    Write-Manifest $dest @{ component = 'runtime'; version = $pkg.Version; vendor = $pkg.Vendor; subset = $Runtime.Subset; package = $pkg.Asset; 'package-url' = $pkg.Url
                            'package-sha256' = $pkg.Sha256; extras = $extraNote; source = $src; pushflow = $pfNote; overlay = (Get-OverlayPins $dest)
                            optional = $lists.Optional; 'vendor-only' = $lists.VendorOnly; removed = $lists.Removed
                            licence = 'LICENSE, THIRD_PARTY_NOTICES.md and licenses\ in this folder (NVIDIA components: licenses\nvidia-*; PushFlow: runtime\experimental\pushflow\licenses)' }
}
# Is the runtime in $dir this release's package with this installer's file list and the pins file's upstream overlays (manifest
# overlay=)? -Package: the package part only (the overlays are then a small fetch, Prepare-Runtime).
function Test-RuntimeCurrent([string]$dir, $pkg = $Runtime, [switch]$Package) {
    $m = Read-Manifest $dir
    if (-not $m) { return $false }
    if ($m.kv['version'] -ne $pkg.Version -or $m.kv['package-sha256'] -ne $pkg.Sha256 -or $m.kv['subset'] -ne $Runtime.Subset) { return $false }
    if ((Test-XessWanted) -and -not (Test-Path -LiteralPath (Join-Path $dir 'runtime_local\intel\experimental\libxess.dll'))) { return $false }   # XeSS added later
    if (-not $Package -and "$($m.kv['overlay'])" -ne (Get-OverlayPins)) { return $false }
    return -not (Test-ComponentFiles $dir)
}
# the installed runtime's vendor= (NVIDIA or AMD), '' when there is none
function Get-InstalledRuntimeVendor {
    $m = Read-Manifest (Join-Path $InstallDir 'runtime')
    if ($m -and $m.kv['vendor'] -in @('NVIDIA', 'AMD')) { return $m.kv['vendor'] }
    return ''
}
# Before a runtime swap (update, the updater's prepare-runtime): a choices record without a vendor gets the installed runtime's
# vendor written into state.json, so a later Repair on the new runtime knows the choices were made for the other card.
function Set-ChoicesVendor {
    if ($DryRun -or -not (Test-Path (Join-Path $InstallDir 'state.json'))) { return }
    try {   # never stops an update: without the stamp a later Repair only keeps the earlier choices
        $state = Read-State
        $c = Get-StateValue $state 'choices'
        if (-not $c -or $c.PSObject.Properties['vendor']) { return }
        $v = Get-InstalledRuntimeVendor
        if (-not $v) { return }
        $c | Add-Member -NotePropertyName vendor -NotePropertyValue $v -Force
        Write-State $state
        Info "earlier choices: recorded as made for the $v runtime"
    } catch { Info "earlier choices: the vendor could not be recorded ($($_.Exception.Message))" }
}
# A repair or update (quiet ones too) keeps what the first install chose and downloads only what it had: an optional
# download the caller left at Auto follows the recorded choice (state "choices", written by every install).
function Use-EarlierChoices($state) {
    $c = Get-StateValue $state 'choices'
    if (-not $c) { return }
    # choices made for the other vendor's card (FSR SDK offer, PushFlow runtime) are made again for this card, as on a fresh install
    # a record saved before choices had a vendor counts as made for the installed runtime's vendor (Set-ChoicesVendor stamps it
    # before an update swaps the runtime, so an updater-first swap followed by a Repair still makes them again)
    $was = if ($c.PSObject.Properties['vendor']) { "$($c.vendor)" } else { Get-InstalledRuntimeVendor }
    $again = [bool]($GpuVendorChange -or ($was -and $was -ne $GpuVendor))
    if ($again) { Info "graphics card changed: the FSR SDK and PushFlow runtime choices are made again for this PC's graphics card ($GpuVendor runtime package)" }
    # PushFlow's runtime: kept (and fetched again after a failed download) when the first install chose it for this card
    if (-not $again -and $Pmml -eq 'Auto' -and $c.pmml -ne 'Yes' -and -not (Get-StateValue $state 'pmmlInstalled')) { $script:Pmml = 'No'; Info 'PushFlow runtime: this install did not have it, so a repair or update does not download it (-Pmml Yes adds it)' }
    if (-not $again -and $FidelityFx -eq 'Auto' -and $c.fsr -eq 'Package') { $script:FidelityFx = 'Package' }
    if ($PlexSwap -eq 'Auto' -and $c.plex -eq 'No') { $script:PlexSwap = 'No' }
    if ($MpvBuild -eq 'Auto' -and $c.PSObject.Properties['mpvbuild'] -and $c.mpvbuild -eq 'No') { $script:MpvBuild = 'No' }
    if ($LibmpvSwap -eq 'Auto' -and $c.PSObject.Properties['libmpv'] -and $c.libmpv -eq 'No') { $script:LibmpvSwap = 'No' }
}
function Save-Choices($state) {
    $fsr = if ($FidelityFx -eq 'Package' -or $GpuVendor -ne 'AMD') { 'Package' } else { 'Auto' }
    $gi = Get-GpuInfo
    $pm = if ($Pmml -ne 'No' -and @(Get-PmmlEps (Get-GpuFamily $gi) $gi).Count) { 'Yes' } else { 'No' }
    Set-StateValue $state 'choices' ([pscustomobject][ordered]@{ vendor = $GpuVendor; pmml = $pm; fsr = $fsr; plex = $(if ($PlexSwap -eq 'No') { 'No' } else { 'Yes' })
        mpvbuild = $(if ($MpvBuild -eq 'No') { 'No' } else { 'Yes' }); libmpv = $(if ($LibmpvSwap -eq 'No') { 'No' } else { 'Yes' }) })
}
# The runtime for install/update: the installed one when current (returned as is: nothing to do), else the staged copy when
# current, else into staging\runtime-<version>: a runtime of this package already here (installed, then staged) with the upstream
# overlays it lacks laid over a copy (a failed fetch: one warning, that runtime as it is), else an existing PushFPS / Veyra
# install's files or the package (cache, own download folder, or Veyra's release), completed by Complete-Runtime.
function Prepare-Runtime($pkg = $Runtime) {
    $dest = Join-Path $InstallDir "staging\runtime-$($pkg.Version)"
    foreach ($base in @((Join-Path $InstallDir 'runtime'), (Join-Path $StageDir 'runtime'))) {
        if (-not (Test-RuntimeCurrent $base $pkg -Package)) { continue }
        if (Test-RuntimeCurrent $base $pkg) { Info "Runtime: $base"; return $base }
        Step "Runtime: $base with the upstream overlays"
        if ((Add-UpstreamOverlay $base -FetchOnly) -or $DryRun) { return $(if ($DryRun) { $null } else { $base }) }   # first into the cache: a failed fetch (warned) copies nothing, the package's copy stays
        if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
        $root = (Resolve-Path $base).Path.TrimEnd('\')
        foreach ($f in (Get-ChildItem $root -Recurse -File | Where-Object { $_.FullName -ne "$root\manifest.txt" })) { Copy-Existing $f.FullName (Join-Path $dest $f.FullName.Substring($root.Length + 1)) }
        [void](Add-UpstreamOverlay $dest)   # from the cache
        $kv = (Read-Manifest $base).kv; $kv['overlay'] = Get-OverlayPins $dest
        Write-Manifest $dest $kv   # a new file: manifest.txt is never a link into $base
        return $dest
    }
    if (-not $DryRun) { if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }; New-Item -ItemType Directory -Force $dest | Out-Null }
    # an existing PushFPS / Veyra install with the pinned files first (no download), else the package
    if (Get-ExistingRuntime $dest $pkg) {
        if ($DryRun) { Add-PushFlow $dest | Out-Null; return $null }
        Complete-Runtime $dest $pkg 'none (from an existing install)'
        return $dest
    }
    $zip = Get-RuntimePackage $pkg
    if (-not $zip) { Add-PushFlow $dest | Out-Null; return $null }   # dry run without the package
    if ($DryRun) { Dry "would extract the runtime subset ($($RuntimeFiles.Count) files + licence texts) into $dest"; return $null }
    if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
    New-Item -ItemType Directory -Force $dest | Out-Null
    Build-RuntimeComponent $zip $dest $pkg
    return $dest
}

# ------------------------------------------------------------------------------------------------ plan (for Setup and the updater)
# The runtime package a release manifest names for this GPU vendor (schema 3: one runtime entry per vendor; schema 2:
# one entry). Returns the package hashtable Prepare-Runtime takes, or $null when the manifest has no runtime.
function Get-ReleaseRuntime($rel) {
    $rts = @($rel.components | Where-Object { $_.name -eq 'runtime' })
    $c = $rts | Where-Object { $_.vendor -and $_.vendor -eq $GpuVendor } | Select-Object -First 1
    if (-not $c) { $c = $rts | Where-Object { -not $_.vendor } | Select-Object -First 1 }
    if (-not $c) { return $null }
    if ($c.format -ne 'veyra-package' -or $c.url -notmatch '^https://github\.com/[^/]+/[^/]+/releases/download/') {
        Fail 'The release manifest''s runtime is not a Veyra package reference (format veyra-package, a GitHub release URL): refused.'
    }
    if ($c.subset -and $c.subset -ne $Runtime.Subset) { Warn "The release's runtime file list (subset $($c.subset)) differs from this installer's ($($Runtime.Subset)): this installer's list is used." }
    return @{ Version = $c.version; Vendor = $GpuVendor; Asset = $(if ($c.asset) { $c.asset } else { Split-Path $c.url -Leaf }); Url = $c.url; Sha256 = $c.sha256 }
}
# An existing PushFPS / Veyra install with every pinned runtime file (package or overlay pin; checked, nothing copied), or ''
function Find-ExistingRuntimeDir {
    if ($NoExisting) { return '' }
    foreach ($dir in (Find-ExistingInstalls)) {
        if (-not @($RuntimeFiles | Where-Object { -not (Test-RuntimeFile $dir $_) }).Count) { return $dir }
        Info "Existing install $dir : not the pinned runtime files (not used)"
    }
    return ''
}
# Where PushFlow would come from: existing | zip | download
function Find-PushFlowSource {
    if (-not $NoExisting) {
        foreach ($dir in (Find-ExistingInstalls)) {
            $src = Join-Path $dir $PushFlow.Rel
            if (-not (Test-Path $src)) { continue }
            $all = $true
            foreach ($k in $PushFlow.Files.Keys) { if (-not (Test-PinnedFile (Join-Path $src $k) $PushFlow.Files[$k])) { $all = $false; break } }
            if ($all) { return 'existing' }
        }
    }
    if ($PackageCache -and @(Get-ChildItem $PackageCache -Filter 'PushFPS-*-win64.zip' -ErrorAction SilentlyContinue).Count) { return 'zip' }
    if (Test-Path (Join-Path $InstallDir "download\$($PushFlow.Asset)")) { return 'zip' }
    return 'download'
}

# ------------------------------------------------------------------------------------------------ code signing hook
# PUSHMPC_CODESIGN = a command line with {file}, e.g.
#   "C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\signtool.exe" sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 /a "{file}"
# Unset: nothing is signed (PushMPC's binaries are unsigned today; SmartScreen warns on the first run of Setup).
# Binaries are signed before their component manifest is written (the manifest holds their SHA-256).
function Invoke-CodeSign([string[]]$files) {
    if (-not $env:PUSHMPC_CODESIGN) { Info "Code signing: not configured (PUSHMPC_CODESIGN unset), $($files.Count) file(s) stay unsigned"; return }
    foreach ($f in $files) {
        $cmd = $env:PUSHMPC_CODESIGN.Replace('{file}', $f)
        Info "Signing $(Split-Path $f -Leaf)"
        & cmd.exe /d /c $cmd
        if ($LASTEXITCODE -ne 0) { Fail "Code signing failed for $f (exit $LASTEXITCODE)" }
    }
}
# release.json.sig: base64 RSA-SHA256 (PKCS#1 v1.5) over the file bytes. Key: -SigningKey <xml file>, else the
# PUSHMPC_SIGNING_KEY environment variable (the XML text; GitHub secret), else <repo>\deps\signing\release-private.xml.
function Get-SigningKeyXml {
    if ($SigningKey) { return [IO.File]::ReadAllText($SigningKey) }
    if ($env:PUSHMPC_SIGNING_KEY) { return $env:PUSHMPC_SIGNING_KEY }
    $p = Join-Path $repo 'deps\signing\release-private.xml'
    if (Test-Path $p) { return [IO.File]::ReadAllText($p) }
    return ''
}

# ------------------------------------------------------------------------------------------------ stage (build the components)
function Test-CoreNvof([string]$dll) {
    $t = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($dll))
    return $t.IndexOf('NvOFAPICreateInstanceD3D12', [StringComparison]::Ordinal) -ge 0
}
# the "PushCoreFeatures" value of pushcore.dll's version resource (cores built since 0.6.0 RC2: "nvof" or "no-nvof"), or ''
function Get-CoreFeatures([string]$dll) {
    $b = [IO.File]::ReadAllBytes($dll)
    $u = [Text.Encoding]::Unicode.GetString($b)
    $m = [regex]::Match($u, 'PushCoreFeatures\x00+([a-z0-9,\-]+)')
    if ($m.Success) { return $m.Groups[1].Value }
    return ''
}
function Invoke-Stage {
    $build = $env:PUSHMPC_BUILD_DIR
    if (-not $build) { $build = Join-Path $repo 'build' }
    if (-not $FilterBin) { $script:FilterBin = Join-Path $repo 'filter\build\bin' }
    if (-not $CoreDll) { $script:CoreDll = Join-Path $build 'pushmpc\pushcore.dll' }
    if (-not $ShaderDir) { $script:ShaderDir = Join-Path $build 'shaders' }
    foreach ($p in @((Join-Path $FilterBin 'PushMpcFilter.ax'), (Join-Path $FilterBin 'PushMpcExit.dll'), $CoreDll, $ShaderDir)) { if (-not (Test-Path $p)) { Fail "Build output missing: $p" } }
    $verHeader = Join-Path $repo 'filter\src\version.h'
    $filterVersion = ([regex]::Match([IO.File]::ReadAllText($verHeader), 'PUSHMPC_VERSION_STR "([^"]+)"')).Groups[1].Value
    # the engine the core is built against (pushcore.dll's version resource): x.y.z and "Veyra x.y.z with PushMPC changes"
    $engineVer = (Get-Item $CoreDll).VersionInfo.ProductVersion
    $engineName = "Veyra $engineVer with PushMPC changes"
    Step "Staging PushMPC $filterVersion into $StageDir"
    if (Test-Path $StageDir) { Remove-Item $StageDir -Recurse -Force }
    $f = Join-Path $StageDir 'filter'; $c = Join-Path $StageDir 'core'; $r = Join-Path $StageDir 'runtime'
    New-Item -ItemType Directory -Force $f, $c, (Join-Path $c 'shaders'), $r | Out-Null
    Copy-Item (Join-Path $FilterBin 'PushMpcFilter.ax'), (Join-Path $FilterBin 'PushMpcExit.dll') $f
    Copy-Item (Join-Path $here 'pushmpc-install.ps1'), (Join-Path $here 'pm_names.ps1'), (Join-Path $here 'pm_players.ps1'), (Join-Path $here 'runtime-pins.json') $f   # the installer travels with the filter (uninstall, update), the names table and the runtime pins with the scripts that read them
    # its helpers for NVIDIA's wheel and AMD's FSR SDK 2.4.0 (fetched at install, pinned) travel with it
    foreach ($x in 'nvidia-vfx-fetch.ps1', 'nvidia-vfx-pin.json', 'xess-fetch.ps1', 'dlssg-port-pin.json', 'pushmpc-capture.ps1', 'pmml-fetch.ps1', 'ml-runtime-pin.json', 'pushmpc-plex.ps1', 'vapoursynth-pin.json', 'pushmpc-libmpv.ps1') { if (Test-Path (Join-Path $here $x)) { Copy-Item (Join-Path $here $x) $f } }
    # the anime upscalers: the pinned fetch and the graphs (no weights: Setup fetches those)
    foreach ($x in 'anime-models-fetch.ps1', 'anime-models-pin.json', 'content-model-pin.json') { if (Test-Path (Join-Path $here $x)) { Copy-Item (Join-Path $here $x) $f } }
    $pg = $PmmlGraphs
    if (-not $pg -and $env:PUSHFLOW_PYTHON) {
        $pg = Join-Path ([IO.Path]::GetTempPath()) 'pushmpc-pmml-graphs'
        & $env:PUSHFLOW_PYTHON -I (Join-Path $repo 'pmml\scripts\make_graphs.py') --out $pg | Out-Null
        if ($LASTEXITCODE -ne 0) { Fail "make_graphs.py failed ($LASTEXITCODE)" }
    }
    if ($pg -and (Test-Path -LiteralPath (Join-Path $pg 'anime-sr'))) {
        $ag = Join-Path $f 'anime-sr-graphs'
        New-Item -ItemType Directory -Force (Join-Path $ag 'anime-sr') | Out-Null
        Copy-Item (Join-Path $pg 'sr_*.onnx') $ag
        Copy-Item (Join-Path $pg 'anime-sr\*.onnx') (Join-Path $ag 'anime-sr')
    } else { Warn 'anime upscalers: no pmml graphs to ship (-PmmlGraphs or PUSHFLOW_PYTHON): Setup will not offer them' }
    # the updater travels with the filter too (install copies it to <InstallDir>\PushMpcUpdater.exe; it updates itself from here)
    if (-not $UpdaterExe) { $script:UpdaterExe = Join-Path $repo 'updater\build\bin\PushMpcUpdater.exe' }
    if (-not (Test-Path $UpdaterExe)) { Fail "Build output missing: $UpdaterExe (run updater\build.cmd)" }
    Copy-Item $UpdaterExe $f
    $key = Join-Path $repo 'updater\release-key.xml'   # public key: the script's update action checks release.json.sig with it
    if (Test-Path $key) { Copy-Item $key $f }
    Invoke-CodeSign @((Join-Path $f 'PushMpcFilter.ax'), (Join-Path $f 'PushMpcExit.dll'), (Join-Path $f 'PushMpcUpdater.exe'))
    Write-Manifest $f @{ component = 'filter'; version = $filterVersion; repo = $PushMpcRepo; clsid = $FilterClsid }
    Copy-Item $CoreDll $c
    $preflight = Join-Path (Split-Path $CoreDll) 'pushcore_hip_preflight.exe'   # the AMD HIP self-test child (RX 9000 NR)
    if (Test-Path $preflight) { Copy-Item $preflight $c }
    # licence texts of what is built into pushcore.dll (libvpl, the XeSS SDK; release.yml collects them next to the build)
    $coreLic = Join-Path (Split-Path $CoreDll) 'licenses'
    if (Test-Path $coreLic) { Copy-Item $coreLic $c -Recurse -Force }
    # G11: the ZLUDA RTX VSR worker (RX 7000 / 9000) and the Windows ML EP catalog tool (AMD's GPU EP for PushFlow)
    foreach ($x in 'pushcore_zluda_vsr_worker.exe', 'pmml_winml_ep.exe') { $p = Join-Path (Split-Path $CoreDll) $x; if (Test-Path $p) { Copy-Item $p $c } }
    Copy-Item (Join-Path $ShaderDir '*') (Join-Path $c 'shaders') -Recurse -Include *.dxil
    if (Test-Path (Join-Path $ShaderDir 'dis')) { Copy-Item (Join-Path $ShaderDir 'dis') (Join-Path $c 'shaders') -Recurse -Force }
    Get-ChildItem (Join-Path $c 'shaders') -Recurse -File | Where-Object { $_.Extension -ne '.dxil' } | Remove-Item -Force
    Invoke-CodeSign @(Get-ChildItem $c -File -Include *.dll, *.exe -Recurse | ForEach-Object FullName)
    # RC2 F1: NVIDIA optical flow (VFG's flow source) is built in only with the NVOF SDK headers; without them pushcore links
    # PushFPS's "unavailable" session, VFG fails with "failed backend 2" and Auto falls back to DLSS-G. The real session
    # resolves NvOFAPICreateInstanceD3D12 by name, so the name is in the DLL exactly when NVOF is built in. Recorded as
    # nvof=1|0 in the core manifest (and release.json); -RequireNvof (release.yml) refuses a core without it.
    $nvof = Test-CoreNvof $CoreDll
    $feat = Get-CoreFeatures $CoreDll
    if ($nvof) { Info "pushcore.dll: NVIDIA optical flow built in$(if ($feat) { " (features: $feat)" })" }
    elseif ($RequireNvof) { Fail "pushcore.dll was built WITHOUT NVIDIA optical flow (no NVOF SDK headers): NVIDIA VFG would not start. Not staged (-RequireNvof)." }
    else { Warn "pushcore.dll was built WITHOUT NVIDIA optical flow (no NVOF SDK headers): NVIDIA VFG will not start, Auto falls back to DLSS-G." }
    # RC2 F6: the core is the same for every GPU: both runtime packages are named (the install picks one by vendor)
    $coreKv = @{ component = 'core'; version = "$filterVersion+veyra$engineVer"; engine = $engineName; 'engine-version' = $engineVer; 'requires-runtime' = ($Packages.NVIDIA.Version + '|' + $Packages.AMD.Version)
                 'runtime-package-nvidia' = $Packages.NVIDIA.Url; 'runtime-sha256-nvidia' = $Packages.NVIDIA.Sha256
                 'runtime-package-amd' = $Packages.AMD.Url; 'runtime-sha256-amd' = $Packages.AMD.Sha256
                 'runtime-subset' = $Runtime.Subset; abi = '3'; nvof = $(if ($nvof) { '1' } else { '0' }) }
    # the PushFPS layer inside the engine (the status box names it): engine-pin.json's pushfpsLayer.tag without its "v", never a constant
    $pinFile = Join-Path $here 'engine-pin.json'
    if (-not (Test-Path -LiteralPath $pinFile)) { Fail "engine-pin.json is missing next to ${PSCommandPath}: the stage needs the engine pin" }
    $pfv = ([string](Get-Content -LiteralPath $pinFile -Raw | ConvertFrom-Json).pushfpsLayer.tag) -replace '^v', ''
    if (-not $pfv) { Fail "engine-pin.json has no pushfpsLayer.tag" }
    $coreKv['pushfps-layer'] = $pfv
    Write-Manifest $c $coreKv
    # The runtime is never part of a release. -WithRuntime stages it too, for a developer's local install from a
    # package already on disk (-PackageCache / -RuntimePackage); "package" leaves it out either way.
    if ($WithRuntime) {
        $zip = Get-RuntimePackage
        if ($zip) { New-Item -ItemType Directory -Force $r | Out-Null; Build-RuntimeComponent $zip $r }
        else { Info 'Runtime not staged (dry run without a package).' }
    } elseif (Test-Path $r) { Remove-Item $r -Recurse -Force }
    Stage-VsPlugin $filterVersion
    Stage-Vlc $filterVersion
    Stage-Kodi $filterVersion
    Stage-PlexNative $filterVersion
    if ($MpvBuildZip -and (Test-Path -LiteralPath $MpvBuildZip) -and $MpvBuildUrl) {
        # the zip itself is a release asset (package copies it); the filter component carries where to get it and its hash
        [ordered]@{ asset = (Split-Path $MpvBuildZip -Leaf); url = $MpvBuildUrl; sha256 = (Get-Sha256 $MpvBuildZip); size = (Get-Item -LiteralPath $MpvBuildZip).Length } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $f 'mpvbuild.json') -Encoding ASCII
        $ni = Join-Path $repo 'mpvnative\install\pushmpc-native.ps1'; if (Test-Path -LiteralPath $ni) { Copy-Item -LiteralPath $ni $f }
        Copy-Item -LiteralPath $MpvBuildZip (Join-Path $StageDir (Split-Path $MpvBuildZip -Leaf))
        Write-Manifest $f @{ component = 'filter'; version = $filterVersion; repo = $PushMpcRepo; clsid = $FilterClsid }
        Info "PushMPC's mpv build: $(Split-Path $MpvBuildZip -Leaf) (an optional download; mpvbuild.json in the filter component)"
    }
    if ($MpvBuildArm64Zip -and (Test-Path -LiteralPath $MpvBuildArm64Zip) -and $MpvBuildArm64Url) {
        # the Windows on Arm build: the same, as mpvbuild-arm64.json (Install-MpvBuild takes it on an ARM64 OS)
        [ordered]@{ asset = (Split-Path $MpvBuildArm64Zip -Leaf); url = $MpvBuildArm64Url; sha256 = (Get-Sha256 $MpvBuildArm64Zip); size = (Get-Item -LiteralPath $MpvBuildArm64Zip).Length } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $f 'mpvbuild-arm64.json') -Encoding ASCII
        $ni = Join-Path $repo 'mpvnative\install\pushmpc-native.ps1'; if (Test-Path -LiteralPath $ni) { Copy-Item -LiteralPath $ni $f }
        Copy-Item -LiteralPath $MpvBuildArm64Zip (Join-Path $StageDir (Split-Path $MpvBuildArm64Zip -Leaf))
        Write-Manifest $f @{ component = 'filter'; version = $filterVersion; repo = $PushMpcRepo; clsid = $FilterClsid }
        Info "PushMPC's mpv build for Windows on Arm: $(Split-Path $MpvBuildArm64Zip -Leaf) (mpvbuild-arm64.json in the filter component)"
    }
    Step 'Staged'
    foreach ($n in $Components) {
        if ($n -eq 'runtime' -and -not $WithRuntime) { Info ("{0,-8} not staged: a release never contains it (Veyra's package at install time)" -f $n); continue }
        Info ("{0,-8} {1}" -f $n, (Component-Summary (Join-Path $StageDir $n)))
    }
    $vsm = Join-Path $StageDir 'vsplugin'
    if (Read-Manifest $vsm) { Info ("{0,-8} {1}" -f 'vsplugin', (Component-Summary $vsm)) } else { Info ("{0,-8} not staged (optional: the mpv route)" -f 'vsplugin') }
}
# The optional Kodi component: the PushMPC Kodi add-on (inputstream.pushmpc for Kodi 21 and 22) and its installer
function Stage-Kodi([string]$version) {
    $v = Join-Path $StageDir 'kodi'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'kodiaddon\install\install.ps1'
    if (-not $KodiPackage -or -not (Test-Path -LiteralPath $KodiPackage) -or -not (Test-Path -LiteralPath $inst)) { Info 'kodi not staged (no -KodiPackage): Kodi plays through mpv as its external player'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -Path (Join-Path $KodiPackage '*') -Destination $v -Recurse -Force
    Copy-Item -LiteralPath $inst, (Join-Path $here 'pm_names.ps1'), (Join-Path $here 'pm_players.ps1') $v -Force   # the installer and the names table it reads, from one tree
    Write-Manifest $v @{ component = 'kodi'; version = $version; 'kodi-api' = '21|22' }
}
# The optional Plex component: the proxy avfilter-8.dll that adds PushMPC's filter to Plex's own libmpv (FFmpeg 5.x
# builds per libavfilter release, the engine module) and its installer pushmpc-plex-native.ps1
function Stage-PlexNative([string]$version) {
    $v = Join-Path $StageDir 'plexnative'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'mpvnative\install\pushmpc-plex-native.ps1'
    $ok = $PlexNative -and (Test-Path -LiteralPath $inst) -and (Test-Path -LiteralPath (Join-Path $PlexNative 'avfilter-8.dll')) -and
          (Test-Path -LiteralPath (Join-Path $PlexNative 'pushmpc_engine.dll')) -and @(Get-ChildItem -LiteralPath $PlexNative -Filter 'pushmpc-avfilter-8.*.dll' -ErrorAction SilentlyContinue).Count
    if (-not $ok) { Info 'plexnative not staged (no complete -PlexNative): Plex gets the libmpv swap'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    foreach ($f in @(Get-ChildItem -LiteralPath $PlexNative -File | Where-Object { $_.Name -in 'avfilter-8.dll', 'pushmpc_engine.dll', 'SOURCES.txt' -or $_.Name -like 'pushmpc-avfilter-8.*.dll' -or $_.Name -like 'pushmpc-selftest-*' })) { Copy-Item -LiteralPath $f.FullName $v -Force }
    Copy-Item -LiteralPath $inst $v -Force
    Write-Manifest $v @{ component = 'plexnative'; version = $version }
}
# The optional VLC component: the VLC 3 module (-VlcPlugin <libpushmpc_plugin.dll>, built by vlc-plugin.yml) and its
# installer pushmpc-vlc.ps1. Skipped when no plugin build is given.
function Stage-Vlc([string]$version) {
    $v = Join-Path $StageDir 'vlc'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'vlcplugin\install\pushmpc-vlc.ps1'
    if (-not $VlcPlugin -or -not (Test-Path -LiteralPath $VlcPlugin) -or -not (Test-Path -LiteralPath $inst)) { Info 'vlc not staged (no -VlcPlugin build): VLC is covered by capture mode'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -LiteralPath $VlcPlugin (Join-Path $v 'libpushmpc_plugin.dll')
    Copy-Item -LiteralPath $inst $v
    $sign = @((Join-Path $v 'libpushmpc_plugin.dll'))
    # pushcore for VLC (VFG, DLSS-G, PushFlow, FSR FG, zero copy) and PushMPC's Direct3D 11 output (driver SR, else NIS)
    $d3 = if ($VlcD3d11) { $VlcD3d11 } else { Join-Path (Split-Path -Parent $VlcPlugin) 'libpushmpc_d3d11_plugin.dll' }
    $cd = if ($VlcBridge) { Join-Path (Split-Path -Parent $VlcBridge) 'pushmpc_content.dll' } else { '' }   # ContentDetect + the image model (vlc-plugin.yml's bridge-win64)
    foreach ($x in @(@($VlcBridge, 'pm_pushcore.dll', 'VLC gets the portable engine only'), @($d3, 'libpushmpc_d3d11_plugin.dll', 'VLC keeps its own output'), @($cd, 'pushmpc_content.dll', 'VLC measures no content'))) {
        if ($x[0] -and (Test-Path -LiteralPath $x[0])) { Copy-Item -LiteralPath $x[0] (Join-Path $v $x[1]); $sign += (Join-Path $v $x[1]) }
        else { Warn "vlc: no $($x[1]) staged ($($x[2]))" }
    }
    Invoke-CodeSign $sign
    Write-Manifest $v @{ component = 'vlc'; version = $version; 'vlc-api' = '3.0' }
}# The optional vsplugin component (the mpv route): pushmpc_vs.dll, pushmpc.vpy, mpv-integration.ps1 and the
# VapourSynth runtime pins. Skipped with a warning while pushmpc_vs.dll is not built (it needs the VapourSynth SDK headers).
function Stage-VsPlugin([string]$version) {
    $v = Join-Path $StageDir 'vsplugin'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    if ($NoMpv) { Info 'vsplugin not staged (-NoMpv)'; return }
    $dll = if ($VsPluginDll) { $VsPluginDll } else { Join-Path $repo 'vsplugin\bin\pushmpc_vs.dll' }
    $files = @($dll, (Join-Path $repo 'vsplugin\scripts\pushmpc.vpy'), (Join-Path $repo 'integrations\mpv\mpv-integration.ps1'), (Join-Path $repo 'integrations\mpv\pushmpc.lua'), (Join-Path $here 'vapoursynth-pin.json'), (Join-Path $here 'pm_names.ps1'), (Join-Path $here 'pm_players.ps1'))
    $missing = @($files | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
    if ($missing.Count) {
        Warn "vsplugin (the mpv route) not staged: missing $($missing -join ', ') (pushmpc_vs.dll is built by vsplugin\build.cmd once the VapourSynth SDK headers are in vsplugin\third_party\vapoursynth)"
        return
    }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -LiteralPath $files -Destination $v
    if ((Split-Path $dll -Leaf) -ne 'pushmpc_vs.dll') { Rename-Item (Join-Path $v (Split-Path $dll -Leaf)) 'pushmpc_vs.dll' }
    # the ArtCNN upscaling shaders pushmpc.lua falls back to (generated from the pinned ONNX weights; Python 3, stdlib only)
    $py = @('py', 'python3', 'python') | ForEach-Object { Get-Command $_ -ErrorAction SilentlyContinue } | Where-Object { $_.Source -notmatch 'WindowsApps' } | Select-Object -First 1
    $gen = Join-Path $repo 'integrations\mpv\make-shaders.py'
    if ($py -and (Test-Path -LiteralPath $gen)) {
        $pyArgs = @(); if ($py.Name -like 'py*.exe' -and $py.Name -notlike 'python*') { $pyArgs = @('-3') }
        & $py.Source @pyArgs $gen (Join-Path $v 'shaders') | ForEach-Object { Info $_ }
        if ($LASTEXITCODE -ne 0) { Warn 'ArtCNN shaders not generated (make-shaders.py failed): the vsplugin component goes without them'; Remove-Item (Join-Path $v 'shaders') -Recurse -Force -ErrorAction SilentlyContinue }
    } else { Warn 'ArtCNN shaders not generated (no Python 3): the vsplugin component goes without them' }
    # the image model's helper for plain mpv (pushmpc-content.exe, integrations\mpv\content-helper), next to pushmpc.lua,
    # built with pushmpc_vs.dll (core-out\vsplugin-bin)
    $sign = @((Join-Path $v 'pushmpc_vs.dll'))
    $ch = Join-Path (Split-Path -Parent $dll) 'pushmpc-content.exe'
    if (Test-Path -LiteralPath $ch -PathType Leaf) { Copy-Item -LiteralPath $ch $v; $sign += (Join-Path $v 'pushmpc-content.exe') }
    else { Warn "vsplugin: no pushmpc-content.exe next to $(Split-Path -Leaf $dll): plain mpv measures animation with its fallback only" }
    Invoke-CodeSign $sign
    Write-Manifest $v @{ component = 'vsplugin'; version = $version; 'vapoursynth-api' = '4'; preview = 'yes' }
}

# ------------------------------------------------------------------------------------------------ package (a release)
# release\PushMPC-<v>\ = this installer + filter\ + core\ (and Install-PushMPC.cmd), zipped as PushMPC-<v>.zip; the
# per-component zips and release.json for "update". No NVIDIA file may be in any of them (checked).
function Invoke-Package {
    foreach ($n in @('filter', 'core')) { $bad = Test-ComponentFiles (Join-Path $StageDir $n); if ($bad) { Fail "Stage $StageDir\$n is not complete ($bad). Run: pushmpc-install.ps1 stage" } }
    $fv = (Read-Manifest (Join-Path $StageDir 'filter')).kv['version']
    $cm = Read-Manifest (Join-Path $StageDir 'core')
    $out = Join-Path $ReleaseDir "PushMPC-$fv"
    # the optional vsplugin component (mpv route) goes in when it is staged and complete
    $relNames = @('filter', 'core')
    $vsStage = Join-Path $StageDir 'vsplugin'
    if (Read-Manifest $vsStage) {
        $bad = Test-ComponentFiles $vsStage
        if ($bad) { Warn "vsplugin left out of the release: the stage is not complete ($bad)" } else { $relNames += 'vsplugin' }
    } else { Info 'vsplugin (the mpv route) is not staged: the release has the MPC-HC / MPC-BE filter only' }
    if ((Read-Manifest (Join-Path $StageDir 'vlc')) -and -not (Test-ComponentFiles (Join-Path $StageDir 'vlc'))) { $relNames += 'vlc' }
    if ((Read-Manifest (Join-Path $StageDir 'kodi')) -and -not (Test-ComponentFiles (Join-Path $StageDir 'kodi'))) { $relNames += 'kodi' }
    if ((Read-Manifest (Join-Path $StageDir 'plexnative')) -and -not (Test-ComponentFiles (Join-Path $StageDir 'plexnative'))) { $relNames += 'plexnative' }
    Step "Packaging PushMPC $fv into $ReleaseDir"
    if ($DryRun) { Dry "would write $out (installer, filter\, core\), PushMPC-$fv.zip, the component zips and release.json"; return }
    if (Test-Path $out) { Remove-Item $out -Recurse -Force }
    New-Item -ItemType Directory -Force $out | Out-Null
    Copy-Item (Join-Path $here 'pushmpc-install.ps1'), (Join-Path $here 'pm_names.ps1'), (Join-Path $here 'pm_players.ps1'), (Join-Path $here 'runtime-pins.json') $out   # the installer and the two files it reads
    # PushMPC's own mpv build (an optional release asset, not in Setup's payload)
    foreach ($z in @(Get-ChildItem -LiteralPath $StageDir -Filter 'PushMPC-mpv-windows-*.zip' -ErrorAction SilentlyContinue)) { Copy-Item -LiteralPath $z.FullName $ReleaseDir -Force }
    foreach ($x in 'nvidia-vfx-fetch.ps1', 'nvidia-vfx-pin.json', 'xess-fetch.ps1', 'dlssg-port-pin.json') { if (Test-Path (Join-Path $here $x)) { Copy-Item (Join-Path $here $x) $out } }
    $cmd = @('@echo off', 'rem PushMPC: installs for this Windows user (no administrator rights). Veyra''s runtime package is downloaded from Veyra''s GitHub release.',
             'powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0pushmpc-install.ps1" install %*', 'pause')
    [IO.File]::WriteAllText((Join-Path $out 'Install-PushMPC.cmd'), ($cmd -join "`r`n") + "`r`n")
    foreach ($n in $relNames) { & robocopy (Join-Path $StageDir $n) (Join-Path $out $n) /E /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { Fail "copy $n failed" } }
    # guard: nothing of NVIDIA's (by company name) in a release
    $nv = Get-ChildItem $out -Recurse -File -Include *.dll, *.exe, *.ax | Where-Object { $_.VersionInfo.CompanyName -match 'NVIDIA' }
    if ($nv) { Fail "NVIDIA files in the release folder: $(($nv | ForEach-Object Name) -join ', ')" }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zips = @{}
    foreach ($n in $relNames) {
        $v = (Read-Manifest (Join-Path $out $n)).kv['version']
        $zipPath = Join-Path $ReleaseDir "PushMPC-$n-$v.zip"
        if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
        [IO.Compression.ZipFile]::CreateFromDirectory((Join-Path $out $n), $zipPath)
        $zips[$n] = @{ version = $v; file = (Split-Path $zipPath -Leaf); sha = (Get-Sha256 $zipPath); msha = (Get-Sha256 (Join-Path (Join-Path $out $n) 'manifest.txt')) }
    }
    $all = Join-Path $ReleaseDir "PushMPC-$fv.zip"
    if (Test-Path $all) { Remove-Item $all -Force }
    [IO.Compression.ZipFile]::CreateFromDirectory($out, $all, [IO.Compression.CompressionLevel]::Optimal, $true)
    $relVersion = if ($ReleaseVersion) { $ReleaseVersion.TrimStart('v') } else { $fv }
    $runtimes = @(foreach ($vendor in @('NVIDIA', 'AMD')) {
        $p = $Packages[$vendor]
        # the runtime is Veyra's package, referenced, never hosted by PushMPC (one entry per GPU vendor)
        [ordered]@{ name = 'runtime'; vendor = $vendor; format = 'veyra-package'; version = $p.Version; subset = $p.Subset; asset = $p.Asset
                    repository = "https://github.com/$($p.Repo)"; tag = $p.Tag; url = $p.Url; sha256 = $p.Sha256; overlay = (Get-OverlayPins '' $RuntimePins[$vendor]) }
    })
    $rel = [ordered]@{
        schema = 3
        release = $relVersion
        tag = "v$relVersion"
        repository = $PushMpcRepo
        channel = $(if ($Prerelease) { 'beta' } else { 'stable' })
        components = @(
            [ordered]@{ name = 'filter'; version = $zips.filter.version; url = $zips.filter.file; sha256 = $zips.filter.sha; manifestSha256 = $zips.filter.msha },
            [ordered]@{ name = 'core'; version = $zips.core.version; engine = $cm.kv['engine']; nvof = $cm.kv['nvof']; requiresRuntime = ($Packages.NVIDIA.Version + '|' + $Packages.AMD.Version); url = $zips.core.file; sha256 = $zips.core.sha; manifestSha256 = $zips.core.msha }
        ) + @(if ($zips.vsplugin) { [ordered]@{ name = 'vsplugin'; version = $zips.vsplugin.version; optional = $true; url = $zips.vsplugin.file; sha256 = $zips.vsplugin.sha; manifestSha256 = $zips.vsplugin.msha } }) + @(if ($zips.plexnative) { [ordered]@{ name = 'plexnative'; version = $zips.plexnative.version; optional = $true; url = $zips.plexnative.file; sha256 = $zips.plexnative.sha; manifestSha256 = $zips.plexnative.msha } }) + $runtimes
        note = 'Component URLs are relative to this release (https://github.com/CptPakundo/PushMPC/releases/download/<tag>/). The runtime is a reference to Veyra''s package on Veyra''s GitHub release; PushMPC hosts no NVIDIA file.'
        signature = 'release.json.sig next to this file: base64 RSA-SHA256 over the file bytes, checked with release-key.xml'
    }
    $json = Join-Path $ReleaseDir 'release.json'
    [IO.File]::WriteAllText($json, ($rel | ConvertTo-Json -Depth 5), (New-Object System.Text.UTF8Encoding($false)))
    # sign the manifest, then check the signature against the public key the updater embeds
    $sigPath = "$json.sig"
    if (Test-Path $sigPath) { Remove-Item $sigPath -Force }
    $keyXml = Get-SigningKeyXml
    $pubPath = Join-Path $repo 'updater\release-key.xml'
    if ($keyXml) {
        $rsa = New-Object System.Security.Cryptography.RSACryptoServiceProvider
        try {
            $rsa.FromXmlString($keyXml)
            $sig = [Convert]::ToBase64String($rsa.SignData([IO.File]::ReadAllBytes($json), 'SHA256'))
        } finally { $rsa.Dispose() }
        [IO.File]::WriteAllText($sigPath, $sig, (New-Object System.Text.UTF8Encoding($false)))
        if (Test-Path $pubPath) {
            $pub = New-Object System.Security.Cryptography.RSACryptoServiceProvider
            try { $pub.FromXmlString([IO.File]::ReadAllText($pubPath)); $ok = $pub.VerifyData([IO.File]::ReadAllBytes($json), 'SHA256', [Convert]::FromBase64String($sig)) } finally { $pub.Dispose() }
            if (-not $ok) { Fail "release.json.sig does not verify with ${pubPath}: the signing key is not the one whose public half the updater embeds." }
            Info 'release.json signed (verified with updater\release-key.xml)'
        } else { Warn 'release.json signed, but updater\release-key.xml is missing: the updater cannot check it' }
    } else { Warn 'release.json is NOT signed (no -SigningKey, PUSHMPC_SIGNING_KEY or deps\signing\release-private.xml): updaters in the field refuse it' }
    # PushMPC-Setup.exe: the filter and core components embedded (the one build entry's installer component links the
    # payload in, stamped, in its own tree: <repo>\installer\build, so a branch tip's developer Setup is not rebuilt)
    if (-not $NoSetup) {
        $payload = Join-Path $ReleaseDir 'setup-payload.bin'
        Write-SetupPayload $out $payload $relVersion
        $tree = Join-Path $repo 'installer\build'
        & cmd.exe /d /c "set `"PUSHMPC_BUILD_DIR=$tree`"& set `"PUSHMPC_INSTALLER_CMAKE_ARGS=-DPUSHMPC_PAYLOAD=$payload`"& `"$(Join-Path $repo 'scripts\build-pushmpc.cmd')`" installer"
        if ($LASTEXITCODE -ne 0) { Fail "build-pushmpc.cmd installer failed (exit $LASTEXITCODE)" }
        $setup = Join-Path $ReleaseDir 'PushMPC-Setup.exe'
        Copy-Item (Join-Path $tree 'bin\PushMPC-Setup.exe') $setup -Force
        Remove-Item $payload -Force
        Invoke-CodeSign @($setup)
    }
    Step 'Packaged'
    Get-ChildItem $ReleaseDir -File | ForEach-Object { Info ("{0,-50} {1,12:N0} bytes" -f $_.Name, $_.Length) }
    Info 'Not in the release: the runtime (the installer gets Veyra''s package from Veyra''s GitHub release).'
}
# The payload PushMPC-Setup.exe embeds: "PMPAYLD1", uint32 count, then per file uint32 path length, the UTF-8 path
# (filter\..., core\..., payload.txt), uint64 size, the bytes. Uncompressed (about 5 MB).
function Write-SetupPayload([string]$releaseFolder, [string]$dest, [string]$version) {
    $root = (Resolve-Path $releaseFolder).Path.TrimEnd('\')
    $dirs = @('filter', 'core', 'vsplugin', 'vlc', 'kodi', 'plexnative') | ForEach-Object { Join-Path $root $_ } | Where-Object { Test-Path $_ }
    $files = @(Get-ChildItem $dirs -Recurse -File | Sort-Object FullName)
    $info = [Text.Encoding]::UTF8.GetBytes("release=$version`r`nfilter=$((Read-Manifest (Join-Path $root 'filter')).kv['version'])`r`ncore=$((Read-Manifest (Join-Path $root 'core')).kv['version'])`r`n")
    $fs = [IO.File]::Create($dest)
    try {
        $bw = New-Object IO.BinaryWriter($fs)
        $bw.Write([Text.Encoding]::ASCII.GetBytes('PMPAYLD1'))
        $bw.Write([uint32]($files.Count + 1))
        $entry = {
            param([string]$rel, [byte[]]$bytes)
            $p = [Text.Encoding]::UTF8.GetBytes($rel)
            $bw.Write([uint32]$p.Length); $bw.Write($p); $bw.Write([uint64]$bytes.Length); $bw.Write($bytes)
        }
        & $entry 'payload.txt' $info
        foreach ($f in $files) { & $entry $f.FullName.Substring($root.Length + 1) ([IO.File]::ReadAllBytes($f.FullName)) }
        $bw.Flush()
    } finally { $fs.Dispose() }
    Info ("Setup payload: {0} files, {1:N1} MB" -f $files.Count, ((Get-Item $dest).Length / 1MB))
}

# ------------------------------------------------------------------------------------------------ MPC-HC
# players' running processes by the players table's names for a role: identity (detect.proc), hold (load our files) or
# close (Setup closes them: they rewrite their settings); no player = every Windows row's
function Get-PlayerProcesses([string[]]$player, [ValidateSet('identity', 'hold', 'close')][string]$role = 'identity') {
    $names = @($PmPlayers | Where-Object { $_.os -eq 'win' -and (-not $player -or $_.player -in $player) } | ForEach-Object { if ($role -eq 'identity') { $_.detect.proc } else { $_[$role] } } | Where-Object { $_ })
    if (-not $names.Count) { return @() }
    @(Get-Process -Name $names -ErrorAction SilentlyContinue)
}
# player processes that have a file of this component loaded (or whose modules cannot be read)
function Get-Holders([string]$dir) {
    $full = [IO.Path]::GetFullPath($dir).TrimEnd('\') + '\'
    $h = @()
    foreach ($p in (Get-PlayerProcesses -role hold)) {
        try { if ($p.Modules | Where-Object { $_.FileName -and $_.FileName.StartsWith($full, [StringComparison]::OrdinalIgnoreCase) }) { $h += $p } } catch { $h += $p }
    }
    return $h
}
function Get-MpcEntries {
    if (-not (Test-Path $MpcFiltersKey)) { return @() }
    @(Get-ChildItem $MpcFiltersKey | Where-Object { $_.PSChildName -match '^\d{4}$' } | ForEach-Object { [pscustomobject]@{ Key = $_.PSPath; Name = $_.PSChildName; Props = (Get-ItemProperty $_.PSPath) } })
}
function Read-State {
    $p = Join-Path $InstallDir 'state.json'
    if (Test-Path $p) { return (Get-Content $p -Raw | ConvertFrom-Json) }
    return [pscustomobject]@{ mpcEntry = ''; disabledVapourSynth = ''; installed = '' }
}
function Write-State($s) { if (-not $DryRun) { $s | ConvertTo-Json | Set-Content -Path (Join-Path $InstallDir 'state.json') -Encoding UTF8 } }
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
    $state.mpcEntry = $name
    # SVP's VapourSynth filter interpolates too: frame generation twice would stack. Disabled here (and noted), and
    # enabled again by uninstall only if this installer disabled it.
    $vs = $entries | Where-Object { $_.Props.CLSID -eq $VapourSynthClsid -and $_.Props.Enabled -eq 1 }
    foreach ($e in $vs) {
        Warn "SVP's VapourSynth Filter (entry $($e.Name)) is disabled: SVP's interpolation and PushMPC's frame generation would stack. Tick it again in MPC-HC Options > External Filters to use SVP."
        # the restore record first, on disk: a failed install must not lose that SVP's filter was disabled (S3)
        $state.disabledVapourSynth = $e.Name; Write-State $state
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
function Set-StateValue($state, [string]$name, $value) { $state | Add-Member -NotePropertyName $name -NotePropertyValue $value -Force }
function Get-StateValue($state, [string]$name) { if ($state.PSObject.Properties[$name]) { return $state.$name }; return '' }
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
    Set-StateValue $state 'mpcBeEntry' $name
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
    Set-StateValue $state 'potEntry' $name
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
    $vids = '{73646976-0000-0010-8000-00AA00389B71}'
    $subs = @('{34363248-0000-0010-8000-00AA00389B71}', '{31435641-0000-0010-8000-00AA00389B71}', '{43564548-0000-0010-8000-00AA00389B71}', '{31435648-0000-0010-8000-00AA00389B71}',
              '{31305641-0000-0010-8000-00AA00389B71}', '{30395056-0000-0010-8000-00AA00389B71}', '{E06D8026-DB46-11CF-B4D1-00805F6CBBEA}', '{31435657-0000-0010-8000-00AA00389B71}')   # H264 AVC1 HEVC HVC1 AV01 VP90 MPEG2 WVC1
    if ($DryRun) { Dry "would add LAV Video ($lav) as PotPlayer's decoder (entry $name, Prefer)"; return }
    if (Test-Path (Join-Path $PotOverride $endName)) { Remove-Item (Join-Path $PotOverride $endName) -Recurse -Force }
    Rename-Item -Path $key -NewName $endName
    $key = Join-Path $PotOverride $name
    New-RegKey $key
    New-ItemProperty $key -Name Type -PropertyType DWord -Value 1 -Force | Out-Null
    New-ItemProperty $key -Name Disabled -PropertyType DWord -Value 0 -Force | Out-Null
    New-ItemProperty $key -Name Name -PropertyType String -Value 'LAV Video Decoder' -Force | Out-Null
    New-ItemProperty $key -Name CLSID -PropertyType String -Value $PotLavClsid -Force | Out-Null
    New-ItemProperty $key -Name Path -PropertyType String -Value $lav -Force | Out-Null
    $i = 0; foreach ($sub in $subs) { New-ItemProperty $key -Name ('mod{0:D4}' -f $i) -PropertyType String -Value $vids -Force | Out-Null; New-ItemProperty $key -Name ('mod{0:D4}' -f ($i + 1)) -PropertyType String -Value $sub -Force | Out-Null; $i += 2 }
    New-ItemProperty $key -Name FilterType -PropertyType DWord -Value 0 -Force | Out-Null
    New-ItemProperty $key -Name Merit -PropertyType DWord -Value 0x00800003 -Force | Out-Null
    New-ItemProperty $key -Name MeritHi -PropertyType DWord -Value 0 -Force | Out-Null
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
function Get-VapourSynthRuntime {
    if (Get-VsScriptDir $VsRuntimeDir) { Info "VapourSynth runtime: $VsRuntimeDir"; return 'ours' }
    foreach ($d in (Get-VsSearchPath)) {
        if (-not (Test-Path -LiteralPath (Join-Path $d 'VSScript.dll'))) { continue }
        if ((Join-Path $d '.').TrimEnd('.\') -ieq $VsRuntimeDir.TrimEnd('\')) { continue }
        if (Test-InSvpFolder $d) { Info "VapourSynth on the PATH in $d belongs to SVP (left alone): PushMPC uses its own runtime"; continue }
        Info "VapourSynth runtime: your own installation ($d)"; return 'user'
    }
    $pinPath = @($VsPinFile, (Join-Path $InstallDir 'vsplugin\vapoursynth-pin.json'), $(if ($StageDir) { Join-Path $StageDir 'vsplugin\vapoursynth-pin.json' }), (Join-Path $here 'vapoursynth-pin.json')) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $pinPath) { Warn 'VapourSynth runtime not fetched: vapoursynth-pin.json not found'; return '' }
    $pin = Get-Content -LiteralPath $pinPath -Raw | ConvertFrom-Json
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
    return 'ours'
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
    if (-not $rt) { Warn 'mpv route: mpv.conf / smplayer.ini not changed until the VapourSynth runtime is there (mpv would fail to load the filter).'; return }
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

# ------------------------------------------------------------------------------------------------ Auto plan (Setup's engine choice)
# What Auto starts with on this PC, per player route, by the same rules the players' Auto uses: pushcore's GPU family
# (PushCoreGpu.cpp familyOf), the filter's frame generation order (PushMpcAuto.h FgOrder), the unlocks (unlocks.h) and
# the mpv route's engine (vsplugin backend.h SelectBackend). Setup logs it, writes <InstallDir>\auto-plan.json, and
# writes PushFlow's pmml.txt from it. During playback Auto still measures this GPU and steps down where a method does
# not fit; nothing here is a fixed setting.
# Tests: PUSHMPC_TEST_GPU="<vendor hex>:<device hex>:<adapter name>" stands in for the video controllers (CI has no GPU).
function Get-GpuInfo {
    $t = $env:PUSHMPC_TEST_GPU
    if ($t) {
        $p = $t.Split(':', 3)
        return [pscustomobject]@{ Name = $p[2]; Vendor = [Convert]::ToUInt32($p[0], 16); Device = [Convert]::ToUInt32($p[1], 16); Driver = 'test'; Source = 'PUSHMPC_TEST_GPU' }
    }
    $list = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object {
        $v = 0; $d = 0
        if ("$($_.PNPDeviceID)" -match 'VEN_([0-9A-Fa-f]{4})&DEV_([0-9A-Fa-f]{4})') { $v = [Convert]::ToUInt32($Matches[1], 16); $d = [Convert]::ToUInt32($Matches[2], 16) }
        [pscustomobject]@{ Name = "$($_.Name)".Trim(); Vendor = $v; Device = $d; Driver = "$($_.DriverVersion)"; Source = 'Win32_VideoController' } })
    # the adapter pushcore takes is DXGI's high-performance one: the discrete GPU of a laptop with two
    $rank = @{ 0x10DE = 0; 0x1002 = 1; 0x8086 = 2; 0x5143 = 3 }
    $hw = @($list | Where-Object { $_.Vendor -and $_.Vendor -ne 0x1414 } | Sort-Object { if ($rank.ContainsKey([int]$_.Vendor)) { $rank[[int]$_.Vendor] } else { 9 } })
    if ($hw.Count) { return $hw[0] }
    if ($list.Count) { return $list[0] }   # e.g. Microsoft Basic Display Adapter (a runner, a VM)
    return [pscustomobject]@{ Name = ''; Vendor = 0; Device = 0; Driver = ''; Source = 'none' }
}
function Get-GpuFamily($g) {
    $n = "$($g.Name)"
    switch ([int]$g.Vendor) {
        0x10DE {
            if ($n -match 'RTX 50|Blackwell|RTX PRO') { return 'RTX 50' }
            if ($n -match 'RTX 40|Ada') { return 'RTX 40' }
            if ($n -match 'RTX 30|RTX A') { return 'RTX 30' }
            if ($n -match 'RTX 20|TITAN RTX|Quadro RTX') { return 'RTX 20' }
            if ($n -match 'RTX') { return 'RTX 40' }   # an unknown RTX name: a newer card (pushcore's rule)
            return 'GTX'
        }
        0x1002 {
            foreach ($m in [regex]::Matches($n, '(?i)rx\s*(\d)')) { switch ($m.Groups[1].Value) { '9' { return 'RX 9000' } '7' { return 'RX 7000' } '6' { return 'RX 6000' } '5' { return 'RX 5000' } } }
            return 'Radeon'
        }
        0x8086 { return 'Intel' }
        0 { return 'none' }
        0x1414 { return 'none' }   # Microsoft Basic Display Adapter / WARP: no hardware GPU
        default { return 'other' }
    }
}
function Test-Gtx16($g) { $g.Vendor -eq 0x10DE -and (($g.Device -ge 0x2180 -and $g.Device -le 0x21DF) -or ($g.Device -ge 0x1F80 -and $g.Device -le 0x1FBF) -or "$($g.Name)" -match 'GTX ?16|MX[45]50') }
function Test-Nvofa($g, [string]$fam) {
    if ($g.Vendor -ne 0x10DE) { return $false }
    if ($fam -like 'RTX*') { return $true }
    if ($g.Device -ge 0x1F80 -and $g.Device -le 0x1FBF) { return $false }   # TU117 has no optical-flow unit
    return ($g.Device -ge 0x2180 -and $g.Device -le 0x21DF) -or "$($g.Name)" -match 'GTX 1660|1650 SUPER'
}
# the pmml runtime (PushFlow on other ONNX Runtime EPs; optional): the order of pm::MlRuntimeFolder (pm_data_root.h) after
# the per-call -PmmlRuntime: a set -PmmlRuntime or PMML_RUNTIME is authoritative (that folder or none), HKCU MlRuntime,
# <InstallDir>\pmml. Usable = holds one of the marks: pushcore's ONNX Runtime (ort\core|directml) or the ml backends' graphs.
function Find-PmmlRuntime {
    $ok = { param($d) $d -and (@('ort\core\onnxruntime.dll', 'ort\directml\onnxruntime.dll', 'graphs\synth-yuv.onnx') | Where-Object { Test-Path -LiteralPath (Join-Path $d $_) }) }
    foreach ($o in @($PmmlRuntime, $env:PMML_RUNTIME)) { if ($o) { if (& $ok $o) { return $o }; return '' } }   # an explicit pick: it or none
    foreach ($d in @((Get-ItemProperty $PmKey -Name MlRuntime -ErrorAction SilentlyContinue).MlRuntime, (Join-Path $InstallDir 'pmml'))) { if (& $ok $d) { return $d } }
    return ''
}
# The pmml runtime Setup installs for this GPU (the quality path for PushFlow; default on, -Pmml No declines it):
# TensorRT-RTX on an NVIDIA RTX card, OpenVINO on Intel. Every other GPU keeps PushFlow on DirectML, pushcore's own
# zero-copy session: Radeon (the AMD GPU EP is not published as a plugin EP; MIGraphX is Linux / ROCm only),
# GeForce GTX (TensorRT-RTX needs RTX). Snapdragon: the QNN EP for PushMPC's ARM64 mpv (G15, below).
# GeForce GTX 16 / MX450 / MX550 (Turing, SM 7.5, the oldest TensorRT-RTX supports): TensorRT-RTX as on RTX
# (Get-PmmlChoice); pushcore keeps DirectML when the EP does not load or its session fails
# AMD Radeon (G11): AMD's AMDGPUExecutionProvider, which exists only through Windows ML's EP catalog (Windows 11 24H2+,
# Adrenalin 24.12.1+): Windows installs it on request and pmml_winml_ep.exe writes eps\amdgpu\ep.json with its path. The
# catalog decides which Radeons it serves; where it serves none, nothing is written and PushFlow stays on DirectML.
function Get-PmmlEps([string]$fam, $g = $null) {
    # G15: Snapdragon (Qualcomm: PCI vendor 0x5143, DXGI's "QCOM", or Adreno by name: its ACPI id has no VEN_) on Windows on
    # Arm: the QNN EP (Hexagon NPU / Adreno GPU) for the ARM64 mpv's ml engine (PushFlow through pmml, ARM64 in-process);
    # pushcore (x64 under emulation) keeps DirectML
    if ($g -and ([uint32]$g.Vendor -in 0x5143, 0x4D4F4351 -or "$($g.Name)" -match 'Adreno|Qualcomm|Snapdragon')) { return @('qnn') }
    switch -Wildcard ($fam) { 'RTX*' { return @('trt-rtx') } 'Intel' { return @('openvino') } 'GTX' { if ($g -and (Test-Gtx16 $g)) { return @('trt-rtx') }; return @() } 'RX *' { return @('amdgpu') } 'Radeon' { return @('amdgpu') } default { return @() } }
}
# EPs pinned with version "catalog" have no package: Windows ML's EP catalog provides them (pmml_winml_ep.exe, in core\)
function Test-CatalogEp($pins, [string]$ep) { return "$($pins.eps.$ep.version)" -eq 'catalog' }
function Get-CatalogEpTool { foreach ($d in @((Join-Path $InstallDir 'core'), (Join-Path $StageDir 'core'), $here)) { $t = Join-Path $d 'pmml_winml_ep.exe'; if (Test-Path -LiteralPath $t) { return $t } }; return '' }
# a catalog EP counts as installed while the library its ep.json names is on disk (Windows updates catalog EPs on its
# own; a moved library makes Repair or the next update ask the catalog again)
function Test-CatalogEpPresent([string]$dir, [string]$ep) {
    $j = Join-Path $dir "eps\$ep\ep.json"
    if (-not (Test-Path -LiteralPath $j)) { return $false }
    try { $lib = (Get-Content -LiteralPath $j -Raw | ConvertFrom-Json).library; return [bool]($lib -and (Test-Path -LiteralPath $lib)) } catch { return $false }
}
function Get-PmmlFetchFiles { foreach ($d in @((Join-Path $InstallDir 'filter'), (Join-Path $StageDir 'filter'), $here)) { $s = Join-Path $d 'pmml-fetch.ps1'; $p = Join-Path $d 'ml-runtime-pin.json'; if ((Test-Path -LiteralPath $s) -and (Test-Path -LiteralPath $p)) { return @($s, $p) } }; return @() }
# The folders a fetch step filled (relative to <InstallDir>), listed in state.json "fetched", each with a manifest.txt
# written right after the fetch: status [-Verify] checks them as it checks the components. -Drop (or a folder that is
# not there) takes a folder off the list.
function Set-Fetched($state, [string[]]$rel, [switch]$Drop) {
    if ($DryRun) { return }
    $list = @(@(Get-StateValue $state 'fetched') | Where-Object { $_ -and $_ -notin $rel })
    foreach ($r in $rel) { $d = Join-Path $InstallDir $r; if (-not $Drop -and (Test-Path -LiteralPath $d)) { Write-Manifest $d @{ component = $r }; $list += $r } }
    Set-StateValue $state 'fetched' ([string[]]$list)
}
# The anime upscalers' weights (ArtCNN, CuNNy, AnimeSR), fetched by anime-models-fetch.ps1 against anime-models-pin.json
# (size + SHA-256; a mismatch is refused) into <InstallDir>\pmml\graphs\anime-sr, with the graphs this release ships
# (filter\anime-sr-graphs). -AnimeUpscalers No removes what an earlier install put there.
function Install-AnimeUpscalers($state) {
    $dest = Join-Path $InstallDir 'pmml\graphs\anime-sr'
    if ($AnimeUpscalers -eq 'No') {
        if ((Get-StateValue $state 'animeModels') -and (Test-Path -LiteralPath $dest)) {
            if ($DryRun) { Dry "would remove $dest" } else { Remove-Item -LiteralPath $dest -Recurse -Force; Get-ChildItem -LiteralPath (Split-Path -Parent $dest) -Filter 'sr_*.onnx' -File | Remove-Item -Force; $state.PSObject.Properties.Remove('animeModels'); Set-Fetched $state 'pmml\graphs\anime-sr' -Drop; Info "removed $dest" }
        } else { Info 'anime upscalers: not installed (-AnimeUpscalers No)' }
        return
    }
    $fetch = $null; $pin = $null; $graphs = $null
    foreach ($d in @((Join-Path $InstallDir 'filter'), (Join-Path $StageDir 'filter'), $here)) {
        if (-not $fetch -and (Test-Path -LiteralPath (Join-Path $d 'anime-models-fetch.ps1')) -and (Test-Path -LiteralPath (Join-Path $d 'anime-models-pin.json'))) { $fetch = Join-Path $d 'anime-models-fetch.ps1'; $pin = Join-Path $d 'anime-models-pin.json' }
        if (-not $graphs -and (Test-Path -LiteralPath (Join-Path $d 'anime-sr-graphs\anime-sr'))) { $graphs = Join-Path $d 'anime-sr-graphs' }
    }
    if (-not $fetch -or -not $graphs) { Warn 'anime upscalers: anime-models-fetch.ps1 / its pins / the graphs are not in this release: not installed'; return }
    Info 'anime upscalers: ArtCNN (MIT, GitHub release), CuNNy (LGPL-3.0, its repository), AnimeSR v2 (Apache-2.0, the authors'' Google Drive), pinned by SHA-256'
    if ($DryRun) { Dry "would run anime-models-fetch.ps1 -Dest $dest -Graphs $graphs"; return }
    $out = & $fetch -Pin $pin -Dest $dest -Graphs $graphs -Cache (Join-Path $InstallDir 'download\anime-models') 2>&1
    $rc = $LASTEXITCODE
    foreach ($l in @($out)) { if ("$l" -match '^(ok|fetch|anime-models)') { Info "  $l" } }
    if ($rc -ne 0) { Warn "anime upscalers: some files were not installed (exit $rc); the ones that are run, Auto skips the rest; run Repair to try again" }
    Set-StateValue $state 'animeModels' ((Get-Content -LiteralPath $pin -Raw | ConvertFrom-Json).files.Count)
    Set-Fetched $state 'pmml\graphs\anime-sr'
}
# ContentDetect's image model (CLIP ViT-B/32 image encoder, MIT, 168 MB, pinned by size and SHA-256) into <InstallDir>\pmml\content-model:
# the drawn-vs-not evidence that makes Auto's animation detection reliable; without it the hand-built cues decide alone
function Install-ContentModel($state) {
    $dest = Join-Path $InstallDir 'pmml\content-model'
    $fetch = $null; $pin = $null
    foreach ($d in @((Join-Path $InstallDir 'filter'), (Join-Path $StageDir 'filter'), $here)) {
        if (-not $fetch -and (Test-Path -LiteralPath (Join-Path $d 'anime-models-fetch.ps1')) -and (Test-Path -LiteralPath (Join-Path $d 'content-model-pin.json'))) { $fetch = Join-Path $d 'anime-models-fetch.ps1'; $pin = Join-Path $d 'content-model-pin.json' }
    }
    if (-not $fetch) { Warn 'content model: the fetch script or its pin is not in this release: not installed (animation is detected with the hand-built cues)'; return }
    Info 'content model: CLIP ViT-B/32 image encoder (OpenAI, MIT), pinned by SHA-256'
    if ($DryRun) { Dry "would fetch the content model into $dest"; return }
    $out = & $fetch -Pin $pin -Dest $dest -Cache (Join-Path $InstallDir 'download\content-model') 2>&1
    $rc = $LASTEXITCODE
    foreach ($l in @($out)) { if ("$l" -match '^(ok|fetch|anime-models)') { Info "  $l" } }
    if ($rc -ne 0) { Warn "content model: not installed (exit $rc); animation is detected with the hand-built cues; run Repair to try again" }
    else { Set-StateValue $state 'contentModel' 1; Set-Fetched $state 'pmml\content-model' }
}
# pmml-fetch.ps1's folders in <InstallDir>\pmml (its other items are files); the rest of pmml has other owners
$PmmlRuntimeDirs = @('pmml\ort', 'pmml\eps', 'pmml\winml', 'pmml\licenses')
function Install-PmmlRuntime($state) {
    $dir = Join-Path $InstallDir 'pmml'
    $gi = Get-GpuInfo
    $fam = Get-GpuFamily $gi
    $eps = @(Get-PmmlEps $fam $gi)
    $ours = [bool](Get-StateValue $state 'pmmlInstalled')
    $flavors = @('core')
    if (($Pmml -eq 'No' -or -not $eps.Count) -and $AnimeUpscalers -ne 'No') {
        # no PushFlow runtime here, but the anime upscalers want ONNX Runtime: the DirectML build (any DirectX 12 GPU)
        $eps = @(); $flavors = @('directml')
        Info "pmml runtime for the anime upscalers: ONNX Runtime with DirectML ($fam)"
    } elseif ($Pmml -eq 'No' -or -not $eps.Count) {
        Info $(if ($Pmml -eq 'No') { 'PushFlow runtime: not installed (-Pmml No); PushFlow runs on DirectML' } else { "PushFlow runtime: none needed for $fam (PushFlow runs on DirectML, pushcore's own session)" })
        if ($ours -and (Test-Path -LiteralPath $dir)) { if ($DryRun) { Dry "would remove the PushFlow runtime from $dir" } else { $ff = @(Get-PmmlFetchFiles); if ($ff.Count) { & $ff[0] -Pin $ff[1] -Out $dir -Remove }; $state.PSObject.Properties.Remove('pmmlInstalled'); Set-Fetched $state $PmmlRuntimeDirs -Drop; Info "removed the PushFlow runtime from $dir" } }
        return
    }
    $ff = @(Get-PmmlFetchFiles)
    if (-not $ff.Count) { Warn 'PushFlow runtime: pmml-fetch.ps1 / ml-runtime-pin.json not found: not installed'; return }
    $pins = Get-Content -LiteralPath $ff[1] -Raw | ConvertFrom-Json
    # G11: catalog EPs (amdgpu) come from Windows ML's catalog, not from pmml-fetch; they need the pinned Windows ML DLL
    $catalog = @($eps | Where-Object { Test-CatalogEp $pins $_ })
    $pinned = @($eps | Where-Object { -not (Test-CatalogEp $pins $_) })
    $winml = $catalog.Count -and $pins.winmlCatalog -and ("$($pins.winmlCatalog.sha256)" -match '^[0-9a-fA-F]{64}$' -or "$($pins.winmlCatalog.sha512)" -match '^[0-9a-fA-F]{128}$') -and (Get-CatalogEpTool)
    if ($catalog.Count -and -not $winml) { Info "PushFlow runtime: $($catalog -join ', ') needs Windows ML's EP catalog, which this build does not carry yet: DirectML stays" }
    $want = (@($flavors | ForEach-Object { "ort/$_ $($pins.onnxruntime.$_.version)" }) + @($eps | Where-Object { $winml -or $_ -notin $catalog } | ForEach-Object { "eps/$_ $($pins.eps.$_.version)" })) -join ', '
    $have = ''
    if (Test-Path -LiteralPath (Join-Path $dir 'fetched.json')) {
        try { $f = Get-Content -LiteralPath (Join-Path $dir 'fetched.json') -Raw | ConvertFrom-Json; $have = (@($f.ort.PSObject.Properties | ForEach-Object { "ort/$($_.Name) $($_.Value.version)" }) + @($f.eps.PSObject.Properties | Where-Object { $_.Value.version -ne 'catalog' -or $_.Value.unavailable -or (Test-CatalogEpPresent $dir $_.Name) } | ForEach-Object { "eps/$($_.Name) $($_.Value.version)" })) -join ', ' } catch { }
    }
    if ($have -eq $want) { Info "PushFlow runtime ($want) is already installed"; if (-not $DryRun) { Set-StateValue $state 'pmmlInstalled' $want; Set-Fetched $state $PmmlRuntimeDirs; Complete-PmmlArm64 $dir $state }; return }
    Info "PushFlow runtime for $fam`: $want (ONNX Runtime and the EP from nuget.org / pypi.org, pinned by SHA-256$(if ($catalog.Count) { '; AMD''s EP from Windows ML''s catalog' }))"
    Progress 93 'Installing PushFlow''s runtime for this GPU'
    if ($DryRun) { Dry "would run pmml-fetch.ps1 -Out $dir -Flavors $($flavors -join ',') -Eps $($pinned -join ',')$(if ($winml) { " -WinMl, then pmml_winml_ep.exe for $($catalog -join ',')" })"; return }
    # Windows on Arm: the ARM64 libraries (ONNX Runtime arm64, the QNN EP's libs\arm64) for the ARM64 mpv's ml engine
    $plat = if ((Get-NativeArch) -eq 'ARM64') { 'win-arm64' } else { 'win-x64' }
    $fa = @{ Pin = $ff[1]; Out = $dir; Platform = $plat; Flavors = $flavors; Eps = $pinned; Cache = (Join-Path $InstallDir 'download\pmml') }
    if ($winml) { $fa.WinMl = $true }
    $out = & $ff[0] @fa 2>&1
    $rc = $LASTEXITCODE
    foreach ($l in @($out)) { if ("$l" -match '^(ok|fetch|cached|skip|pmml-fetch)') { Info "  $l" } }
    Remove-Item -LiteralPath (Join-Path $InstallDir 'download\pmml') -Recurse -Force -ErrorAction SilentlyContinue
    if ($rc -ne 0) { Warn "PushFlow runtime not installed (pmml-fetch exit $rc): PushFlow runs on DirectML; run Repair to try again"; return }
    if ($winml) {
        $tool = Get-CatalogEpTool
        $fj = Join-Path $dir 'fetched.json'
        $rec = try { Get-Content -LiteralPath $fj -Raw | ConvertFrom-Json } catch { $null }
        foreach ($ep in $catalog) {
            # Windows downloads and installs the EP here on its first request (Windows Update delivery; can take minutes)
            Progress 94 'Asking Windows ML for AMD''s AI engine'
            $o = & $tool --winml (Join-Path $dir 'winml') --out (Join-Path $dir "eps\$ep") --id $ep --ep $pins.eps.$ep.epName --fallback 'MIGraphXExecutionProvider' 2>&1
            $trc = $LASTEXITCODE
            foreach ($l in @($o)) { if ("$l" -match '^(RESULT|ensure)') { Info "  $l" } }
            if ($trc -eq 0 -and $rec) { $rec.eps | Add-Member -NotePropertyName $ep -NotePropertyValue ([pscustomobject]@{ version = 'catalog'; library = 'Windows ML catalog' }) -Force }
            elseif ($trc -ne 0) {
                Info "  eps/$ep`: not available from Windows ML on this PC (exit $trc): PushFlow stays on DirectML"
                if ($rec) { $rec.eps | Add-Member -NotePropertyName $ep -NotePropertyValue ([pscustomobject]@{ version = 'catalog'; unavailable = $true; exit = $trc }) -Force }
            }
        }
        if ($rec) { $rec | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $fj -Encoding ASCII }
    }
    Set-StateValue $state 'pmmlInstalled' $want
    Set-Fetched $state $PmmlRuntimeDirs
    Info "PushFlow runtime installed in $dir"
    Complete-PmmlArm64 $dir $state -Fresh   # a new ONNX Runtime / QNN EP: measure again, which also rebuilds the NPU graph cache
}
# G15, Windows on Arm with PushMPC's ARM64 mpv: the rest the ml engine (PushFlow through pmml, the QNN EP) needs next to
# ONNX Runtime and the EP: pmml's graphs (shipped in the mpv build), the PushFlow models (the installed runtime's, through
# the MlModels setting: no second copy), and the measurement Auto decides with (pmml_cli auto: every EP x tier on this
# PC, each in its own process, at the sizes the engine looks up; pmml-autobench.json). Without a measurement the engine
# leaves PushFlow out and the portable GPU engine runs. Runs at install and update only (never during playback).
function Complete-PmmlArm64([string]$dir, $state, [switch]$Fresh) {
    if ((Get-NativeArch) -ne 'ARM64') { return }
    $mpv = Join-Path $InstallDir 'mpv-native'
    $cli = Join-Path $mpv 'pmml_cli.exe'
    if (-not (Test-Path -LiteralPath $cli)) { Info "PushFlow on this PC's NPU: PushMPC's ARM64 mpv is not installed (its ml engine is what uses it)"; return }
    if ($DryRun) { Dry "would copy pmml's graphs into $dir\graphs, point MlModels at the runtime's PushFlow models and measure with pmml_cli auto"; return }
    $g = Join-Path $mpv 'pmml-graphs'
    if (Test-Path -LiteralPath $g) { New-Item -ItemType Directory -Force (Join-Path $dir 'graphs') | Out-Null; Copy-Item (Join-Path $g '*.onnx') (Join-Path $dir 'graphs') -Force }
    # O4: the int8 networks for the NPU that passed their accuracy gate in CI (pmml-qdq.yml), with their reports; pmml's
    # qnn-split candidate uses one only when its report says pass (Auto then takes it only where it is the faster fit)
    $q = Join-Path $mpv 'pmml-qdq'
    if (Test-Path -LiteralPath $q) { New-Item -ItemType Directory -Force (Join-Path $dir 'qdq') | Out-Null; Copy-Item (Join-Path $q 'pushflow-*-qdq.*'), (Join-Path $q 'NOTICE.txt'), (Join-Path $q 'RIFE_LICENSE.txt') (Join-Path $dir 'qdq') -Force -ErrorAction SilentlyContinue }
    $models = Join-Path (Join-Path (Join-Path $InstallDir 'runtime') $PushFlow.Rel) 'models'
    if (-not (Test-Path -LiteralPath (Join-Path $models 'pushflow-fast.onnx'))) { Warn "PushFlow on this PC's NPU: the PushFlow models are not installed ($models): the portable GPU engine runs"; return }
    if (-not $NoRegister) {
        New-RegKey $PmKey
        foreach ($kv in @(@('MlModels', $models, 'mlModelsSet'), @('MlRuntime', $dir, 'mlRuntimeSet'))) {
            $cur = (Get-ItemProperty $PmKey -Name $kv[0] -ErrorAction SilentlyContinue).($kv[0])
            if (-not $cur) { Set-ItemProperty $PmKey -Name $kv[0] -Value $kv[1]; Set-StateValue $state $kv[2] $kv[1] }
        }
    }
    # pmml_cli keeps its results per device + driver + size: a measured PC is not measured again until its driver changes
    # (or, -Fresh, a new ONNX Runtime / QNN EP). Its probes also write the QNN EP context cache (<pmml>/ep-context: the
    # compiled NPU / GPU graphs, keyed by model, device + driver, EP and ONNX Runtime versions), so playback skips the compile
    Progress 95 'Measuring PushFlow on this PC (NPU and GPU)'
    # --vfg: VFG-EMA's candidates too (Experimental; pushcore's x64 route has no VFG off NVIDIA): pmml finds its weights in
    # the AMD package's runtime\amd-vfg (installed on every non-NVIDIA GPU); each candidate must pass its correctness gate
    foreach ($size in '1280x720', '1920x1080', '3840x2160') {
        $o = & $cli auto --runtime $dir --models $models --graphs (Join-Path $dir 'graphs') --size $size --fps 23.976 --mult 4 --cache $dir --vfg @(if ($Fresh) { '--refresh' }) 2>&1
        $rc = $LASTEXITCODE
        foreach ($l in @($o) | Select-Object -Last 3) { Info "  pmml_cli auto $size`: $l" }
        if ($rc -ne 0) { Info "  pmml_cli auto $size`: exit $rc (no candidate ran: the portable GPU engine runs at this size)" }
    }
}
# PushFlow's EP for pushcore: the pmml Auto benchmark's measurement when this card has one (pmml-autobench.json: the
# backend with the fastest network among the candidates that ran), else pmml's order without a measurement (trt-rtx,
# then dml, ...): TensorRT-RTX on an NVIDIA RTX card when its EP is installed. DirectML is pushcore's own default (no
# pmml.txt then).
function Get-PmmlChoice([string]$rt, [string]$fam, $g) {
    if (-not $rt) { return @{ backend = ''; why = 'no pmml runtime installed: PushFlow on DirectML (pushcore''s own session)' } }
    # G15: on Windows on Arm the pmml runtime is ARM64 (the ARM64 mpv's ml engine); pushcore is x64 under emulation
    if ((Get-NativeArch) -eq 'ARM64') { return @{ backend = ''; why = 'Windows on Arm: the pmml runtime is ARM64 (PushMPC''s ARM64 mpv); pushcore (x64, emulated) keeps DirectML' } }
    $cache = Join-Path $rt 'pmml-autobench.json'
    if (Test-Path -LiteralPath $cache) {
        try {
            $j = Get-Content -LiteralPath $cache -Raw | ConvertFrom-Json
            $entries = @($j.entries.PSObject.Properties | Where-Object { -not $g.Name -or $_.Name -like "*$($g.Name)*" })
            $best = $null
            foreach ($e in $entries) { foreach ($r in $e.Value.results.PSObject.Properties) { $v = $r.Value; if ($v.ok -and $v.netMs -gt 0 -and (-not $best -or $v.netMs -lt $best.netMs)) { $best = $v } } }
            if ($best) {
                $b = ($best.candidate -split '\|')[0]
                return @{ backend = $(if ($b -match ':dml:') { '' } else { $b }); why = "pmml's measurement on this card: $($best.candidate) ($([math]::Round($best.netMs, 1)) ms per network run)" }
            }
        } catch { }
    }
    if ($fam -like 'RTX*' -and (Test-Path -LiteralPath (Join-Path $rt 'eps\trt-rtx\ep.json'))) { return @{ backend = 'ort:core:trt-rtx:0'; why = 'NVIDIA RTX with the TensorRT-RTX EP installed (pmml''s order without a measurement: trt-rtx before dml)' } }
    # GeForce GTX 16 / MX450 / MX550 (Turing, SM 7.5: TensorRT-RTX's oldest supported architecture): the same as RTX;
    # pushcore goes back to DirectML when the EP does not load or its session fails
    if ($fam -eq 'GTX' -and $g -and (Test-Gtx16 $g) -and (Test-Path -LiteralPath (Join-Path $rt 'eps\trt-rtx\ep.json'))) { return @{ backend = 'ort:core:trt-rtx:0'; why = 'GeForce GTX 16 / MX450 / MX550 (Turing, SM 7.5) with the TensorRT-RTX EP installed (DirectML when its session fails)' } }
    # Intel: OpenVINO's GPU plugin uses the XMX engines DirectML does not reach (Auto's default table for Arc / Xe)
    if ($fam -eq 'Intel' -and (Test-Path -LiteralPath (Join-Path $rt 'eps\openvino\ep.json'))) { return @{ backend = 'ort:core:openvino:0'; why = 'Intel GPU with the OpenVINO EP installed (Auto''s default for Arc / Xe: OpenVINO uses the XMX engines)' } }
    return @{ backend = ''; why = 'pmml''s order without a measurement keeps DirectML on this GPU' }
}
# The plan: one row per route, plus what Setup offers (FSR SDK 2.4) and pmml.txt
function Get-AutoPlan {
    $g = Get-GpuInfo
    $fam = Get-GpuFamily $g
    $rtx = $fam -like 'RTX*'
    $nvofa = Test-Nvofa $g $fam
    $fg = switch ($fam) {
        'RTX 50' { 'NVIDIA VFG (Medium, High when it fits; up to 16x), then DLSS-G, PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'RTX 40' { 'NVIDIA VFG (Medium, High when it fits; up to 16x), then DLSS-G, PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'RTX 30' { 'NVIDIA VFG (RTX 30 port, on by default), then DLSS-G (unlocked), PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'RTX 20' { 'DLSS-G, then PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'GTX' { if ($nvofa) { 'PushFlow, then NVIDIA optical flow + warp, FSR 3.1 FG (a slower card starts with the optical flow / FSR until PushFlow''s speed test has run)' } else { 'PushFlow, then FSR 3.1 FG (a slower card starts with FSR until PushFlow''s speed test has run)' } }
        'RX 9000' { 'PushFlow, then FSR 3.1 / FSR 4 frame generation, AMD FRC' }
        { $_ -in 'RX 7000', 'RX 6000', 'RX 5000', 'Radeon' } { 'PushFlow, then FSR 3.1 FG, AMD FRC' }
        'Intel' { 'PushFlow, then FSR 3.1 FG (XeSS-FG and Intel VPL interpolation after their self-tests)' }
        'other' { 'PushFlow, then FSR 3.1 FG' }
        default { '' }
    }
    $sr = switch ($fam) {
        { $_ -like 'RTX*' } { 'RTX Video Super Resolution (and RTX Video HDR for SDR video on an HDR display)' }
        'GTX' { if (Test-Gtx16 $g) { 'RTX Video Super Resolution on GTX 16 (unlock, after its self-test), else NIS' } else { 'NIS' } }
        'RX 9000' { 'FSR 4.1 (RTX VSR through ZLUDA after its self-test)' }
        'RX 7000' { 'FSR 4.1 INT8 (RTX VSR through ZLUDA after its self-test)' }
        'RX 6000' { 'FSR 4.1 INT8 through AMD FSR SDK 2.4 (offered by Setup) with AMD driver 26.10.1 or newer; FSR 3.1 with an older driver or without the SDK' }
        { $_ -in 'RX 5000', 'Radeon' } { 'FSR' }
        'Intel' { 'NIS (Intel VPL super resolution after its self-test)' }
        'other' { 'NIS' }
        default { '' }
    }
    $pushflow = Test-Path -LiteralPath (Join-Path (Join-Path $InstallDir 'runtime') $PushFlow.Rel)
    $rt = Find-PmmlRuntime
    $pm = Get-PmmlChoice $rt $fam $g
    $hwGpu = $fam -ne 'none'
    # pushcore on this GPU (backend.h PushcoreUsable: RTX, or any DirectX 12 hardware GPU with a GPU frame generation method)
    $dshow = if ($hwGpu) { "pushcore: $fg; upscaling: $sr" } else { 'pushcore needs a DirectX 12 hardware GPU: none found (the filter passes video through)' }
    $mpv = if ($hwGpu) { "pushcore through VapourSynth (the same Auto as the filter): $fg; upscaling: $sr" }
           elseif ($rt) { 'ml: PushFlow through pmml' }
           else { 'portable: the GPU engine on a Vulkan device, else the CPU engine (about 2x at 1080p)' }
    $fsrOffer = $fam -in 'RX 6000', 'RX 7000', 'RX 9000'
    return [pscustomobject][ordered]@{
        gpu = $(if ($g.Name) { $g.Name } else { 'none' }); gpuVendor = ('{0:X4}' -f [int]$g.Vendor); gpuDevice = ('{0:X4}' -f [int]$g.Device); gpuDriver = $g.Driver; gpuSource = $g.Source
        family = $fam; runtimePackage = $GpuVendor
        directshow = $dshow; mpv = $mpv
        vlc = $(if (-not (Find-VlcExe)) { 'VLC not found (Setup adds the VLC module when VLC is installed)' }
                elseif ($hwGpu) { "the VLC module on pushcore: $fg; upscaling: VLC's own (RTX Video Super Resolution, Intel VPL or NIS)" }
                else { 'the VLC module on the portable engine (a Vulkan GPU, else the CPU)' })
        pushflow = $(if ($pushflow) { 'installed' } else { 'not installed' })
        pmmlRuntime = $rt; pmmlBackend = $pm.backend; pmmlWhy = $pm.why; pmmlEps = (@(Get-PmmlEps $fam $g) -join ',')
        fsrSdk240 = $(if ($fsrOffer) { if ($FidelityFx -eq 'Package') { 'offered, declined (the package''s FSR SDK 2.3 set)' } else { 'on: AMD FSR SDK 2.4.0 (FSR 4.1 INT8 upscaling)' } } else { 'not for this GPU' })
    }
}
function Show-AutoPlan($p) {
    Info "GPU: $($p.gpu) [$($p.gpuVendor):$($p.gpuDevice)] (family $($p.family); from $($p.gpuSource))"
    Info "Engine for MPC-HC / MPC-BE / PotPlayer: $($p.directshow)"
    Info "Engine for mpv and mpv-based players: $($p.mpv)"
    Info "PushFlow's ONNX Runtime EP: $(if ($p.pmmlBackend) { $p.pmmlBackend } else { 'DirectML' }) ($($p.pmmlWhy))"
    Info "AMD FSR SDK 2.4: $($p.fsrSdk240)"
}
# pmml.txt beside PushFlow's models (<InstallDir>\runtime\runtime\experimental\pushflow: the runtime component keeps the
# package's runtime\ folder): pushcore reads runtime= and backend= from it (the engine patch named in scripts/engine-pin.json,
# pmmlChoice); without it, or with dml, PushFlow runs on its own DirectML session.
function Write-PmmlChoice($p, $state) {
    $dir = Join-Path (Join-Path $InstallDir 'runtime') $PushFlow.Rel
    $file = Join-Path $dir 'pmml.txt'
    if (-not $p.pmmlBackend) {
        if (Test-Path -LiteralPath $file) { if ($DryRun) { Dry "would remove $file" } else { Remove-Item -LiteralPath $file -Force; Info 'pmml.txt removed (DirectML is the choice now)' } }
        Info "pmml.txt: not written ($($p.pmmlWhy))"
        return
    }
    if (-not (Test-Path -LiteralPath $dir)) { Info "pmml.txt: not written (PushFlow is not installed in $dir)"; return }
    $text = "# written by PushMPC Setup from Auto's choice: $($p.pmmlWhy)`r`nruntime=$($p.pmmlRuntime)`r`nbackend=$($p.pmmlBackend)`r`n"
    if ($DryRun) { Dry "would write $file (backend=$($p.pmmlBackend))"; return }
    [IO.File]::WriteAllText($file, $text, (New-Object System.Text.UTF8Encoding($false)))
    Info "pmml.txt written: backend=$($p.pmmlBackend), runtime=$($p.pmmlRuntime)"
    # the mpv route's ml backend finds the same runtime (vsplugin ReadSetting MlRuntime)
    if (-not $NoRegister) {
        $cur = (Get-ItemProperty $PmKey -Name MlRuntime -ErrorAction SilentlyContinue).MlRuntime
        if (-not $cur) { New-RegKey $PmKey; Set-ItemProperty $PmKey -Name MlRuntime -Value $p.pmmlRuntime; Set-StateValue $state 'mlRuntimeSet' $p.pmmlRuntime }
    }
}
function Save-AutoPlan($p) {
    if ($DryRun) { return }
    $p | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $InstallDir 'auto-plan.json') -Encoding UTF8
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
    $mb = Get-Content -LiteralPath (Join-Path $fd $mbName) -Raw | ConvertFrom-Json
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

# ------------------------------------------------------------------------------------------------ the one apply path
# install, update, apply-pending, rollback and the mpv route's vsplugin: PushMpcUpdater.exe --apply installs pending.json's entries (every file's SHA-256, the swap
# in unit order, the self-tests, rollback on failure). It moves each staged folder, so one outside staging\ is copied
# there first. Returns its exit code: 0 installed, 2 in use or not yet (pending.json stays), else failed (Fail); -Alone
# (rollback) never writes over a waiting update's pending.json: 3, nothing done; -Now (install, rollback): in use = not
# left for later (pending.json and the staged copies removed, the status as before) and Fail naming the holder; nothing
# to install (-Install, Setup's own units: --setup): every installed unit is checked (Setup asks --kept first, before fetching);
# -Setup (Setup's own units, id=version|...): a waiting unit Setup carries a same or newer version of is dropped, and a failed
# one is rolled back and dropped (a warning, Setup goes on).
function Invoke-UpdaterApply([object[]]$entries, [switch]$Alone, [switch]$Now, [string]$Setup, [switch]$Install) {
    if ($Alone -and (Test-Path (Join-Path $InstallDir 'pending.json'))) { return 3 }
    if ($DryRun) { Dry "would put $(($entries | ForEach-Object name) -join ', ') in pending.json and run PushMpcUpdater.exe --apply"; return -1 }
    $tool = @((Join-Path $InstallDir 'PushMpcUpdater.exe'), (Join-Path $InstallDir 'filter\PushMpcUpdater.exe')) | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $tool) { Fail 'PushMpcUpdater.exe is not installed: run Setup again to repair PushMPC.' }
    $stg = [IO.Path]::GetFullPath((Join-Path $InstallDir 'staging'))
    foreach ($e in $entries) {
        if (-not ([IO.Path]::GetFullPath($e.staging) + '\').StartsWith("$stg\", [StringComparison]::OrdinalIgnoreCase)) {
            $to = Join-Path $stg "$($e.name)-$($e.version)"
            if (Test-Path $to) { Remove-Item $to -Recurse -Force }
            New-Item -ItemType Directory -Force $stg | Out-Null
            Copy-Item $e.staging $to -Recurse; $e.staging = $to
        }
    }
    [IO.File]::WriteAllText((Join-Path $InstallDir 'pending.json'), (ConvertTo-Json -InputObject @($entries)), (New-Object Text.UTF8Encoding $false))
    $a = @('--apply', '--install-dir', "`"$InstallDir`"") + @(if ($NoRegister) { '--no-register' }) +
         @(if ($Install) { '--setup' }) + @(if ($Setup) { '--superseded-by', "`"$Setup`"" })
    $st = Get-ItemProperty $UpdKey -ErrorAction SilentlyContinue
    $rc = (Start-Process -FilePath $tool -ArgumentList $a -Wait -PassThru -WindowStyle Hidden).ExitCode
    $script:UpdMessage = (Get-ItemProperty $UpdKey -Name Message -ErrorAction SilentlyContinue).Message   # exit 2: names the holder
    if ($rc -ne 0 -and $rc -ne 2 -and $Setup) { Warn "$UpdMessage The waiting update was dropped; Setup installs its own." }
    elseif ($rc -ne 0 -and $rc -ne 2) { Fail "$UpdMessage (updater exit $rc)" }
    if ($rc -eq 2 -and $Now) {
        Remove-Item (@(Join-Path $InstallDir 'pending.json') + @($entries | ForEach-Object staging)) -Recurse -Force -ErrorAction SilentlyContinue
        foreach ($n in 'Status', 'Message', 'AvailableVersion') { if ($null -ne $st.$n) { Set-ItemProperty $UpdKey $n $st.$n } else { Remove-ItemProperty $UpdKey $n -ErrorAction SilentlyContinue } }
        Fail "PushMPC is $(if ($UpdMessage -match '\((in use by .+)\)\.$') { $Matches[1] } else { 'in use' }): close it first, then try again."
    }
    return $rc
}
# what pending.json holds (apply-pending; -First: Setup and mpv-apply run it before their own apply, which must not write
# over a waiting update, so a held one stops them)
function Invoke-PendingApply([switch]$First, [string]$Setup) {
    $p = Join-Path $InstallDir 'pending.json'
    if (-not (Test-Path $p)) { return 0 }
    # (Windows PowerShell 5.1's ConvertFrom-Json returns a JSON array as one object: unrolled)
    $rc = Invoke-UpdaterApply @(Get-Content $p -Raw | ConvertFrom-Json | ForEach-Object { $_ }) -Setup $Setup
    if ($rc -eq 2) { Warn $UpdMessage } elseif ($rc -eq 0) { Info $UpdMessage }
    if ($rc -eq 2 -and $First) { Fail 'A downloaded update is waiting and PushMPC is in use: close it first, then run Setup again.' }
    return $rc
}

function Show-Selection([string]$from) {
    Step "Files of each component (from $from)"
    $total = 0
    foreach ($n in $Components) {
        $m = Read-Manifest (Join-Path $from $n)
        if (-not $m -and $n -eq 'runtime') {
            Info ("runtime {0} : not part of the release; {1} files + licence texts extracted from Veyra's {2}" -f $Runtime.Version, $RuntimeFiles.Count, $Runtime.Asset)
            continue
        }
        if (-not $m) { Warn "$n : not staged"; continue }
        $sum = ($m.files | Measure-Object Size -Sum).Sum
        $total += $sum
        Info ("{0} {1} : {2} files, {3:N1} MB" -f $n, $m.kv['version'], $m.files.Count, ($sum / 1MB))
        $groups = $m.files | Group-Object { if ($_.Rel -like 'shaders\*') { 'shaders\*.dxil' } elseif ($_.Rel -like 'licenses\*') { 'licenses\*' } else { $_.Rel } }
        foreach ($g in $groups) { Info ("      {0,-60} {1,10:N0} bytes{2}" -f $g.Name, (($g.Group | Measure-Object Size -Sum).Sum), $(if ($g.Count -gt 1) { " ($($g.Count) files)" } else { '' })) }
    }
    Info ("total {0:N1} MB" -f ($total / 1MB))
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
        $state.installed = (Get-Date).ToString('s')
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
        $rel = Get-Content $rmPath -Raw | ConvertFrom-Json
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
        if ((Test-Path $ax) -and (Test-Path 'HKCU:\Software\PushMPC\NvBackup')) {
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
        $mm = Get-StateValue $state 'mlModelsSet'
        if ($mm -and -not $DryRun -and (Get-ItemProperty $PmKey -Name MlModels -ErrorAction SilentlyContinue).MlModels -eq $mm) { Remove-ItemProperty $PmKey -Name MlModels -ErrorAction SilentlyContinue }
        # the pmml runtime path Setup gave the mpv route (only when Setup set it)
        $ml = Get-StateValue $state 'mlRuntimeSet'
        if ($ml -and -not $DryRun -and (Get-ItemProperty $PmKey -Name MlRuntime -ErrorAction SilentlyContinue).MlRuntime -eq $ml) { Remove-ItemProperty $PmKey -Name MlRuntime -ErrorAction SilentlyContinue }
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
            if ($DryRun) { Dry 'would remove HKCU\Software\PushMPC' }
            elseif (Test-Path 'HKCU:\Software\PushMPC') {
                # an NVIDIA profile backup that could not be restored stays (after a restore it is gone already)
                if (Test-Path 'HKCU:\Software\PushMPC\NvBackup') {
                    Get-ChildItem 'HKCU:\Software\PushMPC' | Where-Object { $_.PSChildName -ne 'NvBackup' } | Remove-Item -Recurse -Force
                    Get-Item 'HKCU:\Software\PushMPC' | Select-Object -ExpandProperty Property | ForEach-Object { Remove-ItemProperty 'HKCU:\Software\PushMPC' -Name $_ }
                    Warn 'Settings removed; HKCU\Software\PushMPC\NvBackup kept (the NVIDIA profile was not restored)'
                } else { Remove-Item 'HKCU:\Software\PushMPC' -Recurse -Force; Info 'Settings removed' }
                if ($pinKeep) { New-RegKey $PmKey; Set-ItemProperty $PmKey -Name HdrPinStore -Value $pinKeep }
            }
        }
        Progress 60 'Removing the files'
        # pmml: the PushFlow runtime Setup installed (a folder someone else put there stays); cache: the filter's compiled shaders
        foreach ($d in @('filter', 'core', 'runtime', 'previous', 'staging', 'download', 'cache') + @(if (Get-StateValue $state 'pmmlInstalled') { 'pmml' })) {
            $p = Join-Path $InstallDir $d
            if (Test-Path $p) { if ($DryRun) { Dry "would remove $p" } else { Remove-Item $p -Recurse -Force } }
        }
        foreach ($f in @('state.json', 'pending.json', 'auto-plan.json', 'recheck-declined.txt')) { $p = Join-Path $InstallDir $f; if ((Test-Path $p) -and -not $DryRun) { Remove-Item $p -Force } }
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
        if ($ReleaseManifest) { $r = Get-ReleaseRuntime (Get-Content (Resolve-Path $ReleaseManifest).Path -Raw | ConvertFrom-Json); if ($r) { $pkg = $r } }
        $out = [ordered]@{ vendor = $GpuVendor; 'runtime-version' = $pkg.Version; 'runtime-asset' = $pkg.Asset; 'runtime-url' = $pkg.Url; 'runtime-sha256' = $pkg.Sha256
                           'runtime-file' = (Join-Path $InstallDir "download\$($pkg.Asset)") }
        if (Test-RuntimeCurrent (Join-Path $InstallDir 'runtime') $pkg -Package) { $out.runtime = 'current' }   # the overlays: a small fetch by install
        elseif (Test-RuntimeCurrent (Join-Path $StageDir 'runtime') $pkg -Package) { $out.runtime = 'staged' }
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
        if (-not $ReleaseManifest) { Fail 'prepare-runtime needs -ReleaseManifest <release.json>' }
        $pkg = Get-ReleaseRuntime (Get-Content (Resolve-Path $ReleaseManifest).Path -Raw | ConvertFrom-Json)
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
        foreach ($n in @('potEntry', 'potOverrideCreated', 'potDisabledVapourSynth', 'potLavEntry')) { if ($state.PSObject.Properties[$n]) { $state.PSObject.Properties.Remove($n) } }
        Write-State $state
    }
    'mpcbe-remove' {
        $state = Read-State
        Remove-MpcBeEntry $state
        foreach ($n in @('mpcBeEntry', 'mpcBeDisabledVapourSynth')) { if ($state.PSObject.Properties[$n]) { $state.PSObject.Properties.Remove($n) } }
        Write-State $state
    }
}
exit 0
