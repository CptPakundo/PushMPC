sudo snap install plex-desktop >/dev/null
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user -y --noninteractive flathub com.stremio.Stremio org.jellyfin.JellyfinDesktop >/dev/null
# left out: what the sandboxes write for themselves the first time an app runs in them (the install's self-test
# is that first run): Flatpak's ld.so cache, Snap's per-revision home (.config/fontconfig, user-dirs, .last_revision)
# and its .cache files (run 45951788669). PushMPC writes none of these names; its own files stay compared.
sums() { (cd "$HOME" && find snap .var .local/share/flatpak/overrides .config -type f 2>/dev/null \
  | grep -v -e '/cache/' -e '\.lock$' -e '^\.var/app/[^/]*/\.ld\.so/' -e '/\.cache/' -e '/\.config/fontconfig/' \
          -e '/\.config/user-dirs\.' -e '^snap/[^/]*/[^/]*/\.last_revision$' \
  | LC_ALL=C sort | while IFS= read -r f; do printf '%s %s\n' "$(cksum < "$f")" "$f"; done); }
sums > /tmp/before.txt
I="sh routes/mpv/install/pushmpc-apps-linux.sh"
$I install --from "$RUNNER_TEMP/from" --kit "$RUNNER_TEMP/kit" --json 2> /tmp/install.log | tee /tmp/install.json; cat /tmp/install.log
bad=0
for t in plex-snap stremio-flatpak jellyfin-desktop-flatpak; do
  if grep "\"target\":\"$t\"" /tmp/install.json | grep -q '"state":"installed".*x2'; then echo "ok: $t"; else echo "::error::$t not installed with x2"; bad=1; fi
done
$I status --json
$I uninstall --json
sums > /tmp/after.txt
if diff /tmp/before.txt /tmp/after.txt; then echo "ok: uninstall left every file as it was"; else echo "::error::uninstall left differences"; bad=1; fi
exit $bad
