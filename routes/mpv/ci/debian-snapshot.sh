#!/bin/sh
# debian-snapshot.sh <time, e.g. 20261101T000000Z>: apt in this Debian container (deb822 sources, Debian 12 and newer)
# reads snapshot.debian.org at that time (main, -updates, -security), so it installs the packages of that day (FFmpeg
# 7.1.5 before Debian's 7.1.6 update). Root, inside the container. The image's own sources file is rewritten in place
# (its suites and Signed-By stay); plain http (no CA certificates in the image; apt checks the archive signatures).
# Use an image dated before <time>, or apt may refuse to downgrade its base packages.
set -eu
ts=$1; f=/etc/apt/sources.list.d/debian.sources
[ -f "$f" ] || { echo "debian-snapshot: no $f in this image"; exit 1; }
sed -i -e "s|^URIs: *http[s]*://deb.debian.org/debian-security/*\$|URIs: http://snapshot.debian.org/archive/debian-security/$ts/|" \
       -e "s|^URIs: *http[s]*://deb.debian.org/debian/*\$|URIs: http://snapshot.debian.org/archive/debian/$ts/|" "$f"
printf 'Acquire::Check-Valid-Until "false";\nAcquire::Retries "5";\nAcquire::http::Timeout "60";\n' > /etc/apt/apt.conf.d/80snapshot
[ "$(grep -c '^URIs: http://snapshot.debian.org/archive/' "$f")" = 2 ] || { echo "debian-snapshot: could not point both sources at the snapshot:"; cat "$f"; exit 1; }
echo "apt sources: snapshot.debian.org at $ts"
