#!/bin/sh
# run-off.sh <work dir> <name> <mpv and the route's own options...>: off.lua in a real mpv without a window: who switches the filter off has it off through films, full screen, another screen
# and a seek; pushmpc-enable=no starts so; a player that writes the list itself gets it back (HOST=1: pushmpc.lua's); and a film nobody touches has it as before. Exit 0 = every row passes
set -u
here=$(cd "$(dirname "$0")" && pwd); work=$1 name=$2; shift 2; bad=0; mkdir -p "$work"
hz=display-fps-override; "$@" --list-options 2>/dev/null | grep -q -- "--$hz " || hz=override-display-fps   # its name before mpv 0.37 (Debian 12: 0.35)
film=av://lavfi:testsrc2=s=320x180:r=24:d=40
for steps in all start untouched ${HOST:+host anew}; do
    case $steps in start) more=,pushmpc-enable=no ;; host) more=,pushmpc-host-vf=yes ;; *) more= ;; esac
    log=$work/off-$name-$steps.log
    timeout -k 10 180 "$@" --vo=null --ao=null "--$hz=60" --script="$here/off.lua" --script-opts-append="off-steps=$steps" ${more:+--script-opts-append="${more#,}"} \
        "$film" "$film" "$film" "$film" "$film" > "$log" 2>&1; rc=$?
    grep -a 'off-test' "$log" | sed "s/^.*off-test: /$name, $steps: /" | grep -v ': ok: '
    [ "$rc" = 0 ] || { bad=1; echo "$name, $steps: exit $rc"; tail -5 "$log"; }
done
exit $bad
