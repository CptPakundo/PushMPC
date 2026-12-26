# mpv over a file that switches between 24 and 30 pictures a second, on the processor engine and on the nvidia path (stub core, WARP): one steady on-screen
# rate from the first picture on (24000/1001 x 5 = 30000/1001 x 4), each source picture at its own time, and the same after a seek (a new script) into
# either rate. Judged by the times of the pictures after the filter (showinfo), never by how fast they came: the engine's cost is a given one.
$t = Join-Path $env:RUNNER_TEMP 'mpv2430'; New-Item -ItemType Directory $t -Force | Out-Null
$bin = if ($env:PMVS_BIN) { $env:PMVS_BIN } else { "$PWD\routes\vapoursynth\bin" }
Copy-Item "$PWD\routes\vapoursynth\scripts\pushmpc.vpy", "$bin\pushmpc_vs.dll" $t
$env:PUSHMPC_VS_LOG_DIR = "$t\logs"
$vpy = "$t\pushmpc.vpy".Replace('\', '/'); $stub = "$bin\stub".Replace('\', '/')
@'
local step = 0
mp.observe_property("time-pos", "number", function(_, t)
    if not t then return end
    if step == 0 and t > 13 then step = 1; mp.commandv("seek", "2.0", "absolute+exact")
    elseif step == 1 and t > 4 and t < 6 then step = 2; mp.commandv("seek", "8.0", "absolute+exact") end
end)
'@ | Set-Content "$t\seek.lua" -Encoding ascii
# 144 pictures of 24, 180 of 30, 144 of 24, 120 of 30, in 1/120000 s; mpv writes the file itself
$made = "av://lavfi:testsrc2=s=320x180:r=24000/1001:d=40,settb=1/120000,setpts='if(lt(N,144),N*5005,if(lt(N,324),720720+(N-144)*4004,if(lt(N,468),1441440+(N-324)*5005,2162160+(N-468)*4004)))',trim=end_frame=588,format=yuv420p"
& "$env:MPVDIR\mpv.com" --no-config --hwdec=no --no-audio --ovc=ffv1 --of=nut --container-fps-override=23.976 "--o=$t\clip.nut" $made 2>&1 | Out-File "$t\make.log" -Encoding utf8
function Times($name, $more) {
  & "$env:MPVDIR\mpv.com" --no-config --vo=null --ao=null --hwdec=no --interpolation=no --container-fps-override=23.976 --msg-level=all=v --untimed --no-audio @more "$t\clip.nut" 2>&1 | Out-File "$t\$name.log" -Encoding utf8
  Select-String -Path "$t\$name.log" -Pattern ' n: *\d+ pts: *-?\d+ pts_time:([-\d.e+]+).*?checksum:([0-9A-F]+) ' | ForEach-Object { , @([double]$_.Matches[0].Groups[1].Value, $_.Matches[0].Groups[2].Value) }
}
$own = @{}; foreach ($p in Times 'alone' @('--vf=lavfi=[showinfo]')) { if (-not $own.ContainsKey($p[1])) { $own[$p[1]] = $p[0] }; $ownEnd = $p[0] }
if ($own.Count -ne 588) { throw "mpv alone showed $($own.Count) of the clip's 588 pictures" }
$step = 1001 / 120   # ms
foreach ($e in @('cpu', 'backend=portable,portable_device=cpu,test_pair_ms=1,test_picture_ms=1'), @('nvidia', "backend=nvidia,adapter=warp,core_dir=$stub")) {
  $got = @(Times $e[0] @("--script=$t\seek.lua", "--vf=vapoursynth=file=[$vpy]:buffered-frames=8:concurrent-frames=2:user-data=[$($e[1]),display_fps=120,file=1,sharper=off],lavfi=[showinfo]"))
  $bad = 0; $off = 0.0; $seeks = 0; $sources = 0; $last = ''
  for ($i = 0; $i -lt $got.Count; $i++) {
    $d = if ($i) { 1000 * ($got[$i][0] - $got[$i - 1][0]) } else { $step }
    if ($d -le 0 -or $d -gt 300) { $seeks++ } elseif ([math]::Abs($d - $step) -gt 0.2) { $bad++ }
    if ($own.ContainsKey($got[$i][1]) -and $got[$i][1] -ne $last) { $sources++; $off = [math]::Max($off, [math]::Abs(1000 * ($got[$i][0] - $own[$got[$i][1]]))) }
    $last = $got[$i][1]
  }
  $end = if ($got.Count) { 1000 * ($got[-1][0] - $ownEnd) } else { -1 }   # the stub core hands converted pictures out: known by their times alone
  Write-Host "$($e[0]): $($got.Count) pictures, $sources of them the file's own, farthest $([math]::Round($off, 3)) ms from their time; the last one $([math]::Round($end, 3)) ms after the file's last; $seeks seeks; $bad steps off $([math]::Round($step, 3)) ms"
  if ($got.Count -lt 2000 -or $seeks -ne 2 -or $bad -or $off -gt 1 -or $end -lt -1 -or $end -gt 5 * $step) { Get-Content "$t\logs\*.log" -ErrorAction SilentlyContinue | Select-Object -Last 20; throw "$($e[0]): the on-screen rate is not steady" }
}
