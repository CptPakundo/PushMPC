<#
  PushMPC capture mode: the fallback for players PushMPC cannot plug into (Windows).

  Capture mode runs PushFPS's own window capture on the player's window: frame generation, super resolution and the
  rest of PushFPS's picture on any player. It is a fallback, not the normal route:
    - it adds about 50-60 ms between the player and the screen (sound stays in the player, so lip sync may need
      PushFPS's audio offset), and it shows a second window on top of the player;
    - it cannot capture DRM-protected video (Netflix-style streaming apps and browsers show a black picture);
    - a native integration (MPC-HC, MPC-BE, PotPlayer, the mpv family, VLC, Kodi, Stremio) always gives a better picture.
  PushMPC's Setup turns it on only when it finds a player without a native integration, as the Start menu entry
  "PushMPC Capture".

  Usage:
    pushmpc-capture.ps1 launch   [-Player <process name>] [-Yes]   start PushFPS's window capture (installs capture
                                                                  mode's PushFPS first, after asking; -Yes answers ahead)
    pushmpc-capture.ps1 enable   [-Players <names>]                the Start menu entry (Setup calls this)
    pushmpc-capture.ps1 disable                                    removes the entry and capture mode's PushFPS
    pushmpc-capture.ps1 status
  -InstallDir: PushMPC's folder (default %LOCALAPPDATA%\PushMPC). -StartMenu: the Start menu folder (tests).
  -PushFpsDir: a PushFPS folder to use instead (tests). -DryRun: say what would happen. -Machine: "@@kind|text" lines.

  Isolation: capture mode never runs, reads settings from, or writes to a PushFPS the user installed. It has a PushFPS
  of its own in <InstallDir>\capture\PushFPS (PushFPS's official release zip, SHA-256 pinned below, put there by
  PushFPS's own installer with -InstallDir, -NoShortcuts and a TEMP of its own, so the installer writes no shortcut,
  no Apps entry and nothing into the user's %TEMP%\PushFPS-download). PushFPS keeps its state next to its program
  (logs\, crash dumps, runtime_local\: caches, colour LUTs, PushFlow's start marker, the AMD worker cache), so all of
  that stays in capture mode's folder too. On top: --data-dir <InstallDir>\capture\data (preferences, presets,
  sessions), QML_DISK_CACHE_PATH (Qt's compiled pages, otherwise %LOCALAPPDATA%\PushFPS\cache), TEMP/TMP (probe and
  card-test files, update staging) and --no-update-check. Uninstall deletes the whole folder.
  Works with Windows PowerShell 5.1 and PowerShell 7.
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet('launch', 'enable', 'disable', 'status')]
    [string]$Action = 'status',
    [string]$InstallDir = '',
    [string]$Player = '',
    [string[]]$Players = @(),
    [string]$StartMenu = '',
    [string]$PushFpsDir = '',
    [switch]$Yes,
    [switch]$DryRun,
    [switch]$Machine
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

. (Join-Path $PSScriptRoot 'pm_child.ps1')   # M, Info, Warn
function Fail([string]$t) { if ($Machine) { M "fail|$t" } else { Write-Host "  $t" -ForegroundColor Red }; exit 1 }

# the names table (schema/gen.js): beside this script in every package, else the repo's scripts folder (in-place runs)
$NamesFile = @("$PSScriptRoot\pm_names.ps1", "$PSScriptRoot\..\..\scripts\pm_names.ps1") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $NamesFile) { Fail "pm_names.ps1 is missing next to ${PSCommandPath} (and no repo scripts folder): run the Setup again" }
. $NamesFile
# Setup's shared part beside it, for the one Start menu helper (Get-StartMenuDir, Set-StartMenuEntry, Remove-StartMenuEntry)
. (Join-Path (Split-Path -Parent $NamesFile) 'pm_install.ps1')
# capture mode's PushFPS: the same release zip as PushFlow's, pinned in runtime-pins.json (PushFlow.zip, its one home); asset and URL
# derived from repository + tag
. (Join-Path (Split-Path -Parent $NamesFile) 'pm_fetch.ps1')
try { $flow = (Get-Content -LiteralPath (Get-ListFile 'runtime-pins.json') -Raw | ConvertFrom-Json).PushFlow; $zp = $flow.zip } catch { Fail $_.Exception.Message }
if (-not $zp.tag -or -not $zp.sha256 -or -not $zp.size -or -not $flow.windowStart) { Fail "runtime-pins.json has no PushFlow zip pin: run the Setup again" }
$PushFps = @{ Version = $zp.tag -replace '^v', ''; Sha256 = ([string]$zp.sha256).ToUpperInvariant(); Size = [int64]$zp.size; WindowStart = $flow.windowStart; Assist = $flow.assist }
$PushFps.Asset = "PushFPS-$($PushFps.Version)-win64.zip"; $PushFps.Url = "https://github.com/$($zp.repository)/releases/download/$($zp.tag)/$($PushFps.Asset)"
if (-not $InstallDir) { $InstallDir = [Environment]::ExpandEnvironmentVariables($PmNames.kDataRootWin) }
$StartMenu = Get-StartMenuDir $StartMenu
$CaptureDir = Join-Path $InstallDir 'capture'
$AppDir = Join-Path $CaptureDir 'PushFPS'
$StateFile = Join-Path $CaptureDir 'capture.json'
$DataDir = Join-Path $CaptureDir 'data'
$PrefsFile = Join-Path $DataDir 'qml-preferences.v1.json'   # PushFPS's own file in the folder it is started with (--data-dir)
$TempDir = Join-Path $CaptureDir 'temp'

