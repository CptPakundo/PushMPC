set -eux
cmake -S routes/vapoursynth -B build -DCMAKE_BUILD_TYPE=Release -DPMVS_NVIDIA_LINUX=ON
grep -E "PMVS_NVIDIA_LINUX:BOOL=ON" build/CMakeCache.txt
cmake --build build --parallel
# the GPU cut guard: built, and Slang's bindings in the order the host fills them
ls -la build/nvl_guard_sc.fatbin build/nvl_guard_fm.fatbin
grep -A9 "^struct GlobalParams_0" build/nvl_guard_sc.cu | tee sc_globals.txt
grep -A6 "^struct GlobalParams_0" build/nvl_guard_fm.cu | tee fm_globals.txt
tr -d ' \n' < sc_globals.txt | grep -q "Constants_0;ByteAddressBufferpreviousFrame_0;ByteAddressBuffercurrentFrame_0;RWByteAddressBufferflags_0;ByteAddressBufferflowForward_0;ByteAddressBufferflowCost_0;ByteAddressBufferflowBackward_0;"
tr -d ' \n' < fm_globals.txt | grep -q "Constants_0;ByteAddressBufferpreviousFrame_0;ByteAddressBuffercurrentFrame_0;RWByteAddressBufferscratch_0;RWByteAddressBufferresults_0;"
grep -q "__global__ void main_0" build/nvl_guard_sc.cu && grep -q "__global__ void main_0" build/nvl_guard_fm.cu
ls -la routes/vapoursynth/bin build/nvl_kernels.fatbin
# the backend exports nothing (hidden); CUDA / VFX are run-time loaded (no libcuda in NEEDED)
nm -D --defined-only routes/vapoursynth/bin/pushmpc_vs.so | grep -E " T " | tee exports.txt
grep -q VapourSynthPluginInit2 exports.txt
if grep -q "pmvs3nvl" exports.txt; then echo "::error::backend symbols exported"; exit 1; fi
if readelf -d routes/vapoursynth/bin/pushmpc_vs.so | grep -E "NEEDED.*(cuda|VideoFX|NVCV)"; then echo "::error::CUDA / VFX linked at build time"; exit 1; fi
readelf -d routes/vapoursynth/bin/pushmpc_vs.so | grep NEEDED
# the embedded kernels: SASS for 75 / 86 / 89 / 120 and PTX
"$CUDA_PATH/bin/cuobjdump" --list-elf --list-ptx build/nvl_kernels.fatbin
# HUD Lock: its exact module (--fmad=false: no multiply-add contraction anywhere in its PTX, the float
# arithmetic rounded op by op as the rule's) is linked in; nvl_kernels.fatbin carries the fallback copy
ls -la build/nvl_hudlock.fatbin
"$CUDA_PATH/bin/cuobjdump" --list-elf --list-ptx build/nvl_hudlock.fatbin
"$CUDA_PATH/bin/cuobjdump" -ptx build/nvl_hudlock.fatbin > hud.ptx
for k in nvl_hud_update nvl_hud_weight nvl_hud_compose; do grep -q "\.entry $k(" hud.ptx; done
if grep -nE "\bfma\.|\bmad\.(rn\.)?f32" hud.ptx; then echo "::error::multiply-add contraction in nvl_hudlock.fatbin"; exit 1; fi
grep -cE "\b(mul|add|sub)\.rn\.f32" hud.ptx
"$CUDA_PATH/bin/cuobjdump" -ptx build/nvl_kernels.fatbin | grep -q "\.entry nvl_hud_compose("
grep -q PMVS_NVL_HUD_EXACT build/CMakeFiles/pmvs_nvl.dir/flags.make
