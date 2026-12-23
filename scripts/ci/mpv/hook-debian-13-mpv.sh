# the work dir on the runner (t-deb13), so its logs upload even when the step times out. The wrong-layout
# check: the old-layout 10.5.100 build alone must be refused (it read the link 12 bytes off on 7.1.6)
mkdir -p "$RUNNER_TEMP/t-deb13"
docker run --rm -v "$PWD:/w" -v "$RUNNER_TEMP/hook:/hook" -v "$RUNNER_TEMP/t-deb13:/tmp/t" debian:trixie sh -c \
  'apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends mpv ffmpeg python3 >/dev/null && { r=0; sh /w/routes/mpv/hook/test-hook.sh /hook /hook/libpushmpc_engine.so /tmp/t || r=1; sh /w/routes/mpv/hook/test-hook-layout.sh /hook /tmp/t libpushmpc-avfilter-10.5.100-cfg.so libpushmpc-avfilter-10.5.100.so || r=1; exit $r; }'
