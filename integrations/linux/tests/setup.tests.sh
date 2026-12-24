#!/bin/sh
# setup.sh's plan per graphics card (no GPU, no player, a scratch HOME): the family by pushcore's rules and the mpv
# route's engine by backend.h's order; then its parts through the component engine (PUSHMPC_COMPONENTS = its program, else built
# here) with a fake download: stub players and per-player installers that log their calls. Run from the repository root: sh integrations/linux/tests/setup.tests.sh
SH=sh
set -u
tool=integrations/linux/setup.sh
export PUSHMPC_TEST_MAC_ARCH=arm64   # a Mac here has an Apple chip, but for the rows that say otherwise
home=$(mktemp -d)
pass=0; fail=0
check() {   # check <gpu> <vulkan> <nvidia driver 0|1> <os> <expected text>...
    g=$1; vk=$2; nv=$3; os=$4; shift 4
    out=$(HOME=$home PUSHMPC_TEST_GPU="$g" PUSHMPC_TEST_VULKAN="$vk" PUSHMPC_TEST_NVIDIA_DRIVER=$nv PUSHMPC_TEST_UNAME=$os PATH=/usr/bin:/bin $SH $tool plan 2>&1)
    for want in "$@"; do
        if printf '%s\n' "$out" | grep -q -F -- "$want"; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL [$g / $os]: no '$want' in:"; printf '%s\n' "$out" | sed 's/^/    /'; fi
    done
}
check '10de:2684:NVIDIA GeForce RTX 4090' 'NVIDIA GeForce RTX 4090' 1 Linux 'family RTX 40' 'nvidia: RTX Video Super Resolution, frame generation by NVIDIA VFG (' "NVIDIA Video Effects: offered"
check '10de:2204:NVIDIA GeForce RTX 3090' 'NVIDIA GeForce RTX 3090' 1 Linux 'family RTX 30' 'frame generation by NVIDIA VFG* ('
check '10de:1e84:NVIDIA GeForce RTX 2070 SUPER' 'NVIDIA GeForce RTX 2070 SUPER' 1 Linux 'family RTX 20' 'frame generation by NVOF FG* (' 'cannot run: portable GPU engine on NVIDIA GeForce RTX 2070 SUPER'
check '10de:2684:NVIDIA GeForce RTX 4090' 'NVK' 0 Linux 'portable: the GPU engine on NVK' "needs NVIDIA's proprietary driver"
check '10de:1b80:NVIDIA GeForce GTX 1080' 'NVIDIA GeForce GTX 1080' 1 Linux 'family GTX' 'portable: the GPU engine on NVIDIA GeForce GTX 1080' 'NVIDIA Video Effects: not for this GPU'
check '1002:744c:AMD Radeon RX 7900 XTX' 'AMD Radeon RX 7900 XTX (RADV NAVI31)' 0 Linux 'family RX 7000' 'portable: the GPU engine on AMD Radeon RX 7900 XTX'
check '1002:73bf:AMD Radeon RX 6800 XT' '' 0 Linux 'family RX 6000' 'portable: the CPU engine'
check '1002:67df:AMD Radeon RX 580' '' 0 Linux 'family Radeon' 'portable: the CPU engine'
check '8086:56a0:Intel Arc A770' 'Intel(R) Arc(tm) A770 Graphics (DG2)' 0 Linux 'family Intel' 'portable: the GPU engine on Intel'
check '106b:0:Apple M4' '' 0 Darwin 'family Apple' 'apple: VideoToolbox frame interpolation' "Capture mode: comes with Homebrew's pushmpc"
check 'none' '' 0 Linux 'family none' 'portable: the CPU engine' 'Capture mode: not in this download'
# the pmml runtime installed: ml before portable
mkdir -p "$home/.local/share/pushmpc/pmml/graphs"; : > "$home/.local/share/pushmpc/pmml/graphs/synth-yuv.onnx"
check '1002:744c:AMD Radeon RX 7900 XTX' 'AMD Radeon RX 7900 XTX (RADV NAVI31)' 0 Linux 'ml: PushFlow (RIFE) through pmml'
check '10de:1e84:NVIDIA GeForce RTX 2070 SUPER' 'NVIDIA GeForce RTX 2070 SUPER' 1 Linux 'cannot run: ml (PushFlow through pmml'
# capture mode ships on Linux (the tarball's capture/, release.yml requires it): installed, it is offered
mkdir -p "$home/.local/share/pushmpc/capture"; printf '#!/bin/sh
' > "$home/.local/share/pushmpc/capture/pushmpc-capture"; chmod 755 "$home/.local/share/pushmpc/capture/pushmpc-capture"
check 'none' '' 0 Linux 'Capture mode: available for players with no other route'
rm -rf "$home"

