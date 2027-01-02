#!/bin/sh
# pushmpc-vlc-test.sh: pushmpc-vlc.sh's vlcrc handling on synthetic files, no VLC needed (POSIX sh: run it under dash
# and bash). Each case: a user's vlcrc before install (or none), install, then VLC rewrites the file as VLC does (a
# UTF-8 BOM, "[section] # description" headers, every unset option a commented default) and the user may change it,
# then uninstall; the case checks the keys the user had and that no PushMPC key is left.
# Exit 0 when every case passes.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fails=0
PUSHMPC_VLC_LIB=1
. "$here/pushmpc-vlc.sh"
set +e

# vlc_rewrite <file>: the file as VLC writes it back: BOM + banner, each section header with a comment, its keys, and
# a commented default for every option it names in $VLC_DEFAULTS that is not set
vlc_rewrite() {
  { printf '\357\273\277###\n### vlc 3.0.24\n###\n\n'
    awk 'BEGIN { sec = "" } /^\[[^]]*\]/ { name = $0; sub(/^\[/, "", name); sub(/\].*$/, "", name); print "[" name "] # " name " module"; next } { print }' "$1"
    printf '\n[auhal] # HAL AudioUnit output\n#auhal-volume=256\nauhal-audio-device=0\n'
  } > "$1.vlc" && mv "$1.vlc" "$1"
}
# check <name> <section> <key> <want: a value, or "-" for no active key>
check() {
  got=$(vlcrc_get "$RC" "$2" "$3"); has=0; vlcrc_has "$RC" "$2" "$3" && has=1
  if [ "$4" = - ]; then
    if [ "$has" = 0 ]; then echo "ok   $1: [$2] $3 absent"; else echo "FAIL $1: [$2] $3=$got (want absent)"; fails=$((fails + 1)); fi
  elif [ "$has" = 1 ] && [ "$got" = "$4" ]; then echo "ok   $1: [$2] $3=$got"
  else echo "FAIL $1: [$2] $3=$got (has $has; want $4)"; fails=$((fails + 1)); fi
}
no_pushmpc_keys() {
  if [ -f "$RC" ] && vlcrc_active "$RC" | grep -qE '^pushmpc-|^vout=.*pushmpc|^video-filter=.*pushmpc_out|^sub-source=.*pushmpc_status'; then
    echo "FAIL $1: PushMPC keys left: $(vlcrc_active "$RC" | grep -E 'pushmpc' | tr '\n' ' ')"; fails=$((fails + 1))
  else echo "ok   $1: no PushMPC key left"; fi
}
# run_case <name> <target> <pre-install vlcrc content, or "none"> <after-install edit: a shell snippet, or ":">
run_case() {
  name=$1; tgt=$2; pre=$3; edit=$4
  HOME="$work/$name"; XDG_CONFIG_HOME="$HOME/.config"; export HOME XDG_CONFIG_HOME
  mkdir -p "$HOME/plug"; : > "$HOME/plug/libpushmpc_plugin.so"; : > "$HOME/plug/libpushmpc_macosx_plugin.dylib"
  PLUGIN="$HOME/plug/libpushmpc_plugin.so"
  paths_for "$tgt"
  if [ "$pre" != none ]; then mkdir -p "$(dirname "$RC")"; printf '%s\n' "$pre" > "$RC"; fi
  ( install_one "$tgt" ) > /dev/null 2>&1 || { echo "FAIL $name: install"; fails=$((fails + 1)); return; }
  installed=$(vlcrc_get "$RC" core sub-source)
  vlc_rewrite "$RC"
  eval "$edit"
  ( uninstall_one "$tgt" ) > "$work/$name.out" 2>&1 || { echo "FAIL $name: uninstall"; cat "$work/$name.out"; fails=$((fails + 1)); return; }
}

