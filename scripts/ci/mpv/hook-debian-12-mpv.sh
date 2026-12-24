mkdir -p "$RUNNER_TEMP/t-deb12"
docker run --rm -v "$PWD:/w" -v "$RUNNER_TEMP/hook:/hook" -v "$RUNNER_TEMP/t-deb12:/tmp/t" debian:bookworm sh -c \
  'apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends mpv ffmpeg python3 >/dev/null && { r=0; sh /w/routes/mpv/hook/test-hook.sh /hook /hook/libpushmpc_engine.so /tmp/t || r=1; sh /w/routes/mpv/hook/test-hook-layout.sh /hook /tmp/t any || r=1; exit $r; }'
