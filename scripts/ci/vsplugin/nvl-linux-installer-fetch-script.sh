set -eux
sh -n scripts/nvidia-vfx-fetch.sh && dash -n scripts/nvidia-vfx-fetch.sh
# no driver here: it must skip without --force, and refuse without the licence
sh scripts/nvidia-vfx-fetch.sh --dest "$NVVFX"
[ ! -e "$NVVFX" ]
set +e; sh scripts/nvidia-vfx-fetch.sh --dest "$NVVFX" --force </dev/null; rc=$?; set -e
[ "$rc" = 4 ]
# the real install (keep the wheel in the cache for the next run)
dash scripts/nvidia-vfx-fetch.sh --dest "$NVVFX" --force --accept-nvidia-license --keep-wheel
sh scripts/nvidia-vfx-fetch.sh --check --dest "$NVVFX"
find "$NVVFX" -type f | sort
du -sh "$NVVFX"
# a second run finds it intact and does nothing
sh scripts/nvidia-vfx-fetch.sh --dest "$NVVFX" --force --accept-nvidia-license | grep -q "already installed"
# tampering is caught
cp "$NVVFX/nvvfx/libs/libnvngxruntime.so" /tmp/keep.so
printf 'x' >> "$NVVFX/nvvfx/libs/libnvngxruntime.so"
set +e; sh scripts/nvidia-vfx-fetch.sh --check --dest "$NVVFX"; rc=$?; set -e
[ "$rc" = 1 ]
cp /tmp/keep.so "$NVVFX/nvvfx/libs/libnvngxruntime.so"
sh scripts/nvidia-vfx-fetch.sh --check --dest "$NVVFX"
