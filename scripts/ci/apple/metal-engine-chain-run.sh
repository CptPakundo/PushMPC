set -euo pipefail
./build/pushmpc-apple parity "$PUSHMPC_MODELS" | tee out/parity.txt
./build/pushmpc-apple model-status | tee out/model.txt || true
./build/pushmpc-apple model-download 1200 | tee -a out/model.txt || echo "::warning::model download did not finish"
python3 -I -B scripts/run-tests.py --in build --log out apple_vt_test
grep -q "APPLE_VT_RESULT=ok" out/apple_vt_test.txt || { echo "::error::VideoToolbox did not run on bare metal"; exit 1; }
if grep -q "not available:" out/apple_vt_test.txt; then echo "::warning::some chains are not offered here (see apple_vt_test.txt)"; fi
echo "w,h,k,sr,ms_per_source_frame,ladder" > out/bench.csv
for size in "1280 720" "1920 1080"; do
  for k in 2 4 8; do
    for sr in off editing artcnn32 artcnn16 lowlatency; do
      set -- $size
      line=$(PUSHMPC_BENCH_SR=$sr ./build/pushmpc-apple bench $1 $2 $k 23.976 2>&1 | tee -a out/bench.txt | grep BENCH_RESULT || true)
      [ -n "$line" ] && echo "$1,$2,$k,$sr,$(echo "$line" | sed -E 's/.*ms=([0-9.]+) ladder=([0-9]+).*/\1,\2/')" >> out/bench.csv
    done
  done
done
cat out/bench.csv
