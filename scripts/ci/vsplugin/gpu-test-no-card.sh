# gpu_test on a hosted machine, where the processor draws or a slow stand-in of a card does: in three runs, so that each stays inside the suite's own limit.
# Not here: grain_wide, the grain levels of a 720p film, for a real card
set -eu
py=$(command -v python || command -v python3)
run() { "$py" -I -B scripts/run-tests.py --in build --args="--require $1" gpu_test; }
bad=0
run "--but grain --but grain_front --but grain_route --but grain_wide" || bad=1
run "--module grain_route" || bad=1
run "--but backend --but engine --but hud --but grain_route --but grain_wide" || bad=1
exit $bad
