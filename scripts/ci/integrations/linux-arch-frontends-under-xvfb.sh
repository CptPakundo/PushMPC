set -u
export HOME=/tmp/home-fe; mkdir -p $HOME/.config/smplayer
printf '[advanced]\nmplayer_additional_options=\n' > $HOME/.config/smplayer/smplayer.ini
export GSETTINGS_BACKEND=keyfile XDG_RUNTIME_DIR=/tmp/xdg-run; mkdir -p $XDG_RUNTIME_DIR; chmod 700 $XDG_RUNTIME_DIR
useradd -m pmtest 2>/dev/null || true
tar -xzf dist/pushmpc-linux-x86_64-*.tar.gz -C /tmp
sh /tmp/pushmpc-linux-x86_64-*/install.sh --flatpak no | tee /tmp/install-fe.txt
gsettings list-keys io.github.celluloid-player.Celluloid | grep mpv-config || echo "Celluloid schema keys not found"
gsettings get io.github.celluloid-player.Celluloid mpv-config-enable; gsettings get io.github.celluloid-player.Celluloid mpv-config-file
cat $HOME/.config/haruna/custom-commands.conf 2>/dev/null | head -8
grep mplayer_additional_options $HOME/.config/smplayer/smplayer.ini
mkdir -p $HOME/.config/pushmpc; printf 'Smoother=2\n' > $HOME/.config/pushmpc/settings.ini
export QT_QPA_PLATFORM=xcb LIBGL_ALWAYS_SOFTWARE=1 QTWEBENGINE_DISABLE_SANDBOX=1
res=/tmp/frontends.txt; : > $res
for p in celluloid haruna smplayer mpc-qt; do
  command -v $p >/dev/null || { echo "$p: not installed" >> $res; continue; }
  export PUSHMPC_VS_LOG_DIR=/tmp/vslog-$p; mkdir -p $PUSHMPC_VS_LOG_DIR
  timeout 40 dbus-run-session -- xvfb-run -a -s '-screen 0 1280x720x24' $p /tmp/clip.mp4 > /tmp/$p.out 2>&1 &
  pid=$!
  for i in $(seq 1 35); do sleep 1; grep -qs 'backend: ' $PUSHMPC_VS_LOG_DIR/*.log && break; done
  kill $pid 2>/dev/null || true; pkill -f "$p /tmp/clip.mp4" 2>/dev/null || true; pkill mpv 2>/dev/null || true; sleep 1
  if grep -qs 'backend: ' $PUSHMPC_VS_LOG_DIR/*.log; then echo "$p: PLUGIN RAN ($(grep -h -m1 'portable: output' $PUSHMPC_VS_LOG_DIR/*.log))" >> $res
  else echo "$p: no plugin log; last output: $(tail -n 3 /tmp/$p.out | tr '\n' ' ')" >> $res; fi
done
cat $res
echo "::notice title=Linux frontends under Xvfb::$(tr '\n' ' ' < $res)"
rm -r $HOME/.config/pushmpc
sh $HOME/.local/share/pushmpc/install.sh uninstall
{ echo '## linux-arch'; echo; echo '```'; cat /tmp/versions.txt; echo "mpv encode: ${ARCH_FRAMES:-}"; cat $res; echo '```'; } >> "$GITHUB_STEP_SUMMARY"
