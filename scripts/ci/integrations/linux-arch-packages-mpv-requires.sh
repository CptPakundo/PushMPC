pacman -Syu --noconfirm --needed mpv vapoursynth ffmpeg diffutils xorg-server-xvfb mesa dbus celluloid haruna smplayer >/dev/null
pacman -Si mpc-qt >/dev/null 2>&1 && pacman -S --noconfirm --needed mpc-qt >/dev/null || echo "mpc-qt: not in the Arch repositories (AUR only)"
pacman -Q mpv vapoursynth celluloid haruna smplayer mpc-qt 2>&1 | tee /tmp/versions.txt
curl -fsSL --retry 3 -o /tmp/clip.mp4 "$CLIP_URL"
