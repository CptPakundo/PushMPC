# VLC's own deinterlacer off (it runs after the module anyway: deint-probe run 46133199291). Woven: 24 moving
# frames measured (1 + 23 x 4 shown before), then the module deinterlaces (YADIF, one picture per field) and
# generates at the output rate set: x4 of the 30i source = x2 of its 60p fields, 4 per source picture after the
# switch (at least 85 %: late pictures may drop). Progressive with the same pan: x4 throughout, never deinterlaced.
export VLC_PLUGIN_PATH=~/.local/share/pushmpc/vlc
n=$(sed -n 's/nb_read_frames=//p' art/clips/woven.txt | tr -d '\r'); rc=0
for c in woven woven-prog; do
  timeout 120 vlc -I dummy --no-audio --play-and-exit --no-video-title-show --no-osd --file-logging --logfile="res/linux/il-$c.log" --log-verbose=2 \
    --vout=pushdump --pushdump-file="res/linux/il-$c.csv" --avcodec-hw=none --deinterlace=0 --video-filter=postproc:pushmpc_out --pushmpc-smoother=4 \
    "art/clips/$c.mkv" > "res/linux/il-$c.stdout" 2>&1
  got=$(( $(wc -l < "res/linux/il-$c.csv") - 1 ))
  grep -hE "PushMPC: (interlaced|progressive \(measured\))" "res/linux/il-$c.log" | sed 's/^[^:]*: //' | head -4
  if [ "$c" = woven ]; then
    want=$(( 1 + 23 * 4 + (n - 26) * 4 ))   # x4 as set: x2 of the fields (the same output rate)
    echo "interlaced check (VLC, woven): deinterlaced in the module then x2 of the fields, $got pictures shown (want about $want; pass-through would be $((1 + 23 * 4 + n - 24)))"
    { [ "$got" -ge $(( want * 85 / 100 )) ] && grep -q "PushMPC: interlaced input: deinterlaced here" "res/linux/il-$c.log" && ! grep -q "pass through from now on" "res/linux/il-$c.log"; } \
      || { echo "::error::VLC woven: $got pictures, want about $want with the module's deinterlacer"; rc=1; }
  else
    echo "interlaced check (VLC, progressive): frame generation x4, $got of $((1 + (n - 1) * 4)) pictures (want at least 90 %)"
    { [ "$got" -ge $(((1 + (n - 1) * 4) * 9 / 10)) ] && grep -q "PushMPC: progressive (measured)" "res/linux/il-$c.log" && ! grep -q "deinterlaced here" "res/linux/il-$c.log"; } || { echo "::error::VLC progressive: $got pictures"; rc=1; }
  fi
done
# fidelity: the module's deinterlacer (pm_deint_tool, the same code) and ffmpeg's yadif on 60p masters woven to
# 60i, luma PSNR against the master frame by frame
d=$(mktemp -d)
for m in testsrc2 pan; do
  src="testsrc2=s=1280x720:r=60000/1001:d=4"
  [ "$m" = pan ] && src="nullsrc=s=1280x720:r=60000/1001:d=4,format=gray,geq=lum='128+60*sin((X+3*N)*0.07)*cos((Y-N)*0.05)+30*sin((X*0.31+Y*0.17+5*N)*0.2)+random(1)*6-3'"
  ffmpeg -v error -y -f lavfi -i "$src" -pix_fmt yuv420p -f rawvideo "$d/m.yuv"
  ffmpeg -v error -y -f rawvideo -pix_fmt yuv420p -s 1280x720 -r 60000/1001 -i "$d/m.yuv" -vf "tinterlace=mode=interleave_top" -f rawvideo "$d/w.yuv"
  chmod +x art/plugin-linux/pm_deint_tool; art/plugin-linux/pm_deint_tool "$d/w.yuv" "$d/o.yuv" 1280 720 1
  ffmpeg -v error -y -f rawvideo -pix_fmt yuv420p -s 1280x720 -r 30000/1001 -i "$d/w.yuv" -vf "setfield=tff,yadif=mode=send_field:parity=tff" -f rawvideo "$d/y.yuv"
  psnr() { ffmpeg -f rawvideo -pix_fmt yuv420p -s 1280x720 -i "$1" -f rawvideo -pix_fmt yuv420p -s 1280x720 -i "$d/m.yuv" -lavfi "[0]extractplanes=y[a];[1]extractplanes=y[b];[a][b]psnr=shortest=1" -f null - 2>&1 | grep -oE "average:[0-9.inf]+" | tail -1 | cut -d: -f2; }
  ours=$(psnr "$d/o.yuv"); ref=$(psnr "$d/y.yuv")
  echo "deinterlace fidelity (VLC module, $m): ${ours} dB against the 60p master (ffmpeg yadif ${ref} dB)"
  awk -v a="$ours" -v b="$ref" 'BEGIN { exit !(a + 0 >= b - 0.5) }' || { echo "::error::the module's deinterlacer on $m: $ours dB, ffmpeg's yadif $ref dB"; rc=1; }
