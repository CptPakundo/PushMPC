# PushMPC Setup's VLC part: the VLC 3 module.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShipFiles); runs in its scope, reads its parameters.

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
    if ($DryRun) { Dry "would run pushmpc-vlc.ps1 -Action Install -Plugin $d\libpushmpc_plugin.dll"; return $true }
    $pd = Join-Path $InstallDir 'vlc'
    $rc = Invoke-SetupScript 'VLC' (Join-Path $d 'pushmpc-vlc.ps1') @('-Action', 'Install', '-Plugin', (Join-Path $d 'libpushmpc_plugin.dll'), '-PluginDir', $pd)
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
    [void](Invoke-SetupScript 'VLC' $s @('-Action', 'Uninstall', '-PluginDir', $d))
    if ((Test-Path -LiteralPath $d) -and -not @(Get-ChildItem -LiteralPath $d -Recurse -File | Where-Object Name -ne 'pushmpc-vlc.ps1').Count) { Remove-Item -LiteralPath $d -Recurse -Force }
    $state.PSObject.Properties.Remove('vlcRoute')
}

# The optional VLC component: the VLC 3 module (-VlcPlugin <libpushmpc_plugin.dll>, built by vlc-plugin.yml) and its
# installer pushmpc-vlc.ps1. Skipped when no plugin build is given.
function Stage-Vlc([string]$version) {
    $v = Join-Path $StageDir 'vlc'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'routes\vlc\install\pushmpc-vlc.ps1'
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
}
