// The Vulkan engine's finished 4:2:0 picture as its last step finds it in a buffer, planar, and where that step puts it: what the step's shaders share (sdr_curve_yuv.hlsl, seen_apart_yuv.hlsl).
// The bindings and the constants: engines/gpu/gpu_shown.h
// from, to: words a row of luma, words a row of chroma, where U begins, where V does; in 4 bytes; in 16, but for planar chroma, in 8. flags: bit 0 U and V interleaved, bit 1 the film has BT.2020's primaries, bits 8.. how far up a sample's bits lie (going out)
// rgb, codes: FilmRgb's; a, b: SdrCurve's
[[vk::push_constant]] cbuffer SY { uint2 size; uint bytes, flags; uint4 from, to; float4 rgb, codes, a, b; };
[[vk::binding(0)]] StructuredBuffer<uint> film;
// where the picture goes, by 16 bytes and by 8: two views of one buffer, a binding each. A thread stores once a row, right behind its neighbour's: stores with a gap to the next thread's cross the bus one by
// one, which took thirty times as long
[[vk::binding(1)]] RWStructuredBuffer<uint4> shown;
[[vk::binding(2)]] RWStructuredBuffer<uint2> halves;
float Sample(uint at, uint row, uint x, uint y) { const uint per = 4u / bytes, word = film[at + y * row + x / per], bits = 8u * bytes; return float((word >> ((x % per) * bits)) & (bytes == 1u ? 0xFFu : 0xFFFFu)); }
