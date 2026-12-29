#!/bin/sh
# PushMPC for Linux: user-level installer (no root, nothing outside your home folder). It puts PushMPC's VapourSynth
# plugin (pushmpc.Enhance: frame generation, scene-cut guard) into every mpv-based player it finds and takes it out
# again exactly.
#
#   ./install.sh [install]   [--flatpak ask|yes|no] [--nvidia-vfx ask|yes|no] [--yes] [--dry-run]
#   ./install.sh uninstall   [--keep-flatpak-mpv]
#   ./install.sh status
#   ./install.sh part install|uninstall flatpak-mpv|mpv-players|nvidia-vfx   one part's work, called by the component engine (parts.sh)
#
# Files: the plugin and pushmpc.vpy in ${XDG_DATA_HOME:-~/.local/share}/pushmpc/vsplugin; this script and
# mpv-integration.sh are copied to ${XDG_DATA_HOME:-~/.local/share}/pushmpc so "uninstall" works without the download.
# What it changes, each with a backup and an exact restore on uninstall (a file that changed since is only cleaned of
# PushMPC's part, and its backup is kept):
#   mpv (native)      ~/.config/mpv/mpv.conf: the marked PushMPC block (mpv-integration.sh), only when this mpv has
#                     VapourSynth (Arch, Fedora with RPM Fusion, ...; Ubuntu and Debian build mpv without it)
#   mpv (Flathub)     io.mpv.Mpv (it bundles VapourSynth): ~/.var/app/io.mpv.Mpv/config/mpv/mpv.conf, plus a Flatpak
#                     override that lets it read the plugin folder (read-only); the override file is backed up
#   no usable mpv     offers once to install io.mpv.Mpv from Flathub for your user (--flatpak yes|no answers ahead;
#                     the default without a terminal is no). Uninstall removes it again only if PushMPC installed it.
#   Celluloid         its "Load mpv configuration file" setting (GSettings mpv-config-enable / mpv-config-file)
#   Haruna            startup custom commands in ~/.config/haruna/custom-commands.conf (groups PushMPC_*)
#   SMPlayer          [advanced] mplayer_additional_options in ~/.config/smplayer/smplayer.ini
#   MPC-QT            Options > Tweaks "mpv options file" in ~/.config/mpc-qt/settings.json
#   Jellyfin MPV Shim, Plex-MPV-Shim   the block in the mpv.conf beside their conf.json
#   Jellyfin Desktop  the block in ~/.local/share/jellyfin-desktop/profiles/<id>/mpv.conf (system libmpv)
#   NVIDIA (proprietary driver only)   after you accept NVIDIA's licence (asked once; --nvidia-vfx yes|no answers ahead),
#                     nvidia-vfx-fetch.sh downloads NVIDIA's Video Effects runtime (RTX Video Super Resolution, RTX Video
#                     HDR, frame generation) from NVIDIA's package index, checked against pinned SHA-256s, into
#                     ~/.local/share/pushmpc/nvidia-vfx; uninstall removes it. pushmpc-nvvfx-selftest sits next to the plugin.
#   Kodi (native)     ~/.kodi/userdata/playercorefactory.xml: mpv (or the Flathub mpv) as the external player
#                     for every video, in marked parts
#   KDE (Wayland)     a window rule per player found (~/.config/kwinrulesrc) that lets it use variable refresh in a window,
#                     asked once (--kde-vrr yes|no answers ahead)
# Environment for tests: HOME, XDG_*; PUSHMPC_SRC (folder with vsplugin/ and mpv-integration.sh; default: next to
# this script); PUSHMPC_NO_PATH=1 ignores players on PATH. Exit code 0 = done (players that could not be set up are
# reported, not errors).
set -u

BEGIN_MARK='# >>> PushMPC managed: do not edit between these lines (PushMPC uninstall removes them)'
XML_BEGIN='<!-- >>> PushMPC managed: PushMPC uninstall removes this -->'
XML_END='<!-- <<< PushMPC managed -->'
FLATPAK_MPV=io.mpv.Mpv

action=install; id=''
case ${1:-} in install|uninstall|status) action=$1; shift ;; part) action=part; verb=${2:-}; id=${3:-}; set -- ${PUSHMPC_PART_OPTS:-} ${4:+"$4"} ;; esac   # part <verb> <id> [--yes]: the engine's call
opts=$*; choices=''
flatpak_answer=ask; nvvfx_answer=ask; kwin_answer=ask; yes=0; dry=0; keep_fp=0
while [ $# -gt 0 ]; do
    case $1 in
        --flatpak) flatpak_answer=$2; case $2 in no) choices="$choices,flatpak-mpv=removed" ;; yes) choices="$choices,flatpak-mpv=wanted" ;; esac; shift 2 ;;
        --nvidia-vfx) nvvfx_answer=$2; case $2 in no) choices="$choices,nvidia-vfx=removed" ;; yes) choices="$choices,nvidia-vfx=wanted" ;; esac; shift 2 ;;
        --kde-vrr) kwin_answer=$2; shift 2 ;;
        --yes|-y) yes=1; shift ;;
        --dry-run) dry=1; shift ;;
        --keep-flatpak-mpv) keep_fp=1; shift ;;
        -h|--help) sed -n '2,35p' "$0"; exit 0 ;;
        *) echo "install.sh: unknown option $1" >&2; exit 2 ;;
    esac
done

