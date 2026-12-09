#!/usr/bin/env bash
# CI job selection: prints <group>=true|false to $GITHUB_OUTPUT. Args: "group|events|branches|path globs" (space-separated lists;
# events push/pr; same group twice = OR). A group is true when its event and branch match and a changed file matches the globs.
# Changed files = git diff against the push's "before" (PR: base). Unknown base (new branch, force push): fails open (true).
set -f; ev=push; [ "$GITHUB_EVENT_NAME" = pull_request ] && ev=pr
base=${PUSH_BEFORE:-}; [ $ev = pr ] && base=${PR_BASE:-}
files=; if [ -n "${base//0/}" ] && git fetch -q --no-tags --depth=1 origin "$base" 2>/dev/null; then files=$(git diff --name-only "$base" HEAD); fi
hit() { local g f; for g in $1; do for f in $2; do case $f in $g) return 0;; esac; done; done; return 1; }  # $2 has no spaces in repo paths
declare -A out
for a in "$@"; do
  IFS='|' read -r n e b p <<<"$a"; r=false
  if hit "$e" "$ev" && hit "$b" "${GITHUB_REF_NAME:-}" && { [ -z "$files" ] || hit "$p" "$(echo $files)"; }; then r=true; fi
  [ "${out[$n]:-false}" = true ] || out[$n]=$r
done
for n in "${!out[@]}"; do echo "$n=${out[$n]}"; echo "$n=${out[$n]}" >> "${GITHUB_OUTPUT:-/dev/null}"; done
