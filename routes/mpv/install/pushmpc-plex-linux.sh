#!/bin/sh
# pushmpc-plex-linux.sh: vf_pushmpc inside Plex desktop / Plex HTPC on Linux, without replacing anything in Plex.
# Plex bundles libmpv and FFmpeg 5.x as separate libraries (libavfilter.so.8); pushmpc_preload.so, loaded through
# LD_PRELOAD, defines avfilter_get_by_name ahead of Plex's libavfilter and adds the "pushmpc" filter from a matching
# build (libpushmpc-avfilter-<ver>.so). For Setup (integrations/linux/setup.sh) or by hand. POSIX sh.
#
#   pushmpc-plex-linux.sh install|uninstall|status [--from DIR] [--target auto|desktop|htpc|tarball]
#                         [--tarball-dir DIR] [--opts 'smoother=4:...'] [--dry-run] [--json]
#
#   --from     folder with pushmpc_preload.so, libpushmpc-avfilter-*.so and libpushmpc_engine.so (default: here)
#   --target   desktop  Flathub tv.plex.PlexDesktop    htpc  Flathub tv.plex.PlexHTPC
#              tarball  Plex as plain files in --tarball-dir (where Plex.sh is: Plex's former tarball, or its Snap
#                       unpacked as distro packages do); files in <dir>/pushmpc, or in ~/.local/share/pushmpc/plex-tarball
#                       when that folder is not the user's
#              auto     every Flatpak one installed, plus the tarball when --tarball-dir is given (default)
#   --opts     vf_pushmpc options for the mpv.conf line (default none: the engine's Auto)
#   --json     one JSON object per target on stdout ({"target","action","state","detail"}), the log on stderr
# Flatpak: files in ~/.var/app/<id>/pushmpc (the sandbox always sees them), `flatpak override --user
#   --env=LD_PRELOAD=...` (refused when another LD_PRELOAD override is set), a marked block in
#   ~/.var/app/<id>/data/plex/mpv.conf. Uninstall: our LD_PRELOAD key out of the override keyfile (restored exactly), the files, the block (exact restore).
# Tarball: files in <dir>/pushmpc and a launcher ~/.local/bin/plex-pushmpc (LD_PRELOAD + Plex.sh); mpv.conf in
#   ~/.local/share/plex/mpv.conf.
# mpv.conf, the route per Plex (decided at install, reported as "route: ..."):
#   hook   Plex's libmpv runs C plugins (its binary has mpv_open_cplugin, and the self-test loads the plugin):
#          scripts-append=<dest>/pushmpc_hook.so (+ script-opts pushmpc-vf=<opts>); the hook appends the filter (the
#          preload provides it) and adds what it learns at play time (the display's rate; for RTX Video HDR on 8-bit
#          video it converts that stream to 10 bits ahead of the filter)
#   hdr10  no C plugins, PushMPC's settings ask for RTX Video HDR (SdrToHdr on) and NVIDIA's engine is installed:
#          every stream converted to 10 bits ahead of the filter (vf-append=@pushmpcdepth:lavfi=[format=yuv420p10le]),
#          the filter with source_depth=-1 (the engine reads SDR or HDR from the first frame)
#   vf     otherwise: vf-append=@pushmpc:pushmpc[=<opts>]
# Snap Plex: snap-confine is setuid, and glibc drops LD_PRELOAD for it; pushmpc-apps-linux.sh loads the hook from
# the Snap's mpv.conf instead.
# Exit: 0 done, 1 error, 2 usage, 3 not supported here (no Plex found).
set -u

BEGIN_MARK='# >>> PushMPC native (Plex): do not edit between these lines (PushMPC uninstall removes them)'
END_MARK='# <<< PushMPC native (Plex)'

action=${1:-}; [ $# -gt 0 ] && shift
from=''; target=auto; tdir=''; opts=''; dry=0; json=0
while [ $# -gt 0 ]; do
    case $1 in
        --from) from=$2; shift 2 ;;
        --target) target=$2; shift 2 ;;
        --tarball-dir) tdir=$2; shift 2 ;;
        --opts) opts=$2; shift 2 ;;
        --dry-run) dry=1; shift ;;
        --json) json=1; shift ;;
        *) echo "pushmpc-plex-linux.sh: unknown option $1" >&2; exit 2 ;;
    esac