done
# telecine: the module's pulldown removal (pm_deint_tool ivtc: the cadence measured, then pm_ivtc.h) on a 24p
# film hard-telecined 2:3, both field orders, bit-exact against the film; then in VLC on the telecined clip and on
# the film with a 60i video section after it (the watchdog hands the video part to the deinterlacer)
film="nullsrc=s=320x240:r=24000/1001:d=6,format=gray,geq=lum='128+90*sin(2*PI*(X+0.5*Y-5*N)/24)',format=yuv420p"
ffmpeg -v error -y -f lavfi -i "$film" -f rawvideo "$d/film.yuv"
for ff in t b; do
  ffmpeg -v error -y -f rawvideo -pix_fmt yuv420p -s 320x240 -r 24000/1001 -i "$d/film.yuv" -vf "telecine=first_field=$ff:pattern=23" -f rawvideo "$d/tc.yuv"
  r=$(art/plugin-linux/pm_deint_tool ivtc "$d/tc.yuv" "$d/iv.yuv" 320 240 "$d/film.yuv"); echo "$r" | sed 's/^/  /'
  ex=$(echo "$r" | sed -n 's/.*: \([0-9]*\) of \([0-9]*\) frames bit-exact.*/\1 \2/p')
  echo "telecine fidelity (VLC module, first field $ff): $(echo "$r" | grep -o '[0-9]* of [0-9]* frames bit-exact.*')"
  set -- $ex; { [ -n "${1:-}" ] && [ "$1" = "$2" ] && [ "$1" -ge 100 ] && echo "$r" | grep -q "in order, none missing"; } || { echo "::error::the pulldown removal (first field $ff) is not bit-exact"; rc=1; }
done
for c in telecine mixed; do
  timeout 120 vlc -I dummy --no-audio --play-and-exit --no-video-title-show --no-osd --file-logging --logfile="res/linux/tc-$c.log" --log-verbose=2 \
    --vout=pushdump --pushdump-file="res/linux/tc-$c.csv" --avcodec-hw=none --deinterlace=0 --video-filter=postproc:pushmpc_out --pushmpc-smoother=4 \
    "art/clips/$c.mkv" > "res/linux/tc-$c.stdout" 2>&1
  got=$(( $(wc -l < "res/linux/tc-$c.csv") - 1 ))
  grep -hE "PushMPC: (telecine|interlaced)" "res/linux/tc-$c.log" | sed 's/^[^:]*: //' | head -5
  echo "telecine check (VLC, $c): $got pictures shown"
  grep -q "2:3 pulldown removed here" "res/linux/tc-$c.log" || { echo "::error::VLC $c: the pulldown was not removed"; rc=1; }
  if [ "$c" = mixed ]; then
    { [ "$(grep -c "the cadence broke" "res/linux/tc-$c.log")" = 1 ] && grep -q "deinterlaced here" "res/linux/tc-$c.log"; } || { echo "::error::VLC mixed: the video section was not handed to the deinterlacer once"; rc=1; }
  else   # the film throughout: a wrong phase or field order leaves combing, the watchdog would hand it to the deinterlacer
    grep -qE "the cadence broke|deinterlaced here" "res/linux/tc-$c.log" && { echo "::error::VLC telecine: combing left after the pulldown removal"; rc=1; }
  fi
  grep -q "pass through from now on" "res/linux/tc-$c.log" && { echo "::error::VLC $c: the module could not keep up"; rc=1; }
done
rm -rf "$d"
exit $rc
