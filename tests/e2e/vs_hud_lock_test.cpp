// hud_lock_test: HUD Lock on the CPU engines (no GPU, every OS; CI: vsplugin-portable on windows / ubuntu / macos,
// apple on macOS, capture's build). What every port checks:
//  1. the rule on this compiler and CPU: pushmpc::hud::golden::Hash() == 0x7b0ca81d6caf3215 (the MSVC x64 value that
//     the WARP run ties to the D3D12 passes);
//  2. the adapter every CPU engine calls (hud_planes.h) against hud::Lock itself, and its forms against each other:
//     planar 8-bit = NV12 (interleaved CbCr, the '420v' buffers), planar 16-bit = P010-style interleaved 16-bit, the
//     high-aligned 'x420' words (VideoToolbox's 10-bit buffers) against the 10-bit planar form;
//  3. the portable engine's own path (its 16-bit planes, its threads) against a serial hud::Lock on the same frames,
//     at 8 and 10 bits: identical weights (index and float bits), counts, gate state and composed bytes; lock off =
//     bit-identical to the interpolation without a lock; Auto on the null scene composes nothing (state 4) and on the
//     logo scene opens (state 1); a HUD that disappears is released on that very pair (B shows no HUD: nothing composed);
//  4. the PushFlow route (ml_backend.h MlBackend) on a stand-in for pmml's Interpolator (a plain blend of A and B): lock on = lock off composed by the rule from A,
//     bit for bit, a hard cut included (its held frame is composed as a copy), and every real frame byte-identical to
//     its source (the stored frames are never composed into).
// Scenes: pushmpc/hud_scene.h at 448x256 (the fidelity runs' size and colour path).
#include "hud_planes.h"   // first: it sets how the rule compiles (contraction off)
#include "pushmpc/hud_lock_golden.h"
#if defined(__clang__)   // the scenes' numbers as on every other compiler (no contraction; gpu_hud_harness does the same)
#pragma float_control(push)
#pragma clang fp contract(off)
#endif
#include "pushmpc/hud_scene.h"
#if defined(__clang__)
#pragma float_control(pop)
#endif
#ifndef HUD_LOCK_TEST_NO_ENGINE   // defined: the rule and the adapter only (header-only; no engine to link)
#include "portable_engine.h"
#endif
#if __has_include("ml_backend.h") && __has_include("pmml/pmml.h")   // header-only: MlBackend on a stand-in interpolator
#include "ml_backend.h"
#include "ml_times.h"
#include <map>
#define HUD_LOCK_TEST_ML 1
#endif
#include <cinttypes>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "../support/areas_golden.h"
#include "../contract/logic_test.h"   // the one runner: modules, CHECK_MSG, the verdict line

using namespace pmvs;
namespace hud = pushmpc::hud;
namespace scn = pushmpc::hud::scene;

constexpr uint32_t W = 448, H = 256, CW = W / 2, CH = H / 2;

// one source frame of a scene as BT.709 limited 4:2:0, 8-bit planes (the harness's colour path)
struct I420 { std::vector<uint8_t> y, u, v; };
static I420 SceneFrame(const scn::HudScene& s, double t)
{
    std::vector<uint8_t> rgb;
    s.rgb(t, rgb);
    I420 f;
    scn::RgbToI420(rgb, s.W, s.H, f.y, f.u, f.v);
    return f;
}
static scn::HudScene Scene(const char* name)
{
    scn::HudScene s; s.set(name); s.W = W; s.H = H; return s;
}
// 16-bit packed planes at `bits` (the 8-bit frame scaled up)
struct P16 { std::vector<uint16_t> y, u, v; };
static P16 Widen(const I420& f, int bits)
{
    P16 p; const int sh = bits - 8;
    for (auto [s, d] : { std::pair{ &f.y, &p.y }, std::pair{ &f.u, &p.u }, std::pair{ &f.v, &p.v } }) {
        d->resize(s->size());
        for (size_t i = 0; i < s->size(); ++i) (*d)[i] = uint16_t((*s)[i] << sh);
    }
    return p;
}
static bool SameWeights(const hud::Lock& a, const hud::Lock& b)
{
    const auto& x = a.Weights(); const auto& y = b.Weights();
    if (x.size() != y.size()) return false;
    for (size_t i = 0; i < x.size(); ++i)
        if (x[i].index != y[i].index || std::memcmp(&x[i].weight, &y[i].weight, 4) != 0) return false;
    return true;
}
static bool SameCounts(const hud::Lock& a, const hud::Lock& b)
{
    return a.LockedPixels() == b.LockedPixels() && a.MovingPixels() == b.MovingPixels() && a.ProofMode() == b.ProofMode() && a.CountSamples() == b.CountSamples();
}

// ------------------------------------------------------------------------------------------------ 1. the rule
LOGIC_MODULE(golden)
{
    const uint64_t h = hud::golden::Hash();
    std::printf("HUD golden hash %016" PRIx64 " (want 7b0ca81d6caf3215)\n", h);
    CHECK_MSG(h == 0x7b0ca81d6caf3215ull, "golden hash %016" PRIx64 ": the rule computes differently with this compiler / CPU", h);
}

