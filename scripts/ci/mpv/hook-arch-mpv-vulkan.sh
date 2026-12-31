docker run --rm -v "$PWD:/w" -v "$RUNNER_TEMP/hook:/hook" archlinux:latest sh -c \
  'pacman -Syu --noconfirm --needed mpv ffmpeg python vulkan-swrast xorg-server-xvfb xorg-xauth >/dev/null 2>&1 && sh /w/routes/mpv/hook/test-hook-engines.sh /hook /tmp/t --vulkan-frames'
