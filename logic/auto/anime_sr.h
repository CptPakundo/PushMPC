// logic/auto/anime_sr.h - the anime upscalers (pushcore srMethod PUSHCORE_SR_METHOD_PMML; PushCoreSettings.animeSrModel) as candidates
// next to RTX VSR / FSR / NIS for animation: ArtCNN (MIT), CuNNy (LGPL-3.0), AnimeSR v2 (Apache-2.0). Pure, plain C++17 without
// <format> (Kodi's and the VapourSynth ml route build it too). Costs: rows AnimeSr and AnimeSrTransfer of costs.h, until the running
// core's measurement (PushCoreStats.animeSrMs) replaces a model's on this card.
//
// Quality order: the offline check (pmml/scripts/anime_sr_quality.py, CPU, 14 clips x 3 frames, crops reduced 2x / 4x
// and upscaled again, luma PSNR against bicubic, line pixels alike; 2026-11-26):
//   2x, clean 1080p anime: R8F64 +7.0 dB, C4F32 +5.3, C4F16 +4.7, CuNNy 8x32 +4.6, 4x16 +3.5, fast +2.3;
//   DVD anime: R8F64 +4.4, C4F32 +3.0, CuNNy 8x32 +2.8, C4F16 +2.7, 4x16 +2.0, fast +1.6;
//   4x, DVD anime: R8F64 twice +3.3, C4F32 twice +2.2, CuNNy 8x32 twice +1.9, AnimeSR v2 -2.0 (a restoration GAN redraws,
//   which a fidelity score cannot credit);
//   the _DS (denoise + sharpen) variants cost 0.1-0.6 dB on clean sources: only for low-bitrate sources.
// The order is data: the "upscale.anime" rank row (schema/auto/types.json; a preset's own row wins). The user's verdict may set kAnimeSrBeforeDriverVsr (pushmpc/content_detect.h, every player).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>
#include "costs.h"
#include "policy.h"   // the rank row

namespace pm {

struct AnimeSrModelInfo {
    const wchar_t* id;      // setting value (as pmml's model id)
    const wchar_t* label;
    int scale;
    int variantOf;          // the DS / DN variants: the base model's index, else -1
};
constexpr int kAnimeSrModels = 11;   // PUSHCORE_ANIME_SR_COUNT, same order as PUSHCORE_ANIME_SR_*
inline const AnimeSrModelInfo& AnimeSrModel(int i) {
    static const AnimeSrModelInfo m[kAnimeSrModels] = {
        {L"artcnn-c4f16", L"ArtCNN C4F16", 2, -1},
        {L"artcnn-c4f16-ds", L"ArtCNN C4F16 DS", 2, 0},
        {L"artcnn-c4f16-dn", L"ArtCNN C4F16 DN", 2, 0},
        {L"artcnn-c4f32", L"ArtCNN C4F32", 2, -1},
        {L"artcnn-c4f32-ds", L"ArtCNN C4F32 DS", 2, 3},
        {L"artcnn-c4f32-dn", L"ArtCNN C4F32 DN", 2, 3},
        {L"artcnn-r8f64", L"ArtCNN R8F64", 2, -1},
        {L"cunny-fast", L"CuNNy fast", 2, -1},
        {L"cunny-4x16", L"CuNNy 4x16", 2, -1},
        {L"cunny-8x32", L"CuNNy 8x32", 2, -1},
        {L"animesr-v2", L"AnimeSR v2", 4, -1},
    };
    return m[std::clamp(i, 0, kAnimeSrModels - 1)];
}
inline double AnimeSrMsPerMpx(int i) { return first::Current().base.ms[size_t(costs::Id::AnimeSr)][size_t(std::clamp(i, 0, kAnimeSrModels - 1))]; }   // the first estimate: ms per input megapixel, RTX 5090
inline int AnimeSrModelIndex(const std::wstring& id) {
    for (int i = 0; i < kAnimeSrModels; ++i)
        if (std::equal(id.begin(), id.end(), AnimeSrModel(i).id, AnimeSrModel(i).id + std::wcslen(AnimeSrModel(i).id),
                       [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); })) return i;
    return -1;
}
// the _DS (denoise + sharpen) variant of a model: the table's row whose id is the model's + "-ds" (C4F16, C4F32), else -1
inline int AnimeSrDsOf(int base) { return AnimeSrModelIndex(std::wstring(AnimeSrModel(base).id) + L"-ds"); }
// a note's number with one decimal (no <format>: gcc 10 and macOS 10.15 / 11's libc++ have none for floating point)
inline std::wstring AnimeSrMs(double v)
{
    wchar_t b[32];
    std::swprintf(b, sizeof(b) / sizeof(b[0]), L"%.1f", v);
    return b;
}
inline constexpr costs::Live<costs::Id::AnimeSrTransfer> kAnimeSrTransferMsPerMpx{};
constexpr unsigned kDvdClassLines = 576;
// the models the preset's rank row allows at this source, best first, and the most of a source frame's time one may take
struct AnimeSrRanks { double share = 0; std::vector<int> models; };
inline AnimeSrRanks AnimeSrRanksOf(const policy::Layer& preset, unsigned srcH)
{
    const policy::RankRow* row = policy::rankRow(preset, "upscale.anime");
    if (!row) return {};
    const policy::Facts facts{ { "dvd", srcH <= kDvdClassLines ? "true" : "false" } };
    std::vector<const policy::RankClass*> in;
    for (const policy::RankClass& c : row->classes) if (policy::meets(c.when, facts)) in.push_back(&c);
    std::stable_sort(in.begin(), in.end(), [](const policy::RankClass* a, const policy::RankClass* b) { return a->rank > b->rank; });
    AnimeSrRanks r{ row->share, {} };
    for (const policy::RankClass* c : in) if (const int m = AnimeSrModelIndex(std::wstring(c->id.begin(), c->id.end())); m >= 0) r.models.push_back(m);
    return r;
}

