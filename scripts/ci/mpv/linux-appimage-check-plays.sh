bash routes/mpv/ci/make-appimage.sh "$PREFIX" build-engine/out/libpushmpc_engine.so "$SRC" "$RUNNER_TEMP/appimage"
t="$RUNNER_TEMP/t"
# the synthetic clip of the headless checks (made here when they did not run)
[ -f "$t/clip.mkv" ] || { mkdir -p "$t"; LD_LIBRARY_PATH="$PREFIX/lib" "$PREFIX/bin/ffmpeg" -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=4" -pix_fmt yuv420p -c:v ffv1 "$t/clip.mkv"; }
n=$(LD_LIBRARY_PATH="$PREFIX/lib" "$PREFIX/bin/ffprobe" -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$t/clip.mkv")
env -u LD_LIBRARY_PATH -u PUSHMPC_ENGINE APPIMAGE_EXTRACT_AND_RUN=1 "$RUNNER_TEMP/appimage/PushMPC-mpv-x86_64.AppImage" --no-config "$t/clip.mkv" \
  --vf=pushmpc=smoother=2 --o="$t/appimage.mkv" --of=matroska --ovc=ffv1 --no-audio > "$t/appimage.log" 2>&1 || { tail -20 "$t/appimage.log"; exit 1; }
grep -i pushmpc "$t/appimage.log" | head -3
LD_LIBRARY_PATH="$PREFIX/lib" python3 routes/mpv/tests/check_frames.py "$t/appimage.mkv" $((1 + (n - 1) * 2)) 48000/1001 --ffprobe "$PREFIX/bin/ffprobe" --tolerance 3
# interlaced and telecined input through the AppImage as shipped (AppRun loads pushmpc-native.lua; Smoother 2 for
# the Windows step's judging): the fix in front, the filter added again, the rate after a seek
FFMPEG="$PREFIX/bin/ffmpeg" LD_LIBRARY_PATH="$PREFIX/lib" sh routes/mpv/tests/judge-interlace.sh make "$t/il-appimage"
env -u LD_LIBRARY_PATH -u PUSHMPC_ENGINE APPIMAGE_EXTRACT_AND_RUN=1 sh routes/mpv/tests/judge-interlace.sh judge "$t/il-appimage" appimage \
  "$RUNNER_TEMP/appimage/PushMPC-mpv-x86_64.AppImage" --script-opts=pushmpc-opts=smoother=2
