d="$RUNNER_TEMP/plexlin"; mkdir -p "$d"
for x in $(ls -d "$RUNNER_TEMP"/hooklibs/*/ | sort -V); do cp "$x"*.so "$d/"; done
# the preload, the self-test host and the hook (Plex's C plugin) as shipped: built on Debian 12 (build-hook-c.sh)
sh routes/mpv/hook/build-hook-c.sh "$d"
docker run --rm -v "$PWD:/w" -w /w debian:bookworm sh -c 'apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends cmake g++ make glslang-tools ca-certificates >/dev/null && cmake -S routes/mpv/engine -B build-engine-bookworm -DCMAKE_BUILD_TYPE=Release -DPME_FETCH_GPU_DEPS=ON >/dev/null && cmake --build build-engine-bookworm --parallel "$(getconf _NPROCESSORS_ONLN)" --target pushmpc_engine > /tmp/b.log 2>&1 || { grep -m20 -n -A3 error: /tmp/b.log; tail -30 /tmp/b.log; exit 1; }'
cp build-engine-bookworm/out/libpushmpc_engine.so routes/mpv/ci/SOURCES.txt "$d/"
ls "$d" | tr '\n' ' '
