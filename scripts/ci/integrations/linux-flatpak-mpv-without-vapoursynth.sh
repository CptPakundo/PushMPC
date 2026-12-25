set -eu
export HOME=/tmp/home-novs; mkdir -p $HOME/vs; unset XDG_CONFIG_HOME XDG_DATA_HOME
cp integrations/mpv/pushmpc.lua routes/vapoursynth/scripts/pushmpc.vpy $HOME/vs/
sh integrations/mpv/mpv-integration.sh install --script $HOME/vs/pushmpc.vpy
cat $HOME/.config/mpv/mpv.conf
rc=0; mpv /tmp/clip.mp4 --vo=null --ao=null --length=2 > /tmp/novs.txt 2>&1 || rc=$?
tail -n 8 /tmp/novs.txt
echo "::notice title=mpv without VapourSynth + PushMPC block::exit $rc; $(grep -i 'pushmpc' /tmp/novs.txt | head -2 | tr '\n' ' ')"
[ "$rc" = 0 ] || { echo "::error::mpv without VapourSynth stopped playing with the PushMPC block"; exit 1; }
grep -q "PushMPC's filter could not start" /tmp/novs.txt || { echo "::error::pushmpc.lua did not report the soft failure"; exit 1; }
# the old vf= line on the same mpv, for the record: it refuses to play
rc2=0; mpv /tmp/clip.mp4 --vo=null --ao=null --length=2 --no-config "--vf-append=@pushmpc:vapoursynth=file=[$HOME/vs/pushmpc.vpy]" > /tmp/novs-vf.txt 2>&1 || rc2=$?
echo "::notice title=same mpv with a vf= line::exit $rc2 (non-zero = playback refused)"
sh integrations/mpv/mpv-integration.sh uninstall
