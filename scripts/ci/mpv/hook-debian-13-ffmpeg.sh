# Debian's 7.1.5 (trixie-security 2026-06-22 .. 2026-12-05) from an image dated before the snapshot. Only 7.1.4 and
# 7.1.5 are libavfilter 10.5.100 (7.1 .. 7.1.3 are 10.4.100), so the plain 10.5.100 build must be the one kept, and
# the cfg build alone must be refused
mkdir -p "$RUNNER_TEMP/t-deb13-715"
docker run --rm -v "$PWD:/w" -v "$RUNNER_TEMP/hook:/hook" -v "$RUNNER_TEMP/t-deb13-715:/tmp/t" debian:trixie-20261027 sh -c \
  'sh /w/routes/mpv/ci/debian-snapshot.sh 20261101T000000Z && apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends mpv ffmpeg python3 >/dev/null && sh /w/routes/mpv/hook/test-hook-layout.sh --ffmpeg "7.1.4 7.1.5" && { r=0; sh /w/routes/mpv/hook/test-hook.sh /hook /hook/libpushmpc_engine.so /tmp/t || r=1; sh /w/routes/mpv/hook/test-hook-layout.sh /hook /tmp/t libpushmpc-avfilter-10.5.100.so libpushmpc-avfilter-10.5.100-cfg.so || r=1; exit $r; }'