// behind a seek the first count comes and Auto finds a logo at the same picture, wherever the film was before
LOGIC_MODULE(seek)
{
    const auto logo = Scene("logo"), none = Scene("null"); std::vector<int> at, first;
    const auto planes = [](const I420& x) { hudlock::Planes<uint8_t> p; p.y = x.y.data(); p.u = x.u.data(); p.v = x.v.data(); p.ys = W; p.cs = CW; return p; };
    for (const int before : { 0, 24, 25, 30, 47 }) {   // so many pictures without one, then the seek; 0: the film begins there
        hudlock::PlaneLock lock; lock.Configure(hud::kAuto, 8); I420 prev; int found = -1, counted = -1; uint64_t had = 0;
        for (int k = 0; k < before + 90 && found < 0; ++k) {
            const bool reset = k == 0 || k == before; const I420 f = SceneFrame(k < before ? none : logo, double(k < before ? k : k - before));
            lock.Real(planes(f), planes(reset ? f : prev), W, H, reset); prev = f;
            if (k == before) had = lock.Rule()->CountSamples();
            if (counted < 0 && k >= before && lock.Rule()->CountSamples() > had) counted = k - before;
            if (k >= before && lock.Gate().Composing()) found = k - before;
        }
        at.push_back(found); first.push_back(counted);
    }
    std::printf("HUD Lock Auto finds the logo at picture %d; behind a seek at %d %d %d %d\n", at[0], at[1], at[2], at[3], at[4]);
    struct Read { mutable int times = 0; int width() const { return int(W); } int height() const { return int(H); } bool Counting() const { return true; } unsigned LockedPixels() const { ++times; return 0; } unsigned MovingPixels() const { return W * H; } } lock;
    // the rule both Auto gates share (Subtitle Hold's in the core too). The picture behind a seek at which what it says changes, 0: it does not
    const auto change = [](hud::FoundGate& g, double pixels, int pictures) { for (int k = 1; k <= pictures; ++k) { g.Next(k == 1); if (g.Due() && g.Look(pixels, 10000)) return k; } return 0; };
    for (const int before : { 0, 5, 24, 25, 30, 35, 100 }) {
        hud::FoundGate g(0.004, 0.0005); const int none = change(g, 0, before), found = change(g, 50, 100), stays = change(g, 50, 100), gone = change(g, 1, 500);
        CHECK_MSG(!none && found == 36 && !stays && g.Found() == false && gone == 120, "a seek at picture %d: found %d pictures behind it, gone %d behind another one", before, found, gone);
    }
    hud::AutoGate gate(hud::kAuto); for (int k = 0; k < 36; ++k) gate.Poll(lock, k == 0);
    CHECK_MSG(lock.times == 3, "the gate read the lock %d times in 36 pictures, want 3", lock.times);   // an engine's reading may sum its newest sample
    const auto same = [](const std::vector<int>& v) { return v[0] > 0 && std::count(v.begin(), v.end(), v[0]) == int(v.size()); };
    CHECK_MSG(same(at), "Auto finds the logo at another picture behind a seek");
    CHECK_MSG(same(first), "the first count: at picture %d; behind a seek at %d %d %d %d", first[0], first[1], first[2], first[3], first[4]);
}

