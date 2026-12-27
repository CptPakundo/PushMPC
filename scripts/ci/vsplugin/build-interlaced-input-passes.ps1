# interlace_clip.vpy: a panning texture woven from two moments per frame (_FieldBased TFF, or progressive), and
# the same pan as whole frames with _FieldBased TFF; the y4m files mpv plays say progressive for all. The field
# combing decides (vs_interlace.h), never the flag.
$env:PUSHMPC_VS_PLUGIN = "$PWD\routes\vapoursynth\bin\pushmpc_vs.dll"
$env:PUSHMPC_STUB_DIR = "$PWD\routes\vapoursynth\bin\stub"
$env:PUSHMPC_VS_LOG_DIR = "$env:RUNNER_TEMP\logs-il"
$env:PUSHMPC_TEST_K = $env:K
$k = [int]$env:K; $n = 120; $rc = 0
# vspipe: a clip of known length is probed at create; interlaced, the output is the clip itself (N of N). Telecine
# (24p film by 2:3 pulldown, flagged TFF): the combing and the cadence together (InterlaceMeter), the clip passes
# through as well (no field matcher in VapourSynth's core); the film itself (24p, 4/5 of N): frame generation
$nf = [int][math]::Floor(4 * $n / 5)
foreach ($c in @(@('woven', $n, '30000/1001'), @('woven-unflagged', $n, '30000/1001'), @('progressive', ($k * $n), "$(30000 * $k)/1001"),
                 @('telecine', $n, '30000/1001'), @('film', ($k * $nf), "$(24000 * $k)/1001"))) {
  $env:PUSHMPC_IL_KIND = $c[0]
  $info = vspipe --info routes/vapoursynth/tests/ci/interlace_clip.vpy 2>&1 | Out-String
  $got = if ($info -match 'Frames:\s+(\d+)') { [int]$Matches[1] } else { -1 }
  $fps = if ($info -match 'FPS:\s+(\d+/\d+)') { $Matches[1] } else { '?' }
  $what = if ($c[0] -in 'progressive', 'film') { "frame generation x$k" } else { 'pass-through' }
  Write-Host "interlaced check (vspipe, $($c[0])): $what, $got of $($c[1]) frames (want $($c[1])) at $fps (want $($c[2]))"
  if ($got -ne $c[1] -or $fps -ne $c[2]) { Write-Host "::error::vspipe $($c[0]): $got frames at $fps, want $($c[1]) at $($c[2])"; $rc = 1 }
  vspipe routes/vapoursynth/tests/ci/interlace_clip.vpy -- ; if ($LASTEXITCODE) { Write-Host "::error::vspipe $($c[0]) failed to render"; $rc = 1 }
}
# mpv: its source has no length while the script loads, so the first instance measures as it plays (and asks
# pushmpc.lua for a re-add); the same stream played again in the process starts from that verdict: exactly
# K x N frames shown for the first play, N for the second (vo=image, untimed: nothing dropped)
$t = Join-Path $env:RUNNER_TEMP 'mpvil'; New-Item -ItemType Directory $t -Force | Out-Null
Copy-Item routes\vapoursynth\scripts\pushmpc.vpy, routes\vapoursynth\bin\pushmpc_vs.dll $t
$env:PUSHMPC_IL_MODE = 'clip'
foreach ($c in 'woven', 'progressive') { $env:PUSHMPC_IL_KIND = $c; vspipe -c y4m routes/vapoursynth/tests/ci/interlace_clip.vpy "$t\$c.y4m"; if ($LASTEXITCODE) { throw "clip $c" } }
Remove-Item Env:PUSHMPC_IL_MODE
$env:PUSHMPC_VS_LOG_DIR = "$env:RUNNER_TEMP\logs-mpvil"
$stub = "$PWD\routes\vapoursynth\bin\stub".Replace('\', '/')
$vpy = "$t\pushmpc.vpy".Replace('\', '/')
$vf = "--vf=vapoursynth=file=[$vpy]:buffered-frames=8:concurrent-frames=2:user-data=[adapter=warp,core_dir=$stub,smoother=$env:K,sharper=off,chroma=420,backend=nvidia]"
function Count-Shown($dir, $files) {
  New-Item -ItemType Directory $dir -Force | Out-Null
  & "$env:MPVDIR\mpv.com" --no-config --vo=image --vo-image-format=png "--vo-image-outdir=$dir" --untimed --framedrop=no --ao=null --hwdec=no `
    --hr-seek-framedrop=no --interpolation=no $vf --msg-level=all=v @files 2>&1 | Out-File "$dir.log"
  @(Get-ChildItem $dir -Filter *.png).Count
}
$two = Count-Shown "$t\woven2" @("$t\woven.y4m", "$t\woven.y4m")
$second = $two - $k * $n
Write-Host "interlaced check (mpv, first play measured while playing): frame generation x$k until the re-add, $($k * $n) shown (want $($k * $n)); second play: pass-through, $second of $n source frames (want $n)"
if ($second -ne $n) { Write-Host "::error::mpv woven twice: $two frames, want $($k * $n + $n)"; $rc = 1 }
$prog = Count-Shown "$t\prog" @("$t\progressive.y4m")
Write-Host "interlaced check (mpv, progressive, y4m flagged progressive): frame generation x$k, $prog of $($k * $n) frames (want $($k * $n))"
if ($prog -ne $k * $n) { Write-Host "::error::mpv progressive: $prog frames, want $($k * $n)"; $rc = 1 }
# a backend's own pass-through behind the measuring guard (Enable = 0; the portable backend at x1) must still end
# where mpv's source ends: N frames, then the file closes (the guard hands on a flagged end frame only to a
# backend that takes it)
foreach ($c in @(@('enable=0', "adapter=warp,core_dir=$stub,enable=0,backend=nvidia"), @('portable x1', 'backend=portable,smoother=1'))) {
  $vf = "--vf=vapoursynth=file=[$vpy]:buffered-frames=8:concurrent-frames=2:user-data=[$($c[1])]"
  $got = Count-Shown "$t\pass-$($c[0] -replace '\W', '')" @("$t\progressive.y4m")   # a hang ends at the step's timeout
  Write-Host "interlaced check (mpv, $($c[0]) behind the guard): $got of $n frames, then the end (want $n)"
  if ("$got" -ne "$n") { Write-Host "::error::mpv $($c[0]): $got frames, want $n and an exit"; $rc = 1 }
}
$log = (Get-Content "$env:RUNNER_TEMP\logs-il\vsplugin-*.log", "$env:RUNNER_TEMP\logs-mpvil\vsplugin-*.log" -Raw) -join "`n"
($log -split "`n") | Select-String 'interlaced: |telecine: |progressive \(measured\)' | Select-Object -First 14 | ForEach-Object { Write-Host $_.Line }
if ($log -notmatch 'on this stream before: the clip passes through') { Write-Host '::error::the second mpv play did not start from the measured verdict'; $rc = 1 }
$tc = ($log -split "`n") | Select-String 'telecine: 2:3 pulldown measured \(.*\): the clip passes through unchanged' | Select-Object -First 1
Write-Host "telecine check (vspipe): $(if ($tc) { 'measured as 2:3 pulldown, passed through' } else { 'no telecine verdict' })"
if (-not $tc) { Write-Host '::error::vspipe telecine: the probe did not measure the 2:3 pulldown'; $rc = 1 }
exit $rc
