#!/bin/sh
# Puts the component engine's files into a download that is being packed: its scripts' parts.sh, the pinned files' data, the release key, and
# bundle.json: which release this download is, so that an installed copy can fetch it again (logic/components/bundle.h).
#   bundle.sh <folder being packed> <name> <version> [<the folder's name in the tarball>]     the tarball is <name>-<version>.tar.gz
# PUSHMPC_RELEASE_TAG = the release's tag; beta.<n> = v<version>-beta.<n>; none = v<version>. Prints the release's number: its parts carry it
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd); d=$1; name=$2; ver=$3; folder=${4:-}
. "$root/scripts/pm_names.sh"
case ${PUSHMPC_RELEASE_TAG:-} in '') tag=v$ver ;; beta.*) tag=v$ver-$PUSHMPC_RELEASE_TAG ;; *) tag=$PUSHMPC_RELEASE_TAG ;; esac
for f in integrations/linux/parts.sh scripts/pins.json app/updater/release-key.xml; do cp "$root/$f" "$d/"; chmod 644 "$d/${f##*/}"; done
printf '{"name": "%s", "version": "%s", "tag": "%s", "folder": "%s", "list": "%s/releases/download/%s/%s"}\n' \
    "$name" "$ver" "$tag" "$folder" "$PM_kRepoUrl" "$tag" "$PM_kAssetReleaseJson" > "$d/bundle.json"
echo "${tag#v}"
