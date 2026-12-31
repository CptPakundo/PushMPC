set -eu
export HOME=/tmp/home-fedora; mkdir -p $HOME
tar -xzf dist/pushmpc-linux-x86_64-*.tar.gz -C /tmp
sh /tmp/pushmpc-linux-x86_64-*/install.sh --flatpak no | tee /tmp/install.txt
echo "::notice title=fedora install (mpv only)::$(grep -i 'VapourSynth\|python3-vapoursynth\|mpv.conf' /tmp/install.txt | tr '\n' ' ')"
if [ "$FEDORA_VS" = 1 ]; then
  sh $HOME/.local/share/pushmpc/install.sh uninstall
  dnf -y -q install python3-vapoursynth >/dev/null 2>&1 || dnf -y -q install vapoursynth-python3 >/dev/null 2>&1 || true
  rpm -qa | grep -i vapoursynth | tee -a /tmp/versions.txt
  sh /tmp/pushmpc-linux-x86_64-*/install.sh --flatpak no | tee /tmp/install.txt
  mkdir -p $HOME/.config/pushmpc; printf 'Smoother=2\n' > $HOME/.config/pushmpc/settings.ini
  export PUSHMPC_VS_LOG_DIR=/tmp/vslog-fedora
  mpv -v /tmp/clip.mp4 --vo=null --ao=null --length=3 > /tmp/mpv-fedora.txt 2>&1 || true
echo "::notice title=fedora colour read::$(mpv --version 2>/dev/null | head -1) | $(grep -E 'filter added|colour not read' /tmp/mpv-fedora.txt | head -2 | tr '\n' ' ') | $(cat /tmp/vslog-fedora/*.log 2>/dev/null | grep -E "first-frame params|colour arguments" | head -2 | cut -c1-200 | tr '\n' ' ')" || true
  grep -iE 'config file|vapoursynth|pushmpc|\[vf\]|user filter|error|fail' /tmp/mpv-fedora.txt | head -30; tail -n 15 /tmp/mpv-fedora.txt
  find /usr/lib /usr/lib64 -maxdepth 4 \( -name 'libvsscript.so*' -o -name 'libvapoursynth-script.so*' \) 2>/dev/null | tee /tmp/vslibs.txt || true
  echo "::notice title=fedora libs::$(tr '\n' ' ' < /tmp/vslibs.txt)"
  echo "::notice title=fedora mpv::$(grep -i 'vapoursynth\]\|VapourSynth:' /tmp/mpv-fedora.txt /tmp/install.txt | tail -3 | tr '\n' ' ') toml: $(head -c 400 $HOME/.config/vapoursynth/vapoursynth.toml 2>/dev/null | tr '\n' ' ') mpv libs: $(ldd $(command -v mpv) | grep -i vapoursynth | tr '\n' ' ')"
  grep -h 'backend: \|portable: output\|portable: x' /tmp/vslog-fedora/*.log | tee -a /tmp/versions.txt
  grep -q 'portable: output YUV' /tmp/vslog-fedora/*.log
else
  grep -q 'has no VapourSynth' /tmp/install.txt
  grep -q 'no player can use it yet' /tmp/install.txt
fi
sh $HOME/.local/share/pushmpc/install.sh uninstall
{ echo '## linux-fedora'; echo; echo '```'; cat /tmp/versions.txt; tail -n 4 /tmp/install.txt; echo '```'; } >> "$GITHUB_STEP_SUMMARY"
