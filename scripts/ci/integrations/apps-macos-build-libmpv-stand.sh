O="$RUNNER_TEMP/bundle"; W="$RUNNER_TEMP/w"; mkdir -p "$O/apps" "$W"
: > "$W/empty.c"
clang -dynamiclib -arch arm64 -arch x86_64 -mmacosx-version-min=11.0 "$W/empty.c" -install_name '@rpath/pushmpc-orig-libmpv.dylib' -o "$W/pushmpc-orig-libmpv.dylib"
clang -dynamiclib -arch arm64 -arch x86_64 -O2 -Wall -Werror -mmacosx-version-min=11.0 routes/mpv/plex-mac/mpv_proxy_mac.c \
  -install_name '@rpath/libmpv.2.dylib' -compatibility_version 1.0.0 -current_version 65535.255.255 \
  -Wl,-rpath,@loader_path -Wl,-reexport_library,"$W/pushmpc-orig-libmpv.dylib" -o "$O/apps/libmpv-proxy.dylib"
codesign -f -s - "$O/apps/libmpv-proxy.dylib"
clang -O2 -Wall -arch arm64 -mmacosx-version-min=11.0 routes/mpv/hook/libmpv_host.c -Wl,-rpath,/usr/lib/swift -o "$O/pushmpc-plex-selftest"
codesign -f -s - "$O/pushmpc-plex-selftest"
cp routes/mpv/install/pushmpc-apps-mac.sh "$O/"
# the bridge once per FFmpeg major (Homebrew's ffmpeg, ffmpeg@7, ffmpeg@8), as the formula builds it: Stremio 5.1.26
# bundles FFmpeg 7 (libavutil 59) and gets pushmpc-iina-av59.so (run 45964178745: one bridge was "not active")
ffx=""; for f in ffmpeg@4 ffmpeg@6 ffmpeg@7 ffmpeg@8; do if brew info --formula "$f" >/dev/null 2>&1; then ffx="$ffx $f"; fi; done   # the ones this Homebrew knows (as the formula picks them)
brew install --quiet ffmpeg $ffx mpv vapoursynth >/dev/null
ffinc=""; for f in $ffx; do ffinc="$ffinc${ffinc:+;}$(brew --prefix "$f")/include"; done; echo "extra FFmpeg formulae:${ffx:- none}"
cmake -S routes/vapoursynth -B "$W/vs" -DCMAKE_BUILD_TYPE=Release -DPUSHMPC_APPLE=ON -DPUSHMPC_IINA_BRIDGE=ON \
  -DFFMPEG_INCLUDE="$(brew --prefix ffmpeg)/include" -DMPV_INCLUDE="$(brew --prefix mpv)/include" \
  -DPUSHMPC_IINA_FFMPEG_INCLUDES="$ffinc" \
  -DVAPOURSYNTH_SDK="$(dirname "$(find "$(brew --prefix vapoursynth)/" -name VapourSynth4.h | head -n 1)")" > "$W/vs.log" 2>&1 \
  && cmake --build "$W/vs" --target pushmpc_iina pushmpc_iina_extras --parallel "$(getconf _NPROCESSORS_ONLN)" >> "$W/vs.log" 2>&1 || { grep -n -C2 'error:' "$W/vs.log" || true; tail -40 "$W/vs.log"; exit 1; }
grep 'IINA bridge: builds for' "$W/vs.log"
cp "$W"/vs/pushmpc-iina*.so "$O/"; ls "$O"/pushmpc-iina*.so
