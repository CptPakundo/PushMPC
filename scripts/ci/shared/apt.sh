# apt.sh [--recommends] [--or-fail] <package>...: the one package step of a Linux runner (.github/actions/apt for a workflow, a script calls it by itself). A source
# that fails apt-get update (12-12: the runner image's packages.microsoft.com answered 403, exit 100) only warns: the lists that did load are kept, and a package the
# job needs from a broken source still fails, at the install. Fetching has a clock of its own and is asked again (12-23: one job stood still in here until its
# step's 8 minutes ended, others took 30 seconds); the install is never cut. --or-fail: the caller has a second way, so packages that did not come in three goes end
# it here, instead of one more go without a clock
set -eu
rec=--no-install-recommends strict=
while :; do case ${1:-} in --recommends) rec= ;; --or-fail) strict=1 ;; *) break ;; esac; shift; done
sudo rm -f /var/lib/man-db/auto-update
sudo timeout -k 5 90 apt-get -qq update || echo "::warning::apt-get update failed for a source (listed above); installing from the lists that loaded"
for n in 1 2 3; do
    [ $n = 1 ] || echo "::warning::the packages did not come within 90 seconds or failed: asked again ($n of 3)"
    if sudo timeout -k 5 90 apt-get -qq $rec install -y --download-only "$@" > /dev/null; then strict=; break; fi
done
if [ -n "$strict" ]; then echo "apt.sh: not to be had: $*"; exit 1; fi
sudo apt-get -qq $rec install -y "$@" > /dev/null
