New-Item -ItemType Directory "$env:RUNNER_TEMP\swap-logs" -Force | Out-Null
Copy-Item "$env:LOCALAPPDATA\PushMPC\logs\*", "$env:LOCALAPPDATA\PushMPC\components-state.json" "$env:RUNNER_TEMP\swap-logs" -ErrorAction SilentlyContinue
$u = "$env:LOCALAPPDATA\PushMPC\PushMpcSetup.exe"
if (Test-Path $u) { $p = Start-Process $u -ArgumentList '--uninstall', '--quiet' -PassThru; [void]$p.WaitForExit(600000); "uninstall exit $($p.ExitCode)" | Tee-Object -Append "$env:RUNNER_TEMP\swap.txt" }
exit 0
