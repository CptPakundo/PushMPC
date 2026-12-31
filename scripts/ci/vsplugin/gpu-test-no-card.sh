# gpu_test on a hosted machine, where the processor draws or a slow stand-in of a card does: one module a run, so that each stays inside the suite's own limit on a
# slow machine too, and three runs side by side: a module keeps one or two of the four cores busy, and Windows' machines take up to ten times as long as Linux' (12-29: 25 minutes
# for them all, one after the other). The modules are the program's own list. What a run says comes in one piece, when it has ended.
# Not here: grain_wide, the grain levels of a 720p film, for a real card
set -eu
py=$(command -v python || command -v python3)
all=$(build/gpu_test --list | tr -d '\r' | grep -xE '[a-z_]+' | grep -vx grain_wide); [ -n "$all" ]
printf '%s\n' $all | xargs -n 1 -P 3 bash -c '
  said=$("$0" -I -B scripts/run-tests.py --in build --args="--require --module $1" gpu_test 2>&1) && r=0 || r=1; printf "module %s\n%s\n" "$1" "$said"; exit $r' "$py"
