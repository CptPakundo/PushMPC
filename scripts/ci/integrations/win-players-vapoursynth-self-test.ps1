. ./integrations/mpv/mpv-integration.ps1
$E = Get-PmEnv ''
$mpv = "$env:LOCALAPPDATA\Programs\mpv\mpv.exe"
$bad = Test-PmVapourSynth $E $mpv ''
$script:PmVsTests.Clear()
$good = Test-PmVapourSynth $E $mpv $env:VSSCRIPT_DIR
"without the runtime: $($bad.Result) ($($bad.Message)); with it: $($good.Result) ($($good.Message))" | Tee-Object -Append "$env:RUNNER_TEMP\players.txt"
Write-Host "::notice title=Windows VapourSynth self-test::without the runtime $($bad.Result) ($($bad.Message)); with it $($good.Result)"
if ($good.Result -ne 0 -or $bad.Result -ne 1) { Write-Host '::error::self-test: expected 1 without the runtime and 0 with it'; exit 1 }
