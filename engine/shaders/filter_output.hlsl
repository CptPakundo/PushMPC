// The DirectShow filter's output shaders: the warm-up draw, the HDR10 output formats (Y410, Y416, P010), the on-screen status in all of them, and the
// statistics of the SDR to HDR limiter. Bytecode is built with the filter (d3d11.cmake); routes/dshow/tools/osd_picture.cpp draws with the same arrays.
#include "osd_cbuffer.h"
// SMPTE ST 2084 (PQ)
#define PQ_M1 0.1593017578125
#define PQ_M2 78.84375
#define PQ_C1 0.8359375
#define PQ_C2 18.8515625
#define PQ_C3 18.6875
// SDR in HDR: BT.2408 reference white, BT.1886 and display gamma; HLG's system gamma less 1 (BT.2100, 1000 nits)
#define SDR_WHITE_NITS 203.0
#define BT1886_GAMMA 2.4
#define SDR_GAMMA 2.2
#define HLG_OOTF 0.2
// luma weights, colour difference divisors, studio range code counts (10 bit)
#define KR_2020 0.2627
#define KG_2020 0.6780
#define KB_2020 0.0593
#define CB_DIV_2020 1.8814
#define CR_DIV_2020 1.4746
#define KR_709 0.2126
#define KG_709 0.7152
#define KB_709 0.0722
#define LUMA_CODES 876.0
#define CHROMA_CODES 896.0
#define CHANNELS 3
#define Y410_OPAQUE 3u
// the Dolby Vision cross-channel polynomial: its rows in dvx and the order that has a cubic term
#define DVX_XSQ 3
#define DVX_CUBIC 3
#define DVX_XCUBE 5
// on-screen status: the light left under the box, the text's white, palette entries; graphs: seconds shown, vectors per column, search steps
// (2^11 columns), the target lines (2x, 3x) and their strength, the style value above which the per-frame line is drawn
#define OSD_BOX_LIGHT 0.10
#define OSD_TEXT_WHITE 0.93
#define PAL_GRAPH_LINE 6u
#define PAL_GRAPH_MARK 7u
#define PAL_LAST 7u
#define GRAPH_SECONDS 90.0
#define GRAPH_COL_VECS 3
#define GRAPH_SEARCH_STEPS 11
#define GRAPH_TARGET_LINES 3
#define GRAPH_TARGET_ALPHA 0.3
#define GRAPH_STYLE_FRAMES 1.5
#define FAR 1e8
// the dither's integer hash (Wang) and its second draw
#define HASH_X 1973u
#define HASH_Y 9277u
#define HASH_K 26699u
#define HASH_XOR 61u
#define HASH_MUL 9u
#define HASH_SECOND 101u
#define DITHER_B 3u
#define STATS_COUNT_AT 12   // byte offset of the pixel count in uStats

Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
SamplerState s0 : register(s0);
// yuv: Y offset, Y scale, C offset, C scale (UNORM units, warm-up pixel shader); mtx: Cr->R, Cb->G, Cr->G, Cb->B;
// flags.x = 1: the source is HDR (PQ, BT.2020) and the output SDR BGRA: tone-mapped (warm-up frames only)
// flags.w = 1: the source is HLG (BT.2100): converted to PQ first (warm-up, reload and fallback frames)
cbuffer P : register(b0) { float4 yuv; float4 mtx; float4 flags; };
// on-screen status (OSD): a glyph atlas (R8, white on black) and its layout; drawn into every output frame after frame
// generation (never interpolated). osdBox: the box in output pixels; osdText: text origin x / y, output pixels per atlas
// pixel, visible; osdParams: characters, atlas width / height, lines; osdGlyph: atlas x and width per glyph; osdLines:
// per line its first character and count (one atlas cell each); osdChars: per character its start
// within its line (atlas pixels) and glyph + 256 x colour, two per float4 (sizes as the filter's OsdCb: kOsdAtlasGlyphs 102,
// OSD-M7b: OSD_CB_LINES / OSD_LINE_CHARS = kOsdCbLines / kOsdLineChars, osd_cbuffer.h, the one home both sides include); P864: osdPal: the colour palette (SDR sRGB; entry 0 = the text white, drawn exactly as before)
Texture2D osdAtlas : register(t2);
cbuffer O : register(b5) { float4 osdBox; float4 osdText; float4 osdParams; float4 osdGlyph[102]; float4 osdLines[OSD_CB_LINES]; float4 osdChars[OSD_CB_LINES * OSD_LINE_CHARS / 2]; float4 osdPal[8]; float4 osdStyle; float4 osdGraphA; float4 osdGraphScale; float4 osdGraphStyle; float4 osdGraphA2; float4 osdGraphScale2; float4 osdGraphStyle2; float4 osdRuns[8]; };
// G5 (stacked Stats box): a second graph (osdGraphA2 / Scale2 / Style2, same meaning; Scale2.w = 0 = none) drawn in its own rect; its
// t3 elements follow graph 1's (from element 3 x osdGraphScale.z). The graph functions read the cur* copies OsdApply sets per graph.
static float4 curGraphA, curGraphScale, curGraphStyle; static int curGraphOff;
// P879 (graph R2a-1): osdGraphA = graph A rect (l, t, r, b px); osdGraphScale = { topMs, targetMs, cols, on }; osdGraphStyle = { line
// width px, y inset px, px scale, mode (G3 / G4: 0 column graph, 1 = 90 s fps line, 2 = per-frame frame time) }; osdGraphCols = THREE float4 per A column: { heldMs, minMs, maxMs, lastMs }, { stepFrac, targetMs, meanMs,
// bits: 1 data, 2 count >= 1, 4 count >= 2, 8 amber, 16 purple, 32 step, 64 busy, 128 clipped }, P901 { floorMs, 0, 0, 0 } (PushMpcOsdGraph.h OsdGraphGpuCol, the
// CPU mirror OsdGraphLine with the same names and statement order). SDR (PS_RGB) only this round; on = 0 = no graph (the filter today).
Buffer<float4> osdGraphCols : register(t3);
// P871: osdStyle = headline pitch, row pitch (atlas px), panel corner radius (output px), 0 (PushMpcOsdText.h OsdRowAt / OsdInRoundedBox)
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o; float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = uv; return o;
}
// --- colour helpers. SDR content in an HDR10 output: BT.1886 (gamma 2.4) -> linear -> BT.2020 -> PQ with SDR white at
// 203 cd/m2 (BT.2408). HDR source in an SDR output (warm-up only, until PushFPS's own tone map runs): PQ -> linear
// (203 cd/m2 = 1.0) -> BT.709 -> extended Reinhard on the max channel (1000 cd/m2 to white) -> gamma 1/2.2 (the SDR display's).
static const float3x3 M709to2020 = { 0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956 };
static const float3x3 M2020to709 = { 1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187 };
float3 PqOetf(float3 y) { float3 p = pow(max(y, 0.0), PQ_M1); return pow((PQ_C1 + PQ_C2 * p) / (1.0 + PQ_C3 * p), PQ_M2); }
float3 PqEotf(float3 e) { float3 p = pow(saturate(e), 1.0 / PQ_M2); return pow(max(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1); }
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
// P869: the panel in LINEAR light: x0.10, the brightest channel capped at 3 % of the text white (SDR: gamma 2.2 like the palette
// path, cap 0.03 x 0.93^2.2; PQ: cap 0.03 x 203 cd/m2), re-encoded; PushMpcOsdText.h kOsdPanelGain / OsdPanelSdr mirror it
float3 OsdPanel(float3 rgb, bool pq) {
    float3 lin = (pq ? PqEotf(rgb) : pow(saturate(rgb), SDR_GAMMA)) * OSD_BOX_LIGHT;
    const float cap = 0.03 * (pq ? 203.0 / 10000.0 : pow(0.93, 2.2)), m = max(max(lin.r, lin.g), lin.b);
    if (m > cap) lin *= cap / m;
    return pq ? PqOetf(lin) : pow(lin, 1.0 / SDR_GAMMA);
}
// P879: graph A's line: 1-px analytic AA of axis-aligned stroke segments (coverage = saturate(half width + 0.5 - distance))
float OsdSegCov(float2 p, float2 a, float2 b, float hw) { const float2 c = (a + b) * 0.5, e = abs(b - a) * 0.5; return saturate(hw + 0.5 - length(max(abs(p - c) - e, 0.0))); }
float OsdGraphY(float ms) { return curGraphA.w - curGraphStyle.y - min(max(ms, 0.0), curGraphScale.x) / curGraphScale.x * (curGraphA.w - curGraphA.y - 2.0 * curGraphStyle.y); }
// P890: a CONNECTED line, column-owned: column k draws one segment from (x0, yS) to (x0 + 1, yE); yE = Y(mean) when dense, else
// Y(last); yS = Y(held), or Y(mean of column k - 1) when that column is dense (its line ends at the mean). Shared by line + fill clip.
float2 OsdGraphSegY(int k) {
    const float4 c0 = osdGraphCols[curGraphOff + 3 * k], c1 = osdGraphCols[curGraphOff + 3 * k + 1];
    const uint bits = uint(c1.w);
    const bool dense = (bits & 4u) != 0u && (bits & 8u) == 0u;
    float vS = c0.x;
    if (k > 0) {
        const float4 p1 = osdGraphCols[curGraphOff + 3 * k - 2];
        const uint pb = uint(p1.w);
        if ((pb & 1u) != 0u && (pb & 4u) != 0u && (pb & 8u) == 0u) vS = p1.z;
    }
    return float2(OsdGraphY(vS), OsdGraphY(dense ? c1.z : c0.w));
}
// AA capsule coverage of the segment a-b (any direction): saturate(half width + 0.5 - distance)
float OsdCapCov(float2 p, float2 a, float2 b, float hw) { const float2 ab = b - a, ap = p - a; const float t = saturate(dot(ap, ab) / max(dot(ab, ab), 1e-6)); return saturate(hw + 0.5 - length(ap - ab * t)); }
// per column k and its two neighbours: the connected segment; an amber count >= 2 column keeps its riser over held / min / max / last
// P884: white and amber coverage apart (amber over white): no tie picks a colour (PushMpcOsdGraph.h OsdGraphLineWA)
float OsdGraphLineWA(float2 pix, out float covA) {
    covA = 0.0; float covW = 0.0;
    const int i = int(floor(pix.x - curGraphA.x));
    [unroll] for (int d = -1; d <= 1; ++d) {
        const int k = i + d;
        if (k < 0 || k >= int(curGraphScale.z)) continue;
        const float4 c0 = osdGraphCols[curGraphOff + 3 * k], c1 = osdGraphCols[curGraphOff + 3 * k + 1];
        const uint bits = uint(c1.w);
        if ((bits & 1u) == 0u) continue;
        const bool ah = (bits & 256u) != 0u, ac = (bits & 8u) != 0u;
        const float x0 = curGraphA.x + float(k), xs = x0 + c1.x, hw = curGraphStyle.x * 0.5;
        const float2 ys = OsdGraphSegY(k);
        const float cvS = OsdCapCov(pix, float2(x0, ys.x), float2(x0 + 1.0, ys.y), hw);
        if (ah || ac) covA = max(covA, cvS); else covW = max(covW, cvS);
        if (ac && (bits & 4u) != 0u) {
            const float ylo = OsdGraphY(max(max(c0.x, c0.z), c0.w)), yhi = OsdGraphY(min(min(c0.x, c0.y), c0.w));
            covA = max(covA, OsdSegCov(pix, float2(xs, ylo), float2(xs, yhi), hw));
        }
        // P898: a spike (amber) column is SOLID: amber from its line down to the floor, + half the line width (no notch at the foot)
        // P901: the floor is the column's latched run floor (c2.x = the run's start level, data): no column walk, no fallback
        if ((ah || ac) && d == 0) {
            const float yb = OsdGraphY(osdGraphCols[curGraphOff + 3 * k + 2].x);
            const float yf = lerp(ys.x, ys.y, saturate(pix.x - x0));
            covA = max(covA, saturate(pix.y + 0.5 - yf) * saturate(yb + hw + 0.5 - pix.y));
        }
    }
    return covW;
}
// P884 / P886: one graph A pixel (PushMpcOsdGraph.h OsdGraphDraw mirrors it): faint 2x / 3x (Dim 30 %, skipped within 2 px x scale of
// the top), fill (P886: vertical gradient in the line colour, strongest just under the line, fading to 0 at A's bottom) + band 30 % in
// LINEAR light (gamma 2.2), dashed target (Dim 85 %, 4 on / 4 off x px scale curGraphStyle.z; P886: on the line's own y, masked by 2 x
// the line's coverage so the line hides it where it lies on it), then the line; 2x / 3x snapped to a pixel centre; held amber = bit 256
// P888: the fill's depth r has ONE reference for every column (the target's y, else half the top), not the column's own line, and the
// fill is always the text colour: a spike column's fill equals its neighbours' (P886's darker stripe under each spike is gone)
// P905: pq = HDR10 output: inks encoded as the box text (white 203 cd/m2; others gamma 2.2 -> linear at the white's scale -> BT.2020 -> PQ),
// fill / band blended in linear light through PqEotf / PqOetf; the 2x / 3x lines, the dashed target and the line lerp in the signal
// domain (encoded PQ), as the glyph edges of OsdApply. The SDR branch (pq = false) is the P884-P901 text, unchanged.
float3 OsdGraphInkPq(uint c) { return c == 0u ? PqOetf(float3(SDR_WHITE_NITS, SDR_WHITE_NITS, SDR_WHITE_NITS) / 10000.0) : PqOetf(mul(M709to2020, pow(saturate(osdPal[c].rgb / OSD_TEXT_WHITE), SDR_GAMMA)) * (SDR_WHITE_NITS / 10000.0)); }
// G3 (layout A): the 90 s fps line, curGraphStyle.w = 1 (PushMpcOsdGraph.h OsdGraphSecGR / OsdGraphDrawSec mirror it): t3 element 3 j =
// { fps (clamped to the top), red, 0, 0 } per second j (oldest first, n = curGraphScale.z; newest at the right: slot j + 90 - n),
// x = A.x + (slot + 0.5) x width / 90, y = OsdGraphY(fps) (curGraphScale.x = the top fps); green = capsules between neighbouring
// seconds, red = a full-height tick (line width) at a red second's x; coverage kept apart, red over green, signal-domain lerp
float OsdGraphSecX(int j) { return curGraphA.x + (float(j) + GRAPH_SECONDS - curGraphScale.z + 0.5) * (curGraphA.z - curGraphA.x) / GRAPH_SECONDS; }
float OsdGraphSecGR(float2 pix, out float covR) {
    covR = 0.0; float covG = 0.0;
    const float hw = curGraphStyle.x * 0.5, dx = (curGraphA.z - curGraphA.x) / 90.0;
    const int n = int(curGraphScale.z), i = int(floor((pix.x - curGraphA.x) / dx)) - 90 + n;
    [unroll] for (int d = -1; d <= 1; ++d) {
        const int j = i + d;
        if (j < 0 || j >= n) continue;
        const int k = min(j + 1, n - 1);
        const float4 c0 = osdGraphCols[curGraphOff + 3 * j];
        const float x = OsdGraphSecX(j), y = OsdGraphY(c0.x);
        covG = max(covG, OsdCapCov(pix, float2(x, y), float2(OsdGraphSecX(k), OsdGraphY(osdGraphCols[curGraphOff + GRAPH_COL_VECS * k].x)), hw));
        if (c0.y > 0.5) covR = max(covR, OsdSegCov(pix, float2(x, OsdGraphY(curGraphScale.x)), float2(x, OsdGraphY(0.0)), hw));
    }
    return covG;
}
// G10: curGraphScale.y = 1 (the stacked box's graph 2 only; OsdGraphBuildSec baseline = true): a solid 0 baseline under the line (Dim
// 85 %, 1 px x scale, snapped, masked by 2 x the line / tick as the mode-2 guides); weight 0 when off (one-graph mode 1 byte-identical)
float3 OsdGraphDrawSec(float3 rgb, float2 pix, float3 kG, float3 kR, float3 kD) {
    float covR; const float covG = OsdGraphSecGR(pix, covR);
    const float tw = max(1.0, round(curGraphStyle.z)), yb = floor(OsdGraphY(0.0)) + 0.5;
    const float cb = (curGraphScale.y > 0.5 ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yb)) - 2.0 * max(covG, covR)) * 0.85;
    rgb = lerp(rgb, kD, cb);
    rgb = lerp(rgb, kG, covG);
    return lerp(rgb, kR, covR);
}
// G4 (layout C): the per-frame frame-time line, curGraphStyle.w = 2 (PushMpcOsdGraph.h OsdGraphFrmLo / OsdGraphDrawFrm mirror it): t3
// element 3 j = { ms (clamped to the top), x px of the interval end, 0, 0 } oldest first; binary search for the first x >= pix.x - (hw + 1),
// capsules (j - 1, j) while x(j - 1) <= pix.x + hw + 1 (<= 64); amber when the larger end > 1.5 x target; dashed target / 2x guides under
int OsdGraphFrmLo(int n, float xl) {
    int lo = 0, hi = n;
    [loop] for (int s = 0; s < GRAPH_SEARCH_STEPS; ++s) {
        if (lo < hi) { const int m = (lo + hi) / 2; if (osdGraphCols[curGraphOff + GRAPH_COL_VECS * m].y < xl) lo = m + 1; else hi = m; }
    }
    return lo;
}
float3 OsdGraphDrawFrm(float3 rgb, float2 pix, float3 kG, float3 kA, float3 kD) {
    const int n = int(curGraphScale.z);
    const float hw = curGraphStyle.x * 0.5, r = hw + 1.0, am = 1.5 * curGraphScale.y, s = curGraphStyle.z, tw = max(1.0, round(s));
    const int lo = OsdGraphFrmLo(n, pix.x - r);
    float covG = 0.0, covA = 0.0; bool go = true;
    [loop] for (int d = 0; d < 64; ++d) {
        const int j = max(lo, 1) + d;
        if (go && j < n) {
            const float4 p = osdGraphCols[curGraphOff + 3 * (j - 1)], q = osdGraphCols[curGraphOff + 3 * j];
            if (p.y > pix.x + r) go = false;
            else {
                const float c = OsdCapCov(pix, float2(p.y, OsdGraphY(p.x)), float2(q.y, OsdGraphY(q.x)), hw);
                if (max(p.x, q.x) > am) covA = max(covA, c); else covG = max(covG, c);
            }
        }
    }
    [unroll] for (int m = 1; m <= 2; ++m) {
        const float yt = floor(OsdGraphY(float(m) * curGraphScale.y)) + 0.5;
        const float ct = (fmod(pix.x - curGraphA.x, 8.0 * s) < 4.0 * s ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yt)) - 2.0 * max(covG, covA)) * 0.85;
        rgb = lerp(rgb, kD, ct);
    }
    rgb = lerp(rgb, kG, covG);
    return lerp(rgb, kA, covA);
}
float3 OsdGraphDrawPq(float3 rgb, float2 pix) {
    if (curGraphStyle.w > GRAPH_STYLE_FRAMES) return OsdGraphDrawFrm(rgb, pix, OsdGraphInkPq(PAL_GRAPH_LINE), OsdGraphInkPq(2u), OsdGraphInkPq(1u));
    if (curGraphStyle.w > 0.5) return OsdGraphDrawSec(rgb, pix, OsdGraphInkPq(PAL_GRAPH_LINE), OsdGraphInkPq(PAL_GRAPH_MARK), OsdGraphInkPq(1u));
    const int i = int(floor(pix.x - curGraphA.x));
    if (i < 0 || i >= int(curGraphScale.z)) return rgb;
    const float4 c0 = osdGraphCols[curGraphOff + 3 * i], c1 = osdGraphCols[curGraphOff + 3 * i + 1];
    const uint bits = uint(c1.w);
    const float s = curGraphStyle.z, tw = max(1.0, round(s));
    const float3 k0 = OsdGraphInkPq(0u), k1 = OsdGraphInkPq(1u), k2 = OsdGraphInkPq(2u);
    float covA; const float covW = OsdGraphLineWA(pix, covA);
    if ((bits & 1u) != 0u) {
        [unroll] for (int m = 2; m <= GRAPH_TARGET_LINES; ++m) {
            const float ym = floor(OsdGraphY(float(m) * c1.y)) + 0.5;
            if (ym - OsdGraphY(curGraphScale.x) < 2.0 * s) continue;
            rgb = lerp(rgb, k1, saturate(tw * 0.5 + 0.5 - abs(pix.y - ym)) * GRAPH_TARGET_ALPHA);
        }
        const bool ac = (bits & 8u) != 0u;
        const float2 ys = OsdGraphSegY(i);
        const float yf = lerp(ys.x, ys.y, saturate(pix.x - curGraphA.x - float(i))), yr = OsdGraphY(c1.y > 0.0 ? c1.y : 0.5 * curGraphScale.x);
        const float rf = saturate((curGraphA.w - pix.y) / max(curGraphA.w - yr, 1.0));
        const float cf = saturate(pix.y + 0.5 - yf) * rf * rf * 0.03;
        const float cb = (bits & 4u) != 0u ? saturate(min(pix.y + 0.5, OsdGraphY(c0.y)) - max(pix.y - 0.5, OsdGraphY(c0.z))) * 0.3 : 0.0;
        if (cf + cb > 0.0) {
            float3 lin = PqEotf(rgb);
            lin = lerp(lin, PqEotf(k0), cf);
            lin = lerp(lin, PqEotf(ac ? k2 : k0), cb);
            rgb = PqOetf(lin);
        }
        const float yt = OsdGraphY(c1.y);
        const float ct = (fmod(pix.x - curGraphA.x, 8.0 * s) < 4.0 * s ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yt)) - 2.0 * max(covW, covA)) * 0.85;
        rgb = lerp(rgb, k1, ct);
    }
    rgb = lerp(rgb, k0, covW);
    return lerp(rgb, k2, covA);
}
float3 OsdGraphDraw(float3 rgb, float2 pix) {
    if (curGraphStyle.w > GRAPH_STYLE_FRAMES) return OsdGraphDrawFrm(rgb, pix, osdPal[6].rgb, osdPal[2].rgb, osdPal[1].rgb);
    if (curGraphStyle.w > 0.5) return OsdGraphDrawSec(rgb, pix, osdPal[6].rgb, osdPal[7].rgb, osdPal[1].rgb);
    const int i = int(floor(pix.x - curGraphA.x));
    if (i < 0 || i >= int(curGraphScale.z)) return rgb;
    const float4 c0 = osdGraphCols[curGraphOff + 3 * i], c1 = osdGraphCols[curGraphOff + 3 * i + 1];
    const uint bits = uint(c1.w);
    const float s = curGraphStyle.z, tw = max(1.0, round(s));
    float covA; const float covW = OsdGraphLineWA(pix, covA);
    if ((bits & 1u) != 0u) {
        [unroll] for (int m = 2; m <= GRAPH_TARGET_LINES; ++m) {
            const float ym = floor(OsdGraphY(float(m) * c1.y)) + 0.5;
            if (ym - OsdGraphY(curGraphScale.x) < 2.0 * s) continue;
            rgb = lerp(rgb, osdPal[1].rgb, saturate(tw * 0.5 + 0.5 - abs(pix.y - ym)) * GRAPH_TARGET_ALPHA);
        }
        const bool ac = (bits & 8u) != 0u;
        const float2 ys = OsdGraphSegY(i);
        const float yf = lerp(ys.x, ys.y, saturate(pix.x - curGraphA.x - float(i))), yr = OsdGraphY(c1.y > 0.0 ? c1.y : 0.5 * curGraphScale.x);
        const float rf = saturate((curGraphA.w - pix.y) / max(curGraphA.w - yr, 1.0));
        const float cf = saturate(pix.y + 0.5 - yf) * rf * rf * 0.03;
        const int fc = 0, bc = ac ? 2 : 0;
        const float cb = (bits & 4u) != 0u ? saturate(min(pix.y + 0.5, OsdGraphY(c0.y)) - max(pix.y - 0.5, OsdGraphY(c0.z))) * 0.3 : 0.0;
        if (cf + cb > 0.0) {
            float3 lin = pow(saturate(rgb), SDR_GAMMA);
            lin = lerp(lin, pow(osdPal[fc].rgb, SDR_GAMMA), cf);
            lin = lerp(lin, pow(osdPal[bc].rgb, SDR_GAMMA), cb);
            rgb = pow(lin, 1.0 / SDR_GAMMA);
        }
        const float yt = OsdGraphY(c1.y);
        const float ct = (fmod(pix.x - curGraphA.x, 8.0 * s) < 4.0 * s ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yt)) - 2.0 * max(covW, covA)) * 0.85;
        rgb = lerp(rgb, osdPal[1].rgb, ct);
    }
    rgb = lerp(rgb, osdPal[0].rgb, covW);
    return lerp(rgb, osdPal[2].rgb, covA);
}
// the OSD over one output pixel: a dark translucent box, white text (HDR10 outputs: 203 cd/m2 white, in the PQ signal)
float3 OsdApply(float3 rgb, float2 pix, bool pq) {
    if (osdText.w < 0.5 || pix.x < osdBox.x || pix.y < osdBox.y || pix.x >= osdBox.z || pix.y >= osdBox.w) return rgb;
    const float2 cc = clamp(pix, osdBox.xy + osdStyle.z, osdBox.zw - osdStyle.z);   // P871: rounded corners, outside = the picture
    if (dot(pix - cc, pix - cc) > osdStyle.z * osdStyle.z) return rgb;
    const float3 white = pq ? PqOetf(float3(203.0, 203.0, 203.0) / 10000.0) : float3(0.93, 0.93, 0.93);
    rgb = OsdPanel(rgb, pq);
    // P879: graph A (the rect lies below the last text row, so the text path never sees graph pixels); P905: on PQ outputs too
    // G5: graph 1 or the stacked box's graph 2; ONE draw call site (two inlined copies broke CS_RGB2P010_UV's unrolled 6-tap loop)
    const bool g1 = osdGraphScale.w > 0.5 && pix.x >= osdGraphA.x && pix.x < osdGraphA.z && pix.y >= osdGraphA.y && pix.y < osdGraphA.w;
    const bool g2 = !g1 && osdGraphScale2.w > 0.5 && pix.x >= osdGraphA2.x && pix.x < osdGraphA2.z && pix.y >= osdGraphA2.y && pix.y < osdGraphA2.w;
    if (g1 || g2) {
        curGraphA = g2 ? osdGraphA2 : osdGraphA; curGraphScale = g2 ? osdGraphScale2 : osdGraphScale; curGraphStyle = g2 ? osdGraphStyle2 : osdGraphStyle;
        curGraphOff = g2 ? GRAPH_COL_VECS * int(osdGraphScale.z) : 0;
        return pq ? OsdGraphDrawPq(rgb, pix) : OsdGraphDraw(rgb, pix);
    }
    // G6: label runs (the stacked graphs' text, PushMpcOsdText.h OsdStackLabels): osdRuns[r] = (x, y of the cell top, first glyph +
    // 2048 x count, right edge) in output px, right > x = on; of the runs whose cell holds the pixel the one whose cell centre is
    // nearest in y wins (close guide labels); none = the row path below, unchanged; ONE glyph loop for both
    const float cellPx = osdParams.z * osdText.z;
    float rd = 1e9; float4 rs = float4(0.0, 0.0, 0.0, 0.0);
    [unroll] for (int r = 0; r < 8; ++r) {
        const float4 ru = osdRuns[r];
        const float dy = abs(pix.y - ru.y - 0.5 * cellPx);
        if (ru.w > ru.x && pix.x >= ru.x && pix.x < ru.w && pix.y >= ru.y && pix.y < ru.y + cellPx && dy < rd) { rd = dy; rs = ru; }
    }
    float lx = (pix.x - osdText.x) / osdText.z, ly = 0.0;
    const float lyAll = (pix.y - osdText.y) / osdText.z;
    uint first = 0u, last = 0u;
    if (rd < FAR) {
        const uint pk = uint(rs.z);
        lx = (pix.x - rs.x) / osdText.z; ly = (pix.y - rs.y) / osdText.z;
        first = pk & 2047u; last = first + (pk >> 11);
    } else {
        if (lyAll < 0.0 || lx < 0.0) return rgb;
        // P871: the pitch split: row 0 = the headline (osdStyle.x), then one row pitch (osdStyle.y) each; the gap below a cell = panel only
        const uint row = lyAll < osdStyle.x ? 0u : 1u + uint((lyAll - osdStyle.x) / osdStyle.y);
        if (row >= uint(osdParams.w) || row >= uint(OSD_CB_LINES)) return rgb;
        ly = row == 0u ? lyAll : lyAll - osdStyle.x - float(row - 1u) * osdStyle.y;
        if (ly >= osdParams.z) return rgb;
        first = uint(osdLines[row].x); last = first + uint(osdLines[row].y);
    }
    float cov = 0.0; uint col = 0u;
    for (uint i = first; i < last; ++i) {
        const float4 cp = osdChars[i / 2];
        const float start = (i & 1u) ? cp.z : cp.x, code = (i & 1u) ? cp.w : cp.y;
        const uint c = uint(code);   // P864: glyph + 256 x colour
        const float4 g = osdGlyph[min(c & 255u, 101u)];
        if (lx >= start && lx < start + g.y) { cov = osdAtlas.SampleLevel(s0, float2((g.x + lx - start) / osdParams.y, ly / osdParams.z), 0).r; col = min(c >> 8, PAL_LAST); break; }
    }
    // colour 0 = the white above, unchanged; other colours on PQ: sRGB-ish (gamma 2.2) -> linear at the white's scale
    // (0.93 -> 203 cd/m2) -> BT.2020 -> PQ (never raw sRGB values in a PQ signal)
    float3 ink = white;
    if (col != 0u) ink = pq ? PqOetf(mul(M709to2020, pow(saturate(osdPal[col].rgb / OSD_TEXT_WHITE), SDR_GAMMA)) * (SDR_WHITE_NITS / 10000.0)) : osdPal[col].rgb;
    return lerp(rgb, ink, cov);
}
// pushcore RGBA8 (sRGB-encoded) -> the BGRA render target (the format swizzles), scaled when the sizes differ
float4 PS_RGB(VSOut i) : SV_Target { return float4(OsdApply(t0.Sample(s0, i.uv).rgb, i.pos.xy, false), 1); }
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
    return float4(rgb, 1);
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
cbuffer S : register(b2) { uint2 srcSize; float codeScale; float sdrIn; float srcSdr; float dvP5; float dvNorm; float itmOn; float4 itm0; float4 itm1; float4 itm2; };
// PushMPC's SDR to HDR curve: a display-referred, hue-preserving highlight shoulder.
// Pumbo's AutoHDR form (github.com/Filoppi/PumboAutoHDR; Luma's PumboAutoHDR()): the extra light k * pow((x - t) / (1 - t), p)
// above the shoulder start t, nothing below it (the low range stays at plain SDR levels, as ITU-R BT.2446 method B's
// protected range); paper white per ITU-R BT.2408 (203 cd/m2 unless the display is dim). Decode: a pure power (2.2; never
// piecewise sRGB). The gain is taken on s = lerp(max(R,G,B), Y, 2/3) and blended 15 % towards the same curve per channel
// (a little highlight saturation); BT.709 primaries are kept (no gamut expansion). k = 0 is BT.2408's direct mapping.
float ItmExtra(float x) { return itm0.z * pow(saturate((x - itm0.w) / (1.0 - itm0.w)), itm1.x); }
float ItmGain(float x) { return x > 1e-6 ? 1.0 + ItmExtra(x) / x : 1.0; }
float3 ItmPushMpc(float3 c) {
    const float3 L = pow(saturate(c), itm0.x);
    const float Y = dot(L, float3(0.2126, 0.7152, 0.0722));
    const float s = lerp(max(L.r, max(L.g, L.b)), Y, 2.0 / 3.0);
    const float3 g = lerp(ItmGain(s).xxx, float3(ItmGain(L.r), ItmGain(L.g), ItmGain(L.b)), itm1.y);
    return PqOetf(max(mul(M709to2020, L * g * itm0.y), 0.0) / 10000.0);
}
float3 SdrToHdr10(float3 c) { return itmOn > 0.5 ? ItmPushMpc(c) : SdrToPq(c); }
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
float Hash01(uint2 p, uint k) { uint h = p.x * HASH_X + p.y * HASH_Y + k * HASH_K; h = (h ^ HASH_XOR) ^ (h >> 16); h *= HASH_MUL; h ^= h >> 4; h *= 0x27d4eb2du; h ^= h >> 15; return float(h) * (1.0 / 4294967296.0); }
float Tpdf(uint2 p, uint k) { return Hash01(p, k) + Hash01(p, k + HASH_SECOND) - 1.0; }
void SetDither(uint2 p, bool on) { g_dither = on && itm1.z > 0.5 ? float3(Tpdf(p, 1u), Tpdf(p, 2u), Tpdf(p, DITHER_B)) : 0.0; }
uint Code10(float v, float d) { return (uint)clamp(round(v + d), 0.0, 1023.0); }
uint PackY410(float3 yuvCodes) { return Code10(yuvCodes.y, g_dither.y) | (Code10(yuvCodes.x, g_dither.x) << 10) | (Code10(yuvCodes.z, g_dither.z) << 20) | (Y410_OPAQUE << 30); }
float P16(float code10, float d) { return clamp(round(code10 + d), 0.0, 1023.0) * (64.0 / 65535.0); }
// R'G'B' (PQ, BT.2020) -> Y'CbCr BT.2020 non-constant luminance, 10-bit studio codes (Y, Cb, Cr), float, unrounded
float3 Enc2020(float3 c) {
    float y = dot(c, float3(KR_2020, KG_2020, KB_2020));
    return float3(64.0 + LUMA_CODES * y, 512.0 + CHROMA_CODES * (c.b - y) / CB_DIV_2020, 512.0 + CHROMA_CODES * (c.r - y) / CR_DIV_2020);
}
float3 PushRgb(float2 uv) { float3 c = saturate(t0.SampleLevel(s0, uv, 0).rgb); return sdrIn > 0.5 ? SdrToHdr10(c) : itm2.x > 0.5 ? RtxLimit(c) : c; }
// source codes (Y, Cb, Cr) at a luma/chroma position; an SDR source is converted to the HDR10 signal
float3 SrcCodes(float2 uvY, float2 uvC) {
    const float ys = t0.SampleLevel(s0, uvY, 0).r;
    const float2 cs = t1.SampleLevel(s0, uvC, 0).rg;
    float3 codes = float3(ys, cs) * codeScale;
    if (dvP5 > 0.5 && dv6.w > 0.5) codes = Enc2020(DoviP5ToPq(saturate(float3(ys, cs) * dvNorm)));
    else if (srcSdr > 0.5) codes = Enc2020(SdrToHdr10(saturate(YuvToRgb((codes.x - 64.0) / LUMA_CODES, (codes.yz - 512.0) / CHROMA_CODES))));
    else if (flags.w > 0.5) codes = Enc2020(HlgToPq(YuvToRgb((codes.x - 64.0) / LUMA_CODES, (codes.yz - 512.0) / CHROMA_CODES)));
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
// The Auto limiter's statistics of a real SDR frame (pushcore's RGB8, before the curve), on a 1/8 x 1/8 grid: sums of
// Y * E(s) / s (the extra light at k = 1, E = the shoulder term), Y (linear) and Y' (the signal, for scene changes), x 1024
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
        const float3 L = pow(c, itm0.x);
        const float Y = dot(L, float3(0.2126, 0.7152, 0.0722));
        const float s = lerp(max(L.r, max(L.g, L.b)), Y, 2.0 / 3.0);
        const float e = s > 1e-6 ? Y * pow(saturate((s - itm0.w) / (1.0 - itm0.w)), itm1.x) / s : 0.0;
        uint o;
        InterlockedAdd(gsA, uint(min(e, 4.0) * 1024.0 + 0.5), o);
        InterlockedAdd(gsB, uint(Y * 1024.0 + 0.5), o);
        InterlockedAdd(gsM, uint(dot(c, float3(KR_709, KG_709, KB_709)) * 1024.0 + 0.5), o);
        InterlockedAdd(gsN, 1u, o);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && gsN) { uStats.InterlockedAdd(0, gsA); uStats.InterlockedAdd(4, gsB); uStats.InterlockedAdd(8, gsM); uStats.InterlockedAdd(STATS_COUNT_AT, gsN); }
}
