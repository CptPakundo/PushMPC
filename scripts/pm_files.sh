# pm_files.sh: the files of a part that a script sets up in a folder where others put files too (the Kodi add-on, the IINA plug-in, NVIDIA's
# effects). Sourced by those scripts, with lib = the folder this file and pm_names.sh lie in. What an install puts there it lists in
# <folder>/components-state.json, the record every program of ours reads (logic/components/installed.h, one part, paths below that folder); an
# install and an uninstall take the files that list names and nothing else (the rule: logic/update/mover.h Leaves, scripts/pm_install_files.ps1
# Remove-PartFiles). A folder without a list holds nothing of ours.
. "$lib/pm_names.sh"

pm_files_of() { (cd "$1" && find . ! -type d | sed 's|^\./||' | LC_ALL=C sort); }
pm_sha() { if command -v sha256sum >/dev/null 2>&1; then sha256sum < "$1"; else shasum -a 256 < "$1"; fi | cut -d' ' -f1 | tr 'a-f' 'A-F'; }   # from stdin: given a name with a backslash, sha256sum escapes its output
pm_record_version() { sed -n 's/.*"version": "\([^"]*\)".*/\1/p' "$1/$PM_kComponentsStateJson" 2>/dev/null; }
pm_listed() {   # <folder>: "<sha256> <path>" a line
    [ ! -f "$1/$PM_kComponentsStateJson" ] || awk '{ while (match($0, /"path": "[^"]*", "size": [0-9]+, "sha256": "[0-9A-Fa-f]*"/)) {
        split(substr($0, RSTART, RLENGTH), p, "\""); $0 = substr($0, RSTART + RLENGTH); if (("/" p[4] "/") !~ /\/(\.\.)?\//) print p[10], p[4] } }' "$1/$PM_kComponentsStateJson"
}
pm_list() {   # <folder> <part> [<version>]: writes the list
    names=$(pm_files_of "$1")
    case $names in ''|*[\"\\]*) echo "pm_files: no list can be written for $1" >&2; return 1 ;; esac
    { printf '{"now": 4, "oldest": 1, "records": {\n  "%s": {"status": "installed", "by": "auto", "why": "", %s"files": [' "$2" "${3:+\"version\": \"$3\", }"
      sep=''; printf '%s\n' "$names" | while IFS= read -r f; do printf '%s{"path": "%s", "size": %s, "sha256": "%s"}' "$sep" "$f" "$(wc -c < "$1/$f" | tr -d ' ')" "$(pm_sha "$1/$f")"; sep=', '; done
      printf ']}\n}}\n'; } > "$1/$PM_kComponentsStateJson"
}
pm_theirs() {   # <folder> <path> <its hash on the list>: a listed text that a person changed
    case " $PM_kByHand " in *" .${2##*.} "*) [ "$(pm_sha "$1/$2")" != "$3" ] ;; *) false ;; esac
}
# an exchange that was cut off: the folder is put back
pm_whole() { [ -e "$1" ] || [ ! -d "$1.old" ] || mv "$1.old" "$1"; }
# pm_put <new set> <folder> <part> [<version>]: the new set, a folder beside it, takes the folder's place. The files that are not ours are copied into
# it first; one in the way of a new file, and a listed text that was changed, gets the name <name>.yours. 1 = nothing was changed
pm_put() (
    new=$1; at=$2; pm_whole "$at"; pm_list "$new" "$3" "${4:-}" || exit 1
    if [ -d "$at" ]; then
        had=$(pm_listed "$at")
        pm_files_of "$at" | while IFS= read -r f; do
            [ "$f" != "$PM_kComponentsStateJson" ] || continue
            to=$f; sha=$(printf '%s\n' "$had" | f=$f awk 'substr($0, index($0, " ") + 1) == ENVIRON["f"] { print $1; exit }')
            if [ -n "$sha" ]; then pm_theirs "$at" "$f" "$sha" || continue; to=; elif [ -e "$new/$f" ]; then ! cmp -s "$at/$f" "$new/$f" || continue; to=; fi
            n=''; while [ -z "$to" ]; do to=$f.yours$n; [ ! -e "$new/$to" ] && [ ! -e "$at/$to" ] || to=''; n=$((${n:-1} + 1)); done
            mkdir -p "$(dirname "$new/$to")" && cp -pP "$at/$f" "$new/$to" || exit 1
        done || exit 1
        rm -rf "$at.old"; mv "$at" "$at.old" || exit 1
    fi
    mv "$new" "$at" || { pm_whole "$at"; exit 1; }
    rm -rf "$at.old"
)
# pm_take <folder>: what its list names goes, then the folders that are empty. 1 = the folder stays: files are in it that are not ours
pm_take() (
    at=$1; pm_whole "$at"
    pm_listed "$at" | while IFS= read -r l; do pm_theirs "$at" "${l#* }" "${l%% *}" || rm -f "$at/${l#* }"; done
    rm -f "$at/$PM_kComponentsStateJson"
    [ ! -d "$at" ] || find "$at" -depth -type d -exec rmdir {} \; 2>/dev/null
    [ ! -d "$at" ]
)
