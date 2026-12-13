#!/bin/sh
# Kodi on an Android emulator for run_cases.py (--kodi "sh android-kodi.sh"): starts Kodi (with a file: Android's
# "open with" intent, as a file manager does), then stays until Kodi's process is gone (drive.py quits Kodi over
# JSON-RPC) or $PM_KODI_MAX seconds passed ($PM_KODI_FIRST_MAX for a start without a file: the first start, where Kodi
# quits once its JSON-RPC answered the enable); JSON-RPC reaches the device through adb forward tcp:9090.
#   android-kodi.sh [file on the device]
pkg=org.xbmc.kodi
max=${PM_KODI_MAX:-120}
adb forward tcp:9090 tcp:9090 >/dev/null
if [ -n "${1:-}" ]; then
    case $1 in *.mkv) t=video/x-matroska ;; *.mp4) t=video/mp4 ;; *.ts) t=video/mp2t ;; *) t='video/*' ;; esac
    adb shell am start -W -a android.intent.action.VIEW -d "file://$1" -t "$t" -n "$pkg/.Splash" >/dev/null
else
    max=${PM_KODI_FIRST_MAX:-$max}
    adb shell am start -W -n "$pkg/.Splash" >/dev/null
fi
running() { [ -n "$(adb shell pidof "$pkg" 2>/dev/null | tr -d '\r')" ]; }
# until Kodi's process is there (am start -W returns with the Splash activity; a fixed 5 s stood here)
i=0
until running || [ "$i" -ge 30 ]; do sleep 1; i=$((i + 1)); done
running && echo "kodi process up after ${i} s" || echo "kodi process not there after ${i} s"
i=0
while [ "$i" -lt "$max" ]; do
    running || break
    sleep 2; i=$((i + 2))
done
echo "kodi process gone after ${i} s (cap ${max} s)"
adb shell am force-stop "$pkg"
