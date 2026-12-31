# plex-macos-app-ends.sh (sourced by plex-macos-install-self-test.sh; "self": its own rows, on stand-ins): does a player end when it is asked to, and whose fault is it if not?
# The player as its maker ships it is asked first, then the same one with our part in it. Test only: nothing of PushMPC closes a player.
#   app_ends <process> [<file>]        asks by SIGTERM; says after how many seconds it was gone, or "stays" (30 s). A file: what its threads do then goes there
#   app_shut <process> <bundle>        as a person does it: Quit, by Apple event; what is still there after 20 s is ended by force. Says which it was
#   app_verdict <stock> <ours>         the two answers of app_ends ("": it did not run): one line; 1 = ours
tick=${tick:-1}   # a second; the rows run faster
app_gone() {   # $1 = process, $2 = seconds: says after how many it was gone
    local i; for i in $(seq 0 "$2"); do pgrep -x "$1" > /dev/null || { echo "$i"; return 0; }; sleep "$tick"; done; return 1
}
app_ends() {
    local pid; pid=$(pgrep -x "$1" | head -1); [ -n "$pid" ] || return 0
    pkill -x "$1"; app_gone "$1" 30 && return 0
    echo stays; [ -z "${2:-}" ] || sudo -n sample "$pid" 5 -file "$2" > /dev/null 2>&1 || echo "no sample of $1 (pid $pid)" > "$2"
}
app_shut() {
    pgrep -x "$1" > /dev/null || { echo "was not open"; return 0; }
    # bounded: a question whether this shell may control the player would wait for an answer
    local said how='did not end by Quit either'
    said=$(perl -e 'alarm shift; exec @ARGV' 20 osascript -e "tell application \"$2\" to quit" 2>&1) || how="Quit did not reach it or got no answer in 20 s (${said:-nothing said})"
    app_gone "$1" 20 > /dev/null && { echo "ended by Quit, as a person does it"; return 0; }
    pkill -9 -x "$1"; app_gone "$1" 10 > /dev/null && { echo "$how: ended by force"; return 0; }
    echo "still there after a kill"; return 1
}
app_verdict() {
    case "$1/$2" in
        */) echo "with our part it was not open any more when it was asked"; return 0 ;;
        /stays) echo "stays with our part, and nobody saw the player alone: OURS until shown otherwise"; return 1 ;;
        stays/stays) echo "stays with our part and without it: the player's own way"; return 0 ;;
        */stays) echo "ends after $1 s alone and stays with our part: OURS"; return 1 ;;
        *) echo "ends after $2 s with our part, alone: ${1:-not seen}" ;;
    esac
}
if [ "${1:-}" = self ]; then
    # a stand-in player: asked = what ended it so far; it ends by what $ends names
    tick=0; bad=0; state=$(mktemp); pgrep() { ! grep -qE "^($ends)\$" "$state" && echo 4711; }
    pkill() { [ "$1" = -9 ] && echo force >> "$state" || echo term >> "$state"; }; perl() { echo quit >> "$state"; [ "$ends" != 'force|deaf' ] || { echo 'not allowed'; return 1; }; }; sudo() { echo "its threads" > "$6"; }
    is() { if [ "$2" = "$3" ]; then echo "ok: $1: $2"; else echo "FAIL: $1: $2, wanted $3"; bad=1; fi; }
    for row in 'term|0|' 'quit|stays|ended by Quit, as a person does it' 'force|stays|did not end by Quit either: ended by force' \
        'force/deaf|stays|Quit did not reach it or got no answer in 20 s (not allowed): ended by force'; do
        ends=${row%%|*}; ends=${ends/\//|}; row=${row#*|}; : > "$state"; out=$(mktemp); is "a player that ends by $ends, asked" "$(app_ends P "$out")" "${row%%|*}"
        [ "${row%%|*}" != stays ] || { is "... what it does then" "$(cat "$out")" "its threads"; is "... closed" "$(app_shut P /P.app)" "${row#*|}"; }; rm -f "$out"
    done
    for row in '2|3|0' '2|stays|1' 'stays|stays|0' 'stays|4|0' '|stays|1' '|3|0' '2||0'; do
        o=${row#*|}; said=$(app_verdict "${row%%|*}" "${o%%|*}"); rc=$?; is "alone ${row%%|*}, with our part ${o%%|*} ($said)" "$rc" "${row##*|}"
    done
    rm -f "$state"; exit $bad
fi
