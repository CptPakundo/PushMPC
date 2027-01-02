# PushMPC's macOS output fork on this Mac (vlc-plugin.yml, macos): it builds, its shaders compile with Apple's compiler and give the curve's figures (pm_glhdr_test), the layer for HDR pictures opens with
# float pictures in PQ (pm_layer_test), and in VLC itself the film fills its window in every state, beside VLC's own output, and Upscaling: Off, Colour vision assist and SDR to HDR do what they say (mac_pixel_test.sh).
# $1 = the VLC 3 plug-in headers, $2 = the folder with VLC's source archive (fetch-vlc-sources.sh). No Mac here has an HDR screen
set -u
inc=$1; src=$2; app=/Applications/VLC.app/Contents/MacOS; o=res/mac-hdr; mkdir -p "$o"; rc=0
cmake -S routes/vlc -B build-out -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 -DVLC_PLUGIN_INCLUDE="$inc" -DVLC_CORE_LIB="$app/lib/libvlccore.dylib" -DPM_GPU=OFF -DPM_CONTENT_LIB=OFF -DPM_HDR_ANY_SCREEN=ON > "$o/cmake.log" 2>&1 \
  && cmake --build build-out --target pushmpc_macosx_plugin pm_glhdr_test pm_layer_test > "$o/build.log" 2>&1 || { grep -n -A6 'error' "$o/build.log" "$o/cmake.log" | head -60; echo "::error::the macOS output does not build"; exit 1; }
export VLC_PLUGIN_PATH="$app/plugins"
python3 -I -B scripts/run-tests.py --in build-out --log "$o" pm_glhdr_test || rc=1
perl -e 'alarm 180; exec @ARGV' build-out/pm_layer_test "$o" > "$o/layer.txt" 2> "$o/layer.log"; r=$?; cat "$o/layer.txt"; tail -5 "$o/layer.log"
case $r in 0) ;; 2) echo "::warning::HDR in VLC NOT RUN on this Mac: $(grep -h 'NOT RUN' "$o/layer.txt" | head -1)" ;; *) echo "::error::pm_layer_test: $r"; rc=1 ;; esac
d="$PWD/build-out/vlc"; mkdir -p "$d"; cp build-out/libpushmpc_macosx_plugin.dylib "$d/"
# VLC 3.0.24's own output, unpatched, with the same compiler: another name, and no demand for an accelerated OpenGL, which no virtual Mac has. Whose fault a wrong picture is, it tells
s=build-out/vlc-own; m=$s/modules/video_output; mkdir -p $s
tar -xJf "$src/vlc-3.0.24.tar.xz" -C $s --strip-components=1 vlc-3.0.24/modules/video_output vlc-3.0.24/include/vlc_vout_wrapper.h vlc-3.0.24/include/vlc_memory.h
sed -i.orig -e '/NSOpenGLPFAAccelerated,/d' -e '/NSOpenGLPFANoRecovery,/d' -e '/NSOpenGLPFAWindow,/d' -e 's/add_shortcut ("macosx", "vout_macosx")/add_shortcut ("vlc_macosx")/' -e 's/"vout display", 250/"vout display", 0/' -e '/^ *add_glopts ()$/d' $m/macosx.m
diff $m/macosx.m.orig $m/macosx.m; p=routes/vlc/display/vlc3/modules/video_output/opengl
clang -std=gnu11 -O2 -dynamiclib -undefined dynamic_lookup -mmacosx-version-min=11.0 -D__PLUGIN__ '-DMODULE_STRING="vlc_macosx"' -DHAVE_GL_CORE_SYMBOLS -DVLCOpenGLVideoView=VLCOwnOpenGLVideoView -DGL_SILENCE_DEPRECATION \
  '-Dgettext_noop(s)=s' '-DN_(s)=s' '-D_(s)=vlc_gettext(s)' -Wno-deprecated-declarations -include $p/pm_compat.h -I"$inc" -I$m -I$m/opengl -I$s/include \
  $m/macosx.m $m/opengl/vout_helper.c $m/opengl/fragment_shaders.c $m/opengl/converter_sw.c $p/pm_compat.c -framework OpenGL -framework Cocoa -o "$d/libvlc_macosx_plugin.dylib" > "$o/vlc-own.log" 2>&1 \
  || { grep -A6 'error' "$o/vlc-own.log" | head -40; echo "::error::VLC's own output does not build beside ours"; rc=1; }
codesign -s - -f "$d"/*.dylib
VLC="$app/VLC" PLUGDIR="$d" OUT=res/mac-pixel LAYER=$r bash routes/vlc/display/tests/mac_pixel_test.sh || rc=1
exit $rc
