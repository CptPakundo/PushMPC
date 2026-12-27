$p = Start-Process $env:POT_EXE -PassThru; Start-Sleep 15
if (-not $p.HasExited) { [void]$p.CloseMainWindow(); if (-not $p.WaitForExit(15000)) { $p.Kill() } }
reg export 'HKCU\Software\DAUM\PotPlayerMini64' "$env:RUNNER_TEMP\pot-before.reg" /y | Out-Null
if (Test-Path 'HKCU:\Software\DAUM\PotPlayerMini64\Override') { reg export 'HKCU\Software\DAUM\PotPlayerMini64\Override' "$env:RUNNER_TEMP\override-before.reg" /y | Out-Null } else { 'absent' | Set-Content "$env:RUNNER_TEMP\override-before.reg" }
(Get-ChildItem 'HKCU:\Software\DAUM\PotPlayerMini64' | ForEach-Object PSChildName) -join ', ' | Tee-Object -Append "$env:RUNNER_TEMP\pot.txt"
