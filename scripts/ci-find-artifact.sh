#!/usr/bin/env bash
# Which run to take an artifact from: prints run=<id> to $GITHUB_OUTPUT. Args: artifact name, the run given by hand (may be empty).
# Not given: the newest unexpired one built from this very commit ($GITHUB_SHA). None is a loud failure, never another branch's
# or commit's build (that once tested a foreign build without a word). Needs GH_TOKEN.
run=$2
[ -n "$run" ] || run=$(gh api "repos/$GITHUB_REPOSITORY/actions/artifacts?name=$1&per_page=100" \
  --jq '.artifacts[] | "\(.workflow_run.id) \(.workflow_run.head_sha) \(.expired)"' | awk -v s="$GITHUB_SHA" '$2 == s && $3 == "false" { print $1; exit }')
echo "run=$run" >> "$GITHUB_OUTPUT"
if [ -n "$run" ]; then echo "$1 from run $run"; exit 0; fi
echo "::error::no unexpired $1 artifact built from $GITHUB_SHA: run the workflow that makes it on this commit, or give its run id"; exit 1