done
case $action in install|uninstall|status) ;; *) sed -n '2,12p' "$0" >&2; exit 2 ;; esac
case $target in auto|desktop|htpc|tarball) ;; *) echo "pushmpc-plex-linux.sh: bad --target" >&2; exit 2 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
[ -n "$from" ] || from=$here

log() { printf '%s\n' "$*" >&2; }
jesc() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'; }
emit() { if [ "$json" = 1 ]; then printf '{"target":"%s","action":"%s","state":"%s","detail":"%s"}\n' "$1" "$action" "$2" "$(jesc "$3")"; else log "$1: $2${3:+ ($3)}"; fi; }

conf_add() {   # conf_add <mpv.conf> <route: hook | hdr10 | vf> <the hook's path>
    c=$1; mkdir -p "$(dirname "$c")"
    if [ ! -f "$c.pushmpc-native-backup" ] && [ ! -f "$c.pushmpc-native-absent" ]; then
        if [ -f "$c" ]; then cp "$c" "$c.pushmpc-native-backup"; else : > "$c.pushmpc-native-absent"; fi
    fi
    case $2 in
        hook) lines="scripts-append=$3"; [ -n "$opts" ] && lines="$lines
script-opts-append=pushmpc-vf=$opts" ;;
        hdr10) lines="vf-append=@pushmpcdepth:lavfi=[format=yuv420p10le]