function Read-CaptureState {
    if (Test-Path -LiteralPath $StateFile) { try { return Get-Content -LiteralPath $StateFile -Raw | ConvertFrom-Json } catch { } }
    return [pscustomobject]@{ enabled = $false; players = @() }
}
function Write-CaptureState($s) {
    if ($DryRun) { return }
    New-Item -ItemType Directory -Force $CaptureDir | Out-Null
    $s | ConvertTo-Json | Set-Content -LiteralPath $StateFile -Encoding UTF8
}

# capture mode's own PushFPS.exe (never a PushFPS the user installed)
function Find-PushFps {
    foreach ($d in @($PushFpsDir, $AppDir)) { if ($d -and (Test-Path -LiteralPath (Join-Path $d 'PushFPS.exe'))) { return (Join-Path $d 'PushFPS.exe') } }
    return ''
}
function Get-OwnProcesses { @(Get-Process -Name 'PushFPS' -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($AppDir.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase) }) }

# PushFPS's release zip (pinned), its own installer into capture mode's folder
function Install-PushFps {
    $dl = Join-Path $CaptureDir 'download'
    $zip = Join-Path $dl $PushFps.Asset
    if ($DryRun) { Info "[dry run] would download $($PushFps.Url) (SHA-256 $($PushFps.Sha256)) and run its Install-PushFPS.ps1 -InstallDir $AppDir -NoShortcuts -NoLaunch -Native No"; return '' }
    New-Item -ItemType Directory -Force $dl, $TempDir | Out-Null
    if (-not ((Test-Path -LiteralPath $zip) -and (Get-Sha256 $zip) -eq $PushFps.Sha256)) {
        Info "Downloading PushFPS $($PushFps.Version) ($([math]::Round($PushFps.Size / 1MB)) MB) from its GitHub release"
        & (Join-Path $env:SystemRoot 'System32\curl.exe') -L --fail --retry 3 -C - -s -S -o $zip $PushFps.Url
        if ($LASTEXITCODE -ne 0) { Fail "The download of $($PushFps.Url) failed (curl exit $LASTEXITCODE); run capture mode again to continue it." }
        if ((Get-Sha256 $zip) -ne $PushFps.Sha256) { Remove-Item -LiteralPath $zip -Force; Fail 'The PushFPS download does not match its pinned SHA-256: deleted, nothing installed.' }
    }
    $x = Join-Path $CaptureDir 'installer'
    Expand-Zip $zip $x
    $inst = Get-ChildItem -LiteralPath $x -Recurse -Filter 'Install-PushFPS.ps1' | Select-Object -First 1
    if (-not $inst) { Fail "PushFPS's release zip has no Install-PushFPS.ps1: not installed." }
    # PushFPS's installer keeps Veyra's runtime package in %TEMP%\PushFPS-download: with a TEMP of its own it neither
    # reads nor writes the user's. A package PushMPC already holds (its own download folder) is linked in, read-only
    # use; the installer checks its SHA-256 either way.
    $cache = Join-Path $TempDir 'PushFPS-download'
    New-Item -ItemType Directory -Force $cache | Out-Null
    foreach ($z in @(Get-ChildItem -LiteralPath (Join-Path $InstallDir 'download') -Filter 'Veyra-*-win64-portable.zip' -ErrorAction SilentlyContinue)) {
        $t = Join-Path $cache $z.Name
        if (-not (Test-Path -LiteralPath $t)) { try { New-Item -ItemType HardLink -Path $t -Target $z.FullName | Out-Null } catch { Copy-Item -LiteralPath $z.FullName $t } }
    }
    Info "Running PushFPS's installer into $AppDir (it downloads Veyra's runtime package for your GPU unless PushMPC has it)"
    $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $keep = @{ TEMP = $env:TEMP; TMP = $env:TMP }
    $env:TEMP = $TempDir; $env:TMP = $TempDir
    # -Native No (PushFPS 4.7+): its optional PC-game package is not needed for capture mode, and without it the installer
    # would stop and ask for it in its console window
    try {
        $p = Start-Process -FilePath $ps -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$($inst.FullName)`"", '-NoShortcuts', '-NoLaunch', '-ExperimentalExtras', 'Yes', '-Native', 'No', '-InstallDir', "`"$AppDir`"") -Wait -PassThru -WindowStyle $(if ($Machine) { 'Hidden' } else { 'Normal' })
    } finally { $env:TEMP = $keep.TEMP; $env:TMP = $keep.TMP }
    if ($p.ExitCode -ne 0 -or -not (Test-Path -LiteralPath (Join-Path $AppDir 'PushFPS.exe'))) { Fail "PushFPS's installer did not finish (exit $($p.ExitCode))." }
    foreach ($d in @($dl, $x, $cache)) { Remove-Item -LiteralPath $d -Recurse -Force -ErrorAction SilentlyContinue }
    Info "PushFPS $($PushFps.Version) installed for capture mode ($AppDir)"
    return (Join-Path $AppDir 'PushFPS.exe')
}