# the parts: install, one removed by the user, a failing installer, uninstall
prog=${PUSHMPC_COMPONENTS:-}
[ -n "$prog" ] || { prog=$(mktemp -d)/pushmpc-components; sh app/components/build.sh "$prog" || exit 1; }
node=$(command -v node) || { echo 'FAIL parts: no node here'; fail=$((fail + 1)); }
home=$(mktemp -d); dl=$(mktemp -d); bin=$dl/bin; log=$dl/calls; st=$home/.local/share/pushmpc/components-state.json
mkdir -p "$bin" "$dl/vsplugin" "$dl/vlc" "$dl/kodi" "$dl/capture" "$dl/app"
cp integrations/linux/setup.sh integrations/linux/install.sh integrations/linux/parts.sh integrations/mpv/mpv-integration.sh "$dl/"; cp "$prog" "$dl/pushmpc-components"
for f in vsplugin/pushmpc_vs.so vsplugin/pushmpc.vpy vlc/libpushmpc_plugin.so capture/pm_names.sh app/theapp.png; do : > "$dl/$f"; done
printf '[Desktop Entry]\nName=The App\nExec=theapp\nIcon=theapp\n' > "$dl/app/theapp.desktop"
for s in app/theapp vlc/pushmpc-vlc.sh kodi/install.sh capture/pushmpc-capture.sh capture/pushmpc-capture bin/vlc bin/kodi bin/pushmpc-setup bin/ldconfig; do
    printf '#!/bin/sh\necho "%s $1" >> "%s"\n[ "%s $1" != "$(cat "%s/fails" 2>/dev/null)" ]\n' "$s" "$log" "$s" "$dl" > "$dl/$s"; chmod 755 "$dl/$s"
