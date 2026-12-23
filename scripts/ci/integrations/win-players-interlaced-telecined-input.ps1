# 20 s pans (routes/vapoursynth/tests/ci/interlace_clip.vpy; every y4m says progressive: the picture must decide):
#   woven      60i video: the first instance measures it (vs_interlace.h), pushmpc.lua turns mpv's double-rate
#              deinterlacer on and adds the filter again; the next instance gets 60000/1001 progressive frames
#   telecine   24p film by 2:3 pulldown: the cadence is measured (cadence_detect.h), pushmpc.lua puts field
#              matching and decimation in front; the next instance gets 24000/1001 progressive frames
#   progressive  the same pan as whole frames: nothing is changed
$env:PATH = "$env:VSSCRIPT_DIR;$env:PATH"
$vspipe = (Get-ChildItem "$env:LOCALAPPDATA\PushMPC\vapoursynth" -Recurse -Filter vspipe.exe | Select-Object -First 1).FullName
$env:PUSHMPC_IL_MODE = 'clip'; $env:PUSHMPC_IL_FRAMES = '600'; $rc = 0
$cases = @(
  @('woven', "mpv's double-rate deinterlacer on", '60000/1001'),
  @('telecine', 'field matching and decimation in front of the filter', '24000/1001'),
  @('progressive', '', '30000/1001'))
