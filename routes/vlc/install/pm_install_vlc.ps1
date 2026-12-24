# PushMPC Setup's VLC part: the VLC 3 module.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShip.app); runs in its scope, reads its parameters.

# ------------------------------------------------------------------------------------------------ VLC (optional component)
# The VLC 3 module (the part vlc: libpushmpc_plugin.dll and its installer pushmpc-vlc.ps1) is set up in its own folder by that installer
# when VLC is found; a release without the part hands VLC to capture mode.
function Install-VlcRoute($state) {
    if ($NoVlc) { Info 'VLC: left out, as chosen'; return $true }
    if (-not (Find-PlayerFile 'vlc')) { return $true }
    if (-not (Install-Unit 'vlc')) { return $false }
    $pd = Get-PartDir $InstallDir 'vlc'
    if ($DryRun) { Dry "would run pushmpc-vlc.ps1 -Action Install -Plugin $pd\libpushmpc_plugin.dll"; return $true }
    $rc = Invoke-SetupScript 'VLC' (Join-Path $pd 'pushmpc-vlc.ps1') @('-Action', 'Install', '-Plugin', (Join-Path $pd 'libpushmpc_plugin.dll'), '-PluginDir', $pd)
    if ($rc -eq 0) { Set-StateValue $state 'vlcRoute' $pd; return $true }
    Warn "VLC: its installer returned $rc (capture mode covers VLC)"; return $false
}
function Uninstall-VlcRoute($state) {
    $d = Get-StateValue $state 'vlcRoute'
    if (-not $d -or $NoVlc) { return }
    $s = Join-Path $d 'pushmpc-vlc.ps1'
    if (-not (Test-Path -LiteralPath $s)) { Warn 'pushmpc-vlc.ps1 not found: VLC''s settings are not put back (run Setup''s Repair first)'; return }
    if ($DryRun) { Dry 'would run pushmpc-vlc.ps1 -Action Uninstall'; return }
    $ours = Get-PartFiles $d
    $rc = Invoke-SetupScript 'VLC' $s @('-Action', 'Uninstall', '-PluginDir', $d)
    if ($rc -ne 0) { Warn "VLC: its uninstall returned ${rc}: its files stay in $d"; return }
    Remove-PartFiles $d $ours
    $state.PSObject.Properties.Remove('vlcRoute')
}

# The optional VLC component: the VLC 3 module (-VlcPlugin <libpushmpc_plugin.dll>, built by vlc-plugin.yml) and its
# installer pushmpc-vlc.ps1. Skipped when no plugin build is given.
function Stage-Vlc([string]$version) {
    if (-not $VlcPlugin -or -not (Test-Path -LiteralPath $VlcPlugin)) { Info 'vlc not staged (no -VlcPlugin build): VLC is covered by capture mode'; return }
    $v = New-Unit 'vlc'
    Copy-Item -LiteralPath $VlcPlugin (Join-Path $v 'libpushmpc_plugin.dll')
    $sign = @((Join-Path $v 'libpushmpc_plugin.dll'))
    # pushcore for VLC (VFG, DLSS-G, PushFlow, FSR FG, zero copy) and PushMPC's Direct3D 11 output (driver SR, else NIS)
    $d3 = if ($VlcD3d11) { $VlcD3d11 } else { Join-Path (Split-Path -Parent $VlcPlugin) 'libpushmpc_d3d11_plugin.dll' }
    $cd = if ($VlcBridge) { Join-Path (Split-Path -Parent $VlcBridge) 'pushmpc_content.dll' } else { '' }   # ContentDetect + the image model (vlc-plugin.yml's bridge-win64)
    foreach ($x in @(@($VlcBridge, 'pm_pushcore.dll', 'VLC gets the portable engine only'), @($d3, 'libpushmpc_d3d11_plugin.dll', 'VLC keeps its own output'), @($cd, 'pushmpc_content.dll', 'VLC measures no content'))) {
        if ($x[0] -and (Test-Path -LiteralPath $x[0])) { Copy-Item -LiteralPath $x[0] (Join-Path $v $x[1]); $sign += (Join-Path $v $x[1]) }
        else { Warn "vlc: no $($x[1]) staged ($($x[2]))" }
    }
    Invoke-CodeSign $sign
    Close-Unit 'vlc' $version @{ 'vlc-api' = '3.0' }
}
