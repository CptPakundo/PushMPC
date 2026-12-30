#!/bin/sh
# release-tag.sh <tag> <commit> [<address of the repository>]
# The tag of a release is new, or it stands on the commit this run built: "gh release create" takes a tag that is already there as it is, wherever it
# stands, and the release would name other sources than it was made from. Exit 1: it stands on another commit, or the server gave no answer.
set -eu
tag=$1; sha=$2; at=${3:-${GITHUB_SERVER_URL:-}/${GITHUB_REPOSITORY:-}}
export GIT_TERMINAL_PROMPT=0
# two lines for a tag with a message: its own, then (^{}) the commit it stands on. The token goes through gh, never into a command line
said=$(git -c credential.helper= -c 'credential.helper=!gh auth git-credential' ls-remote "$at" "refs/tags/$tag" "refs/tags/$tag^{}") ||
    { echo "::error title=Release tag::$at gave no answer about the tag $tag: nothing is published"; exit 1; }
on=$(printf '%s\n' "$said" | tail -n 1 | cut -f 1)
case $on in
    '') echo "$tag is new" ;;
    "$sha") echo "$tag stands on the built commit $sha" ;;
    *) echo "::error title=Release tag::$tag stands on $on, this run built $sha: nothing is published"; exit 1 ;;
esac
