R=$(cygpath -u "$RUNNER_TEMP")
export PKG_CONFIG_PATH="$R/pm-prefix/lib/pkgconfig"
gcc -O2 -Wall routes/mpv/tests/d3d11_warp_harness.c -o "$R/d3d11_warp_harness.exe" $(pkg-config --cflags --libs libavfilter libavutil) -ld3d11 -ldxgi -ldxguid -luuid
export PATH="$R/PushMPC-mpv-windows:$PATH" PUSHMPC_ENGINE="$(cygpath -m "$PWD/build-engine/out/pushmpc_engine.dll")"
"$R/d3d11_warp_harness.exe" "$(cygpath -m "$PWD/build-engine/stub")"
