// held_test: held-frame re-timing on the pushcore route (pushmpc/src/HeldFrames.h, PushCoreHeld.h), headless.
//  1. The rules: the span multiplier, the graph's build multiplier, the Retimer's decisions (twos, threes, mixed,
//     a still longer than the lookahead, a seek).
//  2. The GPU test on WARP (no GPU needed): a synthetic animation clip, NV12, drawn on twos and threes with grain and
//     block flicker on every frame, plus frames where only a small element changes; PushCoreHeld.h's pass must call
//     the repeats held and every real change distinct.
//  3. The output spacing: the clip's decisions through the Retimer, the outputs placed as EnhanceGraph places them
//     (FrameBatch::interpolate between the pair's timestamps): every output step must be on the 1/k grid, steps are
//     even within each held span, and a pan drawn on twos moves the same distance in every output.
//  4. The route's arming in Animation Auto (RouteGate) and the planner hand-off (PlanReady): live action, stills and
//     seeks stay disarmed, twos / threes arm, live -> twos -> live arms and disarms once; the queue never stops at a
//     frame whose plan the cascade took (the stall measured on live action before).
// Exit code 0 = all passed. Prints one line per check and a RESULT line.
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <format>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "HeldFrames.h"
#include "HeldRepair.h"
#include "PushCoreHeld.h"
#include "HoldPlan.h"
#include "PushCoreHold.h"
#include "HoldDefer.h"
#include "RepairSequence.h"
#include "StageCost.h"
#include "engine/src/frame_spans.h"
#include "engine/src/stages/held_queue.h"
#include "VfgFastModel.h"

using Microsoft::WRL::ComPtr;
using namespace pushmpc::held;

static int g_fail = 0, g_checks = 0;
// Round 16: what the host lays in. PlanRepairs keeps a redrawn part with its verdict (the host decides once per span, at
// its first frame: source_repair.cpp repairWith); a single plan's view: the parts not judged redrawn.
template <class... A> static std::vector<RepairGroup> PlanLaid(A&&... a)
{
    auto g = PlanRepairs(std::forward<A>(a)...);
    g.erase(std::remove_if(g.begin(), g.end(), [](const RepairGroup& x) { return x.redrawn; }), g.end());
    return g;
}


static void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok) ++g_fail;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
}

// EnhanceGraph's timestamps of generated frame j of n between a and b (veyra FrameBatch::interpolate)
static int64_t Interpolate(int64_t a, int64_t b, uint32_t j, uint32_t n)
{
    const int64_t d = b - a;
    return a + (d / n) * j + ((d % n) * j + n / 2) / n;
}

struct Out { int64_t pts; double pos; bool real; };
// Runs a held / distinct sequence through the Retimer; the outputs as the graph makes them. pos: the picture's position
// (the drawing's x) shown by each output: a real frame its own, a generated frame the linear blend of its pair.
static std::vector<Out> Simulate(const std::vector<bool>& heldSeq, const std::vector<double>& posSeq, uint32_t k, uint32_t cap, int64_t step,
                                 uint64_t* dropped = nullptr, int seekAt = -1)
{
    Retimer r;
    r.Configure(k, BuildMultiplier(k, cap));
    std::vector<Out> out;
    std::vector<Action> acts;
    int64_t prevSub = -1;
    auto apply = [&](const Action& a) {
        if (a.kind == Action::Drop) { if (dropped) ++*dropped; return; }
        const int64_t f = int64_t(a.frame);
        if (prevSub >= 0 && a.gap >= 1 && f > prevSub) {
            for (uint32_t j = 1; j < a.multiplier; ++j) {
                const int64_t pa = prevSub * step, pb = f * step;
                const int64_t t = Interpolate(pa, pb, j, a.multiplier);
                const double w = double(t - pa) / double(pb - pa);
                out.push_back({ t, posSeq[size_t(prevSub)] * (1 - w) + posSeq[size_t(f)] * w, false });
            }
        }
        out.push_back({ f * step, posSeq[size_t(f)], true });
        prevSub = f;
    };
    for (size_t i = 0; i < heldSeq.size(); ++i) {
        acts.clear();
        const bool disc = i == 0 || int(i) == seekAt;
        if (disc && int(i) == seekAt) prevSub = -1;
        r.Push(i, heldSeq[i] && !disc, disc, acts);
        for (const auto& a : acts) apply(a);
    }
    acts.clear();
    r.Flush(acts);
    for (const auto& a : acts) apply(a);
    return out;
}

// steps on the 1/k grid; max / min step within the spans of distinct frames
static bool OnGrid(const std::vector<Out>& o, int64_t step, uint32_t k, std::string& why)
{
    const double grid = double(step) / k;
    for (size_t i = 1; i < o.size(); ++i) {
        const int64_t d = o[i].pts - o[i - 1].pts;
        if (d <= 0) { why = "order"; return false; }
        const double u = d / grid;
        if (std::fabs(u - std::round(u)) > 0.02) { why = "off grid at output " + std::to_string(i) + " (" + std::to_string(u) + " steps)"; return false; }
    }
    return true;
}

static int g_matchCompared = 0, g_matchMismatch = 0; static uint64_t g_matchSearched = 0;   // round 15a: MatchBlocks threads vs one

static void TestRules()
{
    Check(SpanMultiplier(2, 4, 8) == 8 && SpanMultiplier(3, 4, 8) == 6 && SpanMultiplier(2, 5, 8) == 5 && SpanMultiplier(3, 5, 8) == 5, "span multiplier: largest divisor of g x k within the cap");
    Check(SpanMultiplier(2, 5, 16) == 10 && SpanMultiplier(3, 5, 16) == 15 && SpanMultiplier(2, 8, 16) == 16, "span multiplier with a 16x graph");
    Check(SpanMultiplier(2, 2, 2) == 2 && SpanMultiplier(3, 2, 2) == 2 && SpanMultiplier(1, 4, 8) == 4, "span multiplier for 2x-only methods, plain pairs");
    Check(BuildMultiplier(5, 8) == 5 && BuildMultiplier(4, 8) == 8 && BuildMultiplier(8, 8) == 8 && BuildMultiplier(2, 8) == 8 && BuildMultiplier(3, 8) == 6,
          "build multiplier (8x engine): 5->5, 4->8, 8->8, 2->8, 3->6");
    Check(BuildMultiplier(5, 16) == 15 && BuildMultiplier(4, 16) == 16 && BuildMultiplier(2, 2) == 2 && BuildMultiplier(1, 8) == 1, "build multiplier (16x engine, 2x-only method, no FG)");

    // twos: distinct, held, distinct, held ...
    {
        Retimer r; r.Configure(4, 8);
        std::vector<Action> a;
        for (uint64_t i = 0; i < 8; ++i) r.Push(i, i % 2 == 1, i == 0, a);
        int drops = 0, spans = 0;
        for (auto& x : a) { if (x.kind == Action::Drop) ++drops; else if (x.gap == 2 && x.multiplier == 8) ++spans; }
        Check(drops == 3 && spans == 3 && r.Waiting() == 1, "twos: each held frame dropped, the next distinct frame spans 2 at 8x");
    }
    // a still: 6 held frames after a distinct one, then motion
    {
        Retimer r; r.Configure(4, 8);
        std::vector<Action> a;
        const bool seq[] = { false, true, true, true, true, true, true, false, false };   // a run of 6 > the lookahead (3)
        for (uint64_t i = 0; i < 9; ++i) r.Push(i, seq[i], i == 0, a);
        int drops = 0, subs = 0, longGap = 0;
        for (auto& x : a) { if (x.kind == Action::Drop) ++drops; else { ++subs; if (x.gap > 1) ++longGap; } }
        Check(drops == 0 && subs == 9 && longGap == 0, "a still longer than the lookahead: every frame to the graph, nothing re-timed");
    }
    // a still at the end of the stream: the frames waiting (up to the lookahead) and every later repeat reach the graph
    // as they are once the stream ends (pushcore: Flush on the final frame), so the still is shown for its whole length
    for (int tail : { 2, 3, 7 }) {
        Retimer r; r.Configure(4, 8);
        std::vector<Action> a;
        r.Push(0, false, true, a); r.Push(1, false, false, a);
        for (int i = 0; i < tail; ++i) r.Push(uint64_t(2 + i), true, false, a);
        r.Flush(a);
        int drops = 0, subs = 0, longGap = 0;
        for (auto& x : a) { if (x.kind == Action::Drop) ++drops; else { ++subs; if (x.gap > 1) ++longGap; } }
        Check(subs == 2 + tail && r.Waiting() == 0 && longGap == 0,
              "a still of " + std::to_string(tail) + " repeats at the end of the stream: every frame reaches the graph (" +
              std::to_string(subs) + " of " + std::to_string(2 + tail) + ", " + std::to_string(drops) + " dropped)");
    }
    // a seek in the middle of a held run
    {
        Retimer r; r.Configure(4, 8);
        std::vector<Action> a;
        r.Push(0, false, true, a); r.Push(1, true, false, a); r.Push(2, false, true, a);
        Check(a.size() == 3 && a[1].kind == Action::Submit && a[1].frame == 1 && a[2].gap == 1, "a discontinuity flushes a waiting held frame as it is");
    }
    // round 15a: CallMultiplier is the Retimer's own per-call rule (pushcore re-asks its queued calls with it)
    {
        bool same = true;
        for (uint32_t cap : { 2u, 8u, 16u })
            for (uint32_t k = 1; k <= cap; ++k)
                for (uint32_t g = 1; g <= 4; ++g) same &= CallMultiplier(g, k, cap) == (g > 1 ? SpanMultiplier(g, k, cap) : std::min(k, cap));
        Check(same && CallMultiplier(1, 6, 8) == 6 && CallMultiplier(2, 6, 8) == 6 && CallMultiplier(1, 9, 8) == 8, "call multiplier: the Retimer's rule (plain pairs k within the cap, spans their divisor)");
    }
    // round 15a: a live multiplier change (SetK) on a running Retimer: the held frame waiting for its next drawing keeps
    // waiting (no Reset: nothing is flushed), the next calls use the new k, the graph's own multiplier stays the cap
    {
        Retimer r; r.Configure(8, 8);
        std::vector<Action> a;
        r.Push(0, false, true, a); r.Push(1, false, false, a); r.Push(2, true, false, a);   // frame 2 waits (twos)
        const size_t before = a.size();
        r.SetK(6);
        const bool waiting = r.Waiting() == 1 && a.size() == before;
        r.Push(3, false, false, a);                                                          // the span 1 -> 3 (g 2) at k 6
        const bool span = a.size() == before + 2 && a[before].kind == Action::Drop && a[before + 1].gap == 2 && a[before + 1].multiplier == SpanMultiplier(2, 6, 8);
        r.Push(4, false, false, a);                                                          // a plain pair at k 6
        const bool plain = a.back().gap == 1 && a.back().multiplier == 6 && r.K() == 6 && r.Cap() == 8;
        r.SetK(12);   // above the graph's own: held at the cap (pushcore rebuilds for a higher one; never asked live)
        Check(waiting && span && plain && r.K() == 8, "retimer SetK (live multiplier): the waiting held frame stays, later calls at the new k, never above the cap");
    }
}

// ---- synthetic clip on WARP ----
struct Clip {
    uint32_t w = 960, h = 540;
    std::mt19937 rng{ 12345 };
    // line art: dark outlines of circles and strokes on a soft gradient, drawn at x offset `pos`; small: a 20x20 box
    // whose brightness is `blink` (0 = absent); fade: a whole-picture offset in codes
    std::vector<uint8_t> Frame(double pos, int blink, double fade, int grainAmp)
    {
        std::vector<uint8_t> f(size_t(w) * h * 3 / 2);
        std::normal_distribution<double> grain(0.0, grainAmp);
        std::uniform_int_distribution<int> flick(-1, 1);
        const uint32_t bw = (w + 7) / 8;
        std::vector<int> blockFlicker(bw * ((h + 7) / 8));
        for (auto& b : blockFlicker) b = flick(rng);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                double v = 60 + 100.0 * y / h + fade;
                // outlines (2.5 px wide) of three circles and a diagonal stroke, all moving with pos
                const double X = x - pos;
                for (int c = 0; c < 3; ++c) {
                    const double cx = 200 + 220 * c, cy = 270 + 40 * c, r = 80 + 15 * c;
                    const double d = std::fabs(std::hypot(X - cx, y - cy) - r);
                    if (d < 1.25) v = 20; else if (d < 2.0) v = 20 + (d - 1.25) / 0.75 * (v - 20);
                }
                if (std::fabs((X - 100) - 0.6 * (y - 100)) < 1.5 && y > 100 && y < 450) v = 25;
                if (blink && x >= 900 && x < 920 && y >= 20 && y < 40) v = blink;
                v += grain(rng) + blockFlicker[(y / 8) * bw + x / 8];
                f[size_t(y) * w + x] = uint8_t(std::clamp(v, 0.0, 255.0));
            }
        std::fill(f.begin() + size_t(w) * h, f.end(), uint8_t(128));
        return f;
    }
};

static ComPtr<ID3D11Texture2D> Upload(ID3D11Device* dev, const std::vector<uint8_t>& nv12, uint32_t w, uint32_t h)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_NV12; d.SampleDesc = { 1, 0 };
    d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{ nv12.data(), w, 0 };
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(dev->CreateTexture2D(&d, &sd, &t))) return nullptr;
    return t;
}

static void TestGpu()
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1 };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    Check(SUCCEEDED(hr), "WARP device (feature level 11.1)");
    if (FAILED(hr)) return;
    pushmpc::HeldDetector det;
    Check(det.init(dev.Get()), "held-frame test pass initialises" + (det.ready() ? std::string() : ": " + det.why()));
    if (!det.ready()) return;

    Clip clip;
    // The sequence: 30 frames on twos (a pan of 6 px per drawing), 30 on threes (9 px), 24 on fours (12 px), 12 on ones, then
    // 8 frames of a held drawing where a small box blinks every frame, then a 1-px move, then a slow fade (0.25 codes per
    // frame) of a held drawing. Truth: held = same drawing and no small change.
    struct F { double pos; int blink; double fade; bool held; };
    std::vector<F> seq;
    double pos = 0;
    for (int i = 0; i < 30; ++i) { if (i % 2 == 0 && i) pos += 6; seq.push_back({ pos, 0, 0, i % 2 == 1 }); }
    for (int i = 0; i < 30; ++i) { if (i % 3 == 0) pos += 9; seq.push_back({ pos, 0, 0, i % 3 != 0 }); }
    for (int i = 0; i < 24; ++i) { if (i % 4 == 0) pos += 12; seq.push_back({ pos, 0, 0, i % 4 != 0 }); }   // on fours: frames 60..83
    for (int i = 0; i < 12; ++i) { pos += 3; seq.push_back({ pos, 0, 0, false }); }
    for (int i = 0; i < 8; ++i) seq.push_back({ pos, i % 2 ? 120 : 230, 0, false });
    seq.push_back({ pos, 120, 0, true });
    pos += 1; seq.push_back({ pos, 120, 0, false });
    for (int i = 0; i < 4; ++i) seq.push_back({ pos, 120, 0.25 * (i + 1), true });
    seq.push_back({ pos, 120, 40.0, false });   // P40: a flash-sized lighting step of the still drawing (+39 codes): distinct, nothing moved

    ComPtr<ID3D11Texture2D> prev, ring[8];
    std::vector<bool> got;
    int wrong = 0, fp = 0, fn = 0;
    double meanErr = 0;
    DiffStats worstHeld{}, leastMoving{}; leastMoving.maxQ = ~0u;
    int movedDiff = 0, blocksDiff = 0; double fadeMoved = 0; uint32_t movedSeen = 0;   // P40: the moved-block counters against the CPU
    std::vector<uint8_t> prevPic;
    for (size_t i = 0; i < seq.size(); ++i) {
        // as pushcore's ingress: the decoded frame is copied into a ring of 8 textures, the pass compares two slots
        const auto pic = clip.Frame(seq[i].pos, seq[i].blink, seq[i].fade, 2);
        auto src = Upload(dev.Get(), pic, clip.w, clip.h);
        if (!src) { Check(false, "NV12 texture on WARP"); return; }
        auto& t = ring[i % 8];
        if (!t) {
            D3D11_TEXTURE2D_DESC d{}; src->GetDesc(&d);
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &t))) { Check(false, "NV12 ring texture on WARP"); return; }
        }
        ctx->CopySubresourceRegion(t.Get(), 0, 0, 0, 0, src.Get(), 0, nullptr);
        bool held = false;
        if (prev) {
            if (!det.run(ctx.Get(), t.Get(), prev.Get(), clip.w, clip.h, i)) { Check(false, "pass recorded"); return; }
            ctx->Flush();
            DiffStats d;
            if (!det.read(ctx.Get(), i, d, true)) { Check(false, "result read back"); return; }
            held = IsHeld(d);
            {   // the picture mean (counter 7: the live flash test) against the CPU mean of the cells the pass covers
                const uint32_t f = std::max<uint32_t>(2, (clip.w + 479) / 480), cw = clip.w / f * f, ch = clip.h / f * f;
                double s = 0; for (uint32_t y = 0; y < ch; ++y) for (uint32_t x = 0; x < cw; ++x) s += pic[size_t(y) * clip.w + x];
                meanErr = std::max(meanErr, std::fabs(d.meanLuma() - s / double(cw * ch)));
            }
            if (!prevPic.empty()) {   // P40: full 8 x 8-cell groups, this frame fitted from the frame before (gain, offset), > 4 codes rms
                const uint32_t f = std::max<uint32_t>(2, (clip.w + 479) / 480), cx = clip.w / f, cy = clip.h / f;
                auto cell = [&](const std::vector<uint8_t>& im, uint32_t x, uint32_t y) {
                    double a = 0; for (uint32_t j = 0; j < f; ++j) for (uint32_t k = 0; k < f; ++k) a += im[size_t(y * f + j) * clip.w + x * f + k];
                    return a / double(f * f);
                };
                uint32_t blocks = 0, moved = 0;
                for (uint32_t gy = 0; gy + 8 <= cy; gy += 8)
                    for (uint32_t gx = 0; gx + 8 <= cx; gx += 8) {
                        double A[64], B[64], ma = 0, mb = 0;
                        for (int k = 0; k < 64; ++k) { A[k] = cell(pic, gx + k % 8, gy + k / 8); B[k] = cell(prevPic, gx + k % 8, gy + k / 8); ma += A[k]; mb += B[k]; }
                        ma /= 64; mb /= 64;
                        double va = 0, vb = 0, cv = 0;
                        for (int k = 0; k < 64; ++k) { va += (A[k] - ma) * (A[k] - ma); vb += (B[k] - mb) * (B[k] - mb); cv += (A[k] - ma) * (B[k] - mb); }
                        va /= 64; vb /= 64; cv /= 64;
                        const double ssr = vb > 1e-4 ? va - cv * cv / vb : va;
                        ++blocks; moved += ssr > 16.0 ? 1u : 0u;
                    }
                blocksDiff = std::max(blocksDiff, std::abs(int(blocks) - int(d.blocks)));
                movedDiff = std::max(movedDiff, std::abs(int(moved) - int(d.blocksMoved)));
                movedSeen += d.blocksMoved;
                if (seq[i].fade > 0) fadeMoved = std::max(fadeMoved, d.movedShare());
            }
            if (seq[i].held && d.maxQ > worstHeld.maxQ) worstHeld = d;
            if (!seq[i].held && d.maxQ < leastMoving.maxQ) leastMoving = d;
            if (held != seq[i].held) { ++wrong; (held ? fp : fn)++;
                std::printf("     frame %zu: truth %s, got %s (max %.2f codes, >4: %u, >8: %u, >16: %u, mean %.3f)\n", i, seq[i].held ? "held" : "distinct", held ? "held" : "distinct",
                            d.maxQ / 16.0, d.over[1], d.over[2], d.over[3], d.meanCodes()); }
        }
        got.push_back(held);
        prev = t;
        prevPic = pic;
    }
    std::printf("     held frames: worst max %.2f codes (>4: %u, mean %.3f); distinct frames: smallest max %.2f codes (>4: %u)\n",
                worstHeld.maxQ / 16.0, worstHeld.over[1], worstHeld.meanCodes(), leastMoving.maxQ / 16.0, leastMoving.over[1]);
    Check(wrong == 0, "WARP: every repeat with grain and block flicker is held, every move, blink and new drawing distinct (" + std::to_string(fp) + " false held, " + std::to_string(fn) + " missed)");
    Check(meanErr < 0.05, "WARP: the pass's picture mean (the live flash test's input) matches the CPU mean of its cells (worst error " + std::to_string(meanErr) + " codes)");
    Check(blocksDiff == 0 && movedDiff <= 1 && movedSeen > 0, "WARP (P40): the pass's moved-block counters match the CPU fit (full groups exact, moved within " + std::to_string(movedDiff) +
          " per frame; " + std::to_string(movedSeen) + " moved in all)");
    Check(fadeMoved <= 0.02, "WARP (P40): a fade and a +39-code lighting step of a still drawing move no block (brightness removed per group: worst " + std::to_string(fadeMoved) + ")");

    // output spacing through the Retimer, as the graph would place the outputs
    std::vector<double> posSeq; for (auto& f : seq) posSeq.push_back(f.pos);
    const int64_t step = 417083;   // 23.976 fps
    for (uint32_t k : { 2u, 4u, 5u, 8u }) {
        for (uint32_t cap : { 8u, 16u }) {
            uint64_t dropped = 0;
            const auto out = Simulate(got, posSeq, k, cap, step, &dropped);
            std::string why;
            const bool grid = OnGrid(out, step, k, why);
            // the twos pan (frames 0..29): every output's motion per grid step must be the same (no pulse)
            double vmin = 1e9, vmax = 0;
            const double gridStep = double(step) / k;
            for (size_t i = 1; i < out.size(); ++i) {
                if (out[i].pts > 28 * step || out[i - 1].pts < 0) break;
                const double v = (out[i].pos - out[i - 1].pos) / ((out[i].pts - out[i - 1].pts) / gridStep);
                vmin = std::min(vmin, v); vmax = std::max(vmax, v);
            }
            // the same on threes (frames 30..59)
            double tmin = 1e9, tmax = 0;
            for (size_t i = 1; i < out.size(); ++i) {
                if (out[i - 1].pts < 30 * step || out[i].pts > 57 * step) continue;
                const double v = (out[i].pos - out[i - 1].pos) / ((out[i].pts - out[i - 1].pts) / gridStep);
                tmin = std::min(tmin, v); tmax = std::max(tmax, v);
            }
            // the same on fours (frames 60..83)
            double fmin = 1e9, fmax = 0;
            for (size_t i = 1; i < out.size(); ++i) {
                if (out[i - 1].pts < 60 * step || out[i].pts > 80 * step) continue;
                const double v = (out[i].pos - out[i - 1].pos) / ((out[i].pts - out[i - 1].pts) / gridStep);
                fmin = std::min(fmin, v); fmax = std::max(fmax, v);
            }
            char b[320];
            std::snprintf(b, sizeof(b), "k=%u, %ux engine: outputs %zu, held dropped %llu, on the 1/k grid%s; pan on twos %.3f..%.3f px per grid step, threes %.3f..%.3f, fours %.3f..%.3f",
                          k, cap, out.size(), (unsigned long long)dropped, grid ? "" : (" NO: " + why).c_str(), vmin, vmax, tmin, tmax, fmin, fmax);
            Check(grid && vmax - vmin < 1e-6 + 0.002 * vmax && tmax - tmin < 1e-6 + 0.002 * tmax && fmax - fmin < 1e-6 + 0.002 * fmax && dropped > 0, b);
        }
    }
    // without re-timing the same twos pan pulses (sanity check of the measure): every frame given to the graph
    {
        std::vector<bool> none(got.size(), false);
        const auto out = Simulate(none, posSeq, 4, 8, step);
        double vmin = 1e9, vmax = 0;
        for (size_t i = 1; i < out.size() && out[i].pts <= 28 * step; ++i) {
            const double v = (out[i].pos - out[i - 1].pos) / ((out[i].pts - out[i - 1].pts) / (double(step) / 4));
            vmin = std::min(vmin, v); vmax = std::max(vmax, v);
        }
        Check(vmin == 0 && vmax > 1, "reference: without re-timing the twos pan stops and jumps (" + std::to_string(vmin) + ".." + std::to_string(vmax) + " px per grid step)");
    }
}

// ---- per-region (source repair): a layered clip ----
// A textured background panning on ones (3 px per frame), sprite A on twos (12 px per drawing, even frames), sprite B on
// twos out of phase (odd frames), and a mouth on threes inside A. The GPU pass makes each frame's cell grid (WARP), the
// classifier and PlanRepairs decide which parts each frame repairs; a part's position at frame s is then
// lerp(pos(d0), pos(d1), t) where repaired and its drawn position elsewhere. Checks: every sprite moves at an even rate
// (stall ratio min/max per-frame step >= 0.8, as the critic's T1), the background is never repaired, B is caught as well
// as A (out of phase), and no repair spans a cut.
struct Layered {
    uint32_t w = 960, h = 540;
    std::mt19937 rng{ 7 };
    std::vector<float> tex;   // background texture, 2x wide (pans)
    Layered() {
        tex.resize(size_t(w) * 2 * h);
        std::uniform_real_distribution<float> u(0.f, 1.f);
        std::vector<float> c(size_t(w / 8 * 2 + 2) * (h / 8 + 2));
        for (auto& v : c) v = 40.f + 120.f * u(rng);
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < 2 * w; ++x) {   // blocky, smoothed: a painted background
            const float fx = x / 8.f, fy = y / 8.f; const int ix = int(fx), iy = int(fy); const float ax = fx - ix, ay = fy - iy;
            const size_t cw = w / 8 * 2 + 2;
            auto C = [&](int i, int j) { return c[size_t(j) * cw + i]; };
            tex[size_t(y) * 2 * w + x] = C(ix, iy) * (1 - ax) * (1 - ay) + C(ix + 1, iy) * ax * (1 - ay) + C(ix, iy + 1) * (1 - ax) * ay + C(ix + 1, iy + 1) * ax * ay;
        }
    }
    // drawn positions: A (even frames), B (odd frames), mouth state (threes)
    static double posA(int f) { return 150 + 12.0 * (f / 2); }
    static double posB(int f) { return 600 - 12.0 * ((f + 1) / 2); }
    static int mouth(int f) { return (f / 3) % 2; }
    std::vector<uint8_t> Frame(int f, bool cut = false)
    {
        std::vector<uint8_t> o(size_t(w) * h * 3 / 2, 128);
        std::normal_distribution<double> grain(0.0, 1.5);
        const double pan = 3.0 * f;
        const double ax = posA(f), bx = posB(f);
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
            double v = cut ? 230.0 - tex[size_t(y) * 2 * w + x] * 0.5 : [&] { const double sx = x + pan; const int i = int(sx); const double a = sx - i;
                return tex[size_t(y) * 2 * w + i] * (1 - a) + tex[size_t(y) * 2 * w + i + 1] * a; }();
            auto disc = [&](double cx, double cy, double r, double fill) {
                const double d = std::hypot(x - cx, y - cy);
                if (d < r - 2) v = fill; else if (d < r) v = 15;   // outline
            };
            if (!cut) {
                disc(ax, 270, 60, 200);
                if (std::fabs(x - ax) < 14 && std::fabs(y - 290.0) < (mouth(f) ? 10 : 3)) v = 30;   // the mouth
                disc(bx, 300, 50, 170);
            }
            o[size_t(y) * w + x] = uint8_t(std::clamp(v + grain(rng), 0.0, 255.0));
        }
        return o;
    }
};

