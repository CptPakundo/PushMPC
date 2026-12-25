# mpv's own unknown-length source (134217727 frames, EOF past the last one) on the nvidia backend: with the end
# guard the last source frame's K - 1 slots repeat it, so every frame mpv shows is counted (vo=image, untimed:
# nothing dropped) and must be exactly K x the count of the same clip through mpv alone
$t = Join-Path $env:RUNNER_TEMP 'mpvend'; New-Item -ItemType Directory $t -Force | Out-Null
Copy-Item routes\vapoursynth\scripts\pushmpc.vpy, routes\vapoursynth\bin\pushmpc_vs.dll $t
vspipe -c y4m -e 47 routes/vapoursynth/tests/ci/source_clip.vpy "$t\clip.y4m"; if ($LASTEXITCODE) { throw 'test clip' }
$env:PUSHMPC_VS_LOG_DIR = "$env:RUNNER_TEMP\logs-mpvend"
$stub = "$PWD\routes\vapoursynth\bin\stub".Replace('\', '/')
$vpy = "$t\pushmpc.vpy".Replace('\', '/')
$vf = "--vf=vapoursynth=file=[$vpy]:buffered-frames=8:concurrent-frames=2:user-data=[adapter=warp,core_dir=$stub,smoother=$env:K,sharper=off,chroma=420]"
function Count-Shown($dir, $extra) {
  New-Item -ItemType Directory $dir -Force | Out-Null
  & "$env:MPVDIR\mpv.com" --no-config --vo=image --vo-image-format=png "--vo-image-outdir=$dir" --untimed --framedrop=no --ao=null --hwdec=no `
    --hr-seek-framedrop=no --interpolation=no @extra --msg-level=all=v "$t\clip.y4m" 2>&1 | Out-File "$dir.log"
  @(Get-ChildItem $dir -Filter *.png).Count
}
$ctl = Count-Shown "$t\ctl" @()
$out = Count-Shown "$t\out" @($vf)
$log = (Get-Content "$env:RUNNER_TEMP\logs-mpvend\vsplugin-*.log" -Raw) -join "`n"
Get-Content "$t\out.log" | Select-String 'vapoursynth|Exiting' | Select-Object -Last 6 | ForEach-Object { Write-Host $_.Line }
($log -split "`n") | Select-String 'backend: |the stream ends after|end of the stream|instance closed' | Select-Object -First 6 | ForEach-Object { Write-Host $_.Line }
Write-Host "mpv alone: $ctl frames shown; through the nvidia path x$($env:K): $out (want $([int]$env:K * $ctl))"
if ($ctl -ne 48) { throw "mpv alone showed $ctl of the clip's 48 frames" }
if ($log -notmatch 'the stream ends after source frame 47') { throw 'the nvidia path did not find the stream''s end (eof_guard.h)' }
if ($out -ne [int]$env:K * $ctl) { throw "the nvidia path gave $out frames, want $([int]$env:K * $ctl)" }