// ------------------------------------------------------------------------------------------------ 2. the adapter's forms
LOGIC_MODULE(forms)
{
    const auto sc = Scene("logo");
    hudlock::PlaneLock planar8, nv12, planar16, inter16, ten, x420;
    planar8.Configure(hud::kOn, 8); nv12.Configure(hud::kOn, 8);
    planar16.Configure(hud::kOn, 10); inter16.Configure(hud::kOn, 10);
    ten.Configure(hud::kOn, 10); x420.Configure(hud::kOn, 16);
    hud::Lock raw(0);   // the rule itself on the 8-bit planes
    I420 prev; std::vector<uint8_t> nvPrev; P16 p16Prev; std::vector<uint16_t> i16Prev, xPrev;
    size_t composedFrames = 0, tieDiffs = 0, bigDiffs = 0;
    bool weightsOk = true, countsOk = true, composeOk = true, gridOk = true;
    for (int k = 0; k < 72; ++k) {
        const I420 f = SceneFrame(sc, double(k));
        // NV12 / 16-bit interleaved / x420 (10 bits high-aligned) copies of the same picture
        std::vector<uint8_t> nv(size_t(W) * H + size_t(CW) * CH * 2);
        std::memcpy(nv.data(), f.y.data(), f.y.size());
        for (size_t i = 0; i < f.u.size(); ++i) { nv[f.y.size() + 2 * i] = f.u[i]; nv[f.y.size() + 2 * i + 1] = f.v[i]; }
        const P16 p16 = Widen(f, 10);
        std::vector<uint16_t> i16(nv.size()), xw(nv.size());
        for (size_t i = 0; i < p16.y.size(); ++i) i16[i] = p16.y[i];
        for (size_t i = 0; i < p16.u.size(); ++i) { i16[p16.y.size() + 2 * i] = p16.u[i]; i16[p16.y.size() + 2 * i + 1] = p16.v[i]; }
        for (size_t i = 0; i < i16.size(); ++i) xw[i] = uint16_t(i16[i] << 6);
        const bool reset = k == 0;
        const I420& a = reset ? f : prev;
        auto pl8 = [](const I420& x) { hudlock::Planes<uint8_t> p; p.y = x.y.data(); p.u = x.u.data(); p.v = x.v.data(); p.ys = W; p.cs = CW; return p; };
        auto nvp = [](const std::vector<uint8_t>& x) { hudlock::Planes<uint8_t> p; p.y = x.data(); p.u = x.data() + size_t(W) * H; p.v = p.u + 1; p.ys = W; p.cs = 2 * CW; p.cstep = 2; return p; };
        auto i16p = [](const std::vector<uint16_t>& x) { hudlock::Planes<uint16_t> p; p.y = x.data(); p.u = x.data() + size_t(W) * H; p.v = p.u + 1; p.ys = W; p.cs = 2 * CW; p.cstep = 2; return p; };
        planar8.Real(pl8(f), pl8(a), W, H, reset);
        nv12.Real(nvp(nv), nvp(reset ? nv : nvPrev), W, H, reset);
        planar16.Real(hudlock::Packed(p16.y.data(), p16.u.data(), p16.v.data(), W, CW),
                      reset ? hudlock::Packed(p16.y.data(), p16.u.data(), p16.v.data(), W, CW) : hudlock::Packed(p16Prev.y.data(), p16Prev.u.data(), p16Prev.v.data(), W, CW), W, H, reset);
        inter16.Real(i16p(i16), i16p(reset ? i16 : i16Prev), W, H, reset);
        ten.Real(hudlock::Packed(p16.y.data(), p16.u.data(), p16.v.data(), W, CW),
                 reset ? hudlock::Packed(p16.y.data(), p16.u.data(), p16.v.data(), W, CW) : hudlock::Packed(p16Prev.y.data(), p16Prev.u.data(), p16Prev.v.data(), W, CW), W, H, reset);
        x420.Real(i16p(xw), i16p(reset ? xw : xPrev), W, H, reset);
        {
            hud::YuvView<uint8_t> c; c.y = f.y.data(); c.u = f.u.data(); c.v = f.v.data(); c.ys = W; c.cs = CW;
            hud::YuvView<uint8_t> p = c; if (!reset) { p.y = prev.y.data(); p.u = prev.u.data(); p.v = prev.v.data(); }
            raw.Update(c, p, W, H, reset);
        }
        weightsOk = weightsOk && SameWeights(*planar8.Rule(), raw) && SameWeights(*nv12.Rule(), raw) && SameWeights(*planar16.Rule(), *inter16.Rule())
                    && SameWeights(*ten.Rule(), *x420.Rule());
        countsOk = countsOk && SameCounts(*planar8.Rule(), raw) && SameCounts(*nv12.Rule(), raw) && SameCounts(*planar16.Rule(), *inter16.Rule()) && SameCounts(*ten.Rule(), *x420.Rule());
        if (k > 0 && planar8.Composing()) {
            // a generated frame (a pattern: every rounding shows) composed from A in each form
            I420 g; g.y.resize(f.y.size()); g.u.resize(f.u.size()); g.v.resize(f.v.size());
            for (size_t i = 0; i < g.y.size(); ++i) g.y[i] = uint8_t(16 + (i * 2654435761u >> 24) % 220);
            for (size_t i = 0; i < g.u.size(); ++i) { g.u[i] = uint8_t(16 + (i * 40503u >> 8) % 225); g.v[i] = uint8_t(16 + (i * 9176u >> 6) % 225); }
            std::vector<uint8_t> gnv(nv.size());
            std::memcpy(gnv.data(), g.y.data(), g.y.size());
            for (size_t i = 0; i < g.u.size(); ++i) { gnv[g.y.size() + 2 * i] = g.u[i]; gnv[g.y.size() + 2 * i + 1] = g.v[i]; }
            I420 gr = g;   // the rule's own compose on the 8-bit planes
            raw.ComposeYuv(gr.y.data(), gr.u.data(), gr.v.data(), W, CW, prev.y.data(), prev.u.data(), prev.v.data(), W, CW, 1, 1);
            hudlock::OutPlanes<uint8_t> o8; o8.y = g.y.data(); o8.u = g.u.data(); o8.v = g.v.data(); o8.ys = W; o8.cs = CW;
            planar8.Compose(o8, pl8(prev));
            hudlock::OutPlanes<uint8_t> onv; onv.y = gnv.data(); onv.u = gnv.data() + size_t(W) * H; onv.v = onv.u + 1; onv.ys = W; onv.cs = 2 * CW; onv.cstep = 2;
            nv12.Compose(onv, nvp(nvPrev));
            bool same = g.y == gr.y && g.u == gr.u && g.v == gr.v && std::memcmp(gnv.data(), g.y.data(), g.y.size()) == 0;
            for (size_t i = 0; i < g.u.size() && same; ++i) same = gnv[g.y.size() + 2 * i] == g.u[i] && gnv[g.y.size() + 2 * i + 1] == g.v[i];
            // 10-bit planar against the x420 words (composed at 16 bits, back on the 64 grid)
            P16 g10 = Widen(g, 10);
            std::vector<uint16_t> gx(i16.size());
            for (size_t i = 0; i < g10.y.size(); ++i) gx[i] = uint16_t(g10.y[i] << 6);
            for (size_t i = 0; i < g10.u.size(); ++i) { gx[g10.y.size() + 2 * i] = uint16_t(g10.u[i] << 6); gx[g10.y.size() + 2 * i + 1] = uint16_t(g10.v[i] << 6); }
            ten.Compose(hudlock::PackedOut(g10.y.data(), g10.u.data(), g10.v.data(), W, CW), hudlock::Packed(p16Prev.y.data(), p16Prev.u.data(), p16Prev.v.data(), W, CW));
            hudlock::OutPlanes<uint16_t> ox; ox.y = gx.data(); ox.u = gx.data() + size_t(W) * H; ox.v = ox.u + 1; ox.ys = W; ox.cs = 2 * CW; ox.cstep = 2;
            x420.Compose(ox, i16p(xPrev));
            hudlock::QuantizeHigh(gx.data(), W, W, H, 6);
            hudlock::QuantizeHigh(gx.data() + size_t(W) * H, 2 * CW, 2 * CW, CH, 6);
            for (size_t i = 0; i < gx.size(); ++i) {
                gridOk = gridOk && (gx[i] & 63) == 0;
                const int ref = i < g10.y.size() ? g10.y[i] : ((i - g10.y.size()) & 1 ? g10.v[(i - g10.y.size()) / 2] : g10.u[(i - g10.y.size()) / 2]);
                const int d = std::abs(int(gx[i] >> 6) - ref);
                if (d == 1) ++tieDiffs; else if (d > 1) ++bigDiffs;
            }
            composeOk = composeOk && same;
            ++composedFrames;
        }
        prev = f; nvPrev = nv; p16Prev = p16; i16Prev = i16; xPrev = xw;
    }
    std::printf("HUD forms: %zu composed frames; x420 against 10-bit planar: %zu samples 1 code apart (the lerp within 1/128 code of a half rounds up on the 64 grid), %zu further\n",
                composedFrames, tieDiffs, bigDiffs);
    CHECK_MSG(composedFrames > 10, "the logo scene locks within 72 frames (%zu composed)", composedFrames);
    CHECK_MSG(weightsOk, "weights: planar 8-bit = NV12 = the rule; planar 16-bit = interleaved 16-bit; 10-bit planar = x420");
    CHECK_MSG(countsOk, "counts and proof identical across the forms");
    CHECK_MSG(composeOk, "composed bytes: planar 8-bit = NV12 = the rule's ComposeYuv");
    CHECK_MSG(gridOk, "x420: composed words stay on the 64 grid");
    CHECK_MSG(bigDiffs == 0, "x420 against 10-bit planar: %zu samples more than 1 code apart", bigDiffs);
}

