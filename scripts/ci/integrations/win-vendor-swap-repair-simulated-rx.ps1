$log = "$env:RUNNER_TEMP\swap.txt"; $pm = "$env:LOCALAPPDATA\PushMPC"
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
$p = Start-Process "$pm\PushMpcSetup.exe" -ArgumentList '--repair', '--quiet' -PassThru
$env:PSModulePath = $keep
if (-not $p.WaitForExit(1600000)) { $p.Kill(); throw 'Repair timed out' }
"Repair exit $($p.ExitCode)" | Tee-Object -Append $log
$r = (Get-Content "$pm\components-state.json" -Raw | ConvertFrom-Json).records
"after Repair: $(($r.PSObject.Properties | ForEach-Object { "$($_.Name)=$($_.Value.status)" }) -join ' ')" | Tee-Object -Append $log
$fx = @(Get-ChildItem "$pm\runtime\runtime_local\amd\fidelityfx" -Filter '*.dll' -ErrorAction SilentlyContinue)
$bad = @()
if ($p.ExitCode -ne 0) { $bad += "Repair exit $($p.ExitCode)" }
if ($r.'nr-rx7000'.status -ne 'installed') { $bad += "the Radeon's own part is not installed ($($r.'nr-rx7000'.why))" }
if ($r.'nvidia-dlss'.status -eq 'installed' -or (Test-Path "$pm\runtime\runtime\experimental\nvngx_dlss.dll")) { $bad += 'a part only a GeForce uses is still there' }
if (-not $fx.Count) { $bad += 'no FidelityFX DLLs under runtime_local\amd\fidelityfx' }
@('## Vendor swap NVIDIA -> AMD (Repair)', '', '```') + (Get-Content $log) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
if ($bad) { $bad | ForEach-Object { Write-Host "::error::$_" }; exit 1 }
