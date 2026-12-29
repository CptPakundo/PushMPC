$env:PUSHMPC_VS_PLUGIN = "$PWD\routes\vapoursynth\bin\pushmpc_vs.dll"
$env:PUSHMPC_STUB_DIR = "$PWD\routes\vapoursynth\bin\stub"
$env:PUSHMPC_VS_LOG_DIR = "$env:RUNNER_TEMP\logs-vspipe"
$env:PUSHMPC_TEST_K = $env:K
$info = vspipe --info routes/vapoursynth/tests/ci/stub_clip.vpy 2>&1 | Out-String
Write-Host $info
$frames = 48 * [int]$env:K
if ($info -notmatch "Frames:\s+$frames\b") { throw "expected $frames frames" }
if ($info -notmatch "FPS:\s+$(24000 * [int]$env:K)/1001") { throw "expected $(24000 * [int]$env:K)/1001 fps" }
vspipe routes/vapoursynth/tests/ci/stub_clip.vpy -- ; if ($LASTEXITCODE) { throw 'vspipe failed' }
foreach ($bits in 8, 10) {
  foreach ($chroma in 'auto', '420') {
    $env:PUSHMPC_TEST_BITS = "$bits"; $env:PUSHMPC_TEST_CHROMA = $chroma
    routes\vapoursynth\build\vs_harness.exe routes/vapoursynth/tests/ci/stub_clip.vpy $env:K 48 --seek 100 --reload 2
    if ($LASTEXITCODE) { throw "vs_harness failed ($bits-bit, chroma $chroma)" }
  }
}
$log = (Get-Content "$env:RUNNER_TEMP\logs-vspipe\vsplugin-*.log" -Raw) -join "`n"   # one log per process
if ($log -notmatch 'flush \(warm core reused\)') { throw 'the script reloads did not reuse the warm core' }
