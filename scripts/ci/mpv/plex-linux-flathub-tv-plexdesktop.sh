flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
for id in tv.plex.PlexDesktop tv.plex.PlexHTPC; do
  flatpak install --user -y --noninteractive flathub "$id" > /dev/null 2>&1 && echo "$id: installed $(flatpak info --user "$id" | sed -n 's/^ *Version: //p')" || echo "$id: not installed"
done
for id in tv.plex.PlexDesktop tv.plex.PlexHTPC; do
  flatpak info --user "$id" >/dev/null 2>&1 || continue
  echo "== $id: libmpv / libav* in the app"
  flatpak run --user --command=sh "$id" -c 'find /app -name "libmpv*.so*" -o -name "libavfilter*.so*" -o -name "libavutil*.so*" 2>/dev/null | head -8' || true
  echo "== $id: a 25 s start under Xvfb, then the data folders it made (where mpv.conf goes)"
  timeout 25 xvfb-run -a flatpak run --user "$id" > /dev/null 2>&1 || true
  flatpak kill "$id" 2>/dev/null || true
  (cd "$HOME/.var/app/$id" && find . -maxdepth 3 -type d | grep -v '/cache' | sort | head -30)
done
