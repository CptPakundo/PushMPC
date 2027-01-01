#!/bin/sh
# A part that a script sets up touches its own files only (scripts/pm_files.sh): the Kodi add-on, the IINA plug-in and NVIDIA's effects in a
# scratch HOME, each installed, installed anew and uninstalled with files of the user's in its folder. Stubs stand in for the Mac's tools, the
# wheel and the network. Run: sh files.tests.sh   (SH=dash sh files.tests.sh: the scripts under dash)
SH=${SH:-sh}
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd); . "$root/scripts/pm_names.sh"; record=${PM_kComponentsStateJson:-none}
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
bin=$work/bin; pkg=$work/pkg; set1=$work/set; home=''; pass=0; fail=0
mkdir -p "$bin"
printf '#!/bin/sh\nexit 1\n' > "$bin/curl"; cp "$bin/curl" "$bin/defaults"; cp "$bin/curl" "$bin/python3"
printf '#!/bin/sh\nfor a in "$@"; do to=$a; done; cp -R "%s/." "$to/"\n' "$set1" > "$bin/unzip"; cp "$bin/unzip" "$bin/ditto"
chmod 755 "$bin"/*; PATH=$bin:/usr/bin:/bin; export PATH
upper() { sha256sum < "$1" | cut -d' ' -f1 | tr 'a-f' 'A-F'; }
ship() {   # <version>: what the three packages hold
    rm -rf "$set1" "$pkg"; mkdir -p "$set1/lib" "$pkg/kodi22" "$pkg/iina"
    echo "<addon/>" > "$set1/addon.xml"; echo "program $1" > "$set1/lib/ours.so"; echo "as shipped $1" > "$set1/conf.json"
    if [ "$1" = 1 ]; then echo "only in 1" > "$set1/old.txt"; else echo "ours, new in $1" > "$set1/new.txt"; fi
    cp "$root/routes/kodi/install/install.sh" "$root/routes/mpv/install/pushmpc-mac-players.sh" "$root/scripts/nvidia-vfx-fetch.sh" "$root/scripts/pm_names.sh" "$pkg/"
    [ ! -f "$root/scripts/pm_files.sh" ] || cp "$root/scripts/pm_files.sh" "$pkg/"
    cp -R "$set1" "$pkg/kodi22/inputstream.pushmpc"; : > "$pkg/iina/PushMPC-$1.iinaplgz"
    mkdir -p "$home/.cache/pushmpc"; echo wheel > "$home/.cache/pushmpc/x.whl"
    { printf '{\n  "version": "%s",\n    "linux_x86_64": {\n      "wheel": "x.whl",\n      "url": "https://nowhere.invalid/x.whl",\n      "sha256": "%s",\n' "$1" "$(upper "$home/.cache/pushmpc/x.whl")"
      (cd "$set1" && find . -type f | sed 's|^\./||') | while read -r f; do printf '        { "name": "%s", "to": "%s", "size": %s, "sha256": "%s" },\n' "$f" "$f" "$(wc -c < "$set1/$f" | tr -d ' ')" "$(upper "$set1/$f")"; done
      printf '    }\n}\n'; } > "$pkg/nvidia-vfx-pin.json"
}
run() {   # <part> install|uninstall
    case $1 in
    kodi) HOME=$home KODI_HOME=$home/.kodi KODI_MAJOR=22 XDG_CONFIG_HOME='' $SH "$pkg/install.sh" "$2" ;;
    iina) HOME=$home $SH "$pkg/pushmpc-mac-players.sh" "$2" --only iina --no-selftest ;;
    nvidia) HOME=$home XDG_DATA_HOME='' XDG_CACHE_HOME='' PUSHMPC_NVVFX_DIR='' $SH "$pkg/nvidia-vfx-fetch.sh" $([ "$2" = install ] && echo --force --keep-wheel --accept-nvidia-license || echo --uninstall) ;;
    esac > "$work/out" 2>&1; rc=$?
}
fresh() {
    rm -rf "$work"/home*; home="$work/home of $1"; mkdir -p "$home/.kodi" "$home/Applications/IINA.app"
    case $1 in
    kodi) d="$home/.kodi/addons/inputstream.pushmpc" ;;
    iina) d="$home/Library/Application Support/com.colliderli.iina/plugins/com.pushmpc.iina.iinaplugin" ;;
    nvidia) d="$home/.local/share/pushmpc/nvidia-vfx" ;;
    esac
}
has() {   # the folder's files and what they hold, the list itself left out
    [ ! -d "$d" ] || (cd "$d" && find . -type f ! -name "$record" ! -name .version ! -name .files | LC_ALL=C sort | while IFS= read -r f; do printf '%s=%s;' "${f#./}" "$(cat "$f")"; done)
}
t() { if [ "$2" = "$3" ]; then pass=$((pass + 1)); else fail=$((fail + 1)); printf 'FAIL %s\n  is   %s\n  want %s\n' "$1" "$2" "$3"; sed 's/^/    /' "$work/out"; fi; }

for p in kodi iina nvidia; do
    fresh $p; ship 1; run $p install
    t "$p: installed" "$rc.$(has)" '0.addon.xml=<addon/>;conf.json=as shipped 1;lib/ours.so=program 1;old.txt=only in 1;'
    [ $p != kodi ] || t 'the list is the record the program reads (tests/contract reads the same text)' "$(cat "$d/$record" 2>&1)" "$(cat "$root/tests/data/shell_record.json")"
    echo mine > "$d/my notes.txt"; echo subs > "$d/lib/mine.srt"; echo 'mine too' > "$d/new.txt"; echo 'my choice' > "$d/conf.json"
    yours='conf.json.yours=my choice;'; mine='lib/mine.srt=subs;'; more='my notes.txt=mine;'; way='new.txt.yours=mine too;'
    two="0.addon.xml=<addon/>;conf.json=as shipped 2;${yours}${mine}lib/ours.so=program 2;${more}new.txt=ours, new in 2;${way}"
    ship 2; run $p install; t "$p: a newer one: the user's files are there, what was in the way beside its place" "$rc.$(has)" "$two"
    rm -f "$d/lib/ours.so"; run $p install; t "$p: once more: the same" "$rc.$(has)" "$two"
    mv "$d" "$d.old"; run $p install; t "$p: after an install that was cut off" "$rc.$(has).$(ls -d "$d".* 2>/dev/null)" "$two."
    echo 'again mine' > "$d/conf.json"; run $p uninstall
    t "$p: uninstalled: the user's files stay" "$rc.$(has)" "0.conf.json=again mine;${yours}${mine}${more}${way}"
    run $p install; t "$p: installed over what stayed" "$rc.$(has)" "0.addon.xml=<addon/>;conf.json=as shipped 2;${yours}conf.json.yours2=again mine;${mine}lib/ours.so=program 2;${more}new.txt=ours, new in 2;${way}"
    fresh $p; ship 1; run $p install; run $p uninstall; t "$p: without files of the user's nothing is left" "$rc.$([ -e "$d" ] && echo there)" 0.
    run $p install; rm -f "$pkg/pm_files.sh"; echo mine > "$d/mine"; run $p uninstall; t "$p: without the helper nothing is touched" "$([ $rc = 0 ] || echo stopped).$(cat "$d/mine" 2>&1)" stopped.mine
done
echo "files.tests.sh ($SH): $pass passed, $fail failed"
[ $fail = 0 ]
