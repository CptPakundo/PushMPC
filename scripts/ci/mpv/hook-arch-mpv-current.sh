mkdir -p "$RUNNER_TEMP/t-arch"
docker run --rm -v "$PWD:/w" -v "$RUNNER_TEMP/hook:/hook" -v "$RUNNER_TEMP/t-arch:/tmp/t" archlinux:latest sh -c \
  'pacman -Syu --noconfirm --needed mpv ffmpeg python >/dev/null 2>&1 && { r=0; sh /w/routes/mpv/hook/test-hook.sh /hook /hook/libpushmpc_engine.so /tmp/t || r=1; sh /w/routes/mpv/hook/test-hook-layout.sh /hook /tmp/t any || r=1; exit $r; }'
