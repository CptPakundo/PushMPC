sudo apt-get install -y -q --no-install-recommends squashfs-tools >/dev/null
cd "$RUNNER_TEMP"
for s in plex-htpc plex-desktop; do
  snap download "$s" > "$s.dl.txt" 2>&1 || { echo "$s: no Snap ($(tail -1 "$s.dl.txt"))"; continue; }
  f=$(ls "$s"_*.snap | head -1); t="$RUNNER_TEMP/tar-$s"
  unsquashfs -q -d "$t" "$f" >/dev/null && rm -f "$s"_*.snap "$s"_*.assert
  echo "$s: $(sed -n 's/^version: *//p' "$t/meta/snap.yaml" | head -1)"
  find "$t" -maxdepth 2 \( -name 'Plex*' -o -name '*.sh' \) | head -10
  find "$t" -name 'libmpv.so*' -o -name 'libavfilter.so*' | head -4
  # a Snap leaves system libraries to its base Snap (core20, core22 ...): what Plex's libmpv needs and this
  # runner lacks comes from that base into <tarball>/base-libs, as the Snap's own runtime provides it (run
  # 45964792910: Plex HTPC 1.71.1's libmpv needs libffi.so.7, which Ubuntu 24.04 no longer ships)
  base=$(sed -n 's/^base: *//p' "$t/meta/snap.yaml" | head -1)
  for pass in 1 2 3; do
    lp=$(find "$t" -name '*.so*' -type f -printf '%h\n' | sort -u | tr '\n' ':' | sed 's/:$//')
    miss=$(for m in $(find "$t" -name 'libmpv.so*' -type f) "$t"/base-libs/*.so*; do [ -f "$m" ] && LD_LIBRARY_PATH="$lp" ldd "$m"; done | awk '/not found/{print $1}' | sort -u)
    [ -n "$miss" ] || break
    [ -n "$base" ] || { echo "::warning::$s: libmpv misses $miss and the Snap names no base"; break; }
    if [ ! -d "$RUNNER_TEMP/base-$base" ]; then
      # only its library folders: a full unsquash fails without root on the base's device nodes (run 45972019513)
      snap download "$base" > "$base.dl.txt" 2>&1 || { echo "::warning::$s: base $base not downloaded ($(tail -1 "$base.dl.txt"))"; break; }
      unsquashfs -q -d "$RUNNER_TEMP/base-$base" "$base"_*.snap lib usr/lib > "$base.unsq.txt" 2>&1 || true; rm -f "$base"_*.snap "$base"_*.assert
      [ -d "$RUNNER_TEMP/base-$base/usr/lib" ] || { echo "::warning::$s: base $base not unpacked ($(tail -1 "$base.unsq.txt"))"; break; }
    fi
    mkdir -p "$t/base-libs"
    for l in $miss; do p=$(find "$RUNNER_TEMP/base-$base" -name "$l" | head -1); [ -n "$p" ] && cp -L "$p" "$t/base-libs/" && echo "$s: $l from its base $base"; done
  done
  if [ ! -f "$t/Plex.sh" ]; then
    # the Snap starts Plex through its own command chain: a plain launcher with the bundled libraries first
    bin=$(find "$t" -type f -name Plex -perm -u+x | head -1)
    [ -n "$bin" ] || { echo "::error::$s: no Plex binary in the Snap"; exit 1; }
    libs=$(find "$t" -name '*.so*' -type f -printf '%h\n' | sort -u | tr '\n' ':')
    printf '#!/bin/sh\nLD_LIBRARY_PATH="%s${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" exec "%s" "$@"\n' "$libs" "$bin" > "$t/Plex.sh"
    chmod +x "$t/Plex.sh"
  fi
done
ls -d "$RUNNER_TEMP"/tar-* >/dev/null 2>&1 || { echo "::error::no Plex Snap could be downloaded"; exit 1; }
