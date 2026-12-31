$log = "$env:RUNNER_TEMP\ux.txt"; $bad = @()
$inst = "$env:LOCALAPPDATA\PushMPC"; $sk = 'HKCU:\Software\PushMPC-Sandbox'; $dl = "$env:TEMP\PushMPC-Setup-dry-run.log"
# every file and folder of the install, with size and write time
function Snap { Get-ChildItem $inst -Recurse -Force | ForEach-Object { '{0}|{1}|{2}' -f $_.FullName.Substring($inst.Length), $(if ($_.PSIsContainer) { 'dir' } else { $_.Length }), $_.LastWriteTimeUtc.Ticks } | Sort-Object }
if (Test-Path $sk) { Write-Host "::error::precondition: $sk exists before the dry runs"; exit 1 }
$before = @(Snap)
foreach ($op in '--repair', '--update') {
  Remove-Item $dl -Force -ErrorAction SilentlyContinue
  $keep = $env:PSModulePath; Remove-Item Env:PSModulePath
  $p = Start-Process "$inst\PushMpcSetup.exe" -ArgumentList '--sandbox', '--dry-run', '--quiet', $op -PassThru
  $env:PSModulePath = $keep
  if (-not $p.WaitForExit(600000)) { $p.Kill(); $bad += "$op dry run timed out"; continue }
  "dry run $op`: exit $($p.ExitCode); its log in %TEMP%: $(Test-Path $dl)" | Tee-Object -Append $log
  Get-Content $dl -ErrorAction SilentlyContinue | Select-Object -Last 6 | Tee-Object -Append $log
  if ($p.ExitCode -ne 0) { $bad += "$op dry run exit $($p.ExitCode)" }
  if (-not (Test-Path $dl)) { $bad += "$op dry run: no $dl (did it run, and where did it log?)" }
  if (Test-Path $sk) { $bad += "$op dry run left $sk behind: $((reg query 'HKCU\Software\PushMPC-Sandbox' /s) -join ' | ')" }
}
$diff = @(Compare-Object $before @(Snap) | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" })
"install folder: $($before.Count) entries, $($diff.Count) changed by the dry runs" | Tee-Object -Append $log
if ($diff) { $diff | Select-Object -First 20 | Tee-Object -Append $log; $bad += "the dry runs changed the install folder ($($diff.Count) entries; logs\setup.log among them: $([bool]($diff -match '\\logs\\setup')))" }
if ($bad) { foreach ($b in $bad) { Write-Host "::error::$b" }; exit 1 }
exit 0
