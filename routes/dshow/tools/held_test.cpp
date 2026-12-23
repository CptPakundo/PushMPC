// held_test: the WARP suite of the held frames: the passes of PushCoreHeld.h and PushCoreHold.h and the D3D11 timer, no GPU needed.
// The rules without a device are modules of logic_test (held on tests/data/held.txt, stage_cost, vfg_fast).
//  1. The GPU test on WARP: a synthetic animation clip, NV12, drawn on twos and threes with grain and
//     block flicker on every frame, plus frames where only a small element changes; PushCoreHeld.h's pass must call
//     the repeats held and every real change distinct.
//  2. The output spacing: the clip's decisions through the Retimer, the outputs placed as EnhanceGraph places them
//     (FrameBatch::interpolate between the pair's timestamps): every output step must be on the 1/k grid, steps are
//     even within each held span, and a pan drawn on twos moves the same distance in every output.
//  3. The hold's compose on layered and hand-built pictures, and the D3D11 timer's mid point.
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
#include <map>
#include <random>
#include <string>
#include <vector>

#include "../../../logic/picture/HeldFrames.h"
#include "PushCoreHeld.h"
#include "../../../logic/picture/HoldPlan.h"
#include "PushCoreHold.h"
#include "engine/src/gpu_timers.h"

using Microsoft::WRL::ComPtr;
using namespace pushmpc::held;

static int g_fail = 0, g_checks = 0;
// A clip as the planner reads it: each frame's cell grid and its regions against the frame before. Round 16: what the
// host lays in: PlanRepairs keeps a redrawn part with its verdict (the host decides once per span, at its first frame:
// source_repair.cpp repairWith); laid() is a single plan's view: the parts not judged redrawn.
struct PlanClip {
    std::map<uint64_t, CellGrid> grids; std::map<uint64_t, RegionFrame> frames;
    void add(int f, CellGrid g) { grids[uint64_t(f)] = std::move(g); if (f) frames[uint64_t(f)] = CompareRegions(grids[uint64_t(f - 1)], grids[uint64_t(f)]); }
    template <class... A> std::vector<RepairGroup> plan(uint64_t s, A&&... a) const
    {
        auto frameAt = [this](uint64_t q) -> const RegionFrame* { auto it = frames.find(q); return it == frames.end() ? nullptr : &it->second; };
        auto gridAt = [this](uint64_t q) -> const CellGrid* { auto it = grids.find(q); return it == grids.end() ? nullptr : &it->second; };
        return PlanRepairs(s, frameAt, gridAt, kLookahead, std::forward<A>(a)...);
    }
    template <class... A> std::vector<RepairGroup> laid(uint64_t s, A&&... a) const
    {
        auto g = plan(s, std::forward<A>(a)...);
        g.erase(std::remove_if(g.begin(), g.end(), [](const RepairGroup& x) { return x.redrawn; }), g.end());
        return g;
    }
};
static void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok) ++g_fail;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
}
#include "held_areas.h"   // TestAreas: the areas left alone in the compose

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
// (stall ratio min/max per-frame step >= 0.8, as the critic's T1), the background is never repaired, and B is caught as well
// as A (out of phase).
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
    PlanClip pc;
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
        pc.add(f, std::move(g));
    }
    const auto& g0 = pc.grids[0];
    const RegionFrame& f3 = pc.frames[3];
    char b0[200]; std::snprintf(b0, sizeof(b0), "camera shift found on the panning background: %.2f, %.2f cells (truth %.2f, 0)", f3.dx, f3.dy, -3.0 / g0.cell);
    Check(std::fabs(f3.dx + 3.0 / g0.cell) < 0.25 && std::fabs(f3.dy) < 0.25, b0);
    Check(pc.frames[uint64_t(cutAt)].cut && !pc.frames[3].cut, "the cut frame is a cut, a pan frame is not");
    // repairs per frame, and the positions they give
    std::vector<double> shownA(N), shownB(N);
    int repA = 0, repB = 0, bgRepaired = 0;
    const uint32_t W = g0.w, cell = g0.cell;
    for (int f = 0; f < N; ++f) {
        shownA[f] = Layered::posA(f); shownB[f] = Layered::posB(f);
        if (f < 3 || f + 3 >= N) continue;
        const auto groups = pc.laid(uint64_t(f));
        for (const auto& g : groups) {
            auto covers = [&](double x, double y) { const uint32_t cx = uint32_t(x / cell), cy = uint32_t(y / cell); return cx < W && g.mask[size_t(cy) * W + cx] != 0; };
            if (covers(Layered::posA(f) + 60, 270) || covers(Layered::posA(f), 211) || covers(Layered::posA(f), 329)) {   // the outline (flat insides never change)
                shownA[f] = Layered::posA(int(g.d0)) + g.t * (Layered::posA(int(g.d1)) - Layered::posA(int(g.d0))); ++repA; }
            if (covers(Layered::posB(f) - 50, 300) || covers(Layered::posB(f), 251) || covers(Layered::posB(f), 349)) {
                shownB[f] = Layered::posB(int(g.d0)) + g.t * (Layered::posB(int(g.d1)) - Layered::posB(int(g.d0))); ++repB; }
            if (covers(900, 60) || covers(40, 500)) ++bgRepaired;
        }
    }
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
    // the mouth (threes) inside A (twos): where it is redrawn inside A's span and then kept, A's pair starts at the
    // redrawn frame (substitution), so the new mouth moves with the body instead of being cut out of it
    int subst = 0;
    for (int f = 3; f + 3 < N; ++f)
        for (const auto& g : pc.laid(uint64_t(f))) subst += g.pairFrom != g.d0;
    Check(subst > 0, "a mouth redrawn inside the body's span: substitution pairs (" + std::to_string(subst) + ")");
}

// round 5: the hold compose (PushCoreHold.h) on WARP; the hold plans (HoldPlan.h) are rows of tests/data/held.txt (hold/..)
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

// The D3D11 timer's mid point (gpu_timers.h) on WARP: begin, mid, end; the span's total with or without the mid point.
static void TestTimer11()
{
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

int main()
{
    TestTimer11();
    TestGpu();
    TestLayered();
    TestRound5Compose();
    TestAreas();
    std::printf("RESULT %s: %d of %d checks passed\n", g_fail ? "FAIL" : "PASS", g_checks - g_fail, g_checks);
    return g_fail ? 1 : 0;
}
