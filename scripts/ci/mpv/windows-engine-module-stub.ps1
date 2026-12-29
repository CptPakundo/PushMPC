# the pinned glslang (gpu-pins.json) for the Vulkan engine's two shaders
$pins = Get-Content engines/gpu/gpu-pins.json -Raw | ConvertFrom-Json
$zip = Join-Path $env:RUNNER_TEMP 'glslang.zip'
Invoke-WebRequest -Uri $pins.glslang.windows.url -OutFile $zip
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $pins.glslang.windows.sha256.ToUpperInvariant()) { throw 'glslang SHA-256 mismatch' }
Expand-Archive $zip "deps/glslang-$($pins.glslang.version)" -Force
$env:PUSHMPC_BUILD_DIR = "$PWD\build-engine"
cmd /c "scripts\build-pushmpc.cmd mpvengine"   # the same build as a developer's, stamped
if ($LASTEXITCODE) { throw 'build' }
python -I -B scripts/run-tests.py --in build-engine/out engine_test content_gpu_test   # the second: ContentDetect's D3D11 GPU tap = the CPU reference (WARP)
if ($LASTEXITCODE) { throw 'tests' }
# the libmpv forwarder for players with their own libmpv (scripts/pushmpc-libmpv.ps1)
cmake -S routes/mpv/libmpv-swap -B build-fwd -A x64
cmake --build build-fwd --config Release
if ($LASTEXITCODE) { throw 'libmpv forwarder build' }
node schema/parts.js check mpv-engine=build-engine libmpv-swap=build-fwd   # the parts' maps name every file these builds read
if ($LASTEXITCODE) { throw 'a part''s map' }
