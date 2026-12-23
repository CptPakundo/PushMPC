$log = "$env:RUNNER_TEMP\ux.txt"
# every value of the seeded key, by key and name: Setup may add values (MlRuntime), never drop or change one
function Values([string]$file) {
  $o = @{}; $cur = ''
  foreach ($l in Get-Content $file) { if ($l -match '^\[(.+)\]$') { $cur = $Matches[1] } elseif ($l -match '^"([^"]+)"=(.*)$') { $o["$cur|$($Matches[1])"] = $Matches[2] } }
  $o
}
function Check([string]$when) {
  $f = "$env:RUNNER_TEMP\snap\pushmpc-$when.reg"
  reg export 'HKCU\Software\PushMPC' $f /y | Out-Null
  $s = Values "$env:RUNNER_TEMP\snap\pushmpc-seeded.reg"; $now = if (Test-Path $f) { Values $f } else { @{} }
  $lost = @($s.Keys | Where-Object { $now[$_] -ne $s[$_] } | Sort-Object)
  "after the $when`: $($s.Count) seeded values, $($lost.Count) lost or changed$(if ($lost) { ': ' + ($lost -join ', ') })" | Tee-Object -Append $log | Out-Host
  $lost.Count
}
$bad = Check 'install'
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
$p = Start-Process "$env:LOCALAPPDATA\PushMPC\PushMpcSetup.exe" -ArgumentList '--repair', '--quiet' -PassThru
$env:PSModulePath = $keep
if (-not $p.WaitForExit(900000)) { $p.Kill(); throw 'repair timed out' }
"repair exit $($p.ExitCode)" | Tee-Object -Append $log
$bad += Check 'repair'
if ($p.ExitCode -ne 0) { Write-Host "::error::repair exit $($p.ExitCode)"; exit 1 }
if ($bad) { Write-Host "::error::Setup dropped or changed $bad of the earlier PushMPC settings (R-REG1)"; exit 1 }
exit 0
