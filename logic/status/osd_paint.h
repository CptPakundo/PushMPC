#pragma once
// The one painter of the on-screen status box: OsdPaint turns the layout (OsdLayoutFor, osd_text.h), the graphs' numbers (osd_graph.h)
// and the letters (osd_letters.h) into a canvas, a picture with transparency that a route lays over the film at its place. Pure: no
// system call, no GPU, no thread, no clock; the caller says when. It mirrors the status part of engine/shaders/filter_output.hlsl
// pixel for pixel (same names, same statement order); routes/dshow/tools/osd_picture.cpp draws through it and compares the two.
// The box is written in two ways on purpose: pixel by pixel as the shader does it (OsdAtPixel, OsdOverPanel: what the tool and the contract
// compare with), and OsdPaint, which walks letters and graph columns instead of asking every pixel. A contract row holds them byte-equal.
#include "osd_letters.h"
#include "osd_text.h"
#include <climits>
#include <span>

namespace pm {

// What the canvas' numbers mean: Srgb = values of an SDR picture; Pq = the HDR10 signal (BT.2020, PQ), the text white at 203 cd/m2.
enum class OsdInk { Srgb, Pq };
// The panel under the letters. A player can only blend one fixed share of black. The shares put a white picture where the shader's own
// panel (OsdPanelSdr / OsdPanelPqNits: a tenth of the light, capped) puts it: 1 - the cap as a signal value, two decimals. Contract row.
// baked false: the canvas holds the ink alone and the caller darkens the picture itself (inside OsdInRoundedBox), black = what it leaves out of white.
constexpr float kOsdPanelBlackSdr = 0.81f, kOsdPanelBlackPq = 0.74f;
struct OsdPanel { float black = kOsdPanelBlackSdr; bool baked = true; };
inline OsdPanel OsdPanelOf(OsdInk ink, bool baked = true) { return { ink == OsdInk::Pq ? kOsdPanelBlackPq : kOsdPanelBlackSdr, baked }; }
// Both graphs' numbers, as the shader takes them: graph 2's columns stand after graph 1's (one.scale[2] of them); a graph that is off has scale[3] = 0.
using OsdGraphCols = std::span<const OsdGraphGpuCol>;
struct OsdGraphs {
    OsdGraphGeom one, two; OsdGraphCols cols;
    OsdGraphCols First() const { return two.scale[3] > 0.5f ? cols.first(std::min(cols.size(), size_t(one.scale[2]))) : cols; }
    OsdGraphCols Second() const { return cols.subspan(First().size()); }
};
// The picture: w x h pixels from (x, y) of the output, rows top down without padding, 4 bytes each B G R A, the colours already
// multiplied by A. Laid over a picture: out = canvas + (1 - A) x picture, in signal values. w = 0: nothing to show.
struct OsdCanvas { int x = 0, y = 0, w = 0, h = 0; std::vector<uint8_t> bgra; };

// ---- the shader's numbers (filter_output.hlsl), named here
constexpr int kOsdRgb = 3;                           // the channels of a colour
constexpr float kOsdGamma = 2.2f;                    // an SDR value's light (osd_text.h's panel, the shader's SDR_GAMMA)
constexpr float kOsdWhiteNits = 203.0f, kOsdPqNits = 10000.0f;   // the text white in HDR10; what PQ 1.0 stands for
constexpr float kOsdPqM1 = 0.1593017578125f, kOsdPqM2 = 78.84375f, kOsdPqC1 = 0.8359375f, kOsdPqC2 = 18.8515625f, kOsdPqC3 = 18.6875f;   // SMPTE ST 2084
constexpr float kOsdSecs = 90.0f;                    // the seconds of the 90 s line
constexpr int kOsdSearch = 11, kOsdNear = 64;        // halvings that find a point among 2048; the most points looked at beside a pixel
constexpr float kOsdLate = 1.5f;                     // a frame time over this many targets is amber
constexpr int kOsdGuides = 3;                        // faint lines up to this many targets
constexpr float kOsdFill = 0.03f, kOsdBand = 0.3f, kOsdFaint = 0.3f, kOsdDash = 0.85f;   // how much ink: under the line, min..max, the 2x / 3x lines, the dashed target

// ---- the graph pixels
// ink laid over n pixels at a coverage
inline void OsdInked(float* rgb, int n, const float ink[3], float cov) { for (int k = 0; k < kOsdRgb * n; ++k) rgb[k] = rgb[k] + (ink[k % kOsdRgb] - rgb[k]) * cov; }
inline float OsdSat(float v) { return std::clamp(v, 0.0f, 1.0f); }
// 1-px analytic AA of an axis-aligned stroke segment: coverage = saturate(half width + 0.5 - distance to the segment)
inline float OsdSegCov(float px, float py, float ax, float ay, float bx, float by, float hw)
{
    const float cx = (ax + bx) * 0.5f, cy = (ay + by) * 0.5f, ex = std::fabs(bx - ax) * 0.5f, ey = std::fabs(by - ay) * 0.5f;
    const float dx = std::max(std::fabs(px - cx) - ex, 0.0f), dy = std::max(std::fabs(py - cy) - ey, 0.0f);
    return OsdSat(hw + 0.5f - std::sqrt(dx * dx + dy * dy));
}
// P890: a CONNECTED line, column-owned (mirror of the shader's OsdGraphSegY): column k draws one segment from (x0, yS) to (x0 + 1, yE);
// yE = Y(mean) when dense, else Y(last); yS = Y(held), or Y(mean of column k - 1) when that column is dense (its line ends at the
// mean, so the next column starts there: no gap at the mean-to-last join). Shared by the line and the fill clip.
inline void OsdGraphSegY(const OsdGraphGeom& g, OsdGraphCols t3, int k, float& yS, float& yE)
{
    const float* c0 = t3[size_t(k)].c0; const float* c1 = t3[size_t(k)].c1;
    const unsigned bits = unsigned(c1[3]);
    const bool dense = (bits & kOsdGpuTwo) != 0u && (bits & kOsdGpuAmber) == 0u;
    float vS = c0[0];
    if (k > 0) {
        const float* p1 = t3[size_t(k - 1)].c1;
        const unsigned pb = unsigned(p1[3]);
        if ((pb & kOsdGpuData) != 0u && (pb & kOsdGpuTwo) != 0u && (pb & kOsdGpuAmber) == 0u) vS = p1[2];
    }
    yS = OsdGraphY(g, vS); yE = OsdGraphY(g, dense ? c1[2] : c0[3]);
}
// AA capsule coverage of the segment a-b (any direction), mirror of the shader's OsdCapCov
inline float OsdCapCov(float px, float py, float ax, float ay, float bx, float by, float hw)
{
    const float abx = bx - ax, aby = by - ay, apx = px - ax, apy = py - ay;
    const float t = OsdSat((apx * abx + apy * aby) / std::max(abx * abx + aby * aby, 1e-6f));
    const float dx = apx - abx * t, dy = apy - aby * t;
    return OsdSat(hw + 0.5f - std::sqrt(dx * dx + dy * dy));
}
// Per column k (and its two neighbours, so risers on a column edge get their AA on both sides): run at heldMs from the column's
// left edge to the first sample's step, the riser over every value in the column (held / min / max / last: a dense column keeps
// its spike), run at lastMs to the right edge. Returns the coverage; amber = the winning segment's amber.
// P884: colour per segment (no white edge after an amber spike): held run by the held value's own amber (bit 256), riser amber if
// either end is, last run by the column's amber; amber wins a coverage tie. Dense (count >= 2) non-amber columns: the line is the
// MEAN (last run at meanMs, riser over held / mean; the band shows min..max); an amber dense column keeps the full min..max riser.
// P884 (gate fix): white and amber coverage are kept apart and amber is drawn over white, so no tie decides a colour (a near-tie
// flipped 2 px between the GPU and this mirror); OsdGraphLine stays as the one-colour view for the tests.
inline float OsdGraphLineWA(const OsdGraphGeom& g, OsdGraphCols t3, float px, float py, float& covA)
{
    covA = 0.0f; float covW = 0.0f;
    const int i = int(std::floor(px - g.a[0]));
    for (int d = -1; d <= 1; ++d) {
        const int k = i + d;
        if (k < 0 || k >= int(g.scale[2]) || k >= int(t3.size())) continue;
        const float* c0 = t3[size_t(k)].c0; const float* c1 = t3[size_t(k)].c1;
        const unsigned bits = unsigned(c1[3]);
        if ((bits & kOsdGpuData) == 0u) continue;
        const bool ah = (bits & kOsdGpuHeldAmber) != 0u, ac = (bits & kOsdGpuAmber) != 0u;
        const float x0 = g.a[0] + float(k), xs = x0 + c1[0], hw = g.style[0] * 0.5f;
        float yS = 0.0f, yE = 0.0f; OsdGraphSegY(g, t3, k, yS, yE);
        const float cvS = OsdCapCov(px, py, x0, yS, x0 + 1.0f, yE, hw);
        if (ah || ac) covA = std::max(covA, cvS); else covW = std::max(covW, cvS);
        if (ac && (bits & kOsdGpuTwo) != 0u) {
            const float ylo = OsdGraphY(g, std::max(std::max(c0[0], c0[2]), c0[3])), yhi = OsdGraphY(g, std::min(std::min(c0[0], c0[1]), c0[3]));
            covA = std::max(covA, OsdSegCov(px, py, xs, ylo, xs, yhi, hw));
        }
        // P898: a spike (amber) column is SOLID: amber from its line down to the floor, + half the line width (no notch at the foot)
        // P901: the floor is the column's latched run floor (t3 c2.x = the run's start level, data): no column walk, no fallback
        if ((ah || ac) && d == 0) {
            const float yb = OsdGraphY(g, t3[size_t(k)].c2[0]);
            const float yf = yS + (yE - yS) * OsdSat(px - x0);
            covA = std::max(covA, OsdSat(py + 0.5f - yf) * OsdSat(yb + hw + 0.5f - py));
        }
    }
    return covW;
}
// G3 (layout A): mirror of the shader's OsdGraphSecX / OsdGraphSecGR / OsdGraphDrawSec (same names, same statement order): the 90 s fps line
// (style[3] = 1), t3 element j = { fps clamped to the top, red, 0, 0 }, newest second at the right; green capsules between neighbouring
// seconds, red full-height tick at a red second; coverage kept apart, red over green (signal domain)
inline float OsdGraphSecX(const OsdGraphGeom& g, int j) { return g.a[0] + (float(j) + kOsdSecs - g.scale[2] + 0.5f) * (g.a[2] - g.a[0]) / kOsdSecs; }
inline float OsdGraphSecGR(const OsdGraphGeom& g, OsdGraphCols t3, float px, float py, float& covR)
{
    covR = 0.0f; float covG = 0.0f;
    const float hw = g.style[0] * 0.5f, dx = (g.a[2] - g.a[0]) / kOsdSecs;
    const int n = std::min(int(g.scale[2]), int(t3.size())), i = int(std::floor((px - g.a[0]) / dx)) - int(kOsdSecs) + int(g.scale[2]);
    for (int d = -1; d <= 1; ++d) {
        const int j = i + d;
        if (j < 0 || j >= n) continue;
        const int k = std::min(j + 1, n - 1);
        const float* c0 = t3[size_t(j)].c0;
        const float x = OsdGraphSecX(g, j), y = OsdGraphY(g, c0[0]);
        covG = std::max(covG, OsdCapCov(px, py, x, y, OsdGraphSecX(g, k), OsdGraphY(g, t3[size_t(k)].c0[0]), hw));
        if (c0[1] > 0.5f) covR = std::max(covR, OsdSegCov(px, py, x, OsdGraphY(g, g.scale[0]), x, OsdGraphY(g, 0.0f), hw));
    }
    return covG;
}
// G10: scale[1] = 1 -> the solid 0 baseline under the line (Dim 85 %, 1 px x scale, snapped, masked by 2 x the line / tick); weight 0 when off
// rgb: the same pixel over n pictures, three channels each (the graph is worked out once)
inline void OsdGraphDrawSec(const OsdGraphGeom& g, OsdGraphCols t3, float px, float py, float* rgb, const float kG[3], const float kR[3], const float kD[3], int n = 1)
{
    float covR = 0.0f; const float covG = OsdGraphSecGR(g, t3, px, py, covR);
    const float tw = std::max(1.0f, std::round(g.style[2])), yb = std::floor(OsdGraphY(g, 0.0f)) + 0.5f;
    const float cb = (g.scale[1] > 0.5f ? 1.0f : 0.0f) * OsdSat(OsdSat(tw * 0.5f + 0.5f - std::fabs(py - yb)) - 2.0f * std::max(covG, covR)) * kOsdDash;
    OsdInked(rgb, n, kD, cb); OsdInked(rgb, n, kG, covG); OsdInked(rgb, n, kR, covR);
}
// G4 (layout C): mirror of the shader's OsdGraphFrmLo / OsdGraphDrawFrm (same names, same statement order): the per-frame frame-time line
// (style[3] = 2), t3 element j = { ms clamped to the top, x px, 0, 0 } oldest first. Binary search (11 steps) for the first point with
// x >= px - (hw + 1), then capsules (j - 1, j) while x(j - 1) <= px + hw + 1 (at most 64); amber when the larger end > 1.5 x target,
// else green; dashed guides at target and 2x (Dim 85 %, 4 on / 4 off x px scale, snapped, masked by 2 x the line) under the line.
inline int OsdGraphFrmLo(OsdGraphCols t3, int n, float xl)
{
    int lo = 0, hi = n;
    for (int s = 0; s < kOsdSearch; ++s) {
        if (lo < hi) { const int m = (lo + hi) / 2; if (t3[size_t(m)].c0[1] < xl) lo = m + 1; else hi = m; }
    }
    return lo;
}
inline void OsdGraphDrawFrm(const OsdGraphGeom& g, OsdGraphCols t3, float px, float py, float* rgb, const float kG[3], const float kA[3], const float kD[3], int pixels = 1)
{
    const int n = std::min(int(g.scale[2]), int(t3.size()));
    const float hw = g.style[0] * 0.5f, r = hw + 1.0f, am = kOsdLate * g.scale[1], s = g.style[2], tw = std::max(1.0f, std::round(s));
    const int lo = OsdGraphFrmLo(t3, n, px - r);
    float covG = 0.0f, covA = 0.0f;
    for (int j = std::max(lo, 1), d = 0; d < kOsdNear && j < n && t3[size_t(j - 1)].c0[1] <= px + r; ++d, ++j) {
        const float* p = t3[size_t(j - 1)].c0; const float* q = t3[size_t(j)].c0;
        const float c = OsdCapCov(px, py, p[1], OsdGraphY(g, p[0]), q[1], OsdGraphY(g, q[0]), hw);
        if (std::max(p[0], q[0]) > am) covA = std::max(covA, c); else covG = std::max(covG, c);
    }
    for (int m = 1; m <= 2; ++m) {
        const float yt = std::floor(OsdGraphY(g, float(m) * g.scale[1])) + 0.5f;
        const float ct = (std::fmod(px - g.a[0], 8.0f * s) < 4.0f * s ? 1.0f : 0.0f) * OsdSat(OsdSat(tw * 0.5f + 0.5f - std::fabs(py - yt)) - 2.0f * std::max(covG, covA)) * kOsdDash;
        OsdInked(rgb, pixels, kD, ct);
    }
    OsdInked(rgb, pixels, kG, covG); OsdInked(rgb, pixels, kA, covA);
}
inline float OsdGraphLine(const OsdGraphGeom& g, OsdGraphCols t3, float px, float py, bool& amber)
{
    float covA = 0.0f; const float covW = OsdGraphLineWA(g, t3, px, py, covA);
    amber = covA > 0.0f && covA >= covW;
    return std::max(covW, covA);
}
// P905: the shader's PqOetf / PqEotf (its literal constants), per channel
inline float OsdPqOetfF(float y) { const float p = std::pow(std::max(y, 0.0f), kOsdPqM1); return std::pow((kOsdPqC1 + kOsdPqC2 * p) / (1.0f + kOsdPqC3 * p), kOsdPqM2); }
inline float OsdPqEotfF(float e) { const float p = std::pow(OsdSat(e), 1.0f / kOsdPqM2); return std::pow(std::max(p - kOsdPqC1, 0.0f) / (kOsdPqC2 - kOsdPqC3 * p), 1.0f / kOsdPqM1); }
// P886: fill = vertical gradient, 3 % linear x r^2 (r = 1 just under the line .. 0 at A's bottom; 3 % squared chosen by viewing the
// bright + dark stills: linear 3 % read as a slab on the dark still, squared 5 % heavier); target on the line's own y (unsnapped),
// masked by 2 x the line's coverage (no ragged edge where the line lies on it); 2x / 3x skipped within 2 px x scale of the top.
// P888: r = (A.bottom - y) / (A.bottom - y of the target, else of half the top) = ONE reference for every column (P886 used the
// column's own line, so a spike column's fill was ~1/4 of its neighbours' = a darker stripe), clipped below the column's own line;
// the fill is always the text colour (an amber-tinted spike column still read as a faint brown stripe on the dark still).
// P884: one graph pixel, mirror of the shader's OsdGraphDraw and OsdGraphDrawPq (same statement order). Layers: faint 2x / 3x target
// lines (Dim, 30 %, only strictly inside the scale), then in LINEAR light the fill under the line and the band min..max of a dense
// column (30 %, area coverage = 0.5 px soft edges), then the dashed target (Dim, 85 %, 4 on / 4 off x the px scale, anchored at A's
// left), then the line; all but fill and band blend in the signal. Target / 2x / 3x: OsdGraphY snapped to a pixel centre (<= 0.5 px
// from the line's y, so a 1 px line stays crisp). inks = the palette's 8 entries in the ink's signal and the caller's channel order.
inline void OsdGraphDraw(const OsdGraphGeom& g, OsdGraphCols t3, const float inks[][3], float px, float py, float* rgb, OsdInk ink = OsdInk::Srgb, int n = 1)
{
    if (g.style[3] > 1.0f) { OsdGraphDrawFrm(g, t3, px, py, rgb, inks[6], inks[2], inks[1], n); return; }   // G4: mode 2 (Line / Warn / Dim)
    if (g.style[3] > 0.5f) { OsdGraphDrawSec(g, t3, px, py, rgb, inks[6], inks[7], inks[1], n); return; }   // G3: mode 1 (Line / Mark / Dim)
    const int i = int(std::floor(px - g.a[0]));
    if (i < 0 || i >= int(g.scale[2]) || i >= int(t3.size())) return;
    const float* c0 = t3[size_t(i)].c0; const float* c1 = t3[size_t(i)].c1;
    const unsigned bits = unsigned(c1[3]);
    const float s = g.style[2], tw = std::max(1.0f, std::round(s));
    float covA = 0.0f; const float covW = OsdGraphLineWA(g, t3, px, py, covA);
    if ((bits & kOsdGpuData) != 0u) {
        for (int m = 2; m <= kOsdGuides; ++m) {
            const float ym = std::floor(OsdGraphY(g, float(m) * c1[1])) + 0.5f;
            if (ym - OsdGraphY(g, g.scale[0]) < 2.0f * s) continue;
            const float cm = OsdSat(tw * 0.5f + 0.5f - std::fabs(py - ym)) * kOsdFaint;
            OsdInked(rgb, n, inks[1], cm);
        }
        const bool ac = (bits & kOsdGpuAmber) != 0u;
        float yS = 0.0f, yE = 0.0f; OsdGraphSegY(g, t3, i, yS, yE);
        const float yf = yS + (yE - yS) * OsdSat(px - g.a[0] - float(i)), yr = OsdGraphY(g, c1[1] > 0.0f ? c1[1] : 0.5f * g.scale[0]);
        const float rf = OsdSat((g.a[3] - py) / std::max(g.a[3] - yr, 1.0f));
        const float cf = OsdSat(py + 0.5f - yf) * rf * rf * kOsdFill;
        const int bc = ac ? 2 : 0;
        const float cb = (bits & kOsdGpuTwo) != 0u ? OsdSat(std::min(py + 0.5f, OsdGraphY(g, c0[1])) - std::max(py - 0.5f, OsdGraphY(g, c0[2]))) * kOsdBand : 0.0f;
        auto light = [ink](float v) { return ink == OsdInk::Pq ? OsdPqEotfF(v) : std::pow(OsdSat(v), kOsdGamma); };
        if (cf + cb > 0.0f)
            for (int k = 0; k < kOsdRgb * n; ++k) {
                float lin = light(rgb[k]);
                lin = lin + (light(inks[0][k % kOsdRgb]) - lin) * cf;
                lin = lin + (light(inks[bc][k % kOsdRgb]) - lin) * cb;
                rgb[k] = ink == OsdInk::Pq ? OsdPqOetfF(lin) : std::pow(lin, 1.0f / kOsdGamma);
            }
        const float yt = OsdGraphY(g, c1[1]);
        const float ct = (std::fmod(px - g.a[0], 8.0f * s) < 4.0f * s ? 1.0f : 0.0f) * OsdSat(OsdSat(tw * 0.5f + 0.5f - std::fabs(py - yt)) - 2.0f * std::max(covW, covA)) * kOsdDash;
        OsdInked(rgb, n, inks[1], ct);
    }
    OsdInked(rgb, n, inks[0], covW); OsdInked(rgb, n, inks[2], covA);
}
// where in a column of pixels a graph's line or ticks can reach: rows outside have the guides at most. false = not known for this graph: every row
inline bool OsdGraphReach(const OsdGraphGeom& g, OsdGraphCols t3, float px, float& y0, float& y1)
{
    const float r = g.style[0] * 0.5f + 1.0f; y0 = 1e9f; y1 = -1e9f;
    auto take = [&](float v) { const float y = OsdGraphY(g, v); y0 = std::min(y0, y - r); y1 = std::max(y1, y + r); };
    const int n = std::min(int(g.scale[2]), int(t3.size()));
    if (g.style[3] > 1.0f) {
        for (int j = std::max(OsdGraphFrmLo(t3, n, px - r), 1), d = 0; d < kOsdNear && j < n && t3[size_t(j - 1)].c0[1] <= px + r; ++d, ++j) { take(t3[size_t(j - 1)].c0[0]); take(t3[size_t(j)].c0[0]); }
        return true;
    }
    if (g.style[3] <= 0.5f) return false;
    const int i = int(std::floor((px - g.a[0]) / ((g.a[2] - g.a[0]) / kOsdSecs))) - int(kOsdSecs) + int(g.scale[2]);
    for (int j = std::max(i - 1, 0); j <= i + 1 && j < n; ++j) {
        take(t3[size_t(j)].c0[0]); take(t3[size_t(std::min(j + 1, n - 1))].c0[0]);
        if (t3[size_t(j)].c0[1] > 0.5f) { take(g.scale[0]); take(0.0f); }
    }
    return true;
}
// whether a guide of a graph can touch a row of pixels (the dashed target and its double; the 0 line)
inline bool OsdGraphGuide(const OsdGraphGeom& g, float py)
{
    const float reach = std::max(1.0f, std::round(g.style[2])) * 0.5f + 0.5f;
    auto at = [&](float v) { return std::fabs(py - (std::floor(OsdGraphY(g, v)) + 0.5f)) < reach; };
    return g.style[3] > 1.0f ? at(g.scale[1]) || at(2.0f * g.scale[1]) : at(0.0f);
}

// ---- one pixel of the box
// the palette as signal values (R, G, B). Pq: the colour / the text white -> gamma 2.2 light at 203 cd/m2 -> BT.2020 -> PQ, as OsdApply
struct OsdInks { float c[int(OsdCol::Count)][3] = {}; };
inline OsdInks OsdInksOf(OsdInk ink)
{
    constexpr float m[3][3] = { { 0.6274f, 0.3293f, 0.0433f }, { 0.0691f, 0.9195f, 0.0114f }, { 0.0164f, 0.0880f, 0.8956f } };
    OsdInks o;
    for (int c = 0; c < int(OsdCol::Count); ++c) {
        float l[3]; for (int k = 0; k < kOsdRgb; ++k) l[k] = std::pow(OsdSat(kOsdPalette[c][k] / kOsdPalette[0][k]), kOsdGamma);
        for (int k = 0; k < kOsdRgb; ++k) o.c[c][k] = ink == OsdInk::Pq ? OsdPqOetfF((m[k][0] * l[0] + m[k][1] * l[1] + m[k][2] * l[2]) * kOsdWhiteNits / kOsdPqNits) : kOsdPalette[c][k];
    }
    return o;
}
// What the box has at a pixel centre: nothing (outside the rounded box), a letter's coverage in a colour (0 = bare panel), or a pixel of graph 1 / 2.
struct OsdAt { enum What { Outside, Text, Graph1, Graph2 } what = Outside; float cov = 0.0f; int col = 0, run = -1; };
// hint: where in a row the last letter was found (the letters of a run stand left to right); 0 at the start of a row of pixels
inline OsdAt OsdAtPixel(const OsdLayout& lo, const OsdGraphs& g, const OsdLetters& ls, float px, float py, int& hint)
{
    OsdAt o;
    if (!OsdInRoundedBox(lo.box, lo.style[2], px, py)) return o;   // P871
    auto in = [&](const OsdGraphGeom& q) { return q.scale[3] > 0.5f && px >= q.a[0] && px < q.a[2] && py >= q.a[1] && py < q.a[3]; };
    if (in(g.one) || in(g.two)) { o.what = in(g.one) ? OsdAt::Graph1 : OsdAt::Graph2; return o; }   // the text path never sees graph pixels
    o.what = OsdAt::Text;
    // G6: label runs: of the runs whose cell holds the pixel the one whose cell centre is nearest in y wins; none = the text rows
    const float cellH = float(ls.cellH), cellPx = cellH * lo.text[2]; float rd = 1e9f;
    for (int r = 0; r < int(lo.runs.size()) && r < kOsdLabelRuns; ++r) {
        const OsdLayout::Run& ru = lo.runs[size_t(r)];
        const float dy = std::fabs(py - ru.y - 0.5f * cellPx);
        if (ru.right > ru.x && px >= ru.x && px < ru.right && py >= ru.y && py < ru.y + cellPx && dy < rd) { rd = dy; o.run = r; }
    }
    float lx = (px - lo.text[0]) / lo.text[2], ly = (py - lo.text[1]) / lo.text[2]; int first = 0, count = 0;
    if (o.run >= 0) {
        const OsdLayout::Run& ru = lo.runs[size_t(o.run)];
        lx = (px - ru.x) / lo.text[2]; ly = (py - ru.y) / lo.text[2]; first = ru.first; count = ru.count;
    } else {
        int row = 0;
        if (lx < 0.0f || !OsdRowAt(ly, lo.style[0], lo.style[1], cellH, row, ly) || size_t(row) >= lo.lines.size()) return o;   // P871: the pitch split
        first = lo.lines[size_t(row)].first; count = lo.lines[size_t(row)].second;
    }
    for (int i = hint > first && hint < first + count && lo.glyphs[size_t(hint)].x <= lx ? hint : first; i < first + count; ++i) {
        const OsdGlyphPos& gp = lo.glyphs[size_t(i)];
        const float* c = ls.glyph[std::min(gp.glyph & 255, kOsdAtlasGlyphs - 1)];   // P864: glyph + 256 x colour
        if (lx >= gp.x && lx < gp.x + c[1]) { hint = i; o.cov = ls.At(c[0] + lx - gp.x, ly); o.col = std::min(gp.glyph >> 8, int(OsdCol::Count) - 1); break; }
    }
    return o;
}
// the box over one panelled pixel (rgb, signal values), as the rest of OsdApply
inline void OsdOverPanel(const OsdAt& at, const OsdGraphs& g, const OsdInks& inks, OsdInk ink, float px, float py, float* rgb)
{
    if (at.what == OsdAt::Text) OsdInked(rgb, 1, inks.c[at.col], at.cov);
    else if (at.what != OsdAt::Outside) OsdGraphDraw(at.what == OsdAt::Graph1 ? g.one : g.two, at.what == OsdAt::Graph1 ? g.First() : g.Second(), inks.c, px, py, rgb, ink);
}

// ---- the canvas
// Every pixel is drawn over the panel of a black and of a white picture; the two say colour and transparency, so the one drawing above
// serves letters and graphs. Exact for all that blends in the signal; the graph's fill and band blend in light: exact on the black and
// the white picture (but for one alpha for three channels), a little brighter than the shader between them.
struct OsdTwo {   // the same pixel over both panels -> the canvas' four bytes
    float white; bool baked;   // a white picture's panel
    explicit OsdTwo(OsdPanel p) : white(1.0f - p.black), baked(p.baked) {}
    void Bare(float q[6]) const { for (int k = 0; k < kOsdRgb; ++k) { q[k] = 0.0f; q[kOsdRgb + k] = white; } }
    void Put(const float q[6], uint8_t* o) const
    {
        const float *b = q, *w = q + kOsdRgb;
        const float through = OsdSat((w[0] - b[0] + w[1] - b[1] + w[2] - b[2]) / (float(kOsdRgb) * white));   // what is left of the panel
        const float a = std::max({ 1.0f - through * (baked ? white : 1.0f), b[0], b[1], b[2] });
        for (int k = 0; k < kOsdRgb; ++k) o[k] = uint8_t(OsdSat(b[2 - k]) * 255.0f + 0.5f);
        o[3] = uint8_t(OsdSat(a) * 255.0f + 0.5f);
    }
};
// One line of letters or one label, worked out across once for all its rows of pixels: which of the strip's columns lie under a pixel.
struct OsdAcross {
    struct Cell { int x, u0, u1; float f; int col; };   // x on the canvas, the two columns of the strip and the share of the second, the ink
    std::vector<Cell> cells;
    OsdAcross(const OsdLayout& lo, const OsdLetters& ls, int first, int count, float x0, int canvasX, int left, int right)
    {
        cells.reserve(size_t(std::max(0, right - left)));
        int x = left;
        for (int i = first; i < first + count; ++i) {   // the letters stand left to right; where two meet, the first has the pixel
            const OsdGlyphPos& gp = lo.glyphs[size_t(i)]; const float* c = ls.glyph[std::min(gp.glyph & 255, kOsdAtlasGlyphs - 1)];   // P864: glyph + 256 x colour
            auto at = [&](int p) { return (float(canvasX + p) + 0.5f - x0) / lo.text[2]; };
            while (x < right && at(x) < gp.x) ++x;
            for (float lx; x < right && (lx = at(x)) < gp.x + c[1]; ++x) {
                const float u = c[0] + lx - gp.x - 0.5f; const int n = int(std::floor(u));
                cells.push_back({ x, std::clamp(n, 0, ls.width - 1), std::clamp(n + 1, 0, ls.width - 1), u - std::floor(u), std::min(gp.glyph >> 8, int(OsdCol::Count) - 1) });
            }
        }
    }
};
// The box, or of it the rows of pixels from `top` to `bottom` (a box painted in parts: the text, and the graphs under it).
inline void OsdPaint(OsdCanvas& c, const OsdLayout& lo, const OsdGraphs& g, const OsdLetters& ls, OsdInk ink, OsdPanel panel, unsigned outW, unsigned outH, int top = 0, int bottom = INT_MAX)
{
    c = {};
    if (lo.lines.empty()) return;
    const int x0 = std::max(0, int(lo.box[0])), y0 = std::max({ 0, int(lo.box[1]), top });
    const int w = std::min(int(outW), int(std::ceil(lo.box[2]))) - x0, h = std::min({ int(outH), int(std::ceil(lo.box[3])), bottom }) - y0;
    if (w <= 0 || h <= 0) return;
    c.x = x0; c.y = y0; c.w = w; c.h = h; c.bgra.assign(size_t(w) * size_t(h) * 4, 0);
    const OsdInks inks = OsdInksOf(ink); const OsdTwo two(panel);
    float q[6]; uint8_t bare[4]; two.Bare(q); two.Put(q, bare);
    std::vector<uint8_t> panelRow(size_t(w) * 4); for (int x = 0; x < w; ++x) std::memcpy(&panelRow[size_t(x) * 4], bare, 4);
    auto px = [&](int x) { return float(x0 + x) + 0.5f; };
    auto empty = [&](uint8_t* row, int from, int to) { if (to > from) std::memcpy(row + size_t(from) * 4, panelRow.data(), size_t(to - from) * 4); };
    float cov = -1.0f; int col = -1; uint8_t inked[4] = {};   // letters repeat the same few values: the last one is kept
    auto letters = [&](uint8_t* row, const OsdAcross& a, float ly, int from, int to) {
        const float v = ly - 0.5f, f = v - std::floor(v); const int n = int(std::floor(v));
        const uint8_t* up = &ls.cov[size_t(std::clamp(n, 0, ls.cellH - 1)) * size_t(ls.width)]; const uint8_t* down = &ls.cov[size_t(std::clamp(n + 1, 0, ls.cellH - 1)) * size_t(ls.width)];
        for (const OsdAcross::Cell& e : a.cells) {
            if (!(up[e.u0] | up[e.u1] | down[e.u0] | down[e.u1]) || e.x < from || e.x >= to) continue;
            const float m = ((up[e.u0] / 255.0f) * (1 - e.f) + (up[e.u1] / 255.0f) * e.f) * (1 - f) + ((down[e.u0] / 255.0f) * (1 - e.f) + (down[e.u1] / 255.0f) * e.f) * f;
            if (m != cov || e.col != col) { cov = m; col = e.col; two.Bare(q); OsdInked(q, 2, inks.c[col], cov); two.Put(q, inked); }
            std::memcpy(row + size_t(e.x) * 4, inked, 4);
        }
    };
    const float cellH = float(ls.cellH), cellPx = cellH * lo.text[2];
    std::vector<OsdAcross> lines, runs;
    for (const auto& [first, count] : lo.lines) lines.emplace_back(lo, ls, first, count, lo.text[0], x0, 0, w);
    const int nRuns = std::min(int(lo.runs.size()), kOsdLabelRuns);
    auto from = [&](float edge) { int x = std::max(0, int(std::floor(edge)) - x0 - 1); while (x < w && px(x) < edge) ++x; return x; };   // the first pixel whose centre is not left of it
    for (int r = 0; r < nRuns; ++r) { const OsdLayout::Run& ru = lo.runs[size_t(r)]; runs.emplace_back(lo, ls, ru.first, ru.count, ru.x, x0, from(ru.x), from(ru.right)); }
    struct Graph { const OsdGraphGeom* g; OsdGraphCols t3; int left, right; std::vector<float> y0, y1; bool every; };   // the rows its line reaches, per column
    std::vector<Graph> graphs;   // the first graph last: where both lie it has the pixel
    for (const OsdGraphGeom* one : { &g.two, &g.one }) {
        if (one->scale[3] <= 0.5f) continue;
        Graph a{ one, one == &g.one ? g.First() : g.Second(), from(one->a[0]), from(one->a[2]), {}, {}, false };
        for (int x = a.left; x < a.right; ++x) { float up = 0, down = 0; a.every = !OsdGraphReach(*one, a.t3, px(x), up, down) || a.every; a.y0.push_back(up); a.y1.push_back(down); }
        graphs.push_back(std::move(a));
    }
    for (int y = 0; y < h; ++y) {
        uint8_t* row = &c.bgra[size_t(y) * size_t(w) * 4]; const float py = float(y0 + y) + 0.5f;
        int l = 0, r = w;   // the rounded box is convex: a row of it is one stretch
        while (l < r && !OsdInRoundedBox(lo.box, lo.style[2], px(l), py)) ++l;
        while (r > l && !OsdInRoundedBox(lo.box, lo.style[2], px(r - 1), py)) --r;
        if (l >= r) continue;
        empty(row, l, r);
        int line = 0; float ly = (py - lo.text[1]) / lo.text[2];
        if (OsdRowAt(ly, lo.style[0], lo.style[1], cellH, line, ly) && size_t(line) < lo.lines.size()) letters(row, lines[size_t(line)], ly, l, r);   // P871: the pitch split
        // G6: of the labels whose cell holds a pixel the one whose middle is nearest wins (of two as near the first): painted last
        int on[kOsdLabelRuns], n = 0;
        for (int i = 0; i < nRuns; ++i) if (py >= lo.runs[size_t(i)].y && py < lo.runs[size_t(i)].y + cellPx) on[n++] = i;
        auto off = [&](int i) { return std::fabs(py - lo.runs[size_t(i)].y - 0.5f * cellPx); };
        std::sort(on, on + n, [&](int i, int j) { return off(i) != off(j) ? off(i) > off(j) : i > j; });
        for (int i = 0; i < n; ++i) {
            const OsdLayout::Run& ru = lo.runs[size_t(on[i])];
            empty(row, std::max(l, from(ru.x)), std::min(r, from(ru.right))); letters(row, runs[size_t(on[i])], (py - ru.y) / lo.text[2], l, r);
        }
        for (const Graph& a : graphs) {
            if (py < a.g->a[1] || py >= a.g->a[3]) continue;
            empty(row, std::max(l, a.left), std::min(r, a.right));
            const bool guide = a.every || OsdGraphGuide(*a.g, py);
            for (int x = std::max(l, a.left); x < std::min(r, a.right); ++x) {
                if (!guide && (py < a.y0[size_t(x - a.left)] || py > a.y1[size_t(x - a.left)])) continue;
                two.Bare(q); OsdGraphDraw(*a.g, a.t3, inks.c, px(x), py, q, ink, 2); two.Put(q, row + size_t(x) * 4);
            }
        }
    }
}
// a canvas with only a share of its strength left
inline void OsdFade(OsdCanvas& c, float share) { for (uint8_t& b : c.bgra) b = uint8_t(float(b) * share + 0.5f); }
// a canvas for a blender that multiplies by the strength itself (VLC's): R G B A, the colours at full strength, rows `stride` bytes apart.
// Multiplied again and rounded they are the canvas's bytes
inline void OsdStraight(const OsdCanvas& c, uint8_t* to, ptrdiff_t stride)
{
    for (int y = 0; y < c.h; ++y) {
        const uint8_t* from = c.bgra.data() + size_t(y) * size_t(c.w) * 4; uint8_t* out = to + y * stride;
        for (int x = 0; x < c.w; ++x, from += 4, out += 4) {
            const int a = from[3];
            for (int i = 0; i < kOsdRgb; ++i) out[i] = a ? uint8_t(std::min(255, (from[2 - i] * 255 + a / 2) / a)) : uint8_t(0);
            out[3] = uint8_t(a);
        }
    }
}
// Paints only when something changed: true = the canvas is new, false = it stands as it was. Everything OsdPaint reads is the key, bytes
// against bytes; nothing to show (no lines) is a canvas of w = 0. One object per box, one thread at a time.
struct OsdPainter {
    OsdCanvas canvas;
    bool Paint(const OsdLayout& lo, const OsdGraphs& g, const OsdLetters& ls, OsdInk ink, OsdPanel panel, unsigned outW, unsigned outH, int top = 0, int bottom = INT_MAX)
    {
        std::vector<uint8_t> now; now.reserve(key_.size());
        auto add = [&](const void* p, size_t n) { const uint8_t* b = static_cast<const uint8_t*>(p); now.insert(now.end(), b, b + n); };
        auto all = [&](const auto& v) { const size_t n = v.size(); add(&n, sizeof n); if (n) add(v.data(), n * sizeof(v[0])); };
        const float f[] = { float(int(ink)), panel.black, panel.baked ? 1.0f : 0.0f, float(outW), float(outH), float(top), float(bottom), float(ls.width), float(ls.cellH) };
        add(f, sizeof f); add(lo.box, sizeof lo.box); add(lo.text, sizeof lo.text); add(lo.style, sizeof lo.style);
        all(lo.lines); all(lo.glyphs); all(lo.runs); add(&g.one, sizeof g.one); add(&g.two, sizeof g.two); all(g.cols); add(ls.glyph, sizeof ls.glyph);
        if (now == key_) return false;
        key_ = std::move(now);
        OsdPaint(canvas, lo, g, ls, ink, panel, outW, outH, top, bottom);
        return true;
    }
private:
    std::vector<uint8_t> key_;
};

}   // namespace pm