here=$(cd "$(dirname "$0")" && pwd)
os=Linux
src=${PUSHMPC_SRC:-$here}
cfg=${XDG_CONFIG_HOME:-}; case $cfg in /*) ;; *) cfg=$HOME/.config ;; esac
data=${XDG_DATA_HOME:-}; case $data in /*) ;; *) data=$HOME/.local/share ;; esac
pm=$data/pushmpc
plugdir=$pm/vsplugin
script=$plugdir/pushmpc.vpy
state=$pm/install-state
mi=$pm/mpv-integration.sh
fpdata=$HOME/.var/app

say() { printf '%s\n' "$*"; }
warn() { printf 'warning: %s\n' "$*"; }
run() { if [ "$dry" = 1 ]; then say "would: $*"; else "$@"; fi; }
have() { [ "${PUSHMPC_NO_PATH:-0}" = 1 ] && [ "${2:-}" != stub ] && return 1; command -v "$1" >/dev/null 2>&1; }
sha() { sha256sum "$1" 2>/dev/null | cut -d' ' -f1; }
record() { [ "$dry" = 1 ] && return 0; mkdir -p "$pm"; grep -q -F -x "$*" "$state" 2>/dev/null || printf '%s\n' "$*" >> "$state"; }
recorded() { [ -f "$state" ] && grep -q -F -x "$*" "$state"; }

# ------------------------------------------------------------------------------------------------ backups
# backup_once FILE: FILE.pushmpc-backup (a copy) or FILE.pushmpc-absent (file | created-dir), once
backup_once() {
    [ -e "$1.pushmpc-backup" ] || [ -e "$1.pushmpc-absent" ] && return 0
    [ "$dry" = 1 ] && return 0
    if [ -f "$1" ]; then cp -p "$1" "$1.pushmpc-backup"
    else d=$(dirname "$1"); how=file; [ -d "$d" ] || { how=created-dir; mkdir -p "$d"; }; printf '%s' "$how" > "$1.pushmpc-absent"; fi
}
mark_written() { [ "$dry" = 1 ] || sha "$1" > "$1.pushmpc-written"; }
# restore_file FILE REVERT_CMD: the exact copy when FILE is still what PushMPC wrote, else REVERT_CMD FILE (PushMPC's
# part only; the backup stays)
restore_file() {
    f=$1; rev=$2
    if [ ! -e "$f.pushmpc-written" ]; then return 0; fi
    if [ -f "$f" ] && [ "$(sha "$f")" = "$(cat "$f.pushmpc-written")" ]; then
        if [ -f "$f.pushmpc-backup" ]; then run cp -p "$f.pushmpc-backup" "$f"; run rm -f "$f.pushmpc-backup"; say "  $f: restored exactly"
        elif [ -f "$f.pushmpc-absent" ]; then
            how=$(cat "$f.pushmpc-absent"); run rm -f "$f" "$f.pushmpc-absent"
            [ "$how" = created-dir ] && [ "$dry" = 0 ] && rmdir "$(dirname "$f")" 2>/dev/null
            say "  $f: removed (PushMPC had created it)"
        fi
    elif [ -f "$f" ]; then
        [ "$dry" = 1 ] || "$rev" "$f"
        run rm -f "$f.pushmpc-absent"
        say "  $f: PushMPC's part removed (the file changed since; backup kept at $f.pushmpc-backup if any)"
    fi
    run rm -f "$f.pushmpc-written"
}

# ------------------------------------------------------------------------------------------------ the block as options
vf_option() {
    case $1 in *']'*) n=$(printf '%s' "$1" | wc -c | tr -d ' '); q="%$n%$1" ;; *) q="[$1]" ;; esac
    printf '@pushmpc:vapoursynth=file=%s:buffered-frames=8:concurrent-frames=2' "$q"
}
mpvconf() { sh "$mi" "$1" --conf "$2" --script "$3" $( [ "$dry" = 1 ] && echo --dry-run ) ${4:-} | sed 's/^/  /'; }
# a value for mpv's options: plain when simple, else %n% (byte length) quoted
cfg_quote() { case $1 in *[!A-Za-z0-9_./:-]*) printf '%%%s%%%s' "$(printf '%s' "$1" | wc -c | tr -d ' ')" "$1" ;; *) printf '%s' "$1" ;; esac; }

# ------------------------------------------------------------------------------------------------ detection
native_mpv_vs() { have mpv && mpv --no-config --vf=help 2>/dev/null | grep -q vapoursynth; }
flatpak_mpv() { have flatpak && flatpak info "$FLATPAK_MPV" >/dev/null 2>&1; }

# ------------------------------------------------------------------------------------------------ VapourSynth's Python link
# VapourSynth R73 and newer: VSScript (the library mpv loads) finds Python through
# ${XDG_CONFIG_HOME:-~/.config}/vapoursynth/vapoursynth.toml, which `vapoursynth config` writes. VSScript tries to run
# that itself, but where the command is not on PATH (seen on Arch in CI) mpv fails with "Python executable and library
# path couldn't be determined". So the installer runs it (the file is backed up and restored like the others).
vs_config() {
    if have vapoursynth stub; then c='vapoursynth config'
    elif python3 -c 'import vapoursynth, vapoursynth._utils' >/dev/null 2>&1; then c='python3 -m vapoursynth config'
    else return 0; fi
    t=$cfg/vapoursynth/vapoursynth.toml
    [ -f "$t" ] && [ ! -e "$t.pushmpc-written" ] && grep -q . "$t" && before=$(sha "$t") || before=''
    backup_once "$t"
    [ "$dry" = 1 ] && { say "would: run $c"; return 0; }
    XDG_CONFIG_HOME=$cfg $c >/dev/null 2>&1 || { say "  VapourSynth: '$c' failed; mpv may not find Python (run it yourself if mpv says so)"; }
    # `vapoursynth config` keys its entry by the VSScript library inside the Python package; a distribution's mpv may
    # load another copy (e.g. /usr/lib/libvapoursynth-script.so). VSScript looks up the library it was loaded from,
    # so the same Python entry is added under that library's path too.
    if [ -f "$t" ] && have mpv; then
        rest=$(grep '^"' "$t" | tail -n 1 | sed 's/^"[^"]*"//')
        # every VSScript library on the system (the one mpv links or opens is among them), each under its own path, as
        # written (VSScript compares the path it was loaded from, /lib64/ folded into /lib/) and resolved
        for vs_lib in $( { ldd "$(command -v mpv)" 2>/dev/null; /sbin/ldconfig -p 2>/dev/null || ldconfig -p 2>/dev/null; } | grep -o '/[^ ]*lib\(vapoursynth-script\|vsscript\)\.so[^ ]*' ) \
                      $(find /usr/lib /usr/lib64 /usr/local/lib -maxdepth 4 \( -name 'libvapoursynth-script.so*' -o -name 'libvsscript.so*' \) 2>/dev/null); do
            for key in "$vs_lib" "$(readlink -f "$vs_lib")"; do
                key=$(printf '%s' "$key" | sed 's#/lib64/#/lib/#')
                [ -n "$rest" ] && [ -n "$key" ] || continue
                grep -qF "\"$key\"" "$t" && continue
                printf '"%s"%s\n' "$key" "$rest" >> "$t"
                say "  VapourSynth: the same Python entry for $key"
            done
        done
    fi
    if [ -f "$t" ] && [ "$(sha "$t")" != "$before" ]; then mark_written "$t"; record "file|vsconfig|$t"; say "  VapourSynth: Python registered for VSScript ($t)"
    else rm -f "$t.pushmpc-backup"; [ -f "$t.pushmpc-absent" ] && { how=$(cat "$t.pushmpc-absent"); rm -f "$t.pushmpc-absent"; [ "$how" = created-dir ] && rmdir "$(dirname "$t")" 2>/dev/null; }; fi
    return 0
}
vsconfig_revert() { return 0; }
# the native mpv can run PushMPC's script (VapourSynth is there and its Python starts); sets st (vs_selftest)
native_mpv_ok() { native_mpv_vs || return 1; vs_config; vs_selftest; st=$?; [ "$st" != 1 ]; }
# PushMPC's native hook (setup.sh's part native) is in this mpv's mpv.conf: the VapourSynth block is then not added (never both)
hooked() { [ -f "$pm/mpvnative-installer/pushmpc-native.sh" ]; }
# mpv's VapourSynth filter on a generated picture: 0 = it runs, 1 = it cannot start (VSScript / Python), 2 = unknown
vs_selftest() {
    d=$(mktemp -d 2>/dev/null || echo "${TMPDIR:-/tmp}/pushmpc-vstest.$$"); mkdir -p "$d"
    printf 'video_in.set_output()\n' > "$d/t.vpy"
    mpv --no-config --vo=null --ao=null --frames=2 --vf="vapoursynth=file=[$d/t.vpy]" 'av://lavfi:testsrc=size=160x120:rate=24' > "$d/out" 2>&1; rc=$?
    vs_msg=$(grep -i 'vapoursynth\]' "$d/out" | grep -iv 'concurrent requests' | head -n 1)
    r=2
    if [ "$rc" = 0 ]; then r=0
    elif grep -qi 'Failed to initialize VapourSynth\|Creating filter .vapoursynth. failed\|libvapoursynth' "$d/out"; then r=1; fi
    rm -rf "$d"
    return $r
}
vs_hint() {
    say "  mpv's VapourSynth cannot start Python: ${vs_msg:-unknown error}"
    say "  Install your distribution's VapourSynth Python module (Fedora: sudo dnf install python3-vapoursynth;"
    say "  Debian/Ubuntu: python3-vapoursynth), run 'vapoursynth config' once, then run this installer again."
}

# ------------------------------------------------------------------------------------------------ Flatpak override
fp_overrides() { printf '%s/flatpak/overrides/%s' "$data" "$FLATPAK_MPV"; }
fp_allow() {
    o=$(fp_overrides)
    backup_once "$o"
    run flatpak override --user --filesystem="$pm:ro" "$FLATPAK_MPV"
    [ -f "$o" ] && mark_written "$o"
}
fp_revert() { flatpak override --user --nofilesystem="$pm" "$FLATPAK_MPV" 2>/dev/null; sed -i "s#;\?!\?$pm\(:ro\)\?;\?##" "$1" 2>/dev/null; return 0; }

# ------------------------------------------------------------------------------------------------ Celluloid (GSettings)
CEL=io.github.celluloid-player.Celluloid
celluloid_install() {
    conf=$1
    gsettings list-keys "$CEL" >/dev/null 2>&1 || { say "  Celluloid: its settings schema is not installed (Flatpak Celluloid?): not changed"; return 0; }
    en=$(gsettings get "$CEL" mpv-config-enable); file=$(gsettings get "$CEL" mpv-config-file)
    if [ "$file" = "'file://$conf'" ]; then say "  Celluloid: already set up"; return 0; fi
    if [ "$en" = true ] && [ "$file" != "''" ]; then
        path=$(printf '%s' "$file" | sed "s/^'//; s/'\$//; s#^file://##")
        say "  Celluloid already loads $path: the block goes there"
        mpvconf install "$path" "$script"; record "celluloid-userfile|$path"; return 0
    fi
    recorded "celluloid|$en|$file" || record "celluloid|$en|$file"
    run gsettings set "$CEL" mpv-config-file "file://$conf"
    run gsettings set "$CEL" mpv-config-enable true
    say "  Celluloid: Load mpv configuration file = $conf"
}
celluloid_uninstall() {
    en=$1; file=$2
    if [ "$(gsettings get "$CEL" mpv-config-file 2>/dev/null)" = "'file://$cfg/mpv/mpv.conf'" ]; then
        run gsettings set "$CEL" mpv-config-enable "$en"
        if [ "$file" = "''" ]; then run gsettings reset "$CEL" mpv-config-file; else run gsettings set "$CEL" mpv-config-file "$(printf '%s' "$file" | sed "s/^'//; s/'\$//")"; fi
        say "  Celluloid: settings put back"
    else say "  Celluloid: its mpv config setting changed since: left as it is"; fi
}

# ------------------------------------------------------------------------------------------------ Haruna (custom commands)
haruna_cmds() {
    printf '[PushMPC_1]\nCommand=vf append %s\nOrder=900\nOsdMessage=\nSetOnStartup=true\nType=startup\n\n' "$(vf_option "$script")"
    printf '[PushMPC_2]\nCommand=set hwdec auto-copy\nOrder=901\nOsdMessage=\nSetOnStartup=true\nType=startup\n\n'
    printf '[PushMPC_3]\nCommand=set hr-seek-framedrop no\nOrder=902\nOsdMessage=\nSetOnStartup=true\nType=startup\n\n'
    printf '[PushMPC_4]\nCommand=set interpolation no\nOrder=903\nOsdMessage=\nSetOnStartup=true\nType=startup\n'
}
haruna_strip() { awk '/^\[/ { skip = ($0 ~ /^\[PushMPC_[0-9]+\]$/) } !skip' "$1"; }
haruna_install() {
    f=$cfg/haruna/custom-commands.conf
    backup_once "$f"
    [ "$dry" = 1 ] && { say "would: add the PushMPC startup commands to $f"; return 0; }
    tmp=$f.pushmpc-tmp
    { if [ -f "$f" ] && [ -s "$f" ]; then haruna_strip "$f" | awk '{ l[NR] = $0 } END { n = NR; while (n > 0 && l[n] == "") n--; for (i = 1; i <= n; i++) print l[i]; if (n) print "" }'; fi; haruna_cmds; } > "$tmp" && mv "$tmp" "$f"
    mark_written "$f"; record "file|haruna|$f"
    say "  Haruna: startup commands PushMPC_1..4 in $f"
}
haruna_revert() { haruna_strip "$1" > "$1.pushmpc-tmp" && mv "$1.pushmpc-tmp" "$1"; }

# ------------------------------------------------------------------------------------------------ SMPlayer (ini)
sm_flags() { printf -- '--scripts-append=%s --script-opts-append=pushmpc-vpy=%s --hwdec=auto-copy --hr-seek-framedrop=no --interpolation=no' "$(cfg_quote "$plugdir/pushmpc.lua")" "$(cfg_quote "$script")"; }
smplayer_install() {
    f=$cfg/smplayer/smplayer.ini
    [ -f "$f" ] || { say "  SMPlayer: start it once (it writes $f), then run this again"; return 0; }
    backup_once "$f"
    [ "$dry" = 1 ] && { say "would: add the PushMPC options to $f"; return 0; }
    flags=$(sm_flags)
    awk -v flags="$flags" '
        function out_key() { print "mplayer_additional_options=" flags; done = 1 }
        /^\[/ { if (insec && !done) out_key(); insec = ($0 == "[advanced]"); seen = seen || insec; print; next }
        insec && /^mplayer_additional_options=/ { v = substr($0, 28); i = index(v, flags); if (i) v = substr(v, 1, i - 1) substr(v, i + length(flags));
            gsub(/^ +| +$/, "", v); print "mplayer_additional_options=" (v == "" ? "" : v " ") flags; done = 1; next }
        { print }
        END { if (insec && !done) out_key(); else if (!seen) { print ""; print "[advanced]"; out_key() } }' "$f" > "$f.pushmpc-tmp" && mv "$f.pushmpc-tmp" "$f"
    mark_written "$f"; record "file|smplayer|$f"
    say "  SMPlayer: options added to $f"
}
smplayer_revert() {
    flags=$(sm_flags)
    awk -v flags="$flags" '/^mplayer_additional_options=/ { i = index($0, flags); if (i) { $0 = substr($0, 1, i - 1) substr($0, i + length(flags)); sub(/ +$/, "") } } { print }' "$1" > "$1.pushmpc-tmp" && mv "$1.pushmpc-tmp" "$1"
}

# ------------------------------------------------------------------------------------------------ MPC-QT (settings.json)
qt_own=$pm/mpc-qt-mpv.conf
mpcqt_install() {
    f=$cfg/mpc-qt/settings.json
    if [ -f "$f" ] && grep -q '"tweaksMpvOptionsFileChkBox": *true' "$f"; then
        path=$(sed -n 's/.*"tweaksMpvOptionsFilePath": *"\([^"]*\)".*/\1/p' "$f" | head -n 1)
        [ -n "$path" ] || path=$cfg/mpv/mpv.conf
        if [ "$path" = "$qt_own" ]; then mpvconf install "$qt_own" "$script" --direct; say "  MPC-QT: already set up"; return 0; fi
        say "  MPC-QT already reads $path: the block goes there"
        mpvconf install "$path" "$script" --direct; record "mpcqt-userfile|$path"; return 0
    fi
    # MPC-QT reads its options file after start-up, when no script can be loaded any more: the vf line itself
    mpvconf install "$qt_own" "$script" --direct; record "mpvconf|$qt_own"
    backup_once "$f"
    [ "$dry" = 1 ] && { say "would: turn on MPC-QT's mpv options file ($qt_own)"; return 0; }
    if [ -f "$f" ] && grep -q '"tweaksMpvOptionsFileChkBox"' "$f"; then
        sed -e 's/"tweaksMpvOptionsFileChkBox": *false/"tweaksMpvOptionsFileChkBox": true/' \
            -e "s#\"tweaksMpvOptionsFilePath\": *\"[^\"]*\"#\"tweaksMpvOptionsFilePath\": \"$qt_own\"#" "$f" > "$f.pushmpc-tmp" && mv "$f.pushmpc-tmp" "$f"
        grep -q '"tweaksMpvOptionsFilePath"' "$f" || sed -i "s#\"tweaksMpvOptionsFileChkBox\": true#\"tweaksMpvOptionsFileChkBox\": true,\n    \"tweaksMpvOptionsFilePath\": \"$qt_own\"#" "$f"
    elif [ -f "$f" ] && grep -q '{' "$f"; then
        sed "0,/{/s#{#{\n    \"tweaksMpvOptionsFileChkBox\": true,\n    \"tweaksMpvOptionsFilePath\": \"$qt_own\",#" "$f" > "$f.pushmpc-tmp" && mv "$f.pushmpc-tmp" "$f"
    else
        printf '{\n    "tweaksMpvOptionsFileChkBox": true,\n    "tweaksMpvOptionsFilePath": "%s"\n}\n' "$qt_own" > "$f"
    fi
    mark_written "$f"; record "file|mpcqt|$f"
    say "  MPC-QT: Options > Tweaks > mpv options file = $qt_own"
}
mpcqt_revert() {
    # the values before PushMPC, from the backup (absent keys: the switch off, no path)
    b=$1.pushmpc-backup
    oc=false; op=''
    if [ -f "$b" ]; then
        grep -q '"tweaksMpvOptionsFileChkBox": *true' "$b" && oc=true
        op=$(sed -n 's/.*"tweaksMpvOptionsFilePath": *"\([^"]*\)".*/\1/p' "$b" | head -n 1)
    fi
    sed -e "s/\"tweaksMpvOptionsFileChkBox\": *true/\"tweaksMpvOptionsFileChkBox\": $oc/" \
        -e "s#\"tweaksMpvOptionsFilePath\": *\"$qt_own\"#\"tweaksMpvOptionsFilePath\": \"$op\"#" "$1" > "$1.pushmpc-tmp" && mv "$1.pushmpc-tmp" "$1"
}

