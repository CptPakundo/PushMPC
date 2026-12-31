// pushmpc.Enhance, backend "nvidia": the HUD Lock kernels (one thread per pixel, 16 x 16 blocks; every body is in
// nvl_hudlock.h, shared with the host unit test). Compiled twice: into nvl_hudlock.fatbin by nvl_hudlock.cu with
// --fmad=false (no multiply-add contraction: the rule's arithmetic op by op, checked on a GPU by HudSelfTestRun; the
// engine loads it when the build has it) and into nvl_kernels.fatbin (the builds that make only that one; with nvcc's
// default contraction there the results may differ from the rule by rounding: not measured).
//   nvl_hud_update   on each real frame B against A (the frame before it): the state (8 bytes per pixel)
//   nvl_hud_weight   the compose weights (a float per pixel); count != null: the count's two sums (locked, moving)
//   nvl_hud_compose  a generated frame in place: lerp from A where the weight (null: the lock does not compose) or that of an
//                    area left alone is above 0, after the cut guard's hold
#pragma once
#include "nvl_hudlock.h"

extern "C" __global__ void nvl_hud_update(const uint32_t* cur, unsigned curPitch, const uint32_t* prev, unsigned prevPitch, int tenBit, int w, int h,
                                          int reset, unsigned proof, pmvs::nvl::HudCell* state)
{
    const int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= w || y >= h) return;
    pmvs::nvl::HudUpdateThread(x, y, cur, curPitch, prev, prevPitch, tenBit != 0, w, h, reset != 0, proof, state);
}

extern "C" __global__ void nvl_hud_weight(const pmvs::nvl::HudCell* state, int w, int h, unsigned outputMode, float* weight, unsigned* count)
{
    __shared__ unsigned lockedN, movingN;
    const bool first = threadIdx.x == 0 && threadIdx.y == 0;
    if (count && first) { lockedN = 0; movingN = 0; }
    if (count) __syncthreads();
    const int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x < w && y < h) {
        bool locked = false, moving = false;
        pmvs::nvl::HudWeightThread(x, y, state, w, h, outputMode, weight, locked, moving);
        if (count) {
            if (locked) atomicAdd(&lockedN, 1u);
            if (moving) atomicAdd(&movingN, 1u);
        }
    }
    if (!count) return;
    __syncthreads();
    if (first) {
        if (lockedN) atomicAdd(&count[0], lockedN);
        if (movingN) atomicAdd(&count[1], movingN);
    }
}

// hold flags as nvl_packed_to_yuv420's: holdFlag[0] != 0 -> the frame is `alt` (A), else holdFlag2[0] != 0 -> `alt2` (B)
extern "C" __global__ void nvl_hud_compose(uint32_t* dst, unsigned dstPitch, int tenBit, int w, int h, const float* weight, const uint32_t* held, unsigned heldPitch,
                                           const uint32_t* holdFlag, const uint32_t* alt, unsigned altPitch,
                                           const uint32_t* holdFlag2, const uint32_t* alt2, unsigned alt2Pitch, pmvs::nvl::HudAreas areas)
{
    const uint32_t* src = dst; unsigned srcPitch = dstPitch;
    if (holdFlag && alt && holdFlag[0] != 0u) { src = alt; srcPitch = altPitch; }
    else if (holdFlag2 && alt2 && holdFlag2[0] != 0u) { src = alt2; srcPitch = alt2Pitch; }
    const int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= w || y >= h) return;
    pmvs::nvl::HudComposeThread(x, y, dst, dstPitch, src, srcPitch, held, heldPitch, weight, areas, w, h, tenBit != 0);
}
