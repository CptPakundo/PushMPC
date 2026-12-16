# PushMPC Setup's Kodi part: the PushMPC add-on.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShip.app); runs in its scope, reads its parameters.

# ------------------------------------------------------------------------------------------------ Kodi (add-on)
# The PushMPC Kodi add-on plays inside Kodi 21 / 22 itself; its installer (routes\kodi\install\install.ps1) writes the
# marker %APPDATA%\PushMPC\kodi-addon.installed that mpv-integration reads (that Kodi then gets no mpv external player).
function Invoke-KodiInstaller([string]$dir, [string]$verb) {
    $keep = $env:PUSHMPC_KODI_DIR; $env:PUSHMPC_KODI_DIR = $dir
    try { return (Invoke-SetupScript 'Kodi' (Join-Path $dir 'install.ps1') @($verb)) } finally { $env:PUSHMPC_KODI_DIR = $keep }
}
function Install-KodiRoute($state) {
    if ($NoKodi) { Info 'Kodi add-on skipped (-NoKodi)'; return }
    if (-not (Install-Unit 'kodi-addon')) { return }
    $dst = Get-PartDir $InstallDir 'kodi-addon'
    if ($DryRun) { Dry "would run $dst\install.ps1 install"; return }
    $rc = Invoke-KodiInstaller $dst 'install'
    if ($rc -eq 0) { Set-StateValue $state 'kodiAddon' (Get-Date).ToString('s'); Set-StateValue $state 'kodiAddonBuild' (Get-Sha256 (Join-Path $dst 'manifest.txt')) }
    elseif ($rc -eq 2) { Info 'Kodi add-on: no Kodi 21 / 22 found'; Remove-PartFiles $dst }
    else { Warn "Kodi add-on: its installer returned $rc (Kodi keeps mpv as its external player)" }
}
# an update brought another add-on than the one in Kodi (Kodi keeps its own copy of it)
function Invoke-KodiCheck($state) {
    $m = Join-Path (Get-PartDir $InstallDir 'kodi-addon') 'manifest.txt'
    if ((Get-StateValue $state 'kodiAddon') -and (Test-Path -LiteralPath $m) -and (Get-Sha256 $m) -ne (Get-StateValue $state 'kodiAddonBuild')) { Install-KodiRoute $state }
}
function Uninstall-KodiRoute($state) {
    $dst = Get-PartDir $InstallDir 'kodi-addon'
    if (-not (Get-StateValue $state 'kodiAddon') -and -not (Test-Path -LiteralPath $dst)) { return }
    if ($NoKodi) { Info 'Kodi left as it is (-NoKodi)'; return }
    if ($DryRun) { Dry 'would run the Kodi add-on installer''s uninstall'; return }
    if (Test-Path -LiteralPath (Join-Path $dst 'install.ps1')) { [void](Invoke-KodiInstaller $dst 'uninstall') }
    Remove-PartFiles $dst
    foreach ($k in 'kodiAddon', 'kodiAddonBuild') { if ($state.PSObject.Properties[$k]) { $state.PSObject.Properties.Remove($k) } }
}

# The optional Kodi component: the PushMPC Kodi add-on (inputstream.pushmpc for Kodi 21 and 22) and its installer
function Stage-KodiAddon([string]$version) {
    if (-not $KodiPackage -or -not (Test-Path -LiteralPath $KodiPackage)) { Info 'kodi-addon not staged (no -KodiPackage): Kodi plays through mpv as its external player'; return }
    $v = New-Unit 'kodi-addon'
    # the build's own files; the installer and the tables it reads are this tree's
    Get-ChildItem -LiteralPath $KodiPackage | Where-Object { -not (Test-Path -LiteralPath (Join-Path $v $_.Name)) } | Copy-Item -Destination $v -Recurse -Force
    Close-Unit 'kodi-addon' $version @{ 'kodi-api' = '21|22' }
}