# ------------------------------------------------------------------------------------------------ Kodi (playercorefactory.xml)
kodi_player() {
    # $1 = executable, $2 = arguments before the file
    printf '%s\n' "$XML_BEGIN" \
        '<player name="PushMPC mpv" type="ExternalPlayer" audio="false" video="true">' \
        "  <filename>$1</filename>" \
        "  <args>$2\"{1}\" --fs --force-window=immediate</args>" \
        '  <hidexbmc>false</hidexbmc>' '  <hideconsole>true</hideconsole>' '  <warpcursor>none</warpcursor>' \
        '</player>' "$XML_END"
}
kodi_rules() { printf '%s\n' "$XML_BEGIN" '<rules action="prepend">' '  <rule video="true" player="PushMPC mpv"/>' '</rules>' "$XML_END"; }
kodi_strip() { awk -v b="$XML_BEGIN" -v e="$XML_END" '{ t = $0; sub(/^[ \t]+/, "", t) } t == b { skip = 1; next } skip && t == e { skip = 0; next } !skip' "$1"; }
kodi_install() {
    exe=$1; pre=$2
    f=$HOME/.kodi/userdata/playercorefactory.xml
    backup_once "$f"
    [ "$dry" = 1 ] && { say "would: add the PushMPC mpv player to $f"; return 0; }
    pl=$(kodi_player "$exe" "$pre" | sed 's/^/    /')
    ru=$(kodi_rules | sed 's/^/  /')
    if [ ! -s "$f" ]; then
        printf '<?xml version="1.0" encoding="UTF-8"?>\n<playercorefactory>\n  <players>\n%s\n  </players>\n%s\n</playercorefactory>\n' "$pl" "$ru" > "$f"
    else
        base=$(kodi_strip "$f")
        if ! printf '%s\n' "$base" | grep -q '<playercorefactory'; then say "  Kodi: $f has no <playercorefactory>: not changed"; return 0; fi
        if printf '%s\n' "$base" | grep -q '<players>'; then
            printf '%s\n' "$base" | awk -v pl="$pl" -v ru="$ru" '
                !p && /<players>/ { print; print pl; p = 1; next }
                /<\/playercorefactory>/ { print ru } { print }' > "$f.pushmpc-tmp"
        else
            plw=$(printf '  %s\n  <players>\n%s\n  </players>\n  %s' "$XML_BEGIN" "$(kodi_player "$exe" "$pre" | sed '1d;$d' | sed 's/^/    /')" "$XML_END")
            printf '%s\n' "$base" | awk -v plw="$plw" -v ru="$ru" '/<\/playercorefactory>/ { print plw; print ru } { print }' > "$f.pushmpc-tmp"
        fi
        mv "$f.pushmpc-tmp" "$f"
    fi
    mark_written "$f"; record "file|kodi|$f"
    say "  Kodi: videos play in $exe $pre(external player, $f)"
}
kodi_revert() { kodi_strip "$1" > "$1.pushmpc-tmp" && mv "$1.pushmpc-tmp" "$1"; }

