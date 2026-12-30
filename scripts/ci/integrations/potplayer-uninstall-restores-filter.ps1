Get-Process PotPlayerMini64 -ErrorAction SilentlyContinue | Stop-Process -Force
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/pushmpc-install.ps1 step-uninstall -Part potplayer 2>&1
if (Test-Path 'HKCU:\Software\DAUM\PotPlayerMini64\Override') { reg export 'HKCU\Software\DAUM\PotPlayerMini64\Override' "$env:RUNNER_TEMP\override-after.reg" /y | Out-Null } else { 'absent' | Set-Content "$env:RUNNER_TEMP\override-after.reg" }
$same = (Get-Content "$env:RUNNER_TEMP\override-before.reg" -Raw) -eq (Get-Content "$env:RUNNER_TEMP\override-after.reg" -Raw)
"filter list restored exactly: $same" | Tee-Object -Append "$env:RUNNER_TEMP\pot.txt"
@('## potplayer', '', '```') + (Get-Content "$env:RUNNER_TEMP\pot.txt") + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
Copy-Item "$env:LOCALAPPDATA\PushMPC\logs" "$env:RUNNER_TEMP\pushmpc-logs" -Recurse -ErrorAction SilentlyContinue
if (-not $same) { Write-Host '::error::the Override key differs after uninstall'; exit 1 }
if ($env:OK_A -ne 'True') { Write-Host '::error::PotPlayer did not load the filter from the product entry'; exit 1 }