vf-append=@pushmpc:pushmpc=source_depth=-1${opts:+:$opts}" ;;
        *) lines='vf-append=@pushmpc:pushmpc'; [ -n "$opts" ] && lines="$lines=$opts" ;;
    esac
    { printf '%s\n%s\ninterpolation=no\n%s\n' "$BEGIN_MARK" "$lines" "$END_MARK"; [ ! -f "$c" ] || conf_strip "$c"; } > "$c.tmp" && mv "$c.tmp" "$c"
}
# does Plex's libmpv run C plugins? mpv's cplugins feature looks up mpv_open_cplugin in each plugin, so the name is in
# the libmpv binary only when the feature is built in. cplugins <libmpv> <runner...>
cplugins() {
    l=$1; shift
    [ -n "$l" ] || return 1
    "$@" grep -q -a mpv_open_cplugin "$l" 2>/dev/null
}
# PushMPC's settings ask for RTX Video HDR (SdrToHdr on) and NVIDIA's engine is here (the sidecar in this download, its
# runtime installed, the NVIDIA driver loaded); PUSHMPC_TEST_HDR10=1 (tests) stands for all of it
hdr10_wanted() {
    [ "${PUSHMPC_TEST_HDR10:-0}" = 1 ] && return 0
    ini=${XDG_CONFIG_HOME:-$HOME/.config}/pushmpc/settings.ini
    v=$(sed -n 's/^[[:space:]]*[Ss][Dd][Rr][Tt][Oo][Hh][Dd][Rr][[:space:]]*=[[:space:]]*//p' "$ini" 2>/dev/null | tail -n 1 | tr -d '"\r ' | tr 'A-Z' 'a-z')
    case $v in on|1) ;; *) return 1 ;; esac
    [ -f "$from/libpushmpc_engine_nvl.so" ] && [ -e /proc/driver/nvidia/version ] && [ -d "${XDG_DATA_HOME:-$HOME/.local/share}/pushmpc/nvidia-vfx" ]
}
# the route for one Plex, after the hook was tried: hdr10 or vf
fallback_route() { if hdr10_wanted; then echo hdr10; else echo vf; fi; }
# whole <to> <command...>: what the command prints is in <to>, all of it (busybox's awk ends with 0 on a full disk); else <to> is gone again
whole() { w=$1; shift; "$@" > "$w" && "$@" | cmp -s - "$w" && return 0; rm -f "$w"; return 1; }
again='could not be written: it stays as it is; uninstall again to finish'
conf_strip() {   # the file without the block
    awk -v b="$BEGIN_MARK" -v e="$END_MARK" '$0 == b { s = 1; next } s && $0 == e { s = 0; next } !s' "$1"
}
conf_remove() {
    c=$1; [ -f "$c" ] || { rm -f "$c.pushmpc-native-absent"; return 0; }
    whole "$c.tmp" conf_strip "$c" && mv "$c.tmp" "$c" || return 1
    if [ -f "$c.pushmpc-native-backup" ] && cmp -s "$c" "$c.pushmpc-native-backup"; then rm -f "$c.pushmpc-native-backup"
    elif [ -f "$c.pushmpc-native-absent" ] && [ ! -s "$c" ]; then rm -f "$c" "$c.pushmpc-native-absent"
    else rm -f "$c.pushmpc-native-backup" "$c.pushmpc-native-absent"; fi
}
# the sidecar engines (NVIDIA's Video Effects, PushFlow) and their helpers, copied when the download has them
EXTRAS='libpushmpc_engine_nvl.so libpushmpc_engine_ml.so pushmpc-nvvfx-selftest pmml_cli pushmpc_hook.so'
# Flatpak: the sandbox sees PushMPC's runtimes (NVIDIA's Video Effects, PushFlow's pmml) read-only, so the engines in
# it find them; added only when the app has no filesystem override of the user's own (exact undo)
FS_RO=xdg-data/pushmpc:ro
files_ok() { [ -f "$from/pushmpc_preload.so" ] && [ -f "$from/libpushmpc_engine.so" ] && ls "$from"/libpushmpc-avfilter-8.*.so >/dev/null 2>&1; }
copy_files() {
    mkdir -p "$1" && cp "$from/pushmpc_preload.so" "$from/libpushmpc_engine.so" "$from"/libpushmpc-avfilter-*.so "$1/" || return 1
    for x in SOURCES.txt pushmpc-plex-selftest $EXTRAS; do [ ! -f "$from/$x" ] || cp "$from/$x" "$1/"; done
}
remove_files() {
    rm -f "$1/pushmpc_preload.so" "$1/libpushmpc_engine.so" "$1"/libpushmpc-avfilter-*.so "$1/SOURCES.txt" "$1/override.backup" "$1/override.absent" "$1/pushmpc-plex-selftest"
    for x in $EXTRAS; do rm -f "$1/$x"; done
    rmdir "$1" 2>/dev/null
}
# selftest <dir> <libmpv path> <runner...>: Plex's own libmpv plays a generated Y4M with vf=pushmpc through the
# preload (pushmpc-plex-selftest = routes/mpv/hook/libmpv_host.c). Sets st_detail; returns 0 active, 3 not, 2 no test.
selftest() {
    d=$1; lib=$2; shift 2
    [ -x "$d/pushmpc-plex-selftest" ] || { st_detail="no self-test (pushmpc-plex-selftest not shipped)"; return 2; }
    [ -n "$lib" ] || { st_detail="no libmpv.so found in Plex"; return 2; }
    out=$("$@" env PUSHMPC_HOST_PROBE_SCRIPT="${st_script:-}" "$d/pushmpc-plex-selftest" "$lib" 2>&1); r=$?
    st_detail=$(printf '%s\n' "$out" | sed -n 's/^host: //p' | tr '\n' ' ' | sed 's/ *$//')
    case $r in 0) return 0 ;; 2) st_detail="self-test could not use Plex's libmpv: $st_detail"; return 2 ;; *) return 3 ;; esac
}
report_install() {   # report_install <name> <rc of selftest> <where>
    case $2 in
        0) emit "$1" installed "$3; selftest: $st_detail" ;;
        3) emit "$1" installed-inactive "$3; selftest: $st_detail"; return 3 ;;
        *) emit "$1" installed "$3; $st_detail" ;;
    esac
}

