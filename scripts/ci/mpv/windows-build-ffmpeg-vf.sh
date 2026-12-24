R=$(cygpath -u "$RUNNER_TEMP")
ccache -z || true
bash routes/mpv/ci/build-unix.sh $R/pm-prefix $R/pm-src msys2
ccache -s | head -12 || true
