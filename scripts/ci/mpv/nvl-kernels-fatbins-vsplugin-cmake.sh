set -eux
cmake -S routes/vapoursynth -B build-nvl -DCMAKE_BUILD_TYPE=Release -DPMVS_NVIDIA_LINUX=ON -DPMVS_GPU=OFF
cmake --build build-nvl --target pmvs_nvl --parallel "$(getconf _NPROCESSORS_ONLN)"
mkdir -p nvl-kernels
cp build-nvl/nvl_kernels.fatbin build-nvl/nvl_hudlock.fatbin build-nvl/nvl_guard_sc.fatbin nvl-kernels/
"$CUDA_PATH/bin/cuobjdump" --list-elf --list-ptx nvl-kernels/nvl_kernels.fatbin
# HUD Lock's exact module (--fmad=false): no multiply-add contraction in its PTX
"$CUDA_PATH/bin/cuobjdump" -ptx nvl-kernels/nvl_hudlock.fatbin > "$RUNNER_TEMP/hud.ptx"
if grep -nE "\bfma\.|\bmad\.(rn\.)?f32" "$RUNNER_TEMP/hud.ptx"; then echo "::error::multiply-add contraction in nvl_hudlock.fatbin"; exit 1; fi
for k in nvl_hud_update nvl_hud_weight nvl_hud_compose; do grep -q "\.entry $k(" "$RUNNER_TEMP/hud.ptx"; done
