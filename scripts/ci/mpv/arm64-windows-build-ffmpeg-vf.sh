R=$(cygpath -u "$RUNNER_TEMP")
ccache -z 2>/dev/null || true
bash routes/mpv/ci/build-unix.sh $R/pm-prefix $R/pm-src msys2-arm64
ccache -s 2>/dev/null | head -12 || true
