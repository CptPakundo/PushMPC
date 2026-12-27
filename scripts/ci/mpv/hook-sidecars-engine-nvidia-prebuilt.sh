set -eu
cmake -S routes/mpv/engine -B build-engine -DCMAKE_BUILD_TYPE=Release -DPME_FETCH_GPU_DEPS=ON \
  -DPME_NVL_FATBIN=$PWD/nvl-kernels/nvl_kernels.fatbin -DPME_NVL_HUD_FATBIN=$PWD/nvl-kernels/nvl_hudlock.fatbin -DPME_NVL_GUARD_DIR=$PWD/nvl-kernels \
  -DPMML_ORT_INCLUDE=/tmp/pmml-rt/ort/core/include -DPMML_NCNN_DIR=/tmp/pmml-rt/ncnn 2>&1 | tee /tmp/cfg.log
if grep -E "no NVIDIA sidecar|no PushFlow sidecar|GPU cut guard OFF|HUD Lock exact kernels OFF|no ncnn package|no Vulkan engine" /tmp/cfg.log; then echo "::error::an engine is not built"; exit 1; fi
cmake --build build-engine --parallel
python3 -I -B scripts/run-tests.py --in build-engine/out engine_test
d="$RUNNER_TEMP/hook"; mkdir -p "$d"
for x in $(ls -d "$RUNNER_TEMP"/hooklibs/*/ | sort -V); do cp "$x"*.so "$d/"; done
sh routes/mpv/hook/build-hook-c.sh "$RUNNER_TEMP/hookc" && cp "$RUNNER_TEMP/hookc/pushmpc_hook.so" "$d/"   # as shipped (Debian 12)
cp build-engine/out/libpushmpc_engine*.so build-engine/out/pushmpc-nvvfx-selftest build-engine/out/pmml_cli "$d/"
ls -la "$d"
for f in "$d"/libpushmpc_engine_*.so; do readelf -d "$f" | grep -E "NEEDED.*(cuda|VideoFX|NVCV|onnxruntime)" && { echo "::error::$f links CUDA / NVIDIA / ONNX Runtime"; exit 1; }; nm -D --defined-only "$f" | grep -E " T pmeng_"; done
# no GPU: the self-test helper refuses (exit 2)
set +e; "$d/pushmpc-nvvfx-selftest" --gpu --runtime /nonexistent; rc=$?; set -e
[ "$rc" = 2 ] || { echo "::error::pushmpc-nvvfx-selftest without a GPU: exit $rc (want 2)"; exit 1; }
