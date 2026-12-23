$pm = "$env:LOCALAPPDATA\PushMPC"; $fails = 0
$dirs = [ordered]@{ 'mpv.net' = "$env:LOCALAPPDATA\Programs\mpv.net"; 'MPC-QT' = "$env:LOCALAPPDATA\Programs\mpc-qt"
                    'Jellyfin Desktop' = "$env:LOCALAPPDATA\Programs\Jellyfin Desktop"; 'Stremio' = "$env:LOCALAPPDATA\Programs\Stremio" }
$have = [ordered]@{}
foreach ($k in $dirs.Keys) { $d = $dirs[$k]; $dll = @('libmpv-2.dll', 'mpv-2.dll') | Where-Object { Test-Path "$d\$_" } | Select-Object -First 1; if ($dll) { $have[$k] = "$d\$dll" } }
$have.GetEnumerator() | ForEach-Object { "$($_.Key): $($_.Value)" }
foreach ($need in 'mpv.net', 'MPC-QT') { if (-not $have[$need]) { Write-Host "::error::$need was not installed"; $fails++ } }
$snap = { foreach ($v in $have.Values) { Get-ChildItem (Split-Path $v) -File | Where-Object { $_.Name -match 'mpv|pushmpc' } | ForEach-Object { "$($_.FullName)=$((Get-FileHash $_.FullName).Hash)" } } }
$before = @(& $snap)
$clip = "$env:RUNNER_TEMP\clip.mkv"
& "$pm\mpv-native\ffmpeg.exe" -v error -y -f lavfi -i 'testsrc2=size=640x360:rate=24000/1001:duration=6' -pix_fmt yuv420p -c:v ffv1 $clip
foreach ($sh in 'powershell', 'pwsh') {
  Write-Host "== $sh"
  & $sh -NoProfile -ExecutionPolicy Bypass -File scripts/pushmpc-libmpv.ps1 apply -NoTask 2>&1 | ForEach-Object { "  $_" }
  & $sh -NoProfile -ExecutionPolicy Bypass -File scripts/pushmpc-libmpv.ps1 status 2>&1 | ForEach-Object { "  $_" }
  foreach ($k in $have.Keys) {
    $d = Split-Path $have[$k]
    if (-not (Test-Path "$d\pushmpc-libmpv.txt")) { Write-Host "::error::$k was not swapped"; $fails++; continue }
    # the player's own folder in a host, with the block the forwarder loads (pushmpc.lua: the native filter)
    $hl = "$env:RUNNER_TEMP\host-$($k -replace '\W', '')-$sh.log"
    $out = & pwsh -NoProfile -File integrations/mpv/tests/libmpv-host.ps1 -Dll $have[$k] -Seconds 3 -Log $hl 2>&1 | Out-String
    $t = Get-Content $hl -Raw -ErrorAction SilentlyContinue
    $okNative = $t -match "PushMPC's native filter added" -and $t -match 'filter: [^\r\n]*x\d'
    Write-Host "$k host: $(($out -split "`n")[0]); native filter $(if ($okNative) { 'ran' } else { 'NOT seen' })"
    if (-not $okNative) { ($t -split "`n" | Select-String 'pushmpc|filter:|\]\[e\]' | Select-Object -First 12) | ForEach-Object { "    $_" }; Write-Host "::error::$k : PushMPC's libmpv did not run the native filter"; $fails++ }
  }
  # mpv.net itself on WARP: its own window, PushMPC's libmpv behind its libmpv-2.dll
  $ml = "$env:RUNNER_TEMP\mpvnet-$sh.log"
  $p = Start-Process "$($dirs['mpv.net'])\mpvnet.exe" -ArgumentList '--ao=null', '--d3d11-warp=yes', "--log-file=$ml", '--end=4', '--keep-open=no', "`"$clip`"" -PassThru
  if (-not $p.WaitForExit(60000)) { $p | Stop-Process -Force }
  Get-Process mpvnet -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep 2
  $t = Get-Content $ml -Raw -ErrorAction SilentlyContinue
  $line = ($t -split "`n" | Where-Object { $_ -match "native filter added|filter: .*x\d|hwdec" } | Select-Object -First 4) -join ' | '
  Write-Host "::notice title=mpv.net with PushMPC's libmpv ($sh)::$line"
  if ($t -notmatch "PushMPC's native filter added") { Write-Host "::error::mpv.net did not run PushMPC's native filter"; $fails++ }
  & $sh -NoProfile -ExecutionPolicy Bypass -File scripts/pushmpc-libmpv.ps1 restore 2>&1 | ForEach-Object { "  $_" }
  $diff = Compare-Object $before @(& $snap)
  if ($diff) { $diff | Format-Table -AutoSize | Out-String -Width 300; Write-Host "::error::restore is not bit-exact ($sh)"; $fails++ }
  if (Test-Path "$pm\libmpv-swap") { Write-Host "::error::the state folder was left behind ($sh)"; $fails++ }
}
exit $fails