# the mpv.conf block for this Plex ($conf), then the self-test: the hook when Plex's libmpv has C plugins and the self-test
# loads it (else the fallback route is written instead). Sets route; returns the self-test's code.
plex_route() {   # plex_route <dest> <libmpv> <runner...>
    pd=$1; pl=$2; shift 2
    route=vf; st_script=''
    if [ "${PUSHMPC_TEST_NO_HOOK:-0}" != 1 ] && [ -f "$pd/pushmpc_hook.so" ] && cplugins "$pl" "$@"; then route=hook; st_script=$pd/pushmpc_hook.so; fi
    [ "$route" = hook ] || route=$(fallback_route)
    conf_add "$conf" "$route" "$pd/pushmpc_hook.so"
    selftest "$pd" "$pl" "$@"; rs=$?
    if [ "$route" = hook ] && ! printf '%s' "$st_detail" | grep -q 'C plugin: loaded'; then
        log "Plex's libmpv names C plugins but did not run pushmpc_hook.so: the static line instead"
        route=$(fallback_route); st_script=''
        conf_add "$conf" "$route" "$pd/pushmpc_hook.so"
    fi
    st_script=''
    return $rs
}

ov_strip() { awk -v ours="LD_PRELOAD=$dest/pushmpc_preload.so" -v fs="filesystems=$FS_RO;" '$0 != ours && $0 != fs' "$ovf"; }
do_flatpak() {   # do_flatpak <target name> <app id>
    name=$1; id=$2; base=$HOME/.var/app/$id; dest=$base/pushmpc; conf=$base/data/plex/mpv.conf
    cur=$(flatpak override --user --show "$id" 2>/dev/null | sed -n 's/^LD_PRELOAD=//p')
    case $action in
    status)
        if [ "$cur" = "$dest/pushmpc_preload.so" ] && [ -f "$dest/pushmpc_preload.so" ]; then emit "$name" installed "$id, LD_PRELOAD override set"
        else emit "$name" not-installed "$id${cur:+, another LD_PRELOAD override: $cur}"; fi ;;
    install)
        files_ok || { emit "$name" error "the files are not in $from"; return 1; }
        if [ -n "$cur" ] && [ "$cur" != "$dest/pushmpc_preload.so" ]; then emit "$name" refused "$id already has an LD_PRELOAD override ($cur)"; return 1; fi
        [ "$dry" = 1 ] && { emit "$name" would-install "$dest"; return 0; }
        copy_files "$dest" || { emit "$name" error "cannot write $dest"; return 1; }
        ovf=${XDG_DATA_HOME:-$HOME/.local/share}/flatpak/overrides/$id
        if [ ! -f "$dest/override.backup" ] && [ ! -f "$dest/override.absent" ]; then
            if [ -f "$ovf" ]; then cp "$ovf" "$dest/override.backup"; else : > "$dest/override.absent"; fi
        fi
        flatpak override --user --env=LD_PRELOAD="$dest/pushmpc_preload.so" "$id" || { emit "$name" error "flatpak override failed"; return 1; }
        if ! grep -q '^filesystems=' "$ovf" 2>/dev/null; then flatpak override --user --filesystem="$FS_RO" "$id" 2>/dev/null || log "$name: no read-only access to PushMPC's runtimes (flatpak override failed)"; fi
        lib=$(flatpak run --command=sh "$id" -c 'find /app -name "libmpv.so*" 2>/dev/null | sort | head -1' 2>/dev/null)
        plex_route "$dest" "$lib" flatpak run --command=sh "$id" -c 'exec "$@"' sh; s=$?
        report_install "$name" $s "$id: LD_PRELOAD=$dest/pushmpc_preload.so; $conf; route: $route" ;;
    uninstall)
        [ "$dry" = 1 ] && { emit "$name" would-uninstall "$dest"; return 0; }
        ovf=${XDG_DATA_HOME:-$HOME/.local/share}/flatpak/overrides/$id
        if [ "$cur" = "$dest/pushmpc_preload.so" ]; then
            # our key out of the keyfile (flatpak --unset-env would write "LD_PRELOAD=" plus unset-environment instead); the keyfile as it was before install when nothing else
            # changed meanwhile. Whole or not at all: its backup goes with our files, behind this
            t=$ovf.pushmpc-tmp; keys() { grep -v -e "^\[" -e "^$" "$1" 2>/dev/null; }
            whole "$t" ov_strip && { [ ! -f "$dest/override.backup" ] || [ "$(keys "$t")" != "$(keys "$dest/override.backup")" ] || whole "$t" cat "$dest/override.backup"; } \
                && if [ -f "$dest/override.absent" ] && [ -z "$(keys "$t")" ]; then rm -f "$ovf" "$t"; else mv "$t" "$ovf"; fi || { emit "$name" error "$ovf $again"; return 1; }
        fi
        conf_remove "$conf" || { emit "$name" error "$conf $again"; return 1; }
        remove_files "$dest"
        emit "$name" uninstalled "$id" ;;
    esac
}

