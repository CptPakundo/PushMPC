K="$RUNNER_TEMP/kit"; F="$RUNNER_TEMP/from"; mkdir -p "$K" "$F"
cp "$RUNNER_TEMP"/h/hook/libpushmpc-avfilter-*.so "$RUNNER_TEMP"/h/hook/libpushmpc_engine.so "$F/"
# as shipped: built on Debian 12 with the GLIBC_2.35 ceiling (build-hook-c.sh); a runner build needed GLIBC_2.38
# and the real Snap Plex refused the hook (run 45951788669)
sh routes/mpv/hook/build-hook-c.sh "$RUNNER_TEMP/hc"
cp "$RUNNER_TEMP/hc/pushmpc_hook.so" "$F/"; cp "$RUNNER_TEMP/hc/pushmpc_preload.so" "$RUNNER_TEMP/hc/pushmpc-plex-selftest" "$K/"
sh routes/mpv/hook/glibc-ceiling.sh "$F"/*.so
nm -D --defined-only "$F/pushmpc_hook.so" | grep -E ' (mpv_open_cplugin|pfn_mpv_command)$'
nm -D --defined-only "$K/pushmpc_preload.so" | grep -E ' (mpv_initialize|avfilter_get_by_name)$'
