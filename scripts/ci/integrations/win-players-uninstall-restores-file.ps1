. ./integrations/mpv/mpv-integration.ps1
Invoke-PmMpvIntegration -Action Uninstall | Format-Table -AutoSize -Wrap | Out-String -Width 300
$files = Get-Content "$env:RUNNER_TEMP\files.txt"
$snap = foreach ($f in $files) { if (Test-Path $f) { "$f=$((Get-FileHash $f).Hash)" } else { "$f=absent" } }
$snap += "PATH=" + [Environment]::GetEnvironmentVariable('Path', 'User')
$diff = Compare-Object (Get-Content "$env:RUNNER_TEMP\before.txt") $snap
if ($diff) { $diff | Format-Table -AutoSize | Out-String -Width 300; Write-Host '::error::uninstall did not restore exactly'; exit 1 }
Write-Host "all $($files.Count) files and the user PATH are as before"
