ort=""; python3 -I pmml/scripts/fetch_runtime.py --pin scripts/ml-runtime-pin.json --platform osx-arm64 --out "$RUNNER_TEMP/cd-ort" --cache "$RUNNER_TEMP/cd-ort-dl" --flavors core --headers >/dev/null 2>&1 && ort="-DPMML_ORT_INCLUDE=$RUNNER_TEMP/cd-ort/ort/core/include" || echo "::warning::ONNX Runtime headers not fetched: the engine builds without the ml engine and the image model"
cmake -S routes/mpv/engine -B build-engine -DCMAKE_BUILD_TYPE=Release -DPME_FETCH_GPU_DEPS=ON $ort && cmake --build build-engine --parallel
python3 -I -B scripts/run-tests.py --in build-engine/out engine_test
export PUSHMPC_ENGINE="$PWD/build-engine/out/libpushmpc_engine.dylib" DYLD_LIBRARY_PATH="$PREFIX/lib"
bash routes/mpv/tests/run-tests.sh "$PREFIX" "$RUNNER_TEMP/t" macos
