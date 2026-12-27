$out = "$env:RUNNER_TEMP\sp.txt"
$files = @("$env:APPDATA\Stremio\mpv-config.txt", "$env:LOCALAPPDATA\PushMPC\stremio\mpv.conf", "$env:LOCALAPPDATA\Plex\mpv.conf", "$env:LOCALAPPDATA\Plex HTPC\mpv.conf")
$snap = { foreach ($f in $files) { if (Test-Path $f) { "$f=$((Get-FileHash $f).Hash)" } else { "$f=absent" } } }
# Stremio's installer starts Stremio; the writer leaves a running Stremio alone (it rewrites its settings)
Get-Process stremio-shell-ng, stremio, stremio-runtime -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep 2
$before = & $snap
. ./integrations/mpv/mpv-integration.ps1
$rows = Invoke-PmMpvIntegration -Action Install
$rows | Format-Table -AutoSize -Wrap | Out-String -Width 300 | Tee-Object -Append $out
foreach ($f in $files) { if (Test-Path $f) { "--- $f"; Get-Content $f } }
Invoke-PmMpvIntegration -Action Uninstall | Format-Table -AutoSize -Wrap | Out-String -Width 300
$diff = Compare-Object $before (& $snap)
@('## stremio-plex', '', '```') + (Get-Content $out) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
if ($diff) { $diff | Format-Table | Out-String -Width 300; Write-Host '::error::uninstall did not restore exactly'; exit 1 }
Write-Host "::notice title=Stremio/Plex writers::$((($rows | ForEach-Object { "$($_.Player): $($_.Result)" }) -join '; '))"
