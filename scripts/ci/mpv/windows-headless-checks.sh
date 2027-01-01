R=$(cygpath -u "$RUNNER_TEMP")
t="$(cygpath -u "$RUNNER_TEMP")/t"; mkdir -p "$t"
export PUSHMPC_ENGINE="$(cygpath -m "$PWD/build-engine/out/pushmpc_engine.dll")" PME_STUB_DIR="$PWD/build-engine/stub"
export PUSHMPC_ENGINE_LOG="$(cygpath -m "$t")/engine.log"
# run from the portable folder (its DLLs), as a user would
rm -rf $R/pm-portable-prefix; mkdir -p $R/pm-portable-prefix; cp -r $R/PushMPC-mpv-windows $R/pm-portable-prefix/bin
bash routes/mpv/tests/run-tests.sh $R/pm-portable-prefix "$t" msys2
