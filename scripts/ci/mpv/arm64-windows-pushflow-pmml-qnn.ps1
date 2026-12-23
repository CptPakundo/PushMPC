$B = "$env:RUNNER_TEMP\PushMPC-mpv-windows-arm64"; $rt = "$env:RUNNER_TEMP\pmml-rt"; $t = "$env:RUNNER_TEMP\t"; $fails = 0
& python -I pmml/scripts/fetch_runtime.py --pin scripts/ml-runtime-pin.json --platform win-arm64 --out $rt --flavors core --eps qnn --cache "$env:RUNNER_TEMP\pmml-dl"
if ($LASTEXITCODE) { throw "fetch_runtime.py (win-arm64, qnn) failed: $LASTEXITCODE" }
New-Item -ItemType Directory -Force "$rt\graphs" | Out-Null; Copy-Item "$B\pmml-graphs\*.onnx" "$rt\graphs"
Get-Content "$rt\eps\qnn\ep.json" | Write-Host
$list = & "$B\pmml_cli.exe" list --runtime $rt 2>&1 | Out-String
Write-Host $list
if ($list -match 'plugin EP qnn registered') { Write-Host 'check qnn-registers: PASS' } else { Write-Host 'check qnn-registers: FAIL'; $fails++ }
$env:PUSHMPC_ENGINE = "$PWD\build-engine\out\pushmpc_engine.dll"; $env:PMML_RUNTIME = $rt
$env:PUSHMPC_ENGINE_LOG = "$t\engine-ml-auto.log"
& "$B\ffmpeg.exe" -v info -y -i "$t\clip.mkv" -frames:v 24 -vf "pushmpc=smoother=2" -f null - *> "$t\ml-auto.log"
# a count the user set (smoother=2) starts the engine without a measurement (what Auto does without one: logic_test's ml_choice); this PC has no model: the engine says so, the next one plays
$log = Get-Content "$t\engine-ml-auto.log" -Raw
if ($log -match 'ml not used: no PushFlow model' -and $log -match '(?m)^open: portable-') { Write-Host 'check ml-without-models-next-engine: PASS' } else { Write-Host $log; Write-Host 'check ml-without-models-next-engine: FAIL'; $fails++ }
$env:PUSHMPC_ENGINE_LOG = "$t\engine-ml.log"
& "$B\ffmpeg.exe" -v info -y -i "$t\clip.mkv" -frames:v 24 -vf "pushmpc=backend=ml" -f null - *> "$t\ml.log"
if ((Get-Content "$t\ml.log" -Raw) -match 'backend=ml') { Write-Host 'check ml-explicit-refuses-without-models: PASS' } else { Get-Content "$t\ml.log" -Tail 8 | Write-Host; Write-Host 'check ml-explicit-refuses-without-models: FAIL'; $fails++ }
if ($fails) { exit 1 }
