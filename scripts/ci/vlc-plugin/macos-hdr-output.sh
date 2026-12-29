# PushMPC's macOS output fork on this Mac (vlc-plugin.yml, macos): it builds, its shaders compile with Apple's compiler and give the curve's figures (pm_glhdr_test), the layer for HDR pictures opens with
# float pictures in PQ (pm_layer_test), and in VLC itself Upscaling: Off and SDR to HDR do what they say (mac_pixel_test.sh). $1 = the VLC 3 plug-in headers. No Mac here has an HDR screen
set -u
inc=$1; app=/Applications/VLC.app/Contents/MacOS; o=res/mac-hdr; mkdir -p "$o"; rc=0
cmake -S routes/vlc -B build-out -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 -DVLC_PLUGIN_INCLUDE="$inc" -DVLC_CORE_LIB="$app/lib/libvlccore.dylib" -DPM_GPU=OFF -DPM_CONTENT_LIB=OFF > "$o/cmake.log" 2>&1 \
  && cmake --build build-out --target pushmpc_macosx_plugin pm_glhdr_test pm_layer_test > "$o/build.log" 2>&1 || { grep -n -A6 'error' "$o/build.log" "$o/cmake.log" | head -60; echo "::error::the macOS output does not build"; exit 1; }
export VLC_PLUGIN_PATH="$app/plugins"
python3 -I -B scripts/run-tests.py --in build-out --log "$o" pm_glhdr_test || rc=1
perl -e 'alarm 180; exec @ARGV' build-out/pm_layer_test "$o" > "$o/layer.txt" 2> "$o/layer.log"; r=$?; cat "$o/layer.txt"; tail -5 "$o/layer.log"
case $r in 0) ;; 2) echo "::warning::HDR in VLC NOT RUN on this Mac: $(grep -h 'NOT RUN' "$o/layer.txt" | head -1)" ;; *) echo "::error::pm_layer_test: $r"; rc=1 ;; esac
d="$PWD/build-out/vlc"; mkdir -p "$d"; cp build-out/libpushmpc_macosx_plugin.dylib "$d/"; codesign -s - -f "$d"/*.dylib
VLC="$app/VLC" PLUGDIR="$d" OUT=res/mac-pixel LAYER=$r bash routes/vlc/display/tests/mac_pixel_test.sh || rc=1
exit $rc
