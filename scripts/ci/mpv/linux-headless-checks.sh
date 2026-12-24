ls /usr/share/vulkan/icd.d/ || true
lvp=$(ls /usr/share/vulkan/icd.d/lvp_icd*.json 2>/dev/null | head -1); [ -n "$lvp" ] && export VK_DRIVER_FILES="$lvp" VK_ICD_FILENAMES="$lvp"
export PUSHMPC_ENGINE="$PWD/build-engine/out/libpushmpc_engine.so" PUSHMPC_ENGINE_LOG="$RUNNER_TEMP/t/engine.log"
export LD_LIBRARY_PATH="$PREFIX/lib"
vulkaninfo --summary 2>&1 | grep -iE "deviceName|apiVersion|error" | head -6 || true
bash routes/mpv/tests/run-tests.sh "$PREFIX" "$RUNNER_TEMP/t" linux