#ifndef HUD_LOCK_TEST_NO_ENGINE
// ------------------------------------------------------------------------------------------------ 3. the portable engine
struct EngineRun {
    portable::Engine e;
    std::vector<uint8_t> out[3];
    int bits = 8;
    bool Open(int mode, int b, std::string& err, const char* areas = "")
    {
        bits = b;
        portable::Config c; c.width = W; c.height = H; c.bits = b; c.threads = 4; c.quality = 1; c.hudLock = mode; c.areas = pm::areas::Asked(pm::areas::Mine, areas);
        const int bps = b > 8 ? 2 : 1;
        out[0].assign(size_t(W) * H * bps, 0); out[1].assign(size_t(CW) * CH * bps, 0); out[2].assign(size_t(CW) * CH * bps, 0);
        return e.Configure(c, err);
    }
    bool Push(const P16& p, bool contiguous, std::string& err)
    {
        // the frame in the engine's input layout (8-bit samples, or 16-bit words)
        const int bps = bits > 8 ? 2 : 1;
        std::vector<uint8_t> in[3];
        const std::vector<uint16_t>* s[3] = { &p.y, &p.u, &p.v };
        for (int i = 0; i < 3; ++i) {
            in[i].resize(s[i]->size() * bps);
            if (bps == 1) for (size_t k = 0; k < s[i]->size(); ++k) in[i][k] = uint8_t((*s[i])[k]);
            else std::memcpy(in[i].data(), s[i]->data(), in[i].size());
        }
        portable::YuvView v; v.width = W; v.height = H; v.bits = bits;
        for (int i = 0; i < 3; ++i) { v.data[i] = in[i].data(); v.stride[i] = ptrdiff_t(i ? CW : W) * bps; }
        return e.Push(v, contiguous, err);
    }
    void Generate(float t)
    {
        const int bps = bits > 8 ? 2 : 1;
        portable::YuvOut o;
        for (int i = 0; i < 3; ++i) { o.data[i] = out[i].data(); o.stride[i] = ptrdiff_t(i ? CW : W) * bps; }
        e.Generate(t, o);
    }
    P16 Out16() const
    {
        P16 p; std::vector<uint16_t>* d[3] = { &p.y, &p.u, &p.v };
        for (int i = 0; i < 3; ++i) {
            const size_t n = out[i].size() / (bits > 8 ? 2 : 1);
            d[i]->resize(n);
            if (bits <= 8) for (size_t k = 0; k < n; ++k) (*d[i])[k] = out[i][k];
            else std::memcpy(d[i]->data(), out[i].data(), n * 2);
        }
        return p;
    }
};

static void TestEngine(logic_test::Counts& lt_counts_, int bits)
{
    std::string err;
    EngineRun off, on;
    CHECK_MSG(off.Open(hud::kOff, bits, err) && on.Open(hud::kOn, bits, err), "engines open: %s", err.c_str());
    CHECK_MSG(off.e.HudRule() == nullptr && off.e.Hud().state == 0, "off: no lock at all");
    hudlock::PlaneLock ref;   // serial, on the same 16-bit planes
    ref.Configure(hud::kOn, unsigned(bits));
    const auto sc = Scene("logo");
    P16 prev;
    bool weightsOk = true, countsOk = true, stateOk = true, composeOk = true, offOk = true;
    int composed = 0, differs = 0;
    for (int k = 0; k < 76; ++k) {
        const P16 f = Widen(SceneFrame(sc, double(k)), bits);
        CHECK_MSG(off.Push(f, k > 0, err) && on.Push(f, k > 0, err), "push %d: %s", k, err.c_str());
        const bool reset = k == 0;
        ref.Real(hudlock::Packed(f.y.data(), f.u.data(), f.v.data(), W, CW),
                 reset ? hudlock::Packed(f.y.data(), f.u.data(), f.v.data(), W, CW) : hudlock::Packed(prev.y.data(), prev.u.data(), prev.v.data(), W, CW), W, H, reset);
        const hud::Lock* L = on.e.HudRule();
        weightsOk = weightsOk && L && SameWeights(*L, *ref.Rule());
        countsOk = countsOk && L && SameCounts(*L, *ref.Rule());
        stateOk = stateOk && on.e.Hud().state == ref.Stat().state && on.e.Hud().locked == ref.Stat().locked;
        if (k > 0) {
            for (float t : { 0.25f, 0.5f }) {
                off.Generate(t); on.Generate(t);
                // off = the interpolation alone (no lock): the engine's own InterpolatePlanes on the same pair
                portable::Picture a, b, g;
                const P16* src[2] = { &prev, &f };
                portable::Picture* dst[2] = { &a, &b };
                for (int s = 0; s < 2; ++s) {
                    dst[s]->p[0] = { int(W), int(H), src[s]->y }; dst[s]->p[1] = { int(CW), int(CH), src[s]->u }; dst[s]->p[2] = { int(CW), int(CH), src[s]->v };
                }
                portable::InterpolatePlanes(a, b, off.e.Forward(), off.e.Backward(), t, (1 << bits) - 1, g, *pm::RowCrew::Of(1), {}, true);
                const P16 o = off.Out16();
                offOk = offOk && o.y == g.p[0].px && o.u == g.p[1].px && o.v == g.p[2].px;
                // on = off composed by the serial rule from A
                P16 want = o;
                ref.Compose(hudlock::PackedOut(want.y.data(), want.u.data(), want.v.data(), W, CW), hudlock::Packed(prev.y.data(), prev.u.data(), prev.v.data(), W, CW));
                const P16 got = on.Out16();
                composeOk = composeOk && got.y == want.y && got.u == want.u && got.v == want.v;
                if (ref.Composing()) ++composed;
                differs += got.y != o.y;
            }
        }
        prev = f;
    }
    std::printf("HUD engine %d-bit: %d composed generated frames (%d differ from lock off); locked max %u; update %.3f ms, compose %.3f ms (4 threads)\n",
                bits, composed, differs, on.e.Hud().maxLocked, on.e.Hud().updateMs, on.e.Hud().composeMs);
    CHECK_MSG(weightsOk, "%d-bit: the engine's weights = the serial rule's (index and float bits)", bits);
    CHECK_MSG(countsOk, "%d-bit: counts, proof, samples identical", bits);
    CHECK_MSG(stateOk, "%d-bit: stats state / locked identical", bits);
    CHECK_MSG(offOk, "%d-bit: lock off = the interpolation alone, bit for bit", bits);
    CHECK_MSG(composeOk, "%d-bit: lock on = lock off composed by the rule from A, bit for bit", bits);
    CHECK_MSG(composed > 10 && differs > 0, "%d-bit: the logo locks (%d composed, %d differ)", bits, composed, differs);
    CHECK_MSG(on.e.Hud().state == 1 && on.e.Hud().maxLocked > 0, "%d-bit: on: state 1, pixels locked", bits);
}
LOGIC_MODULE(engine)
{
    std::printf("hud_lock_test (%u hardware threads)\n", std::thread::hardware_concurrency());
    TestEngine(lt_counts_, 8);
    TestEngine(lt_counts_, 10);
}

