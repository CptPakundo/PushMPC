set +e -u +o pipefail
d="$LOCALAPPDATA/PushMPC/vlc"
export VLC_PLUGIN_PATH="$(cygpath -w "$d")"
mkdir -p res/windows-d3d11fork
# WARP has no video decoder: d3d11va falls back after the output opened (a path real GPUs do not take), so these
# runs decode in software; the same runs with VLC's own direct3d11 output are the reference
# a crash must not leave a Windows Error Reporting dialog or a stray vlc.exe that blocks the next runs
reg add 'HKCU\Software\Microsoft\Windows\Windows Error Reporting' //v DontShowUI //t REG_DWORD //d 1 //f > /dev/null
# first, the fork under the SDK's console debugger: on a crash it prints the stack (module + offset; the
# build job's d3d11fork-symbols.txt maps the fork's offsets to functions)
cdb="/c/Program Files (x86)/Windows Kits/10/Debuggers/x64/cdb.exe"
if [ -x "$cdb" ]; then
  timeout 120 "$cdb" -g -G -c "r; kn 40; lm; q" "$RUNNER_TEMP/vlcwin/vlc-${VLC_WIN_VERSION}/vlc.exe" -I dummy --no-audio \
    --play-and-exit --avcodec-hw=none --vout=pushmpc_d3d11 --pushmpc-d3d11-upscale=linear art/clips/clip720.mkv \
    > res/windows-d3d11fork/cdb.txt 2>&1
  grep -nE "^[0-9a-f]{2} |c0000|Access violation|exception|second chance|pushmpc_d3d11|libvlccore|libvlc " res/windows-d3d11fork/cdb.txt | head -60
  taskkill //F //T //IM vlc.exe > /dev/null 2>&1
else echo "no cdb"; fi
for vout in direct3d11:- pushmpc_d3d11:linear pushmpc_d3d11:auto pushmpc_d3d11:nis; do
  v=${vout%%:*}; mode=${vout#*:}; tag=$v-$mode
  extra=""; [ "$mode" != - ] && extra="--pushmpc-d3d11-upscale=$mode"
  for flt in none pp; do
    fargs=""; [ $flt = pp ] && fargs="--video-filter=postproc:pushmpc_out --pushmpc-smoother=2"
    timeout 60 "$RUNNER_TEMP/vlcwin/vlc-${VLC_WIN_VERSION}/vlc.exe" -I dummy --no-audio --play-and-exit --avcodec-hw=none \
      --file-logging --logfile=res/windows-d3d11fork/$tag-$flt.log --log-verbose=2 --vout=$v $extra $fargs \
      art/clips/clip720.mkv && rc=0 || rc=$?
    echo "== $tag $flt: exit $rc"; echo "$tag-$flt $rc" >> res/windows-d3d11fork/rc.txt
    grep -hE "using vout display module|PushMPC NIS|Using .* scaler|generated=" res/windows-d3d11fork/$tag-$flt.log | sort | uniq -c | head -5
    [ $rc = 0 ] || tail -4 res/windows-d3d11fork/$tag-$flt.log
    taskkill //F //T //IM vlc.exe > /dev/null 2>&1; taskkill //F //IM WerFault.exe > /dev/null 2>&1
  done
done
cat res/windows-d3d11fork/rc.txt
grep -q 'using vout display module "pushmpc_d3d11"' res/windows-d3d11fork/pushmpc_d3d11-auto-none.log || { echo "::error::the fork did not open"; exit 1; }
ref=$(sed -n 's/^direct3d11---none //p' res/windows-d3d11fork/rc.txt); bad=""
while read -r t r; do case $t in pushmpc_d3d11-*) [ "$r" = 0 ] || [ "$r" = "$ref" ] || { echo "::error::$t exit $r (reference $ref)"; bad=1; } ;; esac; done < res/windows-d3d11fork/rc.txt
[ -z "$bad" ] || exit 1
