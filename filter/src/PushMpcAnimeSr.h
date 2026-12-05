#pragma once
// PushMPC Auto: the anime upscalers (pushcore srMethod PUSHCORE_SR_METHOD_PMML; PushCoreSettings.animeSrModel) as
// candidates next to RTX VSR / FSR / NIS for animation. ArtCNN (MIT), CuNNy (LGPL-3.0), AnimeSR v2 (Apache-2.0).
//
// Quality order: the offline check (pmml/scripts/anime_sr_quality.py, CPU, 14 clips x 3 frames, crops reduced 2x / 4x
// and upscaled again, luma PSNR and line-pixel PSNR against bicubic; 2026-11-26):
//   2x, clean 1080p anime: R8F64 +7.0 dB, C4F32 +5.3, C4F16 +4.7, CuNNy 8x32 +4.6, 4x16 +3.5, fast +2.3 (line pixels alike);
//   DVD anime: R8F64 +4.4, C4F32 +3.0, CuNNy 8x32 +2.8, C4F16 +2.7, 4x16 +2.0, fast +1.6;
//   4x, DVD anime: R8F64 twice +3.3, C4F32 twice +2.2, CuNNy 8x32 twice +1.9, AnimeSR v2 -2.0 (a restoration GAN: it
//   redraws, which a fidelity score cannot credit; the user's verdict pairs decide it);
//   the _DS (denoise + sharpen) variants cost 0.1-0.6 dB on clean sources: only for low-bitrate sources.
// The user's verdict (side-by-side pairs at the local test) may reorder kAnimeSrRank and set kAnimeSrBeforeDriverVsr
// (pushmpc/content_detect.h: one constant for every player).
//
// Cost: a prior per input megapixel on an RTX 5090-class card (calibrated on a published RealESRGAN-compact speed figure; DirectML /
// TensorRT-RTX FP16) times the card factor, plus the host round trip of this version (readback of the source picture,
// upload of the output); the running core's measurement (PushCoreStats.animeSrMs) replaces it per model on this card.
// Portable (no Windows types): the VapourSynth ml route uses it too.
// Fit: the upscaler may take at most kAnimeSrShare of a source frame's time (frame generation keeps the rest).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <string>

namespace pm {

struct AnimeSrModelInfo {
    const wchar_t* id;      // setting value (as pmml's model id)
    const wchar_t* label;
    int scale;
    double msPerMpx;        // prior: ms per input megapixel, RTX 5090 class
    bool dvdOnly;           // heavy: only on DVD-class sources (<= 576 lines)
    int variantOf;          // the DS / DN variants: the base model's index, else -1
};
constexpr int kAnimeSrModels = 11;   // PUSHCORE_ANIME_SR_COUNT, same order as PUSHCORE_ANIME_SR_*
inline const AnimeSrModelInfo& AnimeSrModel(int i) {
    static const AnimeSrModelInfo m[kAnimeSrModels] = {
        {L"artcnn-c4f16", L"ArtCNN C4F16", 2, 0.5, false, -1},
        {L"artcnn-c4f16-ds", L"ArtCNN C4F16 DS", 2, 0.5, false, 0},
        {L"artcnn-c4f16-dn", L"ArtCNN C4F16 DN", 2, 0.5, false, 0},
        {L"artcnn-c4f32", L"ArtCNN C4F32", 2, 1.5, false, -1},
        {L"artcnn-c4f32-ds", L"ArtCNN C4F32 DS", 2, 1.5, false, 3},
        {L"artcnn-c4f32-dn", L"ArtCNN C4F32 DN", 2, 1.5, false, 3},
        {L"artcnn-r8f64", L"ArtCNN R8F64", 2, 29.0, true, -1},
        {L"cunny-fast", L"CuNNy fast", 2, 0.3, false, -1},
        {L"cunny-4x16", L"CuNNy 4x16", 2, 0.5, false, -1},
        {L"cunny-8x32", L"CuNNy 8x32", 2, 2.5, false, -1},
        {L"animesr-v2", L"AnimeSR v2", 4, 25.0, true, -1},
    };
    return m[std::clamp(i, 0, kAnimeSrModels - 1)];
}
inline int AnimeSrModelIndex(const std::wstring& id) {
    for (int i = 0; i < kAnimeSrModels; ++i)
        if (std::equal(id.begin(), id.end(), AnimeSrModel(i).id, AnimeSrModel(i).id + std::wcslen(AnimeSrModel(i).id),
                       [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); })) return i;
    return -1;
}
// a note's number with one decimal (no <format>: the Kodi add-on builds this header on Debian bullseye's gcc 10 and for
// macOS 10.15 / 11, whose libc++ has no floating-point to_chars)
inline std::wstring AnimeSrMs(double v)
{
    wchar_t b[32];
    std::swprintf(b, sizeof(b) / sizeof(b[0]), L"%.1f", v);
    return b;
}
// best first (offline evidence above); the DS / DN variants are chosen from their base, never ranked themselves
constexpr int kAnimeSrRank[] = {6, 3, 0, 9, 8, 7, 10};
constexpr double kAnimeSrShare = 0.35;         // the most of a source frame's time the upscaler may take
constexpr double kAnimeSrTransferMsPerMpx = 0.35;   // host round trip per megapixel (source in + output out), PCIe 4/5
constexpr unsigned kDvdClassLines = 576;

