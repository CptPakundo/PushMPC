// pushmpc.Enhance, backend "nvidia" on Linux: the scene-cut guard without the card's help, for a build that has no GPU
// guard (nvl_gpuguard.h). A CPU port of the pair test Windows ran before its scene score had likeness (PushFPS
// VfgShotChange.hlsl + PushMPC's patch, and its thresholds). The source planes are on the CPU here anyway, so the guard samples them directly: 64 x 36
// luma samples per frame (microseconds), no GPU pass, no readback, and the decision is known before VFG runs (a cut pair
// skips VFG entirely and shows the pair's first real frame A held, as on Windows).
//
// Its rules: PushFPS's fixed rules and flash veto; the adaptive rule (mean-removed SAD against a running baseline with
// attack / release, plus the 16-bin histogram), the dark rule (contrast-normalised, stretched 16-bin histograms), the
// spike rule (against the last moving pair; a cut is no reference once its shot has stood still), held pairs (animation on
// twos: no baseline update), and the active picture area (letterbox / pillarbox bars from per-column / per-row maxima over
// the first frames). The GPU guard replaced the adaptive, dark and spike rule by its scene score, which needs the frames as pictures (the zoom
// fit, likeness, chroma, edges); this one has 64 x 36 samples of light and runs where that guard was not built or
// did not start, and with PUSHMPC_CUT_GUARD=cpu. Not here either: the bar-change cut and per-frame bar tracking.
// Pure C++: nvl_test.cpp checks it on synthetic frames.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include "../../logic/picture/cut.h"

namespace pmvs::nvl {

struct CutParams {
    // PushFPS SceneCadenceAnalyzer::Config
    float cutSad = 0.3f, cutHistogram = 0.5f, replacementSad = 0.08f, replacementHistogram = 0.9f, flashSad = 0.5f, flashHistogram = 0.1f;
    // PushMpcCutGuard::Params
    float adaptiveMin = 0.08f, adaptiveRatio = 5.0f, adaptiveHistogram16 = 0.15f, baselineAttack = 0.5f, baselineRelease = 0.1f;
    float darkMean = 0.25f, darkMin = 0.7f, darkRatio = 2.5f, darkHistogram = 0.32f;
    float spikeRatio = 3.0f, spikeMin = 0.09f, spikeHistogram = 0.27f, spikeHistogramRatio = 4.0f;
    float holdSad = 0.004f;
    int stillPairs = 6;   // so many held pairs in a row are a still shot, fewer a drawing shown several times (this guard's own: the GPU guard goes on after any one pair that is no cut)
    float barLuma = 0.10f; int barTaps = 3; int barFrames = 48;
    bool bars = true, dark = true, spike = true, adaptive = true;
};

// one frame's luma, sampled: the 64 x 36 grid of the active area and the bar profiles of the whole frame
using pm::cut::kGridN; using pm::cut::GuardLuma; using CutMeasures = pm::cut::Measures;
inline constexpr int kProfX = 128, kProfY = 72, kProfTaps = 32;

struct CutDecision { bool cut = false, compared = false, flash = false, hold = false, fixedRule = false, adaptiveRule = false, darkRule = false, spikeRule = false; CutMeasures m; };

class CutGuard {
public:
    CutParams p;
    // area in pixels [x0, x1) x [y0, y1) (the whole frame until bars are found)
    struct Rect { int x0 = 0, y0 = 0, x1 = 0, y1 = 0; };

    void Configure(int width, int height) { m_w = width; m_h = height; Reset(); m_framesSeen = 0; m_colMax.fill(0); m_rowMax.fill(0); m_area = { 0, 0, width, height }; m_barsFixed = false; }
    void Reset() { m_haveA = false; m_baseline = 0.02f; m_baselineN = 0.25f; m_ref = m_beforeCut = {}; m_refIsCut = false; m_still = 0; m_init = false; }
    const Rect& Area() const { return m_area; }
    uint64_t Cuts() const { return m_cuts; }
    uint64_t Pairs() const { return m_pairs; }

