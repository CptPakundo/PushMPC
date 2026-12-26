// Grain laid over a finished picture's luma where it lies in a buffer as it is stored, row by row: the Vulkan engine's outputs (engines/gpu/gpu_engine_back.cpp). The picture is the film's own kind,
// so its codes are the ones the grain was measured in; which grain: logic/picture/grain_lay.h, by the same constants as grain_back.hlsl. A thread has the samples of one word, so no two write it.
// The same in normal memory: engines/grain/back.h
#include "../../logic/picture/grain_lay.h"
[[vk::push_constant]] cbuffer GL { uint2 size; uint cell, over, seed, film, shown, pad; float4 am[2]; uint pitch, bytes, shift, top; float toCode, fromCode; };   // back.h LumaConsts; pitch: words a row
[[vk::binding(0)]] StructuredBuffer<float> tile;
[[vk::binding(1)]] RWStructuredBuffer<uint> rows;
[numthreads(16, 8, 1)] void CS_GrainBackLuma(uint3 id : SV_DispatchThreadID)
{
    const uint per = 4u / bytes, bits = 8u * bytes, x0 = id.x * per; if (x0 >= size.x || id.y >= size.y) return;
    const float amount[6] = {am[0].x, am[0].y, am[0].z, am[0].w, am[1].x, am[1].y}; const uint at = id.y * pitch + id.x, was = rows[at]; uint word = was;
    for (uint i = 0u; i < per && x0 + i < size.x; ++i) {
        const uint v = ((was >> (i * bits)) & (bytes == 1u ? 0xFFu : 0xFFFFu)) >> shift; const float a = Deviation(amount, (float)v * toCode); if (!(a > 0.0f)) continue;
        const uint is = Laid(v, a * Pattern(tile, (int)cell, (int)over, seed, (int)(x0 + i), (int)id.y), fromCode, top);
        word += ((is - v) << shift) << (i * bits);
    }
    if (word != was) rows[at] = word;
}
