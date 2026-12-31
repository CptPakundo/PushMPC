#!/bin/sh
# release-notes.sh <docs> <version>
# The text a release goes out with: its own page, docs/release-notes-<version>.md. Without one: what the newest page says about the downloads and the updates (its
# part "What to download"), with this version's file names. Nothing of it is written down a second time.
set -eu
docs=$1; ver=$2
if [ -f "$docs/release-notes-$ver.md" ]; then cat "$docs/release-notes-$ver.md"; exit 0; fi
page=$(ls "$docs"/release-notes-*.md | sort -V | tail -n 1); was=${page##*/release-notes-}; was=${was%.md}
part=$(sed -n '/^## What to download$/,$p' "$page" | sed '1!{/^## /,$d;}')
[ -n "$part" ] || { echo "::error title=Release text::$page has no part \"What to download\"" >&2; exit 1; }
printf '%s\n\n' "$part" | sed "s/$(printf '%s' "$was" | sed 's/[.]/[.]/g')/${ver%%-*}/g"   # the files of a pre-release carry the version alone
echo 'What each player and each setting does is in the [user guide](https://github.com/CptPakundo/PushMPC/blob/main/docs/user-guide.md).'