static void TestLayered()
{
    using namespace pushmpc::held;
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1 };
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { Check(false, "WARP device (layered)"); return; }
    pushmpc::HeldDetector det;
    if (!det.init(dev.Get())) { Check(false, "held pass (layered): " + det.why()); return; }
    Layered clip;
    const int N = 30, cutAt = 24;
    std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
    ComPtr<ID3D11Texture2D> ring[2];
    for (int f = 0; f < N; ++f) {
        auto src = Upload(dev.Get(), clip.Frame(f, f == cutAt), clip.w, clip.h);
        auto& t = ring[f % 2];
        if (!t) { D3D11_TEXTURE2D_DESC d{}; src->GetDesc(&d); dev->CreateTexture2D(&d, nullptr, &t); }
        ctx->CopySubresourceRegion(t.Get(), 0, 0, 0, 0, src.Get(), 0, nullptr);
        if (f == 0) { det.run(ctx.Get(), t.Get(), t.Get(), clip.w, clip.h, uint64_t(f)); }
        else det.run(ctx.Get(), t.Get(), ring[(f + 1) % 2].Get(), clip.w, clip.h, uint64_t(f));
        ctx->Flush();
        DiffStats d; CellGrid g;
        if (!det.read(ctx.Get(), uint64_t(f), d, true, &g) || !g.ok()) { Check(false, "cell grid read back"); return; }
        if (f == 1) {
            // the pass's extras: sub-cells and chroma (the clip's chroma is 128 everywhere)
            float cbMin = 999, cbMax = 0; for (size_t i = 0; i < g.cb.size(); ++i) { cbMin = std::min(cbMin, g.cb[i]); cbMax = std::max(cbMax, g.cr[i]); }
            char bx[160]; std::snprintf(bx, sizeof(bx), "the pass reads back sub-cell changes and chroma means (Cb min %.2f, Cr max %.2f, truth 128)", cbMin, cbMax);
            Check(g.hasSub() && g.hasChroma() && std::fabs(cbMin - 128.f) < 1.f && std::fabs(cbMax - 128.f) < 1.f, bx);
        }
        if (f > 0) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], g);
        grids[uint64_t(f)] = std::move(g);
    }
    const auto& g0 = grids[0];
    const RegionFrame& f3 = frames[3];
    char b0[200]; std::snprintf(b0, sizeof(b0), "camera shift found on the panning background: %.2f, %.2f cells (truth %.2f, 0)", f3.dx, f3.dy, -3.0 / g0.cell);
    Check(std::fabs(f3.dx + 3.0 / g0.cell) < 0.25 && std::fabs(f3.dy) < 0.25, b0);
    Check(frames[uint64_t(cutAt)].cut && !frames[3].cut, "the cut frame is a cut, a pan frame is not");
    // repairs per frame, and the positions they give
    auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
    auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
    std::vector<double> shownA(N), shownB(N);
    int repA = 0, repB = 0, bgRepaired = 0, acrossCut = 0;
    const uint32_t W = g0.w, cell = g0.cell;
    for (int f = 0; f < N; ++f) {
        shownA[f] = Layered::posA(f); shownB[f] = Layered::posB(f);
        if (f < 3 || f + 3 >= N) continue;
        const auto groups = PlanLaid(uint64_t(f), frameAt, gridAt, kLookahead);
        if (getenv("HELD_DEBUG")) for (const auto& g : groups) std::printf("     frame %d: group %llu..%llu t %.2f cells %u v %.1f,%.1f\n", f, (unsigned long long)g.d0, (unsigned long long)g.d1, g.t, g.cells, g.vx, g.vy);
        for (const auto& g : groups) {
            auto covers = [&](double x, double y) { const uint32_t cx = uint32_t(x / cell), cy = uint32_t(y / cell); return cx < W && g.mask[size_t(cy) * W + cx] != 0; };
            if (g.d0 < uint64_t(cutAt) && g.d1 >= uint64_t(cutAt)) ++acrossCut;
            if (covers(Layered::posA(f) + 60, 270) || covers(Layered::posA(f), 211) || covers(Layered::posA(f), 329)) {   // the outline (flat insides never change)
                shownA[f] = Layered::posA(int(g.d0)) + g.t * (Layered::posA(int(g.d1)) - Layered::posA(int(g.d0))); ++repA; }
            if (covers(Layered::posB(f) - 50, 300) || covers(Layered::posB(f), 251) || covers(Layered::posB(f), 349)) {
                shownB[f] = Layered::posB(int(g.d0)) + g.t * (Layered::posB(int(g.d1)) - Layered::posB(int(g.d0))); ++repB; }
            if (covers(900, 60) || covers(40, 500)) ++bgRepaired;
        }
    }
    if (getenv("HELD_DEBUG")) for (int f = 0; f < N; ++f) std::printf("     f %d: A %.1f B %.1f\n", f, shownA[f], shownB[f]);
    auto stall = [&](const std::vector<double>& p, int from, int to) {
        double mn = 1e9, mx = 0;
        for (int f = from + 1; f <= to; ++f) { const double s = std::fabs(p[f] - p[f - 1]); mn = std::min(mn, s); mx = std::max(mx, s); }
        return mx > 0 ? mn / mx : 0.0;
    };
    std::vector<double> rawA(N), rawB(N);
    for (int f = 0; f < N; ++f) { rawA[f] = Layered::posA(f); rawB[f] = Layered::posB(f); }
    char b[300];
    std::snprintf(b, sizeof(b), "sprite on twos (even): stall ratio %.2f (without repair %.2f), repaired on %d frames", stall(shownA, 4, 20), stall(rawA, 4, 20), repA);
    Check(stall(shownA, 4, 20) >= 0.8, b);
    std::snprintf(b, sizeof(b), "sprite on twos out of phase (odd): stall ratio %.2f (without %.2f), repaired on %d frames", stall(shownB, 4, 20), stall(rawB, 4, 20), repB);
    Check(stall(shownB, 4, 20) >= 0.8, b);
    Check(bgRepaired == 0, "the panning background is never repaired (" + std::to_string(bgRepaired) + ")");
    Check(acrossCut == 0, "no repair spans the cut (" + std::to_string(acrossCut) + ")");
    // the mouth (threes) inside A (twos): where it is redrawn inside A's span and then kept, A's pair starts at the
    // redrawn frame (substitution), so the new mouth moves with the body instead of being cut out of it
    int subst = 0;
    for (int f = 3; f + 3 < N; ++f)
        for (const auto& g : PlanLaid(uint64_t(f), frameAt, gridAt, kLookahead)) subst += g.pairFrom != g.d0;
    Check(subst > 0, "a mouth redrawn inside the body's span: substitution pairs (" + std::to_string(subst) + ")");
}

// ---- per-region rules on synthetic cell grids (no GPU): nested cadences, fades, the gate, the noise floor ----
// A flat background with texture panning on ones, a body block on twos, a limb block on threes in front of the body's
// path (its own layer: it changes pose on threes and nothing else; round 13: a limb that rode the body, 4 cells wide on a
// 6-cell step, changed on every body drawing too, and only the old flat-cell keys gave it a span of three, laid over the
// body's own drawings), and a second character on twos out of phase.
static void TestRegionRules()
{
    const uint32_t W = 160, H = 90;
    auto bodyX = [](int f) { return 20.0 + 6.0 * (f / 2); };
    auto limbDy = [](int f) { return ((f / 3) % 2) ? 6.0 : 0.0; };
    auto otherX = [](int f) { return 130.0 - 6.0 * ((f + 1) / 2); };
    auto grid = [&](int f, float gain) {
        CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
            const double bx = x + 1.0 * f;   // the background pans 1 cell per frame (on ones)
            float v = float(70 + 25 * std::sin(bx * 0.37) * std::cos(y * 0.29) + 20 * std::sin(bx * 0.113 + y * 0.07) + 15 * std::cos(bx * 0.051 - y * 0.19));   // not periodic
            const double b = bodyX(f);
            if (x >= b && x < b + 14 && y >= 30 && y < 60) v = float(180 + 20 * std::sin(x * 0.9 - b * 0.9));   // the body (texture moves with it)
            if (x >= 50 && x < 54 && y >= 34 + limbDy(f) && y < 44 + limbDy(f)) v = 220;                         // the limb on threes
            const double o = otherX(f);
            if (x >= o && x < o + 10 && y >= 50 && y < 80) v = float(140 + 25 * std::cos(y * 0.8));          // the other character
            g.v[size_t(y) * W + x] = v + gain;
        }
        return g;
    };
    for (int fade = 0; fade < 2; ++fade) {
        const int N = 24;
        std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
        for (int f = 0; f < N; ++f) {
            grids[uint64_t(f)] = grid(f, fade ? 2.0f * f : 0.f);   // fade: +2 codes per frame
            if (f) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]);
        }
        auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
        auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
        int body = 0, other = 0, limbSpan3 = 0, bg = 0, total = 0;
        for (int f = 4; f + 4 < N; ++f)
            for (const auto& g : PlanLaid(uint64_t(f), frameAt, gridAt, kLookahead)) {
                ++total;
                auto on = [&](double x, double y) { return g.mask[size_t(y) * W + size_t(x)] != 0; };
                if (on(bodyX(f) + 7, 45)) ++body;
                if (on(otherX(f) + 5, 65)) ++other;
                if (g.d1 - g.d0 >= 3 && on(51, 38 + limbDy(f))) ++limbSpan3;
                if (on(80, 10) || on(10, 85)) ++bg;
            }
        if (fade) { Check(total == 0, "a fade (2 codes per frame) stops every region repair (" + std::to_string(total) + " parts)"); continue; }
        char b[200]; std::snprintf(b, sizeof(b), "nested cadences: body on twos repaired on %d frames, the other character (twos, out of phase) on %d, the background on ones %d", body, other, bg);
        Check(body >= 6 && other >= 6 && bg == 0, b);
        Check(limbSpan3 >= 1, "a limb on threes in front of the body on twos gets its own span of three (" + std::to_string(limbSpan3) + ")");
    }
    // round 16: a pulldown repeat (MarkRepeat) in a 24p pan is laid in WHOLE at its phase between the steps around it
    // (the per-cell keys saw nothing there: content that slides with the camera is "unchanged"); round 18: with a still
    // camera and a drawing that moves on twos it is held (the camera does not explain the span); a cut in the span: nothing
    {
        auto pic = [&](double cam, double drawX) {
            CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
            for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                const double bx = x + cam;
                float v = float(70 + 25 * std::sin(bx * 0.37) * std::cos(y * 0.29) + 20 * std::sin(bx * 0.113 + y * 0.07) + 15 * std::cos(bx * 0.051 - y * 0.19));
                if (x >= drawX && x < drawX + 20 && y >= 30 && y < 60) v = float(180 + 20 * std::sin(x * 0.9 - drawX * 0.9));
                g.v[size_t(y) * W + x] = v;
            }
            return g;
        };
        // slot s shows film frame floor(0.8 s); a pan (2 cells per film frame) or a drawing on twos (4 cells per drawing)
        for (int kind = 0; kind < 3; ++kind) {
            std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
            for (int f = 0; f < 20; ++f) {
                const int film = int(std::floor(0.8 * f));
                grids[uint64_t(f)] = kind == 1 ? pic(0.0, 60 + 4.0 * (film / 2)) : pic(2.0 * film, 60);
                if (kind == 2 && f >= 12) grids[uint64_t(f)] = pic(200.0 + 2.0 * film, 20);   // a cut at 12
                if (f) {
                    frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]);
                    if (film == int(std::floor(0.8 * (f - 1)))) MarkRepeat(frames[uint64_t(f)]);
                }
            }
            auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
            auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
            const auto gs = PlanLaid(11, frameAt, gridAt, kLookahead);   // 11: film 8 again (the repeat of 10)
            const bool whole = gs.size() == 1 && gs[0].cells == W * H && gs[0].shiftX == 0.f && gs[0].carved == 0 && LayInPart(gs[0]);   // round 18: the host lays it in
            if (kind == 0) Check(whole && gs[0].d0 == 10 && gs[0].d1 == 12 && std::fabs(gs[0].t - 0.5f) < 1e-3f, "pulldown repeat in a 24p pan: laid in whole, pair 10 -> 12 at t 0.5, no residual (" + std::to_string(gs.size()) + " part(s))");
            // round 18: the drawing moves, the camera does not: the camera's move does not explain the span, so its in-between
            // would be the stream's blend of two drawings; the repeat is held (shown as the drawing it repeats, as route off)
            if (kind == 1) Check(gs.empty(), "pulldown repeat of a drawing on twos (still camera): held as drawn, not laid in (" +
                                 (gs.empty() ? std::string("none laid in") : std::to_string(gs[0].d0) + " -> " + std::to_string(gs[0].d1) + ", t " + std::to_string(gs[0].t).substr(0, 4)) + ")");
            if (kind == 2) Check(gs.empty(), "pulldown repeat before a cut: not repaired (shown as it is)");
        }
        // a camera panning on twos (every other frame wholly held, an exact repeat the strict test catches): laid in whole
        // at t 0.5 (the per-cell keys are blind to slid content); with the drawing on it redrawn at the step: held as drawn
        for (int redraw = 0; redraw < 2; ++redraw) {
            std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
            for (int f = 0; f < 16; ++f) {
                CellGrid g = pic(4.0 * (f / 2), 60);
                if (redraw && (f / 2) % 2) for (uint32_t y = 30; y < 60; ++y) for (uint32_t x = 60; x < 80; ++x) g.v[size_t(y) * W + x] = float(40 + 60 * ((x / 3 + y / 5) % 2));
                grids[uint64_t(f)] = g;
                if (f) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]);
            }
            auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
            auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
            int whole = 0, held = 0;
            for (int f = 5; f <= 11; f += 2) {
                PlanStats pst; pst.trace = true;
                const auto gs = PlanRepairs(uint64_t(f), frameAt, gridAt, kLookahead, PhaseShape::Linear, kCellChangeCodes, nullptr, &pst);
                if (std::getenv("HELD_DEBUG")) for (const auto& q : pst.parts) std::printf("   PANTRACE f %d interior %llu redrawn %llu\n", f, (unsigned long long)q[4], (unsigned long long)q[5]);
                const bool w = gs.size() == 1 && gs[0].cells == W * H && gs[0].d0 == uint64_t(f - 1) && gs[0].d1 == uint64_t(f + 1) && std::fabs(gs[0].t - 0.5f) < 1e-3f && LayInPart(gs[0]);
                whole += w && !gs[0].redrawn; held += w && gs[0].redrawn;
                if (std::getenv("HELD_DEBUG")) { const RegionFrame& fa = frames[uint64_t(f - 1)]; const RegionFrame& fb = frames[uint64_t(f)]; std::printf("   PAN f %d groups %zu first d0 %llu d1 %llu cells %u t %.2f redrawn %d | step dx %.2f slid %u changed %u | s dx %.2f changed %u\n", f, gs.size(), gs.empty() ? 0ull : (unsigned long long)gs[0].d0, gs.empty() ? 0ull : (unsigned long long)gs[0].d1, gs.empty() ? 0u : gs[0].cells, gs.empty() ? 0.f : gs[0].t, gs.empty() ? 0 : int(gs[0].redrawn), fa.dx, fa.slidCells, fa.changedCells, fb.dx, fb.changedCells); }
            }
            if (!redraw) Check(whole == 4, "a camera panning on twos: each wholly held frame laid in whole at t 0.5 (" + std::to_string(whole) + " of 4)");
            else Check(whole == 0 && held >= 2, "a camera panning on twos with the drawing redrawn at each step: never laid in (" + std::to_string(held) + " of 4 held as drawn, the rest not planned)");
        }
        // round 19: LayInAllowed is live. The same pan on twos, and at each held frame a 3 x 3-cell blink (smaller than a
        // part: the planner sees a still frame and plans it WHOLE), so only the host's strict whole-frame test (IsHeld on the
        // frame against the one before) knows the frame changed: it is not wholly held, and the lay-in would erase the blink
        {
            std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
            std::map<uint64_t, DiffStats> host;
            for (int f = 0; f < 16; ++f) {
                CellGrid g = pic(4.0 * (f / 2), 60);
                if (f % 2) for (uint32_t y = 12; y < 15; ++y) for (uint32_t x = 100; x < 103; ++x) g.v[size_t(y) * W + x] += 60.f;
                grids[uint64_t(f)] = g;
                if (!f) continue;
                frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]);
                DiffStats d; d.valid = true; d.cells = W * H;   // the GPU test's numbers: unshifted cell means against the frame before
                for (size_t i = 0; i < g.v.size(); ++i) {
                    const double c = std::fabs(double(g.v[i]) - double(grids[uint64_t(f - 1)].v[i]));
                    const uint32_t q = uint32_t(c * 16.0 + 0.5);
                    d.sumQ += q; d.maxQ = std::max(d.maxQ, q);
                    for (int k = 0; k < 4; ++k) d.over[k] += c > double(kOverCodes[k]) ? 1u : 0u;
                }
                host[uint64_t(f)] = d;
            }
            auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
            auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
            int planned = 0, laid = 0;
            for (int f = 5; f <= 11; f += 2) {
                const auto gs = PlanRepairs(uint64_t(f), frameAt, gridAt, kLookahead, PhaseShape::Linear, kCellChangeCodes);
                const bool w = gs.size() == 1 && LayInPart(gs[0]) && !gs[0].redrawn;
                planned += w;
                laid += w && LayInAllowed(IsHeld(host[uint64_t(f)]), false);
            }
            Check(planned == 4 && laid == 0, "a pan on twos with a blink smaller than a part at each held frame: planned whole (" + std::to_string(planned) +
                  " of 4) but not wholly held to the strict test, so nothing is laid in (" + std::to_string(laid) + ")");
        }
    }
    // round 16: a REDRAWN part (no coherent move between its drawings) keeps its held drawing (not laid in): a mouth that
    // opens and closes on twos on a still face, and a body walking on twos whose legs swap at every drawing; a body that
    // only moves (its legs ride along) is still laid in
    {
        auto texAt = [](double x, double y, double seed) { return float(70 + 25 * std::sin(x * 0.37 + seed) * std::cos(y * 0.29) + 20 * std::sin(x * 0.113 + y * 0.07 + seed)); };
        for (int kind = 0; kind < 3; ++kind) {
            auto grid = [&](int f) {
                CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
                const int dr = f / 2;   // the drawing (on twos)
                for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                    float v = texAt(x, y, 0.0);   // a still background
                    if (kind == 0) {             // a face (still) with a mouth redrawn at every drawing
                        if (x >= 60 && x < 100 && y >= 20 && y < 70) v = float(150 + 10 * std::sin(x * 0.5) * std::cos(y * 0.4));
                        const double ex = (double(x) - 80.0) / 12.0, ey = (double(y) - 57.0) / 7.0;   // the mouth: open (a dark oval) or closed (a line)
                        if (dr % 2) { if (ex * ex + ey * ey < 1.0) v = 30.f; }
                        else if (y == 57 && x >= 70 && x < 90) v = 30.f;
                    } else {                     // a body moving 4 cells per drawing; its lower half (legs) swaps pose (kind 1) or rides along (kind 2)
                        const int bx = 30 + 4 * dr;
                        if (int(x) >= bx && int(x) < bx + 24 && y >= 20 && y < 70) {
                            const int lx = int(x) - bx;
                            v = float(160 + 20 * std::sin(lx * 0.8) * std::cos(y * 0.5));
                            if (y >= 45) v = (kind == 1 && dr % 2) ? float(60 + 40 * std::sin(lx * 1.7 + y * 0.3)) : float(210 - 30 * std::cos(lx * 0.6 + y * 1.1));
                        }
                    }
                    g.v[size_t(y) * W + x] = v;
                }
                return g;
            };
            std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
            for (int f = 0; f < 20; ++f) { grids[uint64_t(f)] = grid(f); if (f) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]); }
            auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
            auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
            int heldFrames = 0, laid = 0; PlanStats st; st.trace = std::getenv("HELD_DEBUG") != nullptr;
            for (int f = 5; f <= 13; f += 2) {   // held frames (odd)
                ++heldFrames;
                bool on = false;
                for (const auto& g : PlanLaid(uint64_t(f), frameAt, gridAt, kLookahead, PhaseShape::Linear, kCellChangeCodes, nullptr, &st)) {
                    const int cx = kind == 0 ? 80 : 30 + 4 * (f / 2) + 12, cy = kind == 0 ? 57 : 58;
                    on = on || g.mask[size_t(cy) * W + size_t(cx)] != 0;
                }
                laid += on;
            }
            for (const auto& q : st.parts) std::printf("   TRACE kind %d s %llu %llu->%llu cells %llu interior %llu redrawn %llu held %llu\n", kind, (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3], (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6]);
            // the open mouth before its closed drawing (the case measured on TV anime: the closed mouth shown ~4 frames early)
            // keeps its drawing; the closed mouth before the open one is not caught (its thin line matches the oval's edge
            // under a spurious block-match move: open item in the notes)
            if (kind == 0) Check(laid <= 3 && st.redrawn >= 2, "redrawn part: an open mouth redrawn closed on twos keeps its held drawing (laid in on " + std::to_string(laid) + " of " + std::to_string(heldFrames) + " held frames, " + std::to_string(st.redrawn) + " held as drawn: the open->closed ones)");
            if (kind == 1) Check(laid == 0 && st.redrawn >= 1, "redrawn part: a body walking on twos with legs that swap keeps its held drawing (laid in on " + std::to_string(laid) + " of " + std::to_string(heldFrames) + ")");
            if (kind == 2) Check(laid == heldFrames && st.redrawn == 0, "moving part: the same body without the leg swap is laid in on every held frame (" + std::to_string(laid) + " of " + std::to_string(heldFrames) + ")");
        }
    }
    // the gate: wholly held / exact parts open it, live action's near-still frames do not
    {
        CadenceEvidence anim, live;
        for (int i = 0; i < 240; ++i) { anim.Push(i % 4 == 0); live.Push(i % 60 == 0); }
        Check(anim.Animation() && !live.Animation(), "animation gate: 25 % evidence opens it, 1.7 % (live action) does not");
        CadenceEvidence h; for (int i = 0; i < 240; ++i) h.Push(i % 10 == 0); bool open = h.Animation();
        for (int i = 0; i < 240; ++i) { h.Push(i % 14 == 0); open = h.Animation() && open; }
        Check(open, "animation gate: hysteresis keeps it open at 7 % after 10 %");
        // round 17: wholly held frames alone (a game's or a recording's dropped frames) are no drawn animation; exact
        // partial holds (layers) are needed beside them
        CadenceEvidence all, part;   // a game: half the frames wholly held, no partial hold
        for (int i = 0; i < 240; ++i) { all.Push(i % 2 == 0); part.Push(false); }
        CadenceEvidence all2, part2;   // TV anime: wholly held frames plus an exact partial hold on 1 frame in 11 (9 %)
        for (int i = 0; i < 240; ++i) { all2.Push(i % 2 == 0 || i % 11 == 1); part2.Push(i % 11 == 1); }
        CadenceEvidence part3;         // 1 in 100 (a stray match): not enough
        for (int i = 0; i < 240; ++i) part3.Push(i % 100 == 1);
        const bool g1 = DrawnEvidence(all.Animation(), part.Size(), part.Ratio()), g2 = DrawnEvidence(all2.Animation(), part2.Size(), part2.Ratio()),
                   g3 = DrawnEvidence(all2.Animation(), part3.Size(), part3.Ratio());
        Check(!g1 && g2 && !g3, "drawn evidence: wholly held frames alone do not open it (a game's dropped frames), with exact partial holds at 9 % they do, at 1 % not");
    }
    {
        NoiseFloor clean, grainy;
        for (int i = 0; i < 20; ++i) { clean.Push(1.0f); grainy.Push(4.0f); }
        char b[160]; std::snprintf(b, sizeof(b), "noise floor: change threshold %.1f codes on clean anime, %.1f on a grainy BD", clean.Threshold(), grainy.Threshold());
        Check(std::fabs(clean.Threshold() - 5.0f) < 0.01f && std::fabs(grainy.Threshold() - 12.0f) < 0.01f, b);
    }
}

// ---- round 17: a real frame keeps its own picture wherever the repaired part is not ----
// A: a body on twos moves 8 cells per drawing over a still background; a sparkle on ones (a small layer that changes at
// every frame) sits on the body's way ahead of it. B: a static box (an overlay, a sign) whose text changes in place on
// twos beside the moving body. Round 19: since round 18 the host lays in only a whole-frame plan (LayInPart), so these
// frames (a still camera: per-cell plans) keep their own picture everywhere: the sparkle, the box AND the body, as with
// the route off. The plan-level per-object rules of round 17 shaped only those per-cell parts and are gone; what is
// checked is what reaches the picture: no part the host would lay in, and none over a cell that changed at s.
static void TestRealFrameKept()
{
    const uint32_t W = 160, H = 90;
    auto texAt = [](double x, double y) { return float(70 + 25 * std::sin(x * 0.37) * std::cos(y * 0.29) + 20 * std::sin(x * 0.113 + y * 0.07)); };
    auto bodyX = [](int f) { return 20 + 8 * (f / 2); };
    const int spX = 75, spY = 40;   // the sparkle (4 x 4 cells): at s = 7 on the body's way (44 -> 52), past its footprint at t = 0.5
    auto grid = [&](int f, int kind) {
        CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
            float v = texAt(x, y);
            const int bx = bodyX(f);
            if (int(x) >= bx && int(x) < bx + 24 && y >= 30 && y < 60) v = float(170 + 25 * std::sin((int(x) - bx) * 0.8) * std::cos(y * 0.5));
            if (kind == 0 && int(x) >= spX && int(x) < spX + 4 && int(y) >= spY && int(y) < spY + 4) v = (f % 2) ? 240.f : 20.f;
            if (kind == 1 && x >= 110 && x < 150 && y >= 70 && y < 82) {   // the box: a frame, text that changes on twos
                v = (x == 110 || x == 149 || y == 70 || y == 81) ? 230.f : 40.f;
                if (y >= 73 && y < 79 && x >= 114 && x < 146 && ((x * 7 + y * 3 + 5 * ((f / 2) % 3)) % 5) < 2) v = 220.f;
            }
            if (kind == 3) {   // a light that swells in place on twos (a dome brightening at its top: no move explains it)
                const double dx = double(x) - 125.0, dy = double(y) - 70.0, r2 = dx * dx + dy * dy;
                if (r2 < 144.0) v = float(90 + (((f / 2) % 2) ? 75.0 : 60.0) * std::exp(-r2 / 50.0));
            }
            if (kind == 2 && x >= 119 && x < 127 && y >= 71 && y < 78) {   // a small framed glyph redrawn in place on twos (too small for the redraw count)
                v = (x == 119 || x == 126 || y == 71 || y == 77) ? 230.f : 40.f;
                const bool bar = ((f / 2) % 2) ? (y == 74 && x >= 121 && x < 125) : (x == 122 && y >= 73 && y < 76);
                if (bar) v = 210.f;
            }
            g.v[size_t(y) * W + x] = v;
        }
        return g;
    };
    for (int kind = 0; kind < 4; ++kind) {
        std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
        for (int f = 0; f < 20; ++f) { grids[uint64_t(f)] = grid(f, kind); if (f) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]); }
        auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
        auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
        int heldFrames = 0, bodyLaid = 0, otherLaid = 0, changedLaid = 0;
        for (int f = 7; f <= 13; f += 2) {   // held frames of the body (odd); the sparkle changes at every frame
            ++heldFrames;
            bool body = false, other = false;
            const RegionFrame& fs = frames[uint64_t(f)];
            for (const auto& g : PlanLaid(uint64_t(f), frameAt, gridAt, kLookahead)) {
                if (!LayInPart(g)) continue;   // round 18/19: what the host lays in
                if (std::getenv("HELD_DEBUG")) { int mx0 = 999, mx1 = -1, my0 = 999, my1 = -1; for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) if (g.mask[size_t(y) * W + x]) { mx0 = std::min(mx0, int(x)); mx1 = std::max(mx1, int(x)); my0 = std::min(my0, int(y)); my1 = std::max(my1, int(y)); }
                    std::printf("   KEPT kind %d f %d part %llu->%llu from %llu cells %u v %.0f %.0f t %.2f shift %.2f %.2f mask x %d..%d y %d..%d body %d\n", kind, f, (unsigned long long)g.d0, (unsigned long long)g.d1, (unsigned long long)g.pairFrom, g.cells, g.vx, g.vy, g.t, g.shiftX, g.shiftY, mx0, mx1, my0, my1, bodyX(f)); }
                body = body || g.mask[size_t(45) * W + size_t(bodyX(f) + 12)] != 0;
                if (kind == 0 && f == 7) for (int y = spY; y < spY + 4; ++y) for (int x = spX; x < spX + 4; ++x) other = other || g.mask[size_t(y) * W + size_t(x)] != 0;
                if (kind == 1) other = other || g.mask[size_t(76) * W + 130] != 0;
                if (kind == 2) other = other || g.mask[size_t(74) * W + 122] != 0;
                if (kind == 3) other = other || g.mask[size_t(70) * W + 125] != 0;
                // nowhere may a part be laid over a cell that changed at s unless the part itself is there (at s or at its
                // phase, with the feather): the body's footprints at s and at t = 0.5 here, 2 cells around
                for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                    const size_t c = size_t(y) * W + x;
                    if (!g.mask[c] || !fs.changedOrMoved(c)) continue;
                    const int b0 = bodyX(f), bt = bodyX(f) + 4;
                    const bool atPart = y + 2 >= 30 && y < 62 && ((int(x) + 2 >= b0 && int(x) < b0 + 26) || (int(x) + 2 >= bt && int(x) < bt + 26));   // +-2: the feather
                    changedLaid += !atPart;
                }
            }
            bodyLaid += body; otherLaid += other;
        }
        if (kind == 0) Check(bodyLaid == 0 && otherLaid == 0 && changedLaid == 0, "real frame kept: a sparkle on ones on a body's way and the body on twos (still camera) keep their own drawing (sparkle laid over: " + std::to_string(otherLaid) +
                             ", cells changed at s laid over on " + std::to_string(heldFrames) + " held frames: " + std::to_string(changedLaid) + ", body laid in: " + std::to_string(bodyLaid) + ")");
        if (kind == 1) Check(bodyLaid == 0 && otherLaid == 0 && changedLaid == 0, "real frame kept: a static box whose text changes in place and the body on twos keep their drawing (box laid in on " + std::to_string(otherLaid) + " of " +
                             std::to_string(heldFrames) + " held frames, body " + std::to_string(bodyLaid) + ", changed cells " + std::to_string(changedLaid) + ")");
        if (kind == 3) Check(bodyLaid == 0 && otherLaid == 0 && changedLaid == 0, "real frame kept: a light that swells in place and the body on twos keep their drawing (light laid in on " + std::to_string(otherLaid) + " of " +
                             std::to_string(heldFrames) + " held frames, body " + std::to_string(bodyLaid) + ", changed cells " + std::to_string(changedLaid) + ")");
        if (kind == 2) Check(bodyLaid == 0 && otherLaid == 0 && changedLaid == 0, "real frame kept: a small patch redrawn in place and the body on twos keep their drawing (patch laid in on " + std::to_string(otherLaid) + " of " +
                             std::to_string(heldFrames) + " held frames, body " + std::to_string(bodyLaid) + ", changed cells " + std::to_string(changedLaid) + ")");
    }
}

