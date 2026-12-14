#!/usr/bin/env bash
# HUD Lock's fidelity run for any engine with a harness that takes pushcore_gpu_harness's HUD options (the CPU engines:
# routes/vapoursynth/tools/hud_harness.cpp; the Vulkan engine's harness the same CLI):
#   --scene S --hudlock 0|1|2 --multiplier M --fine K --frames N --dump D --out DIR
# and prints its lines (HUDSCENE, ENGINE ran: <name> ..., HUD LOCK ... state N ... locked pixels last L max X, moving M,
# DUMP, PASS / FAIL). The run plan is exactly .github/workflows/vendor.yml's "Live HUD Lock on WARP": the ground
# truth of every scene at twice the rate (gt-*), then frame generation x2 with the lock off / on (logo, null, slowpan;
# -off-r2 repeats for the run-to-run floor), a first score (rules R1-R5), the secondary scenes (ticker, translucent,
# noise, startmove), Auto on logo / null (want state 1 / 4), the full score, and the informational control (logo Auto /
# On / Off over the same frames from source 112). Scored by tests/hud-lock-score.py, unchanged.
# usage: hud-lock-run-engine.sh "<harness command prefix>" <out dir> <python with numpy>
#   the prefix names the engine (e.g. "build/hud_harness --engine cpu"); HUD_ENGINE overrides the expected name.
#   HUD_SUMMARY: a markdown file to append to (GitHub's step summary). HUD_SCORE: the scorer (default: next to this file).
# Exit: 0 every rule passed (or undecided only where the scorer says so), 1 a rule FAILed / an Auto state / a harness
# failed, 3 not tested (the harness ran another engine or none: never a pass).
set -u
prefix=${1:?harness command prefix}
out=${2:?out dir}
py=${3:-python3}
here=$(cd "$(dirname "$0")" && pwd)
score=${HUD_SCORE:-$here/hud-lock-score.py}
summary=${HUD_SUMMARY:-/dev/null}
want=${HUD_ENGINE:-}
if [ -z "$want" ]; then
  want=$(printf '%s\n' "$prefix" | sed -n 's/.*--engine[ =]\([A-Za-z0-9_-]*\).*/\1/p')
  [ -n "$want" ] || want=cpu
fi
mkdir -p "$out"
fail=0
md() { printf '%s\n' "$*" >> "$summary"; }
md "### HUD Lock fidelity: engine $want"
md ""
md "| check | result |"
md "|---|---|"

# one harness run into $out/<name>; prints its key lines; sets last_code, last_state, last_engine, last_seconds
run() {
  local name=$1; shift
  local dir="$out/$name"
  mkdir -p "$dir"
  local t0=$(date +%s)
  # shellcheck disable=SC2086
  $prefix "$@" --out "$dir" > "$dir/harness.txt" 2>&1
  last_code=$?
  last_seconds=$(( $(date +%s) - t0 ))
  grep -E '^(HUDSCENE|ENGINE ran|HUD LOCK|TIMING|RESULT|DUMP|PASS|FAIL|SUBMIT FAILED|FINISH FAILED)' "$dir/harness.txt" | sed "s|^|  $name \| |"
  echo "  $name | exit $last_code, ${last_seconds} s"
  last_engine=$(sed -n 's/^ENGINE ran: //p' "$dir/harness.txt" | head -1)
  local h
  h=$(grep -E '^HUD LOCK .* state [0-9]+.*locked pixels last [0-9]+ max [0-9]+, moving [0-9]+' "$dir/harness.txt" | head -1)
  last_state=$(printf '%s\n' "$h" | sed -n 's/^HUD LOCK .* state \([0-9]*\).*/\1/p')
  if [ -n "$h" ]; then
    local mx mv
    mx=$(printf '%s\n' "$h" | sed -n 's/.*locked pixels last [0-9]* max \([0-9]*\), moving.*/\1/p')
    mv=$(printf '%s\n' "$h" | sed -n 's/.*, moving \([0-9]*\).*/\1/p')
    md "| HUD Lock stats, $name (final state; locked pixels max; moving last) | $last_state; $mx; $mv |"
  fi
  if [ "$last_code" -ne 0 ] && [ "$last_code" -ne 3 ]; then
    echo "::error::the $want harness failed on $name (exit $last_code)"; tail -20 "$dir/harness.txt"; fail=$((fail + 1))
  fi
}
# the scorer; fails when a rule FAILed (its exit code is 0 whatever the verdict)
scored() {
  local tag=$1 root=${2:-$out}
  md "#### Scores ($tag)"
  "$py" -I "$score" --root "$root" --mult 2 --summary "$summary" --json "$out/hud-lock-$tag.json" > "$out/score-$tag.txt" 2>&1
  local rc=$?
  cat "$out/score-$tag.txt"
  if [ $rc -ne 0 ]; then echo "::error::the HUD Lock scorer failed ($tag, exit $rc)"; return 1; fi
  "$py" -I - "$out/hud-lock-$tag.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
bad = [c for c in d["checks"] if c["pass"] is False]
for c in d["checks"]:
    print("RULE", c["rule"], "-" if c["pass"] is None else ("pass" if c["pass"] else "FAIL"), "|", c["text"])
print("VERDICT", d["verdict"])
sys.exit(1 if bad else 0)
PY
}

