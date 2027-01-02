<#
  PushMPC installer: per user, no administrator rights, no PushFPS installation needed.

  Usage:
    pushmpc-install.ps1 install   [-StageDir <dir>] [-InstallDir <dir>] [-PackageCache <dir>]
                                  [-ExperimentalExtras Yes|No] [-DryRun] [-NoMpcHc]
    pushmpc-install.ps1 update    -ReleaseManifest <release.json> [-PackageCache <dir>] [-AllowUnsigned] [-DryRun]
    pushmpc-install.ps1 apply-pending          (finish an update that waited for MPC-HC to close)
    pushmpc-install.ps1 rollback  -Component filter|core
      (install, update, apply-pending and rollback all through PushMpcUpdater.exe --apply, the one apply path: checks, self-tests, rollback on failure)
    pushmpc-install.ps1 uninstall [-KeepSettings]
    pushmpc-install.ps1 status    [-Verify]
  Used by PushMPC-Setup.exe and PushMpcUpdater.exe (-Machine: "@@kind|text" lines instead of coloured text):
    pushmpc-install.ps1 plan            what this PC gets: the engine, the parts (no change)
    pushmpc-install.ps1 vc-files        Microsoft's Visual C++ files beside the installed parts that need them (after the component engine brought parts)
    pushmpc-install.ps1 autoplan [-Apply]  Auto's engine choice for this PC per player route (-Apply: write auto-plan.json
                                        and pmml.txt as install does, e.g. after a GPU change)
  What install does on its own, with no questions: every player it finds gets PushMPC's native route (MPC-HC, MPC-BE,
    PotPlayer; the mpv family through mpv-integration.ps1, Stremio and Plex included; VLC when the build has the VLC
    module), every part this PC can use comes from its maker through the component engine (schema/components.json: its plan for this graphics
    card; -Pmml, -Xess, -AnimeUpscalers, -ExperimentalExtras or -ComponentChoice leave some out), Auto's engine choice is logged and
    saved as auto-plan.json, PushFlow's pmml.txt is written from it, and capture mode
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
    pushmpc-install.ps1 stage     [-StageDir <dir>] [-RequireNvof]
                                  (-RequireNvof: fail when pushcore.dll is built without NVIDIA optical flow; release.yml)
    pushmpc-install.ps1 package   [-StageDir <dir>] [-ReleaseDir <dir>]

  Release model: PushMPC never ships NVIDIA's files. A PushMPC release holds the filter, the core and this installer.
  Everything else pushcore loads (FFmpeg, the NVIDIA, AMD and Intel components, the models) is a part of the component engine: downloaded from its
  maker's own address when it is installed, each file checked against its pinned SHA-256 and, for a signed one, its maker's signature. -PackageCache <dir>:
  a folder that may hold those downloads already; a PushFPS or Veyra on this PC may hold the files too (-NoExisting: not looked at).

  Layout (%LOCALAPPDATA%\PushMPC), one versioned component per folder, each with manifest.txt:
    filter\    PushMpcFilter.ax + PushMpcExit.dll           (registered per user from this path)
    app\       this script and its parts, the updater, the companion app
    lists\     what is downloaded and checked by (pins); auto-data\  Auto's types and presets
    core\      pushcore.dll + shaders\*.dxil                (built from the PushFPS source named in its manifest)
    runtime\, pmml\, vapoursynth\   the parts (schema/components.json folder; what is installed, file by file: components-state.json)
    previous\<component>\   the version before the last swap (rollback)
    staging\<component>-<version>\   an update waiting for MPC-HC to close (pending.json)
    state.json  what this installer changed outside its folder (MPC-HC / MPC-BE entries, a VapourSynth entry it disabled)
  manifest.txt: key=value lines, then "file <sha256> <size> <relative path>" per file.

  Works with Windows PowerShell 5.1 and PowerShell 7.
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0, Mandatory = $true)]
    [string]$Action,   # checked once the players table is loaded (the test actions come from it)
    [string]$Part = '',   # step-install / step-uninstall: which setup step
    [string]$StageDir = '',
    [string]$InstallDir = '',   # default: the data root from the names table (filled after it loads)
    # a folder that may already hold the parts' downloads (each checked by its SHA-256 before use); no default
    [string]$PackageCache = '',
    [string]$ReleaseDir = '',
    # release packaging only: the folder with the release's Linux and macOS downloads (*-<version>.tar.gz), listed in release.json
    [string]$Downloads = '',
    [ValidateSet('Yes', 'No')]
    [string]$ExperimentalExtras = 'Yes',   # unlocks and community ports are on by default (No leaves them out)
    # Intel's XeSS DLLs (XeSS SR, XeSS frame generation, XeLL; the catalogue's xess row, Intel SDK 3.0.2, pinned, Intel-signed) into
    # runtime\runtime_local\intel\experimental: Auto = on an Intel GPU, and on the GPUs without a better frame generation or
    # upscaler (GeForce GTX, Radeon RX 5000 and older, other GPUs; XeSS runs on every Shader Model 6.4 GPU, XeSS SR on DP4a),
    # unless both unlocks XessFg and XessSr are switched off; Yes = on any GPU; No = never. pushcore's self-tests decide.
    [ValidateSet('Auto', 'Yes', 'No')]
    [string]$Xess = 'Auto',
    # never take files from a PushFPS or Veyra on this PC
    [switch]$NoExisting,
    [string]$ReleaseManifest = '',
    [string]$Component = 'filter',   # rollback: the part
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
    [string]$PartPins = '',
    # the folder of the lists part to read (the updater names the release's own); default: beside this script's part
    [string]$ListsDir = '',
    # VLC: skip it; stage: the VLC module build (libpushmpc_plugin.dll; staged as vlc\ with pushmpc-vlc.ps1)
    [switch]$NoVlc,
    [string]$VlcPlugin = '',
    # stage: the VLC module's pushcore bridge (pm_pushcore.dll, vlc-plugin.yml's bridge-win64) and its Direct3D 11 output
    # (libpushmpc_d3d11_plugin.dll; default: next to -VlcPlugin), staged beside the plugin
    [string]$VlcBridge = '',
    [string]$VlcD3d11 = '',
    # stage: the Kodi add-on package (kodi-addon.yml's artifact: kodi21\inputstream.pushmpc, kodi22\inputstream.pushmpc),
    # staged as kodi-addon\ with routes\kodi\install\install.ps1; install: -NoKodi skips it
    [string]$KodiPackage = '',
    [switch]$NoKodi,
    # stage: the Plex proxy build (mpv.yml's plexnative artifact: avfilter-8.dll, pushmpc-avfilter-8.*.dll,
    # pushmpc_engine.dll), staged as plexnative\ with routes\mpv\install\pushmpc-plex-native.ps1
    [string]$PlexNative = '',
    # PushMPC's own mpv build for Windows (mpv.yml) and for Windows on Arm: stage: their folders (the part mpv-build, a package of
    # its own per processor, fetched when wanted: Setup does not carry it); install: -MpvBuild Auto (default) installs it when
    # an mpv-family player is found (mpv, mpv.net, MPC-QT, Jellyfin Desktop, Stremio), Yes always, No never (Setup's
    # checkbox). Players with their own libmpv then get PushMPC's (-LibmpvSwap Auto | No; pushmpc-libmpv.ps1).
    [string]$MpvBuildDir = '',
    [string]$MpvBuildArm64Dir = '',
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
    # Yes asks for it again after a No. -Pmml, -Xess and -ExperimentalExtras No are kept as the component engine's by:user records (Auto at a repair keeps them)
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
    [switch]$NoElevate,   # recheck: what needs administrator permission waits for the next player start
    [switch]$NoRegister,
    [switch]$NoTask,
    # stage: the updater build (default <repo>\build\updater\bin\PushMpcUpdater.exe)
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
. (Join-Path $PSScriptRoot 'pm_modules.ps1')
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
$Actions = @('stage', 'package', 'install', 'update', 'apply-pending', 'rollback', 'uninstall', 'status', 'plan', 'vc-files', 'autoplan', 'recheck', 'step-install', 'step-uninstall')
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
# Setup's parts from what travels with this script in every package (pm_names.ps1 $PmShip.app: flat beside it, paths from the
# repo's scripts folder), loaded here into this scope: the shared part (scripts/pm_install*.ps1) and one part per player route
foreach ($setupPart in @($PmShip.app -like '*pm_install*.ps1')) {
    $setupPartFile = @((Join-Path $PSScriptRoot (Split-Path -Leaf $setupPart)), (Join-Path $PSScriptRoot $setupPart)) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $setupPartFile) { Fail "$(Split-Path -Leaf $setupPart) is missing next to ${PSCommandPath}: run the Setup again" }
    . $setupPartFile
}
# the roots from the table: the per-user data root (the -InstallDir default; mpv's NVIDIA runtime lives under it whatever
# -InstallDir says) and the machine-wide root (made elevated: the Plex proxy records)
$PmDataRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kDataRootWin)
$PmMachineRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kMachineRootWin)
if (-not $InstallDir) { $InstallDir = $PmDataRoot }
foreach ($v in 'StageDir', 'InstallDir', 'PackageCache', 'ReleaseDir', 'Downloads') { if ($p = Get-Variable $v -ValueOnly) { Set-Variable $v (Get-FullPath $p) } }   # whole from here on: .NET and the programs Setup starts read them too
$StartMenu = Get-StartMenuDir $StartMenu
# Setup's own settings key (MlRuntime, MlModels, Unlocks): the one registry root (pm_names.ps1: env PUSHMPC_REG_ROOT, else the
# table's), so a test run on its own root never sees (or changes) this PC's own values; the updater inherits the env.
$PmKey = "HKCU:\$PmRegRoot"
if ($PmRegRoot -ne $PmNames.kRegRoot) { $NoTask = $true }   # the logon tasks are the real install's (logic/update OwnsTask)
$UpdKey = "$PmKey\$($PmNames.kRegSubUpdate)"   # the updater's status key
$ProgressPreference = 'SilentlyContinue'

