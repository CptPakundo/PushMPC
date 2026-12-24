$t = Join-Path $env:RUNNER_TEMP 'mpvtest'; New-Item -ItemType Directory $t -Force | Out-Null
Copy-Item routes\vapoursynth\scripts\pushmpc.vpy, routes\vapoursynth\bin\pushmpc_vs.dll $t
vspipe -c y4m routes/vapoursynth/tests/ci/source_clip.vpy "$t\clip.y4m"; if ($LASTEXITCODE) { throw 'test clip' }
$env:PUSHMPC_VS_LOG_DIR = "$env:RUNNER_TEMP\logs-mpv"
$stub = "$PWD\routes\vapoursynth\bin\stub".Replace('\', '/')
$vpy = "$t\pushmpc.vpy".Replace('\', '/')
& "$env:MPVDIR\mpv.com" --no-config --vo=null --ao=null --hwdec=no --hr-seek-framedrop=no --interpolation=no `
  "--vf=vapoursynth=file=[$vpy]:buffered-frames=8:concurrent-frames=2:user-data=[adapter=warp,core_dir=$stub,smoother=$env:K,sharper=off]" `
  "--script=$PWD\routes\vapoursynth\tests\ci\seek.lua" --msg-level=all=v "$t\clip.y4m" 2>&1 | Tee-Object "$t\mpv.log" | Select-String 'vapoursynth|pushmpc-ci|Error' | Select-Object -Last 40
$mlog = Get-Content "$t\mpv.log" -Raw
if ($mlog -notmatch 'pushmpc-ci: estimated-vf-fps=([\d.]+)') { throw 'mpv did not report the filter rate' }
$fps = [double]$Matches[1]; Write-Host "estimated-vf-fps $fps"
if ($fps -lt 0.8 * 23.976 * [int]$env:K) { throw "output rate $fps, expected about $(23.976 * [int]$env:K)" }
$log = (Get-Content "$env:RUNNER_TEMP\logs-mpv\vsplugin-*.log" -Raw) -join "`n"
$reuse = ([regex]::Matches($log, 'flush \(warm core reused\)')).Count
if ($reuse -lt 1) { throw 'the seek reloads did not reuse the warm core' }
Write-Host "warm core reused on $reuse reloads"
