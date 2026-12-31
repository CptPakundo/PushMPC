/bin/bash --version | head -n 1
bad=0
for f in routes/mpv/install/pushmpc-apps-mac.sh routes/mpv/install/pushmpc-mac-players.sh routes/mpv/install/pushmpc-plex-mac.sh \
         routes/mpv/install/test-apps-mac.sh routes/mpv/install/test-plex-mac.sh routes/mpv/plex-mac/*.sh scripts/pushmpc-capture.sh scripts/pm_files.sh scripts/nvidia-vfx-fetch.sh routes/kodi/install/install.sh integrations/mpv/mpv-integration.sh \
         integrations/linux/setup.sh integrations/linux/parts.sh app/components/*.sh; do
  [ -f "$f" ] || continue
  /bin/sh -n "$f" && /bin/bash -n "$f" || { echo "::error file=$f::does not parse with macOS's /bin/sh or /bin/bash (bash 3.2)"; bad=1; }
done
exit $bad