# May this PushFPS open the player's window by its positional screen: URI? From the first version that was looked at (runtime-pins.json PushFlow.windowStart) to the pinned one:
# whoever moves the pin has read that the start is as it was. Any other gets PushFPS's own window picker (--dialog screen)
function Test-WindowStart([string]$ver) { $v = $ver -as [version]; $v -and $v -ge [version]$PushFps.WindowStart -and $v -le [version]$PushFps.Version }
function Get-PushFpsVersion([string]$exe) {
    $vf = Join-Path (Split-Path $exe) 'PushFPS-VERSION.txt'
    if (Test-Path -LiteralPath $vf) { $m = [regex]::Match((Get-Content -LiteralPath $vf -Raw), '\d+\.\d+\.\d+'); if ($m.Success) { return $m.Value } }
    return "$((Get-Item -LiteralPath $exe).VersionInfo.ProductVersion)" -replace '^(\d+\.\d+\.\d+).*$', '$1'
}
# screen:<kind 0 = window>:<HWND>:<method 0 = WGC>:<fps 0 = the display's>:<bits 1 cursor, 2 borderless>:<crop L:T:R:B>
function New-WindowUri($hwnd) { "screen:0:$([uint64]$hwnd.ToInt64()):0:0:2:0:0:0:0" }
# the process names of the players capture mode is for (Setup's names), and a player's mpv.conf when it reads one
$PlayerProcesses = [ordered]@{ 'KMPlayer 64X' = 'KMPlayer64'; 'KMPlayer' = 'KMPlayer'; 'GOM Player' = 'GOM'; 'Emby Theater' = 'Emby.Theater'
    'Media Player' = 'Microsoft.Media.Player'; 'VLC' = 'vlc'; 'Plex HTPC' = 'Plex HTPC'; 'Plex for Windows' = 'Plex'; 'Stremio' = 'stremio'; 'Kodi' = 'kodi'
    'Jellyfin MPV Shim' = 'jellyfin-mpv-shim'; 'Plex-MPV-Shim' = 'plex-mpv-shim' }
