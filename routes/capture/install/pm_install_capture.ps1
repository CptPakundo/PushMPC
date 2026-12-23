# PushMPC Setup's capture part: capture mode for players without a native route.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShip.app); runs in its scope, reads its parameters.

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
function Invoke-Capture([string]$act, [string[]]$players) {
    $s = Find-ShippedFile 'pushmpc-capture.ps1'
    if (-not $s) { Warn 'pushmpc-capture.ps1 not found: capture mode not changed'; return }
    $a = @{ InstallDir = $InstallDir; Machine = $Machine; DryRun = $DryRun; StartMenu = $StartMenu }
    if ($players) { $a.Players = $players }
    $out = & $s $act @a
    foreach ($l in @($out)) { if ($l) { [Console]::Out.WriteLine($l) } }
}
# players = the table's and the mpv integration's players without a native route, and what a step before did not set up
# (its setup row's capture text: its result false, or it failed)
function Install-CaptureRoute($state, $done) {
    $mpvRows = @(if (-not $NoMpv -and (Get-MpvIntegrationScript)) { Invoke-MpvIntegration 'Detect' })
    $players = @(Find-CaptureOnlyPlayers $mpvRows) + @($PmSetupSteps | Where-Object { $_.capture -and $done.Contains($_.id) -and -not $done[$_.id] } | ForEach-Object { $_.capture })
    if ($Capture -eq 'Off' -or ($Capture -eq 'Auto' -and -not $players.Count)) {
        if (Get-StateValue $state 'capture') { Invoke-Capture 'disable'; $state.PSObject.Properties.Remove('capture') }
        Info $(if ($Capture -eq 'Off') { 'Capture mode: off, as chosen' } else { 'Capture mode: off (every player found has a native PushMPC route)' })
        return
    }
    Info "Players without a native PushMPC route: $(if ($players.Count) { $players -join ', ' } else { 'none (capture mode was asked for)' })"
    Invoke-Capture 'enable' $players
    if (-not $DryRun) { Set-StateValue $state 'capture' ($players -join ', ') }
}
function Uninstall-CaptureRoute($state) { if ((Get-StateValue $state 'capture') -or (Test-Path (Join-Path $InstallDir 'capture'))) { Invoke-Capture 'disable' } }