# the ground truth first (no frame generation: cheap): the scenes at twice the rate, through the same colour path
for sc in logo null slowpan ticker translucent noise startmove; do
  run "gt-$sc" --scene "$sc" --hudlock 0 --multiplier 1 --fine 2 --frames 280 --dump 110
done
fg="--multiplier 2 --fine 1 --frames 84 --dump 56"
# shellcheck disable=SC2086
run logo-on --scene logo --hudlock 1 $fg
# not tested: the harness said so (exit 3, or "ENGINE ran: none (...)"), or another engine ran. A crash or an error
# before the ENGINE line (no line, any other exit) is a failure, never "not tested"
if [ "$last_code" -eq 3 ] || [ "${last_engine#none}" != "$last_engine" ]; then
  ran="no (${last_engine:-harness exit 3})"
elif [ -z "$last_engine" ] || [ "$last_code" -ne 0 ]; then
  echo "::error::HUD Lock fidelity, $want: the first frame generation run failed (exit $last_code, ENGINE line: ${last_engine:-none printed})"
  tail -40 "$out/logo-on/harness.txt"
  md "| $want engine made the generated frames | FAIL (exit $last_code) |"
  md ""; md "**HUD Lock fidelity, $want: FAIL** (the first run failed)"
  exit 1
else
  case "$last_engine" in
    "$want"*) ran="yes ($last_engine)" ;;
    *) ran="no (another engine: $last_engine)" ;;
  esac
fi
echo "ENGINE RAN ($want): $ran"
md "| $want engine made the generated frames | $ran |"
case "$ran" in
  no*)
    echo "::warning::HUD Lock fidelity, $want: NOT TESTED (the harness did not run the $want engine: ${last_engine:-no ENGINE line})"
    md ""; md "**HUD Lock fidelity, $want: NOT TESTED** (the engine did not run)"
    exit 3 ;;
esac
md "| one 84-frame run (s; this runner's CPU: fidelity, never speed) | $last_seconds |"
# what rules R1-R5 need, then a first score (a timeout after it still leaves a verdict)
for p in "logo-off logo 0" "null-off null 0" "null-on null 1" "slowpan-off slowpan 0" "slowpan-on slowpan 1" "logo-off-r2 logo 0" "null-off-r2 null 0"; do
  set -- $p
  # shellcheck disable=SC2086
  run "$1" --scene "$2" --hudlock "$3" $fg
done
scored rules || fail=$((fail + 1))
# the other scenes
for sc in ticker translucent noise startmove; do
  # shellcheck disable=SC2086
  run "$sc-off" --scene "$sc" --hudlock 0 $fg
  # shellcheck disable=SC2086
  run "$sc-on" --scene "$sc" --hudlock 1 $fg
done
# Auto: long enough for the gate (locked after ~49 frames, then 3 polls of 12 frames), scored from frame 112
fgAuto="--multiplier 2 --fine 1 --frames 140 --dump 112"
for sc in logo null; do
  # shellcheck disable=SC2086
  run "$sc-auto" --scene "$sc" --hudlock 2 $fgAuto
  w=4; [ "$sc" = logo ] && w=1
  md "| HUD Lock Auto, $sc scene: final state (want $w; 1 composing, 4 counting only) | ${last_state:-?} |"
  if [ "${last_state:-?}" != "$w" ]; then echo "::error::HUD Lock Auto on the $sc scene ended in state ${last_state:-?} (want $w)"; fail=$((fail + 1)); fi
done
scored all || fail=$((fail + 1))
# Control, informational (not the verdict, nothing fails on it): On and Off as long as Auto, all three read from 112
# shellcheck disable=SC2086
run logo-on-long --scene logo --hudlock 1 $fgAuto
# shellcheck disable=SC2086
run logo-off-long --scene logo --hudlock 0 $fgAuto
ctl="$out/control"
mkdir -p "$ctl/gt-logo" "$ctl/logo-on" "$ctl/logo-off" "$ctl/logo-auto"
cp "$out/gt-logo/dump.raw" "$out/gt-logo/mask.raw" "$ctl/gt-logo/" 2>/dev/null
cp "$out/logo-on-long/dump.raw" "$ctl/logo-on/" 2>/dev/null; cp "$out/logo-off-long/dump.raw" "$ctl/logo-off/" 2>/dev/null; cp "$out/logo-auto/dump.raw" "$ctl/logo-auto/" 2>/dev/null
echo "CONTROL (logo, Auto / On / Off over the same frames from source 112; informational)"
"$py" -I "$score" --root "$ctl" --mult 2 --json "$out/hud-lock-control.json" 2>&1 | sed 's/^/CONTROL /'
same=False
cmp -s "$out/logo-on-long/dump.raw" "$out/logo-auto/dump.raw" && same=True
echo "CONTROL logo-auto dump bit-identical to logo-on-long: $same"
md "| control (informational): logo Auto output bit-identical to On over the same frames (source >= 112) | $same |"
rm -rf "$ctl"
md ""
if [ "$fail" -ne 0 ]; then md "**HUD Lock fidelity, $want: FAIL ($fail)**"; echo "HUD LOCK FIDELITY $want: FAIL ($fail)"; exit 1; fi
md "**HUD Lock fidelity, $want: every rule passed or undecided as the scorer reports; Auto states as wanted**"
echo "HUD LOCK FIDELITY $want: OK"
exit 0