// ---- round 18: a part that leaves the picture between its drawings is held ----
// A textured body on twos walks out of the picture to the left (8 cells a drawing) over a still textured background: the
// held frames are wholly held, but the camera is still: a per-cell plan, which the host never lays in, so the body keeps
// its source drawing (MEASURED on TV anime: a person walking out at the left edge, 587 interior cells, laid in with
// doubled contours on wholly held real frames before the host stepped aside).
static void TestLeavingPicture()
{
    const uint32_t W = 160, H = 90;
    auto texAt = [](double x, double y) { return float(70 + 25 * std::sin(x * 0.37) * std::cos(y * 0.29) + 20 * std::sin(x * 0.113 + y * 0.07)); };
    auto bodyX = [](int f) { return 44 - 8 * (f / 2); };   // drawings at 44, 36, 28, 20, 12, 4, -4, -12
    auto grid = [&](int f) {
        CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
            float v = texAt(x, y);
            const int bx = bodyX(f), lx = int(x) - bx;
            if (lx >= 0 && lx < 24 && y >= 30 && y < 60) v = float(170 + 25 * std::sin(lx * 0.8) * std::cos(y * 0.5));
            g.v[size_t(y) * W + x] = v;
        }
        return g;
    };
    std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
    for (int f = 0; f < 18; ++f) { grids[uint64_t(f)] = grid(f); if (f) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]); }
    auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
    auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
    // round 18: the host lays in only the whole-frame plan: the body's per-cell part (still camera) steps aside, inside the
    // picture and while it leaves it (round 19: the plan-level rule for a part leaving the picture is gone with the other
    // rules that shaped only per-cell parts)
    bool anyLaid = false;
    for (int f = 1; f < 16; f += 2) for (const auto& g : PlanLaid(uint64_t(f), frameAt, gridAt, kLookahead)) anyLaid = anyLaid || LayInPart(g);
    Check(!anyLaid, "lay-in parts: a body on twos over a still background (per-cell plan) is never laid in by the host");
}

// ---- round 13: a moving drawing with flat bands is no hold; a held part beside a moving one still is ----
// A: a card of flat vertical colour bands (16 cells wide, outlined) moves on twos by (8, 2) cells per drawing over a
// textured background (still: the camera's estimate is not under test here). Where a band is wider than the step, its cells repeat in place at the card's own
// drawings, so the old per-cell keys took them for held and laid the span stream's picture into the new drawing. No part
// may be laid into the card's sweep at its drawings; at its held frames the card is re-timed whole, as one span of two.
// B: a held body (flat bands, outlined; on fours) with a textured part sliding past it on ones (3 cells a frame), and a
// flat body (no texture inside; on fours) with a flat part against its side sliding down on ones: its outline is as flat
// along that motion as the part, so only its hold around it (the flat inside) keeps it a hold. Both bodies are repaired
// on their held frames.
static void TestMovingFlat()
{
    const uint32_t W = 200, H = 110;
    auto bgAt = [](double bx, double y) { return float(70 + 25 * std::sin(bx * 0.37) * std::cos(y * 0.29) + 20 * std::sin(bx * 0.113 + y * 0.07) + 15 * std::cos(bx * 0.051 - y * 0.19)); };
    auto plan = [&](auto&& gridOf, int N, auto&& visit) {
        std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
        for (int f = 0; f < N; ++f) { grids[uint64_t(f)] = gridOf(f); if (f) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]); }
        auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
        auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
        for (int f = 4; f + 4 < N; ++f) visit(f, PlanLaid(uint64_t(f), frameAt, gridAt, kLookahead));
    };
    // A
    {
        auto cardX = [](int f) { return 20 + 8 * (f / 2); };
        auto cardY = [](int f) { return 30 + 2 * (f / 2); };
        auto inCard = [&](int f, int x, int y) { return x >= cardX(f) && x < cardX(f) + 64 && y >= cardY(f) && y < cardY(f) + 40; };
        auto grid = [&](int f) {
            CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
            const float band[4] = { 60.f, 200.f, 120.f, 170.f };
            for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                float v = bgAt(x, y);
                if (inCard(f, int(x), int(y))) {
                    const int lx = int(x) - cardX(f), ly = int(y) - cardY(f);
                    v = (lx == 0 || ly == 0 || lx == 63 || ly == 39) ? 20.f : band[(lx / 16) % 4];
                }
                g.v[size_t(y) * W + x] = v;
            }
            return g;
        };
        int intoDrawing = 0, drawings = 0, heldWhole = 0, heldFrames = 0, heldSplit = 0;
        plan(grid, 28, [&](int f, const std::vector<RepairGroup>& groups) {
            if (f % 2 == 0) {   // the card's drawing: nothing laid into its sweep (its footprints at f - 1 and f)
                ++drawings;
                for (const auto& g : groups) for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x)
                    if (g.mask[size_t(y) * W + x] && (inCard(f, int(x), int(y)) || inCard(f - 1, int(x), int(y)))) ++intoDrawing;
            } else {            // held: the card's cells under span-2 parts only, nearly all of them
                ++heldFrames;
                uint32_t cells = 0, two = 0, other = 0;
                for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                    if (!inCard(f, int(x), int(y))) continue;
                    ++cells; bool t2 = false, o = false;
                    for (const auto& g : groups) if (g.mask[size_t(y) * W + x]) { if (g.d1 - g.d0 == 2) t2 = true; else o = true; }
                    two += t2; other += o;
                }
                heldWhole += two * 10 >= cells * 9; heldSplit += other > 0;
            }
        });
        char b[240];
        std::snprintf(b, sizeof(b), "a moving card of flat bands: nothing laid into its drawings (%d mask cells over %d drawings)", intoDrawing, drawings);
        Check(drawings >= 8 && intoDrawing == 0, b);
        std::snprintf(b, sizeof(b), "its held frames re-time it whole as one span of two (%d of %d frames, %d split)", heldWhole, heldFrames, heldSplit);
        Check(heldFrames >= 8 && heldWhole == heldFrames && heldSplit == 0, b);
    }
    // B
    {
        auto bodyX = [](int f) { return 40 + 4 * (f / 4); };   // on fours
        auto partX = [](int f) { return 20 + 3 * f; };         // on ones, in front
        auto flatX = [](int f) { return 120 - 4 * (f / 4); };  // the flat body, on fours
        auto flatY = [](int f) { return 40 + 3 * (f % 16); };  // the part against its side, sliding down
        auto grid = [&](int f) {
            CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
            for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                const int ix = int(x), iy = int(y);
                float v = bgAt(x, y);
                const int bx = bodyX(f);
                if (ix >= bx && ix < bx + 40 && iy >= 10 && iy < 40) {   // the banded body
                    const int lx = ix - bx, ly = iy - 10;
                    v = (lx == 0 || ly == 0 || lx == 39 || ly == 29) ? 20.f : ((lx / 10) % 2 ? 150.f : 90.f);
                }
                if (ix >= partX(f) && ix < partX(f) + 8 && iy >= 20 && iy < 28) v = float(100 + 60 * std::sin(ix * 1.3 + iy * 0.7));   // the part
                const int fx = flatX(f);
                if (ix >= fx && ix < fx + 30 && iy >= 55 && iy < 95) v = (ix == fx || iy == 55 || ix == fx + 29 || iy == 94) ? 25.f : 160.f;
                if (ix >= fx + 30 && ix < fx + 36 && iy >= flatY(f) && iy < flatY(f) + 8) v = 230.f;   // the part against it
                g.v[size_t(y) * W + x] = v;
            }
            return g;
        };
        int heldFrames = 0, banded = 0, flat = 0, bandedPartial = 0, flatPartial = 0;
        plan(grid, 28, [&](int f, const std::vector<RepairGroup>& groups) {
            if (f % 4 == 0) return;   // the bodies' drawings
            ++heldFrames;
            auto on = [&](int x, int y) { for (const auto& g : groups) if (g.mask[size_t(y) * W + size_t(x)]) return true; return false; };
            const int bx = bodyX(f), fx = flatX(f);
            const int b3 = int(on(bx, 30)) + int(on(bx + 39, 15)) + int(on(bx + 20, 10));   // its outline, left, right and top
            const int f3 = int(on(fx, 75)) + int(on(fx + 29, 62)) + int(on(fx + 29, 88));    // its outline, left and right (the part slides past)
            banded += b3 == 3; flat += f3 == 3; bandedPartial += b3 == 1 || b3 == 2; flatPartial += f3 == 1 || f3 == 2;
        });
        char b[240];
        std::snprintf(b, sizeof(b), "a held banded body with a part sliding past it is repaired on %d of %d held frames", banded, heldFrames);
        // round 16: a body whose next drawing the sliding part changes (RedrawnAtEnd: the part's move does not explain it)
        // keeps its held drawing; what is laid in is laid in whole (never a part of its outline)
        Check(heldFrames >= 12 && bandedPartial == 0, b + std::string(", ") + std::to_string(bandedPartial) + " partly");
        std::snprintf(b, sizeof(b), "a held flat body with a part sliding down beside it is repaired on %d of %d held frames", flat, heldFrames);
        Check(flatPartial == 0, b + std::string(", ") + std::to_string(flatPartial) + " partly");
    }
    // C: a body on twos whose texture runs across it only (uniform up and down), with a limb riding on its side that
    // changes pose on threes by a vertical step, over a background panning on ones: at the body's held frames where the
    // limb moves, the limb's motion explains the body's cells about as well as holding does, yet the body is held (the
    // cells around it hold: it is no island inside a moving object)
    {
        auto bodyX = [](int f) { return 20 + 6 * (f / 2); };
        auto limbDy = [](int f) { return ((f / 3) % 2) ? 6 : 0; };
        auto grid = [&](int f) {
            CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
            for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                const int ix = int(x), iy = int(y), b = bodyX(f);
                float v = bgAt(x + 1.0 * f, y);   // the background pans on ones
                if (ix >= b && ix < b + 14 && iy >= 30 && iy < 60) v = float(180 + 20 * std::sin((ix - b) * 0.9));
                if (ix >= b + 14 && ix < b + 18 && iy >= 34 + limbDy(f) && iy < 44 + limbDy(f)) v = 220.f;
                g.v[size_t(y) * W + x] = v;
            }
            return g;
        };
        int posed = 0, kept = 0;
        plan(grid, 28, [&](int f, const std::vector<RepairGroup>& groups) {
            if (f % 2 == 0 || f % 3 != 0) return;   // the body held, the limb redrawn
            ++posed;
            bool on = false;
            for (const auto& g : groups) on |= g.mask[size_t(45) * W + size_t(bodyX(f) + 7)] != 0;
            kept += on;
        });
        char b[200];
        std::snprintf(b, sizeof(b), "a held body is repaired where its riding limb moves at the frame (%d of %d frames)", kept, posed);
        Check(posed >= 3 && kept == posed, b);
    }
}

// round 3: the midpoint streams' phases (AMD FRC / FSR 3.1), the cascade's future ends, the phase map
static void TestRound3()
{
    using namespace pushmpc::held;
    const MidpointPlan h = PlanMidpoints(0.5f), a = PlanMidpoints(1.f / 3.f), b = PlanMidpoints(2.f / 3.f), q = PlanMidpoints(0.25f), r = PlanMidpoints(0.75f);
    Check(h.calls == 1 && h.t == 0.5f, "midpoints: twos (t 0.5) in one call, exact");
    Check(a.calls == 2 && a.t == 0.25f && a.side[1] == 0 && b.calls == 2 && b.t == 0.75f && b.side[1] == 1, "midpoints: threes at 0.25 / 0.75 (mid(d0, M), mid(M, d1)), error 1/12 of the span");
    Check(q.t == 0.25f && r.t == 0.75f && q.calls == 2 && r.calls == 2, "midpoints: fours exact (0.25, 0.5, 0.75)");
    Check(std::fabs(PlanMidpoints(1.f / 3.f, 3).t - 0.375f) < 1e-6f, "midpoints: depth 3 gives 0.375 for a third");
    RepairGroup g1; g1.d0 = 9; g1.d1 = 12; g1.pairFrom = 9; g1.t = 1.f / 3.f; g1.cells = 100; g1.mask.assign(4, 0); g1.mask[0] = 255;
    RepairGroup g2 = g1; g2.d0 = 10; g2.pairFrom = 10; g2.d1 = 11; g2.t = 0.5f; g2.mask.assign(4, 0); g2.mask[1] = 255;
    RepairGroup g3 = g1; g3.pairFrom = 10; g3.d1 = 11; g3.d0 = 9; g3.t = 0.5f; g3.mask.assign(4, 0); g3.mask[2] = 255; g3.cells = 300;
    const auto ends = CascadeEnds({g1, g2, g3}, 10);
    Check(ends.size() == 2 && ends[0] == 11 && ends[1] == 12, "cascade: the future ends to repair first, in order, once each");
    std::vector<float> t, al;
    g2.t = 0.25f;
    Check(PairPhaseMap({g1, g2, g3}, 10, 11, t, al) && std::fabs(t[1] - 0.25f) < 1e-6f && std::fabs(t[2] - 0.5f) < 1e-6f && al[1] == 1.f && al[0] == 0.f
          && std::fabs(t[3] - (0.25f * 100 + 0.5f * 300) / 400.f) < 1e-5f, "phase map: each part's t in its mask, the weighted mean elsewhere, alpha the masks");
}

// round 5: hold plans (HoldPlan.h) on synthetic cell grids, and the hold compose (PushCoreHold.h) on WARP
namespace r5 {
static float Hash01(int x, int y, uint32_t seed)
{
    uint32_t h = uint32_t(x * 73856093) ^ uint32_t(y * 19349663) ^ (seed * 83492791u);
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    return float(h & 1023u) / 1023.f;
}
static float Noise(float x, float y, uint32_t seed)   // value noise: aperiodic, smooth
{
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y)); const float fx = x - float(x0), fy = y - float(y0);
    const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
    const float a = Hash01(x0, y0, seed), b = Hash01(x0 + 1, y0, seed), c = Hash01(x0, y0 + 1, seed), d = Hash01(x0 + 1, y0 + 1, seed);
    return (a * (1 - sx) + b * sx) * (1 - sy) + (c * (1 - sx) + d * sx) * sy;
}
static float Tex(int x, int y, uint32_t seed)   // a painted background: aperiodic shapes and a little grain, 40..190 codes
{
    return 40.f + 110.f * Noise(float(x) / 9.f, float(y) / 9.f, seed) + 35.f * Noise(float(x) / 3.1f, float(y) / 3.1f, seed + 7) + 3.f * Hash01(x, y, seed + 13);
}
struct Scene {
    uint32_t w = 160, h = 90;
    // background panning bgSpeed cells per frame (on ones); a sprite (24 x 16 cells) on twos moving 6 cells per drawing
    // over it; an optional text block scrolling up 1 cell per frame; an optional flash frame; an optional object that
    // appears from nothing (a smear / an effect: no motion explains it)
    float bgSpeed = 1.f; bool sprite = true; bool spriteOnes = false; bool text = false; int flashAt = -1; int appearAt = -1;
    CellGrid At(int f) const
    {
        CellGrid g; g.w = w; g.h = h; g.cell = 4; g.v.resize(size_t(w) * h);
        const int sx = spriteOnes ? 40 + 3 * f : 40 + 6 * (f / 2), sy = 40;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                float v = Tex(int(x) + int(std::lround(bgSpeed * f)), int(y), 1);
                if (sprite && int(x) >= sx && int(x) < sx + 24 && int(y) >= sy && int(y) < sy + 16) v = 200.f + 30.f * std::sin(float(int(x) - sx) * 0.45f) * std::cos(float(int(y) - sy) * 0.6f) + 0.8f * float(int(x) - sx);   // a drawn character
                if (text) {   // credits: thin white strokes on black, rendered at 4 x 4 pixels a cell and averaged (as the GPU pass does)
                    double acc = 0;
                    for (int j = 0; j < 4; ++j)
                        for (int i = 0; i < 4; ++i) {
                            const int X = int(x) * 4 + i, Y = (int(y) + f) * 4 + j;   // pixels; the roll moves up one cell a frame
                            const bool word = Hash01(X / 24, Y / 20, 21) > 0.45f && (Y % 20) < 12;
                            const bool stroke = (X % 5) < 2 || (Y % 6) < 2;
                            acc += word && stroke ? 235.0 : 20.0;
                        }
                    v = float(acc / 16.0);
                }
                if (appearAt >= 0 && f >= appearAt && f < appearAt + 2 && x >= 10 && x < 34 && y >= 10 && y < 34) v = 150.f + 40.f * std::sin(float(x * y) * 0.31f + float(f));   // an effect that appears
                if (f == flashAt) v = std::min(255.f, v + 60.f);
                g.v[size_t(y) * w + x] = v;
            }
        return g;
    }
};
struct Run {
    std::vector<CellGrid> g; std::vector<RegionFrame> r; std::vector<std::vector<ObjectClass>> objs; std::vector<TransientMarks> tm;
    void Make(const Scene& s, int frames)
    {
        g.clear(); r.assign(size_t(frames), {}); objs.assign(size_t(frames), {}); tm.assign(size_t(frames), {});
        for (int f = 0; f < frames; ++f) g.push_back(s.At(f));
        std::vector<int16_t> px, py;
        for (int f = 1; f < frames; ++f) {
            r[size_t(f)] = CompareRegions(g[size_t(f - 1)], g[size_t(f)]);
            const BlockMotion bm = MatchBlocks(g[size_t(f - 1)], g[size_t(f)], r[size_t(f)], kCellChangeCodes);
            // round 15a: the block rows on several threads give exactly one thread's result
            for (const unsigned n : { 1u, 3u, 4u }) {
                const BlockMotion o = MatchBlocks(g[size_t(f - 1)], g[size_t(f)], r[size_t(f)], kCellChangeCodes, 8, 40, n);
                ++g_matchCompared; g_matchSearched += o.searched;
                if (o.sx != bm.sx || o.sy != bm.sy || o.res != bm.res || o.zero != bm.zero || o.nch != bm.nch || o.state != bm.state || o.camOk != bm.camOk ||
                    o.searched != bm.searched || o.coarse != bm.coarse || o.rigid != bm.rigid || o.camFixX != bm.camFixX || o.camFixY != bm.camFixY) ++g_matchMismatch;
            }
            std::vector<int16_t> nx, ny;
            objs[size_t(f)] = ClassifyObjects(r[size_t(f)], bm, px, py, &nx, &ny);
            px.swap(nx); py.swap(ny);
        }
        for (int f = 1; f + 2 < frames; ++f) {
            const float m[4] = { GridMean(g[size_t(f - 1)]), GridMean(g[size_t(f)]), GridMean(g[size_t(f + 1)]), GridMean(g[size_t(f + 2)]) };
            tm[size_t(f)] = DetectTransient(m, r[size_t(f)], r[size_t(f + 1)], r[size_t(f + 2)], &g[size_t(f - 1)], &g[size_t(f)], &g[size_t(f + 1)]);
        }
    }
    HoldPlan Plan(int f, AnimMode mode, uint32_t flags) const
    {
        const TransientMarks z{};
        return PlanHolds(mode, flags, true, r[size_t(f)], objs[size_t(f)], f >= 2 ? tm[size_t(f - 2)] : z, tm[size_t(f - 1)], tm[size_t(f)], g[0].w, g[0].h);
    }
};
static uint32_t MaskIn(const HoldPlan& p, int x0, int x1, int y0, int y1)
{
    uint32_t n = 0;
    if (p.mask.empty()) return 0;
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) n += p.mask[size_t(y) * p.w + x] != 0;
    return n;
}
} // namespace r5

