#!/bin/bash
# build-hook.sh <ffmpeg tree of one release branch> <out dir> [--hook]: the runtime hook's pieces for an existing mpv.
#   libpushmpc-avfilter-<maj>.<min>.<micro>.so  that branch's libavfilter with only vf_pushmpc and the parse2 glue
#                       (pushmpc_hook_glue.c); it links libavutil by soname, so it uses the copy mpv already loaded
#   pushmpc_hook.so     (--hook) the mpv C plugin; independent of the FFmpeg version, built once per architecture
# The hook picks the library matching the system's avfilter_version() at run time.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tree=$1; out=$2; hook=${3:-}
mkdir -p "$out"
sh "$here/../ffmpeg/add-to-ffmpeg.sh" "$tree"
cp "$here/pushmpc_hook_glue.c" "$tree/libavfilter/pushmpc_hook_glue.c"
# the private link layout: FFmpeg n7.1.6 / n6.1.7 / n5.1.11 insert cfg_format / cfg_w / cfg_h after the link's frame
# queue with NO libavfilter version bump, so one version can have two layouts: such a tree gives ...-<ver>-cfg.so and
# its glue probes for the cfg fields (PM_LINK_CFG); the hook keeps the build whose probe matches the system
lhdr="$tree/libavfilter/avfilter.h"
grep -qs 'int status_in;' "$tree/libavfilter/avfilter_internal.h" && lhdr="$tree/libavfilter/avfilter_internal.h"
layout=''
if grep -q 'int cfg_format, cfg_w, cfg_h;' "$lhdr"; then
    layout=-cfg
    sed -i '1i #define PM_LINK_CFG 1' "$tree/libavfilter/pushmpc_hook_glue.c"
fi
# a fingerprint of the link struct (comments and spaces dropped): two trees with one file name must agree on it
# (build-hook-branch.sh builds every tag of a branch into one folder), else a third layout went in unnoticed
lfp=$(sed -e 's://.*$::' "$lhdr" | perl -0pe 's:/\*.*?\*/::gs' | \
      sed -n '/^typedef struct FilterLinkInternal *{/,/^} *FilterLinkInternal;/p;/^struct AVFilterLink *{/,/^};/p' | tr -d ' \t\n' | cksum | cut -d' ' -f1)
grep -q 'pushmpc_hook_glue.o' "$tree/libavfilter/Makefile" || \
    perl -pi -e 's/^(OBJS-\$\(CONFIG_PUSHMPC_FILTER\)\s+\+= vf_pushmpc\.o)\s*$/$1 pushmpc_hook_glue.o\n/' "$tree/libavfilter/Makefile"
grep -q 'pushmpc_hook_glue.o' "$tree/libavfilter/Makefile"
cd "$tree"
cc=cc; command -v ccache >/dev/null && cc="ccache cc"
# FFmpeg 7.1 and newer (libavutil 59.34+): Vulkan frames into the engine with no copy (PM_HOOK_VULKAN, vf_pushmpc.c),
# with the Vulkan-Headers given in PUSHMPC_VULKAN_HEADERS (the pin in vsplugin/engines/gpu/gpu-pins.json); no Vulkan
# code is configured or linked, so a distro libavutil without Vulkan still loads the library
vkflags=''
lavu=$( (cat libavutil/version_major.h libavutil/version.h 2>/dev/null || true) | sed -n 's/^#define LIBAVUTIL_VERSION_MAJOR *\([0-9]*\).*/\1/p' | head -1)
lavumin=$(sed -n 's/^#define LIBAVUTIL_VERSION_MINOR *\([0-9]*\).*/\1/p' libavutil/version.h | head -1)
if [ -n "${PUSHMPC_VULKAN_HEADERS:-}" ] && [ -f "$PUSHMPC_VULKAN_HEADERS/include/vulkan/vulkan_core.h" ] && \
   { [ "${lavu:-0}" -gt 59 ] || { [ "${lavu:-0}" -eq 59 ] && [ "${lavumin:-0}" -ge 34 ]; }; }; then
    vkflags="-DPM_HOOK_VULKAN -I$PUSHMPC_VULKAN_HEADERS/include"
fi
if ! grep -qs 'CONFIG_PUSHMPC_FILTER 1' config_components.h config.h; then
    ./configure --cc="$cc" ${vkflags:+--extra-cflags="$vkflags"} --disable-everything --enable-filter=pushmpc --enable-shared --disable-static --disable-programs \
        --disable-doc --disable-avdevice --disable-avformat --disable-avcodec --disable-swresample --disable-swscale \
        $(./configure --help | grep -q disable-postproc && echo --disable-postproc) --disable-asm > configure.out 2>&1 || { tail -30 configure.out; exit 1; }
fi
grep -qs 'CONFIG_PUSHMPC_FILTER 1' config_components.h config.h   # 5.0 has no config_components.h
make -j"$(nproc)" >/dev/null
vdir=libavfilter/
maj=$( (cat "${vdir}version_major.h" "${vdir}version.h" 2>/dev/null || true) | sed -n 's/^#define LIBAVFILTER_VERSION_MAJOR *\([0-9]*\).*/\1/p' | head -1)
min=$(sed -n 's/^#define LIBAVFILTER_VERSION_MINOR *\([0-9]*\).*/\1/p' libavfilter/version.h | head -1)
mic=$(sed -n 's/^#define LIBAVFILTER_VERSION_MICRO *\([0-9]*\).*/\1/p' libavfilter/version.h | head -1)
so=$(ls libavfilter/libavfilter.so.* | grep -E '\.so\.[0-9]+$' | head -1)
name="libpushmpc-avfilter-$maj.$min.$mic$layout.so"
if [ -f "$out/.layout-$name" ] && [ "$(cat "$out/.layout-$name")" != "$lfp" ]; then
    echo "::error::$name: this tree's link struct differs from an earlier tag's with the same name (a new private layout" \
         "without a libavfilter version bump): teach build-hook.sh and pushmpc_hook_glue.c's probe the new layout"; exit 1
fi
echo "$lfp" > "$out/.layout-$name"
cp "$so" "$out/$name"
patchelf --set-soname "$name" "$out/$name"   # the layout in the soname too, or the loader takes both files for one library
nm -D --defined-only "$out/$name" | grep -q avfilter_pushmpc_parse2 || { echo "::error::the parse2 glue is not exported"; exit 1; }
nm -D --defined-only "$out/$name" | grep -q avfilter_pushmpc_layout_ok || { echo "::error::the layout probe is not exported"; exit 1; }
nm -D --defined-only "$out/$name" | grep -q avfilter_pushmpc_want_depth || { echo "::error::the depth-request getter is not exported"; exit 1; }
echo "$name: NEEDED $(readelf -d "$out/$name" | grep NEEDED | grep -o '\[.*\]' | tr '\n' ' ')"
cd - >/dev/null
if [ "$hook" = --hook ]; then
    $cc -shared -fPIC -O2 -Wall "$here/pushmpc_hook.c" -o "$out/pushmpc_hook.so" $(pkg-config --cflags mpv 2>/dev/null || echo "-I$here/../third_party") -ldl
fi
ls -la "$out"