# ------------------------------------------------------------------------------------------------ NVIDIA Video Effects runtime
# Only with NVIDIA's own driver (/proc/driver/nvidia exists; nouveau has none) and when this build carries the fetcher.
nvproc=${PUSHMPC_NVIDIA_PROC:-/proc/driver/nvidia/version}
ask_nvvfx() {
    [ "$nvvfx_answer" = yes ] || [ "$yes" = 1 ] || [ -d "$pm/nvidia-vfx" ] && return 0
    [ -t 0 ] || { say "  (not asked: no terminal; run again with --nvidia-vfx yes to accept NVIDIA's licence and download it)"; return 3; }
    say ''
    say "Your NVIDIA graphics card can use NVIDIA's own video enhancement: RTX Video Super Resolution, RTX Video HDR"
    say "and frame generation. PushMPC may not ship NVIDIA's files, so they are downloaded from NVIDIA's package index"
    say "(pypi.nvidia.com), checked against fixed SHA-256 checksums and kept in $pm/nvidia-vfx."
    say "They come under NVIDIA's licence (NVIDIA Software License Agreement and the Product-Specific Terms for NVIDIA"
    say "AI Products). Without them PushMPC still works with its own frame generation."
    printf "Accept NVIDIA's licence and download NVIDIA's video effects now? [y/N] "
    read -r a || a=n
    case $a in y|Y|yes|Yes) return 0 ;; *) return 4 ;; esac
}
# asked before the part is taken out to be set up anew: what it needs is agreed to and here
nvidia_vfx_ask() { nvvfx_agreed && sh "$f" --download --accept-nvidia-license; }
nvvfx_agreed() {
    f=$src/nvidia-vfx-fetch.sh; [ -f "$f" ] || f=$src/scripts/nvidia-vfx-fetch.sh
    [ -f "$f" ] && [ -e "$nvproc" ] || return 3
    say "NVIDIA driver found:"
    ask_nvvfx; rc=$?
    [ "$rc" = 0 ] || say "  NVIDIA's video effects not downloaded (PushMPC's own frame generation is used)"
    return $rc
}
nvidia_vfx_install() {
    nvvfx_agreed || return $?
    [ "$dry" = 1 ] && { say "would: sh $pm/nvidia-vfx-fetch.sh --accept-nvidia-license"; return 0; }
    mkdir -p "$pm"; [ "$f" = "$pm/nvidia-vfx-fetch.sh" ] || cp "$f" "${f%-fetch.sh}-pin.json" "${f%/*}/pm_files.sh" "${f%/*}/pm_names.sh" "$pm/"
    sh "$pm/nvidia-vfx-fetch.sh" --accept-nvidia-license; rc=$?
    case $rc in
        0) say "  NVIDIA's video effects installed ($pm/nvidia-vfx)" ;;
        3) say "  NVIDIA publishes no video effects runtime for this processor type: PushMPC's own frame generation is used" ;;
        *) say "  NVIDIA's video effects could not be installed (exit $rc): PushMPC's own frame generation is used; run this again later" ;;
    esac
    return $rc
}
nvidia_vfx_uninstall() {
    say "NVIDIA's video effects:"
    [ ! -f "$pm/nvidia-vfx-fetch.sh" ] || sh "$pm/nvidia-vfx-fetch.sh" --uninstall || return 1
    rm -f "$pm/nvidia-vfx-fetch.sh" "$pm/nvidia-vfx-pin.json" "$pm/pm_files.sh" "$pm/pm_names.sh"
}