$PlayerMpvConf = @{ 'Plex HTPC' = (Join-Path $env:LOCALAPPDATA 'Plex HTPC\mpv.conf'); 'Plex' = (Join-Path $env:LOCALAPPDATA 'Plex\mpv.conf') }
function Find-PlayerWindow {
    $names = @()
    if ($Player) { $names = @($Player) }
    else { foreach ($p in @((Read-CaptureState).players)) { foreach ($k in $PlayerProcesses.Keys) { if ("$p" -like "$k*") { $names += $PlayerProcesses[$k] } } } }
    foreach ($n in $names) {
        $proc = Get-Process -Name $n -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero } | Select-Object -First 1
        if ($proc) { return $proc }
    }
    return $null
}
# Colour vision assist: capture mode's PushFPS has one of its own, with the same choices and a formula of its own. PushMPC's setting is handed to it at each start, into capture mode's data folder alone;
# switched off again it is taken back (capture.json handed), and where it was never on nothing is written. Its names and numbers: runtime-pins.json PushFlow.assist
function Get-AssistWish($stored) {   # stored: PushMPC's settings as they are kept. What PushFPS is to be told, 0 for off
    $a = $PushFps.Assist; $kind = $a.kind."$($stored.ColourVision)"; if ("$($stored.ColourVision)" -eq 'key' -or -not $kind -or "$($stored.Enable)" -in '0', 'Off', 'No', 'False') { return @{ kind = 0; strength = $a.strength.most } }
    $percent = 0; if (-not [int]::TryParse("$($stored.ColourVisionStrength)", [ref]$percent)) { $percent = $a.strength.most }
    return @{ kind = [int]$kind; strength = [Math]::Min([Math]::Max($percent, $a.strength.least), $a.strength.most) }
}
# the JSON text with that number under that name of its outermost object, all else as it was to the byte; nothing for a text that is no such object
function Get-PrefsText([string]$t, [string]$key, [int]$value) {
    if (-not $t.Trim()) { $t = '{}' }
    try { if (($t | ConvertFrom-Json) -isnot [pscustomobject]) { return } } catch { return }
    $depth = 0; $name = ''; $from = -1; $last = $null
    foreach ($m in [regex]::Matches($t, '"(?:[^"\\]|\\.)*"|[{}\[\],:]')) {
        $c = $m.Value
        if ($from -ge 0 -and $depth -eq 1 -and $c -in ',', '}') { return $t.Substring(0, $from) + " $value" + $t.Substring($m.Index).Insert(0, $(if ($c -eq '}') { "`n" } else { '' })) }
        if ($c -in '{', '[') { $depth++ } elseif ($c -in '}', ']') { $depth-- } elseif ($c -eq ':' -and $depth -eq 1 -and $name -ceq "`"$key`"") { $from = $m.Index + 1 }
        $name = if ($c[0] -eq '"') { $c } else { '' }
    }
    $at = $t.IndexOf('{') + 1; $empty = $t.Substring($at).TrimStart().StartsWith('}')
    return $t.Insert($at, "`n    `"$key`": $value$(if (-not $empty) { ',' } elseif ($t[$at] -ne "`n") { "`n" })")
}
function Set-Assist([string]$ver) {
    $wish = Get-AssistWish (Get-ItemProperty -LiteralPath "HKCU:\$PmRegRoot" -ErrorAction SilentlyContinue)
    $s = Read-CaptureState; $had = [bool]$s.handed
    if (-not $wish.kind -and -not $had) { return }
    if ($wish.kind -and -not (($ver -as [version]) -ge [version]$PushFps.Assist.since)) { Warn "PushFPS $ver has no colour vision assist: the video keeps its colours"; return }
    if (Get-OwnProcesses) { Info "Capture mode's PushFPS runs already: a change of Colour vision assist shows when it is started again"; return }
    $text = Get-PrefsText (Read-Conf $PrefsFile) $PushFps.Assist.kind.key $wish.kind
    if ($text -and $wish.kind) { $text = Get-PrefsText $text $PushFps.Assist.strength.key $wish.strength }
    if (-not $text) { Warn "PushFPS's preferences in $DataDir cannot be read: Colour vision assist is not handed to it"; return }   # it mends them itself at its start
    Write-Conf $PrefsFile $text
    $s | Add-Member -NotePropertyName handed -NotePropertyValue ([bool]$wish.kind) -Force; Write-CaptureState $s
    Info $(if ($wish.kind) { "Colour vision assist: on, $($wish.strength) %, by PushFPS's own formula" } else { 'Colour vision assist: off' })
}
# Lip sync: the captured picture reaches the screen about 60-100 ms after the player's own sound (the capture plus one
# source frame for interpolation). A player built on libmpv that reads an mpv.conf (Plex with its own libmpv) gets
# audio-delay=+0.080 in a marked part while capture mode runs; it applies from the next video the player opens.
# Other players: their own audio delay setting (the guide says where).
# The part (the capture host of Linux and the Mac has the same rule, routes/capture/src/cap_core.cpp; both read tests/data/capture_delay.txt):
#   it stands ahead of the first [profile], for a line behind one is that profile's; it ends in a line end only where something follows or the text had one,
#   and is told by its first words, so a mark of an earlier version counts too;
#   it goes with its own line end, or, at the very end of the file, with the one in front of it. A part without its end or its beginning is nobody's: it stays.
$DelayMark = '# >>> PushMPC capture mode: audio delay while capture mode runs'
$DelayLine = 'audio-delay=+0.080'
$DelayEnd = '# <<< PushMPC capture mode'
$ConfBytes = [Text.Encoding]::GetEncoding(28591)   # a byte a character: whatever is in the file comes back as it was
function Get-ClearText([string]$t) {
    $end = 0
    while (($end = $t.IndexOf($DelayEnd, $end, [StringComparison]::Ordinal)) -ge 0) {
        $from = $t.LastIndexOf($DelayMark, $end, [StringComparison]::Ordinal); $to = $end + $DelayEnd.Length
        if ($from -lt 0) { $end = $to; continue }
        if ($to -lt $t.Length) { if ($t[$to] -eq "`r") { $to++ }; if ($to -lt $t.Length -and $t[$to] -eq "`n") { $to++ } }
        elseif ($from -and $t[$from - 1] -eq "`n") { $from--; if ($from -and $t[$from - 1] -eq "`r") { $from-- } }
        $t = $t.Remove($from, $to - $from); $end = $from
    }
    return $t
}
function Get-DelayText([string]$t) {
    $t = Get-ClearText $t; $nl = if ($t.Contains("`r`n")) { "`r`n" } else { "`n" }
    $part = "$DelayMark (removed when it stops)$nl$DelayLine$nl$DelayEnd"
    $first = [regex]::Match($t, '(?<=\n|^|^\xEF\xBB\xBF)[ \t]*\[')
    if ($first.Success) { return $t.Insert($first.Index, "$part$nl") }
    if (-not $t) { return $part } elseif ($t.EndsWith("`n")) { return "$t$part$nl" } else { return "$t$nl$part" }
}
function Read-Conf([string]$conf) { if (Test-Path -LiteralPath $conf) { $ConfBytes.GetString([IO.File]::ReadAllBytes($conf)) } else { '' } }   # ReadAllText would drop the mark of UTF-8
# the file replaced at once: the player reads the old text or the new one. A link stays one (its file is replaced), and so do its rights
function Write-Conf([string]$conf, [string]$text) {
    for ($i = Get-Item -LiteralPath $conf -Force -ErrorAction SilentlyContinue; $i -and $i.LinkType -eq 'SymbolicLink'; $i = Get-Item -LiteralPath $conf -Force -ErrorAction SilentlyContinue) { $conf = [IO.Path]::Combine((Split-Path $conf), @($i.Target)[0]) }
    [IO.File]::WriteAllText("$conf.tmp", $text, $ConfBytes)
    try { if (Test-Path -LiteralPath $conf) { [IO.File]::Replace("$conf.tmp", $conf, [NullString]::Value) } else { [IO.File]::Move("$conf.tmp", $conf) } }
    finally { Remove-Item -LiteralPath "$conf.tmp" -Force -ErrorAction SilentlyContinue }
}
function Set-PlayerAudioDelay($proc) {
    $conf = $PlayerMpvConf[$proc.ProcessName]
    if (-not $conf -or -not (Test-Path -LiteralPath (Split-Path $conf))) { Info "lip sync: set about +80 ms audio delay in $($proc.ProcessName)'s own settings if the sound comes early"; return '' }
    Write-Conf $conf (Get-DelayText (Read-Conf $conf))
    Info "lip sync: $DelayLine in $conf while capture mode runs (from the next video Plex opens)"
    return $conf
}
function Clear-PlayerAudioDelay([string]$conf) {
    if (-not (Test-Path -LiteralPath $conf)) { return }
    $text = Read-Conf $conf; $new = Get-ClearText $text
    if ($new -ceq $text) { return }
    if ($new -or (Get-Item -LiteralPath $conf -Force).LinkType) { Write-Conf $conf $new } else { Remove-Item -LiteralPath $conf -Force }
}
# what a capture mode that could not end by itself left (a crash, the PC switched off); while one runs it is that one's
function Clear-LeftDelay { if (-not $DryRun -and -not (Get-OwnProcesses)) { foreach ($c in $PlayerMpvConf.Values) { Clear-PlayerAudioDelay $c } } }

function Ask([string]$text) {
    if ($Yes) { return $true }
    if ($Machine -or -not [Environment]::UserInteractive) { return $false }
    Add-Type -AssemblyName System.Windows.Forms
    return [System.Windows.Forms.MessageBox]::Show($text, 'PushMPC capture mode', 'YesNo', 'Question') -eq 'Yes'
}

switch ($Action) {
    'enable' {
        $s = Read-CaptureState
        $s | Add-Member -NotePropertyName enabled -NotePropertyValue $true -Force
        $s | Add-Member -NotePropertyName players -NotePropertyValue @($Players) -Force
        $me = Join-Path $InstallDir 'app\pushmpc-capture.ps1'
        if (-not (Test-Path -LiteralPath $me)) { $me = $MyInvocation.MyCommand.Path }
        if ($DryRun) { Info "[dry run] would create the Start menu entry $($PmStartMenu.capture.Name) in $StartMenu" }
        else {
            New-Item -ItemType Directory -Force $DataDir | Out-Null
            $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
            Set-StartMenuEntry $StartMenu 'capture' $ps "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$me`" launch" (Join-Path $InstallDir $PmNames.kSetupExe)
            [void](Remove-StartMenuEntry $StartMenu 'captureOld')
        }
        Write-CaptureState $s
        Info "Capture mode (fallback) is on for: $(if ($Players.Count) { $Players -join ', ' } else { 'any player' }). Start menu: $($PmStartMenu.capture.Name)"
    }
    'disable' {
        if ($DryRun) { Info "[dry run] would remove the Start menu entry $($PmStartMenu.capture.Name) and $CaptureDir (capture mode's PushFPS with it)"; break }
        Clear-LeftDelay
        if (Get-OwnProcesses) { Warn "Capture mode's PushFPS is running: close it, then remove capture mode again ($CaptureDir is kept)" }
        foreach ($n in @(Remove-StartMenuEntry $StartMenu 'capture', 'captureOld')) { Info "Start menu entry $n removed" }
        # capture mode's own folder only: PushFPS's -Uninstall is not used (it also deletes PushFPS's Start menu and
        # desktop shortcuts, which belong to a PushFPS the user may have installed)
        if ((Test-Path -LiteralPath $CaptureDir) -and -not (Get-OwnProcesses)) { Remove-Item -LiteralPath $CaptureDir -Recurse -Force; Info "removed $CaptureDir" }
        Info 'Capture mode is off'
    }
    'status' {
        $s = Read-CaptureState
        $exe = Find-PushFps
        Info ("capture mode: {0}; Start menu entry: {1}; its PushFPS: {2}" -f $(if ($s.enabled) { 'on (fallback)' } else { 'off' }), (Test-Path -LiteralPath (Join-Path $StartMenu "$($PmStartMenu.capture.Name).lnk")),
              $(if ($exe) { $exe } else { 'not installed (installed on first use, after asking)' }))
        if (@($s.players).Count) { Info "for: $(@($s.players) -join ', ')" }
    }
    'launch' {
        Clear-LeftDelay
        $exe = Find-PushFps
        if (-not $exe -and $DryRun) { Info "[dry run] capture mode's PushFPS is not installed: would ask, then install PushFPS $($PushFps.Version) from $($PushFps.Url) into $AppDir"; break }
        if (-not $exe) {
            $q = "Capture mode runs PushFPS's window capture on your player's window (frame generation and super resolution for any player; about 50-60 ms delay; DRM-protected video stays black).`r`n`r`n" +
                 "Install capture mode's PushFPS $($PushFps.Version) now? It comes from PushFPS's GitHub release ($([math]::Round($PushFps.Size / 1MB)) MB, checked by SHA-256) and goes into PushMPC's folder; a PushFPS you installed yourself is not used or changed. It downloads Veyra's runtime package for your graphics card unless PushMPC already has it."
            if (-not (Ask $q)) { Info 'Capture mode needs PushFPS: not installed, nothing changed.'; exit 0 }
            $exe = Install-PushFps
            if (-not $exe) { exit 0 }
        }
        # the player's window: -Player, else the first running player capture mode is on for
        $proc = Find-PlayerWindow
        $argList = @('--data-dir', "`"$DataDir`"", '--no-update-check')
        $ver = if (Test-Path -LiteralPath $exe) { Get-PushFpsVersion $exe } else { '' }
        if ($proc -and (Test-WindowStart $ver)) {
            # a window capture of the player opened directly (PushFPS's own screen: URI, the last argument): WGC, no cursor,
            # no yellow border (bits 2), the display's rate; the picture-only page
            $argList += @('--page', 'min', (New-WindowUri $proc.MainWindowHandle))
            Info "player window: $($proc.MainWindowTitle) ($($proc.ProcessName)), captured directly"
        } else {
            $argList += @('--dialog', 'screen')
            if (-not $proc) { Info 'no running player window found: pick the player''s window in PushFPS' }
            else { Info "PushFPS $ver is not a version the direct window start was tested with: pick the player's window in PushFPS" }
        }
        if ($DryRun) { Info "[dry run] would start $exe $($argList -join ' ') (TEMP and QML_DISK_CACHE_PATH in $CaptureDir)"; break }
        New-Item -ItemType Directory -Force $DataDir, $TempDir, (Join-Path $DataDir 'qml-cache') | Out-Null
        Set-Assist $ver
        # the child inherits these: Qt's QML cache, temp files and update staging stay in capture mode's folder
        $env:QML_DISK_CACHE_PATH = Join-Path $DataDir 'qml-cache'; $env:TEMP = $TempDir; $env:TMP = $TempDir
        $delay = if ($proc) { Set-PlayerAudioDelay $proc } else { '' }
        $pf = Start-Process -FilePath $exe -ArgumentList $argList -WorkingDirectory (Split-Path $exe) -PassThru
        Info 'PushFPS started with its window capture'
        # the audio delay lasts while capture mode runs: put back when PushFPS closes
        if ($delay) { try { $pf.WaitForExit() } catch { }; Clear-PlayerAudioDelay $delay }
    }
}
