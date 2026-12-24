set -eu
mkdir -p "$APPDATA/vlc" && printf '[core]\n#vout=\n#video-filter=\nvolume=200\n[direct3d11]\n#d3d11-upscale-mode=linear\n' > "$APPDATA/vlc/vlcrc"
before=$(sha256sum "$APPDATA/vlc/vlcrc" | cut -d' ' -f1)
# the files as Setup's vlc component stages them (scripts/pushmpc-install.ps1 Stage-Vlc)
comp="$RUNNER_TEMP/vlc-component"; mkdir -p "$comp"
cp art/plugin-win64/libpushmpc_plugin.dll art/plugin-win64/libpushmpc_d3d11_plugin.dll art/bridge-win64/pm_pushcore.dll routes/vlc/install/pushmpc-vlc.ps1 scripts/pm_modules.ps1 "$comp/"
powershell -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$comp/pushmpc-vlc.ps1")" -Action Install -SkipVlcCheck \
  -Plugin "$(cygpath -w "$comp/libpushmpc_plugin.dll")"
cat "$APPDATA/vlc/vlcrc"
grep -q '^video-filter=postproc:pushmpc_out' "$APPDATA/vlc/vlcrc"; grep -q '^sub-source=pushmpc_status' "$APPDATA/vlc/vlcrc"; grep -q '^d3d11-upscale-mode=super' "$APPDATA/vlc/vlcrc"
grep -q '^vout=pushmpc_d3d11' "$APPDATA/vlc/vlcrc" || { echo "::error::vout=pushmpc_d3d11 not set"; exit 1; }
pd="$LOCALAPPDATA/PushMPC/vlc"
for x in libpushmpc_plugin.dll pm_pushcore.dll libpushmpc_d3d11_plugin.dll; do [ -f "$pd/$x" ] || { echo "::error::$x not installed"; exit 1; }; done
pp=$(powershell -NoProfile -Command "[Environment]::GetEnvironmentVariable('VLC_PLUGIN_PATH','User')" | tr -d '\r')
echo "VLC_PLUGIN_PATH (user) = $pp"
cp art/plugin-win64/libpushdump_plugin.dll "$(cygpath -u "$pp")/"
export VLC="$RUNNER_TEMP/vlcwin/vlc-${VLC_WIN_VERSION}/vlc.exe" PLUGDIR="$pp" CLIP=art/clips/clip.mkv OUT=res/installed \
       CASES=installed INSTALLED_MULT=0 PY=python SRC_FRAMES=$(sed -n 's/nb_read_frames=//p' art/clips/clip.txt | tr -d '\r') \
       LABEL="Windows, after the installer (Auto from the runner's display mode)" HWARGS=" "
bash routes/vlc/tests/run-module.sh
grep -h "PushMPC 0" res/installed/installed.log | head -1 | grep -q -- "-> x" || { echo "::error::the module did not run from the installer's settings"; exit 1; }
# pushcore through the installed pm_pushcore.dll: the stub core where Setup puts the core (WARP, 720p, x2)
mkdir -p "$LOCALAPPDATA/PushMPC/core" && cp art/bridge-win64/stub/pushcore.dll "$LOCALAPPDATA/PushMPC/core/"
CLIP=art/clips/clip720.mkv OUT=res/installed-pushcore HWARGS=--avcodec-hw=none INSTALLED_MULT=2 INSTALLED_ARGS="--pushmpc-engine=2 --pushmpc-warp --pushmpc-smoother=2" \
  SRC_FRAMES=$(sed -n 's/nb_read_frames=//p' art/clips/clip720.txt | tr -d '\r') LABEL="Windows, after the installer: pushcore (stub core, WARP)" \
  bash routes/vlc/tests/run-module.sh
grep -h "PushMPC 0" res/installed-pushcore/installed.log | head -2
grep -h "PushMPC 0" res/installed-pushcore/installed.log | head -1 | grep -q -- "-> x2 (pushcore: " \
  || { echo "::error::the installed module did not run on pushcore"; grep -h "PushMPC" res/installed-pushcore/installed.log | head; exit 1; }
rm -rf "$LOCALAPPDATA/PushMPC/core"
rm -f "$(cygpath -u "$pp")/libpushdump_plugin.dll"
# VLC with no arguments opens PushMPC's Direct3D 11 output from the vlcrc (WARP: software decoding). A process started
# after the install (Explorer got the installer's WM_SETTINGCHANGE "Environment") takes VLC_PLUGIN_PATH from
# HKCU\Environment; this shell started before the install, so the run gets the value read from there, as such a
# process would (empty when the installer did not write it: then the check below fails)
envpp=$(powershell -NoProfile -Command "(Get-ItemProperty -Path 'HKCU:\Environment' -Name VLC_PLUGIN_PATH -ErrorAction SilentlyContinue).VLC_PLUGIN_PATH" | tr -d '\r')
echo "HKCU\\Environment VLC_PLUGIN_PATH = $envpp"
VLC_PLUGIN_PATH="$envpp" timeout 60 "$VLC" -I dummy --no-audio --play-and-exit --avcodec-hw=none --file-logging --logfile=res/installed/vout.log --log-verbose=2 \
  art/clips/clip720.mkv > /dev/null 2>&1 || true
taskkill //F //T //IM vlc.exe > /dev/null 2>&1 || true
grep -hE "using vout display module|PushMPC NIS|generated=" res/installed/vout.log | sort | uniq -c || true
grep -q 'using vout display module "pushmpc_d3d11"' res/installed/vout.log || { echo "::error::VLC did not open pushmpc_d3d11 from the installer's vlcrc"; exit 1; }
powershell -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$comp/pushmpc-vlc.ps1")" -Action Uninstall
cat "$APPDATA/vlc/vlcrc"
left=$(powershell -NoProfile -Command "[Environment]::GetEnvironmentVariable('VLC_PLUGIN_PATH','User')" | tr -d '\r')
[ -z "$left" ] && echo "VLC_PLUGIN_PATH removed"; ! grep -q '^video-filter=' "$APPDATA/vlc/vlcrc" && echo "video-filter restored"
[ "$(sha256sum "$APPDATA/vlc/vlcrc" | cut -d' ' -f1)" = "$before" ] || { echo "::error::vlcrc not restored byte for byte"; exit 1; }
echo "vlcrc restored byte for byte"
[ ! -e "$pd" ] || { echo "::error::files left: $(ls "$pd")"; exit 1; }
