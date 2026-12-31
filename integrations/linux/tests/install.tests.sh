#!/bin/sh
# Tests for integrations/linux/install.sh against a fake HOME with stub players (mpv, flatpak, gsettings, Celluloid,
# Haruna, SMPlayer, MPC-QT, Kodi): nothing outside the temporary HOME is touched. Every uninstall must give back the
# fake HOME byte for byte. Run: sh install.tests.sh   (also under dash; CI: integrations.yml). PUSHMPC_COMPONENTS = the component
# engine's program; without it the compiler here builds it (app/components/build.sh)
set -u
here=$(cd "$(dirname "$0")" && pwd)
inst=$here/../install.sh
mi=$here/../../mpv/mpv-integration.sh
pass=0; fail=0
check() { desc=$1; shift; if "$@"; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL: $desc"; fi; }
same() { [ "$1" = "$2" ]; }
has() { grep -q -- "$1" "$2" 2>/dev/null; }
hasnot() { ! grep -q -- "$1" "$2" 2>/dev/null; }
REALPATH=$PATH
prog=${PUSHMPC_COMPONENTS:-}
[ -n "$prog" ] || { prog=$(mktemp -d)/pushmpc-components; sh "$here/../../../app/components/build.sh" "$prog" || exit 1; }

stubs() {
    b=$HOME/.stubbin; mkdir -p "$b"
    cat > "$b/mpv" <<'EOF'
#!/bin/sh
for a in "$@"; do case $a in --vf=help) echo "Available libavfilter filters:"; [ "${MPV_VS:-0}" = 1 ] && echo "  vapoursynth      VapourSynth bridge"; exit 0 ;; esac; done
for a in "$@"; do case $a in av://lavfi:*) if [ "${MPV_VSFAIL:-0}" = 1 ]; then echo "[vapoursynth] Failed to initialize VapourSynth VSScript library: Python executable and library path couldn't be determined"; echo "[user_filter_wrapper] Creating filter 'vapoursynth' failed."; exit 2; fi ;; esac; done
exit 0
EOF
    cat > "$b/flatpak" <<'EOF'
#!/bin/sh
o=$HOME/.local/share/flatpak/overrides/io.mpv.Mpv
case $1 in
    info) [ -f "$HOME/.fp-installed" ] ;;
    remotes) [ -f "$HOME/.fp-remote" ] && echo "flathub	user" ; exit 0 ;;
    remote-add) touch "$HOME/.fp-remote" ;;
    remote-delete) rm -f "$HOME/.fp-remote" ;;
    install) touch "$HOME/.fp-installed" ;;
    remote-info) [ ! -f "$HOME/.offline" ] ;;
    uninstall) rm -f "$HOME/.fp-installed" ;;
    list) [ -f "$HOME/.fp-installed" ] && echo "io.mpv.Mpv"; exit 0 ;;
    override)
        for a in "$@"; do case $a in
            --filesystem=*) mkdir -p "$(dirname "$o")"; if [ -f "$o" ]; then sed -i "s#^filesystems=\(.*\)#filesystems=\1${a#--filesystem=};#" "$o"; else printf '[Context]\nfilesystems=%s;\n' "${a#--filesystem=}" > "$o"; fi ;;
        esac; done ;;
esac
EOF
    cat > "$b/gsettings" <<'EOF'
#!/bin/sh
f=$HOME/.gs
[ "${GS_SCHEMA:-0}" = 1 ] || exit 1
case $1 in
    list-keys) echo mpv-config-enable; echo mpv-config-file ;;
    get) v=$(grep "^$3=" "$f" 2>/dev/null | cut -d= -f2-); if [ -n "$v" ]; then echo "$v"; elif [ "$3" = mpv-config-enable ]; then echo false; else echo "''"; fi ;;
    set) grep -v "^$3=" "$f" 2>/dev/null > "$f.t"; case $4 in true|false) echo "$3=$4" ;; *) echo "$3='$4'" ;; esac >> "$f.t"; mv "$f.t" "$f" ;;
    reset) grep -v "^$3=" "$f" 2>/dev/null > "$f.t"; mv "$f.t" "$f" ;;