// the cost of a model for a source of srcW x srcH upscaled to outW x outH: learned (ms per input Mpx on this card, < 0
// unknown; the graph's measured GPU stage time, which already holds what the graph pays: no transfer added) or the prior
// times the card factor plus the transfer
inline double AnimeSrCostMs(int model, unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double card, double learnedMsPerMpx)
{
    const double inMpx = double(srcW) * srcH / 1e6, outMpx = double(outW) * outH / 1e6;
    if (learnedMsPerMpx > 0) return learnedMsPerMpx * inMpx;
    return AnimeSrModel(model).msPerMpx * inMpx * card + kAnimeSrTransferMsPerMpx * (inMpx + outMpx);
}

// the learned value (ms per input Mpx) from the graph's GPU timestamps of the upscaler stage: p95 over at least 48 frames
// after the warm-up. GPU time, never the CPU wall time of the call: that one includes the time the graph thread sat
// blocked behind the frame generation batch (about 30 ms against 6.5 ms of GPU time, 1080p ArtCNN C4F32, 2026-12-05).
// < 0: too few samples or an implausible value (nothing is learned).
constexpr size_t kAnimeSrLearnMinSamples = 48;
inline double AnimeSrLearnFromGpu(double gpuP95Ms, size_t samples, unsigned srcW, unsigned srcH)
{
    const double inMpx = double(srcW) * srcH / 1e6;
    if (samples < kAnimeSrLearnMinSamples || inMpx <= 0 || !(gpuP95Ms > 0)) return -1.0;
    const double x = gpuP95Ms / inMpx;
    return x > 0.01 && x < 500 ? x : -1.0;
}

struct AnimeSrPick {
    int model = -1;          // AnimeSrModel index, -1 = none fits / not wanted
    double ms = 0;
    std::wstring note;
};

// Auto's anime upscaler for this source: the best-ranked candidate that is allowed at this source size and fits the
// share of the frame time. lowBitrate: the DS variant of an ArtCNN C model. forced >= 0: the user's model (kept even
// when over the share: the user asked for it; the note says so). learned[i]: ms per input Mpx on this card (< 0 unknown).
inline AnimeSrPick PickAnimeSr(unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, bool lowBitrate, double card, const double* learned, int forced)
{
    AnimeSrPick p;
    const double frameMs = 1000.0 / std::max(1.0, fps), budget = kAnimeSrShare * frameMs;
    const bool dvd = srcH <= kDvdClassLines;
    auto cost = [&](int i) { return AnimeSrCostMs(i, srcW, srcH, outW, outH, card, learned ? learned[i] : -1.0); };
    if (forced >= 0 && forced < kAnimeSrModels) {
        p.model = forced;
        p.ms = cost(forced);
        p.note = std::wstring(AnimeSrModel(forced).label) + L" (your choice; " + AnimeSrMs(p.ms) + L" ms a frame" + (p.ms > budget ? L", more than Auto would give it" : L"") + L")";
        return p;
    }
    std::wstring skipped;
    for (int i : kAnimeSrRank) {
        const auto& m = AnimeSrModel(i);
        if (m.dvdOnly && !dvd) continue;
        const double ms = cost(i);
        if (ms > budget) { skipped += (skipped.empty() ? L"" : L", ") + std::wstring(m.label) + L" " + AnimeSrMs(ms) + L" ms"; continue; }
        int use = i;
        if (lowBitrate && (i == 0 || i == 3)) use = i + 1;   // _DS: only when a caller passes lowBitrate (Auto never does: kAnimeUpscalerDsAuto)
        p.model = use;
        p.ms = cost(use);
        p.note = std::wstring(AnimeSrModel(use).label) + L" (" + AnimeSrMs(p.ms) + L" ms a frame of " + AnimeSrMs(budget) + L" allowed" +
                 (use != i ? L", low bitrate: denoise + sharpen" : L"") + (skipped.empty() ? std::wstring() : L"; too slow here: " + skipped) + L")";
        return p;
    }
    p.note = L"no anime upscaler fits (" + skipped + L")";
    return p;
}

