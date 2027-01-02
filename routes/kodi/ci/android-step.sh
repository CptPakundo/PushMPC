#!/bin/sh
# Steps around each Kodi start in the Android emulator (android-test.sh, run_cases.py --before / --after / --diag):
#   android-step.sh stopped                      wait until Kodi's process is gone (force-stop it once more after 30 s)
#   android-step.sh before <home> <dev>          Kodi fully stopped, then push the local home, then read the add-on's
#                                                settings back from the device (what Kodi loads on this start)
#   android-step.sh after <home> <dev>           pull Kodi's log and add-on database, read the add-on's settings back
#   android-step.sh quit                         quit Kodi over JSON-RPC (answered within 60 s), then wait until it is gone
#   android-step.sh stack                        the last crash of Kodi since the last "before", as Android keeps it (empty: none)
#   android-step.sh diag <dev> <label> [log]     print Kodi's log tail (the device's, or a local copy) and Kodi's logcat
#                                                lines into the job log: a harness failure explained without artifacts
pkg=org.xbmc.kodi
step=$1; shift

running() { [ -n "$(adb shell pidof "$pkg" 2>/dev/null | tr -d '\r')" ]; }

stopped() {
    i=0
    while running && [ "$i" -lt 30 ]; do sleep 1; i=$((i + 1)); done
    if running; then
        echo "::warning title=kodi-android::Kodi's process still there ${i} s after it was stopped: force-stopping it again"
        adb shell am force-stop "$pkg"
        j=0; while running && [ "$j" -lt 30 ]; do sleep 1; j=$((j + 1)); done
        running && { echo "::error title=kodi-android::Kodi's process did not go away"; return 1; }
    fi
    echo "kodi-step: Kodi stopped (${i} s)"
}

settings_file() { echo "$1/.kodi/userdata/addon_data/inputstream.pushmpc/settings.xml"; }

case $step in
stopped)
    stopped ;;
before)
    home=$1; dev=$2
    stopped || exit 1
    adb shell rm -f "$dev/.kodi/temp/kodi.log"   # the log of the case before: a Kodi that dies before it writes one has none (run_cases.py starts it once more then)
    adb logcat -b crash -c   # stack: of this start alone
    adb shell mkdir -p "$dev/.kodi" && adb push "$home/." "$dev/.kodi/" >/dev/null || { echo "::error title=kodi-android::push of Kodi's home failed"; exit 1; }
    loc="$home/userdata/addon_data/inputstream.pushmpc/settings.xml"
    if [ -f "$loc" ]; then
        on=$(adb shell cat "$(settings_file "$dev")" 2>&1 | tr -d '\r')
        if [ "$on" = "$(cat "$loc")" ]; then
            echo "kodi-step: add-on settings on the device = the case's: $(echo "$on" | grep -o 'id="[a-z0-9]*">[^<]*' | sed 's/id="//; s/">/=/' | tr '\n' ' ')"
        else
            echo "::error title=kodi-android::the add-on settings on the device differ from the case's"
            echo "device:"; echo "$on"; echo "case:"; cat "$loc"
            exit 1
        fi
    fi ;;
after)
    home=$1; dev=$2
    mkdir -p "$home/userdata" "$home/temp"
    adb pull "$dev/.kodi/userdata/Database" "$home/userdata/" >/dev/null 2>&1
    adb pull "$dev/.kodi/temp/kodi.log" "$home/temp/kodi.log" >/dev/null 2>&1
    adb shell ls "$dev/.kodi/userdata/addon_data/inputstream.pushmpc"
    adb shell cat "$(settings_file "$dev")" 2>&1 | grep -h enabled
    true ;;
quit)
    adb forward tcp:9090 tcp:9090 >/dev/null
    python3 -I - <<'EOF'
import json, socket, time
t0 = time.time()
while time.time() - t0 < 60:
    try:
        with socket.create_connection(("127.0.0.1", 9090), timeout=5) as s:
            s.sendall(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "Application.Quit"}).encode())
            s.settimeout(5)
            r = s.recv(4096).decode("utf-8", "replace")
            if r:
                print(f"kodi-step: JSON-RPC answered the quit after {time.time() - t0:.0f} s: {r.strip()[:120]}")
                break
    except OSError:
        pass
    time.sleep(2)
else:
    print("kodi-step: JSON-RPC did not answer the quit in 60 s")
EOF
    stopped ;;
stack)   # a crash begins with a line of stars and names its process before its frames
    adb logcat -b crash -d 2>/dev/null | tr -d '\r' | awk -v who=">>> $pkg <<<" '/\*\*\* \*\*\* \*\*\*/ { one = "" } { one = one $0 "\n"; if (index(one, who)) last = one } END { printf "%s", last }' ;;
diag)
    dev=$1; label=$2; log=${3:-}
    echo "::group::diagnostics: $label"
    if [ -n "$log" ] && [ -f "$log" ]; then
        echo "--- $log: PushMPC and add-on lines"
        grep -E "PushMPC|inputstream\.pushmpc|CAddonSettings|CAddonMgr|ERROR" "$log" | tail -n 40
        echo "--- $log: last 60 lines"
        tail -n 60 "$log"
    else
        echo "--- Kodi's log on the device: last 80 lines"
        adb shell tail -n 80 "$dev/.kodi/temp/kodi.log" 2>&1 | tr -d '\r'
        echo "--- Kodi's process: $(adb shell pidof "$pkg" 2>/dev/null | tr -d '\r')"
        echo "--- logcat: Kodi, crashes, ANRs (last 60)"
        adb logcat -d -v time 2>/dev/null | tr -d '\r' | grep -E "kodi|xbmc|Kodi|FATAL|AndroidRuntime|ANR in|DEBUG +:|libc +:|ActivityManager.*$pkg" | tail -n 60
    fi
    echo "::endgroup::"
    # the group can be folded away: the first lines of the tail, outside it, say where it stopped
    [ -z "$log" ] && echo "diagnostics ($label): last Kodi log line: $(adb shell tail -n 1 "$dev/.kodi/temp/kodi.log" 2>&1 | tr -d '\r')"
    true ;;
*)
    echo "android-step.sh: unknown step $step" >&2; exit 2 ;;
esac