esac
EOF
    for p in celluloid haruna smplayer mpc-qt kodi; do printf '#!/bin/sh\nexit 0\n' > "$b/$p"; done
    chmod +x "$b"/*
}
fresh() {
    HOME=$(mktemp -d "${TMPDIR:-/tmp}/pminst.XXXXXX"); export HOME
    unset XDG_CONFIG_HOME XDG_DATA_HOME
    stubs
    PATH=$HOME/.stubbin:$REALPATH; export PATH
    MPV_VS=0; GS_SCHEMA=0; export MPV_VS GS_SCHEMA
    pkg=$HOME/pkg; mkdir -p "$pkg/parts/vsplugin"
    printf 'ELF-fake' > "$pkg/parts/vsplugin/pushmpc_vs.so"; printf '# vpy' > "$pkg/parts/vsplugin/pushmpc.vpy"; printf '%s' '-- lua' > "$pkg/parts/vsplugin/pushmpc.lua"
    cp "$inst" "$pkg/install.sh"; cp "$here/../setup.sh" "$pkg/setup.sh"; cp "$here/../parts.sh" "$pkg/parts.sh"; cp "$prog" "$pkg/pushmpc-components"; cp "$mi" "$pkg/mpv-integration.sh"
    pack; out=$HOME/out.txt
}
python=$(command -v py || command -v python3)
pack() { "$python" "$here/../../../packaging/parts.py" "$pkg" linux x86_64 1 > /dev/null || check 'packaging/parts.py' false; }   # the parts' manifests, as a release has them
# every file under HOME except the test's own (stubs, package, stub state)
snap() { (cd "$HOME" && find . -type f ! -path './.stubbin/*' ! -path './pkg/*' ! -name out.txt ! -name '.gs' ! -name '.fp-*' | LC_ALL=C sort | while read -r f; do printf '%s %s\n' "$(sha256sum "$f" | cut -d' ' -f1)" "$f"; done); }
runi() { sh "$pkg/install.sh" "$@" > "$out" 2>&1; }

# 1. native mpv with VapourSynth (R73+: the vapoursynth command registers Python), every frontend with existing settings
fresh
MPV_VS=1; GS_SCHEMA=1
printf '#!/bin/sh\n[ "$1" = config ] || exit 1\ngrep -qs libvsscript "$XDG_CONFIG_HOME/vapoursynth/vapoursynth.toml" && exit 0\nmkdir -p "$XDG_CONFIG_HOME/vapoursynth"\nprintf "\\"/usr/lib/libvsscript.so\\" = [\\"/usr/bin/python3\\", \\"/usr/lib/libpython3.so\\", \\"1\\"]\\n" >> "$XDG_CONFIG_HOME/vapoursynth/vapoursynth.toml"\n' > "$HOME/.stubbin/vapoursynth"; chmod +x "$HOME/.stubbin/vapoursynth"
mkdir -p "$HOME/.config/mpv" "$HOME/.config/haruna" "$HOME/.config/smplayer" "$HOME/.config/mpc-qt" "$HOME/.config/jellyfin-mpv-shim" "$HOME/.kodi/userdata"
printf 'volume=70\n' > "$HOME/.config/mpv/mpv.conf"
printf 'Counter=1\n\n[Command_0]\nCommand=cycle pause\nType=shortcut\n' > "$HOME/.config/haruna/custom-commands.conf"
printf '[%%General]\nversion=1\n\n[advanced]\nmplayer_additional_options=--volume-max=150\nother=1\n' > "$HOME/.config/smplayer/smplayer.ini"
printf '{\n    "playerOpenMode": 0,\n    "tweaksMpvOptionsFileChkBox": false,\n    "tweaksMpvOptionsFilePath": ""\n}\n' > "$HOME/.config/mpc-qt/settings.json"
printf '{"mpv_ext": false}\n' > "$HOME/.config/jellyfin-mpv-shim/conf.json"
mkdir -p "$HOME/.local/share/jellyfin-desktop/profiles/p1"
printf '<playercorefactory>\n  <players>\n    <player name="VLC" type="ExternalPlayer"><filename>/usr/bin/vlc</filename></player>\n  </players>\n</playercorefactory>\n' > "$HOME/.kodi/userdata/playercorefactory.xml"
before=$(snap)
runi install; check "1 install exits 0" same $? 0
d=$HOME/.local/share/pushmpc
check "1 plugin copied" test -f "$d/vsplugin/pushmpc_vs.so"
check "1 vpy copied" test -f "$d/vsplugin/pushmpc.vpy"
check "1 install.sh kept for uninstall" test -f "$d/install.sh"
check "1 mpv.conf block on top" same "$(head -n 1 "$HOME/.config/mpv/mpv.conf")" '# >>> PushMPC managed: do not edit between these lines (PushMPC uninstall removes them)'
check "1 mpv.conf names pushmpc.lua" has "^scripts-append=$d/vsplugin/pushmpc.lua" "$HOME/.config/mpv/mpv.conf"
check "1 mpv.conf script-opts carry the vpy" has "^script-opts-append=pushmpc-vpy=$d/vsplugin/pushmpc.vpy" "$HOME/.config/mpv/mpv.conf"
check "1 mpv.conf has no vf line" hasnot '^vf-append=' "$HOME/.config/mpv/mpv.conf"
check "1 pushmpc.lua next to the vpy" test -f "$d/vsplugin/pushmpc.lua"
check "1 Celluloid enabled" same "$(gsettings get io.github.celluloid-player.Celluloid mpv-config-enable)" true
check "1 Celluloid file URI" same "$(gsettings get io.github.celluloid-player.Celluloid mpv-config-file)" "'file://$HOME/.config/mpv/mpv.conf'"
check "1 Haruna vf command" has "^Command=vf append @pushmpc:vapoursynth=file=\[$d/vsplugin/pushmpc.vpy\]" "$HOME/.config/haruna/custom-commands.conf"
check "1 Haruna user command kept" has '^Command=cycle pause' "$HOME/.config/haruna/custom-commands.conf"
check "1 Haruna startup type" has '^Type=startup' "$HOME/.config/haruna/custom-commands.conf"
check "1 SMPlayer flags appended" has '^mplayer_additional_options=--volume-max=150 --scripts-append=.*pushmpc.lua --script-opts-append=pushmpc-vpy=' "$HOME/.config/smplayer/smplayer.ini"
check "1 MPC-QT options file on" has '"tweaksMpvOptionsFileChkBox": true' "$HOME/.config/mpc-qt/settings.json"
check "1 MPC-QT path = own file" has "\"tweaksMpvOptionsFilePath\": \"$d/mpc-qt-mpv.conf\"" "$HOME/.config/mpc-qt/settings.json"
check "1 MPC-QT own file has the block" has 'vf-append=@pushmpc' "$d/mpc-qt-mpv.conf"
check "1 Jellyfin shim mpv.conf" has 'scripts-append=.*pushmpc.lua' "$HOME/.config/jellyfin-mpv-shim/mpv.conf"
check "1 Jellyfin Desktop profile mpv.conf" has 'scripts-append=.*pushmpc.lua' "$HOME/.local/share/jellyfin-desktop/profiles/p1/mpv.conf"
check "1 Kodi player added" has '<player name="PushMPC mpv"' "$HOME/.kodi/userdata/playercorefactory.xml"
check "1 Kodi uses mpv" has "<filename>$HOME/.stubbin/mpv</filename>" "$HOME/.kodi/userdata/playercorefactory.xml"
check "1 Kodi VLC kept" has '<player name="VLC"' "$HOME/.kodi/userdata/playercorefactory.xml"
check "1 Kodi prepend rule" has '<rules action="prepend">' "$HOME/.kodi/userdata/playercorefactory.xml"
check "1 vapoursynth config run (VSScript finds Python)" has 'libvsscript' "$HOME/.config/vapoursynth/vapoursynth.toml"
s1=$(snap)
runi install; check "1 reinstall exits 0" same $? 0
check "1 reinstall changes nothing" same "$(snap)" "$s1"
check "1 one Kodi player after reinstall" same "$(grep -c 'name="PushMPC mpv"' "$HOME/.kodi/userdata/playercorefactory.xml")" 1
check "1 one Haruna vf command after reinstall" same "$(grep -c '^\[PushMPC_1\]' "$HOME/.config/haruna/custom-commands.conf")" 1
runi uninstall; check "1 uninstall exits 0" same $? 0
check "1 everything restored byte for byte" same "$(snap)" "$before"
check "1 Celluloid back to off" same "$(gsettings get io.github.celluloid-player.Celluloid mpv-config-enable)" false
check "1 pushmpc folder gone" test ! -e "$d"

# 2. distro mpv without VapourSynth, Flathub mpv present: its config and the override; frontends left alone
fresh
touch "$HOME/.fp-installed"
mkdir -p "$HOME/.config/haruna"; printf 'x=1\n' > "$HOME/.config/haruna/custom-commands.conf"
before=$(snap)
runi install; check "2 install exits 0" same $? 0
check "2 native mpv reported without VapourSynth" has 'has no VapourSynth' "$out"
check "2 native mpv.conf not created" test ! -e "$HOME/.config/mpv/mpv.conf"
fc=$HOME/.var/app/io.mpv.Mpv/config/mpv/mpv.conf
check "2 Flatpak mpv.conf has the block" has 'scripts-append=.*pushmpc.lua' "$fc"
check "2 Flatpak override for the plugin folder" has "filesystems=$HOME/.local/share/pushmpc:ro;" "$HOME/.local/share/flatpak/overrides/io.mpv.Mpv"
check "2 Haruna untouched (system libmpv lacks VapourSynth)" same "$(cat "$HOME/.config/haruna/custom-commands.conf")" 'x=1'
runi uninstall; check "2 uninstall exits 0" same $? 0
check "2 restored byte for byte (override file removed)" same "$(snap)" "$before"
check "2 Flathub mpv kept (the user had it)" test -f "$HOME/.fp-installed"

# 3. existing Flatpak override file: backed up and restored exactly
fresh
touch "$HOME/.fp-installed"
mkdir -p "$HOME/.local/share/flatpak/overrides"; printf '[Context]\nfilesystems=xdg-videos;\n' > "$HOME/.local/share/flatpak/overrides/io.mpv.Mpv"
before=$(snap)
runi install
check "3 override appended" has "filesystems=xdg-videos;$HOME/.local/share/pushmpc:ro;" "$HOME/.local/share/flatpak/overrides/io.mpv.Mpv"
runi uninstall
check "3 override file restored byte for byte" same "$(snap)" "$before"

# a part taken out and set up anew, no terminal: what is there was agreed to; with its question open nothing is taken out
again() { "$pkg/pushmpc-components" run --op reinstall --id "$1" --install-dir "$HOME/.local/share/pushmpc" --scripts "$pkg" --os linux > "$out" 2>&1 < /dev/null; }
# 4. no usable mpv: --flatpak yes installs the Flathub mpv (user), uninstall removes it and the remote PushMPC added
fresh
before=$(snap)
runi install --flatpak yes; check "4 install exits 0" same $? 0
check "4 Flathub remote added" test -f "$HOME/.fp-remote"
check "4 Flathub mpv installed" test -f "$HOME/.fp-installed"
again flatpak-mpv; check "4 reinstall without a terminal" same "$?.$(ls "$HOME/.fp-installed")" "0.$HOME/.fp-installed"
touch "$HOME/.offline"; again flatpak-mpv; check "4 reinstall without a network: left as it is" same "$?.$(ls "$HOME/.fp-installed")" "1.$HOME/.fp-installed"; rm -f "$HOME/.offline"
check "4 Flatpak mpv.conf written" has 'scripts-append=.*pushmpc.lua' "$HOME/.var/app/io.mpv.Mpv/config/mpv/mpv.conf"
runi uninstall; check "4 uninstall exits 0" same $? 0
check "4 Flathub mpv removed" test ! -e "$HOME/.fp-installed"
check "4 Flathub remote removed" test ! -e "$HOME/.fp-remote"
check "4 restored byte for byte" same "$(snap)" "$before"

# 4b. KDE on Wayland: a window rule per player found, asked once, gone with PushMPC; nothing on another desktop
kde() { export XDG_CURRENT_DESKTOP=ubuntu:KDE XDG_SESSION_TYPE=wayland; runi "$@"; unset XDG_CURRENT_DESKTOP XDG_SESSION_TYPE; }
kwin() { printf "$1" > "$HOME/.config/kwinrulesrc"; before=$(snap); kde install --kde-vrr yes; }   # <the user's file>
fresh; cp "$HOME/.stubbin/kodi" "$HOME/.stubbin/vlc"; rules=$HOME/.config/kwinrulesrc; mkdir -p "$HOME/.config"
runi install --kde-vrr yes; check "4b another desktop: no rule" test ! -e "$rules"; runi uninstall
before=$(snap); kde install < /dev/null; check "4b no terminal: not asked, no rule" same "$(grep -c 'not asked.*--kde-vrr yes' "$out").$(ls "$rules" 2>/dev/null)" 1.
kde install --kde-vrr yes; check "4b no file yet: a list, and a rule that forces adaptive sync by window class" same "$(sed -n '1,9p' "$rules" | tr '\n' '|')" \
    '[General]|count=7|rules=PushMPC-mpv,PushMPC-vlc,PushMPC-kodi,PushMPC-io.github.celluloid_player.Celluloid,PushMPC-org.kde.haruna,PushMPC-smplayer,PushMPC-mpc-qt||[PushMPC-mpv]|Description=PushMPC: variable refresh in a window|adaptivesync=true|adaptivesyncrule=2|wmclass=mpv|'
check "4b exact class match" has '^wmclassmatch=1' "$rules"
s1=$(snap); kde install < /dev/null; check "4b run again: the same, no question" same "$(snap).$(grep -c 'not asked.*kde' "$out")" "$s1.0"
kde install --kde-vrr no; check "4b a later No takes them out" test ! -e "$rules"
kde install < /dev/null; check "4b the No holds" same "$(grep -c 'not asked.*kde' "$out").$(ls "$rules" 2>/dev/null)" 0.
runi uninstall; check "4b restored byte for byte" same "$(snap)" "$before"
kwin '[General]\ncount=1\nrules=aa-1\n\n[aa-1]\nDescription=mine\nwmclass=foo\n'
check "4b Plasma 6.1 to 6.6: the user's list is extended" same "$(sed -n 2p "$rules").$(sed -n 3p "$rules" | grep -c '^rules=aa-1,PushMPC-mpv,PushMPC-')" count=8.1
printf '\n[bb-2]\nDescription=later\n' >> "$rules"; sed -i 's/^rules=\(.*\)/rules=\1,bb-2/; s/^count=8/count=9/' "$rules"
runi uninstall; check "4b a rule the user added since stays" same "$(tr '\n' '|' < "$rules")" '[General]|count=2|rules=aa-1,bb-2||[aa-1]|Description=mine|wmclass=foo||[bb-2]|Description=later|'
kwin '[General]\ncount=2\n\n[1]\nDescription=a\n\n[2]\nDescription=b\n'; check "4b an old numbered file: its rules are listed first" has '^rules=1,2,PushMPC-mpv' "$rules"; runi uninstall
kwin '[General]\nOrder=aa-1\n\n[aa-1]\nDescription=mine\n'
check "4b a newer KWin: no list, which would delete the user's rules" same "$(grep -c '^rules=\|^count=' "$rules").$(grep -c '^\[PushMPC-' "$rules")" 0.7
sed -i 's/^Order=.*/Order=PushMPC-vlc,aa-1,PushMPC-mpv/' "$rules"; runi uninstall; check "4b a newer KWin: restored byte for byte, its order too" same "$(snap)" "$before"
kwin '[aa-1]\nDescription=mine\n'; check "4b rules without a list: none is made" hasnot '^rules=' "$rules"; runi uninstall; check "4b and restored byte for byte" same "$(snap)" "$before"