    // Push the next real frame (luma(x, y) -> 0..255 full-range 8-bit). contiguous=false: a seek or reset, never a cut.
    // Returns the decision for the pair (previous, this).
    template <class Luma> CutDecision Push(Luma&& luma, bool contiguous)
    {
        if (p.bars && !m_barsFixed) Bars(luma);
        const pm::cut::Grid g = pm::cut::GridOf(luma, m_area.x0, m_area.y0, m_area.x1, m_area.y1);
        CutDecision d;
        if (m_haveA && contiguous) d = Decide(m_a, g);
        else if (!contiguous) { m_ref = m_beforeCut = {}; m_refIsCut = false; m_still = 0; }
        m_a = g; m_haveA = true;
        if (d.compared) { ++m_pairs; if (d.cut) ++m_cuts; }
        return d;
    }

private:
    CutDecision Decide(const std::array<uint8_t, kGridN>& a, const std::array<uint8_t, kGridN>& b)
    {
        CutDecision d;
        d.compared = true;
        const CutMeasures m = pm::cut::Measure(a, b);
        d.m = m;
        d.flash = m.sad > p.flashSad && m.histogram < p.flashHistogram;
        d.fixedRule = (m.sad > p.cutSad && m.histogram > p.cutHistogram) || (m.sad > p.replacementSad && m.histogram > p.replacementHistogram);
        d.hold = m.sad < p.holdSad && m.mrSad < p.holdSad;
        if (!(m_baseline >= 0.f && m_baseline < 1.f)) m_baseline = 0.02f;
        if (!(m_baselineN >= 0.f && m_baselineN < 50.f)) m_baselineN = 0.25f;
        const float threshold = std::max(p.adaptiveMin, p.adaptiveRatio * m_baseline);
        d.adaptiveRule = p.adaptive && p.adaptiveMin > 0.f && m.mrSad > threshold && m.histogram16 > p.adaptiveHistogram16;
        const bool dark = p.dark && std::max(m.meanA, m.meanB) < p.darkMean * 255.f;
        d.darkRule = dark && m.mrSadN > std::max(p.darkMin, p.darkRatio * m_baselineN) && m.histogramN16 > p.darkHistogram;
        d.spikeRule = p.spike && m_ref.valid && m.mrSad > std::max(p.spikeMin, p.spikeRatio * m_ref.mrSad)
                   && (m.histogram16 > std::max(p.spikeHistogram, p.spikeHistogramRatio * m_ref.histogram16) || (dark && m.histogramN16 > p.darkHistogram));
        d.cut = !d.flash && !d.hold && (d.fixedRule || d.adaptiveRule || d.darkRule || d.spikeRule);
        // the spike rule's reference: the last pair that moved; a cut gives way to the one before it once the shot after it has stood still
        m_still = d.hold && !d.cut ? m_still + 1 : 0;
        if (!d.hold) {
            if (d.cut && !m_refIsCut) m_beforeCut = m_ref;
            m_ref = { m.mrSad, m.histogram16, true }; m_refIsCut = d.cut;
        } else if (m_refIsCut && m_still >= p.stillPairs) { m_ref = m_beforeCut; m_refIsCut = false; }
        if (!d.cut && !d.hold) {
            m_baseline += (m.mrSad > m_baseline ? p.baselineAttack : p.baselineRelease) * (m.mrSad - m_baseline);
            m_baselineN += (m.mrSadN > m_baselineN ? p.baselineAttack : p.baselineRelease) * (m.mrSadN - m_baselineN);
        }
        return d;
    }

    // per-column / per-row maxima of the first barFrames frames, then the bars once (near-black runs of about the same
    // width at opposite edges, at least half the frame left; a bin is bar when at most barTaps of its taps are brighter)
    template <class Luma> void Bars(Luma&& luma)
    {
        const int thr = int(p.barLuma * 255.f + 0.5f);
        for (int c = 0; c < kProfX; ++c) {
            const int x = int(((int64_t(c) * 2 + 1) * m_w) / (2 * kProfX));
            int bright = 0, mx = 0;
            for (int t = 0; t < kProfTaps; ++t) { const int v = int(luma(x, int(((int64_t(t) * 2 + 1) * m_h) / (2 * kProfTaps)))); mx = std::max(mx, v); bright += v > thr; }
            m_colMax[size_t(c)] = std::max(m_colMax[size_t(c)], bright > p.barTaps ? 255 : std::min(mx, thr));
        }
        for (int r = 0; r < kProfY; ++r) {
            const int y = int(((int64_t(r) * 2 + 1) * m_h) / (2 * kProfY));
            int bright = 0, mx = 0;
            for (int t = 0; t < kProfTaps; ++t) { const int v = int(luma(int(((int64_t(t) * 2 + 1) * m_w) / (2 * kProfTaps)), y)); mx = std::max(mx, v); bright += v > thr; }
            m_rowMax[size_t(r)] = std::max(m_rowMax[size_t(r)], bright > p.barTaps ? 255 : std::min(mx, thr));
        }
        if (++m_framesSeen < p.barFrames) return;
        m_barsFixed = true;
        auto run = [&](const auto& v, int n, bool fromEnd) { int k = 0; while (k < n && v[size_t(fromEnd ? n - 1 - k : k)] <= thr) ++k; return k; };
        int l = run(m_colMax, kProfX, false), r = run(m_colMax, kProfX, true), t = run(m_rowMax, kProfY, false), b = run(m_rowMax, kProfY, true);
        if (std::abs(l - r) > 2 || l + r >= kProfX / 2) l = r = 0;     // not a symmetric pillarbox
        if (std::abs(t - b) > 2 || t + b >= kProfY / 2) t = b = 0;     // not a symmetric letterbox
        // a bin partly in the picture counts as bar: keep a bin's margin inside the picture
        Rect a;
        a.x0 = ((l + (l ? 1 : 0)) * m_w) / kProfX; a.x1 = m_w - ((r + (r ? 1 : 0)) * m_w) / kProfX;
        a.y0 = ((t + (t ? 1 : 0)) * m_h) / kProfY; a.y1 = m_h - ((b + (b ? 1 : 0)) * m_h) / kProfY;
        if (a.x1 > a.x0 + m_w / 4 && a.y1 > a.y0 + m_h / 4) m_area = a;
    }

    int m_w = 0, m_h = 0, m_framesSeen = 0;
    bool m_barsFixed = false, m_haveA = false, m_refIsCut = false, m_init = false;
    struct Reference { float mrSad = 0, histogram16 = 0; bool valid = false; } m_ref, m_beforeCut;
    int m_still = 0;   // held pairs in a row
    std::array<uint8_t, kGridN> m_a{};
    std::array<int, kProfX> m_colMax{};
    std::array<int, kProfY> m_rowMax{};
    Rect m_area;
    float m_baseline = 0.02f, m_baselineN = 0.25f;
    uint64_t m_cuts = 0, m_pairs = 0;
};

} // namespace pmvs::nvl
