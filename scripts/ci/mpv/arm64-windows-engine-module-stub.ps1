$pins = Get-Content engines/gpu/gpu-pins.json -Raw | ConvertFrom-Json
$zip = Join-Path $env:RUNNER_TEMP 'glslang.zip'
Invoke-WebRequest -Uri $pins.glslang.windows.url -OutFile $zip
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $pins.glslang.windows.sha256.ToUpperInvariant()) { throw 'glslang SHA-256 mismatch' }
Expand-Archive $zip (Join-Path $env:RUNNER_TEMP 'glslang') -Force
$g = (Get-ChildItem (Join-Path $env:RUNNER_TEMP 'glslang') -Recurse -Filter glslang*.exe | Where-Object { $_.Name -match '^glslang(Validator)?\.exe$' } | Select-Object -First 1).FullName
$fb = "$env:RUNNER_TEMP\fatbin"
cmake -S routes/mpv/engine -B build-engine -A ARM64 -DPME_FETCH_GPU_DEPS=ON "-DPME_GLSLANG=$g" "-DPME_NVL_FATBIN=$fb\nvl_kernels.fatbin" "-DPME_NVL_GUARD_DIR=$fb" 2>&1 | Tee-Object -Variable cfg | Out-Host
if ($LASTEXITCODE) { throw 'configure' }
if (-not ($cfg -match 'the NVIDIA engine \(Windows on Arm\), GPU cut guard ON')) { throw 'the NVIDIA engine (with the GPU cut guard) is not in the build' }
if (-not ($cfg -match 'HUD Lock exact kernels ON')) { throw 'the exact HUD Lock kernels (nvl_hudlock.fatbin) are not in the build' }
if ($cfg -match 'no Vulkan engine') { throw 'the portable GPU engine is not in the build' }
if (-not ($cfg -match 'the ml engine \(PushFlow through pmml\)')) { throw 'the ml engine (PushFlow through pmml, QNN) is not in the build' }
cmake --build build-engine --config Release --parallel
if ($LASTEXITCODE) { throw 'build' }
node schema/parts.js check mpv-engine=build-engine   # the parts' maps name every file this build read
if ($LASTEXITCODE) { throw 'a part''s map' }
python -I -B scripts/run-tests.py --in build-engine/out engine_test
