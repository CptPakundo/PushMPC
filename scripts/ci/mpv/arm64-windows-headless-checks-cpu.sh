R=$(cygpath -u "$RUNNER_TEMP")
t="$R/t"; mkdir -p "$t"
export PUSHMPC_ENGINE="$(cygpath -m "$PWD/build-engine/out/pushmpc_engine.dll")" PME_STUB_DIR="$PWD/build-engine/stub"
export PUSHMPC_ENGINE_LOG="$(cygpath -m "$t")/engine.log"
lvp="$LVP_ICD"
export VK_DRIVER_FILES="$lvp" VK_ICD_FILENAMES="$lvp" PM_TEST_VULKAN=1 VK_LOADER_DEBUG=error,warn,driver   # the loader says which driver it took or why none
rm -rf $R/pm-portable-prefix; mkdir -p $R/pm-portable-prefix; cp -r $R/PushMPC-mpv-windows-arm64 $R/pm-portable-prefix/bin
bash routes/mpv/tests/run-tests.sh $R/pm-portable-prefix "$t" msys2
