set -euo pipefail
n=$(git ls-files '*.lua' | wc -l); [ "$n" -gt 0 ] || { echo "::error::no tracked .lua files found"; exit 1; }
rc=0; while IFS= read -r f; do luac5.4 -p "$f" || { echo "::error file=$f::luac5.4 -p failed"; rc=1; }; done < <(git ls-files '*.lua')
echo "luac5.4 -p: $n files checked"
lua5.4 tests/e2e/mpv_display_test.lua routes/vapoursynth/scripts/pushmpc-display.lua || rc=1
exit $rc
