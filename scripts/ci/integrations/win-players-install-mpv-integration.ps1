. ./integrations/mpv/mpv-integration.ps1
$rows = Invoke-PmMpvIntegration -Action Install -RuntimeOnPath
$rows | Format-Table -AutoSize -Wrap | Out-String -Width 300 | Tee-Object "$env:RUNNER_TEMP\install.txt"
$want = 'mpv (shinchiro build)', 'mpv.net', 'MPC-QT', 'Jellyfin MPV Shim'
$fails = 0
foreach ($w in $want) { $r = $rows | Where-Object Player -eq $w; if (-not $r -or $r.Result -ne 'installed') { Write-Host "::error::$w not installed: $($r.Result) $($r.Note)"; $fails++ } }
if (Test-Path "$env:ProgramFiles\Kodi\kodi.exe") { if (($rows | Where-Object Player -eq 'Kodi').Result -ne 'installed') { Write-Host '::error::Kodi not installed'; $fails++ } }
Get-Content "$env:APPDATA\mpv\mpv.conf"; Get-Content "$env:APPDATA\mpc-qt\settings.json"
# no NVIDIA RTX on the runner: the ArtCNN fallback for every video (C4F16 for an unknown GPU)
if ((Get-Content "$env:APPDATA\mpv\mpv.conf" -Raw) -notmatch "pushmpc-shaders=.*ArtCNN_C4F16_fragment\.glsl[\s\S]*pushmpc-shaders-when=always") { Write-Host "::error::mpv.conf has no ArtCNN shader lines"; $fails++ }; Get-Content "$env:APPDATA\jellyfin-mpv-shim\conf.json"
if (Test-Path "$env:APPDATA\Kodi\userdata\playercorefactory.xml") { Get-Content "$env:APPDATA\Kodi\userdata\playercorefactory.xml" }
exit $fails
