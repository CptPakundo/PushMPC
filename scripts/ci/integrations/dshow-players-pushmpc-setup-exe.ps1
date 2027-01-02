Remove-Item Env:PSModulePath
$p = Start-Process "$env:RUNNER_TEMP\release\PushMPC-Setup.exe" -ArgumentList '/S' -PassThru -RedirectStandardOutput "$env:OUT\setup-out.txt"; if (-not $p.WaitForExit(1100000)) { $p.Kill(); throw 'Setup timed out' }
"Setup exit $($p.ExitCode); filter registered: $(Test-Path 'HKCU:\Software\Classes\CLSID\{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}\InprocServer32')" | Tee-Object -Append "$env:OUT\run.txt"
Get-Content "$env:OUT\setup-out.txt" | Select-String -Pattern 'MPC-BE|Capture|capture' | ForEach-Object { $_.Line } | Tee-Object -Append "$env:OUT\run.txt"
