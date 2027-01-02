#!/bin/sh
# mpv-integration.sh: puts PushMPC's VapourSynth filter (pushmpc.Enhance through pushmpc.vpy) into mpv on Linux and
# macOS and takes it out again exactly. The POSIX counterpart of mpv-integration.ps1 (same block, same backups).
#
#   mpv-integration.sh put <file> <command...>   the one way a settings file is written, for install.sh too (put, below)
#   mpv-integration.sh install|uninstall|status [--script <pushmpc.vpy>] [--conf <mpv.conf>] [--buffered 4]
#                      [--concurrent 2] [--extra <mpv.conf line>]... [--dry-run]
#   --extra adds a line inside the managed block (global options only, e.g. include="<file>"; the Homebrew formula's
#   pushmpc-setup adds the ArtCNN gpu-next profile this way). Uninstall removes it with the block.
#
# What it changes (install), with a backup and an exact restore (uninstall):
#   ${XDG_CONFIG_HOME:-~/.config}/mpv/mpv.conf (mpv on Linux and macOS; Celluloid and IINA can read the same file, see
#   below). A marked block goes at the very top (before any [profile], so it is global):
#     # >>> PushMPC managed ...
#     vf-append=@pushmpc:vapoursynth=file=[<pushmpc.vpy>]:buffered-frames=8:concurrent-frames=2
#     hwdec=auto-copy            (VapourSynth gets CPU frames only: copy-back decoding)
#     hr-seek-framedrop=no       (no dropped frames around a seek: the filter sees a continuous stream)
#     interpolation=no           (mpv's own frame blending would fight the generated frames)
#     # <<< PushMPC managed
#   The original file is copied to mpv.conf.pushmpc-backup (or mpv.conf.pushmpc-absent when there was none). Uninstall
#   removes the block; when nothing else changed since, the file is byte-identical to the backup and the backup goes.
# Detected and explained, never changed (status):
#   Celluloid  reads an mpv.conf only with Preferences > Config Files > "Load mpv configuration file" on, pointing at
#              the file above (GSettings io.github.celluloid_player.Celluloid mpv-config-enable / mpv-config-file;
#              key names to verify on a real install).
#   Haruna     has no documented switch for ~/.config/mpv/mpv.conf; to verify on a real install (its own settings are
#              ~/.config/haruna/haruna.conf).
#   IINA       reads the folder above only with Settings > Advanced > "Use config directory" on (~/.config/mpv), but
#              its own libmpv is built without VapourSynth: the PushMPC IINA plugin (integrations/iina) is its route.
#   Flatpak / Snap players have their own config folder and may lack VapourSynth: reported, not changed.
# Environment for tests: HOME and XDG_CONFIG_HOME as usual; PUSHMPC_OS=linux|darwin overrides uname; PUSHMPC_NO_PATH=1
# skips the PATH search for players.
set -u

BEGIN_MARK='# >>> PushMPC managed: do not edit between these lines (PushMPC uninstall removes them)'
END_MARK='# <<< PushMPC managed'

# put FILE COMMAND...: FILE gets what COMMAND prints (it may read FILE), whole or not at all: written beside it, compared with what COMMAND prints a second time (busybox's awk
# ends with 0 on a full disk), and only then in its place. A link stays one, the file keeps its rights. 1 = FILE is as it was. A backup goes only behind a 0
put() {
    put_at=$(readlink -f "$1" 2>/dev/null) && [ -n "$put_at" ] || put_at=$1
    put_new=$put_at.pushmpc-new; shift
    { [ ! -f "$put_at" ] || cp -p "$put_at" "$put_new"; } && "$@" > "$put_new" && "$@" | cmp -s - "$put_new" && mv -f "$put_new" "$put_at" && return 0
    rm -f "$put_new"; return 1
}