// "Areas left alone" (support/areas_golden.h): the CPU engine against the engine without them and without the lock, then the adapter alone on what the
// engine never has: an odd size, chroma in pairs (the Mac's buffers), another box after another Configure
static areas_golden::Diff Differ(const P16& got, const P16& raw, const P16& a, int w, int h, const char* list, const hud::Lock* lock)
{
    std::vector<float> k(size_t(w) * size_t(h), 0.f);
    if (lock) for (const auto& e : lock->Weights()) k[e.index] = e.weight;
    areas_golden::Diff d;
    const std::vector<uint16_t> g[3] = { got.y, got.u, got.v }, r[3] = { raw.y, raw.u, raw.v }, o[3] = { a.y, a.u, a.v };
    d.Add(g, r, o, w, h, *pm::areas::Read(list), k.data());
    return d;
}
LOGIC_MODULE(areas)
{
    std::string err; const auto sc = Scene("logo");
    for (const int bits : { 8, 10 }) for (const int mode : { int(hud::kOff), int(hud::kOn) }) for (const char* list : areas_golden::kLists) {
        EngineRun off, on; P16 prev; const int n = mode == hud::kOff ? 3 : 40; areas_golden::Diff d;   // 40: the lock is half way there, so an area has weak pixels to win over
        CHECK_MSG(off.Open(hud::kOff, bits, err) && on.Open(mode, bits, err, list), "areas: open: %s", err.c_str());
        for (int k = 0; k < n; ++k) {
            const P16 f = Widen(SceneFrame(sc, double(k)), bits);
            off.Push(f, k > 0, err); on.Push(f, k > 0, err);
            if (k == n - 1) { off.Generate(0.5f); on.Generate(0.5f); d = Differ(on.Out16(), off.Out16(), prev, W, H, list, on.e.HudRule()); }
            prev = f;
        }
        size_t locked = 0; if (const hud::Lock* rule = on.e.HudRule()) for (const auto& e : rule->Weights()) locked += e.weight < 1;
        CHECK_MSG(d.Good() && (mode == hud::kOff) == !locked, "areas \"%s\", CPU engine, %d-bit, lock %d (%zu weak pixels): %s", list, bits, mode, locked, d.Say().c_str());
    }
    constexpr int w = 333, h = 199, cw = (w + 1) / 2, ch = (h + 1) / 2;
    const auto noise = [](uint32_t seed) { P16 p; for (auto [v, n] : { std::pair{ &p.y, w * h }, std::pair{ &p.u, cw * ch }, std::pair{ &p.v, cw * ch } }) for (int i = 0; i < n; ++i) { seed = seed * 1664525u + 1013904223u; v->push_back(uint16_t(seed >> 22)); } return p; };
    const P16 a = noise(1), b = noise(2), raw = noise(3); hudlock::PlaneLock lock;
    for (const char* list : areas_golden::kLists) {
        lock.Configure(hud::kOff, 10, false, *pm::areas::Read(list)); lock.Range(true);   // the first picture had another range than the open guessed: the areas stay
        const auto in = [&](const P16& p) { return hudlock::Packed(p.y.data(), p.u.data(), p.v.data(), w, cw); };
        P16 got = raw; lock.Real(in(b), in(a), w, h, false);
        std::vector<uint16_t> uv(size_t(cw) * ch * 2), auv(uv.size());
        for (size_t i = 0; i < raw.u.size(); ++i) { uv[2 * i] = raw.u[i]; uv[2 * i + 1] = raw.v[i]; auv[2 * i] = a.u[i]; auv[2 * i + 1] = a.v[i]; }
        hudlock::OutPlanes<uint16_t> to; to.y = got.y.data(); to.u = uv.data(); to.v = to.u + 1; to.ys = w; to.cs = 2 * cw; to.cstep = 2;
        hudlock::Planes<uint16_t> from; from.y = a.y.data(); from.u = auv.data(); from.v = from.u + 1; from.ys = w; from.cs = 2 * cw; from.cstep = 2;
        const bool composed = lock.Compose(to, from);
        for (size_t i = 0; i < raw.u.size(); ++i) { got.u[i] = uv[2 * i]; got.v[i] = uv[2 * i + 1]; }
        const auto d = Differ(got, raw, a, w, h, list, nullptr);
        CHECK_MSG(composed && d.Good() && lock.Stat().updates == 0, "areas \"%s\", chroma in pairs, %dx%d: %s", list, w, h, d.Say().c_str());
    }
    lock.Configure(hud::kOff, 10); lock.Real(hudlock::Packed(b.y.data(), b.u.data(), b.v.data(), w, cw), hudlock::Packed(a.y.data(), a.u.data(), a.v.data(), w, cw), w, h, false);
    CHECK(!lock.On() && !lock.Composing() && hudlock::Line(hud::kAuto, {}) == "HUD Lock: auto" && hudlock::Line(hud::kOff, pm::areas::Asked(pm::areas::Mine, "TopLeft;1,1,1,1")) == "HUD Lock: off; areas left alone: 2"
          && hudlock::Line(hud::kOn, pm::areas::Asked(pm::areas::Mine, "a logo")) == "HUD Lock: on; " + std::string(pm::areas::kUnread));
}

// Auto: the null scene composes nothing (bit-identical, state 4); the logo scene opens the gate (state 1)
LOGIC_MODULE(auto)
{
    std::string err;
    for (const char* name : { "null", "logo" }) {
        EngineRun off, au;
        CHECK_MSG(off.Open(hud::kOff, 8, err) && au.Open(hud::kAuto, 8, err), "open: %s", err.c_str());
        const auto sc = Scene(name);
        bool same = true;
        for (int k = 0; k < 140; ++k) {
            const P16 f = Widen(SceneFrame(sc, double(k)), 8);
            off.Push(f, k > 0, err); au.Push(f, k > 0, err);
            if (k > 0) { off.Generate(0.5f); au.Generate(0.5f); same = same && off.out[0] == au.out[0] && off.out[1] == au.out[1] && off.out[2] == au.out[2]; }
        }
        const auto h = au.e.Hud();
        std::printf("HUD Auto %s: state %u, locked last %u max %u, moving %u, composed %llu\n", name, h.state, h.locked, h.maxLocked, h.moving, (unsigned long long)h.composed);
        if (std::string(name) == "null") {
            CHECK_MSG(h.state == 4, "Auto, null scene: state %u (want 4: counting, not composing)", h.state);
            CHECK_MSG(h.composed == 0 && same, "Auto, null scene: nothing composed, bit-identical to off");
        } else {
            CHECK_MSG(h.state == 1, "Auto, logo scene: state %u (want 1: composing)", h.state);
            CHECK_MSG(h.composed > 0 && !same, "Auto, logo scene: composed %llu", (unsigned long long)h.composed);
        }
    }
}

