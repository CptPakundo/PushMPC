#!/usr/bin/env bash
# Which run to take an artifact from: prints run=<id> to $GITHUB_OUTPUT. Args: artifact name, the run given by hand (may be empty),
# the commit (default $GITHUB_SHA; a pull_request run passes its head, as its GITHUB_SHA is a merge commit no build is made from).
# Not given: the newest unexpired one built from this very commit. None is a loud failure (exit 1), never another branch's
# or commit's build (that once tested a foreign build without a word); a failed lookup (gh, the API) is exit 2. Needs GH_TOKEN.
run=$2 sha=${3:-$GITHUB_SHA}
if [ -z "$run" ]; then
  list=$(gh api "repos/$GITHUB_REPOSITORY/actions/artifacts?name=$1&per_page=100" --jq '.artifacts[] | "\(.workflow_run.id) \(.workflow_run.head_sha) \(.expired)"') ||
    { echo "::error::gh api could not list the $1 artifacts" >&2; exit 2; }
  run=$(printf '%s\n' "$list" | awk -v s="$sha" '$2 == s && $3 == "false" { print $1; exit }')
fi
if [ -n "$run" ]; then   # a run that names the commit it built (release.yml's built-<sha>: source_ref may differ from its head)
  built=$(gh api "repos/$GITHUB_REPOSITORY/actions/runs/$run/artifacts?per_page=100" --jq '.artifacts[].name | select(startswith("built-")) | ltrimstr("built-")') ||
    { echo "::error::gh api could not list the artifacts of run $run" >&2; exit 2; }
  for b in $built; do [ "$b" = "$sha" ] || { echo "run=" >> "$GITHUB_OUTPUT"; echo "::error::$1 in run $run was built from $b, not $sha: give the run that built $sha"; exit 1; }; done
fi
echo "run=$run" >> "$GITHUB_OUTPUT"
if [ -n "$run" ]; then echo "$1 from run $run"; exit 0; fi
echo "::error::no unexpired $1 artifact built from $sha: run the workflow that makes it on this commit, or give its run id"; exit 1