# 5. no usable mpv, --flatpak no (and no terminal): nothing configured, clear message
fresh
runi install --flatpak no; check "5 install exits 0" same $? 0
check "5 says no player can use it" has 'no player can use it yet' "$out"
check "5 nothing installed from Flathub" test ! -e "$HOME/.fp-installed"
runi install < /dev/null; check "5 the No holds: not asked again" hasnot 'not asked' "$out"
runi uninstall
runi install < /dev/null; check "5 no terminal: not asked" has 'not asked: no terminal' "$out"
runi uninstall

# 6. edits after the install: only PushMPC's parts go, the user's edits stay
fresh
MPV_VS=1
mkdir -p "$HOME/.config/haruna" "$HOME/.kodi/userdata" "$HOME/.config/smplayer" "$HOME/.config/mpc-qt"
printf 'Counter=0\n' > "$HOME/.config/haruna/custom-commands.conf"
printf '[advanced]\nmplayer_additional_options=\n' > "$HOME/.config/smplayer/smplayer.ini"
runi install
printf '\n[Command_9]\nCommand=set volume 50\nType=startup\n' >> "$HOME/.config/haruna/custom-commands.conf"
sed -i 's#</playercorefactory>#<!-- mine -->\n</playercorefactory>#' "$HOME/.kodi/userdata/playercorefactory.xml"
sed -i 's#^mplayer_additional_options=\(.*\)#mplayer_additional_options=--fs \1#' "$HOME/.config/smplayer/smplayer.ini"
sed -i 's/"playerOpenMode"/"x"/' "$HOME/.config/mpc-qt/settings.json" 2>/dev/null
runi uninstall; check "6 uninstall exits 0" same $? 0
check "6 Haruna: PushMPC groups gone" hasnot 'PushMPC_' "$HOME/.config/haruna/custom-commands.conf"
check "6 Haruna: the user's later command kept" has 'Command=set volume 50' "$HOME/.config/haruna/custom-commands.conf"
check "6 Kodi: our parts gone" hasnot 'PushMPC' "$HOME/.kodi/userdata/playercorefactory.xml"
check "6 Kodi: the user's edit kept" has '<!-- mine -->' "$HOME/.kodi/userdata/playercorefactory.xml"
check "6 SMPlayer: our flags gone, --fs kept" same "$(grep '^mplayer_additional_options=' "$HOME/.config/smplayer/smplayer.ini")" 'mplayer_additional_options=--fs'
check "6 Kodi: created file kept as the user changed it" test -f "$HOME/.kodi/userdata/playercorefactory.xml"