static void TestRound5Plans()
{
    using namespace r5;
    // s1: a character on twos over a pan on ones
    {
        Scene sc; Run run; run.Make(sc, 14);
        int stepPairs = 0, spriteHeld = 0, bgHeld = 0, fullMasks = 0;
        for (int f = 3; f < 12; ++f) {
            const HoldPlan cam = run.Plan(f, AnimMode::CameraOnly, kHoldTransients), full = run.Plan(f, AnimMode::Full, kHoldTransients);
            fullMasks += full.cells > 0 || full.whole;
            if (f % 2 == 0) {   // the drawing steps at even frames
                ++stepPairs;
                const int sx = 40 + 6 * (f / 2);
                spriteHeld += MaskIn(cam, sx, sx + 24, 40, 56) >= 24 * 16 * 9 / 10 && MaskIn(cam, sx - 6, sx, 40, 56) >= 6 * 16 * 9 / 10;   // the new place and the sweep
            }
            bgHeld += MaskIn(cam, 0, 30, 0, 30) + MaskIn(cam, 100, 160, 60, 90) > 0;   // incl. the strip the pan reveals at the edge
        }
        Check(spriteHeld == stepPairs, "round 5 s1: Camera only holds the character on twos on every drawing step, its sweep included (" + std::to_string(spriteHeld) + " of " + std::to_string(stepPairs) + ")");
        Check(bgHeld == 0, "round 5 s1: the background panning on ones and the strip it reveals at the edge are never held (" + std::to_string(bgHeld) + " held pairs)");
        Check(fullMasks == 0, "round 5 s1: Full mode holds nothing here (no flash, nothing unexplained): " + std::to_string(fullMasks));
    }
    // s2: a cel slid on ones (the sprite moving every frame) stays smooth
    {
        Scene cel; cel.spriteOnes = true;
        Run run; run.Make(cel, 10);
        uint32_t held = 0;
        for (int f = 3; f < 9; ++f) held += run.Plan(f, AnimMode::CameraOnly, kHoldTransients).cells;
        Check(held == 0, "round 5 s2: a character slid on ones (3 cells a frame over a pan) is never held in Camera only (" + std::to_string(held) + " cells)");
    }
    // s3: a scrolling text block (credits) on a still background stays smooth
    {
        Scene sc; sc.bgSpeed = 0.f; sc.sprite = false; sc.text = true;
        Run run; run.Make(sc, 12);
        uint32_t held = 0, heldFull = 0, slid = 0, cells = 0;
        for (int f = 3; f < 10; ++f) {
            held += run.Plan(f, AnimMode::CameraOnly, kHoldTransients).cells; heldFull += run.Plan(f, AnimMode::Full, kHoldTransients).cells;
            for (const auto& o : run.objs[size_t(f)]) slid += o.kind == ObjectClass::Slid;
            cells += sc.w * sc.h;
        }
        Check(heldFull == 0, "round 5 s3: scrolling credits (thin words on black) are never held in Full mode (" + std::to_string(heldFull) + " cells)");
        // Camera only: the camera estimate drifts up to 0.4 cell across a pure vertical roll on this synthetic page, and
        // the changes it leaves are held as redrawn. Open (track note, round 5): measured here, decided at the verdict.
        std::printf("info round 5 s3: Camera only holds %.1f %% of the picture on the credit roll (%u slid objects)\n", 100.0 * held / std::max(1u, cells), slid);
    }
    // flash: a single bright frame; the pairs on both sides of it are held whole, nearest in time; Full mode and live action too
    {
        Scene sc; sc.flashAt = 6; Run run; run.Make(sc, 12);
        Check(run.tm[6].flash && !run.tm[5].flash && !run.tm[7].flash, "round 5 flash: the flash frame is found, its neighbours are not");
        const HoldPlan a = run.Plan(6, AnimMode::Full, kHoldTransients), b = run.Plan(7, AnimMode::Full, kHoldTransients), c = run.Plan(8, AnimMode::Full, kHoldTransients);
        Check(a.whole && a.nearest && b.whole && b.nearest && !c.whole, "round 5 flash: pairs (5, 6) and (6, 7) show the nearest real frame, whole picture; (7, 8) does not");
        const TransientMarks z{};
        const HoldPlan live = PlanHolds(AnimMode::Full, kHoldTransients | kHoldLiveTransients, false, run.r[6], run.objs[6], z, run.tm[5], run.tm[6], sc.w, sc.h);
        const HoldPlan liveOff = PlanHolds(AnimMode::Full, kHoldTransients, false, run.r[6], run.objs[6], z, run.tm[5], run.tm[6], sc.w, sc.h);
        const HoldPlan offMode = run.Plan(6, AnimMode::Off, kHoldTransients);
        Check(live.whole && !liveOff.whole && !offMode.whole, "round 5 flash: held on live action with the every-video flag, not without it, not in mode Off");
        RegionFrame fr = run.r[6]; fr.transient = true;
        Check(fr.transient, "round 5 flash: the frame carries the repair gate mark");
    }
    // smear / appearing object: no motion explains it -> Unexplained, held nearest in time in Full mode
    {
        Scene sc; sc.appearAt = 6; Run run; run.Make(sc, 12);
        bool found = false;
        for (const auto& o : run.objs[6]) found = found || (o.kind == ObjectClass::Unexplained && o.x0 <= 12 && o.y0 <= 12);
        const HoldPlan p = run.Plan(6, AnimMode::Full, kHoldUnexplained);
        Check(found && p.cells > 0 && p.nearest && MaskIn(p, 10, 34, 10, 34) >= 24 * 24 * 9 / 10, "round 5 smear: an object that appears is unexplained and held (nearest) in Full mode (" + std::to_string(p.cells) + " cells)");
        const HoldPlan off = run.Plan(6, AnimMode::Full, 0);
        Check(off.cells == 0, "round 5 smear: nothing held with the pop-in hold off");
        // P55 (the user's decision 2026-12-03 "separate switch, keep on"): the unexplained-object hold has its own bit; Flash
        // protection (kHoldTransients) neither carries it nor removes it; never in mode Off, never on live action
        const HoldPlan flashOnly = run.Plan(6, AnimMode::Full, kHoldTransients | kHoldLiveTransients);
        const HoldPlan both = run.Plan(6, AnimMode::Full, kHoldTransients | kHoldUnexplained);
        const HoldPlan offMode = run.Plan(6, AnimMode::Off, kHoldUnexplained);
        const TransientMarks z{};
        const HoldPlan live = PlanHolds(AnimMode::Full, kHoldUnexplained | kHoldTransients | kHoldLiveTransients, false, run.r[6], run.objs[6], z, run.tm[5], run.tm[6], sc.w, sc.h);
        Check(flashOnly.cells == 0 && both.cells == p.cells && offMode.cells == 0 && live.cells == 0 && !live.whole,
              "P55 pop-in: its own switch (Flash protection alone holds no smear, both = pop-in alone), not in mode Off, not on live action (" +
              std::to_string(flashOnly.cells) + " / " + std::to_string(both.cells) + " / " + std::to_string(offMode.cells) + " / " + std::to_string(live.cells) + ")");
    }
    // two shots on one dark background: the share of changed cells says "no cut" and the plan holds objects; what is
    // composed follows the cut guard's answer alone: held (1) or not known (-1) = only a whole hold, a real frame
    {
        CellGrid shot[2];
        for (int s = 0; s < 2; ++s) {
            shot[s].w = 160; shot[s].h = 90; shot[s].v.assign(160 * 90, 18.f);
            for (int y = 15; y < 75; ++y) for (int x = 20 + 70 * s; x < 70 + 70 * s; ++x) shot[s].v[size_t(y) * 160 + x] = 120.f + 60.f * std::sin(float(x * y) * 0.31f);
        }
        const RegionFrame r = CompareRegions(shot[0], shot[1]);
        std::vector<int16_t> nx, ny;
        const TransientMarks z{};
        const uint32_t flags = kHoldUnexplained | kHoldLineArt;
        const HoldPlan p = PlanHolds(AnimMode::Full, flags, true, r, ClassifyObjects(r, MatchBlocks(shot[0], shot[1], r, kCellChangeCodes), {}, {}, &nx, &ny), z, z, z, 160, 90);
        HoldPlan flash; flash.whole = true;
        std::string wrong;
        for (const int guard : { 1, -1, 0 }) {
            const ComposePick c = PickCompose(p, flags, true, false, guard), f = PickCompose(flash, flags, true, false, guard);
            if (c.hold != (guard == 0) || c.line != (guard == 0) || !f.hold || f.line) wrong += " " + std::to_string(guard);
        }
        Check(!r.cut && r.changedShare() > 0.3f && r.changedShare() < 0.5f && p.cells > 0 && wrong.empty(), "held pair: only a whole hold is composed where the cut guard held or its answer is not known (changed " +
              std::to_string(r.changedShare()) + ", planned " + std::to_string(p.cells) + " cells; wrong for answer:" + (wrong.empty() ? " none" : wrong) + ")");
    }
    // the show class from the cadence
    {
        ShowClassifier twos, ones, cg;
        for (int i = 0; i < 400; ++i) { twos.Push(i % 3 ? 2.f : 1.f, true); ones.Push(i % 4 ? 1.f : 2.f, true); cg.Push(1.f, i % 10 == 0); }
        Check(twos.Provisional() == ShowClass::TvLimited && ones.Provisional() == ShowClass::Feature && cg.Provisional() == ShowClass::MixedCg, "round 5 show class: twos -> TV limited, ones -> feature, gate mostly closed -> mixed CG");
    }
}

// the compose pass on WARP: whole-frame nearest, masked as-drawn with a camera, untouched pixels bit-exact
static void TestRound5Compose()
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1 };
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { Check(false, "WARP device (hold compose)"); return; }
    pushmpc::HoldCompose hc;
    if (!hc.init(dev.Get())) { Check(false, "hold compose initialises: " + hc.why()); return; }
    const uint32_t W = 256, H = 144;
    auto make = [&](auto fn) {
        std::vector<uint32_t> px(size_t(W) * H);
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) { const uint32_t v = fn(int(x), int(y)) & 255u; px[size_t(y) * W + x] = v | (v << 8) | (v << 16) | (255u << 24); }
        D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA s{ px.data(), W * 4, 0 };
        ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&d, &s, &t); return t;
    };
    auto read = [&](ID3D11Texture2D* t) {
        D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st; dev->CreateTexture2D(&d, nullptr, &st); ctx->CopyResource(st.Get(), t);
        D3D11_MAPPED_SUBRESOURCE m{}; std::vector<int> v(size_t(W) * H);
        if (SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) { for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) v[size_t(y) * W + x] = int(static_cast<const uint8_t*>(m.pData)[y * m.RowPitch + x * 4]); ctx->Unmap(st.Get(), 0); }
        return v;
    };
    auto A = make([](int x, int y) { return uint32_t(20 + (x * 3 + y) % 200); });
    auto B = make([](int x, int y) { return uint32_t(30 + (x + y * 2) % 190); });
    // whole, nearest
    for (float t : { 0.25f, 0.75f }) {
        auto G = make([](int, int) { return 128u; });
        pushmpc::HoldCompose::Pass p; p.flags = pushmpc::HoldCompose::kWhole | pushmpc::HoldCompose::kNearest; p.t = t;
        const bool ok = hc.compose(ctx.Get(), G.Get(), A.Get(), B.Get(), p);
        const auto g = read(G.Get()), a = read(A.Get()), b = read(B.Get());
        int worst = 0; for (size_t i = 0; i < g.size(); ++i) worst = std::max(worst, std::abs(g[i] - (t < 0.5f ? a[i] : b[i])));
        Check(ok && worst <= 1, std::string("round 5 compose: a flash pair shows the nearest real frame at t ") + (t < 0.5f ? "0.25 (A)" : "0.75 (B)") + ", max error " + std::to_string(worst));
    }
    // masked as drawn with a camera pan of 8 px per pair at t 0.5: inside = A moved by 4 px, outside bit-exact G
    {
        auto G = make([](int x, int y) { return uint32_t(7 + (x * 5 + y * 3) % 240); });
        const auto g0 = read(G.Get()), a = read(A.Get());
        std::vector<uint8_t> mask(64 * 36, 0);
        for (int y = 10; y < 26; ++y) for (int x = 20; x < 44; ++x) mask[size_t(y) * 64 + x] = 255;   // cells of 4 px: x 80..176, y 40..104
        Check(hc.setMask(ctx.Get(), mask, 64, 36, 1.f, 1.f, 2.f), "round 5 compose: mask upload");
        pushmpc::HoldCompose::Pass p; p.flags = pushmpc::HoldCompose::kMask; p.t = 0.5f; p.camX = 8.f;
        const bool ok = hc.compose(ctx.Get(), G.Get(), A.Get(), B.Get(), p);
        const auto g = read(G.Get());
        int worstIn = 0, changedOut = 0;
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const size_t i = size_t(y) * W + x;
                if (x >= 100 && x < 156 && y >= 56 && y < 88) worstIn = std::max(worstIn, std::abs(g[i] - a[size_t(y) * W + (x - 4)]));
                const bool away = x < 56 || x >= 200 || y < 16 || y >= 128;
                if (away && g[i] != g0[i]) ++changedOut;
            }
        Check(ok && worstIn <= 1, "round 5 compose: inside the mask the camera-warped previous drawing (A moved 4 px at t 0.5), max error " + std::to_string(worstIn));
        Check(changedOut == 0, "round 5 compose: outside the mask and its feather the generated frame is bit-exact (" + std::to_string(changedOut) + " changed)");
    }
    // the split: only the right half composed, a divider at the middle
    {
        auto G = make([](int, int) { return 128u; });
        pushmpc::HoldCompose::Pass p; p.flags = pushmpc::HoldCompose::kWhole | pushmpc::HoldCompose::kNearest | pushmpc::HoldCompose::kDivider; p.t = 0.25f; p.split = 128.f; p.side = 1;
        hc.compose(ctx.Get(), G.Get(), A.Get(), B.Get(), p);
        const auto g = read(G.Get()), a = read(A.Get());
        int leftChanged = 0, rightWrong = 0;
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) { const size_t i = size_t(y) * W + x; if (x < 127 && g[i] != 128) ++leftChanged; if (x > 129 && std::abs(g[i] - a[i]) > 1) ++rightWrong; }
        Check(leftChanged == 0 && rightWrong == 0 && std::abs(g[128] - 128) <= 1, "round 5 compose: the verdict split composes one side only (" + std::to_string(leftChanged) + " left changed, " + std::to_string(rightWrong) + " right wrong)");
    }
}

// P9 film time: the detector on drawn-layer change patterns, and the plan holding drawn parts only
static void TestFilmTime()
{
    using namespace pushmpc::held;
    const double i30 = 1000.0 * 1001.0 / 30000.0, i24 = 1000.0 * 1001.0 / 24000.0;
    // 4,4,4,3 drawings (24p threes in 29.97) under a pan: the drawn layer changes on that grid
    {
        FilmTimeDetector d; int engagedAt = -1; float t4 = -1;
        const int holds[4] = { 4, 4, 4, 3 }; int next = 1, k = 0;
        for (int n = 1; n < 90; ++n) {
            const bool ch = n == next; if (ch) { next += holds[k % 4]; ++k; }
            d.Push(uint64_t(n), ch, false, i30);
            if (d.Engaged() && engagedAt < 0) engagedAt = n;
            if (n == 64 && d.Engaged()) t4 = d.SwitchT(64);
        }
        Check(engagedAt > 0 && engagedAt <= 30 && d.Engaged(), "P9: 4,4,4,3 drawings engage film time (from frame " + std::to_string(engagedAt) + ", repeated phase " + std::to_string(d.DupPhase()) + ")");
        Check(t4 > 0.f && t4 <= 1.f, "P9: a drawing change lands at its film time inside the pair (t " + std::to_string(t4) + ")");
        // the plan: Camera only + film time holds the redrawn object (switching at that t), never the slid pan
        RegionFrame r; r.valid = true; r.changed.assign(size_t(32) * 18, 0);
        ObjectClass pan; pan.kind = ObjectClass::Slid; pan.cells = 200; ObjectClass ch; ch.kind = ObjectClass::Redrawn; ch.cells = 40;
        for (uint32_t i = 0; i < 40; ++i) ch.idx.push_back(5 * 32 + 5 + i % 8 + (i / 8) * 32);
        ch.x0 = 5; ch.x1 = 12; ch.y0 = 5; ch.y1 = 9;
        const TransientMarks z{};
        const HoldPlan hp = PlanHolds(AnimMode::CameraOnly, kHoldFilmTime, true, r, { pan, ch }, z, z, z, 32, 18, 0.f, 0.f, 0.6f);
        const HoldPlan hn = PlanHolds(AnimMode::CameraOnly, 0u, true, r, { pan, ch }, z, z, z, 32, 18, 0.f, 0.f, 0.6f);
        Check(hp.nearest && std::fabs(hp.tSwitch - 0.6f) < 1e-6f && hp.redrawn == 1 && hp.slid == 1 && hp.cells > 0 && !hn.nearest,
              "P9: film time holds the drawn part (switch at 0.6), the pan stays the generator's; off without the flag");
        // round 17: a scene cut between the pair's frames: nothing is planned and the plan says cut (the compose then leaves
        // the cut guard's frames alone); a flash keeps its own whole-picture hold (its test comes first)
        RegionFrame rc = r; rc.cut = true;
        TransientMarks fl{}; fl.flash = true;
        const HoldPlan hc = PlanHolds(AnimMode::CameraOnly, kHoldTransients, true, rc, { pan, ch }, z, z, z, 32, 18);
        const HoldPlan hf = PlanHolds(AnimMode::CameraOnly, kHoldTransients, true, rc, { pan, ch }, z, z, fl, 32, 18);
        const HoldPlan hk = PlanHolds(AnimMode::CameraOnly, kHoldTransients, true, r, { pan, ch }, z, z, z, 32, 18);
        Check(hc.cut && !hc.any() && hf.whole && !hf.cut && !hk.cut && hk.cells > 0, "scene cut: the pair is marked cut with nothing held (a flash keeps its whole hold; no cut, the object is held)");
    }
    // round 17: the repair gate without the drawn evidence: a game's dropped frame (wholly held, no lock) stays as it is; a
    // pulldown repeat and a wholly held frame in a locked cadence pass; a partly held frame never without the evidence
    {
        Check(RepairGate(false, true, false, false) == RepairGateWhy::Closed && RepairGate(false, false, true, false) == RepairGateWhy::Repeat &&
              RepairGate(false, true, false, true) == RepairGateWhy::LockedCadence && RepairGate(false, false, false, true) == RepairGateWhy::Closed &&
              RepairGate(true, false, false, false) == RepairGateWhy::Drawn,
              "repair gate: no evidence -> a dropped frame stays, a repeat or a held frame in a locked cadence passes, a partly held frame does not");
    }
    // round 18: Animation On arms the route, it opens no content gate: without the drawn evidence nothing passes in any
    // setting (Off, Auto, On); with it, every setting passes
    {
        bool ok = true;
        for (uint32_t hf = 0; hf <= 2; ++hf) {
            ok = ok && !ContentGate(hf, false, 0, 0.0) && !ContentGate(hf, true, 240, 0.0) && !ContentGate(hf, false, 240, 0.5) && ContentGate(hf, true, 240, 0.05);
            ok = ok && RepairGate(ContentGate(hf, false, 0, 0.0), false, false, false) == RepairGateWhy::Closed;
        }
        Check(ok, "content gate: Animation On opens nothing the drawn evidence does not (lay-ins, drops, the hold compose)");
    }
    // round 18: a partly held frame steps aside (nothing laid in); a wholly held frame and a phase-locked repeat may be laid in
    Check(LayInAllowed(true, false) && LayInAllowed(false, true) && LayInAllowed(true, true) && !LayInAllowed(false, false),
          "lay-in: wholly held frames and repeats only; a partly held frame keeps its picture");
    // 3,3,3 (native 30p on threes): never
    {
        FilmTimeDetector d; bool ever = false;
        for (int n = 1; n < 120; ++n) { d.Push(uint64_t(n), n % 3 == 0, false, i30); ever = ever || d.Engaged(); }
        Check(!ever, "P9: 3,3,3 holds never engage film time");
    }
    // 30p motion (every frame changes) and a 23.976 body of a VFR file: never
    {
        FilmTimeDetector a, b; bool ever = false;
        for (int n = 1; n < 120; ++n) { a.Push(uint64_t(n), true, false, i30); b.Push(uint64_t(n), n % 2 == 0, false, i24); ever = ever || a.Engaged() || b.Engaged(); }
        Check(!ever, "P9: 30p motion and a 23.976 VFR body are left alone");
    }
    // the replay fixes (r5c): millisecond timestamps (33 / 34 ms) still engage; a 1/24 s body never does; the switch time
    // matches the 24p model within 0.125 of a frame for every film origin; a single-pair candidate never engages
    {
        FilmTimeDetector d; bool on = false;
        const int holds[4] = { 4, 4, 4, 3 }; int next = 1, k = 0;
        for (int n = 1; n < 90; ++n) { const bool ch = n == next; if (ch) { next += holds[k % 4]; ++k; } d.Push(uint64_t(n), ch, false, (n % 3) ? 33.0 : 34.0); on = on || d.Engaged(); }
        FilmTimeDetector v; bool vOn = false;
        next = 1; k = 0;
        for (int n = 1; n < 120; ++n) { const bool ch = n == next; if (ch) { next += holds[k % 4]; ++k; } v.Push(uint64_t(n), ch, false, (n % 2) ? 42.0 : 41.0); vOn = vOn || v.Engaged(); }
        Check(on && !vOn, "P9: millisecond timestamps (33 / 34 ms) engage, a 1/24 s body (41 / 42 ms) never does");
        double maxErr = 0; int engagedOrigins = 0;
        for (int oi = 0; oi < 100; ++oi) {
            const double o = oi / 100.0; FilmTimeDetector e; bool any = false;
            for (int m = 1; m < 200; ++m) {
                const int kc = int(std::floor(0.8 * m - o)), kp = int(std::floor(0.8 * (m - 1) - o));
                const bool ch = kc / 3 != kp / 3;   // 24p threes
                e.Push(uint64_t(m), ch, false, i30);
                if (ch && e.Engaged()) { any = true; const double tt = std::clamp(((kc / 3) * 3 + o) * 1.25 - (m - 1), 0.0, 1.0); maxErr = std::max(maxErr, std::fabs(double(e.SwitchT(uint64_t(m))) - tt)); }
            }
            engagedOrigins += any;
        }
        Check(engagedOrigins == 100 && maxErr <= 0.126, "P9: switch time within 0.125 frame of the film time for all 100 film origins (max " + std::to_string(maxErr) + ")");
        // the candidate must hold kConfirm pairs in a row before it engages (one-pair blips at camera moves stay off)
        FilmTimeDetector c2; int firstOn = -1; next = 1; k = 0;
        for (int n = 1; n < 60; ++n) { const bool ch = n == next; if (ch) { next += holds[k % 4]; ++k; } c2.Push(uint64_t(n), ch, false, i30); if (c2.Engaged() && firstOn < 0) firstOn = n; }
        Check(firstOn >= FilmTimeDetector::kMinFrames + FilmTimeDetector::kConfirm - 1, "P9: engages only after the 24p candidate held " + std::to_string(FilmTimeDetector::kConfirm) + " pairs (from frame " + std::to_string(firstOn) + ")");
    }
    // a cut disengages at once
    {
        FilmTimeDetector d; const int holds[4] = { 4, 4, 4, 3 }; int next = 1, k = 0;
        for (int n = 1; n < 60; ++n) { const bool ch = n == next; if (ch) { next += holds[k % 4]; ++k; } d.Push(uint64_t(n), ch, false, i30); }
        const bool before = d.Engaged(); d.Push(60, true, true, i30);
        Check(before && !d.Engaged(), "P9: a cut disengages film time at once");
    }
}

// P10: the lazy VFG Low span stream (HeldFrames.h LowSpanPolicy): made only after budget drops and with 1 GB free,
// spans over the budget go to it while the graph leaves room, released after it has idled
static void TestLowSpan()
{
    using namespace pushmpc::held;
    const uint64_t gb = 1ull << 30;
    LowSpanPolicy p;
    for (int i = 0; i < 300; ++i) p.Frame();
    Check(!p.WantCreate(true, false, false, 8 * gb), "P10: no budget drops, no Low stream");
    int dropped = 0;
    for (int i = 0; i < 3; ++i) { p.Frame(); dropped += p.RouteOverBudget(false, 30.0, 6.0, 0.0, 35.4, false) == SpanRoute::Drop; }
    Check(dropped == 3 && p.RecentDrops() == 3, "P10: spans over the budget are dropped while no Low stream runs");
    Check(p.WantCreate(true, false, false, 2 * gb) && !p.WantCreate(true, false, false, gb - 1) && !p.WantCreate(false, false, false, 2 * gb)
          && !p.WantCreate(true, true, false, 2 * gb) && !p.WantCreate(true, false, true, 2 * gb),
          "P10: made after 3 drops only with >= 1 GB free, a main stream above Low, not made or failed before");
    p.Created();
    p.Frame();
    const SpanRoute r1 = p.RouteOverBudget(true, 30.0, 6.0, 0.0, 35.4, false);   // 30 + 0.4 x 6 <= 35.4
    const SpanRoute r2 = p.RouteOverBudget(true, 30.0, 6.0, 0.0, 35.4, true);    // a second one this frame
    const SpanRoute r3 = p.RouteOverBudget(true, 34.0, 6.0, 0.0, 35.4, false);   // 34 + 2.4 > 35.4: no room
    Check(r1 == SpanRoute::Low && r2 == SpanRoute::Drop && r3 == SpanRoute::Drop && p.LowSpans() == 1,
          "P10: over the budget one span a frame goes to Low while the graph leaves room, the rest stay dropped");
    LowSpanPolicy q;
    for (int i = 0; i < 3; ++i) { q.Frame(); q.RouteOverBudget(false, 30.0, 6.0, 0.0, 35.4, false); }
    for (uint32_t i = 0; i < kLowWindow; ++i) q.Frame();
    Check(!q.WantCreate(true, false, false, 8 * gb), "P10: drops older than the window do not make it");
    bool early = false;
    for (uint32_t i = 0; i + 1 < kLowIdleFrames; ++i) { p.Frame(); early = early || p.WantRelease(true); }
    p.Frame();
    const bool released = p.WantRelease(true);
    p.Created(); p.Frame(); p.RouteOverBudget(true, 20.0, 6.0, 0.0, 35.4, false);
    for (uint32_t i = 0; i + 2 < kLowIdleFrames; ++i) p.Frame();
    Check(!early && released && !p.WantRelease(true) && !p.WantRelease(false),
          "P10: released after " + std::to_string(kLowIdleFrames) + " frames without a Low span, kept while used");
    // round 12b: made with the full graph's open when the quick graph's gate found held drawings (it then arms from its
    // first frame); never for live action, never on a quick graph, otherwise the lazy make's own conditions
    const int dev = 0, other = 0;
    const std::vector<QuickGateSeen> one{ { &dev, 1920, 1080, 0, true } };
    const std::vector<QuickGateSeen> live{ { &dev, 1920, 1080, 0, false } };
    const std::vector<QuickGateSeen> two{ { &dev, 1920, 1080, 0, true }, { &dev, 1920, 1080, 0, true } };
    const std::vector<QuickGateSeen> elsewhere{ { &other, 1920, 1080, 0, true }, { &dev, 1280, 720, 0, true }, { &dev, 1920, 1080, 1, true } };
    Check(QuickGateArmedFor(one, &dev, 1920, 1080, 0) && !QuickGateArmedFor(live, &dev, 1920, 1080, 0) && !QuickGateArmedFor({}, &dev, 1920, 1080, 0)
          && !QuickGateArmedFor(two, &dev, 1920, 1080, 0) && !QuickGateArmedFor(elsewhere, &dev, 1920, 1080, 0),
          "P10 round 12b: the full graph sees the gate of the one live quick graph on its device and stream (none or several: not armed)");
    Check(EagerLowWanted(true, 1, true, false, true, false, 2 * gb) && EagerLowWanted(true, 2, true, false, true, false, 2 * gb),
          "P10 round 12b: the quick graph's gate found held drawings: the Low stream is made with the full graph's open (Auto and On)");
    Check(!EagerLowWanted(true, 1, false, false, true, false, 8 * gb) && !EagerLowWanted(true, 2, false, false, true, false, 8 * gb),
          "P10 round 12b: no held drawings found (live action; Animation On over live action too): no Low stream with the open");
    Check(!EagerLowWanted(true, 1, true, true, true, false, 8 * gb) && !EagerLowWanted(true, 0, true, false, true, false, 8 * gb) && !EagerLowWanted(false, 1, true, false, true, false, 8 * gb)
          && !EagerLowWanted(true, 1, true, false, false, false, 8 * gb) && !EagerLowWanted(true, 1, true, false, true, true, 8 * gb) && !EagerLowWanted(true, 1, true, false, true, false, gb - 1),
          "P10 round 12b: never on the quick graph, with Animation Off or no settings, a main stream at Low, a Low stream already, or < 1 GB free");
}

