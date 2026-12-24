set +e; d="$RUNNER_TEMP/plexlin"; fails=0
for t in "$RUNNER_TEMP"/tar-*; do
  export HOME="$RUNNER_TEMP/home-$(basename "$t")"; mkdir -p "$HOME"
  # the libraries Plex's libmpv needs from its own folders (what Plex.sh / the Snap's launcher sets)
  export LD_LIBRARY_PATH=$(find "$t" -name '*.so*' -type f -printf '%h\n' | sort -u | tr '\n' ':' | sed 's/:$//')
  snap() { (cd "$t" && find . -type f -print0 | sort -z | xargs -0r sha256sum); (cd "$HOME" && find . -type f -print0 | sort -z | xargs -0r sha256sum); }
  before=$(snap)
  out=$(sh routes/mpv/install/pushmpc-plex-linux.sh install --from "$d" --target tarball --tarball-dir "$t" --json); rc=$?; echo "install: $out"
  echo "$out" | grep -q '"state":"installed"' && echo "$out" | grep -q 'selftest: .*x2' && [ "$rc" = 0 ] \
    && echo "$t: vf_pushmpc active through Plex's libmpv" || { echo "::error::$(basename "$t"): install/self-test failed (exit $rc)"; fails=$((fails + 1)); }
  # which route this Plex got: hook (its libmpv runs C plugins) or the static line
  echo "$(basename "$t"): libmpv C plugins: $(grep -q -a mpv_open_cplugin "$(find "$t" -name 'libmpv.so*' | sort | head -1)" && echo yes || echo no); $(echo "$out" | grep -o 'route: [a-z0-9]*' | head -1); $(echo "$out" | grep -o 'C plugin: [a-z ]*' | head -1)"
  cat "$HOME/.local/share/plex/mpv.conf"
  [ -x "$HOME/.local/bin/plex-pushmpc" ] && cat "$HOME/.local/bin/plex-pushmpc" || { echo "::error::no launcher"; fails=$((fails + 1)); }
  echo "status: $(sh routes/mpv/install/pushmpc-plex-linux.sh status --target tarball --tarball-dir "$t" --json)"
  echo "uninstall: $(sh routes/mpv/install/pushmpc-plex-linux.sh uninstall --target tarball --tarball-dir "$t" --json)"
  after=$(snap); [ "$after" = "$before" ] && echo "$t: uninstall restored the folder and HOME exactly" || { diff <(echo "$before") <(echo "$after") | head -20; echo "::error::$(basename "$t"): files differ after uninstall"; fails=$((fails + 1)); }
  # the fallback where a libmpv runs no C plugins: the static 10-bit line (as with RTX Video HDR asked for and
  # NVIDIA's engine installed), self-test, uninstall bit-exact
  out=$(PUSHMPC_TEST_NO_HOOK=1 PUSHMPC_TEST_HDR10=1 sh routes/mpv/install/pushmpc-plex-linux.sh install --from "$d" --target tarball --tarball-dir "$t" --json); rc=$?; echo "install (hdr10): $out"
  if echo "$out" | grep -q 'route: hdr10' && echo "$out" | grep -q 'selftest: .*x2' && [ "$rc" = 0 ] && grep -qF 'vf-append=@pushmpcdepth:lavfi=[format=yuv420p10le]' "$HOME/.local/share/plex/mpv.conf" && grep -q 'source_depth=-1' "$HOME/.local/share/plex/mpv.conf"; then
    echo "$(basename "$t"): the hdr10 fallback line is written and the filter runs"
  else
    echo "::error::$(basename "$t"): the hdr10 fallback route failed (exit $rc)"; fails=$((fails + 1))
  fi
  sh routes/mpv/install/pushmpc-plex-linux.sh uninstall --target tarball --tarball-dir "$t" --json >/dev/null
  after=$(snap); [ "$after" = "$before" ] || { echo "::error::$(basename "$t"): files differ after the hdr10 uninstall"; fails=$((fails + 1)); }
done
[ "$fails" = 0 ] && echo "plex-linux-tarball: all checks passed" || exit 1
