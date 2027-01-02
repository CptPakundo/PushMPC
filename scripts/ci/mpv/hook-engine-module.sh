# one file per libavfilter version and link layout (tags with one file name give the same build; copied one after another)
mkdir -p "$RUNNER_TEMP/hook"
for d in $(ls -d "$RUNNER_TEMP"/hooklibs/*/ | sort -V); do cp "$d"*.so "$RUNNER_TEMP/hook/"; done
# the hook on Debian 12 too (build-hook-c.sh; a runner build needed GLIBC_2.38 and Snap's Plex refused it)
sh routes/mpv/hook/build-hook-c.sh "$RUNNER_TEMP/hookc"
cp "$RUNNER_TEMP/hookc/pushmpc_hook.so" "$RUNNER_TEMP/hook/"
cp routes/mpv/ci/SOURCES.txt "$RUNNER_TEMP/hook/"
# the fix for interlaced / telecined input in front of the hook's filter (pushmpc-native.sh loads it next to the hook)
cp routes/mpv/mpv/pushmpc-{native,status}.lua routes/vapoursynth/scripts/pushmpc-display.lua "$RUNNER_TEMP/hook/"
ls -la "$RUNNER_TEMP/hook"
# the engine for distro mpv is built on Debian 12 (glibc 2.36, the oldest system the hook targets), so it loads
# on every distro from there on (a build on the runner's glibc 2.39 does not load on Debian 12)
docker run --rm -v "$PWD:/w" -w /w debian:bookworm sh -c 'apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends cmake g++ make glslang-tools ca-certificates >/dev/null && cmake -S routes/mpv/engine -B build-engine-bookworm -DCMAKE_BUILD_TYPE=Release -DPME_FETCH_GPU_DEPS=ON >/dev/null && cmake --build build-engine-bookworm --parallel "$(getconf _NPROCESSORS_ONLN)" --target pushmpc_engine > /tmp/b.log 2>&1 || { grep -m20 -n -A3 error: /tmp/b.log; tail -30 /tmp/b.log; exit 1; }'
cp build-engine-bookworm/out/libpushmpc_engine.so "$RUNNER_TEMP/hook/"
node schema/parts.js check mpv-engine=build-engine-bookworm   # the parts' maps name every file this build read
# everything this folder ships (the hook, the engine, every libavfilter glue build): at most GLIBC_2.35
sh routes/mpv/hook/glibc-ceiling.sh "$RUNNER_TEMP"/hook/*.so
