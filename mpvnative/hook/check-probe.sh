#!/bin/sh
# check-probe.sh <libpushmpc-avfilter-*.so ...>: every build exports the layout probe (avfilter_pushmpc_layout_ok,
# pushmpc_hook_glue.c). The hook refuses builds without it, so a job that pairs a hook from its checkout with builds
# from another run fails here, with the reason, instead of later with "has no layout probe" in a player's log.
set -u
n=0; bad=0
for f in "$@"; do
    [ -f "$f" ] || { echo "::error::no libavfilter build: $f"; exit 1; }
    n=$((n + 1))
    nm -D --defined-only "$f" | grep -q avfilter_pushmpc_layout_ok || { echo "::error::$(basename "$f") has no layout probe (built before it): take the builds from a newer mpv-native.yml or release.yml run"; bad=$((bad + 1)); }
done
[ "$bad" = 0 ] || exit 1
echo "layout probe in all $n build(s)"