# 8. mpv has VapourSynth but its VSScript cannot start Python: mpv.conf left alone (mpv would refuse to play), the
#    Flathub mpv offered instead
fresh
MPV_VS=1; MPV_VSFAIL=1; export MPV_VSFAIL
before=$(snap)
runi install --flatpak no; check "8 install exits 0" same $? 0
check "8 hint names the Python module" has 'python3-vapoursynth' "$out"
check "8 mpv.conf not created" test ! -e "$HOME/.config/mpv/mpv.conf"
check "8 falls back to the Flathub offer" has 'No mpv with VapourSynth found' "$out"
runi uninstall
check "8 nothing left" same "$(snap)" "$before"
MPV_VSFAIL=0

# 9. NVIDIA proprietary driver and a build with the fetcher: asked (answered ahead), fetched, removed on uninstall
fresh
mkdir -p "$HOME/fakeproc"; echo 'NVRM version: fake' > "$HOME/fakeproc/version"; PUSHMPC_NVIDIA_PROC=$HOME/fakeproc/version; export PUSHMPC_NVIDIA_PROC
printf '#!/bin/sh\necho "$*" >> "$HOME/fetch-calls.txt"\ncase "$*" in *--uninstall*) rm -rf "$HOME/.local/share/pushmpc/nvidia-vfx" ;; --download*) [ ! -f "$HOME/.offline" ] ;; *) mkdir -p "$HOME/.local/share/pushmpc/nvidia-vfx"; echo lib > "$HOME/.local/share/pushmpc/nvidia-vfx/libVideoFX.so" ;; esac\n' > "$pkg/nvidia-vfx-fetch.sh"
printf '{}\n' > "$pkg/nvidia-vfx-pin.json"; cp "$here/../../../scripts/pm_files.sh" "$here/../../../scripts/pm_names.sh" "$pkg/"; printf '#!/bin/sh\necho "$*" >> "$HOME/gate-calls.txt"\nls "$HOME/.local/share/pushmpc/nvidia-vfx" >> "$HOME/gate-calls.txt"\nexit 1\n' > "$pkg/parts/vsplugin/pushmpc-nvvfx-selftest"; chmod 755 "$pkg/parts/vsplugin/pushmpc-nvvfx-selftest"; pack
before=$(snap)
runi install --flatpak no --nvidia-vfx yes; check "9 install exits 0" same $? 0
check "9 fetcher run with the licence accepted" has '^--accept-nvidia-license$' "$HOME/fetch-calls.txt"
check "9 the card is asked once the runtime is there, and what it answers does not stop Setup" same "$(tr '\n' ' ' < "$HOME/gate-calls.txt" 2>/dev/null)" '--gate libVideoFX.so '
check "9 runtime in place" test -f "$HOME/.local/share/pushmpc/nvidia-vfx/libVideoFX.so"
check "9 self-test next to the plugin" test -f "$HOME/.local/share/pushmpc/vsplugin/pushmpc-nvvfx-selftest"
: > "$HOME/fetch-calls.txt"; again nvidia-vfx; check "9 reinstall without a terminal" same "$?.$(tr '\n' ' ' < "$HOME/fetch-calls.txt")" '0.--download --accept-nvidia-license --uninstall --accept-nvidia-license '
: > "$HOME/fetch-calls.txt"; touch "$HOME/.offline"; again nvidia-vfx; check "9 reinstall without a network: nothing taken out" same "$?.$(tr '\n' ' ' < "$HOME/fetch-calls.txt")$(ls "$HOME/.local/share/pushmpc/nvidia-vfx")" '1.--download --accept-nvidia-license libVideoFX.so'; rm -f "$HOME/.offline"
rm -rf "$HOME/.local/share/pushmpc/nvidia-vfx"
: > "$HOME/fetch-calls.txt"; again nvidia-vfx; check "9 an open question: nothing taken out" same "$?.$(cat "$HOME/fetch-calls.txt")" 1.
check "9 an open question: its record stays" has '"nvidia-vfx": {"status": "installed"' "$HOME/.local/share/pushmpc/components-state.json"
runi uninstall
check "9 fetcher run with --uninstall" has '^--uninstall$' "$HOME/fetch-calls.txt"
rm -f "$HOME/fetch-calls.txt" "$HOME/gate-calls.txt"
check "9 nothing left" same "$(snap)" "$before"
runi install --flatpak no --nvidia-vfx no
check "9 declined: fetcher not run" test ! -e "$HOME/fetch-calls.txt"
check "9 declined: says so" has "NVIDIA's video effects not downloaded" "$out"
runi uninstall
runi install --flatpak no < /dev/null
check "9 no terminal: not asked" has 'run again with --nvidia-vfx yes' "$out"
runi uninstall
rm -f "$pkg/nvidia-vfx-fetch.sh"
runi install --flatpak no --nvidia-vfx yes
check "9 build without the fetcher: no NVIDIA step" hasnot 'NVIDIA driver found' "$out"
runi uninstall
unset PUSHMPC_NVIDIA_PROC

