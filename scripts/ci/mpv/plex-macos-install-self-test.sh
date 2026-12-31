set +e; p="$RUNNER_TEMP/plexmac"; fails=0
sh routes/mpv/install/test-plex-mac.sh || fails=1   # its rules on stand-ins first: nobody's player is closed
bash scripts/ci/mpv/plex-macos-app-ends.sh self || { echo "::error::the judge of who does not end is wrong itself"; fails=$((fails + 1)); }
. ./scripts/ci/mpv/plex-macos-app-ends.sh
export PUSHMPC_ENGINE_LOG="$RUNNER_TEMP/engine.log"
cp routes/mpv/install/pushmpc-plex-mac.sh "$p/"
sw_vers | tr '\n' ' '; sysctl -n machdep.cpu.brand_string; system_profiler SPDisplaysDataType 2>/dev/null | grep -E 'Chipset|Metal' | head -3
for t in 'desktop:Plex.app:Plex' 'htpc:Plex HTPC.app:Plex HTPC'; do
  n=${t%%:*}; r=${t#*:}; a="$RUNNER_TEMP/apps/${r%%:*}"; exe=${r##*:}
  [ -d "$a" ] || { echo "::error::$a missing"; fails=$((fails + 1)); continue; }
  snap() { (cd "$a" && find . -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256); ls -la "$HOME/Library/Application Support/$exe/mpv.conf" 2>&1 | awk '{print $5, $NF}'; }
  echo "$n: libmpv symbols left to the host (flat namespace):"; nm -m "$a/Contents/Frameworks/libmpv.2.dylib" | grep "dynamically looked up" | awk '{print $NF}' | sort -u | tr '\n' ' '; echo
  # the player as Plex ships it, before anything of ours is in it: does it end when it is asked to?
  open -n "$a"; sleep 25; stock=$(app_ends "$exe" "$RUNNER_TEMP/ends-$n-alone.txt")
  echo "$n alone: asked to end: ${stock:-it was not open}; $(app_shut "$exe" "$a")"
  before=$(snap)
  out=$(sh "$p/pushmpc-plex-mac.sh" install --app $n --app-path "$a" --from "$p" --no-conf --json); echo "install -NoConf: $out"
  out=$(sh "$p/pushmpc-plex-mac.sh" install --app $n --app-path "$a" --from "$p" --opts smoother=2 --json); rc=$?; echo "install again: $out"
  echo "$out" | grep -q '"state":"installed"' && echo "$out" | grep -q ', x2' && [ $rc = 0 ] && echo "$n: vf_pushmpc active through Plex's libmpv" \
    || { echo "::error::$n: install/self-test failed (exit $rc)"; fails=$((fails + 1)); }
  grep -c 'PushMPC native (Plex): do not edit' "$HOME/Library/Application Support/$exe/mpv.conf"
  echo "status: $(sh "$p/pushmpc-plex-mac.sh" status --app $n --app-path "$a" --from "$p" --json)"
  # each engine on its own through Plex's libmpv (Auto above picked the best that runs here)
  for be in apple portable-vulkan portable-cpu; do
    # MoltenVK's warnings and the engine's own log per backend: where a run that never ends (or aborts) stops
    raw="$RUNNER_TEMP/probe-$n-$be.txt"; elog="$RUNNER_TEMP/probe-$n-$be-engine.log"
    PUSHMPC_ENGINE_LOG="$elog" MVK_CONFIG_LOG_LEVEL=2 PUSHMPC_HOST_VF="pushmpc=smoother=2:backend=$be" DYLD_LIBRARY_PATH="$a/Contents/Frameworks"                 "$p/pushmpc-plex-selftest" "$a/Contents/Frameworks/libmpv.2.dylib" > "$raw" 2>&1; rc=$?
    grep -E '^host: .*(filter:|end of file|tail:)' "$raw" | sed "s/^/  backend=$be: /" | cut -c1-400
    if [ "$rc" != 0 ] || ! grep -q 'end of file reason 0' "$raw"; then
      echo "  backend=$be: exit $rc; the self-test's last raw lines:"; tail -n 25 "$raw" | sed "s/^/  backend=$be:   raw: /" | cut -c1-300
      echo "  backend=$be: the engine log's last lines:"; tail -n 25 "$elog" 2>/dev/null | sed "s/^/  backend=$be:   engine: /" | cut -c1-300
    fi
  done
  echo "engine log (why an engine was not used):"; grep -E 'not used|open:' "$PUSHMPC_ENGINE_LOG" 2>/dev/null | sort | uniq -c | cut -c1-400
  # the real app with the proxy in place: it must start and load the proxy chain
  open -n "$a"; sleep 25
  pid=$(pgrep -x "$exe" | head -1)
  if [ -n "$pid" ]; then
    echo "$n: $exe running (pid $pid) with the proxy:"; lsof -p "$pid" 2>/dev/null | grep -E 'libavfilter|pushmpc|libmpv' | awk '{print $NF}'
    lsof -p "$pid" 2>/dev/null | grep -q 'libavfilter.8-plex.dylib' || echo "::warning::$n: libavfilter.8-plex.dylib not mapped (libmpv may load on first playback)"
  else
    echo "::error::$n: $exe did not stay running with the proxy in place"; fails=$((fails + 1))
    log show --last 2m --predicate 'process == "kernel" OR process == "amfid" OR process == "syspolicyd"' 2>/dev/null | grep -iE "$exe|plex|library validation|code signature" | tail -15
  fi
  ls -d "$HOME/Library/Application Support/"*lex* 2>/dev/null
  # it has to be closed before the uninstall, which closes nobody's player; what it does when it stays, beside what it did alone, says why
  ours=$(app_ends "$exe" "$RUNNER_TEMP/ends-$n-with-ours.txt")
  if said=$(app_verdict "$stock" "$ours"); then echo "$n: $said"; else
    echo "::error::$n: $said"; fails=$((fails + 1)); grep -vE '^ *$' "$RUNNER_TEMP/ends-$n-with-ours.txt" | head -150; fi
  echo "$n: $(app_shut "$exe" "$a")"
  echo "uninstall: $(sh "$p/pushmpc-plex-mac.sh" uninstall --app $n --app-path "$a" --from "$p" --json)"
  after=$(snap)
  [ "$after" = "$before" ] && echo "$n: bundle and mpv.conf restored bit for bit" || { echo "$before"; echo "$after"; echo "::error::$n: bundle or mpv.conf differ after uninstall"; fails=$((fails + 1)); }
  # a Plex update writing its own libavfilter.8.dylib again, and a PushMPC upgrade over an older proxy of ours:
  # install again, then uninstall must give the stock bundle back bit for bit
  for case in plex-update pushmpc-upgrade; do
    fw="$a/Contents/Frameworks"; bk="$HOME/Library/Application Support/PushMPC/plex-native/$n"
    before=$(snap)
    sh "$p/pushmpc-plex-mac.sh" install --app $n --app-path "$a" --from "$p" --no-conf --json > /dev/null
    if [ $case = plex-update ]; then cp "$bk/libavfilter.8.dylib" "$fw/libavfilter.8.dylib"; else printf 'older-proxy' >> "$fw/libavfilter.8.dylib"; fi
    echo "$case install: $(sh "$p/pushmpc-plex-mac.sh" install --app $n --app-path "$a" --from "$p" --no-conf --json | cut -c1-200)"
    for f in "$p"/pushmpc-avfilter-8.*.dylib "$p/libpushmpc_engine.dylib" "$p/libpushmpc_engine_apple.dylib" "$p/libMoltenVK.dylib"; do
      [ -f "$f" ] || continue
      grep -qxF "${f##*/}" "$bk/added.txt" || { echo "::error::$n $case: added.txt lacks ${f##*/}"; fails=$((fails + 1)); }
    done
    sh "$p/pushmpc-plex-mac.sh" uninstall --app $n --app-path "$a" --from "$p" --json > /dev/null
    [ "$(snap)" = "$before" ] && echo "$n $case: bundle bit for bit stock after uninstall" || { echo "::error::$n $case: bundle not stock after uninstall"; fails=$((fails + 1)); }
  done
done
[ "$fails" = 0 ] && echo "plex-macos: all checks passed" || exit 1
