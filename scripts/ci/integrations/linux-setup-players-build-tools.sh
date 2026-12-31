pacman -Syu --noconfirm --needed mpv vapoursynth vlc kodi celluloid smplayer ffmpeg cmake gcc make python python-pip git diffutils pciutils unzip vulkan-icd-loader vulkan-swrast vulkan-tools pkgconf libx11 libxcomposite libxdamage libxext libxrandr dbus libpipewire wayland wayland-protocols >/dev/null
pacman -Q mpv vapoursynth vlc kodi celluloid smplayer | tee /tmp/versions.txt
curl -fsSL --retry 3 -o /tmp/clip.mp4 "$CLIP_URL"
