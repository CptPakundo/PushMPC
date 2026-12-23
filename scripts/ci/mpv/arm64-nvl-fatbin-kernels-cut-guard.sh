set -eux
n=engines/nvidia-linux; mkdir -p fatbin
gc=$(sed -n 's/.*set(PMVS_CUDA_GENCODE "\([^"]*\)".*/\1/p' $n/nvl.cmake | tr ';' ' ')
[ -n "$gc" ]
"$NVCC" -fatbin -O3 -std=c++17 -I $n $gc -o fatbin/nvl_kernels.fatbin $n/nvl_kernels.cu
# HUD Lock's exact kernels: no multiply-add contraction (nvl.cmake's rule)
"$NVCC" -fatbin -O3 -std=c++17 --fmad=false -I $n $gc -o fatbin/nvl_hudlock.fatbin $n/nvl_hudlock.cu
for g in sc fm; do
  src=$n/shaders/VfgShotChange.hlsl; [ $g = fm ] && src=$n/shaders/VfgFourierMellin.hlsl
  "$SLANG/bin/slangc" -lang slang "$src" -entry main -stage compute -target cuda -o "$RUNNER_TEMP/nvl_guard_$g.cu"
  "$NVCC" -fatbin -O3 -std=c++17 -include cuda_fp16.h -I "$SLANG/include" $gc -o fatbin/nvl_guard_$g.fatbin "$RUNNER_TEMP/nvl_guard_$g.cu"
done