foreach ($c in $cases) {
  $env:PUSHMPC_IL_KIND = $c[0]
  $y4m = "$env:RUNNER_TEMP\$($c[0]).y4m"
  & $vspipe -c y4m routes/vapoursynth/tests/ci/interlace_clip.vpy $y4m; if ($LASTEXITCODE) { throw "$($c[0]) clip" }
  $logDir = "$env:RUNNER_TEMP\vslog-il-$($c[0])"; New-Item -ItemType Directory $logDir -Force | Out-Null
  $env:PUSHMPC_VS_LOG_DIR = $logDir
  $out = "$env:RUNNER_TEMP\mpv-il-$($c[0]).txt"
  $p = Start-Process "$env:LOCALAPPDATA\Programs\mpv\mpv.com" -ArgumentList '--vo=null', '--ao=null', '--length=16', "`"$y4m`"" -PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
  if (-not $p.WaitForExit(120000)) { $p | Stop-Process -Force }
  Get-Process mpv -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep 3
  $m = (Get-Content $out, "$out.err" -Raw -ErrorAction SilentlyContinue) -join "`n"
  $t = (Get-ChildItem $logDir -Filter *.log | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"
  ($m -split "`n") | Select-String 'PushMPC: (interlaced input|telecine|measured on the frames)' | Select-Object -First 4 | ForEach-Object { Write-Host "  $($_.Line)" }
  ($t -split "`n") | Select-String 'interlaced: |telecine: |progressive \(measured\)|portable: \d+x\d+' | Select-Object -First 8 | ForEach-Object { Write-Host "  $($_.Line)" }
  $rates = [regex]::Matches($t, 'portable: \d+x\d+ \d+-bit, ([\d/]+) fps') | ForEach-Object { $_.Groups[1].Value }
  $last = $rates | Select-Object -Last 1
  $fixed = if ($c[1]) { $m.Contains($c[1]) } else { -not ($m -match "double-rate deinterlacer on|field matching and decimation in front") }
  $lastVerdict = ([regex]::Matches($t, 'interlaced: interlaced input|telecine: 2:3 pulldown measured|progressive \(measured\)') | Select-Object -Last 1).Value
  Write-Host "interlaced check (mpv + pushmpc.lua, $($c[0])): fix $(if ($c[1]) { "'$($c[1])'" } else { 'none wanted' }) $fixed; the filter's instances saw $($rates -join ' then ') (want $($c[2]) last); last verdict: $lastVerdict"
  if (-not $fixed -or $last -ne $c[2] -or ($c[0] -ne 'progressive' -and $lastVerdict -ne 'progressive (measured)')) { Write-Host "::error::$($c[0]): pushmpc.lua did not give the filter whole frames at $($c[2])"; $rc = 1 }
}
# playlists: the second file (the progressive pan) gets its own measurement, with nothing left in front of the
# filter from the first (no field matching, mpv's deinterlace back to the user's setting)
$env:PUSHMPC_IL_KIND = 'progressive'
foreach ($first in 'telecine', 'woven') {
  $logDir = "$env:RUNNER_TEMP\vslog-pl-$first"; New-Item -ItemType Directory $logDir -Force | Out-Null
  $env:PUSHMPC_VS_LOG_DIR = $logDir
  $out = "$env:RUNNER_TEMP\mpv-pl-$first.txt"
  $p = Start-Process "$env:LOCALAPPDATA\Programs\mpv\mpv.com" -ArgumentList '--vo=null', '--ao=null', '--length=12', '--msg-level=all=info', "`"$env:RUNNER_TEMP\$first.y4m`"", "`"$env:RUNNER_TEMP\progressive.y4m`"" -PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
  if (-not $p.WaitForExit(150000)) { $p | Stop-Process -Force }
  Get-Process mpv -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep 3
  $m = (Get-Content $out, "$out.err" -Raw -ErrorAction SilentlyContinue) -join "`n"
  $t = (Get-ChildItem $logDir -Filter *.log | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"
  $second = $m.Substring([Math]::Max(0, $m.LastIndexOf('progressive.y4m')))
  $rates = [regex]::Matches($t, 'portable: \d+x\d+ \d+-bit, ([\d/]+) fps') | ForEach-Object { $_.Groups[1].Value }
  $leftover = $second -match 'double-rate deinterlacer on|field matching and decimation in front|pushmpc-ivtc'
  Write-Host "playlist check ($first, then progressive): the filter's instances saw $($rates -join ' then '); the second file fixed in front: $leftover (want False, last rate 30000/1001)"
  if ($leftover -or ($rates | Select-Object -Last 1) -ne '30000/1001') { Write-Host "::error::playlist $first then progressive: the second file did not start clean"; $rc = 1 }
}
# a fixed Smoother keeps its output rate once mpv deinterlaces: Smoother 4 on 30i = x2 of the 60p fields (120/s)
$env:PUSHMPC_IL_KIND = 'woven'
New-Item 'HKCU:\Software\PushMPC' -Force | Out-Null
$was = (Get-ItemProperty 'HKCU:\Software\PushMPC' -Name Smoother -ErrorAction SilentlyContinue).Smoother
Set-ItemProperty 'HKCU:\Software\PushMPC' -Name Smoother -Value 4 -Type DWord
$logDir = "$env:RUNNER_TEMP\vslog-smoother4"; New-Item -ItemType Directory $logDir -Force | Out-Null
$env:PUSHMPC_VS_LOG_DIR = $logDir
$p = Start-Process "$env:LOCALAPPDATA\Programs\mpv\mpv.com" -ArgumentList '--vo=null', '--ao=null', '--length=12', "`"$env:RUNNER_TEMP\woven.y4m`"" -PassThru -RedirectStandardOutput "$env:RUNNER_TEMP\mpv-s4.txt"
if (-not $p.WaitForExit(120000)) { $p | Stop-Process -Force }
Get-Process mpv -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep 3
if ($null -eq $was) { Remove-ItemProperty 'HKCU:\Software\PushMPC' -Name Smoother -ErrorAction SilentlyContinue } else { Set-ItemProperty 'HKCU:\Software\PushMPC' -Name Smoother -Value $was -Type DWord }
$t = (Get-ChildItem $logDir -Filter *.log | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"
$half = [regex]::Match($t, 'deinterlaced input: frame generation x4 of the source = x2 of its fields').Success
$mult = [regex]::Matches($t, 'portable: [^;\r\n]*?(x\d+)[^\r\n]*') | ForEach-Object { $_.Groups[1].Value }
Write-Host "smoother parity check (Smoother 4, woven 30i): halved on the fields $half; the instances ran $($mult -join ' then ') (want x4 then x2: 120 frames/s either way)"
if (-not $half) { Write-Host '::error::Smoother 4 was not halved on the deinterlaced fields'; $rc = 1 }
exit $rc
