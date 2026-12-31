# no command ends the step on its own (the runner's sh -e); every check reports through fail() and the exit code
set +e; set -u
bad=0; fail() { echo "::error title=mpv colour::$*"; bad=1; }
export HOME=/tmp/home-colour; mkdir -p $HOME/.config/mpv
tar -xzf dist/pushmpc-linux-x86_64-*.tar.gz -C /tmp
sh /tmp/pushmpc-linux-x86_64-*/install.sh --flatpak no > /tmp/install-colour.txt 2>&1 || { tail -8 /tmp/install-colour.txt; fail "install.sh failed"; exit 1; }
mkdir -p $HOME/.config/pushmpc; printf 'Smoother=2\n' > $HOME/.config/pushmpc/settings.ini
# the _MP_IMAGE layout pushmpc.MpvColour relies on (routes/vapoursynth/src/mp_params.h), from this runner's libplacebo headers
pacman -S --noconfirm --needed gcc > /dev/null 2>&1
cat > /tmp/pl_layout.c <<'EOF'
#include <stdio.h>
#include <stddef.h>
#include <stdbool.h>
#include <libplacebo/colorspace.h>
struct params { int imgfmt; const char *name; int hw; int w, h; int p_w, p_h; bool fw; struct pl_color_space color; struct pl_color_repr repr; enum pl_color_primaries po; enum pl_color_transfer to; enum pl_color_system so; int light; enum pl_chroma_location chroma; };
struct image { int w, h; struct params params; };
int main(void) {
    size_t a = offsetof(struct image, params) + offsetof(struct params, w), ps = sizeof(void *);
    size_t sys = offsetof(struct image, params) + offsetof(struct params, repr), want = (a + 176 + ps - 1) / ps * ps;
    size_t pr = offsetof(struct image, params.color.primaries) - a, tr = offsetof(struct image, params.color.transfer) - a;
    size_t lv = offsetof(struct image, params.repr.levels) - sys;
    /* what the output writer (mp_params.h PatchMpImage) touches: hdr, repr.dovi, the *_orig trio, light */
    size_t r = (24 + ps + ps - 1) / ps * ps, dovi = offsetof(struct image, params.repr.dovi) - sys, orig = offsetof(struct image, params.po) - sys;
    size_t light = offsetof(struct image, params.light) - sys, hdr = offsetof(struct image, params.color.hdr) - a, maxl = offsetof(struct pl_hdr_metadata, max_luma);
    size_t cl = offsetof(struct image, params.chroma) - sys;
    int wok = dovi == (24 + ps - 1) / ps * ps && orig == r && light == r + 12 && cl == r + 16 && hdr == 28 && sizeof(struct pl_hdr_metadata) == 148 && maxl == 36
              && PL_CHROMA_LEFT == 1 && PL_CHROMA_CENTER == 2 && PL_CHROMA_BOTTOM_CENTER == 6 && PL_COLOR_TRC_GAMMA22 == 6;
    printf("writer: hdr +%zu size %zu max_luma +%zu (want 28 148 36), dovi sys+%zu, *_orig sys+%zu (want %zu), light sys+%zu, chroma location sys+%zu (want light + 4), PL_CHROMA_CENTER %d (want 2), GAMMA22 %d (want 6): %s\n",
           hdr, sizeof(struct pl_hdr_metadata), maxl, dovi, orig, r, light, cl, PL_CHROMA_CENTER, PL_COLOR_TRC_GAMMA22, wok ? "ok" : "MISMATCH");
    int ok = pr == 20 && tr == 24 && sys == want && lv == 4 && PL_COLOR_TRC_PQ == 12 && PL_COLOR_TRC_HLG == 13 && PL_COLOR_PRIM_BT_2020 == 6
             && PL_COLOR_PRIM_BT_709 == 3 && PL_COLOR_TRC_BT_1886 == 1 && PL_COLOR_SYSTEM_BT_2020_NC == 4 && PL_COLOR_LEVELS_LIMITED == 1 && PL_COLOR_LEVELS_FULL == 2;
    printf("libplacebo %d layout: primaries +%zu transfer +%zu (want 20 24), repr.sys at %zu (want %zu), levels +%zu (want 4); enums PQ %d HLG %d BT_2020 %d BT_709 %d BT_1886 %d BT_2020_NC %d LIMITED %d FULL %d (want 12 13 6 3 1 4 1 2): %s\n",
           PL_API_VER, pr, tr, sys, want, lv, PL_COLOR_TRC_PQ, PL_COLOR_TRC_HLG, PL_COLOR_PRIM_BT_2020, PL_COLOR_PRIM_BT_709,
           PL_COLOR_TRC_BT_1886, PL_COLOR_SYSTEM_BT_2020_NC, PL_COLOR_LEVELS_LIMITED, PL_COLOR_LEVELS_FULL, ok ? "ok" : "MISMATCH");
    return ok && wok ? 0 : 1;
}
EOF
gcc -o /tmp/pl_layout /tmp/pl_layout.c 2>&1 | head -5
lay=$(/tmp/pl_layout 2>&1); lrc=$?; echo "$lay"; echo "::notice title=libplacebo layout::$lay"
[ $lrc = 0 ] || fail "the _MP_IMAGE layout or the enum values differ from routes/vapoursynth/src/mp_params.h ($lay)"
mk() {   # mk <name> <size> <pix_fmt> <primaries> <trc> <matrix>: 1 s at 24 fps, colour in the bitstream (VUI) when x264 / x265 exist
  local n=$1 sz=$2 pf=$3 pr=$4 tr=$5 mx=$6 c
  local col="-color_primaries $pr -color_trc $tr -colorspace $mx -color_range tv"
  for c in "-c:v libx265 -preset ultrafast -x265-params log-level=error:colorprim=$pr:transfer=$tr:colormatrix=$mx" "-c:v libx264 -preset ultrafast" "-c:v ffv1"; do
    case "$pf:$c" in *p10le:*libx264*) continue;; esac
    ffmpeg -v error -y -f lavfi -i testsrc2=size=$sz:rate=24:duration=1 -pix_fmt $pf $col $c /tmp/colour-$n.mkv && return 0
  done
  return 1
}
nframes() { ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$1" 2>/dev/null; }
# mpv's debug log and the plugin's log of a run, for one that failed
dump() {
  echo "--- $1: mpv log (vf commands, decoder format, vapoursynth, PushMPC)"
  grep -n -E 'Run command: vf|Decoder format|vapoursynth|Frame requested during init|PushMPC|Disabling filter|Playing:' "$2" 2>/dev/null | cut -c1-300 | head -30
  echo "--- $1: plugin log"; cat "$3"/*.log 2>/dev/null | cut -c1-300 | head -24
}
# play <id> <mode> <extra mpv options> <files...>: sets L (mpv log), V (plugin log folder), out (encode frames)
play() {
  id=$1 mode=$2 xo=$3; shift 3
  L=/tmp/colour-mpv-$id.log; V=/tmp/vslog-colour-$id; export PUSHMPC_VS_LOG_DIR=$V; rm -rf $V; rm -f /tmp/colour-out.mkv $L
  if [ $mode = encode ]; then
    timeout 300 mpv --include=$HOME/.config/mpv/mpv.conf $xo --no-audio --msg-level=all=debug --log-file=$L --o=/tmp/colour-out.mkv --of=matroska --ovc=ffv1 "$@" > /dev/null 2>&1
    out=$(nframes /tmp/colour-out.mkv)
  else
    timeout 300 mpv $xo --no-audio --msg-level=all=debug --vo=null --framedrop=no --log-file=$L "$@" > /dev/null 2>&1
    out=-
  fi
}
sum=/tmp/colour-summary.txt; : > $sum
early_ok=0; early_n=0; late_ok=0; late_n=0
for spec in "hdr10 1920x1080 yuv420p10le bt2020 smpte2084 bt2020nc 16" "hlg 1920x1080 yuv420p10le bt2020 arib-std-b67 bt2020nc 18" \
            "uhdsdr 3840x2160 yuv420p10le bt709 bt709 bt709 1" "sdr8 1920x1080 yuv420p bt709 bt709 bt709 1"; do
  set -- $spec; n=$1; et=$7
  case " ${COLOUR_CLIPS:-hdr10 hlg uhdsdr sdr8} " in *" $n "*) ;; *) continue;; esac
  mk $n $2 $3 $4 $5 $6 || { fail "clip $n: ffmpeg could not make it"; continue; }
  f=/tmp/colour-$n.mkv; src=$(nframes $f)
  rm -f /tmp/colour-ctl.mkv; timeout 120 mpv --no-config --no-audio --o=/tmp/colour-ctl.mkv --of=matroska --ovc=ffv1 $f > /dev/null 2>&1
  ctl=$(nframes /tmp/colour-ctl.mkv)
  echo "clip $n: $(ffprobe -v error -select_streams v:0 -show_entries stream=width,height,pix_fmt,color_primaries,color_transfer,color_space -of compact=p=0 $f); source ${src:-?} frames, mpv alone ${ctl:-?}"
  for pth in early late; do
    xo=; [ $pth = late ] && xo=--script-opts-append=pushmpc-early=no
    for mode in encode play; do for r in 1 2; do
      play $n-$pth-$mode-$r $mode "$xo" $f
      got=$(cat $V/*.log 2>/dev/null | grep -o 'colour arguments: matrix [0-9-]* transfer [0-9-]*' | head -1 | grep -o '[0-9-]*$')
      inst=$(grep -ho 'instance closed after [0-9]*' $V/*.log 2>/dev/null | head -1 | grep -o '[0-9]*$')
      if [ $mode = encode ]; then want=$(( ${ctl:-0} * 2 )); have=${out:-0}; else want=$(( ${src:-0} * 2 )); have=${inst:-0}; fi
      adds=$(grep -c 'Run command: vf.*append' $L 2>/dev/null)
      la=$(grep -n -m1 'Run command: vf.*append' $L 2>/dev/null | cut -d: -f1); ld=$(grep -n -m1 'Decoder format' $L 2>/dev/null | cut -d: -f1)
      ff=$(cat $V/*.log 2>/dev/null | grep -o "colour from mpv's first-frame params: matrix [0-9-]* transfer [0-9-]*" | head -1 | grep -o '[0-9-]*$')
      reads=$(cat $V/*.log 2>/dev/null | grep -c "colour from mpv's first-frame params: matrix")
      fr=$(grep -c 'Frame requested during init' $L 2>/dev/null)
      tv=FAIL; [ "${got:-x}" = "$et" ] && tv=ok
      fv=FAIL; [ "$have" = "$want" ] && fv=ok
      line="$n $pth $mode#$r: transfer ${got:-none} (want $et) $tv, frames $have (want $want) $fv"
      if [ $pth = early ]; then
        early_n=$((early_n + 1))
        ev=FAIL; [ "${ff:-x}" = "$et" ] && [ "${adds:-0}" = 1 ] && [ -n "$la" ] && [ -n "$ld" ] && [ "$la" -lt "$ld" ] && [ "${fr:-0}" -le "${reads:-0}" ] && ev=ok
        line="$line, frame-0 read ${ff:-none}, vf appends ${adds:-0} (line ${la:-?}, decoder format ${ld:-?}), init warnings ${fr:-0} for ${reads:-0} reads $ev"
        if [ $tv = ok ] && [ $fv = ok ] && [ $ev = ok ]; then early_ok=$((early_ok + 1)); else fail "$line"; dump $n-$pth-$mode-$r $L $V; fi
      else
        late_n=$((late_n + 1))
        if [ $tv = ok ]; then late_ok=$((late_ok + 1)); else fail "$line"; dump $n-$pth-$mode-$r $L $V; fi
      fi
      echo "$line" | tee -a $sum
    done; done
  done
done
# switched off it stays off until it is switched on (vf toggle, vf remove, pushmpc-enable=no), and a player that writes the list itself gets it back
for early in yes no; do HOST=1 sh routes/mpv/tests/run-off.sh /tmp/off "vs-early-$early" mpv --script-opts-append=pushmpc-early=$early || fail "switched off in mpv (early=$early)"; done
# the plugin's read made to fail: pushmpc.lua adds the filter again with mpv's colour (encode too)
for mode in encode play; do
  [ -f /tmp/colour-hdr10.mkv ] || break
  export PUSHMPC_MPV_COLOUR_FAIL=1; play forced-$mode $mode "" /tmp/colour-hdr10.mkv; unset PUSHMPC_MPV_COLOUR_FAIL
  re=$(grep -c "frame 0's colour not read" $L 2>/dev/null); a16=$(cat $V/*.log 2>/dev/null | grep -c 'colour arguments: matrix [0-9-]* transfer 16')
  line="forced read failure, $mode: re-add lines ${re:-0}, instances with transfer 16 ${a16:-0}"
  if [ "${re:-0}" -ge 1 ] && [ "${a16:-0}" -ge 1 ]; then line="$line ok"; else line="$line FAIL"; fail "$line"; dump forced-$mode $L $V; fi
  echo "$line" | tee -a $sum
done
# two files in one mpv (a playlist): the second opens with its own colour; and its own file number
# (routes/vapoursynth/src/player_file.h: pushmpc.lua writes it in mpv's on_preloaded hook, every pushmpc.Enhance instance
# reads it): every instance of the first file one number, of the second a higher one. seek: playback once more
# with a seek inside each file (routes/mpv/tests/files.lua; mpv reloads the script), judged on the numbers only:
# the seek's instance must read its file's number again (each number at least twice)
fnum() {   # fnum <least>: "ok" when the plugin's instances read one number >= least times, then a higher one >= least times
  cat $V/*.log 2>/dev/null | grep -o 'player file [0-9]*' | grep -o '[0-9]*$' | tr '\n' ' ' | awk -v m=$1 '{ d = 0; ok = 1
    for (i = 1; i <= NF; i++) { if (i == 1 || $i != p) { if (i > 1 && $i + 0 < p + 0) ok = 0; d++; c[d] = 0 } c[d]++; p = $i }
    if (d != 2 || c[1] < m || c[2] < m) ok = 0; print (ok ? "ok" : "bad") }'
}
for mode in encode play seek; do
  [ -f /tmp/colour-hdr10.mkv ] && [ -f /tmp/colour-sdr8.mkv ] || break
  if [ $mode = seek ]; then play twofile-seek play --script=routes/mpv/tests/files.lua /tmp/colour-hdr10.mkv /tmp/colour-sdr8.mkv
  else play twofile-$mode $mode "" /tmp/colour-hdr10.mkv /tmp/colour-sdr8.mkv; fi
  seq=$(cat $V/*.log 2>/dev/null | grep -o 'colour arguments: matrix [0-9-]* transfer [0-9-]*' | grep -o '[0-9-]*$' | tr '\n' ' ')
  fseq=$(cat $V/*.log 2>/dev/null | grep -o 'player file [0-9]*' | grep -o '[0-9]*$' | tr '\n' ' ')
  least=1; [ $mode = seek ] && least=2
  fok=$(fnum $least); seeks=$(grep -c 'pushmpc-ci files: seek in' $L 2>/dev/null)
  good=1
  if [ $mode = seek ]; then
    line="two files (hdr10 then sdr8), a seek in each: file numbers in order: ${fseq:-none} (each at least twice, the second higher); seeks ${seeks:-0} (want 2)"
    [ "${seeks:-0}" = 2 ] || good=0
  else
    line="two files (hdr10 then sdr8), $mode: transfers in order: ${seq:-none}; file numbers in order: ${fseq:-none} (one, then a higher one)"
    case " $seq " in *" 16 1 "*) ;; *) good=0;; esac
  fi
  [ "$fok" = ok ] || good=0
  if [ $good = 1 ]; then line="$line ok"; else line="$line FAIL"; fail "$line"; dump twofile-$mode $L $V; fi
  echo "$line" | tee -a $sum
done
# the output's colour as mpv takes it ("[vf] [out]"): mpv reads it only from _MP_IMAGE, which a colour-changing
# route rewrites (vsplugin mp_out.h). Portable never changes the colour, so PUSHMPC_TEST_OUT_COLOUR tags its
# output as the Windows tone map to SDR does (gamma 2.2 BT.709, centre-sited chroma: mpv "mpeg1/jpeg") and as
# RTX Video HDR would (PQ BT.2020, the source's siting kept: not judged); mpv must show exactly that
for spec in "hlg 4,1,1,1,1 bt.709/bt.709/gamma2.2/limited mpeg1/jpeg" "sdr8 16,9,9,1 bt.2020-ncl/bt.2020/pq/limited any"; do
  set -- $spec; c=$1; tc=$2; wo=$3; wcl=$4
  [ -f /tmp/colour-$c.mkv ] || { fail "output colour: clip $c missing"; continue; }
  export PUSHMPC_TEST_OUT_COLOUR=$tc; play outcolour-$c play "" /tmp/colour-$c.mkv; unset PUSHMPC_TEST_OUT_COLOUR
  ol=$(grep '\[vf\] \[out\]' $L 2>/dev/null | tail -1)
  o=$(printf '%s' "$ol" | grep -o ' [a-z0-9.-]*/[a-z0-9.-]*/[a-z0-9.-]*/[a-z]*/[a-z0-9_-]*' | head -1 | tr -d ' ')
  ocl=$(printf '%s' "$ol" | grep -o 'CL=[^ ]*' | head -1 | sed 's/^CL=//')
  line="output colour ($c tagged $tc): mpv's [vf] [out] ${o:-none} CL=${ocl:-none} (want $wo/... CL=$wcl)"
  case "$o" in "$wo"/*) { [ "$wcl" = any ] || [ "$ocl" = "$wcl" ]; } && line="$line ok" || { line="$line FAIL"; fail "$line"; dump outcolour-$c $L $V; };; *) line="$line FAIL"; fail "$line"; dump outcolour-$c $L $V; grep '\[vf\] \[' $L | tail -4;; esac
  echo "$line" | tee -a $sum
done
v="early add: $early_ok of $early_n runs with frame 0's transfer, every frame, one add before decoding; late add: $late_ok of $late_n runs with the clip's transfer (frames: $(grep ' late ' $sum | grep -o 'frames [0-9]* (want [0-9]*)' | sed 's/frames \([0-9]*\) (want \([0-9]*\))/\1\/\2/' | tr '\n' ' '))"
echo "$v" | tee -a $sum; echo "::notice title=mpv colour::$v"
[ "$early_n" -gt 0 ] && [ "$early_ok" = "$early_n" ] && [ "$late_ok" = "$late_n" ] || fail "$v"
{ echo '## mpv colour and first frame (Arch, portable)'; echo; echo '```'; cat $sum; echo '```'; } >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
rm -r $HOME/.config/pushmpc; sh $HOME/.local/share/pushmpc/install.sh uninstall > /dev/null 2>&1
exit $bad