# 1. the user had video-filter=postproc (VLC's own post-processing): it stays
run_case postproc native '[core]
video-filter=postproc' :
check postproc core video-filter postproc; no_pushmpc_keys postproc
# 2. the user had x:postproc
run_case xpostproc native '[core]
video-filter=sharpen:postproc
sub-source=marq' '( install_one native ) > /dev/null 2>&1'
[ "$installed" = marq:pushmpc_status ] && echo "ok   xpostproc: the status text after the user's own sub source" || { echo "FAIL xpostproc: sub-source=$installed"; fails=$((fails + 1)); }
check xpostproc core video-filter sharpen:postproc; check xpostproc core sub-source marq; no_pushmpc_keys xpostproc
# 3. no video-filter before: the key goes
run_case nofilter native '[core]
fullscreen=1' :
check nofilter core video-filter -; check nofilter core sub-source -; check nofilter core fullscreen 1; no_pushmpc_keys nofilter
# 4. the user added a filter after install: it stays, PushMPC's go
run_case added native '[core]
video-filter=sharpen
sub-source=marq' 'vlcrc_set "$RC" core video-filter "$(vlcrc_get "$RC" core video-filter):gradfun"; vlcrc_set "$RC" core sub-source "$(vlcrc_get "$RC" core sub-source):logo"'
check added core video-filter sharpen:gradfun; check added core sub-source marq:logo; no_pushmpc_keys added
# 5. no vlcrc before; VLC wrote its own setting since: the file stays with it, no PushMPC key
run_case novlcrc native none :
check novlcrc core video-filter -; check novlcrc auhal auhal-audio-device 0; no_pushmpc_keys novlcrc
# 6. a macOS user with their own vout and video-filter=postproc
run_case macvout macos '[core]
vout=caopengllayer
video-filter=postproc' :
check macvout core vout caopengllayer; check macvout core video-filter postproc; no_pushmpc_keys macvout
# 7. macOS, no vout before: PushMPC's output is taken out
run_case macnovout macos '[core]
fullscreen=1' :
check macnovout core vout -; no_pushmpc_keys macnovout
# 8. Linux: the user's avcodec-hw comes back
run_case hw native '[avcodec]
avcodec-hw=vaapi_drm' :
check hw avcodec avcodec-hw vaapi_drm; no_pushmpc_keys hw
# 8b. Linux: the user chose avcodec-hw after install (PushMPC had left "none"): their choice stays
run_case hwuser native '[avcodec]
avcodec-hw=vaapi_drm' 'vlcrc_set "$RC" avcodec avcodec-hw vdpau_avcodec'
check hwuser avcodec avcodec-hw vdpau_avcodec; no_pushmpc_keys hwuser
# 8c. Linux, no avcodec-hw before: PushMPC's "none" goes
run_case hwnone native '[core]
fullscreen=1' :
check hwnone avcodec avcodec-hw -; no_pushmpc_keys hwnone
# 9. the user changed vout after install (macOS): their choice stays
run_case macuser macos '[core]
fullscreen=1' 'vlcrc_set "$RC" core vout macosx'
check macuser core vout macosx; no_pushmpc_keys macuser
# 10. no vlcrc before, and VLC's rewrite holds only its defaults (BOM + "###" banner, commented options): uninstall
# removes the file, on both targets (the BOM line must not count as a setting)
for t in native macos; do
  run_case "defaults$t" "$t" none 'vlcrc_del "$RC" auhal auhal-audio-device'
  if [ -e "$RC" ]; then echo "FAIL defaults$t: vlcrc kept: $(vlcrc_active "$RC" | head -n 3 | tr '\n' ' ')"; fails=$((fails + 1))
  else echo "ok   defaults$t: the defaults-only vlcrc PushMPC created is gone"; fi
done
# 10a. between two installs: what the user set, took out or added is theirs, the values we set too; with nothing changed every byte is back
again='( install_one $tgt; install_one $tgt ) > /dev/null 2>&1'
run_case twice native '[avcodec]
avcodec-hw=vaapi_drm
[core]
video-filter=sharpen:gradfun
fullscreen=0' 'vlcrc_set "$RC" avcodec avcodec-hw vdpau_avcodec; vlcrc_set "$RC" core video-filter gradfun:postproc:pushmpc_out:invert; vlcrc_set "$RC" core fullscreen 1; '"$again"
check twice avcodec avcodec-hw vdpau_avcodec; check twice core video-filter gradfun:invert; check twice core fullscreen 1; no_pushmpc_keys twice
run_case macagain macos '[core]
vout=caopengllayer' 'vlcrc_set "$RC" core vout macosx; '"$again"
check macagain core vout macosx; no_pushmpc_keys macagain
run_case newagain native none 'vlcrc_set "$RC" avcodec avcodec-hw vdpau_avcodec; '"$again"
check newagain avcodec avcodec-hw vdpau_avcodec; check newagain core video-filter -; no_pushmpc_keys newagain
for t in native macos; do
  printf '# mine\n[core]\n\nvout=x11\nvideo-filter=sharpen' > "$work/bytes"
  run_case "bytes$t" "$t" "$(cat "$work/bytes")" 'cp "$RC.pushmpc-backup" "$work/was"; sed "/auhal/d" "$RC" > "$RC.less"; mv "$RC.less" "$RC"; '"$again"
  cmp -s "$RC" "$work/was" && echo "ok   bytes$t: every byte is back after three installs" || { echo "FAIL bytes$t: $(tr '\n' '|' < "$RC")"; fails=$((fails + 1)); }
