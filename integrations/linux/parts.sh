# parts.sh: the parts PushMPC sets up on Linux and macOS, through the one component engine (pushmpc-components: app/components;
# the catalogue's rows for these systems: schema/components.json; pins.json = the files of those it fetches itself). Sourced by setup.sh and install.sh, which set here (their own folder),
# pm (the install folder), os (uname -s), dry and opts (the options each part's script gets). The engine calls back
#   sh <here>/<setup.sh|install.sh> part install|uninstall <id>     exit 0 done, 3 nothing for it here, 4 the user said no, else failed
# and keeps what was done, and every No, in $pm/components-state.json: a part the user removed stays removed at the next run.
prog=$here/pushmpc-components
own='setup.sh install.sh parts.sh pins.json bundle.json release-key.xml pushmpc-components'   # what an installed copy keeps of the download, to repair and remove its parts without it
[ -f "$prog" ] || { echo "PushMPC: $prog is missing (run this from the unpacked PushMPC folder)" >&2; exit 1; }
root=$pm
engine() { c=$1; shift; PUSHMPC_PART_OPTS=$opts "$prog" "$c" --install-dir "$root" --scripts "$here" --os "$( [ "$os" = Darwin ] && echo macos || echo linux )" "$@"; }
# a PushMPC set up before the engine: its two state files become records, once (install-state stays: the player edits' undo list)
parts_adopt() {
    [ -f "$pm/components-state.json" ] && return 0
    ids=$( { [ -f "$pm/setup-state" ] && cat "$pm/setup-state"; [ -s "$pm/install-state" ] && echo mpv-players
             [ -d "$pm/pmml/graphs/anime-sr" ] && printf 'artcnn\ncunny\nanimesr\n'; [ -d "$pm/pmml/content-model" ] && echo content-model
             sed -n 's/^nvvfx$/nvvfx/p; s/^flatpak-mpv-installed$/flatpak-mpv/p' "$pm/install-state"; } 2>/dev/null | tr '\n' ',')
    [ -n "$ids" ] || return 0
    [ "$dry" = 1 ] || [ -f "$pm/pmml/graphs/synth-yuv.onnx" ] || rm -f "$pm/pmml/graphs/"sr_*.onnx "$pm/pmml/graphs/anime-sr/"sr-*.onnx   # graphs without their runtime: it has them now
    engine adopt --ids "${ids%,}" || exit 1
    [ "$dry" = 1 ] || rm -f "$pm/setup-state"
}
parts_install() {   # <id=removed|wanted,...> [<ids, all without>]; a dry run works on a copy of the store
    nopins=''
    if [ "$dry" = 1 ]; then   # the scripts say what they would do; without pin data nothing is fetched
        root=$(mktemp -d); cp "$pm"/components-state.* "$root/" 2>/dev/null; nopins=$root/no-pins; printf '{}' > "$nopins"
        [ ! -f "$here/pins.json" ] || say "would: fetch the pinned files this system lacks (animation detection, anime upscalers)"
    fi
    parts_adopt
    engine provision --user "$1" --ids "${2:-}" ${nopins:+--pins "$nopins"}; rc=$?
    if [ "$dry" = 1 ]; then rm -rf "$root"
    else for f in $own; do [ "$here" = "$pm" ] || [ ! -f "$here/$f" ] || cp "$here/$f" "$pm/$f"; done; fi
    return $rc
}
parts_remove() {   # [<ids to keep> [<ids, all without>]]; what is left of PushMPC goes with the last part
    if [ "$dry" = 1 ]; then say "would: remove these parts, then $pm:"; engine list; return 0; fi
    [ -d "$pm" ] || return 0
    parts_adopt
    engine remove-all --keep "${1:-}" --ids "${2:-}" || { echo "PushMPC: some parts could not be removed (see above); run this again" >&2; return 1; }
    [ -f "$pm/components-state.json" ] || for f in install-state auto-plan.txt $own; do rm -f "$pm/$f"; done
    rmdir "$pm" 2>/dev/null
    return 0
}