// a HUD that disappears is released on that very pair: B without the overlay, so the update on B (before the frames
// between A and B are composed) drops the overlay's weights. Composed from the old weights, thousands of pixels would
// change; a background pixel that happens to match the gone overlay within the stillness threshold may keep a weight.
LOGIC_MODULE(release)
{
    std::string err;
    EngineRun off, on;
    CHECK_MSG(off.Open(hud::kOff, 8, err) && on.Open(hud::kOn, 8, err), "open: %s", err.c_str());
    const auto logo = Scene("logo"), none = Scene("null");
    constexpr int kGone = 70;
    size_t before = 0, at = 0, diffBefore = 0, diffAt = 0;
    for (int k = 0; k <= kGone; ++k) {
        const P16 f = Widen(SceneFrame(k < kGone ? logo : none, double(k)), 8);
        off.Push(f, k > 0, err); on.Push(f, k > 0, err);
        if (k == 0) continue;
        off.Generate(0.5f); on.Generate(0.5f);
        size_t d = 0;
        for (size_t i = 0; i < off.out[0].size(); ++i) d += off.out[0][i] != on.out[0][i];
        const size_t n = on.e.HudRule() ? on.e.HudRule()->Weights().size() : 0;
        if (k == kGone - 1) { before = n; diffBefore = d; }
        if (k == kGone) { at = n; diffAt = d; }
    }
    std::printf("HUD release: weights %zu -> %zu, luma pixels changed by the compose %zu -> %zu\n", before, at, diffBefore, diffAt);
    CHECK_MSG(before > 1000 && diffBefore > 0, "the pair before the HUD goes is composed (%zu weights, %zu pixels)", before, diffBefore);
    CHECK_MSG(at * 100 <= before && diffAt <= at, "the pair whose B has no HUD: %zu weights left, %zu pixels changed", at, diffAt);
}
#endif // HUD_LOCK_TEST_NO_ENGINE

#ifdef HUD_LOCK_TEST_ML
// ------------------------------------------------------------------------------------------------ 4. the PushFlow route
// pmml's Interpolator stand-in: the generated frame at t is the rounded blend of A and B (what matters here is that it
// is a fixed function of the pair, so lock off and lock on see the same frames)
class BlendInterp : public pmml::Interpolator {
public:
    int w = 0, h = 0;
    int* pairs = nullptr;   // counts setPair calls when set
    double work = 0;        // ms a pair takes
    bool setPair(const pmml::Frame& a, const pmml::Frame& b, int, std::string*) override { m_a = a; m_b = b; if (pairs) ++*pairs; for (const double t0 = pm::MonoMs(); pm::MonoMs() - t0 < work;) {} return true; }
    bool render(float t, const pmml::OutFrame& o, std::string*) override
    {
        for (int i = 0; i < 3; ++i) {
            const int pw = i ? w / 2 : w, ph = i ? h / 2 : h;
            for (int y = 0; y < ph; ++y)
                for (int x = 0; x < pw; ++x) {
                    const float a = float(m_a.plane[i][y * m_a.stride[i] + x]), b = float(m_b.plane[i][y * m_b.stride[i] + x]);
                    o.plane[i][y * o.stride[i] + x] = uint16_t(std::lround(a + (b - a) * t));
                }
        }
        return true;
    }
    pmml::Stats stats() const override { return {}; }
    std::string describe() const override { return "blend stand-in"; }
private:
    pmml::Frame m_a, m_b;
};
struct MlOut { int64_t idx = 0; bool generated = false; P16 pic; };
// the logo scene; from frame kCut on another shot under it (a hard cut under a logo that stays)
static I420 MlFrame(const scn::HudScene& s, int k, int kCut)
{
    std::vector<uint8_t> rgb;
    s.rgb(double(k), rgb);
    if (k >= kCut) {
        const auto m = s.mask();
        for (size_t i = 0; i < m.size(); ++i) if (!m[i]) for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = uint8_t(((i % s.W + size_t(3 * k)) / 32 + i / s.W / 32) % 2 ? 240 : 10);   // another shot, which moves too
    }
    I420 f;
    scn::RgbToI420(rgb, s.W, s.H, f.y, f.u, f.v);
    return f;
}
static std::vector<MlOut> RunMl(int mode, const std::vector<I420>& frames, uint64_t& cuts, hudlock::Stats& hs,
                                 uint64_t* heldPairs = nullptr, int* setPairs = nullptr, int mult = 2, int most = 2, const char* areas = "")
{
    ml::MlBackend<int> be;
    auto interp = std::make_unique<BlendInterp>();
    interp->w = int(W); interp->h = int(H); interp->pairs = setPairs;
    be.interp = std::move(interp);
    const Grid g(1e7 / 30.0, mult);
    be.grid = &g; be.bits = 8; be.hudLock = mode; be.most = most; be.areas = pm::areas::Asked(pm::areas::Mine, areas);
    int next = 1;
    const I420* src = nullptr;
    be.source = [&](int64_t, portable::YuvView& v) {
        v.width = int(W); v.height = int(H); v.bits = 8;
        v.data[0] = src->y.data(); v.data[1] = src->u.data(); v.data[2] = src->v.data();
        v.stride[0] = ptrdiff_t(W); v.stride[1] = v.stride[2] = ptrdiff_t(CW);
        return true;
    };
    std::map<int, I420> bufs;
    be.alloc = [&](portable::YuvOut& o, int& f) {
        f = next++;
        I420& b = bufs[f]; b.y.assign(size_t(W) * H, 0); b.u.assign(size_t(CW) * CH, 0); b.v.assign(size_t(CW) * CH, 0);
        o.data[0] = b.y.data(); o.data[1] = b.u.data(); o.data[2] = b.v.data(); o.stride[0] = ptrdiff_t(W); o.stride[1] = o.stride[2] = ptrdiff_t(CW);
        return true;
    };
    be.release = [&](int f) { bufs.erase(f); };
    std::vector<MlOut> outs;
    std::string err;
    auto drain = [&] {
        std::vector<Out<int>> got;
        be.Poll(0, got, err);
        for (const auto& q : got) { MlOut o; o.idx = g.Index(q.pts); o.generated = q.generated; o.pic = Widen(bufs[q.frame], 8); bufs.erase(q.frame); outs.push_back(std::move(o)); }
    };
    for (size_t k = 0; k < frames.size(); ++k) {
        src = &frames[k];
        if (!be.Submit(int64_t(k), g.Pts(int64_t(k)), k == 0, err)) { std::printf("ml submit %zu: %s\n", k, err.c_str()); break; }
        drain();
    }
    cuts = be.cuts;
    if (heldPairs) *heldPairs = be.heldPairs;
    hs = be.HudStat();
    return outs;
}
// P750 known answer: frames [F, F, G] at x2, HUD Lock off: the held pair (F, F) is the nearer real frame
// (byte-equal to F, no setPair); only (F, G) runs the generator
// what PushFlow's pictures cost (ml_times.h): a film leaves its pair's and its picture's time in the one store, both "at most"; a runtime that does not say what
// it runs on is handed back as it is, and nothing is stored
LOGIC_MODULE(ml_times)
{
    pmml::Options o; o.width = 64; o.height = 36; o.tier = "fast"; o.backend.ep = "cpu";
    const std::vector<uint16_t> a(64 * 36, 100), b(64 * 36, 200); std::vector<uint16_t> p[3]; pmml::Frame fa, fb; pmml::OutFrame out;
    for (int i = 0; i < 3; ++i) { p[i].resize(64 * 36); fa.plane[i] = a.data(); fb.plane[i] = b.data(); out.plane[i] = p[i].data(); fa.stride[i] = fb.stride[i] = out.stride[i] = i ? 32 : 64; }
    size_t stored[2] = {}; bool upper = true, blend = true;
    for (const bool named : { false, true }) {
        auto stand = std::make_unique<BlendInterp>(); stand->w = 64; stand->h = 36; stand->work = 0.2; const pmml::Interpolator* const was = stand.get();
        pmml::DeviceInfo on; on.name = named ? "a stand-in" : ""; on.type = "CPU"; on.driver = "1"; auto film = ml::Timed(std::move(stand), on, o); std::string err;
        CHECK_MSG((film.get() == was) != named, "PushFlow's times: named %d, wrapped %d", int(named), int(film.get() != was));
        double t0 = 0;   // when the first picture was timed; enough of them after the film's cold seconds
        for (size_t warm = 0; warm < 2 * pm::measure::kLeastTimes;) {   // twice the least: a picture another program held up is left out
            const bool cold = !t0 || pm::MonoMs() - t0 <= pm::measure::kColdFor / 1e4;
            blend &= film->setPair(fa, fb, 1, &err) && film->render(0.5f, out, &err) && p[0][0] == 150;
            if (!t0) t0 = pm::MonoMs();
            if (cold) std::this_thread::sleep_for(std::chrono::milliseconds(5)); else ++warm;
        }
        film.reset();
        pm::cost_file::Load().each([&](const pm::measure::CostKey& at, const pm::measure::Known& k) { if (at.engine == "ml" && k) { ++stored[named]; upper &= k.atMost && at.card == "a stand-in" && at.inW == 64; } }, "", "");
    }
    CHECK_MSG(blend && upper && stored[0] == 0 && stored[1] == 2, "PushFlow's times: rows %zu without a name, %zu with one, want 0 and 2, all at most: %d; the pictures as before: %d", stored[0], stored[1], int(upper), int(blend));
}