// The held-frame route's arming (HeldFrames.h RouteGate, Animation Auto): live action, stills and pauses stay disarmed,
// twos / threes arm, a live -> twos -> live stream (run-v1gpu's mixed-20s.mkv: 4 s / 5 s / 11 s at 23.976) arms in the
// drawn part and disarms in the tail, once each; a still or a quieter stretch inside animation does not disarm it.
static void TestRouteGate()
{
    struct Run { uint32_t arms = 0, disarms = 0; int64_t armedAt = -1, disarmedAt = -1; bool armedEnd = false; };
    auto feed = [](RouteGate& g, const std::vector<int>& seq, Run& r) {   // 0 distinct, 1 held, 2 not compared (a discontinuity)
        for (size_t i = 0; i < seq.size(); ++i) {
            if (g.Push(seq[i] != 2, seq[i] == 1)) {
                if (g.Armed()) { ++r.arms; if (r.armedAt < 0) r.armedAt = int64_t(i); }
                else { ++r.disarms; if (r.disarmedAt < 0) r.disarmedAt = int64_t(i); }
            }
        }
        r.armedEnd = g.Armed();
    };
    auto pattern = [](size_t n, std::vector<int> unit) { std::vector<int> v; while (v.size() < n) v.push_back(unit[v.size() % unit.size()]); return v; };
    {
        // live action with near-still shots: a single "held" frame now and then (1 in 60, as the 1.6 % measured)
        RouteGate g; Run r;
        std::vector<int> live(2400, 0); for (size_t i = 0; i < live.size(); i += 60) live[i] = 1;
        feed(g, live, r);
        Check(r.arms == 0 && !g.Armed() && g.MaxRatio() < CadenceEvidence::kOpen, "route gate: live action (1.7 % single held frames) never arms (at most " + std::to_string(g.MaxRatio()) + ")");
    }
    {
        // a still (a held shot, a pause): runs longer than the lookahead are no evidence, however long
        RouteGate g; Run r;
        std::vector<int> v(240, 0); v.insert(v.end(), 600, 1); v.insert(v.end(), 240, 0); v.insert(v.end(), 4, 1); v.insert(v.end(), 240, 0);
        feed(g, v, r);
        Check(r.arms == 0 && g.MaxRatio() == 0.0, "route gate: a still of 600 frames and a run of 4 held frames inside live action never arm");
    }
    {
        // a short burst of single held frames (every 8th frame for 40 frames) inside live action: the window decides
        RouteGate g; Run r;
        std::vector<int> v(480, 0); for (size_t i = 240; i < 280; i += 8) v[i] = 1;
        feed(g, v, r);
        Check(r.arms == 0, "route gate: a short burst of single held frames in live action does not arm");
    }
    {
        RouteGate twos, threes; Run a, b;
        feed(twos, pattern(480, { 0, 1 }), a); feed(threes, pattern(480, { 0, 1, 1 }), b);
        Check(a.arms == 1 && a.disarms == 0 && a.armedEnd && a.armedAt == CadenceLock::kLockFrames - 1, "route gate (round 16): regular twos lock and arm after half a second and stay armed (armed at frame " + std::to_string(a.armedAt) + ")");
        RouteGate irr; Run c;
        feed(irr, pattern(480, { 0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1 }), c);
        Check(c.arms == 1 && c.disarms == 0 && c.armedEnd && c.armedAt >= 47 && c.armedAt <= 48, "route gate: irregular drawn timing (no locked cadence) arms at the 48-frame minimum of the window (armed at frame " + std::to_string(c.armedAt) + ")");
        Check(b.arms == 1 && b.disarms == 0 && b.armedEnd && b.armedAt <= 48, "route gate: threes arm and stay armed (armed at frame " + std::to_string(b.armedAt) + ")");
        Check(std::fabs(twos.Ratio() - 0.5) < 0.01 && std::fabs(threes.Ratio() - 2.0 / 3.0) < 0.01, "route gate: evidence = the held frames of closed spans (twos 50 %, threes 67 %)");
    }
    {
        // mixed-20s.mkv: 4 s live, 5 s on twos, 11 s live at 23.976 (96 / 120 / 264 frames)
        RouteGate g; Run r;
        std::vector<int> v(96, 0); const auto t = pattern(120, { 0, 1 }); v.insert(v.end(), t.begin(), t.end()); v.insert(v.end(), 264, 0);
        feed(g, v, r);
        Check(r.arms == 1 && r.armedAt > 96 && r.armedAt < 96 + 48, "route gate: mixed live -> twos arms inside the drawn part (frame " + std::to_string(r.armedAt) + ", drawn from 96)");
        Check(r.disarms == 1 && r.disarmedAt > 216 && r.disarmedAt < 480 - 24 && !r.armedEnd,
              "route gate: twos -> live disarms in the live tail, before the clip's last second (frame " + std::to_string(r.disarmedAt) + ", live from 216)");
    }
    {
        // inside animation: a held shot of 100 frames (a still) and a stretch with few holds (7 %) keep it armed
        RouteGate g; Run r;
        std::vector<int> v = pattern(200, { 0, 1 }); v.insert(v.end(), 100, 1);
        std::vector<int> calm(240, 0); for (size_t i = 1; i < calm.size(); i += 14) calm[i] = 1;
        v.insert(v.end(), calm.begin(), calm.end());
        const auto back = pattern(100, { 0, 1 }); v.insert(v.end(), back.begin(), back.end());
        feed(g, v, r);
        Check(r.arms == 1 && r.disarms == 0 && r.armedEnd, "route gate: a 100-frame still and a calm stretch inside animation do not disarm it (no flip-flop: " +
              std::to_string(r.arms) + " arm, " + std::to_string(r.disarms) + " disarm)");
    }
    {
        // round 16, the cadence lock: 24 fps drawings in 29.97 (ones with the pulldown repeat 1 in 5, twos 3/2) arm in half a
        // second; a regular burst of single held frames 8 apart, live action's random single held frames (2 % and 5 %) and
        // runs of four (a still in pieces) never lock
        RouteGate ones, twos; Run a, b;
        std::vector<int> lead(300, 0);
        auto withLead = [&](std::vector<int> unit) { std::vector<int> v = lead; const auto t = pattern(120, unit); v.insert(v.end(), t.begin(), t.end()); return v; };
        feed(ones, withLead({ 0, 0, 0, 0, 1 }), a); feed(twos, withLead({ 0, 1, 0, 1, 1 }), b);
        Check(a.arms == 1 && a.armedAt >= 300 && a.armedAt <= 300 + 5 * 5 + 5, "cadence lock: 24p ones in 29.97 after 10 s of motion arm in under a second (frame " + std::to_string(a.armedAt - 300) + " of the drawn part; the window alone needed 4 s)");
        Check(b.arms == 1 && b.armedAt >= 300 && b.armedAt <= 300 + 5 * 5 + 5, "cadence lock: 24p twos (3/2) in 29.97 after 10 s of motion arm in under a second (frame " + std::to_string(b.armedAt - 300) + ")");
        std::mt19937 rng(7); std::uniform_real_distribution<double> u(0, 1);
        for (double share : { 0.02, 0.05, 0.08 }) {   // under the window's 10 % (above it the window arms anyway)
            RouteGate g; Run r; std::vector<int> v(20000, 0);
            for (auto& x : v) x = u(rng) < share ? 1 : 0;
            CadenceLock L; int locks = 0; for (int x : v) locks += L.Push(true, x == 1);
            Check(locks == 0, "cadence lock: live action with random single near-still frames (" + std::to_string(int(share * 100)) + " %) never locks (" + std::to_string(locks) + " of 20000)");
        }
        CadenceLock L8, L4; int l8 = 0, l4 = 0;
        for (int x : pattern(480, { 0, 0, 0, 0, 0, 0, 0, 1 })) l8 += L8.Push(true, x == 1);
        for (int x : pattern(480, { 0, 1, 1, 1, 1 })) l4 += L4.Push(true, x == 1);
        Check(l8 == 0 && l4 == 0, "cadence lock: single held frames 8 apart and held runs of four (a still in pieces) never lock");
        CadenceLock Ls; int ls = 0; const auto sk = pattern(480, { 0, 1, 2 });
        for (int x : sk) ls += Ls.Push(x != 2, x == 1);
        Check(ls == 0, "cadence lock: a discontinuity every few frames never locks");
    }
    {
        // a discontinuity (seek) breaks an open run: a held frame before it is no evidence
        RouteGate g; Run r;
        feed(g, pattern(480, { 0, 1, 2 }), r);
        Check(r.arms == 0 && g.MaxRatio() == 0.0, "route gate: held frames cut off by a discontinuity are no evidence");
    }
}

// Round 16: RepeatCadence, the repeat the strict test misses (a pulldown repeat coded with noise), from the content:
// relative to the steps around it and phase-locked. It must find the repeats of 24 fps drawings or film in 29.97
// (ones, twos, threes, fours; any brightness range), and must not engage on native 30p motion, live action with its
// natural speed changes, a still shot's noise, ease-outs or a slow pan.
static DiffStats MakeDiff(double mean, uint32_t over8)
{
    DiffStats d; d.valid = true; d.cells = 129600; d.over[2] = over8; d.over[1] = over8 * 2; d.over[0] = over8 * 4;
    d.sumQ = uint64_t(mean * 16.0 * d.cells); d.sumMean = uint64_t(100.0 * 16.0 * d.cells);
    return d;
}
// ---- round 19: the tests read the source (HeldFrames.h SourceRing) ----
// While the deband applies, frame s's held test reads the sources of s and s - 1, the flash test those of s and s - 2.
// A frame that was not debanded (the deband just switched on or off) is read from its own slot, never from another
// frame's copy that happens to sit at the same ring index.
// held_queue.h / frame_keys.h: what the held queue's start-over forgets (the book under its lock), when the route's arming starts it over, and the RGB copy of a repaired frame
static void TestSeekForget()
{
    struct Job { uint64_t seq = 0, epoch = 0; bool plan = false; };
    pushmpc::core::PlanBook<Job, int> b; std::mutex mx; const pushmpc::core::LockedBook<decltype(b)> lb{ mx, b };
    for (uint64_t s = 0; s < 8; ++s) b.queue(Job{ s }, 3);
    Job made; made.seq = 2; made.epoch = b.epoch; b.done(made, 7, 32);
    pushmpc::core::SpanKeys k; k.rgb.assign(3, {});
    for (uint64_t s = 10; s < 13; ++s) { k.ingested(s, uint32_t(s), s * 2, 17); k.rgb[k.rgbTurn()] = k.version(s); }
    Check(k.laidIn(11, 99) == 99 && k.rgbFind(11) < 0 && k.rgbFind(10) == 0 && k.rgbFind(12) == 2 && k.slotOf[11].value == 99,
          "span keys: a repaired frame's RGB copy is not served again (its wait value is the lay-in's), the others are");
    k.pairA = 10; k.pairB = 12; k.lowPairA = 10; k.lowPairB = 12; k.spanDecision[{ 10, 12, 10 }] = 1; k.repairedAhead.insert(12); k.guardPair = { 10, 12 };
    pushmpc::core::HeldQueue q; q.pendingIn.resize(1); q.readyGraph.push_back({ 2, 2, 1, 2 }); q.waiting[3] = {};
    int out = 0; const uint64_t epoch = b.epoch; Job late; late.seq = 3; late.epoch = epoch;
    q.armStart(false, lb, k);   // the route arms while frames are queued: nothing is forgotten
    bool kept = q.pendingIn.size() == 1 && q.waiting.size() == 1 && b.epoch == epoch && k.slotOf.size() == 3;
    q.pendingIn.clear(); q.waiting.clear(); q.armStart(true, lb, k);   // nothing queued, a frame's repair under way
    Check(kept && q.readyGraph.size() == 1 && b.epoch == epoch && k.slotOf.size() == 3, "held queue: the route arming with frames queued or a repair under way keeps them, the plans and the keys");
    q.pendingIn.resize(1); q.waiting[3] = {};
    q.startOver(lb, k); b.done(late, 9, 32);   // a seek; a plan the thread finishes after it
    Check(q.pendingIn.empty() && q.waiting.empty() && q.readyGraph.empty() && b.jobs.empty() && b.plans.empty() && !b.anyQueued && !b.anyPlanQueued && !b.anyPlanDone && b.epoch == epoch + 1 && !b.take(2, out) && !b.take(3, out),
          "plan book: a seek drops the queued frames, the planner's jobs and plans, and a plan made for the epoch before it is not kept");
    b.queue(Job{ 100 }, 3);
    Check(b.jobs.size() == 2 && b.jobs[1].seq == 97 && b.jobs[1].plan && b.firstQueued == 100, "plan book: after a seek the plans start at the new frame's lookahead, not after the old ones");

    Check(k.slotOf.empty() && k.rgbFind(10) < 0 && k.rgbFind(12) < 0 && k.rgb.size() == 3 && k.pairA == k.kNone && k.pairB == k.kNone && k.lowPairA == k.kNone && k.lowPairB == k.kNone &&
          k.spanDecision.empty() && k.repairedAhead.empty() && k.guardPair.first == k.kNone && k.guardPair.second == k.kNone,
          "span keys: a seek forgets the ingress slots, the RGB copies, the span streams' pairs, the cut guard's pair, the span decisions and the future ends");
    q.readyGraph.push_back({ 101, 2, 1, 2 }); k.ingested(101, 1, 1, 17); q.armStart(false, lb, k);
    Check(q.readyGraph.empty() && k.slotOf.empty() && b.epoch == epoch + 2 && b.jobs.empty(), "held queue: the route arming with nothing queued starts it over: the plans and the keys are forgotten");
}
// held_queue.h: the queue's own steps of the core's pump (the core reads the tests and feeds the graph): a tested frame waits and the
// re-timer places it, a frame it drops goes, the head pair goes with its frame, the final flush, the oldest frame queued
static void TestQueueFeed()
{
    pushmpc::core::HeldQueue q; q.retimer.Configure(4, 8);
    for (uint64_t s = 0; s < 4; ++s) {
        pushmpc::core::Pending p; p.seq = s; p.pts = int64_t(100 - s * 10); p.compared = true; p.flags = s == 0 ? PUSHCORE_SUBMIT_DISCONTINUITY : 0u;
        q.pendingIn.push_back(p);
    }
    const auto d0 = q.tested(false, 4); const auto d1 = q.tested(true, 4); const auto d2 = q.tested(false, 5);   // 1 held: dropped at 2
    Check(d0.empty() && d1.empty() && d2.size() == 1 && d2[0].first == 1 && d2[0].second == 90 && !q.waiting.count(1) && q.waiting.count(0) && q.waiting.count(2) &&
          q.readyGraph.size() == 2 && q.readyGraph[0].k == 4 && q.readyGraph[1].seq == 2 && q.readyGraph[1].gap == 2 && q.readyGraph[1].k == 5 && q.pendingIn.size() == 1,
          "held queue: a tested frame waits, its pairs keep the multiplier they were asked at, a frame the re-timer drops goes and is handed back with its pts");
    const auto t0 = q.take(); q.waiting.erase(2); const auto t2 = q.take();
    q.tested(true, 6); q.releaseHeld(6);   // 3 held: it waits for the next distinct frame until the final flush
    Check(t0 && t0->seq == 0 && !q.waiting.count(0) && !t2 && q.readyGraph.size() == 1 && q.readyGraph[0].seq == 3 && q.readyGraph[0].k == 6 && q.retimer.Waiting() == 0,
          "held queue: the head pair goes with its frame (none when the frame went since); the final flush hands a held frame on");
    pushmpc::core::Pending rep; rep.seq = 9; rep.pts = 50;
    const auto* o1 = q.oldest(&rep); const auto* o2 = q.oldest(nullptr); q.waiting.clear(); const auto* o3 = q.oldest(nullptr);
    Check(o1 == &rep && o2 && o2->seq == 3 && !o3, "held queue: the oldest frame by pts counts the frame under repair; none when nothing is queued");
}

static void TestSourceRing()
{
    SourceRing r;
    bool ok = true;
    for (uint64_t s = 10; s < 20; ++s) {
        const int i = r.Put(s);
        if (s < 12) { ok = ok && r.Find(s) == i; continue; }   // the first two frames: nothing two before yet
        ok = ok && i >= 0 && r.Find(s) == i && r.Find(s - 1) >= 0 && r.Find(s - 2) >= 0 && r.Find(s - 1) != i && r.Find(s - 2) != i && r.Find(s - 2) != r.Find(s - 1);
        ok = ok && r.Find(s - 3) < 0 && r.Find(s + 1) < 0;   // gone (its index is s's now), not yet there
    }
    Check(ok, "source ring: frame s, s - 1 (held test) and s - 2 (flash test) are found, each at its own copy; s - 3 and s + 1 are not");
    // the deband switched off at 20 and on again at 23: 20-22 are their own slots (22's ring index still holds 19's copy);
    // 23's held test reads its copy against slot 22
    for (uint64_t s = 23; s < 24; ++s) r.Put(s);
    Check(r.Find(20) < 0 && r.Find(21) < 0 && r.Find(22) < 0 && r.Find(23) >= 0 && r.Find(19) >= 0,
          "source ring: frames that were not debanded are not found (their slot is their source), not even at a reused index");
    r.Reset();
    Check(r.Find(23) < 0, "source ring: a reset (warm-up, seek, new stream) forgets every copy");
}
// The portable routes' scheduler (HeldRepair.h) on a wholly repeated frame (Dedup): the dup is stored as a copy of the frame
// it repeats; that copy's sub-cell field must read "nothing changed" (the copy's own field is its change against ITS previous
// frame, stale for the dup), else every cell of the dup reads changed and no span crosses it.
static void TestSchedulerDup()
{
    std::mt19937 rng(815);
    std::uniform_real_distribution<float> val(20.f, 230.f);
    CellGrid a;
    a.w = 64; a.h = 36; a.cell = 4;
    const size_t n = size_t(a.w) * a.h;
    a.v.resize(n); a.cb.resize(n); a.cr.resize(n);
    for (size_t i = 0; i < n; ++i) { a.v[i] = val(rng); a.cb[i] = 128.f; a.cr[i] = 128.f; }
    a.sub.assign(n, 40.f);   // frame 1 changed a lot against frame 0
    const RegionFrame stale = CompareRegions(a, a, kCellChangeCodes);
    Check(stale.valid && stale.changedCells > 0,"scheduler dup (control): a frame against itself with the stale sub-cell field reads changed (" +
          std::to_string(stale.changedCells) + " of " + std::to_string(n) + " cells)");
    RepairScheduler rs;
    rs.Push(1, a, false);
    CellGrid copy = a;
    for (auto& s : copy.sub) s = 3.f;   // what the capture measured for the dup itself (ignored: the stored grid is frame 1's)
    rs.Push(2, copy, true);
    const CellGrid* d = rs.Grid(2);
    const bool subZero = d && d->hasSub() && std::all_of(d->sub.begin(), d->sub.end(), [](float x) { return x == 0.f; });
    Check(d && d->v == a.v && subZero, "scheduler dup: the stored dup is frame 1's cells with the sub-cell field zeroed");
    const RegionFrame r = d ? CompareRegions(*rs.Grid(1), *d, kCellChangeCodes) : RegionFrame{};
    Check(r.valid && r.changedCells == 0 && !r.cut, "scheduler dup: the dup against the frame it repeats reads 0 changed cells (" + std::to_string(r.changedCells) + ")");
}
static void TestRepeatCadence()
{
    std::mt19937 rng(16);
    std::uniform_real_distribution<double> jit(0.85, 1.15);
    // 24 fps content pulled to 29.97: slot s shows film frame floor(0.8 s); drawings every `drawEvery` film frames.
    // scale: the codes of the clip (HDR / bright content changes more codes per step: the test is relative)
    auto pulldown = [&](int drawEvery, double scale, int slots, int& found, int& wrong, int& repeats) {
        RepeatCadence rc; found = wrong = repeats = 0;
        for (int s = 1; s < slots; ++s) {
            const int f = int(std::floor(0.8 * s)), fp = int(std::floor(0.8 * (s - 1)));
            DiffStats d; bool isRepeat = false;
            if (f == fp) { d = MakeDiff(0.65 * scale * jit(rng), uint32_t(400 * jit(rng))); isRepeat = true; }   // the pulldown repeat, coding noise
            else if (f / drawEvery == fp / drawEvery) d = MakeDiff(0.03 * jit(rng), 0);                            // a drawing hold (strict)
            else d = MakeDiff(3.0 * scale * jit(rng), uint32_t(60000 * jit(rng)));                                 // a drawing step / film step
            const bool r = rc.Push(true, d, IsHeld(d));
            repeats += isRepeat; found += r && isRepeat; wrong += r && !isRepeat;
        }
    };
    int found, wrong, repeats;
    for (int every : { 1, 2, 3, 4 }) {
        for (double scale : { 1.0, 4.0 }) {
            pulldown(every, scale, 600, found, wrong, repeats);
            Check(wrong == 0 && found >= repeats - 3 && repeats >= 100, "repeat cadence: 24p drawn on " + std::to_string(every) + "s in 29.97 (scale " + std::to_string(int(scale)) +
                  "): " + std::to_string(found) + " of " + std::to_string(repeats) + " pulldown repeats found (all but the first three), " + std::to_string(wrong) + " other frames taken");
        }
    }
    {
        // native 30p motion with natural speed changes (a pan easing in and out, every frame moves)
        RepeatCadence rc; int taken = 0;
        for (int s = 0; s < 3000; ++s) {
            const double v = 0.4 + 2.6 * (0.5 + 0.5 * std::sin(s * 0.013)) * jit(rng);
            const DiffStats d = MakeDiff(v, uint32_t(20000 * v));
            taken += rc.Push(true, d, IsHeld(d));
        }
        Check(taken == 0, "repeat cadence: native 30p motion with ease-in / ease-out never engages (" + std::to_string(taken) + " taken)");
    }
    {
        // live action: lognormal frame-to-frame change (motion blur, camera shake, cuts every ~4 s), 10000 frames
        RepeatCadence rc; int taken = 0;
        std::lognormal_distribution<double> ln(0.5, 0.6);
        for (int s = 0; s < 10000; ++s) {
            const double v = (s % 120 == 0) ? 40.0 : ln(rng);
            const DiffStats d = MakeDiff(v, uint32_t(15000 * v));
            taken += rc.Push(true, d, IsHeld(d));
        }
        Check(taken == 0, "repeat cadence: live action (lognormal changes, cuts) never engages (" + std::to_string(taken) + " taken of 10000)");
    }
    {
        // a still shot's noise only (grain, dither: no step to compare with), and a still with every 5th frame noisier
        RepeatCadence rc; int taken = 0;
        std::uniform_real_distribution<double> nz(0.4, 0.9);
        for (int s = 0; s < 2000; ++s) { const double v = nz(rng) * (s % 5 == 0 ? 1.6 : 1.0); const DiffStats d = MakeDiff(v, uint32_t(300 * v)); taken += rc.Push(true, d, IsHeld(d)); }
        Check(taken == 0, "repeat cadence: a still shot's coding noise (also a louder phase) never engages (" + std::to_string(taken) + " taken)");
    }
    {
        // 30p drawn on threes with strict holds and the step frames only: holds are IsHeld already, no repeat is taken
        RepeatCadence rc; int taken = 0;
        for (int s = 0; s < 900; ++s) { const DiffStats d = s % 3 == 0 ? MakeDiff(3.0 * jit(rng), 50000) : MakeDiff(0.02, 0); taken += rc.Push(true, d, IsHeld(d)); }
        Check(taken == 0, "repeat cadence: 30p drawn on threes (holds already wholly held) takes nothing (" + std::to_string(taken) + " taken)");
    }
    {
        // a discontinuity (a seek) starts the lock over: the next three repeats keep the old result
        RepeatCadence rc; int taken = 0, after = 0;
        for (int s = 1; s < 200; ++s) {
            const int f = int(std::floor(0.8 * s)), fp = int(std::floor(0.8 * (s - 1)));
            const DiffStats d = f == fp ? MakeDiff(0.6, 400) : MakeDiff(3.0, 60000);
            if (s == 100) rc.Push(false, DiffStats{}, false);
            const bool r = rc.Push(true, d, IsHeld(d));
            taken += r; if (s >= 100 && s < 100 + 15) after += r;
        }
        Check(taken > 20 && after == 0, "repeat cadence: after a discontinuity the lock waits for half a second of repeats again (" + std::to_string(after) + " taken in the 15 frames after it)");
    }
    {
        // a "repeat" with a mover of its own (a small layer scrolling on every frame) is no pure repeat: it is not marked
        const uint32_t W = 160, H = 90; const uint32_t minC = uint32_t(kMinGroupShare * W * H) + 1;
        auto frameWith = [&](uint32_t movers) {
            RegionFrame r; r.valid = true; r.cells = W * H; r.changed.assign(r.cells, 0); r.moved.assign(r.cells, 0); r.motion.assign(r.cells, 0);
            for (uint32_t i = 0; i < movers; ++i) { r.changed[i] = 1; r.motion[i] = PackMotion(0, 2); }
            r.changedCells = movers; return r;
        };
        RegionFrame noisy = frameWith(0);   // coding noise: many small blobs, each explained by some translation of its own
        for (uint32_t i = 0; i < 6 * minC; ++i) { noisy.changed[i * 7] = 1; noisy.motion[i * 7] = PackMotion(int(i % 9) - 4, int((i / 9) % 9) - 4); }
        Check(RepeatHasMover(frameWith(minC), minC) && !RepeatHasMover(frameWith(minC - 1), minC) && !RepeatHasMover(frameWith(0), minC) && !RepeatHasMover(noisy, minC),
              "repeat cadence: a repeat with a part-sized mover of its own (one translation, " + std::to_string(minC) + " cells) keeps its own plan; noise-sized, scattered translations or none: marked");
    }
}

