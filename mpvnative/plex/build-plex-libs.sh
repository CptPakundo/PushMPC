#!/bin/bash
# build-plex-libs.sh <src dir> <out dir>  (MSYS2 UCRT64): the Windows pieces for players whose libmpv loads FFmpeg 5.x
# as separate DLLs (Plex): pushmpc-avfilter-8.<min>.<micro>.dll for every pinned FFmpeg 5.0 / 5.1 tag and every pinned
# master snapshot (pins.json snapshotCommits: Plex ships libavfilter 8.29.100, a master version between 5.0 and 5.1),
# each a libavfilter with only vf_pushmpc and D3D11 frames that imports avutil-57.dll by name; and the proxy
# avfilter-8.dll whose exports forward to the renamed original. One file per (libavfilter version, link layout): n5.1.11
# added cfg_format / cfg_w / cfg_h to the link with no version bump, so such a tree gives pushmpc-avfilter-<v>-cfg.dll.
# Every build carries the hook's structural probe (../hook/pushmpc_hook_glue.c, avfilter_pushmpc_layout_ok); the proxy
# keeps the build whose probe matches the program's own libavfilter.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$1; out=$2
mkdir -p "$out"
# the proxy compiles first, so a mistake in it fails in seconds, not after every tree rebuilt
gcc -O2 -Wall -c "$here/avfilter_proxy.c" -o "$out/avfilter_proxy.o"
rm -f "$out/avfilter_proxy.o"
cc=gcc; command -v ccache >/dev/null && cc="ccache gcc"
pins="$here/../pins.json"
. "$here/../ci/fetch-commit.sh"
# FFB_CACHE (optional): each tag's built tree is kept between runs, so a filter change only recompiles vf_pushmpc.o and
# relinks (configure, slow under MSYS2, runs only for a new commit or new options)
. "$here/../ci/ffbuild-cache.sh"
cfgv="$(cksum < "$0" | cut -d' ' -f1) $cc"
ref=''

build_tree() {   # build_tree <label> <commit>: the tree in $src is checked out
    local label=$1 commit=$2 configured=0 layout=''
    ffb_restore "$src" "plex-$label" "${FFB_CACHE:-}" "$commit $cfgv" && configured=1
    sh "$here/../ffmpeg/add-to-ffmpeg.sh" "$src" >/dev/null
    # the layout probe (as build-hook.sh): copied fresh every time, PM_LINK_CFG only in a tree with the cfg fields
    if grep -qs 'int cfg_format, cfg_w, cfg_h;' "$src/libavfilter/avfilter.h" "$src/libavfilter/avfilter_internal.h"; then
        layout=-cfg
        { echo '#define PM_LINK_CFG 1'; cat "$here/../hook/pushmpc_hook_glue.c"; } > "$src/libavfilter/pushmpc_hook_glue.c"
    else
        cp "$here/../hook/pushmpc_hook_glue.c" "$src/libavfilter/pushmpc_hook_glue.c"
    fi
    grep -q 'pushmpc_hook_glue.o' "$src/libavfilter/Makefile" || \
        perl -pi -e 's/^(OBJS-\$\(CONFIG_PUSHMPC_FILTER\)\s+\+= vf_pushmpc\.o)\s*$/$1 pushmpc_hook_glue.o\n/' "$src/libavfilter/Makefile"
    grep -q 'pushmpc_hook_glue.o' "$src/libavfilter/Makefile" || { echo "::error::$label: could not add the layout probe to the Makefile"; exit 1; }
    (
        cd "$src"
        if [ "$configured" = 0 ]; then
            rm -f config.h config_components.h
            ./configure --cc="$cc" --disable-everything --enable-filter=pushmpc --enable-shared --disable-static --disable-programs \
                --disable-doc --disable-avdevice --disable-avformat --disable-avcodec --disable-swresample --disable-swscale \
                --disable-postproc --disable-asm --enable-d3d11va --extra-ldflags=-static-libgcc > configure.out 2>&1 \
                || { tail -30 configure.out; exit 1; }
        fi
        grep -qs 'CONFIG_PUSHMPC_FILTER 1' config_components.h config.h
        grep -q 'CONFIG_D3D11VA 1' config.h || echo "::warning::$label: D3D11VA is not enabled (no D3D11 frames for pushmpc)"
        make -j"$(nproc)" >/dev/null
    )
    ffb_store "$src" "plex-$label" "${FFB_CACHE:-}" "$commit $cfgv"
    local vdir="$src/libavfilter/" maj min mic name
    maj=$( (cat "${vdir}version_major.h" "${vdir}version.h" 2>/dev/null || true) | sed -n 's/^#define LIBAVFILTER_VERSION_MAJOR *\([0-9]*\).*/\1/p' | head -1)
    min=$(sed -n 's/^#define LIBAVFILTER_VERSION_MINOR *\([0-9]*\).*/\1/p' "${vdir}version.h" | head -1)
    mic=$(sed -n 's/^#define LIBAVFILTER_VERSION_MICRO *\([0-9]*\).*/\1/p' "${vdir}version.h" | head -1)
    name="pushmpc-avfilter-$maj.$min.$mic$layout.dll"
    cp "$src/libavfilter/avfilter-$maj.dll" "$out/$name"
    # grep reads to the end (no -q): under pipefail an early exit could fail objdump on the closed pipe
    objdump -p "$out/$name" | grep 'avfilter_pushmpc_layout_ok' >/dev/null || { echo "::error::$label: $name does not export the layout probe"; exit 1; }
    echo "$label -> $name (imports: $(objdump -p "$out/$name" | sed -n 's/^\s*DLL Name: //p' | grep -v '^api-ms-win-crt' | tr '\n' ' '))"
    ref="$out/$name"
}

# release tags (fetched by their pinned commit)
tags=$(python3 -c "import json,sys,re; print(' '.join(t['tag'] for t in json.load(open(sys.argv[1]))['hookTags'] if re.fullmatch(r'n5\.[01](\.\d+)?', t['tag'])))" "$pins")
for tag in $tags; do
    commit=$(python3 -c "import json,sys; print([t['commit'] for t in json.load(open(sys.argv[1]))['hookTags'] if t['tag']==sys.argv[2]][0])" "$pins" "$tag")
    fetch_commit "$src" "$commit" https://git.ffmpeg.org/ffmpeg.git "$tag" || exit 1   # by commit (the pin), never by tag name alone
    build_tree "$tag" "$commit"
done
# master snapshots (by commit, from the GitHub mirror, which serves single commits)
for commit in $(python3 -c "import json,sys; print(' '.join(c['commit'] for c in json.load(open(sys.argv[1])).get('snapshotCommits', [])))" "$pins"); do
    fetch_commit "$src" "$commit" https://github.com/FFmpeg/FFmpeg.git || exit 1
    build_tree "master@${commit:0:12}" "$commit"
done
# the proxy: libavfilter 8's exports, forwarded
sh "$here/make-def.sh" "$ref" "$out/avfilter_proxy.def"
gcc -O2 -Wall -shared -static-libgcc "$here/avfilter_proxy.c" "$out/avfilter_proxy.def" -o "$out/avfilter-8.dll"
rm -f "$out/avfilter_proxy.def"
echo "proxy avfilter-8.dll imports: $(objdump -p "$out/avfilter-8.dll" | sed -n 's/^\s*DLL Name: //p' | tr '\n' ' ')"
ls -la "$out"
