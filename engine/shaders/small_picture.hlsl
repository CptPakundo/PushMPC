// A film's picture as the network that looks for cuts sees it: 48 x 27, red, green, blue (engines/ahead/small.h). What the network was taught on was made by FFmpeg: the bicubic of
// swscale out of the film's own luma and chroma, HDR brought to SDR before with zscale (linear light, BT.709) and tonemap=hable:desat=0 on the brightest of the three colours.
// Three steps: the picture as SDR light and colour differences, then it gets narrow, then low and becomes red, green and blue.
#include "sdr_curve.hlsli"   // PqEotf
#define HOW_SDR 0u
#define HOW_PQ 1u
#define HOW_HLG 2u
cbuffer K : register(b0) { uint2 size; uint how; float peak; float2 lift; float2 stretch; float4 red; float4 green; float4 blue; };
// lift, stretch: a code of luma and of chroma as 0..1 and -0.5..0.5; red, green, blue: of light and both colour differences, out of the film's own matrix; peak: the film's brightest, 1 = 100 cd/m2
Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
Texture2D<float4> before : register(t2);
Buffer<float> weights : register(t3);   // one row of `reach` for each place of the small picture, and one more set for its colour, which stands for two places across
Buffer<uint> first : register(t4);      // where the row begins in the large one
RWTexture2D<float4> after : register(u0);
RWTexture2D<unorm float4> made : register(u0);
cbuffer Row : register(b1) { uint reach; uint3 pad; };
static const uint SMALL_X = 48, SMALL_Y = 27;
static const float3 FROM_2020[3] = { { 1.660491, -0.587641, -0.072850 }, { -0.124550, 1.132900, -0.008349 }, { -0.018151, -0.100579, 1.118730 } };   // BT.2020's colours as BT.709's
static const float3 LIGHT_2020 = { 0.2627, 0.6780, 0.0593 }, LIGHT_709 = { 0.2126, 0.7152, 0.0722 };
static const float BLUE_SPAN = 1.8556, RED_SPAN = 1.5748, SCREEN = 2.4, TINY = 1e-6;   // BT.709's colour differences; zscale's BT.709 is the light of a BT.1886 screen
static const float HA = 0.15, HBC = 0.05, HDE = 0.004, HB = 0.5, HDF = 0.06, HEF = 0.02 / 0.3;   // Hable's curve, its numbers multiplied out
static const float HLG_A = 0.17883277, HLG_B = 0.28466892, HLG_C = 0.55991073, HLG_KNEE = 3, HLG_TOP = 12, HLG_GAMMA = 0.2, HLG_NITS = 10;   // BT.2100; 1000 cd/m2
static const float NEARER = 0.75, FARTHER = 0.25;   // the two chroma lines round a luma line

float Hable(float x) { return (x * (HA * x + HBC) + HDE) / (x * (HA * x + HB) + HDF) - HEF; }
float3 Hlg(float3 v)   // BT.2100: the scene's light, then the screen's at 1000 cd/m2
{
    const float3 l = v <= 0.5 ? v * v / HLG_KNEE : (exp((v - HLG_C) / HLG_A) + HLG_B) / HLG_TOP;
    return l * HLG_NITS * pow(max(dot(l, LIGHT_2020), TINY), HLG_GAMMA);
}
[numthreads(8, 8, 1)] void CS_SmallLight(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= size)) return;
    // the film's chroma lies on every second luma place across and between two of them down
    const int2 c = int2(id.xy >> 1), most = int2(size >> 1) - 1;
    const int2 down = int2(0, (id.y & 1) ? 1 : -1), across = int2(id.x & 1, 0);
    const float2 closer = chroma[c] + chroma[min(c + across, most)], away = chroma[clamp(c + down, 0, most)] + chroma[clamp(c + down + across, 0, most)];
    const float3 yuv = float3((luma[id.xy] - lift.x) * stretch.x, ((closer * NEARER + away * FARTHER) * 0.5 - lift.y) * stretch.y);
    if (how == HOW_SDR) { after[id.xy] = float4(yuv, 1); return; }
    const float3 v = float3(dot(yuv, red.xyz), dot(yuv, green.xyz), dot(yuv, blue.xyz));
    const float3 wide = how == HOW_HLG ? Hlg(max(v, 0)) : PqEotf(max(v, 0)) * 100.0;
    float3 l = float3(dot(wide, FROM_2020[0]), dot(wide, FROM_2020[1]), dot(wide, FROM_2020[2]));
    const float top = max(max(l.r, l.g), max(l.b, TINY));
    l = pow(saturate(l * Hable(top) / (Hable(peak) * top)), 1.0 / SCREEN);
    const float y = dot(l, LIGHT_709);
    after[id.xy] = float4(y, (l.b - y) / BLUE_SPAN, (l.r - y) / RED_SPAN, 1);
}
float3 Sum(uint place, uint pairs, uint other, bool down)   // place: of the small picture; pairs: the set of its colour
{
    float3 s = 0;
    for (uint i = 0; i < reach; ++i) {
        const float3 a = before[down ? uint2(other, first[place] + i) : uint2(first[place] + i, other)].xyz, b = before[down ? uint2(other, first[pairs] + i) : uint2(first[pairs] + i, other)].xyz;
        s += float3(a.x * weights[place * reach + i], b.yz * weights[pairs * reach + i]);
    }
    return s;
}
[numthreads(8, 8, 1)] void CS_SmallNarrow(uint3 id : SV_DispatchThreadID)
{
    if (id.x < SMALL_X && id.y < size.y) after[id.xy] = float4(Sum(id.x, SMALL_X + (id.x >> 1), id.y, false), 1);
}
[numthreads(8, 8, 1)] void CS_SmallLow(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= SMALL_X || id.y >= SMALL_Y) return;
    const float3 v = Sum(id.y, id.y, id.x, true);
    made[id.xy] = float4(saturate(float3(dot(v, red.xyz), dot(v, green.xyz), dot(v, blue.xyz))), 1);
}