# 10. the install state: a removed part stays removed at the next run, also when the file is damaged; asking for it brings it back
fresh
mkdir -p "$HOME/fakeproc"; echo x > "$HOME/fakeproc/version"; PUSHMPC_NVIDIA_PROC=$HOME/fakeproc/version; export PUSHMPC_NVIDIA_PROC
printf '#!/bin/sh\necho "$*" >> "$HOME/out-calls.txt"\n' > "$pkg/nvidia-vfx-fetch.sh"; printf '{}\n' > "$pkg/nvidia-vfx-pin.json"
d=$HOME/.local/share/pushmpc; st=$d/components-state.json
# an older Setup's files become records, one for each part, once
mkdir -p "$d"; printf 'vlc\npmml\n' > "$d/setup-state"; printf 'mpvconf|%s\nflatpak-mpv-installed\nnvvfx\n' "$HOME/.config/mpv/mpv.conf" > "$d/install-state"; touch "$HOME/.fp-installed"
runi install --yes; check "10 adopting exits 0" same $? 0
for p in vlc pmml mpv-players flatpak-mpv nvidia-vfx; do check "10 adopted: $p" has "\"$p\": {\"status\": \"installed\", \"by\": \"auto\"" "$st"; done
check "10 the old state file is gone" test ! -e "$d/setup-state"
"$pkg/pushmpc-components" run --op uninstall --id nvidia-vfx --install-dir "$d" --scripts "$pkg" --os linux > "$out" 2>&1
check "10 one part removed" has '"nvidia-vfx": {"status": "removed", "by": "user"' "$st"
rm -f "$HOME/out-calls.txt"; runi install --yes
check "10 removed part stays removed" test ! -e "$HOME/out-calls.txt"
printf '{"rec' > "$st"; runi install --yes
check "10 a damaged file keeps the removal" test ! -e "$HOME/out-calls.txt"
check "10 a damaged file keeps what we set up" has '"vlc": {"status": "installed"' "$st"
runi install --nvidia-vfx yes; check "10 asking for it brings it back" has '^--accept-nvidia-license$' "$HOME/out-calls.txt"
sh "$pkg/install.sh" part instal nvidia-vfx > "$out" 2>&1; check "10 a wrong verb is refused" same $? 64
unset PUSHMPC_NVIDIA_PROC

