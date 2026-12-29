set +e; d="$RUNNER_TEMP/plexlin"; fails=0; tested=0
for id in tv.plex.PlexDesktop tv.plex.PlexHTPC; do
  flatpak info --user "$id" >/dev/null 2>&1 || continue
  tested=$((tested + 1))
  n=$( [ "$id" = tv.plex.PlexDesktop ] && echo desktop || echo htpc )
  snap() { (cd "$HOME/.var/app" && find "$id" \( -path '*/cache' -o -path '*/Plex Media Server' -o -path '*/Logs' -o -path '*/.local/state' -o -path '*/.ld.so' \) -prune -o -type f -print0 | sort -z | xargs -0r sha256sum); flatpak override --user --show "$id" 2>/dev/null; }
  before=$(snap)
  out=$(sh routes/mpv/install/pushmpc-plex-linux.sh install --from "$d" --target "$n" --json); rc=$?; echo "install: $out"
  echo "$out" | grep -q '"state":"installed"' && echo "$out" | grep -q 'selftest: .*x2' && [ "$rc" = 0 ] \
    && echo "$id: vf_pushmpc active through Plex's libmpv" || { echo "::error::$id: install/self-test failed (exit $rc)"; fails=$((fails + 1)); }
  flatpak override --user --show "$id"
  echo "status: $(sh routes/mpv/install/pushmpc-plex-linux.sh status --target "$n" --json)"
  echo "uninstall: $(sh routes/mpv/install/pushmpc-plex-linux.sh uninstall --target "$n" --json)"
  after=$(snap); [ "$after" = "$before" ] && echo "$id: uninstall restored the files and overrides exactly" || { diff <(echo "$before") <(echo "$after") | head -20; echo "::error::$id: files or overrides differ after uninstall"; fails=$((fails + 1)); }
done
[ "$tested" -gt 0 ] || { echo "::error::no Plex Flatpak installed"; exit 1; }
[ "$fails" = 0 ] && echo "plex-linux: all checks passed" || exit 1
