# Windows PowerShell 5.1 next to this pwsh step: PowerShell 7's PSModulePath breaks 5.1's built-in modules, so
# probe both and run Setup with the variable removed, as from Explorer
$wps = "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe"
"powershell.exe 5.1 with pwsh's PSModulePath: $(& $wps -NoProfile -Command '(Get-AuthenticodeSignature $env:SystemRoot\explorer.exe).Status' 2>&1)" | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
"powershell.exe 5.1 without PSModulePath: $(& $wps -NoProfile -Command '(Get-AuthenticodeSignature $env:SystemRoot\explorer.exe).Status' 2>&1)" | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
"powershell.exe architecture: $(& $wps -NoProfile -Command '$env:PROCESSOR_ARCHITECTURE')" | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
$setup = "$env:RUNNER_TEMP\release\PushMPC-Setup.exe"
$p = Start-Process $setup -ArgumentList '/S' -PassThru -RedirectStandardOutput "$env:RUNNER_TEMP\setup-out.txt"; if (-not $p.WaitForExit(1100000)) { $p.Kill(); throw 'Setup timed out' }
Get-Content "$env:RUNNER_TEMP\setup-out.txt" | Select-Object -Last 40
"Setup exit $($p.ExitCode)" | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
Get-ChildItem "$env:LOCALAPPDATA\PushMPC\logs" -Filter 'setup*.log' -ErrorAction SilentlyContinue | Get-Content | Select-Object -Last 40
$st = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\PushMPC\filter\pushmpc-install.ps1" status -Verify 2>&1); $st | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
if (-not ($st -match 'Visual C\+\+ runtime: complete')) { throw 'an installed file needs a Visual C++ runtime DLL that was not installed with it (the lines above)' }
$reg = (Get-ItemProperty 'HKCU:\Software\Classes\CLSID\{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}\InprocServer32' -ErrorAction SilentlyContinue).'(default)'
"filter registered: $reg" | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
"regsvr32 in System32 is $(if ((Get-Item "$env:SystemRoot\System32\regsvr32.exe").VersionInfo) { 'present' })" | Out-Null
