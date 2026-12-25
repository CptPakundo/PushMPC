#!/usr/bin/env bash
# fetch-ffmpeg-windows.sh <folder>: FFmpeg's shared libraries for Windows (BtbN's build of the 8.1 branch), the ones the Kodi add-on is built with and the clips of kodi-addon.yml and integrations.yml are made with.
# One fixed build of a month's end, which BtbN keeps; the moving release "latest" is gone while they replace it (12-24: both Windows builds red). A newer one: its address, its sum
# (the release's page names it) and the cache's name in kodi-addon.yml
set -euo pipefail
tag=autobuild-2026-11-30-12-45 name=ffmpeg-n8.1.3-1018-g945159fc5b-win64-gpl-shared-8.1
sum=c857d67074b27ebbe31f22aaffea840dbf471d199c141b7fa89f1f18c28c4022
to=$1; got=$(mktemp -d)
curl -fsSL --retry 3 -o "$got/ff.zip" "https://github.com/BtbN/FFmpeg-Builds/releases/download/$tag/$name.zip"
echo "$sum  $got/ff.zip" | sha256sum -c -
7z x -y -o"$got" "$got/ff.zip" > /dev/null
rm -rf "$to"; mv "$got/$name" "$to"; rm -rf "$got"
ls "$to/bin" "$to/lib" | head -40
