$out = "$env:RUNNER_TEMP\sp.txt"
$vsp = "$env:LOCALAPPDATA\PushMPC\vsplugin"; $lua = "$vsp\pushmpc.lua".Replace('\', '/'); $vpy = "$vsp\pushmpc.vpy".Replace('\', '/')
$env:PATH = "$env:VSSCRIPT_DIR;$env:PATH"
$sdll = "$env:LOCALAPPDATA\Programs\Stremio\libmpv-2.dll"
if (Test-Path $sdll) {
  $env:PUSHMPC_VS_LOG_DIR = "$env:RUNNER_TEMP\vslog-stremio"; New-Item -ItemType Directory $env:PUSHMPC_VS_LOG_DIR -Force | Out-Null
  # our config with the script, in Stremio's libmpv (with the runtime on PATH, as -RuntimeOnPath sets it)
  $r = pwsh -NoProfile -File integrations/mpv/tests/libmpv-host.ps1 -Dll $sdll -Options "scripts=$lua|script-opts=pushmpc-vpy=$vpy|hwdec=auto-copy" 2>&1 | Out-String
  $rc = $LASTEXITCODE; Write-Host $r
  $plug = (Get-ChildItem $env:PUSHMPC_VS_LOG_DIR -Filter *.log -ErrorAction SilentlyContinue | Get-Content) -match 'backend: |portable: output'
  "Stremio libmpv + pushmpc.lua: host exit $rc; plugin log: $(($plug | Select-Object -First 2) -join ' | ')" | Tee-Object -Append $out
  Write-Host "::notice title=Stremio libmpv + pushmpc.lua::host exit $rc; plugin: $(($plug | Select-Object -First 2) -join ' | ')"
}
foreach ($d in @("$env:ProgramFiles\Plex\Plex", "$env:ProgramFiles\Plex\Plex HTPC")) {
  if (-not (Test-Path "$d\libmpv-2.dll")) { continue }
  # baseline: the same host without our script (does this libmpv play the generated source here at all?)
  $b = pwsh -NoProfile -File integrations/mpv/tests/libmpv-host.ps1 -Dll "$d\libmpv-2.dll" -Options "msg-level=all=info" 2>&1 | Out-String
  $brc = $LASTEXITCODE; Write-Host $b
  $r = pwsh -NoProfile -File integrations/mpv/tests/libmpv-host.ps1 -Dll "$d\libmpv-2.dll" -Options "scripts=$lua|script-opts=pushmpc-mode=vsr,pushmpc-scaling=nvidia" 2>&1 | Out-String
  $rc = $LASTEXITCODE; Write-Host $r
  if ($brc -ne 0) {
    Write-Host "::notice title=$(Split-Path $d -Leaf) libmpv baseline::the libmpv cannot play the generated source here either (baseline exit $brc): the vsr soft-failure check is not conclusive on this runner"
    continue
  }
  "$(Split-Path $d -Leaf) libmpv + pushmpc.lua (vsr): host exit $rc (0 = played to the end: a failing d3d11vpp on WARP must not stop playback)" | Tee-Object -Append $out
  Write-Host "::notice title=$(Split-Path $d -Leaf) libmpv + pushmpc.lua (vsr)::host exit $rc; $((($r -split "`n") -match 'd3d11vpp|super resolution|pushmpc') -join ' | ')"
  if ($rc -ne 0) { Write-Host "::error::playback in Plex's libmpv did not reach the end with pushmpc.lua in vsr mode"; exit 1 }
}
exit 0   # the host's last exit code would otherwise become this step's
