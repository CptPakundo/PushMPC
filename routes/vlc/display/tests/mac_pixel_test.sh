#!/bin/bash
# mac_pixel_test.sh: PushMPC's macOS OpenGL output fork (pushmpc_macosx) in a real VLC, on the screen of the runner's logged-in GUI session. A moving film of 320x180 plays
# through VLC 3.0.24's own macosx output (vlc_macosx, built beside ours: VLC.app's cannot open without an accelerated OpenGL), ours, ours with Upscaling on by hand (fsr), and ours with SDR to HDR on.
# Each in the same windows: as it opens, larger, full screen, back, then in a pause at another size and in full screen, and opened in full screen. mac_picture.py finds the film
# in every picture of the screen: does it fill the window in its own shape, and is a fault ours or VLC's too? Then, in full screen:
#   - ours with upscaling off is VLC's own picture; FSR on by hand is another, of the same level and sharper; on Auto it is too, or the log says with its times that it is too slow for the film; Upscaling: Off in PushMPC's settings gives VLC's enlarging, whatever the option says;
#   - Colour vision assist, chosen in PushMPC's settings: the marks' colours move apart, the greys stay;
#   - SDR to HDR: On leaves the film as it is where the screen shows no HDR, and says so; with any screen allowed (PUSHMPC_HDR_ANY_SCREEN, which only a build with PM_HDR_ANY_SCREEN=ON reads) the layer shows the film in other
#     colours than the view: the curve's. What a screen makes of it, a picture of the screen cannot tell. LAYER=2: this Mac's OpenGL has no such layer (pm_layer_test): NOT RUN then.
# VLC looks for Chromecasts as soon as macOS opens its menus, and macOS 26 asks the user about that (the local network), over the film. No option of VLC's leaves it out: the modules
# that search are kept from this VLC, whichever output it plays through; the installed app stays as it is. A question that comes all the same is said, and the picture under it is not judged.
# A shot waits for its state: macOS moves a window into full screen and back in steps, which took a busy Mac over 3 s, with both windows on the screen meanwhile.
# Beside every shot <name>.png: <name>.sizes (the windows, the size the output was told, the layer's; a state that did not come) and the run's log.
# env: VLC (the VLC binary), PLUGDIR (folder with both plugins), OUT, LAYER.
set -u
OUT=${OUT:-res/mac-pixel}; mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd); here=$(cd "$(dirname "$0")" && pwd)
export VLC_PLUGIN_PATH="$PLUGDIR" XDG_CONFIG_HOME="$OUT/config"; ini="$XDG_CONFIG_HOME/pushmpc/settings.ini"; mkdir -p "${ini%/*}"; : > "$ini"   # PushMPC's settings, of this test alone
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT; port=42123; rc=0
judge() { python3 -I -B "$here/mac_picture.py" "$@"; }
judge self || { echo "::error::the judge of the pictures is wrong itself"; exit 1; }
judge film "$tmp/film.y4m" || exit 1
cat > "$tmp/windows.c" <<'END'
/* windows <pid>: the screen, and the windows of a program, in points; windows <pid> over: the others' that lie in front of its first */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
static int Number(CFDictionaryRef w, CFStringRef key) { int n = -1; CFNumberRef v = CFDictionaryGetValue(w, key); if (v) CFNumberGetValue(v, kCFNumberIntType, &n); return n; }
int main(int argc, char **argv)
{
    CGRect r = CGDisplayBounds(CGMainDisplayID()); const int pid = argc > 1 ? atoi(argv[1]) : 0, over = argc > 2; char who[128];
    if (!over) printf("screen %.0f %.0f\n", r.size.width, r.size.height);
    CFArrayRef all = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    for (CFIndex i = 0; all && i < CFArrayGetCount(all); i++) {
        CFDictionaryRef w = CFArrayGetValueAtIndex(all, i);
        if (over) {
            if (Number(w, kCGWindowOwnerPID) == pid && Number(w, kCGWindowLayer) == 0) break;
            CFStringRef name = CFDictionaryGetValue(w, kCGWindowOwnerName);
            if (!name || !CFStringGetCString(name, who, sizeof(who), kCFStringEncodingUTF8)) snprintf(who, sizeof(who), "?");
            if (Number(w, kCGWindowOwnerPID) != pid && CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(w, kCGWindowBounds), &r))
                printf("other %.0f %.0f %.0f %.0f %d %s\n", r.origin.x, r.origin.y, r.size.width, r.size.height, Number(w, kCGWindowLayer), who);
        } else if (Number(w, kCGWindowOwnerPID) == pid && CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(w, kCGWindowBounds), &r))
            printf("window %.0f %.0f %.0f %.0f %d\n", r.origin.x, r.origin.y, r.size.width, r.size.height, Number(w, kCGWindowLayer));
    }
    return 0;
}
END
clang -Wno-deprecated-declarations "$tmp/windows.c" -framework ApplicationServices -o "$tmp/windows" || { echo "::error::the list of windows does not build"; exit 1; }
screencapture -x "$OUT/desktop.png" || { echo "::error::screencapture failed"; exit 1; }
# what VLC asks on its first run, answered: metadata (VLCMainWindow.m, VLCFirstRun) and updates (Sparkle)
defaults write org.videolan.vlc VLCFirstRun -date "2026-01-01 00:00:00 +0000"
defaults write org.videolan.vlc SUHasLaunchedBefore -bool YES; defaults write org.videolan.vlc SUEnableAutomaticChecks -bool NO
pid=0; name=""; late=""
sizes() { "$tmp/windows" $pid; for w in "'resize'" 'PushMPC FSR: [0-9]' 'the layer draws'; do grep -a "$w" "$OUT/$name.log" | tail -1; done; }
settle() {   # $1 = full | window, $2 = the sizes before: until VLC has a window as large as the screen, or none but smaller ones, other than before, and nothing has moved for 3 s; 40 s at most, or until VLC has ended
    local now is last="" still=0 from=$SECONDS; late=""
    while [ $((SECONDS - from)) -lt 40 ] && kill -0 $pid 2>/dev/null; do
        now=$(sizes); is=$(awk '/^screen /{w=$2; h=$3} /^window / && $6 == 0 {n++; if ($4 >= w && $5 >= h) full=1} END{print full ? "full" : n ? "window" : "none"}' <<< "$now")
        if [ "$now" = "$last" ] && [ "$now" != "$2" ] && [ "$is" = "$1" ]; then still=$((still + 1)); [ $still -lt 6 ] || return 0; else still=0; fi
        last=$now; sleep 0.5
    done
    late="not reached in 40 s: $1, other than before and at rest"
}
quiet='(version 1)(allow default)(deny file-read* (regex #"/lib(bonjour|microdns)_plugin[.]dylib$"))'
sandbox-exec -p "$quiet" /usr/bin/true || { echo "::error::sandbox-exec does not take the profile that keeps VLC from searching the network"; exit 1; }
start() {   # $1 = name, rest = VLC options
    name=$1; shift; : > "$OUT/$name.log"
    sandbox-exec -p "$quiet" "$VLC" -I macosx --extraintf=oldrc --rc-fake-tty --rc-host="127.0.0.1:$port" --no-audio --no-video-title-show --no-osd --no-macosx-nativefullscreenmode --macosx-continue-playback=2 \
        --no-metadata-network-access -vv "$@" "$tmp/film.y4m" >> "$OUT/$name.log" 2>&1 &
    pid=$!
    for _ in $(seq 1 40); do ! grep -q 'Received first picture' "$OUT/$name.log" || break; sleep 0.5; done
    case " $* " in *" --fullscreen "*) settle full "" ;; *) settle window "" ;; esac
}
say() { echo "== told: $*" >> "$OUT/$name.log"; printf '%s\n' "$*" | nc -w 1 127.0.0.1 $port > /dev/null || { echo "::error::$name: VLC does not listen ($*)"; rc=1; }; }
go() { local before; before=$(sizes); say "${@:2}"; settle "$1" "$before"; }   # $1 = the state that comes of it, rest = what VLC is told
shot() {   # $1 = the picture's name
    screencapture -x -t bmp "$OUT/$1.bmp"
    { sizes; "$tmp/windows" $pid over; [ -z "$late" ] || echo "$late"; } > "$OUT/$1.sizes"
}
stop() {   # $1 = the output it has to be
    kill $pid 2>/dev/null; sleep 1; kill -9 $pid 2>/dev/null; wait $pid 2>/dev/null; port=$((port + 1))
    grep -ahE 'using vout display module|PushMPC FSR|PushMPC SDR to HDR|PushMPC: Upscaling|vout display error|passing over' "$OUT/$name.log" | sort | uniq -c | head -12
    ! grep -a 'Starting renderer discovery service' "$OUT/$name.log" || { echo "::error::$name: VLC searches the network all the same"; rc=1; }
    grep -aq "using vout display module \"$1\"" "$OUT/$name.log" || { echo "::error::$name: $1 did not open"; tail -30 "$OUT/$name.log"; rc=1; }
}
windows() {   # $1 = name, $2 = the output, rest = VLC options
    local n=$1 o=$2; shift 2; echo "== $n: $o"
    start "$n" --vout="$o" "$@"; shot "$n-window"
    go window vzoom 2; shot "$n-larger"; go full f on; shot "$n-full"; go window f off; shot "$n-back"
    say pause; sleep 1; go window vzoom 1.5; shot "$n-paused"; go full f on; shot "$n-paused-full"; stop "$o"
    start "$n-start" --vout="$o" --fullscreen "$@"; shot "$n-start-full"; stop "$o"
}
full() { local n=$1; shift; echo "== $n"; start "$n" --vout=pushmpc_macosx --fullscreen "$@"; shot "$n"; stop pushmpc_macosx; }
windows vlc vlc_macosx
windows ours pushmpc_macosx --pushmpc-gl-upscale=fsr   # as users have it: Auto, which leaves the enlarging out where it is too slow for the film
echo "Sharper=1" > "$ini"; windows fsr pushmpc_macosx; : > "$ini"   # switched on by hand: it stays
full off --pushmpc-gl-upscale=off
echo "Sharper=Off" > "$ini"; full set-off
printf 'Sharper=Off\nColourVision=GreenWeak\nColourVisionStrength=25\n' > "$ini"; full eyes   # 25: the judge still knows the marks by their colours
printf 'SdrToHdr=On\nHdrBoost=High\nSharper=1\n' > "$ini"; full hdr-asked
grep -q 'the screen says that it gets up to' "$OUT/hdr-asked.log" || { echo "::error::nobody looked at the screen"; rc=1; }
printf 'SdrToHdr=On\nHdrBoost=High\n' > "$ini"
if [ "${LAYER:-0}" != 2 ]; then export PUSHMPC_HDR_ANY_SCREEN=1; windows hdr pushmpc_macosx; unset PUSHMPC_HDR_ANY_SCREEN
else : > "$OUT/hdr.not-run"; echo "NOT RUN: the HDR layer in VLC, this Mac's OpenGL has none"; fi
judge judge "$OUT" 2>&1 | tee "$OUT/verdict.txt"; [ "${PIPESTATUS[0]}" = 0 ] || rc=1
for f in "$OUT"/*.bmp; do sips -s format png "$f" --out "${f%.bmp}.png" > /dev/null 2>&1 && rm -f "$f"; done
exit $rc