// the cost of a model for a source of srcW x srcH upscaled to outW x outH: learned (ms per input Mpx on this card, < 0
// unknown; the graph's measured GPU stage time, which already holds what the graph pays: no transfer added) or the prior
// times the card factor plus the transfer
inline double AnimeSrCostMs(int model, unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double card, double learnedMsPerMpx)
{
    const double inMpx = double(srcW) * srcH / 1e6, outMpx = double(outW) * outH / 1e6;
    if (learnedMsPerMpx > 0) return learnedMsPerMpx * inMpx;
    return AnimeSrMsPerMpx(model) * inMpx * card + kAnimeSrTransferMsPerMpx * (inMpx + outMpx);
}

// the learned value (ms per input Mpx) from the graph's GPU timestamps of the upscaler stage: p95 over at least 48 frames
// after the warm-up. GPU time, never the CPU wall time of the call: that one includes the time the graph thread sat
// blocked behind the frame generation batch (about 30 ms against 6.5 ms of GPU time, 1080p ArtCNN C4F32, 2026-12-05).
// < 0: too few samples or an implausible value (nothing is learned).
constexpr size_t kAnimeSrLearnMinSamples = 48;
// the plausible band of a learned ms per input Mpx (open at both ends): a broken timer, not a cost, outside it. No measurement sets the
// lower end; the priors (costs.h row AnimeSr, 0.3 to 29 on an RTX 5090, 464 for the slowest cards) and the one measured value above (6.5 ms / 2.0 Mpx = 3.3) sit inside
constexpr double kAnimeSrLearnMinMsPerMpx = 0.01, kAnimeSrLearnMaxMsPerMpx = costs::kLongestMs;
inline double AnimeSrLearnFromGpu(double gpuP95Ms, size_t samples, unsigned srcW, unsigned srcH)
{
    const double inMpx = double(srcW) * srcH / 1e6;
    if (samples < kAnimeSrLearnMinSamples || inMpx <= 0 || !(gpuP95Ms > 0)) return -1.0;
    const double x = gpuP95Ms / inMpx;
    return x > kAnimeSrLearnMinMsPerMpx && x < kAnimeSrLearnMaxMsPerMpx ? x : -1.0;
}

struct AnimeSrPick {
    int model = -1;          // AnimeSrModel index, -1 = none fits / not wanted
    double ms = 0;
    std::wstring note;
};

