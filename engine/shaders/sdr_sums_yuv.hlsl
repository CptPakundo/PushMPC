// The limiter's sums of a film picture as it came, for the Vulkan engine (engines/gpu/gpu_engine_shown.cpp): what CS_SdrCurveSums (sdr_curve.hlsl) takes of the core's picture, taken of
// the film's planes: every eighth pixel each way. One record a picture, cleared before.
#include "sdr_curve.hlsli"
#define SUMS_AT 3   // the bindings: the three planes, then the sums (gpu_engine_shown.cpp SumsSlot)
[[vk::push_constant]] cbuffer SS { uint2 size; float whole; uint wide; float4 rgb, codes, a, b; };   // whole: a texture's 1.0 in codes; wide: the film has BT.2020's primaries; rgb, codes: FilmRgb's; a, b: SdrCurveSums'
[[vk::binding(0)]] Texture2D<float> y;
[[vk::binding(1)]] Texture2D<float> u;
[[vk::binding(2)]] Texture2D<float> v;
[[vk::binding(SUMS_AT)]] RWStructuredBuffer<uint> sums;   // extra light, light, signal, pixels
groupshared uint gs[4];
[numthreads(8, 8, 1)] void CS_SdrSumsYuv(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    if (gi < 4u) gs[gi] = 0u;
    GroupMemoryBarrierWithGroupSync();
    const uint2 p = id.xy * 8u + 4u; uint o;
    if (all(p < size)) {
        const int3 at = int3(p, 0), c = int3(p / 2u, 0); const float3 film = FilmRgb(floor(float3(y.Load(at), u.Load(c), v.Load(c)) * whole + 0.5), rgb, codes), s = SdrCurveSums(wide ? To709(film, a.x) : film, a, b);
        InterlockedAdd(gs[0], uint(s.x), o); InterlockedAdd(gs[1], uint(s.y), o); InterlockedAdd(gs[2], uint(s.z), o); InterlockedAdd(gs[3], 1u, o);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi < 4u && gs[3]) InterlockedAdd(sums[gi], gs[gi], o);
}
