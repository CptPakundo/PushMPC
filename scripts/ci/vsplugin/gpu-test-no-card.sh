# gpu_test on a hosted machine, where the processor draws or a slow stand-in of a card does: one module a run, so that each stays inside the suite's own limit on a
# slow machine too (three of them in one run took 238 of its 300 seconds on a quick one). The modules are the program's own list.
# Not here: grain_wide, the grain levels of a 720p film, for a real card
set -eu
py=$(command -v python || command -v python3)
run() { "$py" -I -B scripts/run-tests.py --in build --args="--require $1" gpu_test; }
bad=0 all=$(build/gpu_test --list | tr -d '\r' | grep -xE '[a-z_]+' | grep -vx grain_wide)
for m in $all; do echo "module $m"; run "--module $m" || bad=1; done
exit $bad