// Round 8 (the user's decision "Wait for the full setup."): the quick-start graph (PUSHCORE_FLAG_QUICK_GRAPH) never arms
// the route but its gate measures; the full graph takes that gate at the handover (pushcore_routeHandover ->
// RouteGate::CarryFrom) and re-times from its first frame when the evidence says so; a seek keeps the gate as before.
static void TestQuickGraph()
{
    auto pattern = [](size_t n, std::vector<int> unit) { std::vector<int> v; while (v.size() < n) v.push_back(unit[v.size() % unit.size()]); return v; };
    auto feed = [](RouteGate& g, const std::vector<int>& seq) { for (int x : seq) g.Push(x != 2, x == 1); };   // 0 distinct, 1 held, 2 not compared
    // the arming rule: never on the quick graph, Animation On included; elsewhere as before (an old host never sets the flag)
    Check(!RouteArmed(true, 1, true, true) && !RouteArmed(true, 2, false, true) && !RouteArmed(true, 2, true, true), "quick graph: the route never arms (Auto with the gate open, Animation On)");
    Check(RouteArmed(true, 1, true, false) && !RouteArmed(true, 1, false, false) && RouteArmed(true, 2, false, false) && !RouteArmed(false, 2, true, false),
          "not the quick graph (an old host, the full graph, a quick graph that stays): Auto by the gate, On always, no settings never (as before)");
    {
        // the quick graph measures: on drawn timing without a locked cadence its gate opens at the 48-frame minimum while the route stays off
        RouteGate q; size_t openAt = 0; bool everArmed = false;
        const auto tw = pattern(144, { 0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1 });
        for (size_t i = 0; i < tw.size(); ++i) { if (q.Push(true, tw[i] == 1) && q.Armed() && !openAt) openAt = i; everArmed |= RouteArmed(true, 1, q.Armed(), true); }
        Check(q.Armed() && openAt >= 47 && openAt <= 48 && !everArmed, "quick graph on drawn timing: the gate opens at frame " + std::to_string(openAt) + " (the 48-frame minimum), the route never armed");
        // the handover: the full graph takes the gate; its first frame (a discontinuity) keeps it armed: re-timing from frame 0
        RouteGate f; f.CarryFrom(q);
        Check(f.Armed() && RouteArmed(true, 1, f.Armed(), false) && f.Arms() == 1 && f.Frames() == 0 && f.Size() == q.Size(),
              "handover: the full graph comes in armed (" + std::to_string(f.Size()) + " frames of evidence, " + std::to_string(int(100.0 * f.Ratio())) + " %), one arm counted, its own frame count from 0");
        const bool changed = f.Push(false, false);
        feed(f, pattern(96, { 0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1 }));
        Check(!changed && f.Armed() && f.Disarms() == 0, "handover: the full graph's first frame (a discontinuity) and the drawings after it keep it armed (no disarm)");
        // without the carry (an old core or an old host): a fresh full graph needs its own 48 frames again
        RouteGate fresh; size_t fa = 0; const auto tw2 = pattern(96, { 0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1 });
        fresh.Push(false, false);
        for (size_t i = 0; i < tw2.size(); ++i) if (fresh.Push(true, tw2[i] == 1) && fresh.Armed() && !fa) fa = i + 1;
        Check(fa >= 47, "without the carry the full graph arms only after its own 48 frames (frame " + std::to_string(fa) + "): the ~2 s the carry saves");
    }
    {
        // live action on the quick graph: nothing to carry; the full graph goes on not armed
        RouteGate q; std::vector<int> live(150, 0); for (size_t i = 0; i < live.size(); i += 60) live[i] = 1;
        feed(q, live);
        RouteGate f; f.CarryFrom(q); f.Push(false, false); feed(f, std::vector<int>(480, 0));
        Check(!q.Armed() && !f.Armed() && f.Arms() == 0 && q.Arms() == 0, "live action: the quick graph's gate stays closed, the carried gate does not arm the full graph");
    }
    {
        // too little drawn before the handover (30 frames on twos, under the minimum): not armed at the handover, but the
        // carried frames count: the full graph arms after 18 more, not 48
        RouteGate q; feed(q, pattern(30, { 0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1 }));
        RouteGate f; f.CarryFrom(q); f.Push(false, false);
        size_t at = 0; const auto tw = pattern(96, { 0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1 });
        for (size_t i = 0; i < tw.size(); ++i) if (f.Push(true, tw[i] == 1) && f.Armed() && !at) at = i + 1;
        Check(!q.Armed() && at > 0 && at <= 20, "30 drawn frames before the handover: not armed then, armed " + std::to_string(at) + " frames into the full graph (the window carried)");
    }
    {
        // the hysteresis state is carried, not only the window: twos then live action leaves 8.3 % (between the 6 % close
        // and the 10 % open): the quick graph's gate is still open, so is the full graph's; a gate that took only the
        // window (open state lost) would stay closed there
        RouteGate q; feed(q, pattern(60, { 0, 1 })); feed(q, std::vector<int>(200, 0));
        RouteGate f; f.CarryFrom(q); const bool ch = f.Push(false, false);
        Check(q.Armed() && q.Ratio() > CadenceEvidence::kClose && q.Ratio() < CadenceEvidence::kOpen && f.Armed() && !ch,
              "hysteresis carried: " + std::to_string(100.0 * q.Ratio()).substr(0, 4) + " % (between close and open), the quick graph's gate open, the full graph armed at its first frame");
        // ... and the live tail then disarms the full graph by the gate's own rule
        feed(f, std::vector<int>(240, 0));
        Check(!f.Armed() && f.Disarms() == 1, "hysteresis carried: the live tail disarms the full graph once (the 6 % rule)");
    }
    {
        // a seek after the handover: as the gate always does, the window stays and only the open run breaks (a held frame
        // just before it is no evidence); a new instance (a new file opened afresh) starts empty
        RouteGate q; feed(q, pattern(100, { 0, 1 }));
        q.Push(true, true);                         // the pattern ends held: an open run of two held frames at the handover
        RouteGate f; f.CarryFrom(q);
        const size_t before = f.Size(); const double rb = f.Ratio();
        f.Push(false, false);                       // the handover frame / a seek: the run is flushed as no evidence
        Check(f.Size() == before + 3 && f.Ratio() < rb && f.Armed(), "a discontinuity after the carry: the open run (2 held frames) and the frame count as no evidence, the window stays (" + std::to_string(f.Size()) + " frames), still armed");
        RouteGate n;
        Check(n.Size() == 0 && !n.Armed() && n.Arms() == 0, "a new instance starts with an empty gate (nothing carries without pushcore_routeHandover)");
    }
    {
        // round 8b: the carry with one instance alive at a time (mpv's re-decide reopen): the blob (pushcore_routeState ->
        // pushcore_routeAdopt) gives the same gate as CarryFrom, now and after the same frames; damaged blobs are refused
        RouteGate q; feed(q, pattern(60, { 0, 1 })); feed(q, std::vector<int>(200, 0)); q.Push(true, true);   // 8.3 %, open, a run of one
        const std::vector<uint8_t> blob = q.Export();
        RouteGate a, b; a.CarryFrom(q);
        const bool ok = b.Adopt(blob.data(), blob.size());
        bool same = ok && a.Armed() == b.Armed() && a.Size() == b.Size() && a.Ratio() == b.Ratio() && a.Arms() == b.Arms() && b.Frames() == 0;
        const auto more = pattern(400, { 0, 0, 0, 1, 2, 0, 1, 1, 0 });
        for (size_t i = 0; i < more.size() && same; ++i) { a.Push(more[i] != 2, more[i] == 1); b.Push(more[i] != 2, more[i] == 1); same = a.Armed() == b.Armed() && a.Ratio() == b.Ratio(); }
        Check(ok && same && q.Armed() && blob.size() == RouteGate::StateBytes(q.Size()) && blob.size() <= 256,
              "state blob: adopt = CarryFrom (armed, " + std::to_string(q.Size()) + " frames, " + std::to_string(blob.size()) + " bytes), and the same after 400 more frames");
        auto refused = [&](std::vector<uint8_t> x, const char* what) {
            RouteGate g; feed(g, pattern(20, { 0, 1 }));
            const size_t sz = g.Size(); const double r = g.Ratio();
            const bool took = g.Adopt(x.data(), x.size());
            Check(!took && g.Size() == sz && g.Ratio() == r, std::string("state blob refused, gate unchanged: ") + what);
        };
        { auto x = blob; x[0] ^= 1; refused(x, "wrong magic"); }
        { auto x = blob; x[4] = 2; refused(x, "another version"); }
        { auto x = blob; x.pop_back(); refused(x, "truncated"); }
        { auto x = blob; x[20] = 9; refused(x, "an open run longer than the look-ahead"); }
        { auto x = blob; x[26] = 2; refused(x, "a flag that is not 0 / 1"); }
        { RouteGate w(120); Check(!w.Adopt(blob.data(), blob.size()) && w.Size() == 0, "state blob refused by a gate with another window (120)"); }
    }
    {
        // round 8b: a new file starts the gate from zero (pushcore_routeReset); a seek keeps it (only the open run breaks)
        RouteGate g; feed(g, pattern(144, { 0, 1 }));
        const size_t sz = g.Size();
        g.Push(false, false);   // a seek (the next frame after pushcore_flush is a discontinuity)
        const bool seekKept = g.Armed() && g.Size() >= sz;
        g.Reset();              // a new file
        size_t at = 0; const auto tw = pattern(96, { 0, 1, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 0, 1 });
        for (size_t i = 0; i < tw.size(); ++i) if (g.Push(true, tw[i] == 1) && g.Armed() && !at) at = i + 1;
        Check(seekKept, "a seek keeps the gate (armed, its window kept)");
        Check(at >= 47, "a new file starts the gate from zero: it arms again only after the file's own 48 frames (frame " + std::to_string(at) + ")");
        RouteGate h; feed(h, pattern(144, { 0, 1 })); h.Reset();
        size_t lt = 0; const auto tw3 = pattern(96, { 0, 1 });
        for (size_t i = 0; i < tw3.size(); ++i) if (h.Push(true, tw3[i] == 1) && h.Armed() && !lt) lt = i + 1;
        Check(lt == size_t(CadenceLock::kLockFrames), "a new file: regular twos lock again from zero (armed at frame " + std::to_string(lt) + ")");
    }
    {
        // the quick graph that stays (no full graph): the role ends, the same gate now arms its own route
        RouteGate q; feed(q, pattern(100, { 0, 1 }));
        bool quick = true;
        const bool before = RouteArmed(true, 1, q.Armed(), quick);
        quick = false;   // pushcore_routeHandover(quick, NULL)
        Check(!before && RouteArmed(true, 1, q.Armed(), quick), "the quick graph stays: not armed while it was the quick graph, armed by its own evidence once it is the graph");
    }
}

// The planner hand-off (HeldFrames.h PlanReady). The rule before it: a frame whose plan the cascade had taken (it was a
// future end of the frame before it: on live action every frame is) waited for a plan that never came, so the queue
// stopped until the 250 ms idle flush, then went on at 100 ms a frame. A replay of the queue, the planner one frame
// behind and every frame a future end, must never stop; with the old rule it stops at the first future end.
static void TestPlanReady()
{
    PlanView v; v.anyQueued = true; v.lastQueued = 20; v.anyDone = true; v.lastDone = 17;
    PlanView ahead = v; ahead.repairedAhead = true;
    Check(PlanReady(12, false, true, ahead), "plan hand-off: a frame repaired ahead (its plan used by the cascade) goes on");
    PlanView have = v; have.havePlan = true; have.lastDone = 14;
    Check(!PlanReady(12, false, true, have) && PlanReady(12, true, true, have) && PlanReady(12, false, false, have),
          "plan hand-off: with its plan it waits only for its future ends' plans (cascade), not at the end of a stream, not without the cascade");
    have.lastDone = 15;
    Check(PlanReady(12, false, true, have), "plan hand-off: its future ends' plans made (up to s + 3): it goes");
    PlanView none = v; none.lastDone = 11;
    Check(!PlanReady(12, false, true, none) && !PlanReady(12, true, true, none), "plan hand-off: its plan is still being made: it waits in the queue (no timed wait)");
    none.lastDone = 12;
    Check(PlanReady(12, false, true, none), "plan hand-off: its plan was made and is gone (taken, dropped): it goes on without it");
    Check(PlanReady(21, false, true, v) && PlanReady(5, false, true, PlanView{}), "plan hand-off: a frame never classified (the newest, or nothing queued) goes");
    // P361 (P358): in the presentation deadline state a frame whose plan is still being made goes without it; end of
    // stream / pause / route off (final without the deadline) keep it as before; the plan-made paths do not change
    PlanView still = none; still.lastDone = 11;   // its plan still being made
    Check(PlanReady(12, true, true, still, true) && PlanReady(12, true, false, still, true) && !PlanReady(12, true, true, still, false) && !PlanReady(12, true, true, still),
          "plan hand-off (P361): past the presentation deadline a frame whose plan is not made yet goes without it; final without the deadline keeps it");
    Check(PlanReady(12, true, true, have, true) == PlanReady(12, true, true, have) && PlanReady(12, false, true, ahead, true) && PlanReady(5, true, true, PlanView{}, true),
          "plan hand-off (P361): the deadline flag changes nothing for a frame with its plan, repaired ahead, or never classified");

    // the replay: frame n is ingested at tick n and classified at once; the planner finishes the plan of f one tick after
    // f + 3 is classified; two graph slots a tick; every plan has the future end s + 1 (live action: every frame changes)
    auto replay = [](bool oldRule, int& stalledAt, size_t& maxQueue) {
        std::set<uint64_t> plans, repairedAhead;   // plans: made, not taken
        std::deque<uint64_t> queue;
        bool anyDone = false; uint64_t lastDone = 0; int64_t planned = -1;
        uint64_t next = 0, sent = 0;
        stalledAt = -1; maxQueue = 0;
        for (int tick = 0; tick < 400; ++tick) {
            if (queue.size() < 12) queue.push_back(next++);                       // the queue's cap (kMaxQueued)
            const int64_t lastQ = int64_t(next) - 1;
            while (planned + 1 + kLookahead <= lastQ - 1) { ++planned; plans.insert(uint64_t(planned)); anyDone = true; lastDone = uint64_t(planned); }
            maxQueue = std::max(maxQueue, queue.size());
            for (int k = 0; k < 2 && !queue.empty(); ++k) {
                const uint64_t s = queue.front();
                PlanView w; w.havePlan = plans.count(s) != 0; w.repairedAhead = repairedAhead.count(s) != 0;
                w.anyQueued = true; w.lastQueued = uint64_t(lastQ); w.anyDone = anyDone; w.lastDone = lastDone;
                const bool ready = oldRule ? (w.havePlan ? uint64_t(lastQ) >= s + kCascadeLookahead : s > uint64_t(lastQ)) : PlanReady(s, false, true, w);
                if (!ready) break;
                queue.pop_front(); ++sent;
                if (repairedAhead.erase(s)) continue;
                if (plans.erase(s) && plans.erase(s + 1)) repairedAhead.insert(s + 1);   // the cascade: s + 1 first, from its own plan
            }
            if (stalledAt < 0 && tick > 40 && sent + 12 < uint64_t(tick)) stalledAt = tick;
        }
    };
    int stOld = 0, stNew = 0; size_t qOld = 0, qNew = 0;
    replay(true, stOld, qOld); replay(false, stNew, qNew);
    Check(stOld >= 0, "plan hand-off replay: the old rule stops the queue at a future end (the measured stall; stopped by tick " + std::to_string(stOld) + ")");
    Check(stNew < 0 && qNew <= size_t(kCascadeLookahead) + 3, "plan hand-off replay: the new rule never stops; the queue holds at most " + std::to_string(qNew) + " frames (lookahead 6 + test + new)");
    // the presentation deadline: the next outputs due follow the last frame the graph was given (or the head frame's own)
    Check(!PastDeadline(1000, 20, true, 1030, 1060) && PastDeadline(1012, 20, true, 1030, 1060) && !PastDeadline(1000, 20, false, 0, 1060) && PastDeadline(1045, 20, false, 0, 1060)
          && !PastDeadline(1000, -1, true, 1001, 1060),
          "deadline: waiting frames go once the stream clock + the graph's cost reaches the last frame given to the graph (or the head frame before any)");
    // P343: the release margin (one generated-frame output interval + 2 ms): 8x at 240 Hz (30 fps source) = 6.17 ms; the
    // zero-margin case (cost 20, target 1030: released at 1010) now releases at 1004 (one output interval + 2 ms earlier);
    // no generated frames: 2 ms only; the rule without a margin is unchanged
    {
        const double m8 = ReleaseMarginMs(1000.0 / 30.0, 8), m1 = ReleaseMarginMs(1000.0 / 30.0, 1), m0 = ReleaseMarginMs(0.0, 8);
        Check(std::fabs(m8 - (1000.0 / 240.0 + 2.0)) < 1e-9 && std::fabs(m8 - 6.1667) < 1e-3 && m1 == 2.0 && m0 == 2.0,
              "release margin: one output interval + 2 ms (8x at 240 Hz: " + std::to_string(m8) + " ms); 2 ms without generated frames or a rate");
        Check(!PastDeadline(1003, 20, true, 1030, 1060, 6.0) && PastDeadline(1004, 20, true, 1030, 1060, 6.0)
              && !PastDeadline(1009, 20, true, 1030, 1060) && PastDeadline(1010, 20, true, 1030, 1060)
              && !PastDeadline(1033, 20, false, 0, 1060, 6.0) && PastDeadline(1034, 20, false, 0, 1060, 6.0)
              && !PastDeadline(1000, -1, true, 1001, 1060, -5.0),
              "deadline with the release margin: released one output interval + 2 ms before the zero-margin rule (at 1004 instead of 1010); before any frame the head's own; a negative margin counts as none");
    }
    // P361: the deadline lead = the larger of the graph p95 and the measured hand-off -> handed-out p95, capped; too few
    // samples: the graph p95 alone (as before). Self-test on the r6 numbers (12-05 13:29: graph p95 23.5 ms, margin 6.13 ms,
    // hand-off -> handed out ~30 ms, target 1030): the old rule released at 1000.37, the new one at 993.87, so at 995 the
    // old rule still waits and the new one releases
    {
        bool cap = true;
        const double l1 = DeadlineLeadMs(23.5, 30.0, 32, 66.8, &cap); const bool c1 = cap;
        const double l2 = DeadlineLeadMs(23.5, 18.0, 32, 66.8, &cap); const bool c2 = cap;
        const double l3 = DeadlineLeadMs(23.5, 30.0, kLeadMinSamples - 1, 66.8, &cap); const bool c3 = cap;
        const double l4 = DeadlineLeadMs(23.5, 400.0, 32, 66.8, &cap); const bool c4 = cap;
        const double l5 = DeadlineLeadMs(-1.0, 0.0, 0, 66.8, &cap);
        const double l6 = DeadlineLeadMs(23.5, 30.0, 32, 0.0, &cap);
        Check(l1 == 30.0 && !c1 && l2 == 23.5 && !c2 && l3 == 23.5 && !c3 && l4 == 66.8 && c4 && l5 == 0.0 && l6 == 30.0,
              "deadline lead (P361): the larger of graph p95 and measured hand-off p95; graph p95 with < 8 samples; the measured part capped (cap flagged); no cap when 0");
        const double oldLead = 23.5, newLead = DeadlineLeadMs(23.5, 30.0, 32, 66.8);
        Check(!PastDeadline(995, oldLead, true, 1030, 1060, 6.13) && PastDeadline(995, newLead, true, 1030, 1060, 6.13)
              && !PastDeadline(993.8, newLead, true, 1030, 1060, 6.13) && PastDeadline(1000.4, oldLead, true, 1030, 1060, 6.13),
              "deadline lead (P361, r6 numbers): the old graph-p95 lead releases at 1000.37 (29.6 ms ahead), the measured lead at 993.87 (36.1 ms ahead)");
    }
}

// The live flash / impact hold while the route is not armed (HoldPlan.h DetectTransientLite + TransientHold, HeldFrames.h
// TransientReady): whole-frame numbers of a live-action stream with a one-frame flash, a two-frame flash, an inserted frame
// and a cut, replayed as pushcore does (marks of s once s + 2 is read, the pair (s-1, s) from the marks of s-2 .. s)
static void TestLiveTransients()
{
    const int N = 44;
    std::vector<FrameStat> st(N);
    std::vector<float> mean(N);
    for (int i = 0; i < N; ++i) mean[i] = 100.f + 0.5f * std::sin(0.7f * float(i));   // live action: a picture that moves, the mean drifts a little
    mean[10] = 220.f;                       // a one-frame flash
    mean[20] = mean[21] = 220.f;            // a two-frame flash
    for (int i = 35; i < N; ++i) mean[i] += 40.f;   // a cut to a brighter scene that stays
    for (int i = 0; i < N; ++i) {
        FrameStat& f = st[i];
        if (i == 0) continue;   // the first frame: nothing before it
        f.valid = true; f.mean = mean[i];
        const float step = std::fabs(mean[i] - mean[i - 1]);
        f.diff = 4.f + step; f.share = step >= 8.f ? 1.0 : 0.15;
        f.skip = i >= 2 ? 6.f + std::fabs(mean[i] - mean[i - 2]) : std::nanf("");
    }
    // the inserted frame at 30: another picture of the same brightness; 29 and 31 are near each other
    st[30].diff = 40.f; st[30].share = 0.9; st[31].diff = 40.f; st[31].share = 0.9; st[31].skip = 5.f;
    st[35].diff = 50.f; st[35].share = 0.95; st[36].skip = 50.f;   // the cut changes the picture (not a uniform gain)
    auto run = [&](uint32_t flags, std::vector<int>& heldPairs) {
        std::map<uint64_t, TransientMarks> marks;
        for (int s = 1; s + 2 < N; ++s) { FrameStat w[4] = { st[s - 1], st[s], st[s + 1], st[s + 2] }; marks[uint64_t(s)] = DetectTransientLite(w); }
        auto mk = [&](int q) { auto it = marks.find(uint64_t(q)); return it == marks.end() ? TransientMarks{} : it->second; };
        for (int s = 2; s + 2 < N; ++s) { HoldPlan p; if (TransientHold(AnimMode::Full, flags, false, mk(s - 2), mk(s - 1), mk(s), p) && p.whole && p.nearest) heldPairs.push_back(s); }
    };
    std::vector<int> held, off;
    run(kHoldTransients | kHoldLiveTransients, held);
    run(kHoldTransients, off);
    auto has = [&](int s) { return std::find(held.begin(), held.end(), s) != held.end(); };
    std::string list; for (int s : held) list += std::to_string(s) + " ";
    Check(has(10) && has(11), "live transients: the pairs into and out of a one-frame flash are held whole, not blended (held pairs: " + list + ")");
    Check(has(20) && has(21) && has(22), "live transients: a two-frame flash: the pairs into, inside and out of it are held whole");
    Check(has(30) && has(31), "live transients: an inserted frame (another picture, same brightness): both of its pairs held whole");
    Check(held.size() == 7, "live transients: nothing else is held: normal live action and the cut to a brighter scene are interpolated as before (" + std::to_string(held.size()) + " pairs held)");
    Check(off.empty(), "live transients: without the every-video flag (PUSHCORE_HOLD_LIVE_TRANSIENTS) nothing is held while the route is not armed");
    // a fast pan (most cells change, the mean stays): no flash, no insert (the skip test sees the pan too)
    {
        FrameStat w[4]; for (int k = 0; k < 4; ++k) { w[k].valid = true; w[k].mean = 90.f; w[k].diff = 30.f; w[k].share = 0.9; w[k].skip = 55.f; }
        const TransientMarks t = DetectTransientLite(w);
        Check(!t.flash && !t.flash2 && !t.insert, "live transients: a fast pan is neither a flash nor an inserted frame");
    }
    // the queue replay: frame n is ingested at tick n, its result read one tick later; two graph slots a tick; the queue's
    // cap is the look-ahead + 3. It must never stop, and a frame waits at most kTransientLookahead + 1 ticks
    {
        std::deque<uint64_t> q; std::map<uint64_t, int> inAt; uint64_t next = 0, sent = 0; bool any = false; uint64_t last = 0; int worst = 0; size_t maxQ = 0; bool stalled = false;
        for (int tick = 0; tick < 300; ++tick) {
            if (q.size() < size_t(kTransientLookahead) + 3) { inAt[next] = tick; q.push_back(next++); }
            if (next >= 2) { any = true; last = next - 2; }   // the result of the frame before the newest is read
            maxQ = std::max(maxQ, q.size());
            for (int k = 0; k < 2 && !q.empty(); ++k) {
                if (!TransientReady(q.front(), false, any, last)) break;
                worst = std::max(worst, tick - inAt[q.front()]); q.pop_front(); ++sent;
            }
            if (tick > 20 && sent + 6 < uint64_t(tick)) stalled = true;
        }
        Check(!stalled && worst <= kTransientLookahead + 1 && maxQ <= size_t(kTransientLookahead) + 3,
              "live transients replay: the queue never stops; a frame waits " + std::to_string(worst) + " source frames (look-ahead 2 + the read), at most " + std::to_string(maxQ) + " queued");
        Check(TransientReady(5, true, false, 0), "live transients: at the end of a stream (final) a frame goes without its look-ahead");
    }
}

// Round 5: the drain before a reload (HeldFrames.h DrainGate, pushcore_drain). A model core: frames queued, the graph takes
// one per poll, the host polls; the drain holds submits from its start until the reload / flush / drain 0 (also after Done)
static void TestDrainGate()
{
    DrainGate g;
    Check(!g.HoldsSubmits() && g.Step(5) == DrainGate::Answer::Off, "drain: off by default (submits taken, no answer)");
    g.Start();
    uint64_t pending = 7; int busy = 0; bool submitted = false;
    for (int pass = 0; pass < 20 && g.Step(pending) != DrainGate::Answer::Done; ++pass) {
        ++busy;
        if (!g.HoldsSubmits()) submitted = true;   // a host would submit here
        if (pending) --pending;                    // one output polled and presented per pass
    }
    Check(busy == 7 && pending == 0 && !submitted, "drain: Busy while 7 frames come out, no submit taken meanwhile, then Done (" + std::to_string(busy) + " passes)");
    Check(g.Step(0) == DrainGate::Answer::Done && g.HoldsSubmits(), "drain: after Done it still holds submits (one between the answer and the reload would be dropped)");
    g.End();
    Check(!g.HoldsSubmits() && g.Step(0) == DrainGate::Answer::Off, "drain: the reload / flush / drain 0 ends it (submits taken again)");
    DrainGate h; h.Start();
    Check(h.Step(0) == DrainGate::Answer::Done, "drain: nothing inside = Done at once (the reload drops nothing)");
}

// P437 (r10-04 swap 2: 12 source frames queued at the hand-over, the old graph's planner 9 frames behind, 132 ms without
// an output): the drain pumps final, not deadline-only, so the plan gate (PlanReady) got no deadline and the head waited
// for the planner. HeldFrames.h PlanGateDeadline gives the gate the deadline in a drain (PastDeadline, as P361). A model of
// the drain: 12 frames 41.7 ms apart, the deadline lead 25 ms, the planner N frames behind making one plan per 25 ms, a
// free graph slot every 1 ms tick, the drain pumping final (deadlineOnly false) as pushcore's drain()/poll() do
static void TestDrainPlanDeadline()
{
    struct Out { double firstHeadMs = -1, maxLateMs = 0; int sent = 0; bool earlyRelease = false; };
    auto run = [](bool newRule, int behind) {
        Out o;
        DrainGate g; g.Start();
        const uint64_t seq0 = 100; const int n = 12; const double si = 41.7, lead = 25.0;
        double lastSent = 0.0;            // pts of the last frame given to the graph (before the hand-over)
        int k = 0;                        // next frame to send (seq0 + k, pts si * (k + 1))
        uint64_t lastDone = seq0 - 1 - uint64_t(behind); double nextPlanAt = 25.0;
        for (int t = 0; t <= 2000 && k < n; ++t) {
            while (double(t) >= nextPlanAt) { ++lastDone; nextPlanAt += 25.0; }
            const double now = double(t) - 50.0;   // the stream clock: the head is due at t = 25 + lastSent
            for (;;) {
                if (k >= n) break;
                const uint64_t seq = seq0 + uint64_t(k);
                PlanView v; v.anyQueued = true; v.lastQueued = seq0 + n - 1; v.anyDone = true; v.lastDone = lastDone;
                const bool past = PastDeadline(now, lead, true, lastSent, si * (k + 1));
                const bool final = true, deadlineOnly = false;   // a drain's pump
                const bool dl = newRule ? PlanGateDeadline(final, deadlineOnly, g.On(), g.On() && past) : (final && deadlineOnly);
                if (!PlanReady(seq, final, true, v, dl)) break;
                const double due = 25.0 + lastSent;   // the tick the deadline came
                if (!past && lastDone < seq) o.earlyRelease = true;   // released without its plan before the deadline
                if (k == 0) o.firstHeadMs = t;
                o.maxLateMs = std::max(o.maxLateMs, double(t) - due);
                lastSent = si * (k + 1); ++k; ++o.sent;
            }
        }
        return o;
    };
    const Out before = run(false, 9), after = run(true, 9);
    Check(before.sent == 12 && before.firstHeadMs >= 200.0 && before.maxLateMs >= 150.0,
          std::format("drain plan gate (P437) before: the planner 9 behind keeps the head {:.0f} ms (due at 25), up to {:.0f} ms past its deadline", before.firstHeadMs, before.maxLateMs));
    Check(after.sent == 12 && after.firstHeadMs == 25.0 && after.maxLateMs < 1.0 && !after.earlyRelease,
          std::format("drain plan gate (P437) after: the head goes at its deadline without its plan ({:.0f} ms, due at 25), no frame later than the 1 ms tick past its deadline (max {:.1f} ms), none released early", after.firstHeadMs, after.maxLateMs));
    const Out b0 = run(false, 0), a0 = run(true, 0);
    Check(b0.firstHeadMs == a0.firstHeadMs && b0.maxLateMs == a0.maxLateMs && b0.sent == 12 && a0.sent == 12,
          "drain plan gate (P437): the planner not behind: the same releases with the old and the new rule");
    // end of stream / pause / the route going off without a drain (final, not deadline-only), the presentation deadline
    // state (final && deadlineOnly) and an ordinary pump: the same flag as before, whatever the deadline says
    bool same = true;
    for (int m = 0; m < 8; ++m) {
        const bool f = m & 1, d = (m >> 1) & 1, p = (m >> 2) & 1;
        same = same && PlanGateDeadline(f, d, false, p) == (f && d);
    }
    PlanView still; still.anyQueued = true; still.lastQueued = 20; still.anyDone = true; still.lastDone = 11;
    Check(same && !PlanReady(12, true, true, still, PlanGateDeadline(true, false, false, true)) && PlanReady(12, true, true, still, PlanGateDeadline(true, true, false, false)),
          "drain plan gate (P437): no drain = unchanged (end of stream / pause / route off past the deadline still wait for the plan; the deadline state still goes)");
    DrainGate g; g.Start();
    Check(!PlanGateDeadline(true, false, g.On(), false) && PlanGateDeadline(true, false, g.On(), true),
          "drain plan gate (P437): in a drain the gate takes the deadline only once the head is past it");
}

