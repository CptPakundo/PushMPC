set -u
snap list vlc >/dev/null 2>&1 || { echo "::warning::no snap VLC"; exit 0; }
sudo modprobe vgem 2>/dev/null || { sudo apt-get -qq install -y "linux-modules-extra-$(uname -r)" >/dev/null 2>&1; sudo modprobe vgem; } || true
sudo modprobe udmabuf 2>/dev/null || true
# the snap's device cgroup (opengl interface) takes render nodes udev has tagged
sudo udevadm trigger --subsystem-match=drm --action=change; sudo udevadm settle || true
sudo chmod 666 /dev/dri/renderD* /dev/udmabuf 2>/dev/null; ls -l /dev/dri /dev/udmabuf 2>&1
echo "--- the snap's hardware decoders and GL converters"
find /snap/vlc/current/ \( -name '*vaapi*' -o -name '*vdpau*' -o -name 'libglconv*' \) 2>/dev/null | sed 's|.*/||' | sort | tr '\n' ' '; echo
echo "--- what the launch chain does with the drivers' variables"
LIBVA_DRIVERS_PATH=/pm-test VDPAU_DRIVER_PATH=/pm-test timeout 60 snap run --shell vlc -c 'env | grep -E "^(LIBVA|VDPAU)"' || true
c=~/snap/vlc/common; mkdir -p $c/pmnull $c/pushmpc res/snap
gcc -std=gnu11 -O2 -fPIC -shared -o $c/pmnull/pmnull_drv_video.so routes/vlc/tests/fakehw/pmnull_drv_video.c -lpthread
gcc -std=gnu11 -O2 -fPIC -shared -o $c/pmnull/libvdpau_pmnull.so.1 routes/vlc/tests/fakehw/pmnull_vdpau.c -lpthread
# PushMPC through the Lua bootstrap again (the installer test above removed it)
cp art/plugin-linux/libpushmpc_plugin.so $c/pushmpc/
rev=$(snap list vlc | awk 'NR==2{print $3}'); lua=~/snap/vlc/$rev/.local/share/vlc/lua/intf
mkdir -p $lua && cp routes/vlc/install/snap/pushmpc_boot.lua $lua/
printf 'smoother=4\n' > $c/pushmpc/pushmpc.conf
printf '[core]\nextraintf=luaintf\nlua-intf=pushmpc_boot\nvideo-filter=postproc:pushmpc_out\n' > $c/vlcrc
cp art/clips/hwclip.mkv $c/hwclip.mkv
S=$(sed -n 's/nb_read_frames=//p' art/clips/hwclip.txt)
Xvfb :99 -ac -screen 0 1280x720x24 >/dev/null 2>&1 &
sleep 2
bad=0
case_hw() { # name hw expect mult env...
  name=$1; hw=$2; expect=$3; mult=$4; shift 4
  rm -f $c/$name.y4m
  env "$@" timeout 90 snap run vlc -I dummy --no-audio --play-and-exit -vv --avcodec-hw=$hw --vout=yuv --yuv-yuv4mpeg2 \
    --yuv-file=$c/$name.y4m $c/hwclip.mkv > res/snap/$name.log 2>&1 && rc=0 || rc=$?
  echo "== $name: exit $rc"
  grep -hE "for hardware decoding|PushMPC|snap boot|hw decoder|Failed" res/snap/$name.log | sort | uniq -c | head -10
  [ -s $c/$name.y4m ] && python3 routes/vlc/tests/y4mcx.py $c/$name.y4m res/snap/$name.csv
  python3 routes/vlc/tests/hwcheck.py $name res/snap/$name.csv res/snap/$name.log --expect $expect --mult $mult --src-frames $S || bad=1
}
VA="LIBVA_DRIVERS_PATH=$c/pmnull LIBVA_DRIVER_NAME=pmnull"
# shellcheck disable=SC2086
case_hw snap_va_base   vaapi_drm base 1 $VA PUSHMPC_SNAP_BOOT=0
case_hw snap_va_x4     vaapi_drm hw   4 $VA
case_hw snap_va_broken vaapi_drm pass 4 $VA PMNULL_BROKEN=1
VD="DISPLAY=:99 VDPAU_DRIVER=pmnull PUSHMPC_TEST_VDPAU_DRIVER_PATH=$c/pmnull"
case_hw snap_vdp_x4    vdpau     hw   4 $VD
rm -f $c/vlcrc $c/pushmpc/pushmpc.conf $lua/pushmpc_boot.lua
exit $bad
