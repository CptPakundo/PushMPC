// The DirectShow filter's output shaders: the warm-up draw, the HDR10 output formats (Y410, Y416, P010), the on-screen status laid over all of them, and the
// statistics of the SDR to HDR limiter. Bytecode is built with the filter (d3d11.cmake); routes/dshow/tools/osd_picture.cpp draws with the same arrays.
#include "sdr_curve.hlsli"   // PQ, PushMPC's SDR to HDR curve, the output dither
#include "light.hlsli"
#include "colour_vision.hlsli"
// SDR in HDR: BT.2408 reference white, BT.1886 and display gamma; HLG's system gamma less 1 (BT.2100, 1000 nits)
#define SDR_WHITE_NITS 203.0
#define BT1886_GAMMA 2.4
#define SDR_GAMMA 2.2
#define HLG_OOTF 0.2
#define CHANNELS 3
#define Y410_OPAQUE 3u
#define FULL_FROM 1000.0   // 10-bit codes from black to white: 876 in limited range, 1020 or 1023 in full
// the Dolby Vision cross-channel polynomial: its rows in dvx and the order that has a cubic term
#define DVX_XSQ 3
#define DVX_CUBIC 3
#define DVX_XCUBE 5
#define STATS_COUNT_AT 12   // byte offset of the pixel count in uStats

Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
SamplerState s0 : register(s0);
// yuv: Y offset, Y scale, C offset, C scale (UNORM units, warm-up pixel shader); mtx: Cr->R, Cb->G, Cr->G, Cb->B;
// flags.x = 1: the source is HDR (PQ, BT.2020) and the output SDR BGRA: tone-mapped (warm-up frames only)
// flags.w = 1: the source is HLG (BT.2100): converted to PQ first (warm-up, reload and fallback frames)
cbuffer P : register(b0) { float4 yuv; float4 mtx; float4 flags; };
// on-screen status: a finished picture (logic/status/osd_paint.h: B G R A, the colours multiplied by A), laid over every output frame after frame
// generation (never interpolated), pixel on pixel. osdAt: its place in the output, x, y, width, height (0 = none); osdUnder: what the film keeps under
// it, OsdUnder's gain, cap, bare
Texture2D osdCanvas : register(t2);
cbuffer O : register(b5) { int4 osdAt; float3 osdUnder; };
// Colour vision assist (logic/picture/colour_vision.h Numbers, for this output's light): over the film's picture, whoever made it, and under the status text. All 0: off (no eye's first number is 0)
cbuffer V : register(b6) { float4 vision[3]; };
float3 Assisted(float3 c) { if (vision[0].x == 0.0) return c; return SeenApart(c, vision[0], vision[1], vision[2]); }
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o; float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = uv; return o;
}
// --- colour helpers. SDR content in an HDR10 output: BT.1886 (gamma 2.4) -> linear -> BT.2020 -> PQ with SDR white at
// 203 cd/m2 (BT.2408). HDR source in an SDR output (warm-up only, until PushFPS's own tone map runs): PQ -> linear
// (203 cd/m2 = 1.0) -> BT.709 -> extended Reinhard on the max channel (1000 cd/m2 to white) -> gamma 1/2.2 (the SDR display's).
float3 SdrToPq(float3 c) { return PqOetf(mul(M709to2020, pow(saturate(c), BT1886_GAMMA)) * (SDR_WHITE_NITS / 10000.0)); }
float3 PqToSdr(float3 e) {
    float3 l = max(mul(M2020to709, PqEotf(e) * (10000.0 / SDR_WHITE_NITS)), 0.0);
    float m = max(max(l.r, l.g), l.b);
    const float w2 = (1000.0 / 203.0) * (1000.0 / 203.0);
    l *= m > 0.0 ? (1.0 + m / w2) / (1.0 + m) : 1.0;
    return pow(saturate(l), 1.0 / SDR_GAMMA);   // the SDR display's 2.2 (as the SDR to HDR path decodes)
}
// HLG (BT.2100, BT.2020) -> PQ: the reference transcode (BT.2408): inverse OETF, OOTF for a 1000 cd/m2 display with
// system gamma 1.2 (HLG 75 % = 203 cd/m2), PQ; the same formulas as PushFPS's YuvToLinearRgb for pushcore's frames
float3 HlgToPq(float3 e) {
    e = saturate(e);
    const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
    const float3 s = float3(e.r <= 0.5 ? e.r * e.r / 3.0 : (exp((e.r - c) / a) + b) / 12.0,
                            e.g <= 0.5 ? e.g * e.g / 3.0 : (exp((e.g - c) / a) + b) / 12.0,
                            e.b <= 0.5 ? e.b * e.b / 3.0 : (exp((e.b - c) / a) + b) / 12.0);
    const float ys = dot(s, float3(0.2627, 0.6780, 0.0593));
    return PqOetf(s * (ys > 0.0 ? pow(ys, HLG_OOTF) : 0.0) * (1000.0 / 10000.0));
}
float3 YuvToRgb(float y, float2 c) { return float3(y + mtx.x * c.y, y - mtx.y * c.x - mtx.z * c.y, y + mtx.w * c.x); }
// Dolby Vision profile 5 base layer (IPT-PQ-C2) -> PQ BT.2020 R'G'B', for the warm-up/reload frames only (pushcore
// converts its own frames). The same chain and constant layout as PushFPS's YuvToLinearRgb.hlsl DoviP5ToPqBt2020 /
// DolbyVisionP5.h: per-component reshaping on {1, sqrt(x), x}, chroma centred on 0.5, the RPU's ycc_to_rgb, PQ EOTF,
// rgb_to_lms folded with the HPE LMS->BT.2020 matrix, PQ OETF. dv6.w = 1 when live.
cbuffer D : register(b3) { float4 dv0; float4 dv1; float4 dv2; float4 dv3; float4 dv4; float4 dv5; float4 dv6; };
float DvReshape(float3 curve, float x) { x = saturate(x); return curve.x + curve.y * sqrt(x) + curve.z * x; }
// the exact reshaping (DvPackExact's layout; dvx[177].x = 1 when present): the same evaluators as PushFPS's
// YuvToLinearRgb.hlsl (PickSegment, PolyEvaluate, MmrEvaluate), reading a cbuffer instead of the curve texture
cbuffer DX : register(b4) { float4 dvx[178]; };
float DvMmr(int component, int segment, float3 sig, float constant, int order) {
    const int base = component * 59 + segment * 7;
    float4 sigX; sigX.xyz = sig.xxy * sig.yzz; sigX.w = sigX.x * sig.z;
    float s = constant + dot(dvx[base + 0].xyz, sig) + dot(dvx[base + 1], sigX);
    if (order >= 2) {
        const float3 sig2 = sig * sig; const float4 sigX2 = sigX * sigX;
        s += dot(dvx[base + 2].xyz, sig2) + dot(dvx[base + DVX_XSQ], sigX2);
        if (order >= DVX_CUBIC) s += dot(dvx[base + 4].xyz, sig2 * sig) + dot(dvx[base + DVX_XCUBE], sigX2 * sigX);
    }
    return saturate(s);
}
float DvPoly(int component, int segment, float s) {
    const float code = s * 1023.0; const float3 coef = dvx[component * 59 + segment * 7].xyz;
    return saturate((coef.x + coef.y * code + coef.z * code * code) / 1023.0);
}
int DvSegment(int component, float s) {
    const int base = component * 59;
    const float pivots[9] = { dvx[base + 56].x, dvx[base + 56].y, dvx[base + 56].z, dvx[base + 56].w, dvx[base + 57].x, dvx[base + 57].y, dvx[base + 57].z, dvx[base + 57].w, dvx[base + 58].x };
    const int pieces = int(dvx[base + 58].w + 0.5);
    int seg = 0;
    [unroll] for (int i = 0; i < 8; ++i) if (i < pieces && s >= pivots[i]) seg = i;
    return min(seg, max(pieces - 1, 0));
}
float3 DvReshapeExact(float3 code) {
    float3 r = code;
    [unroll] for (int c = 0; c < CHANNELS; ++c) {
        const float mode = dvx[c * 59 + 58].y;
        if (mode < 0.5) continue;
        const float s0 = c == 0 ? code.x : (c == 1 ? code.y : code.z);
        const int seg = mode > 1.5 ? DvSegment(c, s0) : 0;
        const float4 info = dvx[c * 59 + seg * 7 + 6];
        const float s = info.x > 0.5 ? DvMmr(c, seg, code, info.z, int(info.y + 0.5)) : DvPoly(c, seg, s0);
        if (c == 0) r.x = s; else if (c == 1) r.y = s; else r.z = s;
    }
    return r;
}
float3 DoviP5ToPq(float3 code) { // code: full-range normalised Y, Cb, Cr of the base layer
    float3 ipt = float3(DvReshape(float3(dv0.w, dv1.w, dv2.w), code.x),
                              DvReshape(float3(dv3.w, dv4.w, dv5.w), code.y) - 0.5,
                              DvReshape(dv6.xyz, code.z) - 0.5);
    if (dvx[177].x > 0.5) { const float3 r = DvReshapeExact(saturate(code)); ipt = float3(r.x, r.y - 0.5, r.z - 0.5); }
    const float3 pq = saturate(mul(float3x3(dv0.xyz, dv1.xyz, dv2.xyz), ipt));
    return PqOetf(mul(float3x3(dv3.xyz, dv4.xyz, dv5.xyz), PqEotf(pq)));
}
// the status over one output pixel, in the output's own light (gamma 2.2 or PQ); osd_paint.h OsdUnder says the rule. Outside its rounded box the canvas is empty
float3 OsdApply(float3 rgb, float2 pix, bool pq) {
    const int2 p = int2(pix) - osdAt.xy;
    if (any(p < 0) || any(p >= osdAt.zw)) return rgb;
    const float4 c = osdCanvas.Load(int3(p, 0));
    if (c.a <= 0.0) return rgb;
    float3 l = (pq ? PqEotf(rgb) : pow(saturate(rgb), SDR_GAMMA)) * osdUnder.x;
    const float m = max(max(l.r, l.g), l.b);
    if (m > osdUnder.y) l *= osdUnder.y / m;
    const float3 panel = pq ? PqOetf(l) : pow(l, 1.0 / SDR_GAMMA);
    const float open = saturate((1.0 - c.a) / (1.0 - osdUnder.z));
    return c.rgb + open * panel;
}
// pushcore RGBA8 (sRGB-encoded) -> the BGRA render target (the format swizzles), scaled when the sizes differ
float4 PS_RGB(VSOut i) : SV_Target { return float4(OsdApply(Assisted(t0.Sample(s0, i.uv).rgb), i.pos.xy, false), 1); }
// source NV12/P010 -> RGB (warm-up and reload frames into a BGRA output); flags.y: Dolby Vision profile 5 base
// layer (flags.z: sample -> full-range normalised code)
float4 PS_YUV(VSOut i) : SV_Target {
    float3 rgb;
    if (flags.y > 0.5 && dv6.w > 0.5) {
        rgb = DoviP5ToPq(saturate(float3(t0.Sample(s0, i.uv).r, t1.Sample(s0, i.uv).rg) * flags.z));
    } else {
        float y = (t0.Sample(s0, i.uv).r - yuv.x) * yuv.y;
        float2 c = (t1.Sample(s0, i.uv).rg - yuv.z) * yuv.w;
        rgb = saturate(YuvToRgb(y, c));
    }
    if (flags.x > 0.5) rgb = PqToSdr(flags.w > 0.5 ? HlgToPq(rgb) : rgb);
    return float4(Assisted(rgb), 1);
}
// --- HDR10 outputs (compute; Y410 has no render target support on this GPU, but typed UAVs)
RWTexture2D<uint> uOut : register(u0);            // Y410 through an R32_UINT view: U 0-9, Y 10-19, V 20-29, A 30-31
RWTexture2D<unorm float> uY : register(u1);       // P010 luma plane (R16_UNORM, 10-bit code in the high bits)
RWTexture2D<unorm float2> uUV : register(u2);     // P010 chroma plane (R16G16_UNORM)
cbuffer C : register(b1) { uint2 outSize; uint2 pad; };
// srcSize: the source (upload) texture; codeScale: source sample -> 10-bit code (P010 65535/64, NV12 255*4);
// sdrIn: pushcore's output is SDR RGB8 (converted to PQ); srcSdr: the source frames are SDR (warm-up, converted to PQ)
// dvP5: the source is a Dolby Vision profile 5 base layer (dvNorm: sample -> full-range normalised code)
// itmOn: PushMPC's SDR to HDR curve; itm0 = (decode power, paper white cd/m2, k = M - 1 after the limiter, shoulder start
// t); itm1 = (shoulder power p, per-channel share, dither on, unused)
// itm2 = (RTX Video HDR limiter on, its gain g on the light above paper white, paper white cd/m2, unused)
// film: the source's black, white above it, no colour and the colour's whole swing on codeScale's scale; its white above black is over 1000 where its range is full
cbuffer S : register(b2) { uint2 srcSize; float codeScale; float sdrIn; float srcSdr; float dvP5; float dvNorm; float itmOn; float4 itm0; float4 itm1; float4 itm2; float4 film; };
float3 SdrToHdr10(float3 c) { return itmOn > 0.5 ? SdrCurve(c, itm0, itm1) : SdrToPq(c); }
// the bright-scene limiter on RTX Video HDR's output (an SDR source only): the light above paper white x g, on the
// BT.2020 luminance with the colour ratios kept (the same cap as PushMPC's curve, on the expansion only)
float3 RtxLimit(float3 pq) {
    const float3 L = PqEotf(pq) * 10000.0;
    const float Y = dot(L, float3(0.2627, 0.6780, 0.0593));
    if (Y <= itm2.z) return pq;
    return PqOetf(L * ((itm2.z + itm2.y * (Y - itm2.z)) / Y) / 10000.0);
}
// the final 10-bit quantisation of PushMPC's SDR to HDR output: triangular (TPDF) dither of +-1 LSB, a fixed pattern
// (the same on a real frame and its generated frames); never on an HDR or pass-through stream (those stay exact)
static float3 g_dither = 0;
void SetDither(uint2 p, bool on) { g_dither = on && itm1.z > 0.5 ? Dither3(p) : 0.0; }
uint Code10(float v, float d) { return (uint)clamp(round(v + d), 0.0, 1023.0); }
uint PackY410(float3 yuvCodes) { return Code10(yuvCodes.y, g_dither.y) | (Code10(yuvCodes.x, g_dither.x) << 10) | (Code10(yuvCodes.z, g_dither.z) << 20) | (Y410_OPAQUE << 30); }
float P16(float code10, float d) { return clamp(round(code10 + d), 0.0, 1023.0) * (64.0 / 65535.0); }
float3 PushRgb(float2 uv) { float3 c = saturate(t0.SampleLevel(s0, uv, 0).rgb); return Assisted(sdrIn > 0.5 ? SdrToHdr10(c) : itm2.x > 0.5 ? RtxLimit(c) : c); }
// 10-bit studio codes of BT.2020 -> R'G'B' (the inverse of Enc2020)
float3 Dec2020(float3 codes) {
    const float y = (codes.x - 64.0) / LUMA_CODES, b = y + CB_DIV_2020 * (codes.y - 512.0) / CHROMA_CODES, r = y + CR_DIV_2020 * (codes.z - 512.0) / CHROMA_CODES;
    return saturate(float3(r, (y - KR_2020 * r - KB_2020 * b) / KG_2020, b));
}
// source codes (Y, Cb, Cr) at a luma/chroma position; an SDR source is converted to the HDR10 signal
float3 SrcCodes(float2 uvY, float2 uvC) {
    const float ys = t0.SampleLevel(s0, uvY, 0).r;
    const float2 cs = t1.SampleLevel(s0, uvC, 0).rg;
    float3 codes = float3(ys, cs) * codeScale;
    if (dvP5 > 0.5 && dv6.w > 0.5) codes = Enc2020(DoviP5ToPq(saturate(float3(ys, cs) * dvNorm)));
    else {
        const bool full = film.y > FULL_FROM;
        const float3 rgb = full ? YuvToRgb((codes.x - film.x) / film.y, (codes.yz - film.z) / film.w) : YuvToRgb((codes.x - 64.0) / LUMA_CODES, (codes.yz - 512.0) / CHROMA_CODES);
        if (srcSdr > 0.5) codes = Enc2020(SdrToHdr10(saturate(rgb)));
        else if (flags.w > 0.5) codes = Enc2020(HlgToPq(rgb));
        else if (full) codes = Enc2020(rgb);   // PQ: the output is told limited range
    }
    if (vision[0].x != 0.0) codes = Enc2020(Assisted(Dec2020(codes)));
    return codes;
}
// the source's chroma is left-sited (MPEG-2): at output position uv, its texture coordinate is +0.5 source luma pixel
float2 SrcChromaUv(float2 uv) { return uv + float2(0.5 / srcSize.x, 0.0); }
// pushcore HDR10 (R'G'B' PQ, BT.2020, full range) -> Y410: float maths, one rounding to the 10-bit codes
[numthreads(8, 8, 1)] void CS_RGB2Y410(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    SetDither(id.xy, true);   // RGB -> Y'CbCr: new codes, dithered
    uOut[id.xy] = PackY410(Enc2020(OsdApply(PushRgb((float2(id.xy) + 0.5) / float2(outSize)), float2(id.xy) + 0.5, true)));
}
// source NV12/P010 -> Y410 (warm-up/reload frames): chroma upsampled, scaled
[numthreads(8, 8, 1)] void CS_P0102Y410(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    SetDither(id.xy, (srcSdr > 0.5 && itmOn > 0.5) || dvP5 > 0.5 || flags.w > 0.5);   // converted source; a pass-through stays exact
    float2 uv = (float2(id.xy) + 0.5) / float2(outSize);
    uOut[id.xy] = PackY410(SrcCodes(uv, SrcChromaUv(uv)));
}
// Y416 (16-bit 4:4:4, preferred): R16G16B16A16_UNORM view: R = Cb, G = Y', B = Cr, A = alpha. The 10-bit studio
// codes are scaled to 16 bits (x 64) without rounding, so pushcore's 10-bit RGB passes the matrix without the rounding
// to 10-bit codes that Y410 needs; a P010 source passes exactly (its 10-bit codes x 64).
RWTexture2D<unorm float4> uOut16 : register(u3);
float4 Y416Of(float3 yuvCodes) { return float4(saturate(yuvCodes.y * 64.0 / 65535.0), saturate(yuvCodes.x * 64.0 / 65535.0), saturate(yuvCodes.z * 64.0 / 65535.0), 1); }
[numthreads(8, 8, 1)] void CS_RGB2Y416(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    uOut16[id.xy] = Y416Of(Enc2020(OsdApply(PushRgb((float2(id.xy) + 0.5) / float2(outSize)), float2(id.xy) + 0.5, true)));
}
[numthreads(8, 8, 1)] void CS_P0102Y416(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(outSize);
    uOut16[id.xy] = Y416Of(SrcCodes(uv, SrcChromaUv(uv)));
}
// P010 output (4:2:0, when MPC-VR refuses Y416 and Y410): same matrix and range as Y410. Chroma left-sited (MPEG-2/HDR10:
// co-sited with the even luma column, between the two luma rows): [1 2 1] horizontal x [1 1] vertical average of the
// Cb/Cr of the six luma positions around it.
float3 RgbAt(int2 p) { p = clamp(p, int2(0, 0), int2(outSize) - 1); return OsdApply(PushRgb((float2(p) + 0.5) / float2(outSize)), float2(p) + 0.5, true); }
[numthreads(8, 8, 1)] void CS_RGB2P010_Y(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    SetDither(id.xy, true);   // RGB -> Y'CbCr: new codes, dithered
    uY[id.xy] = P16(Enc2020(RgbAt(int2(id.xy))).x, g_dither.x);
}
[numthreads(8, 8, 1)] void CS_RGB2P010_UV(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x / 2 || id.y >= outSize.y / 2) return;
    float2 cc = 0;
    [unroll] for (int dy = 0; dy < 2; dy++) {
        [unroll] for (int dx = -1; dx <= 1; dx++) {
            cc += (dx == 0 ? 2.0 : 1.0) * Enc2020(RgbAt(int2(id.x * 2 + dx, id.y * 2 + dy))).yz;
        }
    }
    cc /= 8.0;
    SetDither(id.xy + 0x8000u, true);
    uUV[id.xy] = float2(P16(cc.x, g_dither.y), P16(cc.y, g_dither.z));
}
// source NV12/P010 -> P010 at the output size (warm-up/reload frames): luma resampled; chroma resampled at the output's
// left-sited chroma position (luma x = 2i, between rows 2j and 2j+1)
[numthreads(8, 8, 1)] void CS_P0102P010_Y(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(outSize);
    SetDither(id.xy, (srcSdr > 0.5 && itmOn > 0.5) || dvP5 > 0.5 || flags.w > 0.5);   // converted source; a pass-through stays exact
    uY[id.xy] = P16(SrcCodes(uv, SrcChromaUv(uv)).x, g_dither.x);
}
[numthreads(8, 8, 1)] void CS_P0102P010_UV(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x / 2 || id.y >= outSize.y / 2) return;
    float2 uv = float2((2.0 * id.x + 0.5) / outSize.x, (2.0 * id.y + 1.0) / outSize.y);
    float3 c = SrcCodes(uv, SrcChromaUv(uv));
    SetDither(id.xy + 0x8000u, (srcSdr > 0.5 && itmOn > 0.5) || dvP5 > 0.5 || flags.w > 0.5);
    uUV[id.xy] = float2(P16(c.y, g_dither.y), P16(c.z, g_dither.z));
}
// The bright-scene limiter's statistics of a real frame (SDR: pushcore's RGB8, before the curve: SdrCurveSums), on a 1/8 x 1/8 grid
RWByteAddressBuffer uStats : register(u4);
groupshared uint gsA, gsB, gsM, gsN;
[numthreads(8, 8, 1)] void CS_ItmStats(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    if (gi == 0) { gsA = 0; gsB = 0; gsM = 0; gsN = 0; }
    GroupMemoryBarrierWithGroupSync();
    const uint2 p = id.xy * 8u + 4u;
    if (p.x < outSize.x && p.y < outSize.y && sdrIn < 0.5) {
        // RTX Video HDR's output (PQ BT.2020): light above paper white and up to it, in paper-white units
        const float3 c = saturate(t0.SampleLevel(s0, (float2(p) + 0.5) / float2(outSize), 0).rgb);
        const float Y = dot(PqEotf(c) * 10000.0, float3(0.2627, 0.6780, 0.0593)) / itm2.z;
        uint o;
        InterlockedAdd(gsA, uint(min(max(Y - 1.0, 0.0), 8.0) * 1024.0 + 0.5), o);
        InterlockedAdd(gsB, uint(min(Y, 1.0) * 1024.0 + 0.5), o);
        InterlockedAdd(gsM, uint(dot(c, float3(KR_2020, KG_2020, KB_2020)) * 1024.0 + 0.5), o);
        InterlockedAdd(gsN, 1u, o);
    } else if (p.x < outSize.x && p.y < outSize.y) {
        const float3 c = saturate(t0.SampleLevel(s0, (float2(p) + 0.5) / float2(outSize), 0).rgb);
        const float3 v = SdrCurveSums(c, itm0, itm1);
        uint o;
        InterlockedAdd(gsA, uint(v.x), o); InterlockedAdd(gsB, uint(v.y), o); InterlockedAdd(gsM, uint(v.z), o);
        InterlockedAdd(gsN, 1u, o);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && gsN) { uStats.InterlockedAdd(0, gsA); uStats.InterlockedAdd(4, gsB); uStats.InterlockedAdd(8, gsM); uStats.InterlockedAdd(STATS_COUNT_AT, gsN); }
}