# ------------------------------------------------------------------------------------------------ KDE: variable refresh in a window
# KWin (Plasma 6.1 and newer) varies the refresh rate for full-screen windows, and for a window when a window rule says so.
# kwinrulesrc holds one group per rule (keys and values: KWin's rulesettings.kcfg and rules.h). Up to Plasma 6.6 [General] lists the
# groups (count, rules); newer KWins take every group ("Order" sorts them) and delete each group a "rules" list does not name.
# So a list is only extended, or made where there is no rule yet.
kwin_text() {   # <file> [<window class>...]: the file with PushMPC's own rules out, then one per class in
    kf=$1; shift; [ -f "$kf" ] || kf=/dev/null
    awk -v ours="$*" '
        function users(s,   i, n, p, out) { n = split(s, p, ","); for (i = 1; i <= n; i++) if (p[i] !~ /^PushMPC-/) out = out (out == "" ? "" : ",") p[i]; return out }
        /^\[/ { group = $0; mine = group ~ /^\[PushMPC-/; if (!mine && group != "[General]" && group !~ /^\[\$/) other = 1 }
        mine { next }
        group == "[General]" && /^count=/ { count = substr($0, 7) + 0; countat = m + 1 }
        group == "[General]" && /^rules=/ { list = substr($0, 7); listat = m + 1 }
        group == "[General]" && /^Order=/ { other = 1; $0 = "Order=" users(substr($0, 7)) }
        { text[++m] = $0; if ($0 == "[General]") general = m }
        END {
            while (m && text[m] == "") m--
            if (!listat) for (i = 1; i <= count; i++) list = list (i > 1 ? "," : "") i
            list = users(list); n = split(ours, class, " ")
            if (listat || countat || !other) for (i = 1; i <= n; i++) list = list (list == "" ? "" : ",") "PushMPC-" class[i]
            lists = list == "" ? "" : "count=" split(list, p, ",") "\nrules=" list
            if (lists != "" && !general) print "[General]\n" lists (m ? "\n" : "")
            for (i = 1; i <= m; i++) {
                if (i == listat) { if (lists != "") print lists } else if (i != countat) print text[i]
                if (i == general && !listat && lists != "") print lists
            }
            for (i = 1; i <= n; i++) print "\n[PushMPC-" class[i] "]\nDescription=PushMPC: variable refresh in a window\nadaptivesync=true\nadaptivesyncrule=2\nwmclass=" class[i] "\nwmclassmatch=1"
        }' "$kf"
}
kwin_write() {   # [<window class>...]; a file left without any rule goes
    run mkdir -p "$cfg"; [ "$dry" = 1 ] && { say "would: window rules in $cfg/kwinrulesrc for: $*"; return 0; }
    new=$(kwin_text "$cfg/kwinrulesrc" "$@") || return 1
    if printf '%s\n' "$new" | grep -q -v -E '^(\[General\])?$'; then printf '%s\n' "$new" > "$cfg/kwinrulesrc"; else rm -f "$cfg/kwinrulesrc"; fi
    ! have dbus-send stub || dbus-send --session --type=method_call --dest=org.kde.KWin /KWin org.kde.KWin.reconfigure >/dev/null 2>&1
    return 0
}
ask_kwin() {
    [ "$kwin_answer" = yes ] && return 0
    [ -t 0 ] || { say "  (not asked: no terminal; run again with --kde-vrr yes to add it)"; return 3; }
    say "KDE varies your display's refresh rate (VRR) for full-screen players only. PushMPC can add a KDE window rule for"
    say "each player it found, so that it also works in a window. The rules are removed again with PushMPC."
    printf 'Add the window rules? [y/N] '
    read -r a || a=n
    case $a in y|Y|yes|Yes) return 0 ;; *) return 4 ;; esac
}
kwin_rules() {
    case ":${XDG_CURRENT_DESKTOP:-}:${XDG_SESSION_TYPE:-}:" in *:KDE:*wayland:) ;; *) return 0 ;; esac
    classes=''
    for p in mpv=mpv vlc=vlc kodi=kodi celluloid=io.github.celluloid_player.Celluloid haruna=org.kde.haruna smplayer=smplayer mpc-qt=mpc-qt; do
        if have "${p%%=*}" || { [ "$p" = mpv=mpv ] && flatpak_mpv; }; then classes="$classes ${p#*=}"; fi
    done
    [ "$kwin_answer" != no ] || { undo '^kwin-(rules|no)$'; record kwin-no; }
    [ -n "$classes" ] && { [ "$kwin_answer" = yes ] || ! recorded kwin-no; } || return 0
    say "KDE, variable refresh in a window:"
    if ! recorded kwin-rules; then ask_kwin; rc=$?; [ $rc != 4 ] || record kwin-no; [ $rc = 0 ] || return 0; fi
    kwin_write $classes && { record kwin-rules; say "  a window rule for:$classes"; }
}

