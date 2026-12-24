r=0; sh routes/mpv/hook/test-hook.sh "$RUNNER_TEMP/hook" "$RUNNER_TEMP/hook/libpushmpc_engine.so" "$RUNNER_TEMP/t-ubuntu" || r=1
sh routes/mpv/hook/test-hook-layout.sh "$RUNNER_TEMP/hook" "$RUNNER_TEMP/t-ubuntu" any || r=1; exit $r