done
setup() { : > "$log"; out=$(HOME=$home XDG_DATA_HOME='' XDG_CONFIG_HOME='' PUSHMPC_TEST_GPU=none PUSHMPC_TEST_VULKAN='' PUSHMPC_TEST_UNAME=$os PATH=$path $SH "${from:-$dl}/setup.sh" "$@" < /dev/null 2>&1); rc=$?; }
part() { if [ "$2" = none ]; then ! grep -q "\"$1\"" "$st"; else grep -q "\"$1\": {\"status\": \"$2\", \"by\": \"$3\"" "$st"; fi; }
t() { what=$1; shift; if "$@"; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL parts: $what (exit $rc)"; printf '%s\n' "$out" | sed 's/^/    /'; cat "$st" "$log" 2>/dev/null; fi; }
os=Linux; from=''
# the part the engine fetches itself, from a file here; repair and reinstall need nothing of the unpacked download
curl=$(command -v curl) || { echo 'FAIL parts: no curl here'; fail=$((fail + 1)); }
path=$bin:/usr/bin:/bin:${curl%/*}; rc=''
win=/c/Windows/System32; [ ! -f $win/tar.exe ] || cp $win/tar.exe "$bin/"   # on a Windows PC: Git's tar takes C: for another computer
url() { u=$(cygpath -m "$1" 2>/dev/null || echo "$1"); echo "file:///${u#/}"; }
# the download as a release packs it, its list signed with a key made here; what an installed copy fetches again
web=$(mktemp -d); key=$web/key; openssl genrsa -out "$key" 3072 2>/dev/null
PUSHMPC_RELEASE_TAG=beta.3 sh app/components/bundle.sh "$dl" pushmpc-test 1.0.0 top
t 'the download names its release' grep -q '"tag": "v1.0.0-beta.3", "folder": "top", "list": "https://github.com/.*/releases/download/v1.0.0-beta.3/release.json"' "$dl/bundle.json"
sed "s|https:.*release.json|$(url "$web/release.json")|" "$dl/bundle.json" > "$web/b"; cp "$web/b" "$dl/bundle.json"
printf '<RSAKeyValue><Modulus>%s</Modulus><Exponent>AQAB</Exponent></RSAKeyValue>' "$(openssl rsa -in "$key" -RSAPublicKey_out -outform DER 2>/dev/null | tail -c +10 | head -c 384 | openssl base64 -A)" > "$dl/release-key.xml"   # DER: 9 bytes before the 3072-bit modulus
python=$(command -v py || command -v python3)   # the same path before and after PATH changes; py: a Windows PC
pack() { "$python" packaging/parts.py "$1" linux x86_64 "$2" "$web" ${3:+"$3"} > /dev/null || { echo 'FAIL parts: packaging/parts.py'; fail=$((fail + 1)); }; }   # <folder> <version> [<the last release>]
release() {   # <tag> [<release>]: the list of the parts packed last, signed
    { printf '{"schema": 3, "release": "%s", "tag": "%s", "repository": "https://h/r", "components": ' "${2:-1.0.0}" "$1"; tr -d '\n' < "$web/parts-linux-x86_64.json" | sed 's/^{"parts": //; s/^{ *"parts": //'; } > "$web/release.json"
    openssl dgst -sha256 -sign "$key" -out "$web/sig" "$web/release.json"; openssl base64 -A -in "$web/sig" -out "$web/release.json.sig"
}
model=$home/.local/share/pushmpc/pmml/content-model/m.onnx; printf 'the model' > "$dl/m.onnx"; sha=$(sha256sum < "$dl/m.onnx" | cut -d' ' -f1)
file() { printf '{"files": [{"rel": "pmml/%s/%s", "url": "%s", "sha256": "%s", "size": 9}]}' "$1" "$2" "$(url "$dl/m.onnx")" "$sha"; }
printf '{"content-model": %s, "artcnn": %s, "cunny": %s, "animesr": %s}' "$(file content-model m.onnx)" "$(file graphs/anime-sr a.onnx)" "$(file graphs/anime-sr b.pickle)" "$(file graphs/anime-sr c.pth)" > "$dl/pins.json"
pack "$dl" 1.0.0; release v1.0.0-beta.3
t 'every folder of the download is a part with its manifest' test "$(cd "$dl" && ls -d parts/*/manifest.txt | tr '\n' ' ').$(ls -d "$dl"/v* 2>/dev/null)" = 'parts/app/manifest.txt parts/capture/manifest.txt parts/kodi/manifest.txt parts/setup/manifest.txt parts/vlc/manifest.txt parts/vsplugin/manifest.txt .'
t 'and the list is one the contract takes' "$node" -e 'const g=require("./schema/gen.js"),r=JSON.parse(require("fs").readFileSync(process.argv[1],"utf8")); const w=g.checkRelease(r)||(r.components.length===6?"":"parts "+r.components.length); if(w){console.error(w);process.exit(1)}' "$web/release.json"
setup install --dry-run; t 'a dry run fetches nothing' test "$rc.$(find "$home" -type f)" = 0.
setup install; t 'install exits 0' test "$rc" = 0
for p in setup kodi-addon mpv-players vlc capture app; do t "$p set up" part $p installed auto; done
own=$home/.local/share/pushmpc/app/theapp; t 'the app has a menu entry that starts the installed program' test "$(tail -n 2 "$home/.local/share/applications/theapp.desktop" | tr '\n' ' ')" = "Exec=\"$own\" Icon=$own.png "
t 'and setup looked whether it opens' grep -q 'app/theapp --check' "$log"
case $out in *'tray library: '?*) tray=named ;; *) tray=silent ;; esac; t 'a tray library that is missing is named with its command' test "$tray" = named
for p in plex apps nvidia-vfx flatpak-mpv pmml; do t "$p: nothing for it here" part $p none; done
t 'the model is fetched' part content-model installed auto
for p in artcnn cunny animesr; do t "$p is fetched, the row Windows has" part $p installed auto; done
t 'its file is the pinned one' cmp -s "$dl/m.onnx" "$model"
own() { out=$(HOME=$home XDG_DATA_HOME='' XDG_CONFIG_HOME='' PUSHMPC_TEST_UNAME=$os PATH=$path "$home/.local/share/pushmpc/pushmpc-components" run --op "$1" --id "${2:-content-model}" --install-dir "$home/.local/share/pushmpc" --os linux 2>&1); rc=$?; }
echo damaged > "$model"; own repair; t 'repair from the installed copy mends it' cmp -s "$dl/m.onnx" "$model"
own uninstall; t 'removed, its folder too' test "$rc.$(ls -d "${model%/*}" 2>/dev/null)" = 0.
setup install; t 'a No holds at the next run' part content-model removed user
own reinstall; t 'reinstall from the installed copy brings it back' cmp -s "$dl/m.onnx" "$model"
t 'VLC installer called' grep -q 'vlc/pushmpc-vlc.sh install' "$log"
# a script's part from the installed copy: its files lie there; what is damaged comes as the one part, from the same release
pm=$home/.local/share/pushmpc
calls() { own "$1" vlc; t "$1 of the VLC part from the installed copy" test "$rc.$(tr '\n' ' ' < "$log").$(ls -d "$home/.local/share/pushmpc/download" 2>/dev/null)" = "0.$2."; : > "$log"; }
: > "$log"; calls repair 'vlc/pushmpc-vlc.sh install '; calls reinstall 'vlc/pushmpc-vlc.sh uninstall vlc/pushmpc-vlc.sh install '
# one player of the table, as the settings app asks for it: through its part, and what lies there afterwards decides
player() { : > "$log"; out=$(HOME=$home XDG_DATA_HOME='' XDG_CONFIG_HOME='' PUSHMPC_TEST_UNAME=$os PATH=$path "$pm/pushmpc-components" player --op "$1" --id "$2" --install-dir "$pm" --os linux --json 2>&1); rc=$?; }
says() { [ "$rc" = "$1" ] && printf '%s' "$out" | grep -q -F -- "$2"; }
player connect vlc; t 'a player whose installer left nothing is not connected' says 1 '"id": "player/vlc", "ok": false, "why": "VLC could not be connected"'
t 'and its installer was asked' grep -q 'vlc/pushmpc-vlc.sh install' "$log"
mkdir -p "$pm/vlc"; : > "$pm/vlc/libpushmpc_plugin.so"; player connect vlc; t 'one that is connected already is left alone' test "$rc.$(cat "$log")" = 0.
player disconnect vlc; t 'the disconnect goes through its part' grep -q 'vlc/pushmpc-vlc.sh uninstall' "$log"
rm -r "$pm/vlc"; player connect haruna; t 'a player that is not here' says 1 'Haruna is not on this PC'; own install vlc; : > "$log"
rest() { (cd "$pm" && find . -type f ! -path "./parts/$1/*" ! -name 'components-state.*' ! -name 'pushmpc-vlc.sh' ! -path './previous/*' ! -name 'release.json*' ! -path './kodi-installer/*' | LC_ALL=C sort | xargs sha256sum); }   # every file but this part's
was=$(rest vlc); so=$(sha256sum < "$pm/parts/vlc/libpushmpc_plugin.so"); echo hurt > "$pm/parts/vlc/libpushmpc_plugin.so"; calls repair 'vlc/pushmpc-vlc.sh install '
t 'a damaged part comes again, the others stay to the byte' test "$(sha256sum < "$pm/parts/vlc/libpushmpc_plugin.so").$(rest vlc)" = "$so.$was"
echo hurt > "$pm/parts/vlc/libpushmpc_plugin.so"
refused() {   # <why>: exit 1 with that sentence; no installer called, nothing taken out, the record as it was
    was=$(cat "$st"; find "$home" -type f | sort)
    for op in repair reinstall; do own $op vlc; t "$op refused: $1" sh -c '[ "$1" = 1 ] && [ "$2" = "$3" ] && [ ! -s "$4" ] && printf "%s" "$5" | grep -q -F -- "$6"' - "$rc" "$was" "$(cat "$st"; find "$home" -type f | sort)" "$log" "$out" "$1"; done
}
release v0.9.0; refused 'the list is for release v0.9.0, this copy is v1.0.0-beta.3'
release v1.0.0-beta.3; cp "$web/release.json" "$web/good"; sed 's/"sha256": "./"sha256": "0/' "$web/good" | tr -d '\n' > "$web/release.json"; printf ' ' >> "$web/release.json"; refused 'the signature does not match the release key'
cp "$web/good" "$web/release.json"; vlc=$web/pushmpc-vlc-linux-x86_64-1.0.0.tar.gz; cp "$vlc" "$web/whole"; echo x >> "$vlc"; refused 'its archive is not the expected one'
rm "$vlc"; refused 'its archive could not be fetched'
mv "$web/whole" "$vlc"; all=$path; path=$web/bare; mkdir "$path"; if [ -f $win/curl.exe ]; then path=$win; else ln -s "$curl" "$path/curl"; fi
refused 'this system has no openssl program'
path=$all; mv "$web/release.json.sig" "$web/sig"; refused 'the list of release v1.0.0-beta.3 could not be fetched'
rm "$web/release.json"; refused 'the list of release v1.0.0-beta.3 could not be fetched'
mv "$home/.local/share/pushmpc/bundle.json" "$web/b"; refused 'set it up again from a download'; mv "$web/b" "$home/.local/share/pushmpc/bundle.json"
# the update: the same parts, one changed. feed = the newest list, here a file
pack "$dl" 1.0.0; release v1.0.0-beta.3; : > "$log"; own repair vlc
mkdir "$web/last"; cp "$web/release.json" "$web"/*.tar.gz "$web/last/"   # the last release as scripts/ci/shared/release-plan.js leaves it: only the VLC part changed since
printf '[%s]' "$(grep -o '"url": "[^"]*"' "$web/release.json" | grep -v vlc | sed 's/"url": //' | paste -s -d, -)" > "$web/last/keep.json"
up() { : > "$log"; out=$(HOME=$home XDG_DATA_HOME='' XDG_CONFIG_HOME='' PUSHMPC_TEST_UNAME=$os PATH=$path "$pm/pushmpc-components" update --feed "$(url "$web/release.json")" --install-dir "$pm" --os linux "$@" 2>&1); rc=$?; }
up; t 'nothing new: nothing done' says 0 '"update": "uptodate", "release": "1.0.0", "parts": []'
next=$web/next; cp -R "$dl" "$next"; echo 'a new module' > "$next/parts/vlc/libpushmpc_plugin.so"; pack "$next" 1.1.0 "$web/last"; release v1.1.0 1.1.0
t 'only the part that changed has the new version' test "$(grep -o '"version": "1.1.0"' "$web/release.json" | grep -c .)" = 1
was=$(rest vlc); all=$(cat "$st"; find "$home" -type f | sort)
up --look; t 'a look says what is new' says 0 '"update": "available", "release": "1.1.0", "parts": ["vlc"]'
t 'and changes nothing' test "$(cat "$st"; find "$home" -type f | sort)" = "$all"
echo 'vlc/pushmpc-vlc.sh install' > "$dl/fails"; before=$(sha256sum < "$pm/parts/vlc/libpushmpc_plugin.so")
up; t 'a part whose script fails goes back' says 1 '"update": "back", "release": "1.1.0", "parts": ["vlc"]'
t 'its old files are there, set up again, the others never touched' test "$(sha256sum < "$pm/parts/vlc/libpushmpc_plugin.so").$(rest vlc).$(grep -c 'vlc.sh install' "$log")" = "$before.$was.2"
rm "$dl/fails"; up; t 'that version is not taken again by itself' says 0 '"update": "waits"'
echo 'a newer module' > "$next/parts/vlc/libpushmpc_plugin.so"; pack "$next" 1.2.0 "$web/last"; release v1.2.0 1.2.0
up; t 'the next version comes: one part' says 0 '"update": "done", "release": "1.2.0", "parts": ["vlc"]'
t 'its files are the new ones and its script ran once' test "$(cat "$pm/parts/vlc/libpushmpc_plugin.so").$(tr '\n' ' ' < "$log")" = 'a newer module.vlc/pushmpc-vlc.sh install '
t 'the others are as they were, to the byte' test "$(rest vlc)" = "$was"
t 'the record says its version' grep -q '"vlc": {.*"version": "1.2.0"' "$st"
t 'the kept list says the release' cmp -s "$web/release.json" "$pm/release.json"
up; t 'and then there is nothing new' says 0 '"update": "uptodate"'
cp "$pm/bundle.json" "$web/b"; sed 's/^{/{"owner": "Homebrew", /' "$web/b" > "$pm/bundle.json"; up; t 'a copy Homebrew keeps is left to Homebrew' says 0 '"update": "owned"'; cp "$web/b" "$pm/bundle.json"
rm -f "$pm/release.json" "$pm/release.json.sig"; release v1.0.0-beta.3; : > "$log"
# the same below a folder of the user's own choice; one part alone in and out
other="$home/my data"
there() { : > "$log"; out=$(MSYS2_ENV_CONV_EXCL=XDG_DATA_HOME HOME=$home XDG_DATA_HOME=$other XDG_CONFIG_HOME='' PUSHMPC_TEST_GPU=none PUSHMPC_TEST_VULKAN='' PUSHMPC_TEST_UNAME=$os PATH=$path $SH "$1/setup.sh" "$2" ${3:+"$3"} < /dev/null 2>&1); rc=$?; }
mkdir -p "$other/pushmpc"; echo mine > "$other/pushmpc/mine.txt"; there "$dl" only vlc,capture
t 'set up below a folder of the user' test "$rc.$(cd "$other/pushmpc" && ls -d parts/*/ | tr '\n' ' ')" = '0.parts/capture/ parts/setup/ parts/vlc/ '
there "$other/pushmpc" remove capture; t 'one part out' test "$rc.$(ls -d "$other/pushmpc/capture" "$other/pushmpc/parts/capture" 2>/dev/null)" = 0.
there "$other/pushmpc" repair vlc; t 'one part repaired' test "$rc.$(tr '\n' ' ' < "$log")" = '0.vlc/pushmpc-vlc.sh install '
there "$other/pushmpc" uninstall; t 'and all out: what the user put there stays' test "$(cd "$other" && find . -type f)" = ./pushmpc/mine.txt
rm -rf "$other"
HOME=$home XDG_DATA_HOME='' XDG_CONFIG_HOME='' "$dl/pushmpc-components" run --op uninstall --id vlc --install-dir "$home/.local/share/pushmpc" --scripts "$dl" --os linux >/dev/null 2>&1
echo 'kodi/install.sh install' > "$dl/fails"
setup install --no-pmml; t 'a failed part: the others are set up, the run says so (exit 1)' test "$rc" = 1
t 'and still writes the plan' sh -c 'printf "%s" "$1" | grep -q "Plan saved in"' - "$out"
t 'the removed VLC part stays removed' part vlc removed user
t 'its installer is not called again' sh -c '! grep -q "vlc/pushmpc-vlc.sh" "$1"' - "$log"
t 'the failed part is recorded' part kodi-addon failed auto
t '--no-pmml is kept' part pmml removed user
rm -f "$dl/fails"; from=$home/.local/share/pushmpc
# the PushFlow runtime goes with the model graphs it brought; the upscaler's and the content model's own files stay
g=$from/pmml/graphs; : > "$g/synth-yuv.onnx"; : > "$g/anime-sr/sr-cunny-fast.onnx"
HOME=$home XDG_DATA_HOME='' $SH "$from/setup.sh" part uninstall pmml > /dev/null; t 'the runtime takes its own files only' test "$(find "$from/pmml" -type f | sort | tr '\n' ' ')" = "$model $g/anime-sr/a.onnx $g/anime-sr/b.pickle $g/anime-sr/c.pth "
setup uninstall; t 'uninstall from the installed copy exits 0' test "$rc" = 0
t 'Kodi undone by its installer' grep -q 'kodi/install.sh uninstall' "$log"
t 'nothing left' test -z "$(find "$home" -type f | tee -a "$log")"
os=Darwin; from=''; rm -rf "$dl/parts/app"; mkdir -p "$dl/app/The.app/Contents"; : > "$dl/app/The.app/Contents/Info.plist"; "$python" packaging/parts.py "$dl" macos any 1.0.0 > /dev/null
setup install; t 'macOS: Homebrew, VLC and Kodi parts, the app and the content model only' sh -c '[ "$(grep -c "status.: .installed" "$1")" = 6 ] && grep -q brew-setup "$1" && grep -q content-model "$1"' - "$st"
t 'macOS: the app lies in the Applications folder of the user' test -f "$home/Applications/The.app/Contents/Info.plist"
PUSHMPC_TEST_MAC_ARCH=x86_64; was=$(find "$home" -type f | sort)
for a in install plan pmml 'only kodi-addon' 'add vlc' 'update --look'; do
    # shellcheck disable=SC2086
    setup $a; t "an Intel Mac: $a is refused in the formula's words, nothing touched" sh -c '[ "$1" = 3 ] && [ "$(printf "%s\n" "$2" | wc -l)" = 1 ] && tr -d "\n" < Formula/pushmpc.rb | sed "s/\" *\\\\ *\"//g" | grep -qF "\"$2\"" && [ "$3" = "$4" ] && [ ! -s "$5" ]' - "$rc" "$out" "$was" "$(find "$home" -type f | sort)" "$log"
