#!/usr/bin/env bash
# Which run to take an artifact from: prints run=<id> to $GITHUB_OUTPUT. Args: artifact name, the run given by hand (may be empty),
# "required" (else a missing artifact is a notice and run= stays empty). Not given: the newest unexpired one, this branch first. Needs GH_TOKEN.
run=$2; q="repos/$GITHUB_REPOSITORY/actions/artifacts?name=$1&per_page=50"
[ -n "$run" ] || run=$(gh api "$q" --jq "[.artifacts[] | select(.expired == false and .workflow_run.head_branch == \"$GITHUB_REF_NAME\")][0].workflow_run.id // empty")
[ -n "$run" ] || run=$(gh api "$q" --jq '[.artifacts[] | select(.expired == false)][0].workflow_run.id // empty')
echo "run=$run" >> "$GITHUB_OUTPUT"
if [ -n "$run" ]; then echo "$1 from run $run"; exit 0; fi
if [ "${3:-}" = required ]; then echo "::error::no unexpired $1 artifact"; exit 1; fi
echo "::notice title=no $1::no run with an unexpired $1 artifact: the jobs that need it are skipped"
