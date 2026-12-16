$ErrorActionPreference = 'Stop'
$la = Join-Path $env:RUNNER_TEMP 'recheck-la'; $base = Join-Path $la 'PushMPC'
foreach ($d in 'filter', 'libmpv-swap', 'plex', 'plexnative') { New-Item -ItemType Directory -Force (Join-Path $base $d) | Out-Null }
'{}' | Set-Content (Join-Path $base 'libmpv-swap\libmpv.json')
'{}' | Set-Content (Join-Path $base 'plex\plex.json')
'# marker' | Set-Content (Join-Path $base 'plexnative\pushmpc-plex-native.ps1')
$sentinel = Join-Path $env:RUNNER_TEMP 'recheck-sentinel.txt'; Remove-Item $sentinel -ErrorAction SilentlyContinue
$stub = @'
param([Parameter(Position = 0)][string]$Mode, [string]$InstallDir)
Set-Content -LiteralPath $env:PUSHMPC_CI_SENTINEL -Value "$Mode|$InstallDir"
'@
$stub | Set-Content (Join-Path $base 'filter\pushmpc-install.ps1')
$mpv = Join-Path $env:RUNNER_TEMP 'PushMPC-mpv-windows'
$clip = Join-Path $env:RUNNER_TEMP 'recheck.mkv'
& (Join-Path $mpv 'ffmpeg.exe') -v error -y -f lavfi -i 'testsrc2=size=320x180:rate=24:duration=2' -pix_fmt yuv420p -c:v ffv1 $clip
$env:LOCALAPPDATA = $la; $env:PUSHMPC_CI_SENTINEL = $sentinel
$log = & (Join-Path $mpv 'mpv.com') --no-config --vo=null --ao=null --msg-level=all=v "--script=$((Resolve-Path integrations/mpv/pushmpc.lua).Path)" $clip 2>&1 | Out-String
$log -split "`n" | Select-String 're-check|pushmpc' | Select-Object -First 10 | Write-Host
if ($log -notmatch 'route re-check started \(pushmpc-install\.ps1 recheck\)') { throw 'pushmpc.lua did not start the re-check (no "route re-check started" line)' }
for ($i = 0; $i -lt 40 -and -not (Test-Path $sentinel); $i++) { Start-Sleep -Milliseconds 500 }
if (-not (Test-Path $sentinel)) { throw 'the re-check script never ran (no sentinel after 20 s)' }
$got = (Get-Content $sentinel -Raw).Trim(); Write-Host "sentinel: $got"
if ($got -ne "recheck|$base") { throw "the re-check ran with unexpected arguments: $got" }
