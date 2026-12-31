$p = "$env:RUNNER_TEMP\plexlibs"
Copy-Item routes/mpv/install/test-plex-conf.ps1 $p
$dirs = @("$env:ProgramFiles\Plex\Plex HTPC", "$env:ProgramFiles\Plex\Plex") | Where-Object { Test-Path "$_\libmpv-2.dll" }
if (-not $dirs) { Write-Host '::error::no Plex app installed on the runner'; exit 1 }
$confs = "$env:LOCALAPPDATA\Plex HTPC\mpv.conf", "$env:LOCALAPPDATA\Plex\mpv.conf"
# a user's own mpv.conf for HTPC (UTF-8 with BOM, LF line ends); none for the desktop app
New-Item -ItemType Directory -Force (Split-Path $confs[0]) | Out-Null
[IO.File]::WriteAllBytes($confs[0], [byte[]](0xEF, 0xBB, 0xBF) + [Text.Encoding]::UTF8.GetBytes("hwdec=auto`nvolume=70`n"))
Remove-Item $confs[1] -ErrorAction SilentlyContinue
function Snap { foreach ($d in $dirs) { Get-ChildItem $d -Recurse -File | Sort-Object FullName | ForEach-Object { "$((Get-FileHash $_.FullName).Hash) $($_.FullName)" } }; foreach ($c in $confs) { "$c $(if (Test-Path $c) { (Get-FileHash $c).Hash } else { 'absent' })" } }
$fails = 0
$env:PUSHMPC_PROXY_LOG = "$env:RUNNER_TEMP\proxy.log"
foreach ($hostExe in 'powershell.exe', 'pwsh.exe') {
  Write-Host "===== $hostExe"
  & $hostExe -NoProfile -ExecutionPolicy Bypass -File "$p\test-plex-conf.ps1" | ForEach-Object { Write-Host "conf test: $_" }
  if ($LASTEXITCODE) { Write-Host "::error::$hostExe`: mpv.conf edit test failed"; $fails++ }
  $before = Snap
  # -NoConf first, then a plain install on the installed proxy: must still write the conf block (idempotent)
  $o1 = & $hostExe -NoProfile -ExecutionPolicy Bypass -File "$p\pushmpc-plex-native.ps1" install -From $p -NoConf -Json; $o1 | ForEach-Object { Write-Host "install -NoConf: $_" }
  $out = & $hostExe -NoProfile -ExecutionPolicy Bypass -File "$p\pushmpc-plex-native.ps1" install -From $p -Opts 'smoother=2' -Json; $rc = $LASTEXITCODE
  $out | ForEach-Object { Write-Host "install again: $_" }
  foreach ($c in $confs) {
    $n = if (Test-Path $c) { ([regex]::Matches([IO.File]::ReadAllText($c), 'PushMPC native \(Plex\): do not edit')).Count } else { 0 }
    if ($n -ne 1) { Write-Host "::error::$hostExe`: $c holds $n PushMPC blocks after the second install"; $fails++ }
  }
  $st = & $hostExe -NoProfile -ExecutionPolicy Bypass -File "$p\pushmpc-plex-native.ps1" status -From $p -Json; $st | ForEach-Object { Write-Host "status: $_" }
  $un = & $hostExe -NoProfile -ExecutionPolicy Bypass -File "$p\pushmpc-plex-native.ps1" uninstall -From $p -Json; $un | ForEach-Object { Write-Host "uninstall: $_" }
  $diff = Compare-Object $before (Snap)
  if ($diff) { $diff | Select-Object -First 20 | Out-String | Write-Host; Write-Host "::error::$hostExe`: uninstall did not restore the Plex folders and mpv.conf files bit for bit"; $fails++ }
  else { Write-Host "$hostExe`: Plex folders and mpv.conf files (one with a BOM, one absent) restored bit for bit" }
  $ok = @($out | ConvertFrom-Json | Where-Object { $_.state -eq 'installed' -and $_.detail -match ', x2' }).Count
  if ($rc -ne 0 -or $ok -ne @($dirs).Count) { Write-Host "::error::$hostExe`: install/self-test failed (exit $rc, $ok of $(@($dirs).Count) apps active)"; $fails++ }
}
# after a Plex update (Plex writes its own avfilter-8.dll again; our builds and engine stay in the folder) and
# after a PushMPC upgrade (an older proxy of ours in place): reapply / install, then uninstall must give the
# stock folder back bit for bit (powershell.exe 5.1, as Setup runs it)
foreach ($case in 'plex-update', 'pushmpc-upgrade') {
  Write-Host "===== $case"
  $before = Snap
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$p\pushmpc-plex-native.ps1" install -From $p -NoConf -Json | Out-Null
  foreach ($d in $dirs) {
    $key = if ($d -like '*HTPC') { 'htpc' } else { 'desktop' }
    if ($case -eq 'plex-update') { Copy-Item "$env:ProgramData\PushMPC\plex-native\$key\avfilter-8.dll" "$d\avfilter-8.dll" -Force }
    else { [IO.File]::AppendAllText("$d\avfilter-8.dll", 'older-proxy') }   # still our proxy, another version
  }
  $verb = if ($case -eq 'plex-update') { 'reapply' } else { 'install' }
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$p\pushmpc-plex-native.ps1" $verb -From $p -NoConf -Json | ForEach-Object { Write-Host "$verb`: $_" }
  foreach ($d in $dirs) {
    $key = if ($d -like '*HTPC') { 'htpc' } else { 'desktop' }
    $listed = @(Get-Content "$env:ProgramData\PushMPC\plex-native\$key\added.txt")
    foreach ($f in @(Get-ChildItem $p -Filter 'pushmpc-avfilter-8.*.dll').Name + 'pushmpc_engine.dll') {
      if ($listed -notcontains $f) { Write-Host "::error::$case`: $key added.txt lacks $f"; $fails++ }
    }
  }
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$p\pushmpc-plex-native.ps1" uninstall -From $p -Json | ForEach-Object { Write-Host "uninstall: $_" }
  $diff = Compare-Object $before (Snap)
  if ($diff) { $diff | Select-Object -First 20 | Out-String | Write-Host; Write-Host "::error::$case`: the Plex folders are not stock after uninstall"; $fails++ }
  else { Write-Host "$case`: Plex folders bit for bit stock after uninstall" }
}
if (Test-Path $env:PUSHMPC_PROXY_LOG) { Get-Content $env:PUSHMPC_PROXY_LOG | Select-Object -First 4 | ForEach-Object { Write-Host "proxy log: $_" } }
if ($fails) { exit 1 }
Write-Host 'plex: all checks passed under Windows PowerShell 5.1 and PowerShell 7'
