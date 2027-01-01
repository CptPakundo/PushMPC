R=$(cygpath -u "$RUNNER_TEMP")
d=$R/PushMPC-mpv-windows; rm -rf "$d"; mkdir -p "$d"
cp $R/pm-prefix/bin/mpv.exe $R/pm-prefix/bin/mpv.com $R/pm-prefix/bin/ffmpeg.exe $R/pm-prefix/bin/ffprobe.exe $R/pm-prefix/bin/*.dll "$d/"
for f in "$d"/*.exe "$d"/*.dll; do ldd "$f" | awk '/\/ucrt64\// {print $3}'; done | sort -u | while read -r dll; do cp -n "$dll" "$d/"; done
cp build-engine/out/pushmpc_engine.dll "$d/"
# players with their own libmpv: the forwarder and pushmpc.lua (scripts/pushmpc-libmpv.ps1)
cp build-fwd/out/pushmpc-libmpv-forward.dll integrations/mpv/pushmpc.lua "$d/"
# PushMPC's own mpv: the script that adds the filter and fixes interlaced / telecined input in front of it
# (pushmpc-native.ps1 loads it from mpv.conf)
cp routes/mpv/mpv/pushmpc-{native,status}.lua "$d/"
cp routes/mpv/ci/SOURCES.txt LICENSE THIRD-PARTY-NOTICES.txt "$d/"
ls "$d" | head -100; du -sh "$d"