action=${1:-}
[ $# -gt 0 ] && shift
[ "$action" != put ] || { put "$@"; exit $?; }
script=''; conf=''; buffered=8; concurrent=2; dry=0; extra=''; direct=0   # buffered: see pushmpc.lua (the request window)
while [ $# -gt 0 ]; do
    case $1 in
        --script) script=$2; shift 2 ;;
        --conf) conf=$2; shift 2 ;;
        --buffered) buffered=$2; shift 2 ;;
        --concurrent) concurrent=$2; shift 2 ;;
        --extra) extra="$extra$2
"; shift 2 ;;
        --dry-run) dry=1; shift ;;
        --direct) direct=1; shift ;;
        *) echo "mpv-integration.sh: unknown option $1" >&2; exit 2 ;;
    esac
done

os=${PUSHMPC_OS:-}
[ -n "$os" ] || case $(uname -s 2>/dev/null) in Darwin) os=darwin ;; *) os=linux ;; esac
cfg=${XDG_CONFIG_HOME:-}
case $cfg in /*) ;; *) cfg=$HOME/.config ;; esac
[ -n "$conf" ] || conf=$cfg/mpv/mpv.conf
if [ -z "$script" ]; then
    if [ "$os" = darwin ]; then script="$HOME/Library/Application Support/PushMPC/vsplugin/pushmpc.vpy"
    else
        data=${XDG_DATA_HOME:-}
        case $data in /*) ;; *) data=$HOME/.local/share ;; esac
        script=$data/pushmpc/vsplugin/pushmpc.vpy
    fi
fi
backup=$conf.pushmpc-backup
absent=$conf.pushmpc-absent

say() { printf '%s\n' "$*"; }
run() { if [ "$dry" = 1 ]; then say "would: $*"; else "$@"; fi; }

# mpv's [...] quoting keeps ':' and spaces; a path with ']' needs %n% (byte length) quoting
vf_option() {
    case $script in
        *']'*) n=$(printf '%s' "$script" | wc -c | tr -d ' '); q="%$n%$script" ;;
        *) q="[$script]" ;;
    esac
    printf '@pushmpc:vapoursynth=file=%s:buffered-frames=%s:concurrent-frames=%s' "$q" "$buffered" "$concurrent"
}
# the block, with the file's line ending ($1 = crlf or lf)
# a value for mpv's config files and key-value lists: plain when simple, else %n% (byte length) quoted
cfg_quote() {
    case $1 in
        *[!A-Za-z0-9_./:-]*) printf '%%%s%%%s' "$(printf '%s' "$1" | wc -c | tr -d ' ')" "$1" ;;
        *) printf '%s' "$1" ;;
    esac
}
# the ArtCNN fragment shaders pushmpc.lua falls back to (shaders/ next to pushmpc.vpy), by GPU tier: C4F32 on NVIDIA /
# AMD, C4F16 on Intel or unknown; "fallback" on NVIDIA (PushMPC's NVIDIA backend upscales), else "always".
# PUSHMPC_GPU_VENDOR (nvidia | amd | intel) overrides the detection (tests).
shader_lines() {
    v=${PUSHMPC_GPU_VENDOR:-}
    if [ -z "$v" ]; then
        for f in /sys/class/drm/card*/device/vendor; do
            [ -r "$f" ] || continue
            case $(cat "$f" 2>/dev/null) in 0x10de) v=nvidia ;; 0x1002) [ "$v" = nvidia ] || v=amd ;; 0x8086) [ -n "$v" ] || v=intel ;; esac
        done
    fi
    case $v in nvidia|amd) m=C4F32 ;; *) m=C4F16 ;; esac
    case $v in nvidia) w=fallback ;; *) w=always ;; esac
    f=$(dirname "$script")/shaders/ArtCNN_${m}_fragment.glsl
    [ -f "$f" ] || return 0
    printf 'script-opts-append=pushmpc-shaders=%s%sscript-opts-append=pushmpc-shaders-when=%s%s' "$(cfg_quote "$f")" "$1" "$w" "$1"
    # the anime upscaling shaders (ArtCNN, CuNNy as their authors publish them), best first, each lighter than the last:
    # pushmpc.lua uses them for animation. Where Setup put them: pmml/graphs/anime-sr in PushMPC's data folder
    a=${PUSHMPC_ANIME_SHADERS:-${XDG_DATA_HOME:-$HOME/.local/share}/pushmpc/pmml/graphs/anime-sr}
    [ -f "$a/ArtCNN_C4F16.glsl" ] || return 0
    set_=""
    for e in artcnn-c4f32=ArtCNN_C4F32.glsl artcnn-c4f32-ds=ArtCNN_C4F32_DS.glsl artcnn-c4f16=ArtCNN_C4F16.glsl              artcnn-c4f16-ds=ArtCNN_C4F16_DS.glsl cunny-4x16=CuNNy-4x16-DS.glsl cunny-fast=CuNNy-fast-DS.glsl; do
        [ -f "$a/${e#*=}" ] && set_="${set_:+$set_;}${e%%=*}=$a/${e#*=}"
    done
    [ -n "$set_" ] && printf 'script-opts-append=pushmpc-anime-shaders=%s%s' "$(cfg_quote "$set_")" "$1"
    return 0
}
block() {
    if [ "$1" = crlf ]; then nl=$(printf '\r\n_'); nl=${nl%_}; else nl='
'; fi
    printf '%s%s' "$BEGIN_MARK" "$nl"
    if [ "$direct" = 1 ]; then
        printf 'vf-append=%s%s' "$(vf_option)" "$nl"
    else
        # pushmpc.lua (next to pushmpc.vpy) adds the filter with "vf append" once video runs: a filter that cannot
        # start only logs a warning instead of stopping all playback, and hosts that reset vf get it back
        printf 'scripts-append=%s%s' "$(cfg_quote "$(dirname "$script")/pushmpc.lua")" "$nl"
        printf 'script-opts-append=pushmpc-vpy=%s%s' "$(cfg_quote "$script")" "$nl"
        printf 'script-opts-append=pushmpc-buffered=%s%sscript-opts-append=pushmpc-concurrent=%s%s' "$buffered" "$nl" "$concurrent" "$nl"
        shader_lines "$nl"
    fi
    printf 'hwdec=auto-copy%shr-seek-framedrop=no%sinterpolation=no%s' "$nl" "$nl" "$nl"
    if [ -n "$extra" ]; then
        printf '%s' "$extra" | while IFS= read -r x; do [ -n "$x" ] && printf '%s%s' "$x" "$nl"; done
    fi
    printf '%s%s' "$END_MARK" "$nl"
}
line_ending() { if [ -f "$1" ] && [ "$(tr -dc '\r' < "$1" | wc -c | tr -d ' ')" != 0 ]; then echo crlf; else echo lf; fi; }
# line numbers of the block's first and last line (empty when absent). 1 = the file could not be read
block_lines() {
    b=''; e=''
    e=$(LC_ALL=C awk -v from="$BEGIN_MARK" -v to="$END_MARK" '{ sub(/\r$/, "") } !b && $0 == from { b = NR } b && !e && $0 == to { e = NR } END { if (e) print b " " e }' "$1" 2>/dev/null) || { e=''; return 1; }
    b=${e% *}; e=${e#* }
}
# the file without the block, byte for byte (head/tail keep a missing last newline)
strip_block() {
    block_lines "$1" || return 1
    if [ -z "$b" ]; then cat "$1"; return; fi
    { [ "$b" -le 1 ] || head -n $((b - 1)) "$1"; } && tail -n +$((e + 1)) "$1"
}
# lines outside the block that would fight it (global section only, before the first [profile])
conflicts() {
    strip_block "$1" | tr -d '\r' | awk -v q="'" '
        BEGIN { global = 1 }
        /^[ \t]*\[/ { global = 0 }
        { t = $0; sub(/^[ \t]+/, "", t); sub(/[ \t]+$/, "", t) }
        t ~ /^#/ || t == "" { next }
        t ~ /^-?-?(vf|vf-append|vf-add|vf-pre)[ \t]*=.*vapoursynth/ { print "another VapourSynth filter is set (" t "): two filters would both run (SVP?)" }
        global && t ~ /^hwdec[ \t]*=/ { v = t; sub(/^hwdec[ \t]*=[ \t]*/, "", v); if (v !~ /-copy$/ && v != "no") print "a later global " q t q " overrides hwdec=auto-copy: VapourSynth needs copy-back decoding" }
        global && t ~ /^interpolation[ \t]*=[ \t]*yes/ { print "a later global " q t q " turns mpv" q "s frame blending back on" }'
}

tmp=''
stays() { say "mpv.conf: $conf could not be $1: it stays as it is${2:-}"; [ -z "$tmp" ] || rm -f "$tmp"; return 1; }
# the file with the block ($1 = its line ending): in place of the one that is there, else at the top
with_block() {
    block_lines "$conf" || return 1
    { [ -z "$b" ] || [ "$b" -le 1 ] || head -n $((b - 1)) "$conf"; } && block "$1" && if [ -n "$b" ]; then tail -n +$((e + 1)) "$conf"; else cat "$conf"; fi
}

install_conf() {
    dir=$(dirname "$conf")
    if [ -f "$conf" ]; then
        le=$(line_ending "$conf")
        block_lines "$conf"
        if [ -n "$b" ]; then
            if with_block "$le" | cmp -s - "$conf"; then say "mpv.conf: the PushMPC block is up to date ($conf)"
            elif [ "$dry" = 1 ]; then say "would: update the PushMPC block in $conf"
            elif put "$conf" with_block "$le"; then say "mpv.conf: PushMPC block updated ($conf)"
            else stays changed; return 1; fi
        else
            [ -f "$backup" ] || run cp -p "$conf" "$backup"
            if [ "$dry" = 1 ]; then say "would: put the PushMPC block at the top of $conf"
            elif put "$conf" with_block "$le"; then say "mpv.conf: PushMPC block added ($conf; backup $backup)"
            else stays changed; return 1; fi
        fi
        c=$(conflicts "$conf")
        [ -n "$c" ] && printf '%s\n' "$c" | sed 's/^/warning: /'
    else
        how=file
        [ -d "$dir" ] || how=created-dir
        if [ "$dry" = 1 ]; then say "would: create $conf with the PushMPC block"; return 0; fi
        [ "$how" = created-dir ] && mkdir -p "$dir"
        printf '%s' "$how" > "$absent"
        put "$conf" block lf || { rm -f "$absent"; [ "$how" != created-dir ] || rmdir "$dir" 2>/dev/null; stays written; return 1; }
        say "mpv.conf: created with the PushMPC block ($conf)"
    fi
    [ -f "$script" ] || say "note: $script does not exist yet (install the plugin and pushmpc.vpy there, or pass --script)"
    return 0
}

uninstall_conf() {
    if [ ! -f "$conf" ]; then
        [ -f "$absent" ] && run rm -f "$absent"
        say "mpv.conf: none ($conf)"; return 0
    fi
    tmp=$conf.pushmpc-tmp.$$
    strip_block "$conf" > "$tmp" && strip_block "$conf" | cmp -s - "$tmp" || { stays "read or copied" ", run this again"; return 1; }
    if [ -f "$absent" ]; then
        how=$(cat "$absent")
        if left=$(tr -d ' \t\r\n' < "$tmp") && [ -z "$left" ]; then
            rm -f "$tmp"
            run rm -f "$conf" "$absent"
            dir=$(dirname "$conf")
            if [ "$how" = created-dir ] && [ "$dry" = 0 ] && [ -z "$(ls -A "$dir" 2>/dev/null)" ]; then rmdir "$dir"; fi
            say "mpv.conf: removed (PushMPC had created it)"; return 0
        fi
        if [ "$dry" = 1 ]; then rm -f "$tmp"; say "would: remove the PushMPC block from $conf"; return 0; fi
        put "$conf" cat "$tmp" || { stays changed ", run this again"; return 1; }
        rm -f "$tmp" "$absent"
        say "mpv.conf: block removed; your later additions kept"; return 0
    fi
    if [ -f "$backup" ]; then
        if cmp -s "$tmp" "$backup"; then
            rm -f "$tmp"
            if [ "$dry" = 1 ]; then say "would: restore $conf from $backup"; return 0; fi
            put "$conf" cat "$backup" || { stays "put back" ", run this again (the backup: $backup)"; return 1; }
            rm -f "$backup"
            say "mpv.conf: restored exactly from the backup"; return 0
        fi
        if [ "$dry" = 1 ]; then rm -f "$tmp"; say "would: remove the PushMPC block from $conf"; return 0; fi
        put "$conf" cat "$tmp" || { stays changed ", run this again"; return 1; }
        rm -f "$tmp"
        say "mpv.conf: block removed; mpv.conf changed since the install, so the backup stays at $backup"; return 0
    fi
    if cmp -s "$tmp" "$conf"; then rm -f "$tmp"; say "mpv.conf: no PushMPC block"; return 0; fi
    if [ "$dry" = 1 ]; then rm -f "$tmp"; say "would: remove the PushMPC block from $conf"; return 0; fi
    put "$conf" cat "$tmp" || { stays changed ", run this again"; return 1; }
    rm -f "$tmp"
    say "mpv.conf: block removed (no backup was found)"
}

have() { [ "${PUSHMPC_NO_PATH:-0}" = 1 ] && return 1; command -v "$1" >/dev/null 2>&1; }

players() {
    if have mpv; then say "player: mpv ($(command -v mpv)) reads $conf"; fi
    if have celluloid || [ -d "$cfg/celluloid" ]; then
        say "player: Celluloid: turn on Preferences > Config Files > 'Load mpv configuration file' and choose $conf"
    fi
    if have haruna || [ -f "$cfg/haruna/haruna.conf" ]; then
        say "player: Haruna: no documented switch for $conf (to verify); add the block's options in Haruna's own mpv settings if it ignores the file"
    fi
    for fp in io.mpv.Mpv io.github.celluloid_player.Celluloid org.kde.haruna; do
        [ -d "$HOME/.var/app/$fp" ] && say "player: Flatpak $fp: its config is $HOME/.var/app/$fp/config/mpv/mpv.conf and its mpv may lack VapourSynth (not changed)"
    done
    [ -d "$HOME/snap/mpv" ] && say "player: Snap mpv: its own config folder, may lack VapourSynth (not changed)"
    if [ "$os" = darwin ]; then
        if [ -d /Applications/IINA.app ] || [ -d "$HOME/Applications/IINA.app" ]; then
            say "player: IINA: its own libmpv has no VapourSynth, so it cannot run this filter; use the PushMPC IINA plugin (shaders + smooth motion) instead"
        else
            say "note: IINA reads $(dirname "$conf") only with Settings > Advanced > 'Use config directory' on"
        fi
    fi
    return 0
}

status() {
    say "mpv.conf: $conf"
    if [ -f "$conf" ]; then
        block_lines "$conf"
        if [ -n "$b" ]; then say "  PushMPC block: installed (lines $b-$e)"; else say "  PushMPC block: not installed"; fi
        c=$(conflicts "$conf")
        [ -n "$c" ] && printf '%s\n' "$c" | sed 's/^/  warning: /'
    else say "  (no file)"; fi
    [ -f "$backup" ] && say "  backup: $backup"
    [ -f "$absent" ] && say "  created by PushMPC ($absent)"
    say "pushmpc.vpy: $script$( [ -f "$script" ] || printf ' (missing)')"
    players
}

case $action in
    install) install_conf; rc=$?; players; exit $rc ;;
    uninstall) uninstall_conf ;;
    status) status ;;
    *) echo "usage: mpv-integration.sh install|uninstall|status [--script <pushmpc.vpy>] [--conf <mpv.conf>] [--buffered N] [--concurrent N] [--extra LINE]... [--dry-run]" >&2; exit 2 ;;
esac