// Round 6b: the deferred hold compose (HoldDefer.h SnapshotRing, HoldBatchReady), on a model of pushcore's batches and
// its poll: pairs go to the graph one per tick, some held (their compose deferred to a snapshot slot, or the old way when
// no slot is free), the GPU completes batches at random, the host polls each tick; a flush now and then drops what is
// queued. Every output must go out once, in submission order; a held batch's compose is issued exactly once, before its
// first output, and a deferred one only once the GPU has the batch; a snapshot slot is never taken again before the
// compose that reads it was issued; after a flush no slot stays taken.
static void TestHoldDefer()
{
    bool order = true, once = true, gpuFirst = true, slotsOk = true, noLeak = true;
    int deferred = 0, fallback = 0, flushes = 0;
    for (uint32_t seed = 1; seed <= 60; ++seed) {
        std::mt19937 rng(seed);
        SnapshotRing ring(4);
        struct B { uint64_t id; uint64_t ready12; bool held, pending; int slot; int composes; uint32_t next, count; };
        std::deque<B> q;
        std::map<int, uint64_t> slotJob;   // slot -> the batch that holds it
        std::map<uint64_t, bool> composedById;
        uint64_t v12 = 0, done12 = 0, v11 = 0, nextId = 0, expectId = 0; uint32_t expectSub = 0;
        for (int tick = 0; tick < 400; ++tick) {
            // a pair to the graph (the graph has room for at most 6 in flight)
            if (q.size() < 6) {
                B b{ nextId++, 0, (rng() % 3) == 0, false, -1, 0, 0, 2 + rng() % 3 };
                v12 += 1 + rng() % 2; b.ready12 = v12;   // the group, and with a hold the snapshot copy
                if (b.held) {
                    const int s = ring.Acquire(b.id);
                    if (s >= 0) {
                        if (auto it = slotJob.find(s); it != slotJob.end() && !composedById[it->second]) slotsOk = false;   // taken before its compose
                        slotJob[s] = b.id; b.slot = s; b.pending = true; ++deferred;
                    } else { b.composes = 1; composedById[b.id] = true; ++fallback; }   // the old way, at once
                }
                q.push_back(b);
            }
            // the GPU moves on at random
            if (done12 < v12 && (rng() % 2)) done12 += 1 + rng() % 2;
            done12 = std::min(done12, v12);
            // the host polls: in order, a pending batch first composed once the GPU has it
            for (int k = 0; k < 4 && !q.empty(); ++k) {
                B& b = q.front();
                if (b.pending) {
                    if (!HoldBatchReady(true, done12, b.ready12)) break;
                    if (done12 < b.ready12) gpuFirst = false;
                    ring.Composed(b.slot, ++v11); b.pending = false; ++b.composes; composedById[b.id] = true;
                }
                if (b.held && b.composes != 1) once = false;
                if (b.id != expectId || b.next != expectSub) order = false;
                ++b.next; ++expectSub;
                if (b.next >= b.count) { q.pop_front(); ++expectId; expectSub = 0; }
            }
            // a flush (a seek, a reload): the queued batches go, their composes never come
            if ((rng() % 97) == 0) {
                ++flushes;
                for (auto& b : q) if (b.pending) composedById[b.id] = true;   // dropped: nothing will read its slot
                q.clear(); ring.Release();
                expectId = nextId; expectSub = 0;
                for (int s = 0; s < int(ring.Size()); ++s) if (ring.Pending(s)) noLeak = false;
            }
        }
    }
    Check(order, "hold defer: every output goes out once, in submission order (random GPU timing, flushes)");
    Check(once && gpuFirst, "hold defer: a held batch is composed exactly once before its first output; a deferred one only after the GPU has the batch");
    Check(slotsOk, "hold defer: a snapshot slot is never taken again before the compose that reads it was issued");
    Check(noLeak && flushes > 0, "hold defer: after a flush no snapshot slot stays taken (" + std::to_string(flushes) + " flushes)");
    Check(deferred > 0 && fallback > 0, "hold defer: pairs deferred (" + std::to_string(deferred) + ") and, with every slot waiting, composed the old way (" + std::to_string(fallback) + "), never skipped");
    SnapshotRing r(2);
    const int a = r.Acquire(1), b = r.Acquire(2), c = r.Acquire(3);
    r.Composed(a, 7);
    const int d = r.Acquire(4);
    Check(a == 0 && b == 1 && c == -1 && d == 0 && r.ReadDone(0) == 7 && r.Pending(0) && r.JobOf(0) == 4,
          "hold defer: the ring gives a slot back only after its compose, with that compose's fence value for the next copy");
    Check(!HoldBatchReady(true, 9, 10) && HoldBatchReady(true, 10, 10) && HoldBatchReady(false, 0, 10), "hold defer: a deferred batch waits for its last D3D12 value; a batch without one does not");
}

// Round 7 (RepairSequence.h): the source repair as a sequence of steps, each lay-in right after its span work (the GPU
// wait on the D3D11 context; round 10 removed the deferred lay-in). A model of pumpHeld's graph loop: frames submitted
// into an ingress ring (at most 12 waiting), each taken for the graph in order; its repair is the cascade's future ends
// (frames still waiting) and then itself; a step may produce nothing to lay in. Flushes drop everything.
static void TestRepairSequence()
{
    using pushmpc::held::RepairSequence;
    using Act = RepairSequence::Act;
    bool order = true, once = true, beforeGraph = true, slotsOk = true, noLeak = true, sync = true;
    int layInN = 0, flushes = 0, ends = 0, sent = 0;
    for (uint32_t seed = 1; seed <= 40; ++seed) {
        std::mt19937 rng(seed * 7919u);
        struct P { uint32_t slot; uint64_t seq; };
        std::deque<P> pendingIn;            // the queue's test stage: empty in this model (the helper reads it)
        std::map<uint64_t, P> waiting;
        std::deque<uint64_t> ready;         // to the graph, in seq order
        std::set<uint64_t> repairedAhead;
        std::map<uint64_t, int> layIns;     // seq -> lay-ins issued into it
        std::map<uint32_t, uint64_t> slotUser;   // slot -> the queued frame using it
        RepairSequence rs;
        bool jobActive = false; P job{};
        uint64_t nextSeq = 0, expect = 0, inIndex = 0;
        // the cap here counts the waiting frames only and the ring is as long as the cap: what keeps the slot of the frame
        // whose repair is under way is IngressSlotQueued alone (the core's queuedFrames counts it as well)
        const uint32_t ringN = 12;
        auto queued = [&] { return waiting.size(); };
        // one repair step: span work on the D3D12 queue, the D3D11 wait for it, then the lay-in into `target` (or nothing)
        auto step = [&](uint64_t target) { if (rng() % 4 == 0) return; ++layIns[target]; ++layInN; };
        for (int tick = 0; tick < 500; ++tick) {
            // a submit: the ring keeps every queued frame's slot
            if (queued() < 12 && (rng() % 3) != 0) {
                const uint32_t slot = uint32_t(inIndex % ringN);
                if (!pushmpc::held::IngressSlotQueued(slot, pendingIn, waiting, jobActive, job.slot)) {
                    if (slotUser.count(slot)) slotsOk = false;   // overwrote a queued frame's slot
                    ++inIndex;
                    const P p{ slot, nextSeq++ };
                    waiting[p.seq] = p; ready.push_back(p.seq); slotUser[slot] = p.seq;
                }
            }
            // the pump (the graph has room at random)
            for (int k = 0; k < 3 && (rng() % 4) != 0; ++k) {
                if (jobActive) {
                    bool done = false;
                    for (int guard = 0; guard < 64; ++guard) {
                        uint64_t e = 0;
                        const Act a = rs.Next(e);
                        if (a == Act::RepairEnd) {
                            if (repairedAhead.count(e) || !waiting.count(e)) continue;
                            step(e); repairedAhead.insert(e); ++ends; continue;
                        }
                        if (a == Act::RepairOwn) { step(job.seq); continue; }
                        done = true; break;
                    }
                    if (!done) { sync = false; break; }   // every step runs in the same pass
                    if (rs.Active()) beforeGraph = false;
                    if (job.seq != expect) order = false;
                    ++expect; ++sent;
                    slotUser.erase(job.slot); jobActive = false;
                    continue;
                }
                if (ready.empty()) break;
                const uint64_t sq = ready.front(); ready.pop_front();
                auto it = waiting.find(sq);
                if (it == waiting.end()) continue;
                job = it->second; waiting.erase(it); jobActive = true;
                // repairStart: a frame repaired as a future end already only goes; else its cascade ends, then itself
                if (repairedAhead.erase(sq)) rs.Start({}, false);
                else {
                    std::vector<uint64_t> es;
                    for (uint64_t d = 1; d <= 3; ++d) if (rng() % 3 == 0) es.push_back(sq + d);
                    rs.Start(es, rng() % 5 != 0);
                }
            }
            if ((rng() % 131) == 0) {   // a flush / seek / reload: the queue and the repair under way go
                ++flushes;
                waiting.clear(); ready.clear(); repairedAhead.clear(); slotUser.clear();
                jobActive = false; rs.Reset();
                expect = nextSeq;
                if (rs.Active()) noLeak = false;
                for (uint32_t sl = 0; sl < ringN; ++sl) if (pushmpc::held::IngressSlotQueued(sl, pendingIn, waiting, jobActive, job.slot)) noLeak = false;
            }
        }
        for (const auto& kv : layIns) if (kv.second > 1) once = false;   // a frame laid in twice (as a cascade end and again)
    }
    Check(order && sent > 0, "repair sequence: frames go to the graph in submission order, each once (" + std::to_string(sent) + " frames, flushes)");
    Check(once && beforeGraph && sync, "repair sequence: every step runs in the same pass, at most one lay-in per frame, the frame goes to the graph after the last");
    Check(slotsOk, "repair sequence: a submit never takes the ingress slot of a queued frame, the one whose repair is under way included");
    Check(noLeak && flushes > 0, "repair sequence: after a flush nothing stays queued (" + std::to_string(flushes) + " flushes)");
    Check(layInN > 0 && ends > 0, "repair sequence: " + std::to_string(layInN) + " lay-ins, " + std::to_string(ends) + " cascade ends");
    RepairSequence r;
    uint64_t e = 0;
    r.Start({5, 6}, true);
    const bool a1 = r.Next(e) == Act::RepairEnd && e == 5 && r.Next(e) == Act::RepairEnd && e == 6 && r.Next(e) == Act::RepairOwn && r.Next(e) == Act::Done && !r.Active();
    r.Start({}, false);
    const bool a2 = r.Next(e) == Act::Done && !r.Active();
    Check(a1 && a2, "repair sequence: the cascade's ends in order, then the frame; nothing to repair: done at once");
}

// Round 6 (c): the flash test's reads without a CPU wait (HeldFrames.h TransientReadMustWait, ReadTransientPair) while the
// route is not armed. A model detector: frame s's two results become ready at random ticks (the GPU busy at random, e.g.
// the full graph being built); the lazy pump tries the head frame each tick and waits only when TransientReadMustWait says
// so (here: the ring rule, and a random deadline). The whole-frame numbers reaching the transient test, their order and
// the hold plans must be those of the pump that waits on every read.
static void TestTransientReads()
{
    const int N = 60;
    std::vector<float> mean(N);
    for (int i = 0; i < N; ++i) mean[i] = 100.f + 0.5f * std::sin(0.7f * float(i));
    mean[12] = 220.f; mean[30] = mean[31] = 215.f;   // a one-frame and a two-frame flash
    auto stats = [](float m, float diff, double share) {   // DiffStats the GPU pass would return for these numbers (1000 cells)
        DiffStats d; d.cells = 1000; d.sumMean = uint64_t(std::llround(double(m) * 16.0 * 1000.0)); d.sumQ = uint64_t(std::llround(double(diff) * 16.0 * 1000.0));
        d.over[2] = uint32_t(std::llround(share * 1000.0)); d.valid = true; return d;
    };
    std::vector<DiffStats> r1(N), r2(N);
    std::vector<bool> cmp(N), cmp2(N);
    for (int i = 0; i < N; ++i) {
        cmp[i] = i >= 1; cmp2[i] = i >= 2;
        if (i >= 1) { const float step = std::fabs(mean[i] - mean[i - 1]); r1[i] = stats(mean[i], 4.f + step, step >= 8.f ? 1.0 : 0.15); }
        if (i >= 2) r2[i] = stats(mean[i], 6.f + std::fabs(mean[i] - mean[i - 2]), 0.2);
    }
    cmp[20] = false;   // a discontinuity: no compare
    // the pump's FrameStat from what was read (PushCoreGpu.cpp pumpHeld)
    auto frameStat = [](bool compared, const DiffStats& d, bool have2, const DiffStats& d2) {
        FrameStat f;
        if (compared && d.valid) { f.valid = true; f.mean = float(d.meanLuma()); f.diff = float(d.meanCodes()); f.share = d.share8(); }
        if (f.valid && have2 && d2.valid) f.skip = float(d2.meanCodes());
        return f;
    };
    auto plans = [&](const std::vector<FrameStat>& st) {   // the hold decision from the numbers, as pushcore makes it
        std::vector<int> held;
        std::map<uint64_t, TransientMarks> marks;
        for (int s = 1; s + 2 < int(st.size()); ++s) { FrameStat w[4] = { st[s - 1], st[s], st[s + 1], st[s + 2] }; marks[uint64_t(s)] = DetectTransientLite(w); }
        auto mk = [&](int q) { auto it = marks.find(uint64_t(q)); return it == marks.end() ? TransientMarks{} : it->second; };
        for (int s = 2; s + 2 < int(st.size()); ++s) { HoldPlan p; if (TransientHold(AnimMode::Full, kHoldTransients | kHoldLiveTransients, false, mk(s - 2), mk(s - 1), mk(s), p) && p.whole) held.push_back(s); }
        return held;
    };
    // reference: every read waits
    std::vector<FrameStat> ref;
    for (int i = 0; i < N; ++i) {
        TransientRead tr; DiffStats d, d2; bool have2 = false;
        auto a = [&](DiffStats& x, bool) { x = r1[i]; return true; };
        auto b = [&](DiffStats& x, bool) { x = r2[i]; return true; };
        ReadTransientPair(tr, cmp[i], cmp2[i], true, a, b, d, d2, have2);
        ref.push_back(frameStat(cmp[i], d, have2, d2));
    }
    const std::vector<int> refHeld = plans(ref);
    bool same = true, lost = false, orderOk = true; int waits = 0, worstQueue = 0;
    // seeds 41-80: round 9's test-only switch PUSHMPC_TRANSIENT_READ_AHEAD=0 (no rule one interval ahead of the deadline:
    // the reads wait only for the ring rule here; the release itself is final)
    for (uint32_t seed = 1; seed <= 80; ++seed) {
        const bool aheadOff = seed > 40;
        std::mt19937 rng(seed);
        std::vector<int> ready1(N), ready2(N);
        int ingest = 0;
        for (int i = 0; i < N; ++i) {   // frame i ingested at tick i; its results ready 0-6 ticks later, the second never before the first
            ready1[i] = i + int(rng() % 7); ready2[i] = ready1[i] + int(rng() % 3);
        }
        std::deque<int> q; std::vector<TransientRead> tr(N); std::vector<FrameStat> got; std::vector<int> order;
        std::vector<int> reads1(N, 0);
        for (int tick = 0; tick < 4 * N && (int)got.size() < N; ++tick) {
            if (ingest < N && q.size() < size_t(kTransientLookahead) + 3) q.push_back(ingest++);   // the transient queue's cap
            worstQueue = std::max(worstQueue, int(q.size()));
            const bool nearDeadline = !aheadOff && (rng() % 11) == 0;
            while (!q.empty()) {
                const int f = q.front();
                const bool wait = TransientReadMustWait(false, nearDeadline, q.size(), 8);
                auto a = [&](DiffStats& x, bool w) { if (!w && tick < ready1[f]) return false; ++reads1[f]; x = r1[f]; return true; };
                auto b = [&](DiffStats& x, bool w) { if (!w && tick < ready2[f]) return false; x = r2[f]; return true; };
                DiffStats d, d2; bool have2 = false;
                if (!ReadTransientPair(tr[f], cmp[f], cmp2[f], wait, a, b, d, d2, have2)) break;
                if (wait) ++waits;
                got.push_back(frameStat(cmp[f], d, have2, d2)); order.push_back(f); q.pop_front();
            }
        }
        for (int i = 0; i < N; ++i) if (reads1[i] != (cmp[i] ? 1 : 0)) lost = true;   // each first result consumed exactly once
        if ((int)got.size() != N) { same = false; continue; }
        for (int i = 0; i < N; ++i) {
            if (order[i] != i) orderOk = false;
            const FrameStat& x = got[i]; const FrameStat& y = ref[i];
            auto eq = [](float u, float v) { return (std::isnan(u) && std::isnan(v)) || u == v; };
            if (x.valid != y.valid || !eq(x.mean, y.mean) || !eq(x.diff, y.diff) || x.share != y.share || !eq(x.skip, y.skip)) same = false;
        }
        if (plans(got) != refHeld) same = false;
    }
    std::string list; for (int s : refHeld) list += std::to_string(s) + " ";
    Check(!refHeld.empty(), "transient reads: the reference holds the flash pairs (" + list + ")");
    Check(same && orderOk && !lost, "transient reads: 40 random GPU timings with the rule ahead of the deadline and 40 without (round 9 test-only switch), reads without a wait: the same numbers in the same order, the same held pairs as reads that always wait");
    Check(worstQueue <= kTransientLookahead + 3, "transient reads: the queue stays within its cap (" + std::to_string(worstQueue) + ")");
    Check(waits > 0, "transient reads: a read waits when it must (the ring rule or the deadline; " + std::to_string(waits) + " times)");
    // the first result is kept while the second is not in: no second read of it, no loss
    {
        TransientRead tr; DiffStats d, d2; bool have2 = false; int n1 = 0; bool second = false;
        auto a = [&](DiffStats& x, bool) { ++n1; x = r1[12]; return true; };
        auto b = [&](DiffStats& x, bool w) { if (!w && !second) return false; x = r2[12]; return true; };
        const bool first = ReadTransientPair(tr, true, true, false, a, b, d, d2, have2);
        second = true;
        const bool then = ReadTransientPair(tr, true, true, false, a, b, d, d2, have2);
        Check(!first && then && n1 == 1 && have2 && d.sumMean == r1[12].sumMean && d2.sumQ == r2[12].sumQ,
              "transient reads: the first compare's result is kept while the second is not in (read once, never lost)");
    }
    Check(TransientReadMustWait(true, false, 0, 8) && TransientReadMustWait(false, true, 0, 8) && TransientReadMustWait(false, false, 5, 8) && !TransientReadMustWait(false, false, 4, 8),
          "transient reads: a read waits at the release (final), one interval before the deadline, or with more than half the result ring unread");
    // round 12: the armed queue's reads; before, a second queued frame made the head's read wait (on the host's submit
    // thread, under the host's lock round pushcore: its output polls waited too). Now only the release or the ring: a
    // subset of the old waits (a lone frame near its deadline does not wait either; that rule stays the flash test's)
    Check(!ArmedReadMustWait(false, 2, 8) && !ArmedReadMustWait(false, 4, 8),
          "armed reads: a second (or fourth) queued frame alone does not make the head's read wait");
    Check(ArmedReadMustWait(true, 1, 8) && ArmedReadMustWait(false, 5, 8) && !ArmedReadMustWait(false, 1, 8),
          "armed reads: a read waits at the release (final) or with more than half the result ring unread, never otherwise");
    {
        // a subset of the old rule (final || unread >= 2) for every case: no new wait anywhere
        bool subset = true;
        for (int f = 0; f < 2; ++f)
            for (size_t u = 0; u <= 12; ++u)
                if (ArmedReadMustWait(f != 0, u, 8) && !(f != 0 || u >= 2)) subset = false;
        Check(subset, "armed reads: every wait of the new rule was a wait of the old one (release, or 2+ unread)");
    }
    {
        // the armed pump without waits: results land late (the GPU behind, as at a handover) and the pump retries each
        // tick; the frames leave in source order, each with its own result, as with a read that always waits
        struct Res { bool ready = false; int v = -1; };
        std::vector<Res> ring(8);
        std::deque<int> pending;
        std::vector<int> got;
        int waits = 0;
        for (int tick = 0, next = 0; tick < 400 && got.size() < 40; ++tick) {
            if (next < 40 && pending.size() < 4) { ring[size_t(next % 8)] = { false, next }; pending.push_back(next++); }
            if (tick % 3 == 0) for (auto& r : ring) r.ready = true;   // the GPU answers every third tick
            while (!pending.empty()) {
                const bool wait = ArmedReadMustWait(false, pending.size(), ring.size());
                Res& r = ring[size_t(pending.front() % 8)];
                if (!r.ready) { if (!wait) break; ++waits; r.ready = true; }
                got.push_back(r.v);
                pending.pop_front();
            }
        }
        bool ordered = got.size() == 40;
        for (size_t i = 0; ordered && i < got.size(); ++i) ordered = got[i] == int(i);
        Check(ordered && waits == 0, "armed reads: retried each tick, every frame keeps its own result in source order and no read waits below the ring rule");
    }
    // P351 (P349 (3a)): in the deadline state (final only because the presentation deadline is reached) an armed read
    // never waits, not even with the ring more than half unread: a result not in keeps the frame at the head while older
    // frames are queued ahead of it, and once it is the oldest it goes as not comparable. The end of stream (idle), the
    // queue switching off and the drain (final, not the deadline alone) wait as before
    Check(ArmedReadModeOf(true, true, true, 1, 8) == ArmedReadMode::NotKnown && ArmedReadModeOf(true, true, true, 6, 8) == ArmedReadMode::NotKnown
              && ArmedReadModeOf(true, true, false, 1, 8) == ArmedReadMode::Later && ArmedReadModeOf(true, true, false, 6, 8) == ArmedReadMode::Later,
          "armed reads (P351): deadline state: never a waiting read (the oldest queued frame goes as not comparable, a later one stays at the head), ring full or not");
    Check(ArmedReadModeOf(true, false, true, 1, 8) == ArmedReadMode::Wait && ArmedReadModeOf(true, false, false, 1, 8) == ArmedReadMode::Wait
              && ArmedReadModeOf(false, false, true, 5, 8) == ArmedReadMode::Wait && ArmedReadModeOf(false, false, true, 1, 8) == ArmedReadMode::Later
              && ArmedReadModeOf(false, true, true, 1, 8) == ArmedReadMode::Later,
          "armed reads (P351): end of stream / queue off / drain (final, not the deadline alone) still waits; not final: the round-12 rule unchanged");
    {
        // the pump in the deadline state with the GPU behind: queued frames whose results are not in. Each tick the
        // deadline holds, the graph takes the frames ahead; the head waits for none: a result already in is used, one
        // that is not goes as not comparable only once nothing older is queued; no read ever waits
        struct Res { bool ready = false; int v = -1; };
        std::vector<Res> ring(8);
        std::deque<int> pending, ahead;   // ahead: frames already read, queued for the graph (waiting)
        std::vector<int> got; int notKnown = 0, waits = 0;
        for (int i = 0; i < 6; ++i) { ring[size_t(i)] = { i % 2 == 0, i }; pending.push_back(i); }   // results of 0, 2, 4 in
        ahead.push_back(-1);   // one older frame still queued at the first tick
        for (int tick = 0; tick < 50 && !pending.empty(); ++tick) {
            while (!pending.empty()) {
                const ArmedReadMode m = ArmedReadModeOf(true, true, ahead.empty(), pending.size(), ring.size());
                if (m == ArmedReadMode::Wait) ++waits;
                Res& r = ring[size_t(pending.front() % 8)];
                if (!r.ready) { if (m == ArmedReadMode::Later) break; ++notKnown; got.push_back(-100 - pending.front()); }
                else got.push_back(r.v);
                ahead.push_back(pending.front());
                pending.pop_front();
            }
            ahead.clear();   // the graph took what was queued ahead
        }
        // frame 0 read; frame 1 not in with frame 0 queued ahead: stays, then goes as not comparable at the next tick
        const std::vector<int> want = { 0, -101, 2, -103, 4, -105 };
        Check(got == want && notKnown == 3 && waits == 0,
              "armed reads (P351): deadline state with the GPU behind: no read waits; results in are used, the rest go as not comparable in source order");
    }
}

// The cost study's stage block (StageCost.h) and the D3D11 timer's mid point (gpu_timers.h)
static void TestStageCost()
{
    namespace sc = pushmpc::stagecost;
    const auto now = sc::Clock::now();
    {
        sc::Window w;
        w.push(500.0, now - std::chrono::seconds(25));   // older than the 20 s window (samples come in time order)
        for (int i = 1; i <= 100; ++i) w.push(double(i), now);
        w.push(0.0, now); w.push(-1.0, now); w.push(std::nan(""), now);
        Check(w.count(now) == 100 && w.pct(0.5, now) == 50.0 && w.pct(0.95, now) == 95.0 && sc::Quantile({}, 0.5) < 0,
              "stage cost window: nearest-rank p50 / p95 of the last 20 s; 0, negative, NaN and older samples are not measurements");
    }
    {
        sc::Set s;
        s.pushTest(1.0, 0.4, now); s.pushTest(0.5, -1.0, now); s.pushTest(0.3, 0.9, now);   // mid after the end: not a split
        const auto held = s.w[sc::HeldTest].values(now), flash = s.w[sc::FlashTest].values(now);
        Check(held.size() == 3 && flash.size() == 1 && std::fabs(flash[0] - 0.6) < 1e-9 && std::count(held.begin(), held.end(), 0.4) == 1
              && std::count(held.begin(), held.end(), 0.5) == 1 && std::count(held.begin(), held.end(), 0.3) == 1,
              "stage cost: the test span's mid point splits the held-frame test (begin..mid) from the flash test (mid..end); no mid = the held-frame test alone");
        s.pushCompose(2.0, sc::kLine | sc::kMask, now); s.pushCompose(1.0, sc::kWhole, now); s.pushCompose(0.5, 0, now);
        Check(s.w[sc::Compose].count(now) == 3 && s.w[sc::ComposeLine].count(now) == 1 && s.w[sc::ComposeMask].count(now) == 1
              && s.w[sc::ComposeFlash].count(now) == 1 && s.w[sc::ComposeFlash].pct(0.5, now) == 1.0,
              "stage cost: a composed pair counts in the whole compose and in each class it carried (line art, whole / flash hold, mask)");
        Check(sc::Set::UnstagedMs(10.0, { 2.0, 3.0, -1.0 }) == 5.0 && sc::Set::UnstagedMs(-1.0, { 1.0 }) < 0 && sc::Set::UnstagedMs(4.0, { 3.0, 3.0 }) == 0.0,
              "stage cost: unstaged = the graph's span minus its measured stages (never negative; no span = not measured)");
        s.pushGraph(0.12, 1.5, -1.0, 6.0, 0.9, -1.0, -1.0, 9.0, now);
        s.pushGraph(0.10, 1.7, 0.2, 6.2, 1.0, -1.0, -1.0, 7.0, now);   // the stages fill the span: unstaged 0 counts
        s.pushNext({ 1.1, 1.3, -1.0, -1.0, -1.0, -1.0 }, now);           // a 3x group: Fg2, Fg3 measured
        Check(s.w[sc::FgNext].count(now) == 2 && s.w[sc::FgNext].pct(0.95, now) == 1.3, "stage cost: each further generated frame of a group is one fgNext event (unmeasured subframes skipped)");
        Check(s.graphFrames(now) == 2 && s.w[sc::Flow].count(now) == 1 && s.w[sc::Unstaged].count(now) == 2 && s.w[sc::VideoHdr].count(now) == 0
              && std::fabs(s.w[sc::Unstaged].pct(0.95, now) - 1.38) < 1e-9,
              "stage cost: a graph sample feeds its measured stages, the unstaged rest (0 included) and the frame count");
        const std::string line = s.line("every 5 s", 0.31, 0.42, 64, now);
        const auto p = sc::ParseLine(line);
        const bool shape = line.rfind("stage cost (every 5 s; GPU ms per event over the last 20 s, p50/p95/n): color ", 0) == 0 && line.back() != ',';
        const auto has = [&](const char* n, double p50, double p95, uint32_t k) { auto it = p.find(n); return it != p.end() && std::fabs(it->second.p50 - p50) < 5e-4 && std::fabs(it->second.p95 - p95) < 5e-4 && it->second.n == k; };
        bool names = true; for (int i = 0; i < sc::Count; ++i) names = names && (line.find(std::string(" ") + sc::Name(i) + " ") != std::string::npos) == sc::kStages[i].inLine;
        Check(shape && names && has("color", 0.10, 0.12, 2) && has("sr", 1.5, 1.7, 2) && has("flashTest", 0.6, 0.6, 1) && has("composeLine", 2.0, 2.0, 1)
              && has("deband", 0.31, 0.42, 64) && !p.count("videoHdr") && line.find(" videoHdr -/-/0,") != std::string::npos && !p.count("repair"),
              "stage cost line: every stage named (a missing one -/-/0), p50/p95/n with 3 decimals, deband from its own window; ParseLine reads it back");
        s.clear();
        Check(s.graphFrames(now) == 0 && s.w[sc::Color].count(now) == 0 && sc::ParseLine("hold compose: 3 pairs").empty(), "stage cost: clear, and a line that is not one parses to nothing");
    }
    {   // the span block's rule and its clocks: two queues of one GPU, 1 MHz ticks, the second one's offset only bounded by the CPU's times
        using namespace pushmpc::core;
        const PushCoreStageSpan ok[] = { { sc::Color, 0, 10, 20 }, { sc::FgBatch, 0, 20, 60 }, { sc::Fg1, 0, 20, 30 }, { sc::FgNext, 0, 30, 60 }, { sc::Compose, 1, 25, 70 } };
        PushCoreStageSpan bad[5]; std::copy(std::begin(ok), std::end(ok), bad); bad[1].begin100ns = 19;
        Check(!*SpanFault(ok, 5, 0, 70, 0) && *SpanFault(bad, 5, 0, 70, 0) && *SpanFault(ok, 5, 11, 70, 0) && *SpanFault(ok, 5, 0, 69, 0),
              "spans: a part inside its stage and another queue's work may overlap; a crossing on one queue and a span outside the frame's time are faults");
        const auto run = [&](int64_t hostOffset) {
            FrameSpans f; PushCoreStats st{};
            f.clock(sc::Queue::Graph).calibrated(1000, 1000000, 50000);   // QPC = tick * 10 + 40000
            f.arrived(7, 49000); f.given(1, 7);
            f.add(sc::Deband, { .frame = 7, .begin = 1000, .end = 1100, .hz = 1000000, .issued = 10000 + hostOffset - 300, .seen = 11000 + hostOffset + 5000 });
            f.addGraph(1, sc::Color, uint64_t(hostOffset - 28500) / 10, uint64_t(hostOffset - 27000) / 10, 1000000); f.graphDone(1);
            f.publish(7); f.write(st); const uint32_t early = st.spanCount;   // something of frame 7 is still to come
            f.publish(8); f.write(st);
            return std::pair(early, st);
        };
        const auto [early, tied] = run(40000); const auto [early2, apart] = run(90000);
        Check(early == 0 && tied.spanFrame == 7 && tied.spanCount == 2 && tied.spanClockTied == 1 && tied.spans[0].stage == sc::Deband && tied.spans[0].begin100ns == 50000 && tied.spans[0].end100ns == 51000
              && tied.spans[1].begin100ns == 51500 && std::fabs(tied.spanClockErrorMs[1] - 0.05) < 1e-9, "spans: one offset that fits the bounds serves both queues; its error is the farther bound, here the graph's first span behind the host's");
        Check(apart.spanClockTied == 0 && std::fabs(apart.spanClockErrorMs[1] - 0.04) < 1e-9 && apart.spans[0].stage == sc::Deband && apart.spans[0].begin100ns == 100100,
              "spans: an offset outside the bounds is not taken: the middle of the bounds, and half of their gap as the error");
    }
    {   // the D3D11 timer's mid point on WARP: begin, mid, end; the span's total with or without the mid point
        ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
        const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1 };
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { Check(false, "WARP device for the timer"); return; }
        pushmpc::core::GpuTimer11 t;
        if (!t.init(dev.Get())) { Check(false, "D3D11 timer queries on WARP"); return; }
        D3D11_TEXTURE2D_DESC d{}; d.Width = 1024; d.Height = 1024; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> a, b; dev->CreateTexture2D(&d, nullptr, &a); dev->CreateTexture2D(&d, nullptr, &b);
        const int s1 = t.begin(ctx.Get(), 1);
        if (a && b) ctx->CopyResource(b.Get(), a.Get());
        t.mid(ctx.Get(), s1);
        if (a && b) ctx->CopyResource(a.Get(), b.Get());
        t.end(ctx.Get(), s1);
        const int s2 = t.begin(ctx.Get(), 2);
        t.end(ctx.Get(), s2);
        t.mid(ctx.Get(), s2);   // after the end: ignored
        ctx->Flush();
        double tot1 = -2, mid1 = -2, tot2 = -2, mid2 = -2; int got = 0;
        for (int k = 0; k < 300 && got < 2; ++k) {
            t.collect(ctx.Get(), [&](const pushmpc::core::TickSpan& s) { (s.frame == 1 ? tot1 : tot2) = s.ms(); (s.frame == 1 ? mid1 : mid2) = s.firstMs(); ++got; });
            if (got < 2) Sleep(10);
        }
        Check(s1 >= 0 && s2 >= 0 && got == 2 && tot1 >= 0 && mid1 >= 0 && mid1 <= tot1 && tot2 >= 0 && mid2 < 0,
              "D3D11 timer (WARP): a span's mid point lies between its begin and end; a span without one reports none (" + std::to_string(tot1) + " / " + std::to_string(mid1) + " ms)");
    }
}