# 11. installed again and again: what the user changed in between is theirs at the uninstall and our part is gone; unchanged, every byte is back
vsc='#!/bin/sh\n[ "$1" = config ] || exit 1\nt=$XDG_CONFIG_HOME/vapoursynth/vapoursynth.toml\ngrep -qs /usr/lib/libvsscript "$t" && exit 0\nmkdir -p "${t%%/*}"\nprintf "\\"/usr/lib/libvsscript.so\\" = [\\"/usr/bin/python3\\"]\\n" >> "$t"\n'
hf=.config/haruna/custom-commands.conf; sf=.config/smplayer/smplayer.ini; qf=.config/mpc-qt/settings.json; kf=.kodi/userdata/playercorefactory.xml; vf=.config/vapoursynth/vapoursynth.toml; ff=.local/share/flatpak/overrides/io.mpv.Mpv
theirs() {   # <there | bare>: files with settings of the user's (no line end at a file's end, a blank one too many), or without the ones we set
    fresh; MPV_VS=1; touch "$HOME/.fp-installed"; printf "$vsc" > "$HOME/.stubbin/vapoursynth"; chmod +x "$HOME/.stubbin/vapoursynth"
    for f in "$hf" "$sf" "$qf" "$kf" "$vf" "$ff"; do mkdir -p "$HOME/${f%/*}"; done
    if [ "$1" = there ]; then
        printf '[Command_0]\nCommand=cycle pause\n\n\n' > "$HOME/$hf"; printf '[advanced]\nmplayer_additional_options=--volume-max=150\nother=1' > "$HOME/$sf"
        printf '{\n    "playerOpenMode": 0,\n    "tweaksMpvOptionsFileChkBox": false,\n    "tweaksMpvOptionsFilePath": ""\n}\n' > "$HOME/$qf"
        printf '<playercorefactory>\n  <players>\n    <player name="VLC"/>\n  </players>\n</playercorefactory>\n\n' > "$HOME/$kf"
        printf '"/opt/libvsscript.so" = ["/opt/python"]\n' > "$HOME/$vf"; printf '[Context]\nfilesystems=xdg-videos;\n' > "$HOME/$ff"
    else printf '[%%General]\nversion=1\n' > "$HOME/$sf"; printf '{\n    "playerOpenMode": 0\n}\n' > "$HOME/$qf"; printf '[Environment]\nA=b\n' > "$HOME/$ff"; fi
}
installs() { k=$1; while [ "$k" -gt 0 ]; do runi install; k=$((k - 1)); done; }
left() { grep -rlE 'PushMPC|pushmpc' "$HOME/.config" "$HOME/.kodi" "$HOME/.local/share/flatpak" 2>/dev/null | grep -v '\.pushmpc-backup$' | sed "s#$HOME/##" | tr '\n' ' '; }
for w in there bare; do for n in 1 3; do theirs $w; before=$(snap); installs $n; runi uninstall; after=$(snap); check "11 $n installs, settings $w: every byte is back" same "$after" "$before"; same "$after" "$before" || printf '%s\n' "$before" "$after" | sort | uniq -u; done; done
# 1, 3 = so many installs after the change; old = the record a second install wrote before this rule, which took the changed file for ours
for n in 0 2 old; do
    theirs there; installs 1
    printf '\n[Command_9]\nCommand=set volume 50\n' >> "$HOME/$hf"; sed -i 's/options=/options=--fs /' "$HOME/$sf"; sed -i 's/"playerOpenMode": 0/"playerOpenMode": 2/' "$HOME/$qf"
    sed -i 's#<player name="VLC"/>#<player name="VLC 2"/>#' "$HOME/$kf"; sed -i 's/^filesystems=.*/&xdg-music;/' "$HOME/$ff"
    if [ $n = old ]; then for f in "$hf" "$sf" "$qf" "$kf" "$ff"; do sha256sum "$HOME/$f" | cut -d' ' -f1 > "$HOME/$f.pushmpc-written"; done; else printf '"/mine.so" = ["/mine"]\n' >> "$HOME/$vf"; installs $n; fi
    runi uninstall
    check "11 changed, then installed $n: Haruna" same "$(grep -v '^$' "$HOME/$hf" | tr '\n' '|')" '[Command_0]|Command=cycle pause|[Command_9]|Command=set volume 50|'
    check "11 changed, then installed $n: SMPlayer" same "$(tr '\n' '|' < "$HOME/$sf")" '[advanced]|mplayer_additional_options=--fs --volume-max=150|other=1|'
    check "11 changed, then installed $n: MPC-QT" same "$(tr -d ' \n' < "$HOME/$qf")" '{"playerOpenMode":2,"tweaksMpvOptionsFileChkBox":false,"tweaksMpvOptionsFilePath":""}'
    check "11 changed, then installed $n: Kodi" same "$(tr -d '\n ' < "$HOME/$kf")" '<playercorefactory><players><playername="VLC2"/></players></playercorefactory>'
    check "11 changed, then installed $n: Flatpak's permissions" same "$(tr '\n' '|' < "$HOME/$ff")" '[Context]|filesystems=xdg-videos;xdg-music;|'
    [ $n = old ] || check "11 changed, then installed $n: VapourSynth's list" has '^"/mine.so"' "$HOME/$vf"
    check "11 changed, then installed $n: nothing of ours is left" same "$(left)" ''
