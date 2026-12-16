$from = Join-Path $env:RUNNER_TEMP 'PushMPC-mpv-windows'; $dest = Join-Path $env:RUNNER_TEMP 'native-install'
Copy-Item routes/mpv/install/pushmpc-native.ps1 $from
$env:PUSHMPC_ENGINE = ''
$r = & pwsh -File (Join-Path $from 'pushmpc-native.ps1') install -From $from -Dest $dest -Opts 'smoother=2' -Hwdec no -Json | ConvertFrom-Json
Write-Host "install: $($r | ConvertTo-Json -Compress)"
if ($r.state -ne 'installed') { throw 'install failed' }
# playback through the installed config (encode mode ignores it): mpv must see the x2 rate
New-Item -ItemType Directory -Force (Join-Path $env:RUNNER_TEMP 't') | Out-Null
$clip = Join-Path $env:RUNNER_TEMP 't\clip12.mkv'
& (Join-Path $from 'ffmpeg.exe') -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=12" -pix_fmt yuv420p -c:v ffv1 $clip
Get-Content (Join-Path $dest 'portable_config/mpv.conf') | Write-Host
$log = & (Join-Path $dest 'mpv.com') --vo=null --ao=null --vo-null-fps=47.952 "--script=$((Resolve-Path routes/mpv/tests/sync.lua).Path)" $clip 2>&1 | Out-String
$log -split "`n" | Select-String 'pushmpc' | Select-Object -First 4 | Write-Host
if ($log -notmatch 'after-seek: estimated-vf-fps=4[78]\.') { throw 'the installed config did not double the frame rate' }
# interlaced and telecined input through the installed config (pushmpc-native.lua from mpv.conf), judged as
# integrations.yml judges pushmpc.lua: the filter measures the picture, the script fixes the stream in front of
# it and adds the filter again, the next instance measures progressive; after sync.lua's seek mpv sees that
# instance's output rate (Smoother 2)
#   woven        60i video (30000/1001): mpv's double-rate deinterlacer, then x2 of the 59.94 fields
#   telecine     24p film by 2:3 pulldown: field matching and decimation, then x2 of 23.976
#   progressive  the same pan as whole frames, flagged TFF (the flag is only a prior): nothing in front, x2 of 29.97
$ff = Join-Path $from 'ffmpeg.exe'; $t = Join-Path $env:RUNNER_TEMP 't'
$il = "nullsrc=s=320x240:r=60000/1001:d=10,format=gray,geq=lum='128+90*sin(2*PI*(X+0.5*Y-2*N)/24)',format=yuv420p"
$film = "nullsrc=s=320x240:r=24000/1001:d=10,format=gray,geq=lum='128+90*sin(2*PI*(X+0.5*Y-5*N)/24)',format=yuv420p"
& $ff -v error -y -f lavfi -i "$il,tinterlace=mode=interleave_top,setfield=tff" -c:v ffv1 "$t\il-woven.mkv"
& $ff -v error -y -f lavfi -i "$film,telecine=first_field=t:pattern=23,setfield=tff" -c:v ffv1 "$t\il-telecine.mkv"
& $ff -v error -y -f lavfi -i "$il,fps=30000/1001,setfield=tff" -c:v ffv1 "$t\il-progressive.mkv"
$bad = 0
foreach ($c in @(@('woven', "mpv's double-rate deinterlacer on for this file", '^(11[89]|120)\.'),
                 @('telecine', 'field matching and decimation in front of the filter', '^4[78]\.'),
                 @('progressive', '', '^(59|60)\.'))) {
  $m = & (Join-Path $dest 'mpv.com') --vo=null --ao=null --vo-null-fps=120 --msg-level=all=v "--script=$((Resolve-Path routes/mpv/tests/sync.lua).Path)" "$t\il-$($c[0]).mkv" 2>&1 | Out-String
  Set-Content "$t\installed-il-$($c[0]).log" $m
  ($m -split "`n") | Select-String 'interlaced: |telecine: |progressive \(measured\)|pushmpc_native|after-seek' | Select-Object -First 10 | ForEach-Object { Write-Host "  $($_.Line.Trim())" }
  $fixed = if ($c[1]) { $m.Contains($c[1]) } else { -not ($m -match "double-rate deinterlacer on|field matching and decimation in front") }
  $adds = [regex]::Matches($m, 'set @pushmpc:pushmpc').Count
  $lastVerdict = ([regex]::Matches($m, 'interlaced: interlaced input|telecine: 2:3 pulldown measured|progressive \(measured\)') | Select-Object -Last 1).Value
  $rate = [regex]::Match($m, 'after-seek: estimated-vf-fps=(\S+)').Groups[1].Value
  Write-Host "interlaced check (PushMPC's mpv as installed, $($c[0])): fix $(if ($c[1]) { "'$($c[1])'" } else { 'none wanted' }) $fixed; filter set $adds times (want $(if ($c[1]) { '2 or more' } else { '1 or more' })); last verdict: $lastVerdict; after the seek mpv sees $rate fps (want $($c[2]))"
  if (-not $fixed -or $adds -lt $(if ($c[1]) { 2 } else { 1 }) -or $lastVerdict -ne 'progressive (measured)' -or $rate -notmatch $c[2]) { Write-Host "::error::PushMPC's mpv, $($c[0]): the installed config did not give the filter whole frames"; $bad++ }
}
if ($bad) { throw "$bad interlace case(s) failed through the installed config" }
$s = & pwsh -File (Join-Path $from 'pushmpc-native.ps1') status -Dest $dest -Json | ConvertFrom-Json
Write-Host "status: $($s | ConvertTo-Json -Compress)"
& pwsh -File (Join-Path $from 'pushmpc-native.ps1') uninstall -Dest $dest -Json
if (Test-Path $dest) { Get-ChildItem $dest -Recurse | Select-Object -First 10 | Out-String | Write-Host; throw 'uninstall left files behind' }
