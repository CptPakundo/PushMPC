$log = "$env:RUNNER_TEMP\ux.txt"; $s = "$env:RUNNER_TEMP\snap"
function PlexSnap([string]$f) { @(foreach ($d in "$env:ProgramFiles\Plex\Plex HTPC", "$env:ProgramFiles\Plex\Plex") { Get-ChildItem $d -Recurse -File -ErrorAction SilentlyContinue | Sort-Object FullName | ForEach-Object { "$((Get-FileHash $_.FullName).Hash) $($_.FullName)" } }) + @(foreach ($c in "$env:LOCALAPPDATA\Plex HTPC\mpv.conf", "$env:LOCALAPPDATA\Plex\mpv.conf") { "$c $(if (Test-Path $c) { (Get-FileHash $c).Hash } else { 'absent' })" }) | Set-Content $f }
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
$p = Start-Process "$env:RUNNER_TEMP\release\PushMPC-Setup.exe" -ArgumentList '/S' -PassThru
$env:PSModulePath = $keep
if (-not $p.WaitForExit(900000)) { $p.Kill(); throw 'Setup timed out' }
$sl = Get-ChildItem "$env:LOCALAPPDATA\PushMPC\logs" -Filter 'setup*.log' | Sort-Object LastWriteTime | Select-Object -Last 1
"fallback Setup exit $($p.ExitCode)" | Tee-Object -Append $log
(Get-Content $sl.FullName | Select-String -Pattern 'Plex' | ForEach-Object Line) | Tee-Object -Append $log
$bad = @()
$plexState = @(Get-Content "$env:LOCALAPPDATA\PushMPC\plex\plex.json" -Raw -ErrorAction SilentlyContinue | ConvertFrom-Json | Where-Object { $_ })
foreach ($d in @("$env:ProgramFiles\Plex\Plex HTPC", "$env:ProgramFiles\Plex\Plex") | Where-Object { Test-Path "$_\libmpv-2.dll" }) {
  if (Test-Path "$d\avfilter-8-plex.dll") { $bad += "${d}: the proxy stayed although the swap was tried (both)" }
  if (-not @($plexState | Where-Object { $_.Dir -eq $d }).Count) { $bad += "${d}: no libmpv swap after the proxy failed" }
}
if (Test-Path "$env:LOCALAPPDATA\PushMPC\plexnative") { $bad += 'the proxy folder stayed after the fallback' }
$q = (Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC' -ErrorAction SilentlyContinue).QuietUninstallString
if ($q) { $u = Start-Process cmd.exe -ArgumentList '/c', "`"$q`"" -PassThru; $u.WaitForExit(300000) | Out-Null; "fallback uninstall exit $($u.ExitCode)" | Tee-Object -Append $log }
PlexSnap "$s\after2-plex.txt"
if (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Plex libmpv check' -ErrorAction SilentlyContinue) { $bad += 'left after the fallback: the Plex logon check task' }
if (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Plex proxy check' -ErrorAction SilentlyContinue) { $bad += 'left after the fallback: the Plex proxy logon check task' }
if (Test-Path "$env:ProgramData\PushMPC\plex-native") { $bad += 'left after the fallback: the Plex proxy backup folder' }
$pd = Compare-Object @(Get-Content "$s\before-plex.txt") @(Get-Content "$s\after2-plex.txt")
if ($pd) { $bad += "after the fallback's uninstall, Plex's folders or mpv.conf not as before: $(($pd | Select-Object -First 6 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }) -join ' ; ')" }
"Plex fallback: $(if ($bad) { $bad -join ' / ' } else { 'proxy out, libmpv swap in; uninstall put Plex back bit for bit' })" | Tee-Object -Append $log
@('## Plex fallback', '', '```') + (Get-Content $log | Select-Object -Last 30) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
Copy-Item "$env:LOCALAPPDATA\PushMPC\logs" "$env:RUNNER_TEMP\pushmpc-logs2" -Recurse -ErrorAction SilentlyContinue
if ($bad) { foreach ($b in $bad) { Write-Host "::error::$b" }; exit 1 }
exit 0
