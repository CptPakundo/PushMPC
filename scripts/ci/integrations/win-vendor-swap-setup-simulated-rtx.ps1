$log = "$env:RUNNER_TEMP\swap.txt"
# as win-setup: Setup's PowerShell 5.1 without pwsh's module path; PushMPC's own mpv (--mpv-build, the artifact's package)
# so the install has a player route even with no player installed on this runner
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
$env:PUSHMPC_PACKAGES = "$env:RUNNER_TEMP\release"
$p = Start-Process "$env:RUNNER_TEMP\release\PushMPC-Setup.exe" -ArgumentList '/S', '--mpv-build' -PassThru -RedirectStandardOutput "$env:RUNNER_TEMP\setup-out.txt"
$env:PSModulePath = $keep
if (-not $p.WaitForExit(1400000)) { $p.Kill(); throw 'Setup timed out' }
"Setup exit $($p.ExitCode)" | Tee-Object -Append $log
$r = (Get-Content "$env:LOCALAPPDATA\PushMPC\components-state.json" -Raw | ConvertFrom-Json).records
"after Setup: $(($r.PSObject.Properties | ForEach-Object { "$($_.Name)=$($_.Value.status)" }) -join ' ')" | Tee-Object -Append $log
if ($p.ExitCode -ne 0) { throw "Setup exit $($p.ExitCode)" }
if ($r.'nvidia-dlss'.status -ne 'installed') { throw 'Setup on an RTX 4090 did not install NVIDIA''s parts' }
