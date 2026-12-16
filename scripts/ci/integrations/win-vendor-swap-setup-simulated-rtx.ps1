$log = "$env:RUNNER_TEMP\swap.txt"
# as win-setup: Setup's PowerShell 5.1 without pwsh's module path; PushMPC's own mpv (--mpv-build, the artifact's zip)
# so the install has a player route even with no player installed on this runner
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
$env:PUSHMPC_MPVBUILD_ZIP = (Get-ChildItem "$env:RUNNER_TEMP\release" -Filter 'PushMPC-mpv-windows-*.zip' | Select-Object -First 1).FullName
$p = Start-Process "$env:RUNNER_TEMP\release\PushMPC-Setup.exe" -ArgumentList '/S', '--mpv-build' -PassThru -RedirectStandardOutput "$env:RUNNER_TEMP\setup-out.txt"
$env:PSModulePath = $keep
if (-not $p.WaitForExit(1400000)) { $p.Kill(); throw 'Setup timed out' }
"Setup exit $($p.ExitCode)" | Tee-Object -Append $log
$m = "$env:LOCALAPPDATA\PushMPC\runtime\manifest.txt"
$v = (Select-String -Path $m -Pattern '^vendor=(.+)$' -ErrorAction SilentlyContinue | Select-Object -First 1)
"after Setup: runtime vendor $(if ($v) { $v.Matches[0].Groups[1].Value } else { '(none)' })" | Tee-Object -Append $log
if ($p.ExitCode -ne 0) { throw "Setup exit $($p.ExitCode)" }
if (-not $v -or $v.Matches[0].Groups[1].Value -ne 'NVIDIA') { throw 'Setup on an RTX 4090 did not install NVIDIA''s runtime package' }
