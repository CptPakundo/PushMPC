# PushMPC Setup's Kodi part: the PushMPC add-on.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShipFiles); runs in its scope, reads its parameters.

# ------------------------------------------------------------------------------------------------ Kodi (add-on)
# The PushMPC Kodi add-on plays inside Kodi 21 / 22 itself; its installer (routes\kodi\install\install.ps1) writes the
# marker %APPDATA%\PushMPC\kodi-addon.installed that mpv-integration reads (that Kodi then gets no mpv external player).
function Invoke-KodiInstaller([string]$dir, [string]$verb) {
    $keep = $env:PUSHMPC_KODI_DIR; $env:PUSHMPC_KODI_DIR = $dir
    try { return (Invoke-SetupScript 'Kodi' (Join-Path $dir 'install.ps1') @($verb)) } finally { $env:PUSHMPC_KODI_DIR = $keep }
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

# The optional Kodi component: the PushMPC Kodi add-on (inputstream.pushmpc for Kodi 21 and 22) and its installer
function Stage-Kodi([string]$version) {
    $v = Join-Path $StageDir 'kodi'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'routes\kodi\install\install.ps1'
    if (-not $KodiPackage -or -not (Test-Path -LiteralPath $KodiPackage) -or -not (Test-Path -LiteralPath $inst)) { Info 'kodi not staged (no -KodiPackage): Kodi plays through mpv as its external player'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -Path (Join-Path $KodiPackage '*') -Destination $v -Recurse -Force
    Copy-Item -LiteralPath $inst, (Join-Path $here 'pm_names.ps1'), (Join-Path $here 'pm_players.ps1') $v -Force   # the installer and the names table it reads, from one tree
    Write-Manifest $v @{ component = 'kodi'; version = $version; 'kodi-api' = '21|22' }
}