# ------------------------------------------------------------------------------------------------ install
check_package() { for f in pushmpc_vs.so pushmpc.vpy; do [ -f "$src/parts/vsplugin/$f" ] || { echo "install.sh: $src/parts/vsplugin/$f is missing (run install.sh from the unpacked PushMPC folder)" >&2; exit 1; }; done; }
copy_files() {
    run mkdir -p "$plugdir"
    run cp "$src/parts/vsplugin/pushmpc_vs.so" "$src/parts/vsplugin/pushmpc.vpy" "$plugdir/"
    # pushmpc.lua adds the filter at run time (mpv.conf names it): next to pushmpc.vpy
    for l in "$src/parts/vsplugin/pushmpc.lua" "$src/pushmpc.lua" "$src/integrations/mpv/pushmpc.lua"; do [ -f "$l" ] && { run cp "$l" "$plugdir/pushmpc.lua"; break; }; done
    [ -f "$src/parts/vsplugin/pushmpc-status.lua" ] && run cp "$src/parts/vsplugin/pushmpc-status.lua" "$plugdir/"
    # the ArtCNN upscaling shaders pushmpc.lua falls back to
    [ -d "$src/parts/vsplugin/shaders" ] && { run mkdir -p "$plugdir/shaders"; run cp "$src"/parts/vsplugin/shaders/* "$plugdir/shaders/"; }
    # the image model's helper pushmpc.lua starts when no PushMPC engine runs (next to pushmpc.lua)
    [ -f "$src/parts/vsplugin/pushmpc-content" ] && { run cp "$src/parts/vsplugin/pushmpc-content" "$plugdir/"; run chmod 755 "$plugdir/pushmpc-content"; }
    [ -f "$src/LICENSE" ] && run cp "$src/LICENSE" "$pm/"
    # the Linux NVIDIA backend (when this build has it): its self-test next to the plugin
    [ -f "$src/parts/vsplugin/pushmpc-nvvfx-selftest" ] && { run cp "$src/parts/vsplugin/pushmpc-nvvfx-selftest" "$plugdir/"; run chmod 755 "$plugdir/pushmpc-nvvfx-selftest"; }
    if [ -f "$src/mpv-integration.sh" ]; then run cp "$src/mpv-integration.sh" "$mi"; elif [ -f "$src/integrations/mpv/mpv-integration.sh" ]; then run cp "$src/integrations/mpv/mpv-integration.sh" "$mi"; fi
    [ "$dry" = 1 ] && mi=$src/mpv-integration.sh && [ -f "$mi" ] || true
    say "PushMPC plugin: $plugdir"
}

ask_flatpak() {
    [ "$flatpak_answer" = yes ] || [ "$yes" = 1 ] && return 0
    [ -t 0 ] || { say "  (not asked: no terminal; run again with --flatpak yes to install it)"; return 3; }
    say ''
    say "Your mpv cannot run VapourSynth filters (Ubuntu, Debian and their derivatives build it without them),"
    say "so PushMPC cannot plug into it. PushMPC can install mpv from Flathub for your user only: no administrator"
    say "password, about 400 MB the first time, removed again when you uninstall PushMPC."
    printf 'Install the Flathub mpv now? [Y/n] '
    read -r a || a=n
    case $a in ''|y|Y|yes|Yes) return 0 ;; *) return 4 ;; esac
}
# the Flathub mpv, only where no other mpv can take PushMPC; one the user installed is theirs: no record, so never removed here
flatpak_mpv_ask() { flatpak_mpv_agreed && { ! flatpak_mpv || flatpak remote-info --user flathub "$FLATPAK_MPV" >/dev/null 2>&1; }; }   # before it is taken out to be set up anew: Flathub can be reached and has it
flatpak_mpv_agreed() {
    flatpak_mpv && { recorded flatpak-mpv-installed || return 3; }
    hooked || native_mpv_ok && return 3
    flatpak_mpv || ask_flatpak   # what is there was agreed to
}
flatpak_mpv_install() {
    flatpak_mpv && recorded flatpak-mpv-installed && return 0
    flatpak_mpv_agreed || return $?
    have flatpak || { say "  Flatpak is not installed. Install it first (Ubuntu/Debian: sudo apt install flatpak), then run this again."; return 1; }
    if ! flatpak remotes --user 2>/dev/null | grep -q '^flathub'; then
        run flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo || return 1
        record "flathub-remote-added"
    fi
    say "  installing $FLATPAK_MPV from Flathub (user)..."
    run flatpak install --user -y --noninteractive flathub "$FLATPAK_MPV" || return 1
    record "flatpak-mpv-installed"
}
flatpak_mpv_uninstall() { undo '^(flatpak-mpv-installed|flathub-remote-added)$'; }

mpv_players_install() {
    check_package; copy_files
    targets=0; nat=0; hook=0
    conf=$cfg/mpv/mpv.conf
    if hooked; then
        hook=1; say "mpv ($(command -v mpv)): PushMPC's native hook is in its mpv.conf (no VapourSynth needed)"; targets=$((targets + 1))
    elif native_mpv_vs; then
        say "mpv ($(command -v mpv)) has VapourSynth:"
        if native_mpv_ok; then
            nat=1; [ "$st" = 2 ] && say "  (mpv's VapourSynth self-test could not run here; set up anyway)"
            mpvconf install "$conf" "$script"; record "mpvconf|$conf"; targets=$((targets + 1))
        else vs_hint; fi   # mpv would refuse to play anything with a filter that cannot start: its mpv.conf is left alone
    elif have mpv; then say "mpv ($(command -v mpv)) has no VapourSynth: its mpv.conf is not changed"
    fi
    fp=0; flatpak_mpv && fp=1
    [ "$fp$nat$hook" = 000 ] && say "No mpv with VapourSynth found."
    fpconf=$fpdata/$FLATPAK_MPV/config/mpv/mpv.conf
    if [ "$fp" = 1 ]; then
        say "Flathub mpv ($FLATPAK_MPV):"
        mpvconf install "$fpconf" "$script"; record "mpvconf|$fpconf"
        fp_allow; record "flatpak-override"
        say "  Flatpak override: $FLATPAK_MPV may read $pm (read-only)"
        targets=$((targets + 1))
    fi
    # Celluloid reads mpv.conf, so the native hook's block serves it as well
    if [ "$hook" = 1 ] && [ "$nat" = 0 ] && { have celluloid || [ -d "$cfg/celluloid" ]; }; then say "Celluloid:"; celluloid_install "$conf"; fi
    # frontends on the system libmpv need its VapourSynth too
    if [ "$nat" = 1 ]; then
        if have celluloid || [ -d "$cfg/celluloid" ]; then say "Celluloid:"; celluloid_install "$conf"; fi
        if have haruna || [ -d "$cfg/haruna" ]; then say "Haruna:"; haruna_install; fi
        if have smplayer || [ -d "$cfg/smplayer" ]; then say "SMPlayer:"; smplayer_install; fi
        if have mpc-qt || [ -d "$cfg/mpc-qt" ]; then say "MPC-QT:"; mpcqt_install; fi
        for pr in "$data"/jellyfin-desktop/profiles/*/; do
            [ -d "$pr" ] || continue
            say "Jellyfin Desktop ($(basename "$pr")):"; mpvconf install "${pr}mpv.conf" "$script"; record "mpvconf|${pr}mpv.conf"
        done
        for s in jellyfin-mpv-shim plex-mpv-shim; do
            if [ -f "$cfg/$s/conf.json" ]; then say "$s:"; mpvconf install "$cfg/$s/mpv.conf" "$script"; record "mpvconf|$cfg/$s/mpv.conf"; fi
        done
    else
        for p in celluloid haruna smplayer mpc-qt; do have "$p" && say "$p: uses the system mpv library, whose VapourSynth cannot run here: not changed (use mpv from Flathub)"; done
    fi
    for a in io.github.celluloid_player.Celluloid org.kde.haruna io.github.mpc_qt.mpc-qt com.github.iwalton3.jellyfin-mpv-shim org.jellyfin.JellyfinDesktop; do
        [ -d "$fpdata/$a" ] && say "Flatpak $a: its own mpv build, not changed (no VapourSynth plugin slot)"
    done
    # the PushMPC Kodi add-on (routes/kodi/install/install.sh) plays inside Kodi itself: its marker lists each Kodi it is in,
    # and that Kodi then keeps its own player (no mpv external-player rule)
    kmark=$cfg/pushmpc/kodi-addon.installed
    if { [ -d "$HOME/.kodi" ] || have kodi; } && [ -f "$kmark" ] && cut -f1 "$kmark" | grep -q -x -F "$HOME/.kodi"; then
        say "Kodi: the PushMPC add-on is installed in it: mpv is not set as its external player"
    elif [ -d "$HOME/.kodi" ] || have kodi; then
        say "Kodi:"
        if [ "$nat" = 1 ] || [ "$hook" = 1 ]; then kodi_install "$(command -v mpv)" ''
        elif [ "$fp" = 1 ]; then kodi_install "$(command -v flatpak || echo /usr/bin/flatpak)" "run $FLATPAK_MPV "
        else say "  no mpv with VapourSynth: not changed"; fi
    fi
    [ -d "$fpdata/tv.kodi.Kodi" ] && say "Flatpak Kodi: its sandbox cannot start mpv: not changed"
    kwin_rules
    say ''
    if [ "$targets" = 0 ]; then say "PushMPC is installed, but no player can use it yet (see above)."
    else say "PushMPC is installed. Play a video in mpv: it starts by itself. Settings: $cfg/pushmpc/settings.ini (Smoother=Auto by default)."; fi
    say "Remove it with: sh $pm/install.sh uninstall"
}

# ------------------------------------------------------------------------------------------------ uninstall
# undo REGEX [-v]: what the undo list's lines of these kinds (-v: of all others) recorded is put back, newest first; the lines go
undo() {
    [ -f "$state" ] || return 0
    cut -d'|' -f1 "$state" | grep -n -E ${2:-} "$1" | cut -d: -f1 | sort -rn | while read -r n; do
        sed -n "${n}p" "$state" | { IFS='|' read -r kind a b
        case $kind in
            mpvconf) say "mpv.conf $a:"; sh "$mi" uninstall --conf "$a" | sed 's/^/  /'
                     [ "$a" = "$qt_own" ] && rmdir "$(dirname "$a")" 2>/dev/null ;;
            celluloid-userfile|mpcqt-userfile) say "$a:"; sh "$mi" uninstall --conf "$a" | sed 's/^/  /' ;;
            celluloid) celluloid_uninstall "$a" "$b" ;;
            file) say "$a:"; restore_file "$b" "${a}_revert" ;;
            kwin-rules) say "KDE window rules: PushMPC's removed"; kwin_write ;;
            flatpak-override) restore_file "$(fp_overrides)" fp_revert ;;
            flatpak-mpv-installed) say "Removing the Flathub mpv PushMPC installed"; flatpak uninstall --user -y --noninteractive "$FLATPAK_MPV" ;;
            flathub-remote-added) flatpak list --user 2>/dev/null | grep -q . || flatpak remote-delete --user flathub ;;
        esac; }
    done
    awk -F'|' -v k="$1" -v inv="${2:-}" '(($1 ~ k) ? 1 : 0) == (inv == "" ? 0 : 1)' "$state" > "$state.new" && mv "$state.new" "$state"
    [ -s "$state" ] || rm -f "$state"
}
mpv_players_uninstall() {
    [ -f "$mi" ] || mi=$src/mpv-integration.sh
    undo '^(flatpak-mpv-installed|flathub-remote-added)$' -v
    rm -rf "$plugdir"; rm -f "$pm/LICENSE" "$pm/mpv-integration.sh"
    say "PushMPC plugin removed."
}

