d="$RUNNER_TEMP/PushMPC-mpv-linux"; mkdir -p "$d/bin" "$d/lib"
cp "$PREFIX/bin/mpv" "$PREFIX/bin/ffmpeg" "$PREFIX/bin/ffprobe" "$d/bin/" 2>/dev/null || true
cp -P "$PREFIX"/lib/lib{avcodec,avdevice,avfilter,avformat,avutil,swresample,swscale,placebo,mpv}*.so* "$d/lib/" 2>/dev/null || true
cp build-engine/out/libpushmpc_engine.so "$d/lib/" 2>/dev/null || true
cp routes/mpv/ci/SOURCES.txt LICENSE THIRD-PARTY-NOTICES.txt "$d/" 2>/dev/null || true
ls -la "$d/bin" "$d/lib"