# ------------------------------------------------------------------------------------------------ constants
$PushMpcRepo = 'https://github.com/CptPakundo/PushMPC'
# Future update feed (not used yet: "update" takes a local -ReleaseManifest for now).
$UpdateFeed = "$PushMpcRepo/releases/latest/download/release.json"
$FilterClsid = '{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}'
$VapourSynthClsid = '{3AB7506B-FC4A-4144-8EE3-A97FAB4F9CB3}'
$Components = @($Parts.Keys | Where-Object { $Parts[$_].install -ne 'if-present' })   # what every install has (a player's part: its step)

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
# Run from an unpacked release (its list and the other parts beside this script's folder): that is the stage. From an install or a source
# checkout: <repo>\stage\PushMPC.
if (-not $StageDir) {
    $StageDir = if ((Test-Path (Join-Path $repo $PmInstallRoot.kReleaseJson)) -and (Test-Path (Join-Path $repo 'core\manifest.txt')) -and $repo -ne $InstallDir.TrimEnd('\')) { $repo } else { Join-Path $repo 'stage\PushMPC' }
}
if (-not $ReleaseDir) { $ReleaseDir = Join-Path $repo 'release' }

# ------------------------------------------------------------------------------------------------ mpv route (preview)
# The vsplugin component in <InstallDir>\vsplugin, the catalogue's VapourSynth rows where the table says below <InstallDir>
# (the folder mpv-integration.ps1 puts on the user PATH; earlier Setups: always below the data root, $VsOldDir), and the mpv.conf /
# smplayer.ini changes, which mpv-integration.ps1 makes and records in <LOCALAPPDATA>\PushMPC\mpv-integration.json.
# -MpvRoot: a fake root for all of it (mpv-integration.ps1 -Root), as its own tests use.
$MpvLocal = if ($MpvRoot) { Join-Path $MpvRoot.TrimEnd('\') 'AppData\Local' } else { $env:LOCALAPPDATA }
$MpvData = $PmNames.kDataRootWin.Replace('%LOCALAPPDATA%', $MpvLocal)   # the data root, as mpv-integration.ps1's Get-PmEnv builds it
$VsParts = @('vapoursynth-python', 'vapoursynth')   # the catalogue's rows, in their order
$VsRuntimeDir, $VsOldDir = @($InstallDir, $MpvData | ForEach-Object { Join-Path $_ $PmPartFolders[$VsParts[0]] })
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
        $staged = @($Components | Where-Object { $Parts[$_].install -eq 'required' -or (Read-Manifest (Get-PartDir $StageDir $_)) })   # an engine module the release does not have is no fault
        foreach ($n in $staged) { $bad = Test-ComponentFiles (Get-PartDir $StageDir $n); if ($bad) { Fail "$StageDir\$n is not complete ($bad). From a source checkout run: pushmpc-install.ps1 stage" } }
        Show-Selection $StageDir
        Assert-PlayersClosed install
        Progress 2 'Preparing'
        Step "Installing to $InstallDir"
        if (-not $DryRun) { New-Item -ItemType Directory -Force $InstallDir, (Join-Path $InstallDir 'logs') | Out-Null }
        $state = Read-State
        Use-EarlierChoices $state
        # the updater installs: its exe first (a fresh PC has none), then what is waiting, then one list labelled with the product version
        $upd = Join-Path $StageDir 'app\PushMpcUpdater.exe'; $rootUpd = Join-Path $InstallDir 'PushMpcUpdater.exe'
        if ((Test-Path $upd) -and -not $DryRun) { Copy-Item $upd $rootUpd -Force }
        $own = @($staged | ForEach-Object { "$_=$((Read-Manifest (Get-PartDir $StageDir $_)).kv['version'])" }) -join '|'
        $null = Invoke-PendingApply -First -Setup $own
        # the update module's keep-or-take rule (as an update's plan), before anything is fetched: a kept unit stays as installed
        $kept = @(if (Test-Path $rootUpd) { & $rootUpd --kept $own --install-dir $InstallDir | ForEach-Object Trim }); $waits = (Test-Path $rootUpd) -and $LASTEXITCODE -eq 5   # 5: the graphics card is in use (logic/update kCardExit)
        $rel = (Read-Json (Join-Path $StageDir $PmInstallRoot.kReleaseJson)).release; $units = @()
        # the release's list: the updater keeps it at the install root once its parts are in (unless a newer one is there)
        if (-not $DryRun) { foreach ($l in $PmInstallRoot.kReleaseJson, $PmInstallRoot.kReleaseJsonSig) { Copy-Staged (Join-Path $StageDir $l) } }
        # the other makers' parts first: where one the core cannot do without does not come, PushMPC's installed parts stay untouched
        Step 'The parts for this PC'
        $bring = {
            Install-ComponentRows $state @($staged | Where-Object { $kept -notcontains $_ })
            $no = @($PmRequiredParts | Where-Object { (Get-PartRecords)[$_].status -ne 'installed' } | ForEach-Object { $PmPartNames[$_] })
            if (-not $DryRun -and $no) { Fail "$($no -join ', ') could not be brought: check the internet connection and run Setup again." }
        }
        if ($waits) { Install-ComponentRows $state @($staged | Where-Object { $kept -notcontains $_ }) -Along } else { . $bring }
        foreach ($n in $staged) {
            $new = Read-Manifest (Get-PartDir $StageDir $n); $at = Get-PartDir $InstallDir $n
            if ($kept -contains $n) { Info "$n $((Read-Manifest $at).kv['version']) stays (newer than this setup's)"; continue }
            $diff = Get-ComponentDifference $at (Get-PartDir $StageDir $n)
            if (-not $diff) { Info "$n $($new.kv['version']) is already installed (every file matches this setup's)"; continue }
            Info "$n : $diff"
            $units += [pscustomobject]@{ name = $n; version = $new.kv['version']; staging = (Get-PartDir $StageDir $n); release = $rel }
        }
        if ($waits) { foreach ($p in $AlongParts) { $p.release = $rel }; $units += $AlongParts }
        Progress 88 'Installing PushMPC''s parts'
        $went = Invoke-UpdaterApply $units -Now -Install   # nothing to install: every installed unit is checked
        if ($waits -and $went -eq 0) { . $bring }   # the card came free meanwhile
        $later = if ($went -eq 5) { $UpdMessage } elseif ($UpdMessage -match [regex]::Escape($PmNames.kSayCardLater)) { $PmNames.kSayCardLater }   # their test waits for the graphics card: said at the end
        if ($later) { Info $UpdMessage } elseif ($went -eq 0) {
            if ((Get-ItemProperty $UpdKey -Name Status -ErrorAction SilentlyContinue).Status -eq 'Error') { Warn $UpdMessage } else { Info $UpdMessage }
        }
        Progress 92 'Registering the filter'
        # the players' steps (players.json setup; the first registers the filter), in three groups around Setup's own steps
        Progress 95 'Adding PushMPC to the players'
        $done = [ordered]@{}
        Invoke-SetupSteps install filter $state $done
        # before the steps that follow "models": their settings name the anime shaders when they are there
        Invoke-SetupSteps install models $state $done
        Step 'PushFlow runtime for this GPU (pmml)'
        try { Install-PmmlRuntime $state } catch { Warn "PushFlow runtime: not installed ($($_.Exception.Message)); PushFlow runs on DirectML" }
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
                if ($NoTask) { Info 'Waiting updates at sign-in: not set up, as chosen' }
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
        # what this PC can do, timed once without a film: by itself, after Setup has ended; it ends when a video is opened or it is done
        if ($DryRun) { Dry 'would measure this PC once (PushMpcUpdater.exe --components measure)' }
        elseif (-not $NoRegister -and (Test-Path -LiteralPath $rootUpd)) { Start-Process -FilePath $rootUpd -ArgumentList @('--components', 'measure', '--install-dir', "`"$InstallDir`"") -WindowStyle Hidden; Info 'This PC is being measured in the background, once' }
        Progress 100 'Installed'
        if ($DryRun) { Step 'Dry run: nothing was changed.'; break }
        Step 'PushMPC is installed.'
        if ($later -and -not (Get-ItemProperty $UpdKey -Name CardWaits -ErrorAction SilentlyContinue)) { $later = '' }   # it was tried meanwhile
        if ($later) { if ($Machine) { M "plan|later=$later" } else { Info $later } }
        Info 'Settings: MPC-HC > Play > Filters > PushMPC Filter (Auto is the default for everything).'
        Info "Remove it with: powershell -File `"$InstallDir\app\pushmpc-install.ps1`" uninstall"
        if ($AbsentParts) { if ($Machine) { M "plan|absent=$($AbsentParts -join ', ')" }; Warn "not installed: $($AbsentParts -join ', '); run Repair to try again"; exit 1 }
    }

    'update' {
        if (-not $ReleaseManifest) { Fail "update needs -ReleaseManifest <release.json> (the online feed $UpdateFeed is not used yet)" }
        $rmPath = (Resolve-Path $ReleaseManifest).Path
        # Signature hook: release.json.sig next to it (like PushFPS's SHA256SUMS.txt.sig), RSA-SHA256 over the file
        # bytes, checked with the public keys in release-key.xml beside this script (up to two: either will do) once PushMPC publishes one.
        $sig = "$rmPath.sig"; $key = Find-ShippedFile 'release-key.xml'
        if ((Test-Path $sig) -and $key) {
            $ok = $false
            foreach ($one in ([regex]::Matches([IO.File]::ReadAllText($key), '(?s)<RSAKeyValue>.*?</RSAKeyValue>') | Select-Object -First 2)) {
                $rsa = New-Object System.Security.Cryptography.RSACryptoServiceProvider; $rsa.FromXmlString($one.Value)
                $ok = $ok -or $rsa.VerifyData([IO.File]::ReadAllBytes($rmPath), 'SHA256', [Convert]::FromBase64String([IO.File]::ReadAllText($sig).Trim()))
            }
            if (-not $ok) { Fail 'The release manifest signature does not verify: not updated.' }
            Info 'Release manifest signature verified.'
        } elseif (-not $AllowUnsigned) { Fail 'The release manifest is not signed (no .sig or no release key): pass -AllowUnsigned for a local build.' }
        else { Warn 'The list of this release is not signed; it is taken all the same, as asked.' }
        $rel = Read-Json $rmPath
        Step "Release $($rel.release)"
        $pending = @()
        if (-not $DryRun) { foreach ($l in $rmPath, $sig) { Copy-Staged $l } }   # its parts in, the updater keeps it
        $comps = @(Get-ListEntries $rel)   # PushMPC's own parts; the other makers' are the component engine's, brought below
        foreach ($c in $comps) {
            if (-not $Parts.Contains($c.name)) { Warn "$($c.name): this version of PushMPC does not know that part"; continue }
            $at = Get-PartDir $InstallDir $c.name; $cur = Read-Manifest $at
            $curVer = ''; if ($cur) { $curVer = $cur.kv['version'] }
            # an optional component (the mpv route, the Plex proxy) is updated where it is installed, never added
            if ($c.optional -and -not $cur) { Info "$($c.name): not installed here, not added by an update"; continue }
            if ($curVer -eq $c.version) {
                # RC2 F3: the same version built again (other files) is not current. release.json carries the SHA-256 of
                # each component's manifest.txt (manifestSha256, since 0.6.0); an older feed compares versions only.
                $have = Join-Path $at 'manifest.txt'
                $same = -not $c.manifestSha256 -or ((Test-Path $have) -and (Get-Sha256 $have) -ieq $c.manifestSha256)
                if ($same -and -not (Test-ComponentFiles $at -Hash)) { Info "$($c.name) $curVer is current"; continue }
                Info "$($c.name) $curVer : the installed files differ from the release's, replaced"
            } else { Info "$($c.name): $curVer -> $($c.version)" }
            $staging = Join-Path $InstallDir "staging\$($c.name)-$($c.version)"
            if ($DryRun) { Dry "would fetch $($c.url), verify SHA-256 $($c.sha256), unpack to $staging and swap"; continue }
            $src = $c.url
            if ($src -match '^https?://') {
                $dl = Join-Path $InstallDir "download\$(Split-Path $src -Leaf)"
                $err = Save-PinnedUrl $src $c.sha256 $dl
                if ($err) { Fail "$err." }
                $src = $dl
            } elseif (-not [IO.Path]::IsPathRooted($src)) { $src = Join-Path (Split-Path $rmPath) $src }
            if ((Get-Sha256 $src) -ine $c.sha256) { Fail "$src does not match its SHA-256 in the release manifest." }
            Expand-Zip $src $staging
            $bad = Test-ComponentFiles $staging -Hash
            if ($bad) { Fail "$($c.name) package check failed: $bad" }
            if ($c.manifestSha256 -and (Get-Sha256 (Join-Path $staging 'manifest.txt')) -ine $c.manifestSha256) { Fail "$($c.name) package: its manifest.txt does not match manifestSha256 in the release manifest." }
            $pending += [pscustomobject]@{ name = $c.name; version = $c.version; staging = $staging; release = "$($rel.release)" }
        }
        # every staged unit in one --apply (all or nothing; exit 2: pending.json stays until the holder closes)
        $rc = if ($pending.Count) { Invoke-UpdaterApply $pending } else { 0 }
        if ($rc -in 2, 5) { Warn $UpdMessage } elseif ($rc -eq 0) {
            if ($pending.Count) { Info $UpdMessage }
            $state = Read-State; Install-ComponentRows $state; Write-State $state   # the parts this version names
        }
    }

    'apply-pending' { if (-not (Test-Path (Join-Path $InstallDir $PmInstallRoot.kPendingJson))) { Info 'Nothing pending.' } else { $null = Invoke-PendingApply } }

    'rollback' {
        if (-not $Parts.Contains($Component)) { Fail "rollback: no part '$Component' (one of $($Parts.Keys -join ', '))" }
        $prev = Join-Path $InstallDir "previous\$Component"
        if (-not (Test-Path $prev)) { Fail "No previous $Component to go back to." }
        # the previous version goes in as a pending update (the current one becomes previous\, as before)
        $v = (Read-Manifest $prev).kv['version']
        # -Now: in use = not left pending (the logon task would roll back later), the status as it was (no "Downloaded")
        $rc = Invoke-UpdaterApply @([pscustomobject]@{ name = $Component; version = $v; staging = $prev }) -Alone -Now
        if ($rc -eq 3) { Fail 'An update is waiting to be installed: run apply-pending first, then roll back.' }
        if ($rc -eq 0) { Info "$Component rolled back to $((Read-Manifest (Get-PartDir $InstallDir $Component)).kv['version'])" }
    }

    'uninstall' {
        Assert-PlayersClosed uninstall
        if (-not $DryRun -and -not (Close-OwnApp)) { Fail "The $($PmNames.kProductName) app is still open and did not close when asked. Nothing was changed. Close it, then uninstall again." }
        # the elevated logon tasks of earlier builds (Plex proxy, Plex libmpv, libmpv checks) go first: if one stays
        # (administrator prompt declined), stop before anything changes, so none is left running a deleted script
        $leftTasks = @(Remove-LegacyTasks)
        if ($leftTasks.Count) { Fail "An old PushMPC logon task with administrator rights is still there (\PushMPC\$($leftTasks -join ', \PushMPC\')). Nothing was changed. Run the uninstall again and allow the administrator prompt, or delete the task in Task Scheduler first." }
        $state = Read-State
        $ax = Join-Path $InstallDir 'filter\PushMpcFilter.ax'
        Progress 5 'Restoring the MPC-HC settings'
        # Variable refresh switched on for the players (NVIDIA's profiles, Intel's and Windows' entries of a program, AMD's screen): put
        # back first, by the one owner of the switch, which the updater runs for every install, with or without the filter. A
        # record that could not go back stays below its key and is kept when the settings go
        function Get-VrrRecords { @('NvBackup', 'VrrBackup') | Where-Object { $k = "$PmKey\$_"; (Test-Path $k) -and @(@(Get-Item $k) + @(Get-ChildItem $k -Recurse) | Where-Object { $_.ValueCount }).Count } }
        $vrrTool = @((Join-Path $InstallDir 'PushMpcUpdater.exe'), (Join-Path $InstallDir 'filter\PushMpcUpdater.exe')) | Where-Object { Test-Path $_ } | Select-Object -First 1
        if (@(Get-VrrRecords).Count) {
            if ($DryRun) { Dry "would run $vrrTool --vrr-off" }
            elseif ($vrrTool -and (Start-Process -FilePath $vrrTool -ArgumentList '--vrr-off' -Wait -PassThru -WindowStyle Hidden).ExitCode -eq 0) { Info 'Variable refresh of the players put back as it was before PushMPC' }
            else { Warn "Variable refresh of a player could not be put back; its record stays in HKCU\$PmRegRoot" }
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
        # what was measured on this PC: the program that wrote it takes it out, the user's own figures stay. Where it can't, the uninstall goes on all the same
        # A test install's uninstall leaves this PC's alone: its settings stay, or it registers nothing and has no data folder of its own
        if ($KeepSettings -or ($NoRegister -and -not $env:PUSHMPC_DATA_DIR)) { }
        elseif ($DryRun) { Dry 'would remove what was measured on this PC' }
        else {
            $why = 'What was measured on this PC stays: the updater is not here'
            if (Find-ComponentEngine) { try { $r = Invoke-ComponentEngine @('--components', 'forget', '--install-dir', $InstallDir); $why = if ($r.Code) { "$($r.Out)".Trim() + " (exit $($r.Code))" } } catch { $why = "What was measured on this PC stays: $($_.Exception.Message)" } }
            if ($why) { Warn $why } else { Info 'What was measured on this PC removed' }
        }
        # the updater and its logon task (the elevated tasks of earlier builds went at the start)
        Progress 40 'Removing the updater'
        $rootUpd = Join-Path $InstallDir 'PushMpcUpdater.exe'
        if (-not $NoTask) {
            $tool = @($rootUpd, (Join-Path $InstallDir 'app\PushMpcUpdater.exe')) | Where-Object { Test-Path $_ } | Select-Object -First 1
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
        if (-not $DryRun) { Remove-ItemProperty $UpdKey CardWaits -ErrorAction SilentlyContinue }   # what waited for the graphics card ends here, also where the settings are kept
        if (-not $KeepSettings) {
            if ($DryRun) { Dry "would remove HKCU\$PmRegRoot" }
            elseif (Test-Path $PmKey) { Invoke-SettingsWrite 'Removing the settings' {
                # a record of the variable-refresh switch that could not be put back stays (after a restore it is gone already)
                $vrrKept = @(Get-VrrRecords)
                if ($vrrKept.Count) {
                    Get-ChildItem $PmKey | Where-Object { $_.PSChildName -notin $vrrKept } | Remove-Item -Recurse -Force
                    Get-Item $PmKey | Select-Object -ExpandProperty Property | ForEach-Object { Remove-ItemProperty $PmKey -Name $_ }
                    Warn "Settings removed; HKCU\$PmRegRoot\$($vrrKept -join ', ') kept (variable refresh of a player was not put back)"
                } else { Remove-Item $PmKey -Recurse -Force; Info 'Settings removed' }
                if ($pinKeep) { New-RegKey $PmKey; Set-ItemProperty $PmKey -Name HdrPinStore -Value $pinKeep }
            } }
        }
        Progress 60 'Removing the files'
        # the parts' folders by their lists (a file that no list names stays, and its folder), runtime: also an earlier Setup's
        foreach ($d in @($Components | ForEach-Object { $Parts[$_].folder }) + @('runtime') + @(Get-PartTops $state) | Select-Object -Unique) {
            $p = Join-Path $InstallDir $d; if (Test-Path $p) { if ($DryRun) { Dry "would remove $p" } else { Remove-PartFiles $p -Also $PmLaterFiles } }
        }
        foreach ($d in 'previous', 'staging', 'download', 'cache') {   # PushMPC's alone; cache: the filter's compiled shaders
            $p = Join-Path $InstallDir $d
            if (Test-Path $p) { if ($DryRun) { Dry "would remove $p" } else { Remove-Item $p -Recurse -Force } }
        }
        # + the files PushMPC writes in the install root, exactly those (pm_names.ps1 $PmInstallFiles; a foreign file there stays)
        foreach ($f in $PmInstallFiles) { $p = Join-Path $InstallDir $f; if ((Test-Path $p) -and -not $DryRun) { Remove-Item $p -Force } }
        # the companion app's data (the browser part's folder; no setting is in it) and the folder above it once empty
        $appData = [Environment]::ExpandEnvironmentVariables($PmNames.kAppDataWin)
        if ($DryRun) { if (Test-Path -LiteralPath $appData) { Dry "would remove $appData" } }
        elseif (Test-Path -LiteralPath $appData) {
            for ($try = 0; (Test-Path -LiteralPath $appData) -and $try -lt 10; $try++) {   # its browser part ends a moment after the app
                if ($try) { Start-Sleep -Milliseconds 500 }
                $why = try { Remove-Item -LiteralPath $appData -Recurse -Force; '' } catch { $_.Exception.Message }
            }
            if ($why) { $PmStayed = @($PmStayed) + $appData; Warn "The companion app's data was not all removed ($why): delete $appData later" }
            $up = Split-Path $appData; if (-not @(Get-ChildItem -LiteralPath $up -Force).Count) { Remove-Item -LiteralPath $up -Force }
        }
        # U-1: early builds (2026-11-22) kept a copy of MPC Video Renderer's file in backup\; nothing uses it any more
        $bk = Join-Path $InstallDir 'backup'
        if (Test-Path -LiteralPath $bk) {
            foreach ($f in @(Get-ChildItem -LiteralPath $bk -Filter 'MpcVideoRenderer*.ax' -File -ErrorAction SilentlyContinue)) { if ($DryRun) { Dry "would remove $($f.FullName)" } else { Remove-Item -LiteralPath $f.FullName -Force } }
            if (-not $DryRun -and -not @(Get-ChildItem -LiteralPath $bk -Force).Count) { Remove-Item -LiteralPath $bk -Force }
        }
        Progress 100 'Removed'
        # what is still there: said in Setup's last sentence too, not in the log alone
        $stay = @(@($PmStayed) + @($PmShipRoot | ForEach-Object { Join-Path $InstallDir $_ }) | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -Unique)
        $lent = Join-Path $InstallDir 'libmpv-swap\libmpv.json'; $lent = @(if (Test-Path -LiteralPath $lent) { (Read-Json $lent) | ForEach-Object { $_ } | ForEach-Object Name })
        $say = @(if ($stay.Count) { "A program still uses $(@($stay | Select-Object -First 3) -join ', ')$(if ($stay.Count -gt 3) { " and $($stay.Count - 3) more files" }): delete them when it is closed." }) +
               @(if ($lent.Count) { "$($lent -join ', ') still has PushMPC's libmpv in its folder: if it does not play, reinstall it." })
        if ($DryRun -or -not $say) { Info "Removed (logs are kept in $InstallDir\logs)." } else { if ($Machine) { M "plan|stays=$($say -join ' ')" }; Warn "Removed, but not all of it. $($say -join ' ')" }
    }

    'recheck' {
        # started hidden (as the user, not elevated) when a PushMPC player starts: after a Plex or player update, the
        # proxy / libmpv swaps go back in; administrator permission is asked (UAC) only when something must change. With
        # -Part <step> by the updater, after it put a new part in: that step alone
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
    'vc-files' { foreach ($d in 'runtime', 'pmml') { Add-VcFiles (Join-Path $InstallDir $d) } }
    'autoplan' {
        # Auto's engine choice for this PC (nothing is changed); with -Machine "@@plan|key=value" lines
        $p = Get-AutoPlan
        if ($Machine) { foreach ($pr in $p.PSObject.Properties) { M "plan|$($pr.Name)=$($pr.Value)" } } else { Show-AutoPlan $p }
        # -Apply: what install does with it (auto-plan.json, pmml.txt), e.g. after a GPU change
        if ($Apply) { $state = Read-State; Write-PmmlChoice $p $state; Save-AutoPlan $p; Write-State $state }
    }

    'plan' {
        # What install brings; nothing is changed. Lines "@@plan|key=value" with -Machine.
        $ap = Get-AutoPlan
        $out = [ordered]@{ gpu = $ap.gpu; 'gpu-family' = $ap.family; engine = $ap.directshow; parts = $ap.parts }
        foreach ($k in $out.Keys) { if ($Machine) { M "plan|$k=$($out[$k])" } else { Info ("{0,-18} {1}" -f $k, $out[$k]) } }
    }

    'status' {
        Step "PushMPC in $InstallDir"
        $st = Read-State
        foreach ($n in $Components) {
            $d = Get-PartDir $InstallDir $n; $m = Read-Manifest $d
            if (-not $m -and $Parts[$n].install -eq 'with-release') { continue }
            $line = Component-Summary $d
            if ($m) { $bad = Test-ComponentFiles $d -Hash:$Verify; if ($bad) { $line += " - PROBLEM: $bad" } elseif ($Verify) { $line += ' - all hashes match' } }
            Info ("{0,-8} {1}" -f $n, $line)
            $pv = Join-Path $InstallDir "previous\$n"
            if (Test-Path $pv) { Info ("         previous: {0}" -f (Component-Summary $pv)) }
        }
        Show-Parts -Hash:$Verify
        if ($Verify) {   # every program file in the install folder: does it start on a PC without Microsoft's Visual C++ runtime?
            $gaps = @(Get-VcGaps @(Get-ChildItem -LiteralPath $InstallDir | Where-Object { $_.Name -notin 'previous', 'backup', 'staging', 'download' } | ForEach-Object FullName))
            foreach ($g in $gaps) { Warn "Visual C++ runtime: $($g.Text)" }
            if (-not $gaps.Count) { Info 'Visual C++ runtime: complete' }
        }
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
