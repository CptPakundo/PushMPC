# the pinned glslang (gpu-pins.json) for the Vulkan engine's two shaders
$pins = Get-Content engines/gpu/gpu-pins.json -Raw | ConvertFrom-Json
$zip = Join-Path $env:RUNNER_TEMP 'glslang.zip'
Invoke-WebRequest -Uri $pins.glslang.windows.url -OutFile $zip
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $pins.glslang.windows.sha256.ToUpperInvariant()) { throw 'glslang SHA-256 mismatch' }
Expand-Archive $zip "deps/glslang-$($pins.glslang.version)" -Force
# the ml engine (ml_pme_backend, as arm64) and ContentDetect's image model: pmml with the pinned ONNX Runtime C API
# headers (ONNX Runtime itself loads at run time)
python -I pmml/scripts/fetch_runtime.py --pin scripts/ml-runtime-pin.json --platform win-x64 --out "$env:RUNNER_TEMP\cd-ort" --cache "$env:RUNNER_TEMP\cd-ort-dl" --flavors core --headers | Out-Null
$env:PUSHMPC_PMML_ORT_INCLUDE = "$env:RUNNER_TEMP\cd-ort\ort\core\include"; $env:PUSHMPC_BUILD_DIR = "$PWD\build-engine"
cmd /c "scripts\build-pushmpc.cmd mpvengine"   # the same build as a developer's, stamped
if ($LASTEXITCODE) { throw 'build' }
python -I -B scripts/run-tests.py --in build-engine/out engine_test content_gpu_test   # the second: ContentDetect's D3D11 GPU tap = the CPU reference (WARP)
if ($LASTEXITCODE) { throw 'tests' }
# the libmpv forwarder for players with their own libmpv (scripts/pushmpc-libmpv.ps1)
cmake -S routes/mpv/libmpv-swap -B build-fwd -A x64
cmake --build build-fwd --config Release
if ($LASTEXITCODE) { throw 'libmpv forwarder build' }
