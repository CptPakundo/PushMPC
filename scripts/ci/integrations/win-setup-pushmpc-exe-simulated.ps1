$log = "$env:RUNNER_TEMP\ux.txt"
# Setup's Windows PowerShell 5.1 must not inherit pwsh's module path (as from Explorer); this step keeps its own
$keep = $env:PSModulePath; Remove-Item Env:PSModulePath
# PushMPC's own mpv too (--mpv-build); its zip is the release artifact's (the download URL exists only for a published release)
$env:PUSHMPC_MPVBUILD_ZIP = (Get-ChildItem "$env:RUNNER_TEMP\release" -Filter 'PushMPC-mpv-windows-*.zip' | Select-Object -First 1).FullName
$p = Start-Process "$env:RUNNER_TEMP\release\PushMPC-Setup.exe" -ArgumentList '/S', '--mpv-build' -PassThru -RedirectStandardOutput "$env:RUNNER_TEMP\setup-out.txt"
$env:PSModulePath = $keep
if (-not $p.WaitForExit(1400000)) { $p.Kill(); throw 'Setup timed out' }
"Setup exit $($p.ExitCode)" | Tee-Object -Append $log
$sl = Get-ChildItem "$env:LOCALAPPDATA\PushMPC\logs" -Filter 'setup*.log' | Sort-Object LastWriteTime | Select-Object -Last 1
$text = Get-Content $sl.FullName -Raw
($text -split "`r?`n" | Select-String -Pattern 'GPU:|Engine for|PushFlow|pmml|AMD FSR SDK|found|Capture mode|Players without|VLC|KMPlayer|MPC-HC|Auto''s starting|Plex|libmpv|self-test|logon check' | ForEach-Object Line) | Tee-Object -Append $log
$pm = "$env:LOCALAPPDATA\PushMPC\pmml"
$epj = Get-Content "$pm\eps\trt-rtx\ep.json" -Raw -ErrorAction SilentlyContinue | ConvertFrom-Json
"pmml runtime: onnxruntime.dll $(Test-Path "$pm\ort\core\onnxruntime.dll"); trt-rtx library $($epj.library) (present $(if ($epj) { Test-Path (Join-Path "$pm\eps\trt-rtx" $epj.library) }))" | Tee-Object -Append $log
# Plex: the proxy route (Plex's own libmpv, a proxy avfilter-8.dll), never the libmpv swap as well
$plexState = Get-Content "$env:LOCALAPPDATA\PushMPC\plex\plex.json" -Raw -ErrorAction SilentlyContinue | ConvertFrom-Json
foreach ($r in @($plexState)) { if ($r) { "Plex swapped: $($r.Name) $($r.Version): libmpv now $((Get-FileHash $r.Dll).Hash) (ours $($r.OursSha)); backup $(Test-Path $r.Backup)" | Tee-Object -Append $log } }
$plexDirs = @("$env:ProgramFiles\Plex\Plex HTPC", "$env:ProgramFiles\Plex\Plex") | Where-Object { Test-Path "$_\libmpv-2.dll" }
foreach ($d in $plexDirs) { "Plex proxy in ${d}: renamed original $(Test-Path "$d\avfilter-8-plex.dll"); builds $(@(Get-ChildItem $d -Filter 'pushmpc-avfilter-8.*.dll').Count); engine $(Test-Path "$d\pushmpc_engine.dll")" | Tee-Object -Append $log }
@(foreach ($c in "$env:LOCALAPPDATA\Plex HTPC\mpv.conf", "$env:LOCALAPPDATA\Plex\mpv.conf") { if (Test-Path $c) { "$c`:"; Get-Content $c | ForEach-Object { "    $_" } } }) | Tee-Object -Append $log
"Plex logon check task (must be absent): $([bool](Get-ScheduledTask -TaskPath '\PushMPC\' -TaskName 'Plex libmpv check' -ErrorAction SilentlyContinue))" | Tee-Object -Append $log
$plan = Get-Content "$env:LOCALAPPDATA\PushMPC\auto-plan.json" -Raw | ConvertFrom-Json
$pmml = [string](Get-Content "$env:LOCALAPPDATA\PushMPC\runtime\runtime\experimental\pushflow\pmml.txt" -Raw -ErrorAction SilentlyContinue)
$cap = Get-Content "$env:LOCALAPPDATA\PushMPC\capture\capture.json" -Raw -ErrorAction SilentlyContinue | ConvertFrom-Json
$lnk = Test-Path "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\PushMPC\PushMPC Capture.lnk"
$mpc = [bool](Get-ChildItem 'HKCU:\Software\MPC-HC\MPC-HC\Filters\x64' -ErrorAction SilentlyContinue | Where-Object { (Get-ItemProperty $_.PSPath).CLSID -eq '{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}' })
"auto-plan.json: family $($plan.family); directshow: $($plan.directshow)" | Tee-Object -Append $log
"pmml.txt: $(($pmml -split "`r?`n" | Where-Object { $_ -match '^(runtime|backend)=' }) -join ' | ')" | Tee-Object -Append $log
"capture mode: $(if ($cap) { 'on for ' + (@($cap.players) -join ', ') } else { 'off' }); Start menu entry: $lnk; MPC-HC entry: $mpc" | Tee-Object -Append $log
$bad = @()
if ($p.ExitCode -ne 0) { $bad += "Setup exit $($p.ExitCode)" }
# the runner has Microsoft's Visual C++ runtime, a user's PC may not: the installed files' import tables say what is missing
$vc = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\PushMPC\filter\pushmpc-install.ps1" status -Verify 2>&1 | Select-String 'Visual C\+\+ runtime'); $vc | Tee-Object -Append $log
if (-not ($vc -match 'runtime: complete')) { $bad += 'an installed file needs a Visual C++ runtime DLL that was not installed with it' }
if ($text -notmatch 'Engine for MPC-HC / MPC-BE / PotPlayer: pushcore: NVIDIA VFG') { $bad += 'no engine choice in the Setup log' }
if ($plan.family -ne 'RTX 40') { $bad += "auto-plan.json family $($plan.family)" }
if (-not ($pmml -match '(?m)^backend=ort:core:trt-rtx:0')) { $bad += 'pmml.txt not written with the TensorRT-RTX EP' }
if (-not ($pmml -match [regex]::Escape("runtime=$pm"))) { $bad += 'pmml.txt does not name the installed pmml runtime' }
if (-not (Test-Path "$pm\ort\core\onnxruntime.dll") -or -not $epj -or -not (Test-Path (Join-Path "$pm\eps\trt-rtx" $epj.library))) { $bad += 'the pmml runtime (ONNX Runtime + TensorRT-RTX EP) is not installed' }
if (@($plexState | Where-Object { $_ }).Count -or (Test-Path "$env:LOCALAPPDATA\PushMPC\plex")) { $bad += 'Plex got the libmpv swap: the proxy route should have been taken (its self-test failed? see the log)' }
if (-not $plexDirs) { $bad += 'no Plex app on the runner' }
foreach ($d in $plexDirs) {
  if (-not (Test-Path "$d\avfilter-8-plex.dll") -or -not (Test-Path "$d\pushmpc_engine.dll")) { $bad += "${d}: the Plex proxy is not in place" }
  $c = if ($d -like '*HTPC') { "$env:LOCALAPPDATA\Plex HTPC\mpv.conf" } else { "$env:LOCALAPPDATA\Plex\mpv.conf" }
  if (-not ((Get-Content $c -Raw -ErrorAction SilentlyContinue) -match 'vf-append=@pushmpc:pushmpc')) { $bad += "${c}: no PushMPC filter line" }
  if ((Get-Content $c -Raw -ErrorAction SilentlyContinue) -match '# >>> PushMPC managed') { $bad += "${c}: the mpv route's block is there as well" }
}
# VLC: PushMPC's module (the release's vlc component) through its installer, so not in capture mode
$vlcrc = Get-Content "$env:APPDATA\vlc\vlcrc" -Raw -ErrorAction SilentlyContinue
"VLC: plugin $(Test-Path "$env:LOCALAPPDATA\PushMPC\vlc\libpushmpc_plugin.dll"); vlcrc video-filter $([regex]::Match("$vlcrc", '(?m)^video-filter=.*$').Value); VLC_PLUGIN_PATH $([Environment]::GetEnvironmentVariable('VLC_PLUGIN_PATH', 'User'))" | Tee-Object -Append $log
if (-not $cap -or -not (@($cap.players) -match 'KMPlayer')) { $bad += 'capture mode not on for KMPlayer' }
if (@($cap.players) -match '^VLC') { $bad += 'VLC went to capture mode: its PushMPC module was not installed' }
if (-not (Test-Path "$env:LOCALAPPDATA\PushMPC\vlc\libpushmpc_plugin.dll") -or "$vlcrc" -notmatch 'pushmpc') { $bad += 'the VLC module is not set up (plugin and vlcrc)' }
if (-not $lnk) { $bad += 'no Start menu entry for capture mode' }
if (-not $mpc) { $bad += 'no MPC-HC filter entry' }
# the Kodi add-on (the release's kodi component) in the Chocolatey Kodi: its installer's marker
$km = "$env:APPDATA\PushMPC\kodi-addon.installed"
"Kodi add-on: marker $(Test-Path $km) $(if (Test-Path $km) { (Get-Content $km) -join ' | ' }); add-on folder $(Test-Path "$env:APPDATA\Kodi\addons\inputstream.pushmpc")" | Tee-Object -Append $log
if ((Test-Path "$env:ProgramFiles\Kodi\kodi.exe") -and -not (Test-Path $km)) { $bad += 'the Kodi add-on was not installed' }
$mpvb = Test-Path "$env:LOCALAPPDATA\PushMPC\mpv-native\mpv.exe"; $mpvl = Test-Path "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\PushMPC\PushMPC mpv.lnk"
"PushMPC's mpv: mpv.exe $mpvb, Start menu entry $mpvl (zip $env:PUSHMPC_MPVBUILD_ZIP)" | Tee-Object -Append $log
if ($env:PUSHMPC_MPVBUILD_ZIP -and -not ($mpvb -and $mpvl)) { $bad += "PushMPC's mpv was not installed" }
if (Test-Path "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\PushMPC\PushMPC Capture (fallback).lnk") { $bad += 'the old capture shortcut name is still there' }
if ($bad) { foreach ($b in $bad) { Write-Host "::error::$b" }; exit 1 }
exit 0