do_tarball() {
    [ -n "$tdir" ] && [ -f "$tdir/Plex.sh" ] || { emit tarball unsupported "no Plex.sh in '${tdir}' (pass --tarball-dir)"; return 3; }
    # the files next to Plex when that folder is the user's; else (a package in /opt) in the user's own data folder
    dest=$tdir/pushmpc; launcher=$HOME/.local/bin/plex-pushmpc; conf=$HOME/.local/share/plex/mpv.conf
    if [ ! -f "$dest/pushmpc_preload.so" ] && { [ "$action" != install ] || [ ! -w "$tdir" ]; }; then
        udest=${XDG_DATA_HOME:-$HOME/.local/share}/pushmpc/plex-tarball
        if [ "$action" = install ] || [ -f "$udest/pushmpc_preload.so" ]; then dest=$udest; fi
    fi
    case $action in
    status) if [ -f "$dest/pushmpc_preload.so" ] && [ -f "$launcher" ]; then emit tarball installed "$launcher"; else emit tarball not-installed "$tdir"; fi ;;
    install)
        files_ok || { emit tarball error "the files are not in $from"; return 1; }
        [ "$dry" = 1 ] && { emit tarball would-install "$dest"; return 0; }
        copy_files "$dest" || { emit tarball error "cannot write $dest"; return 1; }
        mkdir -p "$(dirname "$launcher")"
        printf '#!/bin/sh\n# PushMPC: Plex with vf_pushmpc (pushmpc-plex-linux.sh uninstall removes this)\nLD_PRELOAD="%s${LD_PRELOAD:+:$LD_PRELOAD}" exec "%s" "$@"\n' "$dest/pushmpc_preload.so" "$tdir/Plex.sh" > "$launcher"
        chmod +x "$launcher"
        lib=$(find "$tdir" -name "libmpv.so*" 2>/dev/null | sort | head -1)
        plex_route "$dest" "$lib" env LD_PRELOAD="$dest/pushmpc_preload.so"; s=$?
        report_install tarball $s "launcher $launcher; $conf; route: $route" ;;
    uninstall)
        [ "$dry" = 1 ] && { emit tarball would-uninstall "$dest"; return 0; }
        conf_remove "$conf" || { emit tarball error "$conf $again"; return 1; }
        remove_files "$dest"; rm -f "$launcher"
        emit tarball uninstalled "$tdir" ;;
    esac
}

rc=0; found=0
if command -v flatpak >/dev/null 2>&1; then
    for t in desktop:tv.plex.PlexDesktop htpc:tv.plex.PlexHTPC; do
        n=${t%%:*}; id=${t#*:}
        [ "$target" = auto ] || [ "$target" = "$n" ] || continue
        flatpak info --user "$id" >/dev/null 2>&1 || flatpak info "$id" >/dev/null 2>&1 || continue
        found=1; do_flatpak "$n" "$id" || rc=$?
    done
fi
if [ "$target" = tarball ] || { [ "$target" = auto ] && [ -n "$tdir" ]; }; then found=1; do_tarball || rc=$?; fi
[ "$found" = 1 ] || { emit "$target" unsupported "no Plex Flatpak installed (Snap Plex cannot take LD_PRELOAD)"; exit 3; }
exit $rc
