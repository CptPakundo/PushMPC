cmake -S routes/mpv/engine -B build-engine -DCMAKE_BUILD_TYPE=Release -DPME_FETCH_GPU_DEPS=ON && cmake --build build-engine --parallel "$(getconf _NPROCESSORS_ONLN)"
python3 -I -B scripts/run-tests.py --in build-engine/out engine_test
export PUSHMPC_ENGINE="$PWD/build-engine/out/libpushmpc_engine.dylib" DYLD_LIBRARY_PATH="$PREFIX/lib"
bash routes/mpv/tests/run-tests.sh "$PREFIX" "$RUNNER_TEMP/t" macos
