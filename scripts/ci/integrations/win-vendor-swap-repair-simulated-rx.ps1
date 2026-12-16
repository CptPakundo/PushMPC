$log = "$env:RUNNER_TEMP\swap.txt"; $pm = "$env:LOCALAPPDATA\PushMPC"
$plan = (& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$pm\filter\pushmpc-install.ps1" gpu-vendor -Machine 2>&1 | Out-String)
"gpu-vendor before Repair: $(($plan -split "`r?`n" | Where-Object { $_ -match 'plan\|' }) -join ' ')" | Tee-Object -Append $log
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
$p = Start-Process "$pm\PushMpcSetup.exe" -ArgumentList '--repair', '--quiet' -PassThru
$env:PSModulePath = $keep
if (-not $p.WaitForExit(1600000)) { $p.Kill(); throw 'Repair timed out' }
"Repair exit $($p.ExitCode)" | Tee-Object -Append $log
$sl = Get-ChildItem "$pm\logs" -Filter 'setup*.log' | Sort-Object LastWriteTime | Select-Object -Last 1
$text = if ($sl) { Get-Content $sl.FullName -Raw } else { '' }
($text -split "`r?`n" | Select-String -Pattern 'graphics card changed|runtime package|Veyra|FSR SDK|vendor|GPU:' | ForEach-Object Line) | Tee-Object -Append $log
$v = (Select-String -Path "$pm\runtime\manifest.txt" -Pattern '^vendor=(.+)$' -ErrorAction SilentlyContinue | Select-Object -First 1)
$vendor = if ($v) { $v.Matches[0].Groups[1].Value } else { '(none)' }
$fxDir = Get-ChildItem "$pm\runtime" -Recurse -Directory -Filter fidelityfx -ErrorAction SilentlyContinue | Where-Object FullName -match 'runtime_local\\amd\\fidelityfx$' | Select-Object -First 1
$fx = @(if ($fxDir) { Get-ChildItem $fxDir.FullName -Filter '*.dll' })
$fs = Get-ItemProperty 'HKCU:\Software\PushMPC\SelfTest\Fsr4Int8' -ErrorAction SilentlyContinue; $st = $fs.Result
$after = (& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$pm\filter\pushmpc-install.ps1" gpu-vendor -Machine 2>&1 | Out-String)
$row = ($after -split "`r?`n" | Where-Object { $_ -match 'plan\|vendor=' }) -join ' '
"after Repair: runtime vendor $vendor; FidelityFX DLLs $($fx.Count); SelfTest\Fsr4Int8 '$st'; gpu-vendor: $row" | Tee-Object -Append $log
$bad = @()
if ($p.ExitCode -ne 0) { $bad += "Repair exit $($p.ExitCode)" }
if ($vendor -ne 'AMD') { $bad += "runtime manifest vendor $vendor (want AMD)" }
if ($text -notmatch 'graphics card changed') { $bad += 'no "graphics card changed" line in the log' }
if ($text -match 'FSR SDK 2\.4\.0 not installed') { $bad += 'FSR SDK 2.4.0 not installed' }
if (-not $fx.Count) { $bad += 'no FidelityFX DLLs under runtime_local\amd\fidelityfx' }
if ($st -ne 'pass') { $bad += "SelfTest\Fsr4Int8 Result '$st' (want pass; reason: $($fs.Reason))" }
# before Repair the plan names the change (plan|cards=AMD); after it AMD's package is installed, so no change is left
if ($plan -notmatch 'plan\|cards=') { $bad += 'gpu-vendor before Repair: no plan|cards= row (the swap was not detected)' }
if ($row -notmatch 'vendor=AMD' -or $after -match 'plan\|cards=') { $bad += "gpu-vendor after Repair: $row$(if ($after -match 'plan\|cards=') { ' (still a cards= change row)' })" }
@('## Vendor swap NVIDIA -> AMD (Repair)', '', '```') + (Get-Content $log) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
if ($bad) { $bad | ForEach-Object { Write-Host "::error::$_" }; exit 1 }