LOGIC_MODULE(ml_held)
{
    const auto sc = Scene("logo");
    const I420 F = MlFrame(sc, 0, 1000), G = MlFrame(sc, 3, 1000);
    const P16 f16 = Widen(F, 8);
    uint64_t cuts = 0, held = 0;
    int setPairs = 0;
    hudlock::Stats hs;
    const auto outs = RunMl(hud::kOff, { F, F, G }, cuts, hs, &held, &setPairs);
    const MlOut* gen01 = nullptr;
    for (const auto& o : outs) if (o.generated && o.idx == 1) gen01 = &o;
    std::printf("HUD ml held: %zu outputs, held pairs %llu, setPair calls %d, cuts %llu\n", outs.size(), (unsigned long long)held, setPairs,
                (unsigned long long)cuts);
    CHECK_MSG(outs.size() == 5, "ml held: 5 outputs (%zu)", outs.size());
    CHECK_MSG(held == 1 && cuts == 0, "ml held: one held pair, no cut (%llu, %llu)", (unsigned long long)held, (unsigned long long)cuts);
    CHECK_MSG(setPairs == 1, "ml held: the generator runs only on (F, G) (%d setPair calls)", setPairs);
    CHECK_MSG(gen01 && gen01->pic.y == f16.y && gen01->pic.u == f16.u && gen01->pic.v == f16.v, "ml held: the held pair's frame is F byte for byte");
    I420 dark = G; for (auto& y : dark.y) y = uint8_t(16 + (y - 16) / 4);   // the light goes out while the picture moves: made, not held
    setPairs = 0; const auto lit = RunMl(hud::kOff, { F, dark }, cuts, hs, &held, &setPairs);
    CHECK_MSG(lit.size() == 3 && setPairs == 1 && cuts == 0 && held == 0, "ml: a light is no cut (%d setPair calls, cuts %llu, held %llu)", setPairs, (unsigned long long)cuts, (unsigned long long)held);
}
// a late film on PushFlow (MlBackend most): at x4 the output numbers stay and the pictures left out repeat the one before, whole; a cut and a held drawing as
// with every picture. F, G a moving pair, D behind a cut and then held; a b c: the pictures made between F and G at x4
LOGIC_MODULE(ml_most)
{
    const auto sc = Scene("logo");
    const std::vector<I420> frames = { MlFrame(sc, 0, 6), MlFrame(sc, 3, 6), MlFrame(sc, 6, 6), MlFrame(sc, 6, 6) };
    std::map<std::string, P16> known; for (const auto& [name, at] : { std::pair{ "F", 0 }, { "G", 1 }, { "D", 2 } }) known[name] = Widen(frames[size_t(at)], 8);
    const struct { int most; const char* want; int made; } rows[] = { { 4, "F a b c G G D D D D D D D", 1 }, { 2, "F F b b G G D D D D D D D", 1 }, { 1, "F F F F G G D D D D D D D", 0 } };
    for (const auto& r : rows) {
        uint64_t cuts = 0, held = 0; int made = 0; hudlock::Stats hs; std::string got; int64_t next = 0; bool numbers = true;
        for (const MlOut& o : RunMl(hud::kOff, frames, cuts, hs, &held, &made, 4, r.most)) {
            numbers &= o.idx == next && o.generated == (next % 4 != 0); ++next;
            std::string is = "?"; for (const auto& [name, p] : known) if (p.y == o.pic.y && p.u == o.pic.u && p.v == o.pic.v) is = name;
            if (is == "?" && known.size() < 6) known[is = std::string(1, char('a' + known.size() - 3))] = o.pic;
            got += (got.empty() ? "" : " ") + is;
        }
        CHECK_MSG(got == r.want && numbers && next == 13 && cuts == 1 && held == 1 && made == r.made, "ml most %d: %s, %lld outputs, numbers %d, cuts %llu, held %llu, pairs made %d", r.most, got.c_str(), (long long)next, int(numbers),
                  (unsigned long long)cuts, (unsigned long long)held, made);
    }
}
LOGIC_MODULE(ml)
{
    const auto sc = Scene("logo");
    constexpr int kN = 84, kCut = 70;
    std::vector<I420> frames;
    for (int k = 0; k < kN; ++k) frames.push_back(MlFrame(sc, k, kCut));
    std::vector<P16> f16;
    for (const auto& f : frames) f16.push_back(Widen(f, 8));
    uint64_t cutsOff = 0, cutsOn = 0;
    hudlock::Stats hsOff, hsOn;
    const auto off = RunMl(hud::kOff, frames, cutsOff, hsOff), on = RunMl(hud::kOn, frames, cutsOn, hsOn);
    // the reference: the serial rule on the real frames in order, each generated frame of (s - 1, s) composed from s - 1
    hudlock::PlaneLock ref;
    ref.Configure(hud::kOn, 8);
    bool sameCount = off.size() == on.size() && off.size() == size_t(kN) * 2 - 1, composeOk = true, realOk = true, cutComposed = false;
    int composed = 0;
    size_t i = 0;
    for (int s = 0; s < kN && sameCount; ++s) {
        const P16& b = f16[size_t(s)];
        const P16& a = f16[size_t(s ? s - 1 : 0)];
        ref.Real(hudlock::Packed(b.y.data(), b.u.data(), b.v.data(), W, CW), hudlock::Packed(a.y.data(), a.u.data(), a.v.data(), W, CW), W, H, s == 0);
        for (; i < off.size() && off[i].idx <= int64_t(s) * 2; ++i) {
            if (on[i].idx != off[i].idx || on[i].generated != off[i].generated) { sameCount = false; break; }
            if (!off[i].generated) {   // a real frame: as it came in (lock on and off)
                const P16& want = f16[size_t(off[i].idx / 2)];
                realOk = realOk && on[i].pic.y == want.y && on[i].pic.u == want.u && on[i].pic.v == want.v && off[i].pic.y == want.y;
                continue;
            }
            P16 want = off[i].pic;
            const bool c = ref.Compose(hudlock::PackedOut(want.y.data(), want.u.data(), want.v.data(), W, CW), hudlock::Packed(a.y.data(), a.u.data(), a.v.data(), W, CW));
            composed += c ? 1 : 0;
            if (s == kCut && c) cutComposed = true;   // the held copy of B composed (the overlay itself is the same in A and B)
            composeOk = composeOk && on[i].pic.y == want.y && on[i].pic.u == want.u && on[i].pic.v == want.v;
        }
    }
    std::printf("HUD ml: %zu outputs, %d composed generated frames, cuts %llu; on: state %u, locked max %u\n", on.size(), composed,
                (unsigned long long)cutsOn, hsOn.state, hsOn.maxLocked);
    CHECK_MSG(sameCount, "ml: the same outputs on and off (%zu / %zu)", on.size(), off.size());
    CHECK_MSG(composeOk, "ml: lock on = lock off composed by the rule from A, bit for bit");
    CHECK_MSG(realOk, "ml: every real frame byte-identical to its source");
    CHECK_MSG(composed > 10, "ml: the logo locks (%d composed)", composed);
    CHECK_MSG(cutsOn >= 1 && cutsOff == cutsOn, "ml: another shot behind the logo is a hard cut (%llu)", (unsigned long long)cutsOn);
    CHECK_MSG(cutComposed, "ml: the cut's held frame is composed (a copy of B)");
    // "Areas left alone" in it, a cut's held picture included: every made picture of the pairs around the cut
    for (const int mode : { int(hud::kOff), int(hud::kOn) }) {
        const char* list = areas_golden::kLists[0]; uint64_t cuts = 0; hudlock::Stats hs; const auto with = RunMl(mode, frames, cuts, hs, nullptr, nullptr, 2, 2, list);
        hudlock::PlaneLock rule; rule.Configure(mode, 8); areas_golden::Diff d; bool real = with.size() == off.size();
        const auto in = [](const P16& p) { return hudlock::Packed(p.y.data(), p.u.data(), p.v.data(), W, CW); };
        for (int s = 0; s < kN && real; ++s) {
            rule.Real(in(f16[size_t(s)]), in(f16[size_t(s ? s - 1 : 0)]), W, H, s == 0);
            if (s) real = with[size_t(2 * s)].pic.y == f16[size_t(s)].y;
            if (s < kCut - 1 || s > kCut + 1) continue;
            const auto one = Differ(with[size_t(2 * s - 1)].pic, off[size_t(2 * s - 1)].pic, f16[size_t(s - 1)], W, H, list, rule.Rule());
            d.inside += one.inside; d.outside += one.outside; d.edge += one.edge; d.filled += one.filled; d.kept += one.kept; d.mixed += one.mixed; d.moved += one.moved;
        }
        CHECK_MSG(real && d.inside + d.outside + d.edge == 0 && d.moved, "ml: areas, lock %d: real pictures %s; %s", mode, real ? "as they came" : "CHANGED", d.Say().c_str());
    }
}
#endif