done
# a vapoursynth.toml that the install made and the user changed since is theirs, whole
theirs bare; installs 1; check "11 vapoursynth.toml: made by the install" test -f "$HOME/$vf"; printf '"/mine.so" = ["/mine"]\n' >> "$HOME/$vf"; was=$(cat "$HOME/$vf"); runi uninstall
check "11 vapoursynth.toml, made by the install and changed since, stays as it is" same "$(cat "$HOME/$vf" 2>&1)" "$was"
# the user turned MPC-QT to an options file of their own, which gets the block at the next install
theirs bare; installs 1; mine=$HOME/mine.conf; printf 'volume=80\n' > "$mine"; sed -i "s#\(\"tweaksMpvOptionsFilePath\": \)\"[^\"]*\"#\1\"$mine\"#" "$HOME/$qf"
installs 2; check "11 MPC-QT turned to the user's own file: it has the block" has 'PushMPC managed' "$mine"; runi uninstall
check "11 MPC-QT stays turned to it, and the file is as it was" same "$(tr -d ' \n' < "$HOME/$qf") $(cat "$mine")" "{\"tweaksMpvOptionsFileChkBox\":true,\"tweaksMpvOptionsFilePath\":\"$mine\",\"playerOpenMode\":0} volume=80"

# 12. an uninstall that cannot finish: every file, its backup and its mark stay, it says so, and the next one ends where a whole one does. A step that fails; one that writes half onto
# a disk and says nothing (busybox's awk on a full one); a full disk (no file may get longer than 16 KB, or 8 by the shell)
kept() { snap | grep -F -e "$hf" -e "$qf" -e "$kf" $([ $how = half ] || printf -- '-e %s ' "$sf" "$ff"); }   # half: no awk writes SMPlayer's file and Flatpak's, they are done
longer() {   # the user's own since, longer than what is left of the disk
    long=$(printf '%2000s' x | tr ' ' y); l=0; while [ $l -lt 12 ]; do long=$long$(printf '%2000s' x | tr ' ' y); l=$((l + 1)); done
    printf '\n[Command_9]\nCommand=%s\n' "$long" >> "$HOME/$hf"; printf '\nmine=%s\n' "$long" >> "$HOME/$sf"; sed -i "s/\"playerOpenMode\": 0/\"playerOpenMode\": \"$long\"/" "$HOME/$qf"
    sed -i "s#<player name=\"VLC\"/>#<player name=\"$long\"/>#" "$HOME/$kf"; printf '[Environment]\nMINE=%s\n' "$long" >> "$HOME/$ff"; printf '# %s\n' "$long" >> "$HOME/.config/mpv/mpv.conf"
}
theirs there; installs 1; longer; runi uninstall; check "12 a whole one ends with 0" same $? 0; whole=$(snap)
for how in fails half full; do
    theirs there; installs 1; longer; was=$(kept)
    printf '#!/bin/sh\n[ %s != fails ] || exit 1\nif [ -f /dev/stdout ]; then "%s" "$@" | head -c 300; else exec "%s" "$@"; fi\n' $how "$(command -v awk)" "$(command -v awk)" > "$HOME/.stubbin/awk"
    printf '#!/bin/sh\nfor a in "$@"; do case $a in *tweaksMpvOptionsFile*|*filesystems*) exit 1 ;; esac; done\nexec "%s" "$@"\n' "$(command -v sed)" > "$HOME/.stubbin/sed"; [ $how = fails ] || rm "$HOME/.stubbin/sed"
    if [ $how = full ]; then rm "$HOME/.stubbin/awk"; (trap '' XFSZ; ulimit -f 16; runi uninstall); else chmod +x "$HOME/.stubbin/awk" "$HOME/.stubbin/"*; runi uninstall; fi
    check "12 $how: it does not say that it is done" test $? != 0; check "12 $how: every file stays as it is" same "$(kept)" "$was"; check "12 $how: said, with what to do" has 'Uninstall again to finish' "$out"
    rm -f "$HOME/.stubbin/awk" "$HOME/.stubbin/sed"; runi uninstall; check "12 $how: the next one ends with 0" same $? 0; check "12 $how: and where a whole one does" same "$(snap)" "$whole"
