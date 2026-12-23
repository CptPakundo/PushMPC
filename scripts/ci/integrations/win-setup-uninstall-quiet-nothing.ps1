$log = "$env:RUNNER_TEMP\ux.txt"; $s = "$env:RUNNER_TEMP\snap"
$q = (Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC' -ErrorAction SilentlyContinue).QuietUninstallString
# MPC Video Renderer: the display nits the filter sets for the active display and HDR profile (a marker here)
# must survive the uninstall; tone mapping on/off and type go back to the seeded backup ("absent": removed)
$vr = 'HKCU:\Software\MPC-BE Filters\MPC Video Renderer'
if (-not (Test-Path $vr)) { New-Item $vr -Force | Out-Null }
New-ItemProperty $vr -Name HdrDisplayNits -PropertyType DWord -Value 1234 -Force | Out-Null
$vrBefore = Get-ItemProperty $vr -ErrorAction SilentlyContinue
"MPC-VR before uninstall: HdrLocalToneMapping $($vrBefore.HdrLocalToneMapping), type $($vrBefore.HdrLocalToneMappingType), nits $($vrBefore.HdrDisplayNits)" | Tee-Object -Append $log
if ($q) { $p = Start-Process cmd.exe -ArgumentList '/c', "`"$q`"" -PassThru; $p.WaitForExit(300000) | Out-Null; "uninstall exit $($p.ExitCode)" | Tee-Object -Append $log }
$bad = @()
$vrAfter = Get-ItemProperty $vr -ErrorAction SilentlyContinue
"MPC-VR after uninstall: HdrLocalToneMapping $($vrAfter.HdrLocalToneMapping), type $($vrAfter.HdrLocalToneMappingType), nits $($vrAfter.HdrDisplayNits)" | Tee-Object -Append $log
if ($null -ne $vrAfter.HdrLocalToneMapping -or $null -ne $vrAfter.HdrLocalToneMappingType) { $bad += 'MPC-VR tone mapping not restored to the backup (absent)' }
if ($vrAfter.HdrDisplayNits -ne 1234) { $bad += "MPC-VR HdrDisplayNits changed by the uninstall: $($vrAfter.HdrDisplayNits) (must stay 1234)" }
foreach ($k in 'MPC-HC', 'VideoLAN') {
  reg export "HKCU\Software\$k" "$s\after-$k.reg" /y 2>$null | Out-Null
  $b = if (Test-Path "$s\before-$k.reg") { Get-Content "$s\before-$k.reg" } else { @() }; $a = if (Test-Path "$s\after-$k.reg") { Get-Content "$s\after-$k.reg" } else { @() }
  if (($b -join "`n") -ne ($a -join "`n")) { $d = Compare-Object @($b + '') @($a + ''); $bad += "HKCU\Software\$k differs: $(($d | Select-Object -First 6 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }) -join ' ; ')" }
}
(Get-ItemProperty HKCU:\Environment -ErrorAction SilentlyContinue).PSObject.Properties | Where-Object Name -notlike 'PS*' | ForEach-Object { "$($_.Name)=$($_.Value)" } | Sort-Object | Set-Content "$s\after-env.txt"
if ((@(Get-Content "$s\before-env.txt" -ErrorAction SilentlyContinue) -join "`n") -ne (@(Get-Content "$s\after-env.txt" -ErrorAction SilentlyContinue) -join "`n")) { $bad += 'HKCU\Environment differs' }
Get-ChildItem "$env:APPDATA\vlc" -Recurse -File -ErrorAction SilentlyContinue | Get-FileHash | ForEach-Object { "$($_.Hash) $($_.Path)" } | Set-Content "$s\after-vlc.txt"
if ((@(Get-Content "$s\before-vlc.txt" -ErrorAction SilentlyContinue) -join "`n") -ne (@(Get-Content "$s\after-vlc.txt" -ErrorAction SilentlyContinue) -join "`n")) {
  $vd = Compare-Object @(@(Get-Content "$s\before-vlc.txt" -ErrorAction SilentlyContinue) + '') @(@(Get-Content "$s\after-vlc.txt" -ErrorAction SilentlyContinue) + '') | Where-Object { $_.InputObject }
  $rcNow = @(Get-Content "$env:APPDATA\vlc\vlcrc" -ErrorAction SilentlyContinue | Where-Object { $_.Trim() -and $_ -notmatch '^\s*#' })
  $bad += "VLC settings differ: $(($vd | Select-Object -First 8 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }) -join ' ; ')$(if ($rcNow.Count) { '; vlcrc now: ' + ($rcNow -join ' | ') })"
}
foreach ($k in 'HKCU:\Software\PushMPC', 'HKCU:\Software\Classes\CLSID\{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}', 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PushMPC') { if (Test-Path $k) { $bad += "left: $k" } }
if (Test-Path "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\PushMPC") { $bad += 'left: Start menu folder PushMPC' }
if (Test-Path "$env:APPDATA\PushMPC\kodi-addon.installed") { $bad += 'left: the Kodi add-on marker' }
if (Test-Path "$env:APPDATA\Kodi\addons\inputstream.pushmpc") { $bad += 'left: the Kodi add-on' }
function PlexSnap([string]$f) { @(foreach ($d in "$env:ProgramFiles\Plex\Plex HTPC", "$env:ProgramFiles\Plex\Plex") { Get-ChildItem $d -Recurse -File -ErrorAction SilentlyContinue | Sort-Object FullName | ForEach-Object { "$((Get-FileHash $_.FullName).Hash) $($_.FullName)" } }) + @(foreach ($c in "$env:LOCALAPPDATA\Plex HTPC\mpv.conf", "$env:LOCALAPPDATA\Plex\mpv.conf") { "$c $(if (Test-Path $c) { (Get-FileHash $c).Hash } else { 'absent' })" }) | Set-Content $f }
PlexSnap "$s\after-plex.txt"
$pd = Compare-Object @(Get-Content "$s\before-plex.txt") @(Get-Content "$s\after-plex.txt")
if ($pd) { $bad += "Plex's folders or mpv.conf not as before: $(($pd | Select-Object -First 6 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }) -join ' ; ')" }
if (Test-Path "$env:ProgramData\PushMPC\plex-native") { $bad += 'left: the Plex proxy backup folder' }
if (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Plex libmpv check' -ErrorAction SilentlyContinue) { $bad += 'left: the Plex logon check task' }
if (Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Plex proxy check' -ErrorAction SilentlyContinue) { $bad += 'left: the Plex proxy logon check task' }
$left = @(Get-ChildItem "$env:LOCALAPPDATA\PushMPC" -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -notin 'logs', 'PushMpcSetup.exe' } | ForEach-Object Name)
if ($left) { $bad += "left in the install folder: $($left -join ', ')" }
"after uninstall: $(if ($bad) { $bad -join ' / ' } else { 'nothing left; MPC-HC, VLC, Plex and the environment as before' })" | Tee-Object -Append $log
@('## win-setup', '', '```') + (Get-Content $log) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
Copy-Item "$env:LOCALAPPDATA\PushMPC\logs" "$env:RUNNER_TEMP\pushmpc-logs" -Recurse -ErrorAction SilentlyContinue
if ($bad) { foreach ($b in $bad) { Write-Host "::error::$b" }; exit 1 }
exit 0