done
# an install from before this rule: a second one had recorded the changed file as ours
run_case oldrecord native '[core]
fullscreen=0' 'vlcrc_set "$RC" core fullscreen 1; sha256sum "$RC" | cut -d" " -f1 > "$RC.pushmpc-installed"'
check oldrecord core fullscreen 1; no_pushmpc_keys oldrecord
# 10c. an uninstall that cannot finish: the file, its backup and the marks stay whole, it says so, and the next one ends where a whole one does. A step that fails; one that writes
# half onto a disk and says nothing (busybox's awk on a full one); a full disk (no file may get longer than 16 KB, or 8 by the shell). A link stays one, and the rights stay
user='[core]
vout=x11
video-filter=sharpen
[avcodec]
avcodec-hw=vaapi_drm'
long=$(printf '%2000s' x | tr ' ' y); l=0; while [ $l -lt 12 ]; do long=$long$(printf '%2000s' x | tr ' ' y); l=$((l + 1)); done
sure() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
ends() { ( uninstall_one native ) > "$work/said" 2>&1; }
for kind in same changed; do for pre in "$user
# $long" none; do
  [ "$kind$pre" != samenone ] || continue
  for how in whole fails half full; do
    name="$how$kind$([ "$pre" = none ] && echo none)"; HOME="$work/$name"; XDG_CONFIG_HOME="$HOME/.config"; export HOME XDG_CONFIG_HOME; mkdir -p "$HOME/plug" "$HOME/dots" "$HOME/bin"; : > "$HOME/plug/libpushmpc_plugin.so"; PLUGIN="$HOME/plug/libpushmpc_plugin.so"
    paths_for native; mkdir -p "$(dirname "$RC")"; if [ "$pre" != none ]; then printf '%s\n' "$pre" > "$HOME/dots/vlcrc"; chmod 600 "$HOME/dots/vlcrc"; ln -s "$HOME/dots/vlcrc" "$RC"; fi
    ( install_one native ) > /dev/null 2>&1; [ $kind = same ] || printf '[mine]\nmine=%s\n' "$long" >> "$RC"
    if [ $how != whole ]; then
      was=$(cat "$RC" "$RC".pushmpc-* | cksum); p=$PATH
      printf '#!/bin/sh\n[ %s != fails ] || exit 1\nif [ -f /dev/stdout ]; then "%s" "$@" | head -c 300; else exec "%s" "$@"; fi\n' $how "$(command -v awk)" "$(command -v awk)" > "$HOME/bin/awk"; chmod +x "$HOME/bin/awk"
      if [ $how = full ]; then (trap '' XFSZ; ulimit -f 16; ends); else PATH="$HOME/bin:$PATH"; ends; fi; sure "$name: it does not say that it is done" "$([ $? = 0 ] || echo so)" so; PATH=$p
      sure "$name: the file, its backup and the marks stay" "$(cat "$RC" "$RC".pushmpc-* | cksum)" "$was"; sure "$name: said" "$(grep -c 'Uninstall again to finish' "$work/said")" 1
    fi
    ends; sure "$name: uninstalled" $? 0
    if [ $how = whole ]; then whole=$(cksum < "$RC"); no_pushmpc_keys "$name"; else sure "$name: as after a whole one" "$(cksum < "$RC")" "$whole"; fi
    [ "$pre" = none ] || sure "$name: the link and the rights" "$(test -L "$RC" && ls -l "$HOME/dots/vlcrc" | cut -c1-10)" -rw-------
    [ $kind = changed ] || sure "$name: every byte is back" "$(cat "$RC")" "$pre"
  done
done; done
# 10b. Snap: its bootstrap starts our filters only, so VLC would find no such sub source and drop the user's with it
HOME="$work/snaprc"; RC="$HOME/vlcrc"; mkdir -p "$HOME"; printf '[core]\nsub-source=marq\n' > "$RC"
extend_lists snap; check snaprc core sub-source marq; check snaprc core video-filter postproc:pushmpc_out
# 11. the BOM on line 1 is skipped before a comment, a key and a section header (its length is 1 in a UTF-8 awk, 3 in
# a byte awk; printed with the awk's version, so a run shows which kind it had)
RC="$work/bom"
printf '\357\273\277###\n#vout=\n' > "$RC"
a=$(vlcrc_active "$RC"); [ -z "$a" ] && echo "ok   bom: BOM + ### is no active line" || { echo "FAIL bom: active line(s) after BOM + ###: $a"; fails=$((fails + 1)); }
printf '\357\273\277pushmpc-smoother=4\n[core]\n' > "$RC"
a=$(vlcrc_active "$RC"); [ "$a" = 'pushmpc-smoother=4' ] && echo "ok   bom: BOM + key gives the key" || { echo "FAIL bom: BOM + key gave '$a'"; fails=$((fails + 1)); }
printf '\357\273\277[core] # core program\nvout=macosx\n' > "$RC"
check bom core vout macosx
echo "awk here: BOM length $(awk -v b="$VLCRC_BOM" 'BEGIN { print length(b) }'); $(awk --version 2>/dev/null | head -n 1)"

[ "$fails" = 0 ] && echo "pushmpc-vlc-test: all cases passed" || echo "pushmpc-vlc-test: $fails check(s) failed"
[ "$fails" = 0 ]