done
# a settings file that is a link into the user's own folder, and one that only they may read
theirs there; mkdir "$HOME/dots"; for f in "$hf" "$sf" "$qf" "$kf"; do mv "$HOME/$f" "$HOME/dots/${f##*/}"; ln -s "$HOME/dots/${f##*/}" "$HOME/$f"; done; chmod 600 "$HOME/dots/smplayer.ini"; before=$(snap)
installs 1; check "12 links: our part is in the linked file" has PushMPC "$HOME/dots/custom-commands.conf"; check "12 rights: nobody else may read it" same "$(stat -c %a "$HOME/dots/smplayer.ini")" 600; installs 1; runi uninstall
check "12 links: every byte is back" same "$(snap)" "$before"; check "12 links: they are links still" same "$(cd "$HOME" && ls -l "$hf" "$sf" "$qf" "$kf" | grep -c '^l')" 4; check "12 rights: as they were" same "$(stat -c %a "$HOME/dots/smplayer.ini")" 600

# 7. dry run writes nothing
fresh
MPV_VS=1
before=$(snap)
runi install --dry-run; check "7 dry run exits 0" same $? 0
check "7 dry run changes nothing" same "$(snap)" "$before"

echo "install.sh tests: $pass passed, $fail failed"
[ "$fail" = 0 ]