done
setup status; t 'an Intel Mac: status still answers' test "$rc" = 0
os=Linux; setup plan; t 'Linux on the same processor is not asked' test "$rc" = 0; os=Darwin
setup uninstall; t 'macOS: nothing left, on an Intel Mac too' test -z "$(find "$home" -type f | tee -a "$log")"
PUSHMPC_TEST_MAC_ARCH=arm64
rm "$bin/kodi"; setup part install kodi-addon; t 'macOS: no Kodi, nothing for it here' test "$rc.$(cat "$log")" = 3.
mkdir -p "$home/Library/Application Support/Kodi"; setup part install kodi-addon; t 'macOS: Kodi by its own folder, with nothing on the PATH' test "$rc.$(cat "$log")" = '0.kodi/install.sh install'
setup part uninstall kodi-addon; t 'macOS: and out again, its folder kept' test "$rc.$(cat "$log").$(find "$home" -type f)" = '0.kodi/install.sh uninstall.' -a -d "$home/Library/Application Support/Kodi"
setup only kodi-addon; t 'macOS: Homebrew sets Kodi up through the engine: the part is recorded' part kodi-addon installed auto
t 'macOS: and nothing else' test "$(grep '"status": "installed"' "$st" | grep -vc '"setup"')" = 1
HOME=$home XDG_DATA_HOME='' "$dl/pushmpc-components" run --op uninstall --id kodi-addon --install-dir "$home/.local/share/pushmpc" --scripts "$dl" --os macos > /dev/null 2>&1
setup only kodi-addon; t 'macOS: Kodi the user removed stays removed' part kodi-addon removed user
setup uninstall --only kodi-addon; rm -rf "$home/.local"
t 'the formula asks the engine for its Kodi part' sh -c '! grep -q "part install\|part uninstall" Formula/pushmpc.rb'
printf '#!/bin/sh\n' > "$bin/kodi"; chmod 755 "$bin/kodi"
export PUSHMPC_PART_OPTS=''; setup pmml; unset PUSHMPC_PART_OPTS; t 'a call from inside a part starts no second run' test "$rc.$(find "$home" -type f)" = 0.
os=Linux; mkdir -p "$home/.local/share/pushmpc/pmml"; echo pmml > "$home/.local/share/pushmpc/setup-state"; echo x > "$home/.local/share/pushmpc/pmml/x"
setup uninstall --pmml; t 'uninstall --pmml: an older set-up goes completely' test "$rc.$(find "$home" -type f)" = 0.
mkdir -p "$g/anime-sr"; for f in sr_in_luma.onnx anime-sr/sr-cunny-fast.onnx anime-sr/a.onnx; do : > "$g/$f"; done
setup uninstall; t 'an older set-up with the anime upscalers alone goes completely' test "$rc.$(find "$home" -type f)" = 0.
setup install; echo x > "$home/.local/share/pushmpc/x"
setup uninstall --pmml; t 'uninstall --pmml takes only that part' part vlc installed auto
rm -rf "$home" "$dl" "$web"
echo "setup.sh: $pass passed, $fail failed"
[ "$fail" = 0 ]
