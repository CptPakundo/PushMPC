ccache -z || true
bash routes/mpv/ci/build-unix.sh "$PREFIX" "$SRC" linux
ccache -s | head -12 || true