// Auto's anime upscaler for this source: the best-ranked candidate that is allowed at this source size and fits the
// share of the frame time. lowBitrate: the DS variant of an ArtCNN C model. forced >= 0: the user's model (kept even
// when over the share: the user asked for it; the note says so). learned[i]: ms per input Mpx on this card (< 0 unknown).
inline AnimeSrPick PickAnimeSr(const policy::Layer& preset, unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, bool lowBitrate, double card, const double* learned, int forced)
{
    AnimeSrPick p;
    const AnimeSrRanks ranks = AnimeSrRanksOf(preset, srcH);
    const double budget = ranks.share * (1000.0 / std::max(1.0, fps));
    auto cost = [&](int i) { return AnimeSrCostMs(i, srcW, srcH, outW, outH, card, learned ? learned[i] : -1.0); };
    if (forced >= 0 && forced < kAnimeSrModels) {
        p.model = forced;
        p.ms = cost(forced);
        p.note = std::wstring(AnimeSrModel(forced).label) + L" (your choice; " + AnimeSrMs(p.ms) + L" ms a frame" + (p.ms > budget ? L", more than Auto would give it" : L"") + L")";
        return p;
    }
    std::wstring skipped;
    for (int i : ranks.models) {
        const auto& m = AnimeSrModel(i);
        const double ms = cost(i);
        if (ms > budget) { skipped += (skipped.empty() ? L"" : L", ") + std::wstring(m.label) + L" " + AnimeSrMs(ms) + L" ms"; continue; }
        const int ds = lowBitrate ? AnimeSrDsOf(i) : -1;   // _DS: only when a caller passes lowBitrate (Auto never does: kAnimeUpscalerDsAuto)
        const int use = ds >= 0 ? ds : i;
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
inline AnimeSrPick LightestAnimeSr(const policy::Layer& preset, unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, bool lowBitrate, double card, const double* learned)
{
    AnimeSrPick p;
    const AnimeSrRanks ranks = AnimeSrRanksOf(preset, srcH);
    const double budget = ranks.share * 1000.0 / std::max(1.0, fps);
    auto cost = [&](int i) { return AnimeSrCostMs(i, srcW, srcH, outW, outH, card, learned ? learned[i] : -1.0); };
    for (int i : ranks.models) {
        const double ms = cost(i);
        if (p.model < 0 || ms < p.ms) { p.model = i; p.ms = ms; }
    }
    if (p.model < 0) { p.note = L"no anime upscaler at this source size"; return p; }
    const int base = p.model;
    if (const int ds = lowBitrate ? AnimeSrDsOf(base) : -1; ds >= 0) { p.model = ds; p.ms = cost(ds); }
    p.note = std::wstring(AnimeSrModel(p.model).label) + L" (over budget: " + AnimeSrMs(p.ms) + L" ms of " + AnimeSrMs(budget) + L" allowed" +
             (p.model != base ? L", low bitrate: denoise + sharpen" : L"") + L")";
    return p;
}

// the one rule for every player: PickAnimeSr; with Upscaler Anime pinned (pinned values win) and no model inside the
// share, LightestAnimeSr (the cheapest runs, the note says it is over the budget). Auto (pinned false): PickAnimeSr as is
inline AnimeSrPick PickAnimeSrOrLightest(const policy::Layer& preset, unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, bool lowBitrate, double card, const double* learned, int forced, bool pinned)
{
    AnimeSrPick p = PickAnimeSr(preset, srcW, srcH, outW, outH, fps, lowBitrate, card, learned, forced);
    if (pinned && p.model < 0) p = LightestAnimeSr(preset, srcW, srcH, outW, outH, fps, lowBitrate, card, learned);
    return p;
}

// the next ranked model that costs less here than the running one and fits Auto's share of the frame (card, learned: as PickAnimeSr), one rank at a time; -1 = none.
// The same scale only (the output size stays). For Auto's picks (step/film.h): a pinned model never comes here
inline int AnimeSrStepDown(const policy::Layer& preset, int running, unsigned srcW, unsigned srcH, unsigned outW, unsigned outH, double fps, double card, const double* learned)
{
    if (running < 0 || running >= kAnimeSrModels) return -1;
    const int base = AnimeSrModel(running).variantOf >= 0 ? AnimeSrModel(running).variantOf : running;
    const AnimeSrRanks ranks = AnimeSrRanksOf(preset, srcH);
    const double budget = ranks.share * 1000.0 / std::max(1.0, fps);
    const auto cost = [&](int i) { return AnimeSrCostMs(i, srcW, srcH, outW, outH, card, learned ? learned[i] : -1.0); };
    for (int i : ranks.models) if (cost(i) < cost(base) && AnimeSrModel(i).scale == AnimeSrModel(base).scale && cost(i) <= budget) return i;
    return -1;
}

}  // namespace pm
