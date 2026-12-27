# ContentDetect's image model: pmml with the pinned ONNX Runtime C API headers (ONNX Runtime itself loads at run time)
ort=""; python3 -I pmml/scripts/fetch_runtime.py --pin scripts/ml-runtime-pin.json --platform linux-x64 --out /tmp/cd-ort --cache ~/pmml-dl --flavors core --headers >/dev/null 2>&1 && ort="-DPME_CONTENT_ORT_INCLUDE=/tmp/cd-ort/ort/core/include" || echo "::warning::ONNX Runtime headers not fetched: the engine builds without the image model"
cmake -S routes/mpv/engine -B build-engine -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DPME_FETCH_GPU_DEPS=ON $ort
cmake --build build-engine --parallel
python3 -I -B scripts/run-tests.py --in build-engine/out engine_test
# the portable Vulkan engine with frames in host memory on Mesa's lavapipe (Dedup's lookahead, real frames exact)
if command -v vulkaninfo >/dev/null 2>&1 || ls /usr/share/vulkan/icd.d/lvp_icd*.json >/dev/null 2>&1; then PUSHMPC_TEST_VULKAN=1 python3 -I -B scripts/run-tests.py --in build-engine/out engine_test; fi