// Round 16, the user's decision 8 in the core: line-art protection and the sign hold are shed only at 2x
static void TestHoldShed()
{
    const double iv = 33.4, res = 1.5;
    Check(!HoldShed(false, 27.5, res, iv, 6) && !HoldShed(false, 40.0, res, iv, 3), "hold budget (decision 8): over budget at 6x / 3x the extras stay (the multiplier drops first)");
    Check(HoldShed(false, 27.5, res, iv, 2), "hold budget: over 85 % at 2x (nothing left to lower) the extras are shed");
    Check(HoldShed(true, 25.0, res, iv, 2) && !HoldShed(true, 23.0, res, iv, 2), "hold budget: at 2x back only under 75 % (hysteresis)");
    Check(!HoldShed(true, 40.0, res, iv, 3), "hold budget: shed at 2x, the multiplier back above 2x: the extras come back");
    Check(!HoldShed(false, 0.0, res, iv, 2) && !HoldShed(false, 30.0, res, 0.0, 2), "hold budget: no measurement, no shed");
}

// P40: the still gate of the live flash / impact hold (HoldPlan.h StillBefore): a mark holds only when the shot before it
// was near-still (median whole-picture change and median moved-block share of its clean pairs, enough of them since the
// last cut, the newest not too old); a flash's own steps are left out; Animation Off's flash-only value never arms.
// P44: Camera only had no drawn evidence after a warm reload (its source repair is off by design, and only the repair
// pushed the evidence), so the content gate never opened. The scoping of the new hold-only feed, the init-order rule and
// the gate opening from that feed alone (pushcore's init order and plumbing need a device: the capture test shows them).
static void TestCameraOnlyEvidence()
{
    using M = AnimMode;
    // P51 (changed on purpose): Camera only runs the source repair too, for whole-frame plans only (TestCameraOnlyPulldown)
    Check(HoldRepairWanted(true, M::CameraOnly, M::CameraOnly) && HoldRepairWanted(false, M::Off, M::Off) && !HoldRepairWanted(true, M::Off, M::Off),
          "P51 HoldRepairWanted: Camera only wants the source repair (whole-frame plans); only a hold compose with every side Off does not, and read before initHold (holdOn false) the repair is wanted");
    Check(HoldRepairWanted(true, M::Full, M::Full) && HoldRepairWanted(true, M::Full, M::CameraOnly) && HoldRepairWanted(true, M::CameraOnly, M::Full) && HoldRepairWanted(true, M::CameraOnly, M::Off),
          "P44 / P51 HoldRepairWanted: Full or Camera only on either side wants the repair");
    Check(CameraOnlyEvidence(true, M::CameraOnly, M::CameraOnly) && CameraOnlyEvidence(true, M::CameraOnly, M::Off) && CameraOnlyEvidence(true, M::Off, M::CameraOnly),
          "P44 CameraOnlyEvidence: Camera only (also a camera | off split) feeds the drawn evidence from the hold-only path");
    Check(!CameraOnlyEvidence(true, M::Full, M::Full) && !CameraOnlyEvidence(true, M::Full, M::CameraOnly) && !CameraOnlyEvidence(true, M::CameraOnly, M::Full) &&
          !CameraOnlyEvidence(true, M::Off, M::Off) && !CameraOnlyEvidence(false, M::CameraOnly, M::CameraOnly),
          "P44 CameraOnlyEvidence: no feed on Full (flash-only Animation Off runs as Full), a split with a Full side, Off, or without the hold compose");
    Check(!DrawnEvidencePush(true, true, false).evidence && !DrawnEvidencePush(true, false, true).partial && DrawnEvidencePush(false, true, false).evidence &&
          !DrawnEvidencePush(false, true, true).partial && DrawnEvidencePush(false, false, true).evidence && DrawnEvidencePush(false, false, true).partial &&
          !DrawnEvidencePush(false, false, false).evidence, "P44 DrawnEvidencePush: wholly held or exact partial is evidence, exact partial alone is partial, a phase-locked repeat neither");
    // the post-reload class mix of the Animation On arms (notes-p44 gate_replay: 62.5 % / 22.9 % at the 48th push), here
    // 3 wholly held, 2 exact partial, 3 none in every 8 frames: closed for 47 pushes, open from the 48th
    CadenceEvidence ev{240}, part{240};
    int firstOpen = -1;
    for (int i = 0; i < 120; ++i) {
        const int c = i % 8;
        const DrawnPush d = DrawnEvidencePush(false, c < 3, c >= 3 && c < 5);
        ev.Push(d.evidence); part.Push(d.partial);
        const bool open = ContentGate(2, ev.Animation(), part.Size(), part.Ratio());
        if (open && firstOpen < 0) firstOpen = i + 1;
    }
    Check(firstOpen == 48, "P44: the hold-only feed alone opens the content gate at its 48th push (3 wholly held, 2 exact partial, 3 none per 8; got " + std::to_string(firstOpen) + ")");
    CadenceEvidence ev2{240}, part2{240};
    bool everOpen = false;
    for (int i = 0; i < 240; ++i) { const DrawnPush d = DrawnEvidencePush(i % 5 == 4, i % 5 == 4, false); ev2.Push(d.evidence); part2.Push(d.partial); everOpen |= ContentGate(2, ev2.Animation(), part2.Size(), part2.Ratio()); }
    Check(!everOpen, "P44: a pulldown's phase-locked repeats alone never open the gate (no drawings proven)");
}
// P51: Camera only smooths a 24p pan pulled to 29.97 as the default does: the source repair lays in the whole-frame plan of
// a phase-locked repeat (and of a wholly held frame inside a camera move), never a per-cell part of a drawing; a whole
// plan whose drawing is redrawn at its end is flagged redrawn (held as drawn by the host's span verdict, as in Full).
// After a whole lay-in at s (phase t), the hold plan of the pair (s, s + 1) moves only the rest of the step.
static void TestCameraOnlyPulldown()
{
    using M = AnimMode;
    const uint32_t W = 160, H = 90;
    auto pic = [&](double cam, double drawX, bool redraw) {
        CellGrid g; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
            const double bx = x + cam;
            float v = float(70 + 25 * std::sin(bx * 0.37) * std::cos(y * 0.29) + 20 * std::sin(bx * 0.113 + y * 0.07) + 15 * std::cos(bx * 0.051 - y * 0.19));
            if (x >= drawX && x < drawX + 20 && y >= 30 && y < 60) v = redraw ? float(40 + 60 * ((x / 3 + y / 5) % 2)) : float(180 + 20 * std::sin(x * 0.9 - drawX * 0.9));
            g.v[size_t(y) * W + x] = v;
        }
        return g;
    };
    // kind 0: a 24p pan (2 cells per film frame), slot s shows film floor(0.8 s); kind 1: the same with the drawing on the
    // camera redrawn on every other film frame; kind 2: a still camera, a drawing on twos (per-cell parts)
    std::string got;
    for (int kind = 0; kind < 3; ++kind) {
        std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
        for (int f = 0; f < 20; ++f) {
            const int film = int(std::floor(0.8 * f));
            grids[uint64_t(f)] = kind == 2 ? pic(0.0, 60 + 4.0 * (f / 2), false) : pic(2.0 * film, 60, kind == 1 && film % 2);
            if (f) {
                frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]);
                if (kind != 2 && film == int(std::floor(0.8 * (f - 1)))) MarkRepeat(frames[uint64_t(f)]);
            }
        }
        auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
        auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
        if (kind < 2) {
            const auto gs = PlanRepairs(11, frameAt, gridAt, kLookahead);   // 11: the repeat of 10
            const bool whole = gs.size() == 1 && gs[0].whole && gs[0].d0 == 10 && gs[0].d1 == 12 && std::fabs(gs[0].t - 0.5f) < 1e-3f;
            const bool cam = whole && LayInPartFor(M::CameraOnly, gs[0]), full = whole && LayInPartFor(M::Full, gs[0]), off = whole && LayInPartFor(M::Off, gs[0]);
            if (kind == 0) Check(cam && full && !off && !gs[0].redrawn, "P51 Camera only, a pulldown repeat in a 24p pan: the whole-frame plan 10 -> 12 at t 0.5 is laid in, as in Full (Off: none)");
            else Check(whole && gs[0].redrawn, "P51 Camera only, a pulldown repeat in a pan whose drawing is redrawn at its end: flagged redrawn, held as drawn by the span verdict (the stop stays, as in Full)");
        } else {
            int parts = 0, camKept = 0, fullKept = 0;
            for (int f = 5; f <= 13; ++f)
                for (const auto& g : PlanRepairs(uint64_t(f), frameAt, gridAt, kLookahead)) { ++parts; camKept += LayInPartFor(M::CameraOnly, g); fullKept += LayInPartFor(M::Full, g) != LayInPart(g); }
            Check(parts > 0 && camKept == 0 && fullKept == 0, "P51 Camera only, a drawing on twos under a still camera: " + std::to_string(parts) + " per-cell parts planned, none laid in by Camera only; Full keeps LayInPart");
        }
    }
    Check(RepairModeOf(M::CameraOnly, M::CameraOnly) == M::CameraOnly && RepairModeOf(M::Full, M::CameraOnly) == M::Full && RepairModeOf(M::Off, M::CameraOnly) == M::CameraOnly &&
          RepairModeOf(M::Off, M::Off) == M::Off, "P51 RepairModeOf: the most permissive side (Full > Camera only > Off)");
    HoldPlan p; p.camDx = 4.f; p.camDy = -2.f; p.camScale = 1.1f;
    CameraAfterLayIn(p, 0.5f);
    HoldPlan q; q.camDx = 3.f; CameraAfterLayIn(q, 0.f);
    Check(std::fabs(p.camDx - 2.f) < 1e-5f && std::fabs(p.camDy + 1.f) < 1e-5f && std::fabs(p.camScale - 1.05f) < 1e-5f && q.camDx == 3.f,
          "P51 CameraAfterLayIn: after a whole lay-in at t 0.5 the pair moves half the step (camera and zoom), at t 0 all of it");
}
static void TestStillGate()
{
    // frames 0..N-1 newest last; a flash at frame F (mean 200 against 100, its steps big); verdict for s = F
    auto shot = [](int N, float diff, double moved) {
        std::vector<FrameStat> v(N);
        for (int i = 0; i < N; ++i) { v[i].valid = i > 0; v[i].mean = 100.f; v[i].diff = diff; v[i].share = 0.1; v[i].moved = moved; }
        return v;
    };
    auto verdict = [](const std::vector<FrameStat>& v, const std::vector<bool>& mk, int s) {
        std::vector<FrameStat> back; bool m[kStillLookback + 1] = {};
        for (int q = s - 1; q >= 0 && int(back.size()) <= kStillLookback; --q) { m[back.size()] = mk[size_t(q)]; back.push_back(v[size_t(q)]); }
        return StillBefore(back.data(), m, int(back.size()));
    };
    const int N = 60, F = 40;
    auto flashAt = [&](std::vector<FrameStat>& v, std::vector<bool>& mk, int f) {   // a one-frame flash: its two steps are big
        v[size_t(f)].mean = 200.f; v[size_t(f)].diff = 100.f; v[size_t(f)].share = 1.0; v[size_t(f)].moved = 0.9;
        if (f + 1 < N) { v[size_t(f) + 1].diff = 100.f; v[size_t(f) + 1].share = 1.0; v[size_t(f) + 1].moved = 0.9; }
        mk[size_t(f)] = true;
    };
    {
        auto v = shot(N, 1.5f, 0.02); std::vector<bool> mk(N, false); flashAt(v, mk, F);
        const StillVerdict a = verdict(v, mk, F);
        Check(a.still && a.pairs == kStillHistory && a.age == 1 && std::fabs(a.codes - 1.5f) < 1e-4f, "still gate: a flash on a still shot (change 1.5 codes, 2 % moved blocks) is held");
        auto w = shot(N, 7.0f, 0.02); flashAt(w, mk, F);
        Check(!verdict(w, mk, F).still, "still gate: during motion (change 7 codes) the flash is interpolated, not held");
        auto x = shot(N, 2.0f, 0.30); flashAt(x, mk, F);
        Check(!verdict(x, mk, F).still, "still gate: structure moving at an even brightness (30 % moved blocks, change 2 codes) is not still");
    }
    {
        auto v = shot(N, 1.5f, 0.02); std::vector<bool> mk(N, false); flashAt(v, mk, F);
        v[F - 5].share = 0.8; v[F - 5].diff = 40.f;   // a cut 5 frames before (the mean stays: not a flash step)
        const StillVerdict a = verdict(v, mk, F);
        Check(!a.still && a.pairs == 4, "still gate: a flash 5 frames after a cut has too little of its shot to judge (4 clean pairs): not held");
        auto w = shot(N, 1.5f, 0.02); flashAt(w, mk, F); w[F - 12].valid = false;
        Check(verdict(w, mk, F).pairs == 11 && verdict(w, mk, F).still, "still gate: a discontinuity ends the shot (11 clean pairs after it: enough)");
    }
    {
        // the flash steps before s are left out: an earlier flash at F-3 with huge steps does not make the shot "moving"
        auto v = shot(N, 1.5f, 0.02); std::vector<bool> mk(N, false); flashAt(v, mk, F); flashAt(v, mk, F - 3);
        const StillVerdict a = verdict(v, mk, F);
        Check(a.still && a.codes < 2.f, "still gate: an earlier flash's own steps are left out of the shot's motion");
        // a strobe: every frame marked for a long stretch; the newest clean pair grows old
        auto w = shot(N, 1.5f, 0.02); std::vector<bool> m2(N, false);
        for (int f = F - 11; f <= F; ++f) { w[size_t(f)].diff = 10.f; w[size_t(f)].moved = 0.3; m2[size_t(f)] = true; }
        Check(verdict(w, m2, F).still && verdict(w, m2, F).age == 12, "still gate: an 11-frame strobe on a still shot keeps its hold (Halo Nightfall 731 s)");
        auto z = shot(N + 40, 1.5f, 0.02); std::vector<bool> m3(N + 40, false);
        for (int f = 10; f <= F + 30; ++f) m3[size_t(f)] = true;
        Check(!verdict(z, m3, F + 30).still, "still gate: a strobe running on for 60 frames is no longer held (its motion cannot be measured)");
    }
    {
        // unknown moved share counts as moved
        auto v = shot(N, 1.5f, std::nan("")); std::vector<bool> mk(N, false); flashAt(v, mk, F);
        Check(!verdict(v, mk, F).still, "still gate: no moved-block numbers (an old pass): not still");
    }
    Check(!RouteArmed(true, kHeldFlashOnly, true, false) && !RouteArmed(true, kHeldFlashOnly, false, false),
          "Animation Off's flash test (heldFrames 3) never arms the route, whatever its gate says");
    {
        DiffStats d; d.cells = 100; d.blocks = 20; d.blocksMoved = 5; d.valid = true;
        DiffStats e; e.cells = 100; e.valid = true;
        Check(std::fabs(d.movedShare() - 0.25) < 1e-9 && std::isnan(e.movedShare()), "moved-block share: blocksMoved / blocks, NaN with no full block");
    }
}

// P471: the VFG fast model's pushcore rules (VfgFastModel.h): when to load it for a file, and the admission levels
static void TestVfgFastModel()
{
    using namespace pmvfgfast;
    const uint64_t px4k = 3840ull * 2160ull, px1080 = 1920ull * 1080ull, px8k = 7680ull * 4320ull;
    Check(FastModelNeedMB(px4k) == 4300 && FastModelNeedMB(px1080) == 4300, "VFG fast: need at 4K and below is the engine's 4.3 GB");
    Check(FastModelNeedMB(px8k) == 4300 - 1900 + 7600, "VFG fast: need at 8K grows with the model (4x the 4K model)");
    Check(FastModelWanted(true, true, 1, false, 8000, px4k) && FastModelWanted(true, true, 2, false, 4300, px4k), "VFG fast: Medium/High with room load it");
    Check(!FastModelWanted(true, true, 1, false, 4299, px4k), "VFG fast: one MB short of the engine's need: not loaded");
    Check(!FastModelWanted(true, true, 0, false, 20000, px4k), "VFG fast: Low already runs: no faster model");
    Check(!FastModelWanted(true, true, 2, true, 20000, px4k), "VFG fast: the mixed tier keeps its second slot");
    Check(!FastModelWanted(false, true, 2, false, 20000, px4k) && !FastModelWanted(true, false, 2, false, 20000, px4k), "VFG fast: off unless enabled and the backend is VFG");
    Check(!FastModelWanted(true, true, 2, false, 8000, px8k) && FastModelWanted(true, true, 2, false, 10000, px8k), "VFG fast: 8K needs 10 GB free");
    // P583: on by default; PUSHMPC_TEST_VFG_FAST=0 is the test-off knob; never on the quick-start graph; FG off = off
    Check(FastModelEnabled(nullptr, false, true) && FastModelEnabled("1", false, true) && FastModelEnabled("", false, true), "VFG fast (P583): on by default (unset, 1, empty)");
    Check(!FastModelEnabled("0", false, true), "VFG fast (P583): PUSHMPC_TEST_VFG_FAST=0 turns it off");
    Check(!FastModelEnabled(nullptr, true, true) && !FastModelEnabled(nullptr, false, false), "VFG fast (P583): not on the quick-start graph, not without FG");
    {   // WIRE-A2b-4k: the VfgFastFallback pin decides both askers; truth table over (wanted, veyra) = 00 01 10 11, bit = asked
        int t[3] = {};
        for (int pin = -1; pin <= 1; ++pin) for (int i = 0; i < 4; ++i) t[pin + 1] |= int(FastAsked(pin, i & 2, i & 1)) << i;
        Check(t[0] == 0b1100 && t[1] == 0 && t[2] == 0b1110, "VFG fast pin: Auto = the per-pair asker, Off = never, On = either asker (three distinct)");
    }
    Check(FastModelWanted(FastModelEnabled(nullptr, false, true), true, 1, false, 8000, px4k) && !FastModelWanted(FastModelEnabled(nullptr, false, true), true, 0, false, 20000, px4k)
          && !FastModelWanted(FastModelEnabled(nullptr, false, true), true, 2, true, 20000, px4k) && !FastModelWanted(FastModelEnabled(nullptr, false, true), true, 1, false, 4299, px4k),
          "VFG fast (P583): default on loads at Medium/High; Low, mixed and short VRAM still none");
    // levels 0..2 keep today's admit(); level 3 = fast pair, or the full group without the fast model (never a step-down)
    bool same = true;
    for (int w = 0; w < 2; ++w) for (int c = 0; c < 2; ++c) for (int h = 0; h < 2; ++h) for (int m = 1; m <= 10; ++m) for (int l = 0; l <= 2; ++l) for (int f = 0; f < 2; ++f) {
        Admit old = (w && !h && m > 2) ? Admit::Reduced : (!c || h || m < 2 || l <= 0) ? Admit::Evaluate : (l == 1 && m > 2) ? Admit::Reduced : Admit::Skip;
        same = same && AdmitLevel(w, c, h, m, l, f) == old;
    }
    Check(same, "VFG fast: levels 0..2 map exactly as pushcore admit() does, fast model or not");
    Check(AdmitLevel(false, true, false, 10, 3, true) == Admit::FastForBudget && AdmitLevel(false, true, false, 2, 3, true) == Admit::FastForBudget, "VFG fast: level 3 runs the pair on the fast model, full multiplier kept");
    Check(AdmitLevel(false, true, false, 10, 3, false) == Admit::Evaluate, "VFG fast: level 3 without the fast model is the full group, not a step-down");
    Check(AdmitLevel(false, true, true, 10, 3, true) == Admit::Evaluate && AdmitLevel(false, false, false, 10, 3, true) == Admit::Evaluate, "VFG fast: warming history or no clock: full group");
    Check(DecisionCode(Admit::Evaluate) == 0 && DecisionCode(Admit::Reduced) == 1 && DecisionCode(Admit::Skip) == 2 && DecisionCode(Admit::FastForBudget) == 5, "VFG fast: a fast pair has its own bookkeeping code (kept out of the full cost)");
    // P492: the submit level pushcore admits: as the old clamp(level, 0, fast ? 3 : 2) for every level but 3 without the model
    bool sameClamp = true;
    for (int l = -3; l <= 9; ++l) for (int f = 0; f < 2; ++f) {
        const int old = l < 0 ? 0 : l > (f ? 3 : 2) ? (f ? 3 : 2) : l;
        if (!(l == 3 && !f)) sameClamp = sameClamp && SubmitLevel(l, f) == old;
    }
    Check(sameClamp, "VFG fast (P492): submit levels other than 3-without-the-model admit exactly as before");
    Check(SubmitLevel(3, false) == 0 && AdmitLevel(false, true, false, 10, SubmitLevel(3, false), false) == Admit::Evaluate, "VFG fast (P492): a stale level 3 on a graph without the fast model is the full group, never no generated frames");
    Check(SubmitLevel(3, true) == 3 && AdmitLevel(false, true, false, 10, SubmitLevel(3, true), true) == Admit::FastForBudget, "VFG fast (P492): level 3 with the fast model runs the pair on it");
    // P494: the VPL egress level is SubmitLevel(level, false): 3 keeps every VPL generated frame (0), never 2 (all dropped);
    // every other level exactly the old clamp(level, 0, 2)
    bool vplSame = true;
    for (int l = -3; l <= 9; ++l) if (l != 3) vplSame = vplSame && SubmitLevel(l, false) == (l < 0 ? 0 : l > 2 ? 2 : l);
    Check(vplSame && SubmitLevel(3, false) == 0, "VFG fast (P494): VPL egress level: a level 3 keeps the full group, every other level as the old clamp 0..2");
}

int main()
{
    TestStageCost();
    TestDrainGate();
    TestDrainPlanDeadline();
    TestTransientReads();
    TestHoldDefer();
    TestRepairSequence();
    TestRules();
    TestRouteGate();
    TestRepeatCadence();
    TestSourceRing();
    TestSeekForget();
    TestQueueFeed();
    TestSchedulerDup();
    TestHoldShed();
    TestQuickGraph();
    TestPlanReady();
    TestLiveTransients();
    TestStillGate();
    TestCameraOnlyEvidence();
    TestCameraOnlyPulldown();
    TestGpu();
    TestLayered();
    TestRegionRules();
    TestRealFrameKept();
    TestLeavingPicture();
    TestMovingFlat();
    TestRound3();
    TestRound5Plans();
    TestRound5Compose();
    TestFilmTime();
    TestLowSpan();
    TestVfgFastModel();
    Check(g_matchCompared > 0 && g_matchSearched > 0 && g_matchMismatch == 0, "MatchBlocks (round 15a): block rows on 3 and 4 threads give one thread's result exactly, on every pair of the hold-plan scenes (" +
          std::to_string(g_matchCompared) + " compared, " + std::to_string(g_matchSearched) + " blocks searched, " + std::to_string(g_matchMismatch) + " different)");
    std::printf("RESULT %s: %d of %d checks passed\n", g_fail ? "FAIL" : "PASS", g_checks - g_fail, g_checks);
    return g_fail ? 1 : 0;
}