do_status() {
    say "plugin: $plugdir $( [ -f "$plugdir/pushmpc_vs.so" ] && echo '(installed)' || echo '(not installed)')"
    if native_mpv_vs; then say "mpv: $(command -v mpv), VapourSynth yes"; elif have mpv; then say "mpv: $(command -v mpv), VapourSynth NO"; else say "mpv: not on PATH"; fi
    flatpak_mpv && say "Flathub mpv: installed"
    [ -f "$state" ] && { say "changes recorded in $state:"; sed 's/^/  /' "$state"; }
    return 0
}

if [ "$action" = part ]; then
    case $verb:$id in
        ask:mpv-players) exit 0 ;;
        ask:flatpak-mpv|ask:nvidia-vfx|install:flatpak-mpv|uninstall:flatpak-mpv|install:mpv-players|uninstall:mpv-players|install:nvidia-vfx|uninstall:nvidia-vfx) "$(printf '%s' "$id" | tr - _)_$verb"; exit $? ;;
    esac
    echo "install.sh: no part '$id' or no verb '$verb'" >&2; exit 64
fi
. "$here/parts.sh"
mine=flatpak-mpv,mpv-players,nvidia-vfx
case $action in
    install)
        [ "$here" = "$pm" ] || check_package   # an installed copy fetches what it lacks (the engine)
        case $choices in *nvidia-vfx=removed*) say "NVIDIA's video effects not downloaded, and not asked about again (--nvidia-vfx yes adds them)" ;; esac
        parts_install "${choices#,}" "$mine" ;;
    uninstall)
        keep=''; [ "$keep_fp" = 1 ] && { keep=flatpak-mpv; say "Flathub mpv kept, as chosen"; }
        parts_remove "$keep" "$mine" && say "PushMPC removed." ;;
    status) do_status; engine list ;;
esac
