$from = Join-Path $env:RUNNER_TEMP 'PushMPC-mpv-windows-arm64'; $dest = Join-Path $env:RUNNER_TEMP 'native-install'
$work = Join-Path $env:RUNNER_TEMP 'native-src'; Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
Copy-Item $from $work -Recurse; Copy-Item routes/mpv/install/pushmpc-native.ps1 $work
$env:PUSHMPC_ENGINE = ''
# Setup runs it with Windows PowerShell 5.1 (native ARM64 on Windows on Arm)
$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$r = & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $work 'pushmpc-native.ps1') install -From $work -Dest $dest -Opts 'smoother=2' -Hwdec no -Json | ConvertFrom-Json
Write-Host "install: $($r | ConvertTo-Json -Compress)"
if ($r.state -ne 'installed') { throw 'install failed' }
$clip = Join-Path $env:RUNNER_TEMP 't\clip12.mkv'
Get-Content (Join-Path $dest 'portable_config/mpv.conf') | Write-Host
$log = & (Join-Path $dest 'mpv.com') --vo=null --ao=null --vo-null-fps=47.952 "--script=$((Resolve-Path routes/mpv/tests/sync.lua).Path)" $clip 2>&1 | Out-String
$log -split "`n" | Select-String 'pushmpc' | Select-Object -First 4 | Write-Host
if ($log -notmatch 'after-seek: estimated-vf-fps=4[78]\.') { throw 'the installed config did not double the frame rate' }
# interlaced and telecined input through the installed config, judged as mpv-native.yml's Windows x64 step:
#   woven 60i: mpv's double-rate deinterlacer, x2 of the 59.94 fields; telecine: field matching and decimation,
#   x2 of 23.976; progressive (flagged TFF): nothing in front, x2 of 29.97
$ff = Join-Path $work 'ffmpeg.exe'; $t = Join-Path $env:RUNNER_TEMP 't'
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
  Write-Host "interlaced check (PushMPC's mpv for ARM64 as installed, $($c[0])): fix $(if ($c[1]) { "'$($c[1])'" } else { 'none wanted' }) $fixed; filter set $adds times (want $(if ($c[1]) { '2 or more' } else { '1 or more' })); last verdict: $lastVerdict; after the seek mpv sees $rate fps (want $($c[2]))"
  if (-not $fixed -or $adds -lt $(if ($c[1]) { 2 } else { 1 }) -or $lastVerdict -ne 'progressive (measured)' -or $rate -notmatch $c[2]) { Write-Host "::error::PushMPC's mpv for ARM64, $($c[0]): the installed config did not give the filter whole frames"; $bad++ }
}
if ($bad) { throw "$bad interlace case(s) failed through the installed config" }
$s = & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $work 'pushmpc-native.ps1') status -Dest $dest -Json | ConvertFrom-Json
Write-Host "status: $($s | ConvertTo-Json -Compress)"
& $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $work 'pushmpc-native.ps1') uninstall -Dest $dest -Json
if (Test-Path $dest) { Get-ChildItem $dest -Recurse | Select-Object -First 10 | Out-String | Write-Host; throw 'uninstall left files behind' }
Write-Host 'install / playback / uninstall: OK, nothing left behind'
# Setup's OS check (Get-NativeArch, in whichever of the scripts Setup ships) from a native process and from an emulated x86 one
. ./scripts/pm_names.ps1
$fn = @(foreach ($f in $PmShip.app -like '*.ps1') {
  $ast = [System.Management.Automation.Language.Parser]::ParseFile((Resolve-Path (Join-Path scripts $f)).Path, [ref]$null, [ref]$null)
  $ast.Find({ param($a) $a -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $a.Name -eq 'Get-NativeArch' }, $true) } ) -ne $null
if ($fn.Count -ne 1) { throw "Setup's scripts define Get-NativeArch $($fn.Count) times" }
$fx = Join-Path $env:RUNNER_TEMP 'gna.ps1'; Set-Content $fx ($fn[0].Extent.Text + "`nGet-NativeArch")
$hosts = @{ 'pwsh (native)' = 'pwsh'; 'Windows PowerShell (native)' = $ps; 'Windows PowerShell x86 (emulated)' = (Join-Path $env:SystemRoot 'SysWOW64\WindowsPowerShell\v1.0\powershell.exe') }
$failed = 0
foreach ($k in $hosts.Keys) {
  if (-not (Get-Command $hosts[$k] -ErrorAction SilentlyContinue)) { Write-Host "$k`: not on this runner"; continue }
  $a = (& $hosts[$k] -NoProfile -ExecutionPolicy Bypass -File $fx | Select-Object -Last 1)
  $pa = (& $hosts[$k] -NoProfile -Command '$env:PROCESSOR_ARCHITECTURE')
  Write-Host "$k (PROCESSOR_ARCHITECTURE=$pa): Get-NativeArch = $a"
  if ($a -ne 'ARM64') { $failed++ }
}
if ($failed) { throw 'Get-NativeArch did not report ARM64 on Windows on Arm' }
