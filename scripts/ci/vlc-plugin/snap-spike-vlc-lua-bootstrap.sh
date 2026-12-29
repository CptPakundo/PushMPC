set -u
sudo snap install vlc >/dev/null || { echo "::warning::snap install failed"; exit 0; }
snap list vlc
c=~/snap/vlc/common; mkdir -p $c/pushmpc && cp art/plugin-linux/libpushmpc_plugin.so $c/pushmpc/
timeout 60 snap run vlc --version >/dev/null 2>&1 || true    # creates ~/snap/vlc/<revision>
rev=$(snap list vlc | awk 'NR==2{print $3}'); lua=~/snap/vlc/$rev/.local/share/vlc/lua/intf
mkdir -p $lua && cp routes/vlc/install/snap/pushmpc_boot.lua $lua/ && ls -la ~/snap/vlc/ $lua
printf 'smoother=4\n' > $c/pushmpc/pushmpc.conf
cp art/clips/clip.mkv $c/clip.mkv
mkdir -p res/snap
run() { # name, then the vlcrc's [core] lines
  name=$1; shift
  printf '[core]\n%s\n' "$@" > $c/vlcrc
  rm -f $c/$name.y4m
  timeout 90 snap run vlc -I dummy --no-audio --play-and-exit -vv --avcodec-hw=none --vout=yuv --yuv-yuv4mpeg2 \
    --yuv-file=$c/$name.y4m $c/clip.mkv > res/snap/$name.log 2>&1 && rc=0 || rc=$?
  frames=$(grep -a -o FRAME $c/$name.y4m 2>/dev/null | wc -l)
  echo "== $name: exit $rc frames=$frames"
  grep -hE "PushMPC|pushmpc|lua|luaintf|postproc|Failed|denied" res/snap/$name.log | sort | uniq -c | head -15
}
run base 'extraintf='
run boot 'extraintf=luaintf' 'lua-intf=pushmpc_boot' 'video-filter=postproc:pushmpc_out'
PUSHMPC_SNAP_BOOT=0 run boot_off 'extraintf=luaintf' 'lua-intf=pushmpc_boot' 'video-filter=postproc:pushmpc_out'
sudo dmesg 2>/dev/null | grep -i 'apparmor="DENIED"' | grep -i vlc | tail -5 || true
b=$(grep -a -o FRAME $c/base.y4m 2>/dev/null | wc -l); x=$(grep -a -o FRAME $c/boot.y4m 2>/dev/null | wc -l)
echo "base $b frames, with the bootstrap $x frames"
[ "$x" -ge $((b * 3)) ] && echo "::notice::Snap VLC runs PushMPC (x$((x / (b > 0 ? b : 1))))" || echo "::warning::Snap bootstrap did not multiply frames"
echo "--- the installer's snap target: install, play with its settings only (Auto from pushmpc.conf -> smoother 4 here), uninstall"
rm -f $c/vlcrc $c/pushmpc/pushmpc.conf ~/snap/vlc/*/.local/share/vlc/lua/intf/pushmpc_boot.lua
sh routes/vlc/install/pushmpc-vlc.sh install --plugin art/plugin-linux/libpushmpc_plugin.so --target snap
printf 'smoother=4\n' > $c/pushmpc/pushmpc.conf
cat $c/vlcrc
timeout 90 snap run vlc -I dummy --no-audio --play-and-exit -vv --vout=yuv --yuv-yuv4mpeg2 --yuv-file=$c/installed.y4m \
  $c/clip.mkv > res/snap/installed.log 2>&1 && rc=0 || rc=$?
i=$(grep -a -o FRAME $c/installed.y4m 2>/dev/null | wc -l)
echo "installed: exit $rc, $i frames"; grep -h "snap boot" res/snap/installed.log || true
sh routes/vlc/install/pushmpc-vlc.sh uninstall --target snap
# the installer created this vlcrc: after uninstall it may be gone (only VLC's defaults were left in it), or stay
# with no active PushMPC key (the rule apple.yml uses; a leading BOM and "[core] # ..." headers handled)
# the BOM as a string (-v bom, index / length; macOS awk did not strip the regex form), a BOM allowed before a
# key too; two canaries prove both on this runner
bom=$(printf '\357\273\277')
active_of() { awk -v bom="$bom" '{ l = $0; if (NR == 1 && bom != "" && index(l, bom) == 1) l = substr(l, length(bom) + 1) } l !~ /^[ \t]*(#|;|\[|$)/ { print l }' "$1"; }
has_pushmpc_key() { grep -qE "^($bom)?(pushmpc-|vout=.*pushmpc|video-filter=.*pushmpc_out|extraintf=.*luaintf|lua-intf=pushmpc_boot)"; }
printf '%s###\n#vout=\n' "$bom" > /tmp/bom-banner; printf '%slua-intf=pushmpc_boot\n' "$bom" > /tmp/bom-key
[ -z "$(active_of /tmp/bom-banner)" ] && active_of /tmp/bom-key | has_pushmpc_key && has_pushmpc_key < /tmp/bom-key \
  || { echo "::error::BOM canaries failed: this runner's awk or grep mishandles a BOM before a vlcrc line"; exit 1; }
if [ -f $c/vlcrc ]; then
  act=$(active_of $c/vlcrc)
  printf '%s\n' "$act" | sed '/^$/d; s/^/  vlcrc after uninstall, active line: /'
  if printf '%s\n' "$act" | has_pushmpc_key; then
    echo "::error::vlcrc still holds PushMPC settings after uninstall (snap)"; exit 1
  fi
  echo "vlcrc kept after uninstall, no PushMPC key in it"
else
  echo "vlcrc removed by uninstall (PushMPC had created it)"
fi
[ "$i" -ge $((b * 3)) ] && echo "::notice::installer snap target: x$((i / (b > 0 ? b : 1)))" || { echo "::error::installer snap target did not run PushMPC"; exit 1; }