// the lightest model allowed at this source size, whatever the share: Upscaler Anime pinned with no model inside the
// share (pinned values win), so the cheapest one runs and the note says it is over the budget. Ties: the better-ranked.
inline AnimeSrPick LightestAnimeSr(unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, bool lowBitrate, double card, const double* learned)
{
    AnimeSrPick p;
    const double budget = kAnimeSrShare * 1000.0 / std::max(1.0, fps);
    const bool dvd = srcH <= kDvdClassLines;
    auto cost = [&](int i) { return AnimeSrCostMs(i, srcW, srcH, outW, outH, card, learned ? learned[i] : -1.0); };
    for (int i : kAnimeSrRank) {
        if (AnimeSrModel(i).dvdOnly && !dvd) continue;
        const double ms = cost(i);
        if (p.model < 0 || ms < p.ms) { p.model = i; p.ms = ms; }
    }
    if (p.model < 0) { p.note = L"no anime upscaler at this source size"; return p; }
    const int base = p.model;
    if (lowBitrate && (base == 0 || base == 3)) { p.model = base + 1; p.ms = cost(p.model); }
    p.note = std::wstring(AnimeSrModel(p.model).label) + L" (over budget: " + AnimeSrMs(p.ms) + L" ms of " + AnimeSrMs(budget) + L" allowed" +
             (p.model != base ? L", low bitrate: denoise + sharpen" : L"") + L")";
    return p;
}

// P333b: the model Auto would run on the priors but skips because of its learned value (over the share now), or -1:
// SaveLearned lets that value's history expire after kSkipStaleSessions sessions, so the model is measured again
inline int AnimeSrSkippedByLearned(const AnimeSrPick& pick, unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, bool lowBitrate, double card, const double* learned)
{
    if (!learned) return -1;
    const AnimeSrPick pr = PickAnimeSr(srcW, srcH, outW, outH, fps, lowBitrate, card, nullptr, -1);
    return pr.model >= 0 && pr.model != pick.model && learned[pr.model] > 0 ? pr.model : -1;
}
// the whole-stage prior per input Mpx of a model on this card (its transfer at its own scale counted): the base of the
// one-session cap on a learned value (PushMpcLearned.h, P333b)
inline double AnimeSrPriorPerInMpx(int model, double card)
{
    const double s = double(AnimeSrModel(model).scale);
    return AnimeSrModel(model).msPerMpx * card + kAnimeSrTransferMsPerMpx * (1.0 + s * s);
}

// the one rule for every player: PickAnimeSr; with Upscaler Anime pinned (pinned values win) and no model inside the
// share, LightestAnimeSr (the cheapest runs, the note says it is over the budget). Auto (pinned false): PickAnimeSr as is
inline AnimeSrPick PickAnimeSrOrLightest(unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, bool lowBitrate, double card, const double* learned, int forced, bool pinned)
{
    AnimeSrPick p = PickAnimeSr(srcW, srcH, outW, outH, fps, lowBitrate, card, learned, forced);
    if (pinned && p.model < 0) p = LightestAnimeSr(srcW, srcH, outW, outH, fps, lowBitrate, card, learned);
    return p;
}

}  // namespace pm
