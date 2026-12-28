// gpu_test: the portable GPU engine (engines/gpu) against the CPU reference, on synthetic clips. Runs on any Vulkan 1.2
// device; CI uses Mesa lavapipe (PUSHMPC_VK_ALLOW_CPU=1, PUSHMPC_VK_VALIDATION=1) and MoltenVK on macOS. With no
// device it says so and exits 0, unless --require.
//  - interpolation parity: the CPU reference's own fields injected, GPU vs CPU InterpolatePlanes at t = 1/4, 1/2, 3/4,
//    8 and 10 bits: at most 1 code value apart (float rounding: up to 2 % of the samples on drivers that fuse operations);
//  - motion: the GPU block matcher's field vs the CPU's, and the generated middle frame of a known sub-pixel motion
//    against the true one (GPU not worse than the CPU engine by more than 0.5 dB);
//  - PushFPS's scene-cut rule on a hard cut;
//  - the backend behind the Pipeline: the engine output contract (engine_output.h) at 8 and 10 bits, pulled by output
//    index; anime on twos with Dedup (the duplicate's place shows the midpoint);
//  - film grain removal through the backend: a clean film keeps the contract byte for byte; the truth set (support/grain_scene.h), alone (x1) and with frame
//    generation; a seek, an end, a still film with Dedup; the meter's own levels; a size that cannot be measured;
//  - Subtitle Hold: static strokes over a moving picture stay sharper in generated frames than without it;
//  - NIS and FSR1 upscaling of a 2x-reduced picture against the original, next to bilinear;
//  - the optical-flow plumbing (VK_NV_optical_flow) when the device has it;
//  - no validation-layer errors (each module its own); the calibration timings: `gpu_test --tool timings`.
// Modules engine / backend / grain_route / grain_levels / grain_back / grain_costs / hud / areas / areas_lock on the one runner (tests/contract/logic_test.h): gpu_test [--module <name>] [--require].
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <mutex>
#include <thread>
#include <vector>
#include "../../base/env.h"
#include "gpu_backend.h"
#include "../../logic/settings/stored.h"   // OfRoute
#include "engine_output.h"
#include "../../platform/store/engine_costs.h"   // the store
#include "engines/gpu/gpu_grain.h"
#include "engines/gpu/grain_front.h"
#include "portable_engine.h"
#include "veyra/portable/Motion.h"
#include "../../logic/content/content_detect.h"   // PackedCellsRef / PackedClipRef: the reference for Engine::Tap
// HUD Lock's rule and its golden chain: the reference for the engine's HUD Lock passes (no contraction, as the engine
// and engines/portable/hud_planes.h include it)
#if defined(__clang__)
#pragma float_control(push)
#pragma clang fp contract(off)
#elif defined(__GNUC__) && (defined(__aarch64__) || defined(__FMA__) || defined(__powerpc__))
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#define GPU_TEST_HUD_GCC 1
#endif
#include "../../engine/include/pushmpc/hud_lock.h"
#include "../../engine/include/pushmpc/hud_lock_golden.h"
#include "../../engine/include/pushmpc/hud_scene.h"
#if defined(__clang__)
#pragma float_control(pop)
#elif defined(GPU_TEST_HUD_GCC)
#pragma GCC pop_options
#endif

using namespace pmvs;
using namespace pmvs::gpu;

#include "../support/areas_golden.h"
#include "../support/grain_slow.h"
#include "../support/grain_film.h"
#include "../support/grain_laid.h"
#include "../support/grain_scene.h"
#include "../contract/logic_test.h"   // the one runner: modules, CHECK_MSG, the verdict line

struct Pic {
    int w = 0, h = 0, bits = 8;
    std::vector<uint16_t> p[3];
    Pic() = default;
    Pic(int W, int H, int B) : w(W), h(H), bits(B) { for (int i = 0; i < 3; ++i) p[i].assign(size_t(i ? ((W + 1) / 2) * ((H + 1) / 2) : W * H), uint16_t(128 << (B - 8))); }
    int PW(int i) const { return i ? (w + 1) / 2 : w; }
    int PH(int i) const { return i ? (h + 1) / 2 : h; }
    uint16_t& At(int i, int x, int y) { return p[i][size_t(y) * size_t(PW(i)) + size_t(x)]; }
    uint16_t At(int i, int x, int y) const { return p[i][size_t(y) * size_t(PW(i)) + size_t(x)]; }
    // packed bytes as VapourSynth would hold them
    std::vector<uint8_t> bytes[3];
    YuvView View()
    {
        YuvView v; v.width = w; v.height = h; v.bits = bits;
        const int bps = bits > 8 ? 2 : 1;
        for (int i = 0; i < 3; ++i) {
            bytes[i].resize(p[i].size() * size_t(bps));
            for (size_t k = 0; k < p[i].size(); ++k) {
                if (bps == 1) bytes[i][k] = uint8_t(p[i][k]);
                else std::memcpy(&bytes[i][k * 2], &p[i][k], 2);
            }
            v.data[i] = bytes[i].data(); v.stride[i] = ptrdiff_t(PW(i)) * bps;
        }
        return v;
    }
    YuvOut Out()
    {
        const int bps = bits > 8 ? 2 : 1;
        YuvOut o;
        for (int i = 0; i < 3; ++i) { bytes[i].assign(p[i].size() * size_t(bps), 0); o.data[i] = bytes[i].data(); o.stride[i] = ptrdiff_t(PW(i)) * bps; }
        return o;
    }
    void FromBytes()
    {
        const int bps = bits > 8 ? 2 : 1;
        for (int i = 0; i < 3; ++i)
            for (size_t k = 0; k < p[i].size(); ++k) {
                if (bps == 1) p[i][k] = bytes[i][k];
                else std::memcpy(&p[i][k], &bytes[i][k * 2], 2);
            }
    }
};

// a smooth, textured picture: f(x, y) evaluated anywhere (sub-pixel motion is exact), shifted by (dx, dy)
static double Tex(double x, double y)
{
    return 128 + 50 * std::sin(x * 0.11 + y * 0.03) * std::cos(y * 0.07 - x * 0.02) + 30 * std::sin(x * 0.031 + 1.7) * std::sin(y * 0.043 + 0.4)
         + 20 * std::sin((x + 2 * y) * 0.21);
}
static Pic Make(int w, int h, int bits, double dx, double dy, int variant = 0)
{
    Pic f(w, h, bits);
    const double s = double(1 << (bits - 8));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            // variant 1: another scene (blocky noise of 6 px cells, nothing a vector can match)
            auto cellNoise = [](int cx, int cy) { uint32_t hsh = uint32_t(cx) * 73856093u ^ uint32_t(cy) * 19349663u; hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15; return double(30 + (hsh % 200)); };
            const double v = variant ? cellNoise(int(std::floor((x - dx) / 6.0)), y / 6) : Tex(x - dx, y - dy);
            f.At(0, x, y) = uint16_t(std::clamp(std::lround(v * s), 0L, long((1 << bits) - 1)));
        }
    for (int i = 1; i < 3; ++i)
        for (int y = 0; y < f.PH(i); ++y)
            for (int x = 0; x < f.PW(i); ++x) {
                const double v = 128 + (i == 1 ? 20 : -15) * std::sin((2 * x - dx) * 0.05 + (2 * y - dy) * 0.04 + variant);
                f.At(i, x, y) = uint16_t(std::clamp(std::lround(v * s), 0L, long((1 << bits) - 1)));
            }
    return f;
}
static portable::Picture ToPicture(const Pic& f)
{
    portable::Picture p;
    for (int i = 0; i < 3; ++i) { p.p[i].w = f.PW(i); p.p[i].h = f.PH(i); p.p[i].px = f.p[i]; }
    veyra::portable::Gray g(f.w, f.h);
    const int shift = f.bits - 8;
    for (size_t k = 0; k < f.p[0].size(); ++k) g.px[k] = uint8_t(shift ? std::min(255, (int(f.p[0][k]) + (1 << (shift - 1))) >> shift) : f.p[0][k]);
    p.pyramid = std::make_shared<const veyra::portable::Pyramid>(veyra::portable::Pyramid::of(std::move(g), 4));
    return p;
}
static double PsnrY(const Pic& a, const Pic& b)
{
    double se = 0;
    const double m = double((1 << a.bits) - 1);
    for (size_t k = 0; k < a.p[0].size(); ++k) { const double d = double(a.p[0][k]) - double(b.p[0][k]); se += d * d; }
    se /= double(a.p[0].size());
    return se <= 1e-12 ? 99.0 : 10 * std::log10(m * m / se);
}

static std::string g_device, g_why;   // the device asked for (the timings tool's --device), why none was found

// the Vulkan device every module and the timings tool run on, picked once
static const auto& Device()
{
    static const auto ctx = [] {
        const auto list = Context::List(g_why);
        for (size_t i = 0; i < list.size(); ++i) std::printf("  device %zu: %s\n", i, list[i].Describe().c_str());
        if (const char* v = pm_env("PUSHMPC_VK_DEVICE"); v && g_device.empty()) g_device = v;   // another card, by the word the players take
        DeviceRequest r; r.device = g_device; r.allowCpu = true;
        auto c = Context::Get(r, g_why);
        if (c) std::printf("gpu_test on %s%s\n", c->Info().Describe().c_str(), c->OpticalFlow() ? " (VK_NV_optical_flow)" : "");
        return c;
    }();
    return ctx;
}

static bool MakeEngine(Engine& e, Config c, std::string& err)
{
    DeviceRequest r;
    r.device = g_device;
    r.allowCpu = true;
    return e.Configure(c, r, err);
}

static void TestInterpParity(logic_test::Counts& lt_counts_, int bits, bool refined)
{
    const int W = 350, H = 238;
    Config c; c.width = W; c.height = H; c.bits = bits; c.quality = 1; c.blockMatcherOnly = true; c.refined = refined;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "configure: %s", err.c_str()); return; }
    Pic a = Make(W, H, bits, 0, 0), b = Make(W, H, bits, 5, 2);
    const portable::Picture pa = ToPicture(a), pb = ToPicture(b);
    veyra::portable::MotionSettings ms; ms.finestLevel = 1;
    const veyra::portable::MotionEstimator est(ms);
    const veyra::portable::MotionField f = est.estimate(*pa.pyramid, *pb.pyramid, nullptr), k = est.estimate(*pb.pyramid, *pa.pyramid, nullptr);
    const int sa = e.Upload(a.View(), err), sb = e.Upload(b.View(), err);
    PairStats st;
    const int pair = sa >= 0 && sb >= 0 ? e.Estimate(sa, sb, -1, st, err) : -1;
    if (pair < 0 || !e.InjectFields(pair, f, k, err)) { CHECK_MSG(false, "pair: %s", err.c_str()); return; }
    for (float t : { 0.25f, 0.5f, 0.75f }) {
        portable::Picture ref;
        if (refined) portable::InterpolatePlanesRefined(pa, pb, f, k, t, (1 << bits) - 1, ref, *pm::RowCrew::Of(1));
        else portable::InterpolatePlanes(pa, pb, f, k, t, (1 << bits) - 1, ref, *pm::RowCrew::Of(1));
        Pic g(W, H, bits);
        YuvOut o = g.Out();
        int out = -1; uint64_t ticket = 0;
        if (!e.Generate(pair, t, 0, out, ticket, err) || !e.Wait(ticket, err)) { CHECK_MSG(false, "generate: %s", err.c_str()); return; }
        e.Read(out, o);
        g.FromBytes();
        int worst = 0; size_t diff = 0, n = 0;
        for (int i = 0; i < 3; ++i)
            for (size_t q = 0; q < g.p[i].size(); ++q) {
                const int d = std::abs(int(g.p[i][q]) - int(ref.p[i].px[q]));
                worst = std::max(worst, d); diff += d ? 1 : 0; ++n;
            }
        CHECK_MSG(worst <= 1 && double(diff) <= 0.02 * double(n), "parity %s %d-bit t=%.2f: worst %d, %zu of %zu samples differ", refined ? "refined" : "classic", bits, t, worst, diff, n);
    }
}

static void TestMotion(logic_test::Counts& lt_counts_, int quality)
{
    const int W = 480, H = 272;
    const double dx = 7.4, dy = -3.2;
    Config c; c.width = W; c.height = H; c.bits = 8; c.quality = quality; c.blockMatcherOnly = true;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "configure: %s", err.c_str()); return; }
    Pic a = Make(W, H, 8, 0, 0), m = Make(W, H, 8, dx / 2, dy / 2), b = Make(W, H, 8, dx, dy);
    const int sa = e.Upload(a.View(), err), sb = e.Upload(b.View(), err);
    PairStats st;
    const int pair = e.Estimate(sa, sb, -1, st, err);
    if (pair < 0) { CHECK_MSG(false, "estimate: %s", err.c_str()); return; }
    veyra::portable::MotionField gf, gk;
    CHECK_MSG(e.ReadFields(pair, gf, gk, err), "read fields: %s", err.c_str());
    size_t good = 0;
    for (size_t i = 0; i < gf.vx.size(); ++i) good += std::hypot(gf.vx[i] - dx, gf.vy[i] - dy) <= 1.0 ? 1 : 0;
    const double share = double(good) / double(std::max<size_t>(1, gf.vx.size()));
    Pic g(W, H, 8);
    YuvOut o = g.Out();
    int out = -1; uint64_t ticket = 0;
    CHECK_MSG(e.Generate(pair, 0.5f, 0, out, ticket, err) && e.Wait(ticket, err), "generate: %s", err.c_str());
    e.Read(out, o);
    g.FromBytes();
    // the CPU engine on the same pair
    const portable::Picture pa = ToPicture(a), pb = ToPicture(b);
    veyra::portable::MotionSettings ms; ms.finestLevel = 1;
    const veyra::portable::MotionEstimator est(ms);
    const auto cf = est.estimate(*pa.pyramid, *pb.pyramid, nullptr), ck = est.estimate(*pb.pyramid, *pa.pyramid, nullptr);
    portable::Picture ref;
    portable::InterpolatePlanes(pa, pb, cf, ck, 0.5f, 255, ref, *pm::RowCrew::Of(1));
    Pic cpu(W, H, 8);
    for (int i = 0; i < 3; ++i) cpu.p[i] = ref.p[i].px;
    Pic blend(W, H, 8);
    for (size_t q = 0; q < blend.p[0].size(); ++q) blend.p[0][q] = uint16_t((a.p[0][q] + b.p[0][q] + 1) / 2);
    const double pg = PsnrY(g, m), pc = PsnrY(cpu, m), pbl = PsnrY(blend, m);
    std::printf("  motion (quality %d): %.0f %% of blocks within 1 px of the true motion; middle frame PSNR-Y: GPU %.2f dB, CPU %.2f dB, blend %.2f dB; %.1f ms\n",
                quality, share * 100, pg, pc, pbl, st.ms);
    size_t cgood = 0;
    for (size_t i = 0; i < cf.vx.size(); ++i) cgood += std::hypot(cf.vx[i] - dx, cf.vy[i] - dy) <= 1.0 ? 1 : 0;
    const double cshare = double(cgood) / double(std::max<size_t>(1, cf.vx.size()));
    std::printf("  motion (quality %d): CPU field %.0f %% within 1 px\n", quality, cshare * 100);
    CHECK_MSG(share >= std::min(0.9, cshare - 0.05), "GPU field: %.2f within 1 px (CPU %.2f)", share, cshare);
    CHECK_MSG(pg >= pc - 0.5, "GPU %.2f dB vs CPU %.2f dB", pg, pc);
    CHECK_MSG(pg > pbl + 3, "GPU %.2f dB well above a blend %.2f dB", pg, pbl);
    CHECK_MSG(!st.cutRule, "no cut on motion");
    // a hard cut
    Pic x = Make(W, H, 8, 0, 0, 1);
    const int sx = e.Upload(x.View(), err);
    PairStats cs;
    const int cp = e.Estimate(sb, sx, pair, cs, err);
    const int decided = cp >= 0 ? DecideCut(cs) : 0;
    CHECK_MSG(decided != 0, "hard cut: decided %d (PushFPS's rule %d, %.2f / %.2f unexplained, agreement %.2f)", decided, cs.cutRule ? 1 : 0, cs.unexplainedF, cs.unexplainedB, cs.consistent);
}

// ---- the backend on int handles
struct Harness {
    std::map<int, Pic> outs;
    std::map<int, int> kinds;
    std::map<int, int64_t> ptsOf;
    std::vector<Pic> src;
    int next = 1;
    int64_t lastPts = 0;   // the timestamp the last output carries (a Pipeline repeat: its real frame's)
    Pipeline<int> pipe;
    GpuBackend<int> be;
    bool Init(int k, bool dedup, bool hold, Config c, std::string& err)
    {
        if (!MakeEngine(be.engine, c, err)) return false;
        be.dedup = dedup; be.subtitleHold = hold;
        be.cadence.Configure(k, dedup ? 2 : 0, int64_t(src.size()));
        pipe.Init(k, int64_t(src.size()), SrcDur100ns(24000, 1001));
        pipe.SetLookahead(be.Lookahead());
        pipe.Reset();
        be.grid = &pipe.GridOf();
        be.source = [this](int64_t s, YuvView& v, void*& keep) { if (s < 0 || s >= int64_t(src.size())) return false; v = src[size_t(s)].View(); keep = nullptr; return true; };
        be.unkeep = [](void*) {};
        be.alloc = [this, c](YuvOut& o, int& f, void*) { f = next++; Pic& p = outs[f]; p = Pic(be.engine.OutWidth(), be.engine.OutHeight(), c.bits); o = p.Out(); return true; };
        be.release = [this](int f) { outs.erase(f); };
        be.tag = [this](int64_t pts, int kind, int f) { kinds[f] = kind; ptsOf[f] = pts; };
        return true;
    }
    bool Get(int64_t n, Pic& out, int& kind, std::string& err)
    {
        int64_t from, to;
        pipe.Requests(n, from, to);
        auto r = pipe.Produce(n, from, be, 10000);
        if (!r.ok) { err = r.err; return false; }
        auto it = outs.find(r.frame);
        if (it == outs.end()) { err = "frame missing"; return false; }
        it->second.FromBytes();
        out = it->second;
        kind = r.repeated ? 2 : kinds[r.frame];
        lastPts = ptsOf[r.frame];
        return true;
    }
};

// a bright box on a dark background; the box's luma centroid
static Pic Box(int w, int h, int bits, double x, double y, int boxW = 40)
{
    Pic f(w, h, bits);
    const int s = 1 << (bits - 8);
    for (int yy = 0; yy < h; ++yy)
        for (int xx = 0; xx < w; ++xx) {
            const double t = (xx >= x && xx < x + boxW && yy >= y && yy < y + boxW) ? 220 : 40 + 6 * std::sin(xx * 0.3) * std::sin(yy * 0.2);
            f.At(0, xx, yy) = uint16_t(std::lround(t * s));
        }
    return f;
}
static void Centroid(const Pic& f, double& cx, double& cy)
{
    const int s = 1 << (f.bits - 8);
    double sx = 0, sy = 0, sw = 0;
    for (int y = 0; y < f.h; ++y)
        for (int x = 0; x < f.w; ++x) {
            const double v = double(f.At(0, x, y)) / s;
            if (v > 130) { const double w = v - 130; sx += w * x; sy += w * y; sw += w; }
        }
    cx = sw > 0 ? sx / sw : -1; cy = sw > 0 ? sy / sw : -1;
}

// ContentDetect's GPU tap (Engine::Tap, tap.comp) against the CPU reference the content library's own path matches
// (pushmpc/content_detect.h PackedCellsRef / PackedClipRef): 8 and 10 bits, a non-16:9 size, chroma that varies. A word is
// luma x 256 (16 bits) and Cb, Cr codes: luma within 1/256 code, Cb / Cr within 1 code (float rounding at .5).
static void TestTap(logic_test::Counts& lt_counts_, int bits, int W, int H)
{
    Pic p = Make(W, H, bits, 3.0, 1.0);
    const int s8 = 1 << (bits - 8);
    for (int y = 0; y < p.PH(1); ++y)
        for (int x = 0; x < p.PW(1); ++x) { p.At(1, x, y) = uint16_t((40 + (x * 7 + y * 3) % 180) * s8); p.At(2, x, y) = uint16_t((200 - (x + 2 * y) % 150) * s8); }
    Config c; c.width = W; c.height = H; c.bits = bits;
    Engine e; std::string err;
    if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "engine (tap, %d-bit): %s", bits, err.c_str()); return; }
    if (!e.TapAvailable()) { std::printf("  content tap (%d-bit): skipped, this build has no tap shader\n", bits); return; }
    const int s = e.Upload(p.View(), err);
    CHECK_MSG(s >= 0, "upload: %s", err.c_str());
    if (s < 0) return;
    std::vector<uint32_t> words; int cw = 0, ch = 0;
    CHECK_MSG(e.Tap(s, true, words, cw, ch, err), "Tap: %s", err.c_str());
    const auto ref = pushmpc::content::PackedCellsRef(p.p[0].data(), W, p.p[1].data(), p.p[2].data(), p.PW(1), W, H, bits);
    const auto clip = pushmpc::content::PackedClipRef(p.p[0].data(), W, p.p[1].data(), p.p[2].data(), p.PW(1), W, H, bits);
    CHECK_MSG(cw == pushmpc::content::kCellsW && ch == pushmpc::content::CellsHeight(W, H) && words.size() == ref.size() + clip.size(),
          "tap %dx%d, %zu words (expected %dx%d + 224x224)", cw, ch, words.size(), pushmpc::content::kCellsW, pushmpc::content::CellsHeight(W, H));
    if (words.size() != ref.size() + clip.size()) return;
    auto worst = [](const uint32_t* a, const uint32_t* b, size_t n, int& dy, int& dc) {
        dy = dc = 0;
        for (size_t i = 0; i < n; ++i) {
            dy = std::max(dy, std::abs(int(a[i] & 0xffffu) - int(b[i] & 0xffffu)));
            dc = std::max(dc, std::max(std::abs(int((a[i] >> 16) & 0xffu) - int((b[i] >> 16) & 0xffu)), std::abs(int(a[i] >> 24) - int(b[i] >> 24))));
        }
    };
    int dy = 0, dc = 0, cy = 0, cc = 0;
    worst(words.data(), ref.data(), ref.size(), dy, dc);
    worst(words.data() + ref.size(), clip.data(), clip.size(), cy, cc);
    CHECK_MSG(dy <= 1 && dc <= 1, "tap cells vs the CPU (%d-bit, %dx%d): luma %d / 256 code, chroma %d codes", bits, W, H, dy, dc);
    CHECK_MSG(cy <= 2 && cc <= 1, "tap thumbnail vs the CPU (%d-bit, %dx%d): luma %d / 256 code, chroma %d codes", bits, W, H, cy, cc);
    std::printf("  content tap (%d-bit, %dx%d): cells %dx%d, worst luma %d / 256, chroma %d; thumbnail luma %d / 256, chroma %d\n", bits, W, H, cw, ch, dy, dc, cy, cc);
}

// the engine output contract (engine_output.h) through the backend behind the Pipeline, pulled by output index 0 .. (n-1)k.
// Each output is named by its own timestamp, so a Pipeline repeat (a real frame's) breaks the order row; a copy of a real
// frame in a generated slot outside the cut pair (kind 2) and the backend's cut count are this route's own facts.
static void TestBackendContract(logic_test::Counts& lt_counts_, int bits, bool grain = false)
{
    // 8 px a source, tol 1: a frame one phase (2 px) off is red; 34 sources from x0 16 keep the box inside the frame
    eo::Scene sc; sc.x0 = 16; sc.step = 8; sc.tol = 1; sc.n = 34; sc.discAt = sc.n;   // a pull by output index has no discontinuity
    Harness hs;
    for (int s = 0; s < sc.n; ++s) {
        Pic p(sc.w, sc.h, bits);
        for (int y = 0; y < sc.h; ++y) for (int x = 0; x < sc.w; ++x) p.At(0, x, y) = uint16_t(eo::Luma(sc, s, x, y) << (bits - 8));
        hs.src.push_back(p);
    }
    Config c; c.width = sc.w; c.height = sc.h; c.bits = bits; c.sourceSlots = 8; c.outSlots = 6; c.grain.on = grain;
    std::string err;
    if (!hs.Init(sc.k, true, false, c, err)) { CHECK_MSG(false, "init: %s", err.c_str()); return; }
    const std::string row = "gpu-backend/" + std::to_string(bits) + (grain ? " grain removal on" : "") + " (pull: no discontinuity, nothing pending)";
    eo::Judge j("vs", row.c_str(), sc, false);
    int copies = 0;
    for (int64_t n = 0; n <= int64_t(sc.n - 1) * sc.k; ++n) {
        Pic o; int kind = 0;
        if (!hs.Get(n, o, kind, err)) { CHECK_MSG(false, "frame %lld: %s", (long long)n, err.c_str()); return; }
        const Pos at = hs.pipe.GridOf().Map(hs.pipe.GridOf().Index(hs.lastPts));
        const int64_t s = at.src, p = at.sub, src = p ? s + 1 : s;
        copies += p && kind != 1 && src != sc.cutAt ? 1 : 0;
        bool same = p == 0;
        for (int q = 0; q < 3 && same; ++q) same = o.p[q] == hs.src[size_t(s)].p[q];
        j.Out(uint64_t(src), uint32_t(p), same, [&](int x, int y) { return int(o.At(0, x, y)) >> (bits - 8); });
    }
    lt_counts_.failed += j.Verdict(0);   // the contract's rows print their own FAIL lines
    CHECK_MSG(hs.be.stats.cuts == 1, "vs %s: cuts %llu, want 1", row.c_str(), (unsigned long long)hs.be.stats.cuts);
    CHECK_MSG(copies == 0, "vs %s: %d generated slots outside the cut pair came back as a real frame's copy", row.c_str(), copies);
}

// ---- film grain removal through the backend ----
namespace gs = grain_scene;
static Pic Drawn(const gs::Scene& s, int i, int bits)   // a picture of the truth set, with a colour of its own
{
    Pic p(s.width(), s.height(), bits); const auto* row = static_cast<const uint8_t*>(s.drawn(i));
    for (int y = 0; y < p.h; ++y) for (int x = 0; x < p.w; ++x) p.At(0, x, y) = uint16_t(s.sample(row + size_t(y) * s.pitch(), size_t(x)));
    for (int q = 1; q < 3; ++q) for (size_t k = 0; k < p.p[q].size(); ++k) p.p[q][k] = uint16_t((k * size_t(q + 2) + size_t(i) * 5) % (size_t(1) << bits));
    return p;
}
static Config GrainConfig(const Pic& p, double grain)   // the levels a right meter gives
{
    Config c; c.width = p.w; c.height = p.h; c.bits = p.bits; c.grain.on = true;
    double sd[pm::grain::kBands]; gs::Scene::levels(grain, sd); c.grain.levels.emplace(); std::copy(std::begin(sd), std::end(sd), c.grain.levels->begin()); return c;
}
// a harness that is pulled: every output is its own number's, once. After one that did not come nothing more is asked for: each would take the pipeline's whole wait
struct GrainPull {
    Harness hs; std::string err; int wrong = 0;
    bool open(int k, bool dedup, const Config& c) { return hs.Init(k, dedup, false, c, err); }
    Pic at(int64_t n) { Pic o; int kind = 0; if (!err.empty() || !hs.Get(n, o, kind, err)) { ++wrong; Pic none(hs.src[0].w, hs.src[0].h, hs.src[0].bits); (void)none.Out(); return none; } wrong += hs.pipe.GridOf().Index(hs.lastPts) != n; return o; }
};
static bool Same(const Pic& a, const Pic& b, int from = 0) { bool same = true; for (int q = from; q < 3; ++q) same = same && a.p[q] == b.p[q]; return same; }

static void TestGrainTruth(logic_test::Counts& lt_counts_, int bits, int k, int threads, double grain = 5, int W = 512, int H = 384)
{
    const gs::Scene scene(W, H, pm::grain::StorageOf(uint32_t(bits)), grain); const int last = gs::Scene::pictures() - 1;
    GrainPull g; for (int i = 0; i <= last; ++i) g.hs.src.push_back(Drawn(scene, i, bits));
    const Config c = GrainConfig(g.hs.src[0], grain); if (!g.open(k, false, c)) { CHECK_MSG(false, "init: %s", g.err.c_str()); return; }
    Config off = c; off.grain = {}; CHECK(KeyOf(g.hs.be.engine.Device(), c).at.level == KeyOf(g.hs.be.engine.Device(), off).at.level);   // its time is a cost of its own, in no pair's
    CHECK_MSG(CalibrateGpu(g.hs.be.engine, &g.err).ok, "a trial while grain is removed: %s", g.err.c_str());
    gs::Judge judge(scene, threads); int colour = 0, made = 0;
    for (int64_t n = 0; n <= int64_t(last) * k; ++n) { const Pic o = g.at(n); if (n % k) { ++made; continue; } const int s = int(n / k); judge.take(s, o.bytes[0].data(), scene.pitch()); colour += !Same(o, g.hs.src[size_t(s)], 1); }
    std::printf("  through the backend, x%d: %s", k, judge.text().c_str());
    CHECK_MSG(judge.ok(), "the truth set through the backend, x%d, %d bit: %s", k, bits, judge.text().c_str()); CHECK_MSG(g.wrong == 0 && colour == 0 && made == last * (k - 1), "x%d: %d outputs out of place, %d with another colour, %d made; %s", k, g.wrong, colour, made, g.err.c_str());
    CHECK_EQ(int(g.hs.be.engine.Times().cleaned), grain > 0 ? (gs::kShot * int(gs::kPans.size())) - 2 : 0);   // all but the first and the last; those at a cut were looked at and stay
    if (grain == 0) CHECK_MSG(g.hs.be.engine.GrainLine() == "grain removal: on, strength 0.50" && (g.hs.be.engine.Device().cpu || PlanCosts(g.hs.be.engine).grain.ms > 0), "a clean film's pictures are copied, not timed, and the plan keeps its estimate %.3f: %s", PlanCosts(g.hs.be.engine).grain.ms, g.hs.be.engine.GrainLine().c_str());
}
static void TestGrainPlaces(logic_test::Counts& lt_counts_)
{
    constexpr double kGrain = 5; constexpr int k = 2; const gs::Scene scene(384, 256, pm::grain::StorageOf(8), kGrain); const int last = gs::Scene::pictures() - 1;
    GrainPull whole, jump, open; for (int i = 0; i <= last; ++i) for (GrainPull* g : { &whole, &jump, &open }) g->hs.src.push_back(Drawn(scene, i, 8));
    const Config c = GrainConfig(whole.hs.src[0], kGrain); if (!whole.open(k, false, c) || !jump.open(k, false, c) || !open.open(k, false, c)) { CHECK_MSG(false, "init: %s%s%s", whole.err.c_str(), jump.err.c_str(), open.err.c_str()); return; }
    std::vector<Pic> all; for (int64_t n = 0; n <= int64_t(last) * k; ++n) all.push_back(whole.at(n));
    // a seek from picture 3 to 11: that one has nothing before it and comes as it came, from the next on it is the same film
    for (int64_t n = 0; n <= 3 * k; ++n) (void)jump.at(n);
    CHECK(Same(jump.at(11 * k), jump.hs.src[11]) && !Same(all[11 * k], jump.hs.src[11]));
    int other = 0; for (int64_t n = 12 * k; n <= int64_t(last) * k; ++n) other += n % k == 0 && !Same(jump.at(n), all[size_t(n)]);
    CHECK_MSG(other == 0 && jump.wrong == 0, "after a seek: %d pictures are not the film's, %d out of place; %s", other, jump.wrong, jump.err.c_str());
    // the end of a film of unknown length, learnt while its last pictures wait
    const auto known = open.hs.src.size(); open.hs.be.cadence.Configure(k, 0, kUnknownLengthFrames); open.hs.pipe.Init(k, kUnknownLengthFrames, SrcDur100ns(24000, 1001)); other = 0;
    for (int64_t n = 0; n <= int64_t(last) * k; ++n) { if (n == int64_t(last - 1) * k + 1) { open.hs.pipe.SetEnd(int64_t(known)); CHECK(open.hs.be.End(int64_t(known), open.err)); } const Pic o = open.at(n); other += n % k == 0 && !Same(o, all[size_t(n)]); }   // the last made one may differ: its motion starts before or after the measures of the pair before
    CHECK_MSG(other == 0 && open.wrong == 0 && open.hs.pipe.End() == int64_t(known) * k, "an end learnt late: %d pictures are not the film's, %d outputs out of place; %s", other, open.wrong, open.err.c_str());
}
// a still film whose pictures differ in their grain alone: repeats to Dedup, and each still comes without its grain
static void TestGrainStill(logic_test::Counts& lt_counts_)
{
    constexpr int kN = 16; GrainPull alone, still; const Pic clean = Make(320, 180, 8, 0, 0); gs::Random of{ 5 };
    for (int i = 0; i < kN; ++i) { Pic p = clean; for (uint16_t& v : p.p[0]) v = uint16_t(std::clamp(double(v) + 1.25 * of.normal() + 0.5, 0.0, 255.0)); alone.hs.src.push_back(p); still.hs.src.push_back(p); }
    const Config c = GrainConfig(clean, 5); const auto opened = [&](GrainPull& g, int k, bool dedup) { const bool ok = g.open(k, dedup, c); CHECK_MSG(ok, "init: %s", g.err.c_str()); return ok; };
    // one film after the other: a card made of the processor builds its shaders at the first picture, and two engines at that side by side took one wait past its 10 s on a slow machine
    std::vector<Pic> bare; if (!opened(alone, 1, false)) return; for (int s = 0; s < kN; ++s) bare.push_back(alone.at(s));
    if (!opened(still, 2, true)) return;
    int other = 0, grainy = 0; for (int s = 0; s < kN; ++s) { const Pic b = still.at(int64_t(s) * 2); (void)still.at(std::min(int64_t(s) * 2 + 1, int64_t(kN - 1) * 2)); other += !Same(bare[size_t(s)], b); grainy += Same(b, still.hs.src[size_t(s)]); }
    CHECK_MSG(still.hs.be.stats.duplicates > kN / 2 && other == 0 && grainy == 2 && alone.wrong + still.wrong == 0, "a still film: %llu repeats, %d pictures unlike the same film without Dedup, %d with their grain (want the first and the last); %s%s",
              (unsigned long long)still.hs.be.stats.duplicates, other, grainy, alone.err.c_str(), still.err.c_str());
}
// nothing pinned: the meter reads the film off the card and its levels take the grain out
static void TestGrainMeasured(logic_test::Counts& lt_counts_, int bits, int W, int H)
{
    constexpr int kFilm = 600; const double s = double(1 << (bits - 8)); std::vector<Pic> clean; gs::Random of{ uint64_t(bits) }; std::string said; std::vector<std::string> meter; std::mutex lock;
    GrainPull g;   // behind them: at its end the meter still says something
    for (int i = 0; i < grain_film::kDrawn; ++i) {
        clean.emplace_back(W, H, bits); Pic p = clean.back();
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const double v = grain_film::Luma(i, x, y); clean.back().At(0, x, y) = uint16_t(v * s + 0.5); p.At(0, x, y) = uint16_t((v + grain_film::kGrain * of.normal()) * s + 0.5); }
        g.hs.src.push_back(p); }
    Config c; c.width = W; c.height = H; c.bits = bits; c.grain.on = true; c.grain.log = [&](const std::string& line) { said += line + "; "; }; c.grain.detail = [&](const std::string& line) { std::lock_guard<std::mutex> lk(lock); meter.push_back(line); };
    if (!g.open(1, false, c)) { CHECK_MSG(false, "init: %s", g.err.c_str()); return; }
    g.hs.be.cadence.Configure(1, 0, kFilm); g.hs.pipe.Init(1, kFilm, SrcDur100ns(24000, 1001)); g.hs.be.source = [&](int64_t i, YuvView& v, void*& keep) { v = g.hs.src[grain_film::At(i)].View(); keep = nullptr; return true; };
    double was = 0, is = 0; int nearer = 0, judged = 0;
    for (int i = 0; i < kFilm && judged < 20; ++i) {
        const Pic &raw = g.hs.src[grain_film::At(i)], &truth = clean[grain_film::At(i)];
        const Pic o = g.at(i); std::this_thread::sleep_for(std::chrono::milliseconds(grain_film::Pause(i, judged > 0)));
        if (Same(o, raw)) continue;
        const double a = PsnrY(raw, truth), b = PsnrY(o, truth); was += a; is += b; nearer += b > a; ++judged; }
    std::printf("  measured levels, %d bit %dx%d: %d pictures without their grain, %.2f dB to the clean film, %.2f dB before\n", bits, W, H, judged, judged ? is / judged : 0, judged ? was / judged : 0);
    if (judged < 20) { std::lock_guard<std::mutex> lk(lock); for (size_t i = meter.size() - std::min<size_t>(meter.size(), 10); i < meter.size(); ++i) std::printf("    %s\n", meter[i].c_str()); }
    CHECK_MSG(judged == 20 && nearer == judged && g.wrong == 0, "measured levels, %d bit %dx%d: %d pictures cleaned, %d nearer to the clean film, %d out of place; %s%s", bits, W, H, judged, nearer, g.wrong, said.c_str(), g.err.c_str());
}
// a film as long as its account needs (logic/measure/live_cost.h): the cold seconds and then so many pictures, a few on their way with them. A card made of the processor takes 0.2 s a picture
constexpr int kCostFilm = 400;   // pictures at most
template <class Picture> static void PlayForCost(Picture picture)   // picture(i): whether there is one more
{
    std::chrono::steady_clock::time_point cold; size_t warm = 0;
    for (int i = 0; i < kCostFilm && warm < pm::measure::kLeastTimes + 8 && picture(i); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10)); const auto now = std::chrono::steady_clock::now();
        if (i < 3) cold = now + std::chrono::nanoseconds(100 * pm::measure::kColdFor); else warm += now > cold; }   // from the first times on: the first picture builds the shaders
}
// the harness's few pictures as a film of that length
static void Loop(GrainPull& g) { g.hs.be.cadence.Configure(1, 0, kCostFilm); g.hs.pipe.Init(1, kCostFilm, SrcDur100ns(24000, 1001)); g.hs.be.source = [&g](int64_t i, YuvView& v, void*& keep) { v = g.hs.src[size_t(i) % g.hs.src.size()].View(); keep = nullptr; return true; }; }
// what a film's centres took is stored as a cost of its own, by the stage in the engine and by the one in front of another, and the next plan has it; where it does not fit the
// film's pictures the stage stays off, with words
static void TestGrainCost(logic_test::Counts& lt_counts_)
{
    constexpr int W = 320, H = 180, W2 = 384, H2 = 216; constexpr double kMost = 500; std::string why;   // kMost: the longest a stored figure of removal may say (learned_costs.h kGrainMs)
    const auto stored = [](int w) { double ms = 0; pm::cost_file::Load().each([&](const pm::measure::CostKey& k, const pm::measure::Known& v) { if (v && k.method == pm::learned::kGrain && k.inW == w) ms = v.ms; }); return ms; };
    Pic p = Make(W, H, 8, 0, 0), q = Make(W2, H2, 8, 0, 0); (void)p.View(); (void)q.View(); DeviceInfo card; std::string line;
    {
        GrainPull g; for (int i = 0; i < 6; ++i) g.hs.src.push_back(Make(W, H, 8, 3 * i, 0)); const Config c = GrainConfig(g.hs.src[0], 5); if (!g.open(1, false, c)) { CHECK_MSG(false, "init: %s", g.err.c_str()); return; }
        Loop(g); card = g.hs.be.engine.Device(); const pm::GrainMs first = PlanCosts(g.hs.be.engine).grain; CHECK_MSG(card.cpu || first.ms > 0, "the first plan counts %.3f ms", first.ms); PlayForCost([&](int i) { (void)g.at(i); return true; });
        line = g.hs.be.engine.GrainLine(); CHECK_MSG(g.wrong == 0, "%s", g.err.c_str());
    }
    {
        pm::grain::StreamFront front; pm::grain::Wish wish = GrainConfig(q, 5).grain; wish.on = wish.allowCpu = true; OpenGrainFront(front, W2, H2, pm::grain::StorageOf(8), { int(W2), int(H2) }, wish); std::vector<uint8_t> to(size_t(W2) * H2);
        PlayForCost([&](int) { if (front.later() && front.next({ { q.bytes[0].data(), size_t(W2), uint32_t(W2), uint32_t(H2) } }) == pm::grain::Front::Before::Cleaned) (void)front.cleaned({ to.data(), size_t(W2) }); return front.later() != 0; });
        CHECK_MSG(front.line().find(" ms a picture") != std::string::npos, "in front of another engine: %s", front.line().c_str());
    }
    const double in = stored(W), before = stored(W2); std::printf("  grain removal takes %.3f ms in the engine at %dx%d, %.3f in front of another at %dx%d (this PC, now: no default); %s\n", in, W, H, before, W2, H2, line.c_str());
    CHECK(in > 0 && before > 0 && line.find(" ms a picture") != line.npos);
    pm::grain::Wish wish; wish.on = wish.allowCpu = true; const pm::GrainMs now = GrainOn(card, W2, H2, wish, why); CHECK_MSG(why.empty() && now.off == 1 && std::fabs(now.ms / before - 1) < 0.01, "the next plan counts %.3f ms (off %.2f), %s", now.ms, now.off, why.c_str());
    {   // a film of a million pictures a second has no time for it: one film's figure asks again, three quiet ones take it off the card, and the processor cannot do it either; one whose rate nobody knows is judged as a film
        wish.fps = 1e6; CHECK_MSG(GrainBeside(wish, { W2, H2 }, { W2, H2 }).ms > 0, "one film's figure took removal off for good");
        CHECK(pm::test::GrainFilms(card.driver) > 0);
        GrainPull g; for (int i = 0; i < 4; ++i) g.hs.src.push_back(Make(W, H, 8, 3 * i, 0)); Config c = GrainConfig(g.hs.src[0], 5); c.grain.fps = 1e6; const bool ok = g.open(1, false, c);
        CHECK_MSG(ok && !g.hs.be.engine.Later() && g.hs.be.engine.GrainLine().rfind("grain removal: off, too slow here: ", 0) == 0 && PlanCosts(g.hs.be.engine).grain.ms == 0, "%s%s", g.hs.be.engine.GrainLine().c_str(), g.err.c_str());
        wish.fps = 1e6; CHECK(GrainBeside(wish, { W2, H2 }, { W2, H2 }).ms == 0);
        for (const double ms : { 1.0, kMost }) {   // no rate: the answer and the words of a film at the assumed one, where that has time and where it has none. By planted figures: this machine's own speed says nothing of the rule
            CHECK(pm::test::GrainFilms(card.driver, ms) > 0); pm::GrainMs of[2]; std::string words[2]; for (const int i : { 0, 1 }) { wish.fps = i ? pm::kFilmFps : 0; of[i] = GrainOn(card, W2, H2, wish, words[i]); }
            const bool fits = ms < 1000 / pm::kFilmFps / 2; wish.fps = 0; CHECK_MSG(of[0].ms == of[1].ms && words[0] == words[1] && words[0].empty() == fits && (of[0].ms > 0) == fits && (!fits || GrainBeside(wish, { W2, H2 }, { W2, H2 }).ms == ms),
                      "%.0f ms a picture, no rate: %.1f ms '%s'; at the assumed one: %.1f ms '%s'", ms, of[0].ms, words[0].c_str(), of[1].ms, words[1].c_str()); }
        const auto said = [&] { pm::grain::StreamFront f; OpenGrainFront(f, W2, H2, pm::grain::StorageOf(8), { int(W2), int(H2) }, wish); return f.line(); };
        wish.fps = 1e6; const std::string both = said(); CHECK_MSG(both.rfind("grain removal: off, too slow here: ", 0) == 0 && both.find("; on the processor: too slow here: ") != both.npos, "%s", both.c_str());
        // the card needs that, which three films have shown, and this one leaves 425: the processor takes it, in the plan as at the open. Small pictures: a slow processor has the time too
        constexpr double kSlowFps = 2, kSlowerFps = 0.01; wish.fps = kSlowFps; const std::string own = said(); const pm::GrainMs plan = GrainBeside(wish, { W2, H2 }, { W2, H2 });
        CHECK_MSG(own.rfind("grain removal: on, strength 0.50, on the processor", 0) == 0 && plan.processor && plan.ms > 0, "%s; the plan counts %.1f ms", own.c_str(), plan.ms);
        {   // the same inside this engine: the processor's clean pictures are the card's within the code the reference allows (grain_scene.h nearReference), and so are the ones made of them
            const gs::Scene grainy(W, H, pm::grain::StorageOf(8), 5); const int last = gs::Scene::pictures() - 1; int whole = 0, most = 0;
            GrainPull onCard, here; for (GrainPull* p : { &onCard, &here }) for (int i = 0; i <= last; ++i) p->hs.src.push_back(Drawn(grainy, i, 8));
            Config cc = GrainConfig(here.hs.src[0], 5); cc.grain.fps = kSlowerFps; const bool a = onCard.open(2, false, cc); cc.grain.fps = kSlowFps; const bool b = here.open(2, false, cc); int other = 0, same = 0;
            for (int n = 0; a && b && n <= 2 * last; ++n) { Pic x = onCard.at(n), y = here.at(n); (void)x.View(); (void)y.View(); for (int q = 0; q < 3; ++q) for (size_t j = 0; j < x.p[q].size(); ++j) if (const int apart = std::abs(int(x.p[q][j]) - int(y.p[q][j]))) most = std::max(most, apart), ++other; if (n % 2 == 0) same += Same(y, here.hs.src[size_t(n / 2)]), whole += gs::Scene::border(n / 2); }
            const std::string inside = here.hs.be.engine.GrainLine(); const pm::GrainMs counts = PlanCosts(here.hs.be.engine).grain;
            CHECK_MSG(a && b && onCard.hs.be.engine.GrainLine().find("processor") == std::string::npos && inside.rfind("grain removal: on, strength 0.50, on the processor", 0) == 0 && here.hs.be.engine.Later() == 1 && counts.processor && counts.ms > 0 && counts.ms < kMost, "inside: %s; the plan counts %.1f ms; %s%s", inside.c_str(), counts.ms, onCard.err.c_str(), here.err.c_str());
            CHECK_MSG(most <= 1 && same == whole && whole < last && onCard.wrong + here.wrong == 0, "inside: %d samples of %d pictures are others than with the card's removal, %d codes at most, %d came through whole (at the ends and at cuts: %d), %d out of place", other, 2 * last + 1, most, same, whole, onCard.wrong + here.wrong);
        }
        {   // ... but not where the pictures never lie in normal memory: off at the open, with both reasons, counted in no plan, and a picture that comes in stays as it is
            Engine e; Config cc = GrainConfig(Drawn(gs::Scene(W, H, pm::grain::StorageOf(8), 5), 0, 8), 5); cc.grain.fps = kSlowFps; cc.deviceReadback = cc.onCard = true; std::string no; const bool made = MakeEngine(e, cc, no); const std::string off = e.GrainLine();
            const int slot = made ? e.Import([](VkCommandBuffer, const SlotTarget&, std::string&) { return true; }, {}, no) : -1;
            CHECK_MSG(made && off.rfind("grain removal: off, too slow here: ", 0) == 0 && off.ends_with("; on the processor: the pictures stay on the card") && !e.Later() && PlanCosts(e).grain.ms == 0 && slot >= 0 && !e.Cleaned(slot), "zero copy: %s; %d later, the plan counts %.1f ms; %s", off.c_str(), e.Later(), PlanCosts(e).grain.ms, no.c_str());
        }
    }
}
// what is put back, through the backend: the same film without it and with it, so the difference is what was laid. At the film's size the whole set of the core's rows (grain_scene.h BackJudge); real
// and made pictures alike; each picture within a code of the same grain laid by the processor's rows over the picture without it; a picture that came through whole has none
static void TestGrainBack(logic_test::Counts& lt_counts_, int bits, int k, int larger, const gs::Taps& taps, const gs::Own& own = {})
{
    constexpr double kGrain = 5; constexpr int W = 448, H = 320; const pm::grain::Storage st = pm::grain::StorageOf(uint32_t(bits)); const gs::Scene scene(W, H, st, kGrain, taps, own); const int last = gs::Scene::pictures() - 1;
    GrainPull off, on; for (int i = 0; i <= last; ++i) for (GrainPull* g : { &off, &on }) g->hs.src.push_back(Drawn(scene, i, bits));
    Config c = GrainConfig(off.hs.src[0], kGrain); if (larger > 1) { c.upscaler = Upscaler::Fsr; c.byAuto = false; c.outWidth = larger * W; c.outHeight = larger * H; } if (!off.open(k, false, c)) { CHECK_MSG(false, "init: %s", off.err.c_str()); return; }
    c.grain.back = true; c.grain.across = taps.likes().across1; c.grain.down = taps.likes().down1; if (!on.open(k, false, c)) { CHECK_MSG(false, "init: %s", on.err.c_str()); return; }
    pm::grain::Reference ref(pm::grain::MakePlan(uint32_t(W), uint32_t(H), st, true), st, 4); std::vector<pm::grain::Back> back; for (int i = 0; i <= last; ++i) back.push_back(scene.back(ref, i));
    gs::BackJudge judge(scene); pm::grain::Layer rows(4); int colour = 0, whole = 0, most = 0; size_t other = 0; double real = 0, made = 0, light = 0, across = 0, down = 0, one = 1, two = 0; int reals = 0, mades = 0; std::vector<Pic> shown; grain_laid::Laid before; const int w = larger * W, h = larger * H;
    for (int64_t n = 0; n <= int64_t(last) * k; ++n) {
        Pic a = off.at(n), b = on.at(n); if (n % k == 0) shown.push_back(b); (void)a.View(); (void)b.View(); const int s = int(n / k), sub = int(n % k), film = s + (2 * sub >= k && sub); colour += !Same(a, b, 1); const grain_laid::Laid laid(b.bytes[0].data(), a.bytes[0].data(), w, h, st);
        if (!sub && larger == 1) { std::vector<float> codes(size_t(w) * h); for (size_t j = 0; j < codes.size(); ++j) codes[j] = float(b.p[0][j]) * st.toCode; judge.take(s, codes.data(), st.toCode); }
        if (gs::Scene::border(film)) { whole += !laid.none(); continue; }
        rows.lay({ a.bytes[0].data(), size_t(w) * pm::grain::SampleBytes(st) }, uint32_t(w), uint32_t(h), st, back[size_t(film)], on.hs.pipe.GridOf().Pts(film)); a.FromBytes();
        for (size_t j = 0; j < a.p[0].size(); ++j) { const int apart = std::abs(int(a.p[0][j]) - int(b.p[0][j])); most = std::max(most, apart); other += apart != 0; }
        (sub ? made : real) += laid.spread(); ++(sub ? mades : reals); light = std::max(light, std::abs(laid.mean())); if (!sub) { across += laid.alike(0, larger); down += laid.alike(larger, 0); two = std::max(two, std::abs(grain_laid::Pattern(before, laid))); before = laid; } else if (film == s) one = std::min(one, grain_laid::Pattern(before, laid));
    }
    real /= std::max(reals, 1); made /= std::max(mades, 1); across /= std::max(reals, 1); down /= std::max(reals, 1); const auto want = taps.likes();
    std::printf("  grain back, %d bit x%d at %d times: laid %.2f over real pictures, %.2f over made ones, alike %.3f %.3f (measured %.3f %.3f), most light %.3f, one film picture's pattern %.2f, another's %.2f; the processor's rows %d codes off at most, %zu samples; %s\n", bits, k, larger,
                real, made, across, down, want.across1, want.down1, light, one, two, most, other, larger == 1 ? judge.text().c_str() : "");
    CHECK_MSG(off.wrong + on.wrong + colour + whole == 0 && reals && (k == 1 || mades), "x%d: %d outputs out of place, %d with another colour, %d changed that came whole; %s%s", k, off.wrong + on.wrong, colour, whole, off.err.c_str(), on.err.c_str());
    CHECK_MSG(most <= 1, "x%d at %d times: %d codes from what the rows in memory lay", k, larger, most); CHECK_MSG(larger > 1 || judge.ok(), "%s", judge.text().c_str());
    CHECK_MSG(light < 0.5 && (k == 1 || std::abs(made / real - 1) < 0.15) && one > 0.9 && two < 0.1, "x%d: laid %.2f over real, %.2f over made pictures, light %.3f, patterns %.2f and %.2f", k, real, made, light, one, two);
    CHECK_MSG(std::abs(across - want.across1) <= std::max(0.05, 0.15 * want.across1) && std::abs(down - want.down1) <= std::max(0.05, 0.15 * want.down1), "at %d times: alike %.3f %.3f, measured %.3f %.3f", larger, across, down, want.across1, want.down1);
    if (k == 1 || larger > 1) return;
    GrainPull again; again.hs.src = on.hs.src; if (!again.open(k, false, c)) { CHECK_MSG(false, "init: %s", again.err.c_str()); return; }   // a seek: from the second picture behind it on each film picture has its grain as before
    int moved = 0; (void)again.at(0); (void)again.at(1); for (int s = 11; s <= last; ++s) { const Pic b = again.at(int64_t(s) * k); if (s > 11) moved += !Same(b, shown[size_t(s)]); }
    CHECK_MSG(moved == 0 && again.wrong == 0, "after a seek %d pictures have other grain; %s", moved, again.err.c_str());
}
// what laying takes is a cost of its own, for each shown picture: a film's figure reaches the next plan; found too slow by three films it goes, with both numbers, and the removal stays
static void TestGrainBackCost(logic_test::Counts& lt_counts_)
{
    constexpr int W = 320, H = 180; const Pic from = Make(W, H, 8, 0, 0); std::string line; DeviceInfo card; pm::GrainMs first, next;
    Config c = GrainConfig(from, 5); c.grain.back = true; const gs::Scene grainy(W, H, pm::grain::StorageOf(8), 5); const auto film = [&](GrainPull& g) { for (const int i : {5, 6, 7, 8, 9, 8}) g.hs.src.push_back(Drawn(grainy, i, 8)); };   // one shot: a film without grain gets none back, so nothing would be timed
    {
        GrainPull g; film(g); if (!g.open(1, false, c)) { CHECK_MSG(false, "init: %s", g.err.c_str()); return; } Loop(g); card = g.hs.be.engine.Device(); first = PlanCosts(g.hs.be.engine).grain;
        PlayForCost([&](int i) { (void)g.at(i); return true; });
        line = g.hs.be.engine.GrainLine(); CHECK_MSG(g.wrong == 0, "%s", g.err.c_str());
    }
    { GrainPull g; film(g); CHECK(g.open(1, false, c)); next = PlanCosts(g.hs.be.engine).grain; }
    std::printf("  laying grain takes %.3f ms a picture of %dx%d (this PC, now: no default), the first plan counted %.3f; %s\n", next.back.ms, W, H, first.back.ms, line.c_str());
    CHECK_MSG(line.rfind("grain removal: on, strength 0.50", 0) == 0 && line.ends_with(", as much grain put back"), "%s", line.c_str());
    CHECK_MSG(next.back.off == 1 && next.back.ms > 0 && !next.back.processor && (card.cpu || first.back.ms > 0), "first %.3f ms (off %.2f), then %.3f (off %.2f)", first.back.ms, first.back.off, next.back.ms, next.back.off);
    CHECK(pm::test::GrainFilms(card.driver, 100, pm::learned::kGrainBack) > 0); c.grain.fps = 24; GrainPull slow, bare; film(slow); film(bare); const bool ok = slow.open(1, false, c); c.grain.back = false; CHECK(ok && bare.open(1, false, c)); int other = 0; for (int i = 0; i < 6; ++i) other += !Same(slow.at(i), bare.at(i));
    line = slow.hs.be.engine.GrainLine(); CHECK_MSG(line.find(", not put back, too slow here: 100.0 ms a picture, ") != line.npos && line.find(" ms are left for it") != line.npos && slow.hs.be.engine.Later() == 1 && other == 0 && PlanCosts(slow.hs.be.engine).grain.back.ms == 0, "%s; %d pictures differ", line.c_str(), other);
}
static void TestGrainOff(logic_test::Counts& lt_counts_)   // it cannot, or nobody asked: no delay, the source's own bytes, and words
{
    for (const auto& [on, w, h, words] : { std::tuple{ true, 1280, 400, "off, the grain of a picture of 1280x400 cannot be measured" }, std::tuple{ false, 320, 180, "grain removal: off" }, std::tuple{ true, 320, 180, "on, strength 0.50" } }) {
        GrainPull g; for (int i = 0; i < 6; ++i) g.hs.src.push_back(Make(w, h, 8, 3 * i, 0)); Config c; c.width = w; c.height = h; c.bits = 8; c.grain.on = on;
        if (!g.open(1, false, c)) { CHECK_MSG(false, "init: %s", g.err.c_str()); return; }
        int same = 0; for (int i = 0; i < 6; ++i) same += Same(g.at(i), g.hs.src[size_t(i)]);
        const std::string line = g.hs.be.engine.GrainLine(); CHECK_MSG(same == 6 && g.wrong == 0 && line.find(words) != line.npos && g.hs.be.engine.Later() == (std::string(words).rfind("on", 0) == 0), "%dx%d: '%s', delay %d, %d of 6 the same", w, h, line.c_str(), g.hs.be.engine.Later(), same);
    }
}

static void TestBackendTwos(logic_test::Counts& lt_counts_)
{
    const int W = 320, H = 240, K = 2, N = 24;
    Harness hs;
    for (int i = 0; i < N; ++i) hs.src.push_back(Box(W, H, 8, 30 + 10 * (i / 2 * 2), 90));   // each drawing twice, 20 px a drawing
    Config c; c.width = W; c.height = H; c.bits = 8;
    std::string err;
    if (!hs.Init(K, true, false, c, err)) { CHECK_MSG(false, "init: %s", err.c_str()); return; }
    double worst = 0, worstNo = 0;
    for (int64_t n = 0; n < int64_t(N - 4) * K; ++n) {
        Pic o; int kind = 0;
        if (!hs.Get(n, o, kind, err)) { CHECK_MSG(false, "frame %lld: %s", (long long)n, err.c_str()); return; }
        double cx, cy; Centroid(o, cx, cy);
        const double want = 30 + 10 * (double(n) / K) + 19.5;   // smooth: the drawings' motion spread over both frames
        worst = std::max(worst, std::fabs(cx - want));
    }
    // without Dedup the box stands still every other frame: the same measure is large
    Harness h2;
    h2.src = hs.src;
    if (!h2.Init(K, false, false, c, err)) { CHECK_MSG(false, "init: %s", err.c_str()); return; }
    for (int64_t n = 0; n < int64_t(N - 4) * K; ++n) {
        Pic o; int kind = 0;
        if (!h2.Get(n, o, kind, err)) break;
        double cx, cy; Centroid(o, cx, cy);
        worstNo = std::max(worstNo, std::fabs(cx - (30 + 10 * (double(n) / K) + 19.5)));
    }
    std::printf("  on twos x2: worst distance from smooth motion %.2f px with Dedup, %.2f px without; %llu duplicates found\n", worst, worstNo, (unsigned long long)hs.be.stats.duplicates);
    CHECK_MSG(hs.be.stats.duplicates >= uint64_t(N / 2 - 2), "duplicates found: %llu", (unsigned long long)hs.be.stats.duplicates);
    CHECK_MSG(worst <= 2.0, "smooth with Dedup: %.2f px", worst);
    CHECK_MSG(worstNo >= 5.0, "judder without Dedup: %.2f px", worstNo);
}

// drawings on twos with no added pictures: each comes as it came, once, and no motion is searched, neither where the film never had any nor where a late one gave them up
static void TestBackendTwosAlone(logic_test::Counts& lt_counts_)
{
    const int W = 320, H = 240, N = 24; Harness hs; for (int i = 0; i < N; ++i) hs.src.push_back(Box(W, H, 8, 30 + 10 * (i / 2 * 2), 90));
    Config c; c.width = W; c.height = H; c.bits = 8; std::string err; if (!hs.Init(1, true, false, c, err)) { CHECK_MSG(false, "init: %s", err.c_str()); return; }
    int other = 0; for (int64_t n = 0; n < N; ++n) { Pic o; int kind = 0; if (!hs.Get(n, o, kind, err)) { CHECK_MSG(false, "frame %lld: %s", (long long)n, err.c_str()); return; }
        bool same = true; for (int q = 0; q < 3; ++q) same = same && o.p[q] == hs.src[size_t(n)].p[q]; other += !same; }
    const auto& t = hs.be.engine.Times(); CHECK_MSG(other == 0 && t.pairs == 0 && hs.be.stats.pairs == 0 && hs.be.stats.duplicates >= uint64_t(N / 2 - 1), "on twos x1: %d pictures not the film's, %llu motion searches, %llu repeats", other, (unsigned long long)t.pairs, (unsigned long long)hs.be.stats.duplicates);
}

// one new drawing's pair gets no added picture, the repeat before it does, and that one lies in the same pair: it is made all the same (gpu_pairs.h)
static void TestBackendTwosAtOne(logic_test::Counts& lt_counts_)
{
    constexpr int W = 320, H = 240, N = 24, kAlone = 7; Harness hs; for (int i = 0; i < N; ++i) hs.src.push_back(Box(W, H, 8, 30 + 10 * (i / 2 * 2), 90));
    Config c; c.width = W; c.height = H; c.bits = 8; std::string err; if (!hs.Init(2, true, false, c, err)) { CHECK_MSG(false, "init: %s", err.c_str()); return; }
    hs.pipe.Counts().Open(); for (int s = 0; s < N; ++s) hs.pipe.Counts().Fix(s == kAlone ? 1 : 2);
    int out = 0, made = 0; for (int64_t n = 0; n < hs.pipe.GridOf().First(N - 4); ++n, ++out) { Pic o; int kind = 0; if (!hs.Get(n, o, kind, err)) break; made += kind == 1; }
    CHECK_MSG(err.empty() && out == 2 * (N - 4) - 1 && made > N, "on twos, one pair without a picture: %d outputs of %d, %d made; %s", out, 2 * (N - 4) - 1, made, err.c_str());
}

// static strokes (bright with dark outline, like subtitles) in the band, the picture behind moving
static void TestSubtitleHold(logic_test::Counts& lt_counts_)
{
    const int W = 640, H = 360, K = 2, N = 32;
    Harness hs;
    std::vector<Pic> clean;
    for (int i = 0; i < N; ++i) {
        Pic f = Make(W, H, 8, 5.0 * i, 0, 1);   // a detailed picture panning behind the text
        const veyra::pipeline::overlay::Zone z = veyra::pipeline::overlay::subtitleZoneFor(W, H);
        // letters: vertical and horizontal bars 2 px wide, 14 px long, every 14 px across the band's middle
        for (int L = 0; L < 14; ++L) {
            const int x0 = int(z.x) + 30 + L * 14, y0 = int(z.y) + int(z.h) / 2 - 9;
            for (int y = y0 - 1; y < y0 + 15; ++y)
                for (int x = x0 - 1; x < x0 + 9; ++x) {
                    const bool stroke = (x >= x0 && x < x0 + 2 && y >= y0 && y < y0 + 14) || (y >= y0 + 6 && y < y0 + 8 && x >= x0 && x < x0 + 8);
                    const bool edge = !stroke && ((x >= x0 - 1 && x < x0 + 3 && y >= y0 - 1 && y < y0 + 15) || (y >= y0 + 5 && y < y0 + 9 && x >= x0 - 1 && x < x0 + 9));
                    if (stroke) f.At(0, x, y) = 235; else if (edge) f.At(0, x, y) = 20;
                }
        }
        hs.src.push_back(f);
    }
    Config c; c.width = W; c.height = H; c.bits = 8;
    std::string err;
    auto run = [&](bool hold, double& err8) -> bool {
        Harness h;
        h.src = hs.src;
        if (!h.Init(K, false, hold, c, err)) return false;
        double se = 0; size_t n = 0;
        const veyra::pipeline::overlay::Zone z = veyra::pipeline::overlay::subtitleZoneFor(W, H);
        for (int64_t o = (N - 12) * K; o < int64_t(N - 3) * K; ++o) {
            if (o % K == 0) continue;
            Pic g; int kind = 0;
            if (!h.Get(o, g, kind, err)) return false;
            // the strokes' pixels against the real frame's (they do not move)
            const Pic& r = hs.src[size_t(o / K)];
            for (int y = int(z.y); y < int(z.y + z.h); ++y)
                for (int x = int(z.x) + 25; x < int(z.x) + 25 + 14 * 14; ++x)
                    if (r.At(0, x, y) == 235) { const double d = double(g.At(0, x, y)) - 235; se += d * d; ++n; }
        }
        err8 = n ? std::sqrt(se / double(n)) : 0;
        if (hold) std::printf("  subtitle hold: %llu pairs held, %llu pixels\n", (unsigned long long)h.be.stats.heldPairs, (unsigned long long)h.be.stats.heldPixels);
        return true;
    };
    double with = 0, without = 0;
    if (!run(true, with) || !run(false, without)) { CHECK_MSG(false, "subtitle hold run: %s", err.c_str()); return; }
    std::printf("  subtitle strokes in generated frames: RMS error %.1f with Subtitle Hold, %.1f without\n", with, without);
    CHECK_MSG(with < without * 0.7, "Subtitle Hold keeps the strokes: %.1f vs %.1f", with, without);
}

static void TestUpscale(logic_test::Counts& lt_counts_, Upscaler u, float sharp = 0.5f)
{
    const int W = 384, H = 216, OW = 768, OH = 432;
    Pic big = Make(OW, OH, 8, 0, 0);
    Pic small(W, H, 8);
    for (int i = 0; i < 3; ++i)
        for (int y = 0; y < small.PH(i); ++y)
            for (int x = 0; x < small.PW(i); ++x) {
                int s = 0;
                for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) s += big.At(i, std::min(2 * x + dx, big.PW(i) - 1), std::min(2 * y + dy, big.PH(i) - 1));
                small.At(i, x, y) = uint16_t((s + 2) / 4);
            }
    Config c; c.width = W; c.height = H; c.bits = 8; c.outWidth = OW; c.outHeight = OH; c.upscaler = u; c.byAuto = false; c.sharpness = sharp;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "configure: %s", err.c_str()); return; }
    const int s = e.Upload(small.View(), err);
    Pic up(OW, OH, 8);
    YuvOut o = up.Out();
    int out = -1; uint64_t ticket = 0;
    CHECK_MSG(s >= 0 && e.Real(s, out, ticket, err) && e.Wait(ticket, err), "upscale: %s", err.c_str());
    e.Read(out, o);
    up.FromBytes();
    Pic bil(OW, OH, 8);
    for (int y = 0; y < OH; ++y)
        for (int x = 0; x < OW; ++x) {
            const double sx = std::clamp((x + 0.5) * 0.5 - 0.5, 0.0, double(W - 1)), sy = std::clamp((y + 0.5) * 0.5 - 0.5, 0.0, double(H - 1));
            const int x0 = int(sx), y0 = int(sy), x1 = std::min(x0 + 1, W - 1), y1 = std::min(y0 + 1, H - 1);
            const double fx = sx - x0, fy = sy - y0;
            const double v = (small.At(0, x0, y0) * (1 - fx) + small.At(0, x1, y0) * fx) * (1 - fy) + (small.At(0, x0, y1) * (1 - fx) + small.At(0, x1, y1) * fx) * fy;
            bil.At(0, x, y) = uint16_t(std::lround(v));
        }
    const double pu = PsnrY(up, big), pb = PsnrY(bil, big);
    std::printf("  %s 2x, sharpness %.2f: PSNR-Y %.2f dB (bilinear %.2f dB)\n", UpscalerName(u), sharp, pu, pb);
    CHECK_MSG(pu > 30 && (sharp > 0.3f || pu >= pb - 1.0), "%s %.2f dB vs bilinear %.2f dB", UpscalerName(u), pu, pb);
}

// which way a picture is enlarged, its sizes and its words (gpu_engine.h EnlargingOf): the core's rule and words (methods.h PickSrWay), and what NIS can do
static void TestWays(logic_test::Counts& lt_counts_)
{
    const std::string instead = "FSR1 (EASU + RCAS) instead of NIS, which enlarges at most 2 times in one step";
    const struct { Upscaler asked; bool two; int w, h, ow, oh; Upscaler runs; uint32_t viaW, viaH; std::string words; } rows[] = {
        { Upscaler::Fsr, true, 854, 480, 3840, 2158, Upscaler::Fsr, 1810, 1018, "two steps: 1810x1018, then 3840x2158" },
        { Upscaler::Nis, true, 854, 480, 3840, 2158, Upscaler::Fsr, 1810, 1018, instead + "; two steps: 1810x1018, then 3840x2158" },   // 2.1 times each
        { Upscaler::Nis, true, 1280, 720, 3840, 2160, Upscaler::Nis, 2216, 1246, "two steps: 2216x1246, then 3840x2160" },
        { Upscaler::Nis, false, 1280, 720, 3840, 2160, Upscaler::Fsr, 0, 0, instead }, { Upscaler::Fsr, false, 1280, 720, 3840, 2160, Upscaler::Fsr, 0, 0, "" },
        { Upscaler::Nis, false, 1920, 1080, 3840, 2160, Upscaler::Nis, 0, 0, "" }, { Upscaler::Nis, true, 1920, 1080, 3840, 2160, Upscaler::Nis, 0, 0, "two steps: not needed, 2.0x" },
        { Upscaler::None, true, 1280, 720, 1280, 720, Upscaler::None, 0, 0, "" } };
    for (const auto& r : rows) {
        Config c; c.width = r.w; c.height = r.h; c.outWidth = r.ow; c.outHeight = r.oh; c.upscaler = r.asked; c.byAuto = false; c.twoSteps = r.two;
        const Enlarging e = EnlargingOf(c);
        CHECK_MSG(e.kind == r.runs && e.via.w == r.viaW && e.via.h == r.viaH && e.words == r.words, "%dx%d to %dx%d, %s%s: %s by way of %ux%u, \"%s\"", r.w, r.h, r.ow, r.oh, UpscalerName(r.asked), r.two ? ", two steps" : "", UpscalerName(e.kind), e.via.w, e.via.h, e.words.c_str());
        if (r.asked == Upscaler::None) continue;
        Engine g; std::string err; const bool open = MakeEngine(g, c, err);   // 720 lines to 4K with NIS had no engine at all
        CHECK_MSG(open && g.OutWidth() == r.ow && g.OutHeight() == r.oh && g.Cfg().upscaler == r.runs && g.Cfg().twoSteps == (r.viaW != 0) && g.Larger().words == r.words && g.Cfg().sharpness == 0.5f, "... opens: %s \"%s\"", err.c_str(), g.Larger().words.c_str());
    }
}
// the pictures of a film the store learns from: the account's cold seconds, then enough of them
struct FilmLength {
    static constexpr int kTimed = 24;   // by then a film has times: they are read when the place of a job in its ring comes round again, and the ring is shorter
    int n = 0, warm = 0; double t0 = 0;
    bool more() const { return warm < 2 * int(pm::measure::kLeastTimes) + 24; }   // twice the least: a picture another program held up is left out; some are still under way at the end
    void operator++() { if (++n == kTimed) t0 = pm::MonoMs(); warm += n > kTimed && pm::MonoMs() - t0 > pm::measure::kColdFor / 1e4; }
};

// Auto's enlarging where the plan has room for it (portable_k.h: which that is, tests/contract/live_cost.cpp), in the engine that opens: without it that one is one that never enlarged, its costs' key
// too. By hand it stays; refused by its trials it goes alone, and the engine opens; nobody says which film: it goes. A pair and a made picture take 5 ms here, 24 a second
static void TestFilmFirst(logic_test::Counts& lt_counts_)
{
    Config plain; plain.width = 1280; plain.height = 720; Engine alone, e; std::string err; CHECK(MakeEngine(alone, plain, err)); const DeviceInfo& on = alone.Device(); const std::string key = KeyOf(on, alone.Cfg()).at.level;
    Costs().Give(KeyOf(on, plain), { 5, 5, true });
    pm::PortableFacts f; f.fps = 24; f.displayHz = 48; f.height = 720; f.vrr = 1; f.gpu = true; f.showMs = 0; const pm::PortableAsk film{ f, "", pm::kRouteVsPortable };
    const struct { double ms; bool byAuto, film, refused, enlarged; double left; const char *words, *leaves; } rows[] = { { 5, true, true, false, true, 0, "", "" }, { 20, true, true, false, false, 12.7, "enlarging left out: ", "12.7 ms for each of 2" },
        { 20, false, true, false, true, 0, "", "" }, { 40, false, true, false, true, 35.4, "enlarging stays as you set it, expect dropped frames: ", "35.4 ms" }, { 5, true, false, false, false, 0, "enlarging left out: nobody says which film it is for", "" },
        { 40, false, false, false, true, 0, "", "" }, { 0, true, true, true, false, 0, "enlarging left out: this card made no enlarged picture", "" }, { 0, false, true, true, true, 0, "enlarging stays as you set it, expect dropped frames: this card made no enlarged picture", "" } };
    int h = 1080;
    for (const auto& r : rows) {
        Config c = plain; c.outHeight = h -= 18; c.outWidth = h * 16 / 9; c.upscaler = Upscaler::Nis; c.sharpness = 0.1f; c.byAuto = r.byAuto; if (r.film) c.film = film;   // a size of its own: a key of its own
        if (r.ms > 0) EnlargeCosts().Give(EnlargeKeyOf(on, c), { r.ms }); if (r.refused) EnlargeCosts().Refuse(EnlargeKeyOf(on, c), "it made no picture");
        const std::string words = r.words + (*r.leaves ? pm::Printed("this card needs about %.1f ms for each picture of %dx%d (measured here), this film leaves %s", r.ms, c.outWidth, c.outHeight, r.leaves) : "");
        const bool open = MakeEngine(e, c, err); const Enlarging& is = e.Larger();
        CHECK_MSG(open && e.OutHeight() == (r.enlarged ? c.outHeight : 720) && (e.Cfg().upscaler == Upscaler::Nis) == r.enlarged && is.words.rfind(words, 0) == 0 && is.words.empty() == words.empty() && (r.enlarged || KeyOf(e.Device(), e.Cfg()).at.level == key)
                  && is.takes == (r.left > 0 ? r.ms : 0) && std::abs(is.left - r.left) < 0.05, "%.0f ms, %s: %dx%d \"%s\" %s", r.ms, r.byAuto ? "Auto" : "by hand", e.OutWidth(), e.OutHeight(), is.words.c_str(), err.c_str());
        if (open && r.film && !r.refused && r.enlarged) CHECK_MSG(AskOf(e).facts.enlarge.ms == r.ms && !AskOf(e).facts.enlarge.mayGo && AskOf(e).facts.pairMs == 5, "the host's plan counts what the engine opened with");
    }
    // what a faster film had no time for says nothing of a slower one, though that one is at its limit (35.0 of 35.4 ms)
    { Config c = plain; c.outWidth = 1600; c.outHeight = 900; c.upscaler = Upscaler::Nis; c.film = film; EnlargeCosts().Give(EnlargeKeyOf(on, c), { 12.5 }); for (const double fps : { 80.0, 24.0 }) { c.film->facts.fps = fps; CHECK_MSG(MakeEngine(e, c, err) && e.OutHeight() == (fps > 24 ? 720 : 900), "a film of %.0f: %d lines, %s", fps, e.OutHeight(), e.Larger().words.c_str()); } }
    // grain removal, the user's own, takes its time first, so that enlarging goes. Where the host has no picture to give for it, it runs nowhere and takes none. Each at a size of its own:
    // what was left out for want of time comes back only with room to spare
    CHECK(pm::test::GrainFilmsOn(on.name, "vulkan", on.driver, pm::cost_file::NowMs(), plain.width, plain.height, 10));
    for (const bool cannot : { false, true }) {
        Config c = plain; const int h = cannot ? 918 : 882; c.outHeight = h; c.outWidth = h * 16 / 9; c.upscaler = Upscaler::Nis; c.film = film; c.grain.on = c.grain.allowCpu = true; c.grain.fps = 24; if (cannot) c.grain = pm::grain::Without(c.grain, "other", "no picture of the film comes here");
        EnlargeCosts().Give(EnlargeKeyOf(on, c), { 12.5 }); CHECK_MSG(MakeEngine(e, c, err) && e.OutHeight() == (cannot ? h : 720), "beside grain removal that %s: %d lines, %s; %s", cannot ? "cannot run" : "runs", e.OutHeight(), e.Larger().words.c_str(), e.GrainLine().c_str());
    }
    // a film whose pictures are enlarged and no more leaves what that takes, and nothing under a made picture's key
    Pic a = Make(304, 172, 8, 0, 0), o(608, 344, 8); const YuvView v = a.View(); const YuvOut to = o.Out(); Config c; c.width = 304; c.height = 172; c.outWidth = 608; c.outHeight = 344;   // a size no other film here has
    c.upscaler = Upscaler::Nis; c.byAuto = false;
    bool played = MakeEngine(e, c, err); const auto known = [&] { return EnlargeCosts().Have(EnlargeKeyOf(on, c)).value_or(EnlargeCost{}).ms; }; const double before = known();
    for (FilmLength i; played && i.more(); ++i) { int n = -1; uint64_t tk = 0; const int s = e.Upload(v, err); played = s >= 0 && e.Real(s, n, tk, err) && e.Wait(tk, err); if (played) e.Read(n, to); e.ReleaseSlot(s); }
    CHECK_MSG(played && before == 0 && known() == 0 && MakeEngine(e, c, err) && known() > 0 && known() < 500 && !Costs().Have(KeyOf(on, c)) && !Costs().Have(KeyOf(on, Plain(c))), "an enlarged film at x1: %.3f ms %s", known(), err.c_str());
    // what the estimates say beside what enlarging takes, and how long its trials do (printed, decides nothing)
    if (on.cpu) return;
    for (const int w : { 1920, 1280 }) for (const int bits : { 8, 10 }) for (const Travel& way : kTravels) {
        Config p; p.width = w; p.height = w * 9 / 16; p.bits = bits; way.To(p); Config q = p; q.outWidth = 3840; q.outHeight = 2160; q.upscaler = Upscaler::Nis; q.sharpness = 0.1f; q.byAuto = false; q.sourceSlots = q.outSlots = 1;
        const double t0 = pm::MonoMs(); Engine one, two; if (!MakeEngine(two, q, err)) continue;
        const double first = CostsOf(two.Device(), two.Cfg()).enlarge.ms; double plainMs = 0, known = first; const auto is = CalibrateEnlarging(two, &err); const double took = pm::MonoMs() - t0;
        if (bits == 8 && !way.deviceReadback && !way.semiPlanar && MakeEngine(one, p, err)) { if (const auto made = Measure(one)) plainMs = made->genMs; known = CostsOf(two.Device(), two.Cfg()).enlarge.ms; }
        std::printf("  enlarging %d to 3840, %d bit%s%s, %s: %.2f ms estimated, %.2f by this card's plain pictures (%.2f), %.2f measured; the trial %.0f ms\n", w, bits, way.deviceReadback ? ", on the card" : "", way.semiPlanar ? ", interleaved" : "", UpscalerName(two.Cfg().upscaler), first, known, plainMs, is ? is->ms : 0.0, took);
    }
}
// two steps in one engine = the same two steps in two engines, to the last of 16 bits
static void TestSteps(logic_test::Counts& lt_counts_, Upscaler u)
{
    const pm::Extent in{ 320, 180 }, out{ 960, 540 }, via = pm::Between(in, out); std::string err;
    const auto up = [&](Pic from, pm::Extent to, bool two, Pic& o) {
        Config c; c.width = from.w; c.height = from.h; c.bits = 16; c.outWidth = int(to.w); c.outHeight = int(to.h); c.upscaler = u; c.byAuto = false; c.twoSteps = two; Engine e; int n = -1; uint64_t t = 0;
        const int s = MakeEngine(e, c, err) ? e.Upload(from.View(), err) : -1; o = Pic(int(to.w), int(to.h), 16); const YuvOut to16 = o.Out();
        if (s < 0 || !e.Real(s, n, t, err) || !e.Wait(t, err)) return false;
        e.Read(n, to16); o.FromBytes(); return true; };
    const Pic small = Make(int(in.w), int(in.h), 16, 0, 0); Pic both, first, second, once;
    const bool ok = up(small, out, true, both) && up(small, via, false, first) && up(first, out, false, second) && (u == Upscaler::Nis || up(small, out, false, once));   // NIS cannot in one
    CHECK_MSG(ok && both.p[0] == second.p[0] && both.p[0] != once.p[0], "two steps of %s, %ux%u: %s %s", UpscalerName(u), via.w, via.h, ok ? "other pictures than the two alone" : "", err.c_str());
}

// an enlarged picture with U and V in one plane (NV12, P010) holds the same samples as the one in three
static void TestInterleaved(logic_test::Counts& lt_counts_, int bits)
{
    constexpr int kW = 640, kH = 360; Pic a = Make(kW / 2, kH / 2, bits, 0, 0), three(kW, kH, bits); const YuvOut to3 = three.Out(); const int bps = bits > 8 ? 2 : 1; std::vector<uint8_t> y(size_t(kW * kH * bps)), uv(y.size() / 2); std::string err; bool ok = true;
    for (int i = 0; i < a.PW(1) * a.PH(1); ++i) a.p[1][size_t(i)] = uint16_t((i * 7) % (1 << bits)), a.p[2][size_t(i)] = uint16_t((i * 13 + 5) % (1 << bits));
    YuvOut to2; to2.data[0] = y.data(); to2.stride[0] = to2.stride[1] = kW * bps; to2.data[1] = uv.data();
    for (const bool one : { false, true }) {
        Config c; c.width = a.w; c.height = a.h; c.bits = bits; c.outWidth = kW; c.outHeight = kH; c.upscaler = Upscaler::Nis; c.byAuto = false; c.semiPlanarOut = one; c.msbOut = one && bits > 8;
        Engine e; int n = -1; uint64_t tk = 0; const int s = MakeEngine(e, c, err) ? e.Upload(a.View(), err) : -1; ok = ok && s >= 0 && e.Real(s, n, tk, err) && e.Wait(tk, err); if (ok) e.Read(n, one ? to2 : to3);
    }
    three.FromBytes(); size_t other = 0; const int up = bits > 8 ? 16 - bits : 0;
    const auto at = [&](const std::vector<uint8_t>& from, size_t i) { return bps == 1 ? int(from[i]) : (from[2 * i] | from[2 * i + 1] << 8) >> up; };
    for (size_t i = 0; ok && i < size_t(kW * kH); ++i) other += at(y, i) != three.p[0][i];
    for (size_t i = 0; ok && i < size_t(kW * kH / 4); ++i) other += (at(uv, 2 * i) != three.p[1][i]) + (at(uv, 2 * i + 1) != three.p[2][i]);
    CHECK_MSG(ok && !other, "enlarged and interleaved, %d bit: %zu samples differ %s", bits, other, err.c_str());
}

static void TestOpticalFlow(logic_test::Counts& lt_counts_)
{
    Config c; c.width = 480; c.height = 272; c.bits = 8; c.quality = 2; c.blockMatcherOnly = false;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "configure: %s", err.c_str()); return; }
    if (!e.OpticalFlowActive()) { std::printf("  optical flow: skipped, VK_NV_optical_flow not on this device\n"); return; }
    Pic a = Make(480, 272, 8, 0, 0), b = Make(480, 272, 8, 6.5, 2.0);
    const int sa = e.Upload(a.View(), err), sb = e.Upload(b.View(), err);
    PairStats st;
    const int p = e.Estimate(sa, sb, -1, st, err);
    veyra::portable::MotionField f, k;
    CHECK_MSG(p >= 0 && e.ReadFields(p, f, k, err), "optical flow: %s", err.c_str());
    size_t good = 0;
    for (size_t i = 0; i < f.vx.size(); ++i) good += std::hypot(f.vx[i] - 6.5, f.vy[i] - 2.0) <= 1.0 ? 1 : 0;
    std::printf("  optical flow: %.0f %% of blocks within 1 px, %.1f ms\n", 100.0 * double(good) / double(f.vx.size()), st.ms);
    CHECK_MSG(double(good) >= 0.8 * double(f.vx.size()), "optical-flow field");
}

// The pictures made behind a break are the film's alone, however many pairs ran before it: the flow's sessions take turns, and each keeps vectors of its own. The film: a pattern
// that repeats, noise of its own in every picture and a fast disc, so many vectors match nearly as well and a hint left over tips the search
static void TestBreak(logic_test::Counts& lt_counts_, pm::PortableMotion motion)
{
    constexpr int kW = 640, kH = 480, kBehind = 4;
    const auto draw = [](int n) {
        Pic p(kW, kH, 8); const double sx = n < 0 ? -9 : 7, sy = n < 0 ? 6 : 1.5, cx = 320 + 150 * std::cos(n * 0.5), cy = 240 + 150 * std::sin(n * 0.5);
        for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) {
            uint32_t h = uint32_t(x / 2) * 73856093u ^ uint32_t(y / 2) * 19349663u ^ uint32_t(n) * 83492791u; h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
            const double v = 128 + 40 * std::sin((x - sx * n) * 0.39) * std::sin((y - sy * n) * 0.31) + double(h % 21) - 10;
            p.At(0, x, y) = uint16_t(std::hypot(x - cx, y - cy) < 70 ? 230 - v / 3 : v); }
        return p; };
    Config c; c.width = kW; c.height = kH; ApplySettings(c, 1, motion, -1, {}); std::vector<std::vector<uint8_t>> first;
    for (int before = 0; before < 4; ++before) {
        Engine e; std::string err; std::vector<std::vector<uint8_t>> made; if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "break: %s", err.c_str()); return; }
        if (motion == pm::PortableMotion::Nvof && !e.OpticalFlowActive()) { std::printf("  break: no optical flow on this device\n"); return; }
        const auto run = [&](int from, int pictures) {
            int slots[2] = { -1, -1 }, pair = -1;
            for (int i = 0; i < pictures; ++i) {
                Pic p = draw(from + i), o(kW, kH, 8); PairStats st; const int s = e.Upload(p.View(), err), now = slots[1] >= 0 && s >= 0 ? e.Estimate(slots[1], s, pair, st, err) : -1;
                if (int out = -1; now >= 0) { uint64_t t = 0; const YuvOut to = o.Out(); if (e.Generate(now, 0.5f, 0, out, t, err) && e.Wait(t, err)) { e.Read(out, to); made.push_back(o.bytes[0]); } }
                e.ReleasePair(pair); e.ReleaseSlot(slots[0]); slots[0] = slots[1]; slots[1] = s; pair = now; }
            e.ReleasePair(pair); for (const int s : slots) e.ReleaseSlot(s); };
        if (before) run(-20, before + 1);
        made.clear(); run(0, kBehind + 1);
        if (!before) first = made;
        CHECK_MSG(int(made.size()) == kBehind && made == first, "break, motion %d: %d pairs before it, %zu pictures behind it, %s %s", int(motion), before, made.size(), made == first ? "equal" : "others", err.c_str());
    }
}

// ---- HUD Lock (Config::hudLock): the engine's Vulkan passes against the rule, engine/include/pushmpc/hud_lock.h (its
// YuvView / ComposeYuv form), on the same frames. Exact: every mismatch is counted and fails.
namespace hudt {
namespace ph = pushmpc::hud;
// a value that is exactly a half -> its bits (the engine's state image holds these)
static uint16_t HalfBits(float f)
{
    uint32_t b;
    std::memcpy(&b, &f, 4);
    const uint32_t s = (b >> 16) & 0x8000u, a = b & 0x7FFFFFFFu;
    if (a >= 0x47800000u) return uint16_t(s | 0x7C00u | (a > 0x7F800000u ? 0x200u : 0u));
    if (a < 0x38800000u) { float m; std::memcpy(&m, &a, 4); return uint16_t(s | uint32_t(m * 16777216.0f)); }
    return uint16_t(s | (((a >> 23) - 112u) << 10) | ((a >> 13) & 0x3FFu));
}
// a moving textured picture (3, 0.75 px a frame) with, when logo, two still high-contrast overlays (top right, bottom left)
static Pic HudFrame(int w, int h, int bits, int f, bool logo)
{
    Pic p = Make(w, h, bits, 3.0 * f, 0.75 * f);
    if (!logo) return p;
    const int s = bits - 8;
    auto box = [&](int x0, int y0, int bw, int bh) {
        for (int y = y0; y < std::min(h, y0 + bh); ++y)
            for (int x = x0; x < std::min(w, x0 + bw); ++x) p.At(0, x, y) = uint16_t(((x / 3 + y / 4) % 2 ? 225 : 30) << s);
        for (int y = y0 / 2; y < std::min(p.PH(1), (y0 + bh) / 2); ++y)
            for (int x = x0 / 2; x < std::min(p.PW(1), (x0 + bw) / 2); ++x) { p.At(1, x, y) = uint16_t(100 << s); p.At(2, x, y) = uint16_t(170 << s); }
    };
    box(w - 100, 12, 80, 30);
    box(20, h - 40, 120, 22);
    return p;
}
static ph::YuvView<uint16_t> HudView(const Pic& p)
{
    ph::YuvView<uint16_t> v;
    v.y = p.p[0].data(); v.u = p.p[1].data(); v.v = p.p[2].data();
    v.ys = size_t(p.w); v.cs = size_t(p.PW(1)); v.bits = unsigned(p.bits); v.cx = v.cy = 1; v.limited = true;
    return v;
}
struct Mismatch { size_t state = 0, weight = 0, counts = 0, composed = 0, outside = 0, pixels = 0, samples = 0; };
// the rule's state (x, y, w as half bits) and weights against the engine's
static void CompareRule(const ph::Lock& lock, const std::vector<float>& gw, const std::vector<uint16_t>& gs, int w, int h, Mismatch& mm)
{
    std::vector<float> cw(size_t(w) * size_t(h), 0.f);
    for (const auto& e : lock.Weights()) cw[e.index] = e.weight;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const ph::State& s = lock.StateAt(x, y);
            if (HalfBits(s.x) != gs[i * 4] || HalfBits(s.y) != gs[i * 4 + 1] || HalfBits(s.w) != gs[i * 4 + 3]) ++mm.state;
            uint32_t a, b;
            std::memcpy(&a, &cw[i], 4); std::memcpy(&b, &gw[i], 4);
            if (a != b) ++mm.weight;
            ++mm.pixels;
        }
}
static bool ToPic(const std::vector<uint8_t>& y, const std::vector<uint8_t>& u, const std::vector<uint8_t>& v, Pic& p)
{
    for (size_t k = 0; k < p.p[0].size(); ++k) p.p[0][k] = y[k];
    for (size_t k = 0; k < p.p[1].size(); ++k) { p.p[1][k] = u[k]; p.p[2][k] = v[k]; }
    return true;
}
}  // namespace hudt

// the rule's golden chain on this compiler and CPU (the value the WARP run checks against PushFPS's D3D12 passes)
static void TestHudGolden(logic_test::Counts& lt_counts_)
{
    const uint64_t h = pushmpc::hud::golden::Hash();
    std::printf("  HUD Lock golden hash 0x%016llx (want 0x7b0ca81d6caf3215)\n", (unsigned long long)h);
    CHECK_MSG(h == 0x7b0ca81d6caf3215ull, "HUD Lock golden hash 0x%016llx", (unsigned long long)h);
}

// the engine's update, weight, count and compose passes against hud::Lock: every pair's state and weights, the count
// (one sample late), and the composed planes (the lock-off engine's frame through ComposeYuv) must be identical. seek: the picture no pair leads to (0: none)
static void TestHudParity(logic_test::Counts& lt_counts_, int bits, int W, int H, int N, int seek = 0)
{
    using namespace hudt;
    Config c; c.width = W; c.height = H; c.bits = bits; c.quality = 1; c.blockMatcherOnly = true; c.hudLock = ph::kOn;
    Config co = c; co.hudLock = ph::kOff;
    Engine e, eo;
    std::string err;
    if (!MakeEngine(e, c, err) || !MakeEngine(eo, co, err)) { CHECK_MSG(false, "HUD Lock parity: configure: %s", err.c_str()); return; }
    if (!e.Hud().available) { CHECK_MSG(false, "HUD Lock parity %d-bit: %s", bits, e.HudLine().c_str()); return; }
    std::vector<Pic> fr;
    for (int i = 0; i < N; ++i) fr.push_back(HudFrame(W, H, bits, i, true));
    ph::Lock lock;
    Mismatch mm;
    unsigned maxLocked = 0;
    size_t composedPx = 0;
    int sa = -1, sao = -1, pr = -1, pro = -1;
    for (int i = 0; i < N; ++i) {
        const int sb = e.Upload(fr[size_t(i)].View(), err), sbo = eo.Upload(fr[size_t(i)].View(), err);
        if (sb < 0 || sbo < 0) { CHECK_MSG(false, "HUD Lock parity: upload: %s", err.c_str()); return; }
        if (i > 0 && i == seek) { e.ReleasePair(pr); eo.ReleasePair(pro); pr = pro = -1; e.ReleaseSlot(sa); eo.ReleaseSlot(sao); }
        else if (i > 0) {
            PairStats st;
            const int p = e.Estimate(sa, sb, pr, st, err), po = eo.Estimate(sao, sbo, pro, st, err);
            if (p < 0 || po < 0) { CHECK_MSG(false, "HUD Lock parity: pair: %s", err.c_str()); return; }
            if (pr >= 0) e.ReleasePair(pr);
            if (pro >= 0) eo.ReleasePair(pro);
            pr = p; pro = po;
            Pic g(W, H, bits), go(W, H, bits);
            YuvOut o = g.Out(), oo = go.Out();
            int out = -1, outo = -1;
            uint64_t tk = 0, tko = 0;
            if (!e.Generate(p, 0.5f, 0, out, tk, err) || !e.Wait(tk, err) || !eo.Generate(po, 0.5f, 0, outo, tko, err) || !eo.Wait(tko, err)) {
                CHECK_MSG(false, "HUD Lock parity: generate: %s", err.c_str()); return;
            }
            e.Read(out, o); eo.Read(outo, oo);
            g.FromBytes(); go.FromBytes();
            // the rule on the same frames: Update(A, reset) at the start and behind the seek, then Update(B, A) per pair
            if (const Pic& first = fr[size_t(i - 1)]; i == 1 || i == seek + 1) lock.Update(HudView(first), HudView(first), W, H, true);
            lock.Update(HudView(fr[size_t(i)]), HudView(fr[size_t(i - 1)]), W, H, false);
            std::vector<float> gw;
            std::vector<uint16_t> gs;
            if (!e.HudRead(gw, gs, err)) { CHECK_MSG(false, "HUD Lock parity: read: %s", err.c_str()); return; }
            CompareRule(lock, gw, gs, W, H, mm);
            const HudStats hs = e.Hud();
            if (hs.locked != lock.LockedPixels() || hs.moving != lock.MovingPixels() || hs.samples != lock.CountSamples()) {
                if (mm.counts < 4) std::printf("  HUD count pair %d: engine locked %u moving %u samples %llu, rule %u %u %llu\n", i, hs.locked, hs.moving,
                                               (unsigned long long)hs.samples, lock.LockedPixels(), lock.MovingPixels(), (unsigned long long)lock.CountSamples());
                ++mm.counts;
            }
            maxLocked = std::max(maxLocked, lock.LockedPixels());
            // the composed frame: the lock-off engine's generated frame through the rule's ComposeYuv from A
            Pic want = go;
            const Pic& a = fr[size_t(i - 1)];
            lock.ComposeYuv<uint16_t>(want.p[0].data(), want.p[1].data(), want.p[2].data(), size_t(W), size_t(want.PW(1)),
                                      a.p[0].data(), a.p[1].data(), a.p[2].data(), size_t(W), size_t(a.PW(1)), 1, 1);
            for (int pl = 0; pl < 3; ++pl)
                for (size_t q = 0; q < want.p[pl].size(); ++q) {
                    if (want.p[pl][q] != go.p[pl][q]) ++composedPx;
                    if (g.p[pl][q] != want.p[pl][q]) { ++mm.composed; if (want.p[pl][q] == go.p[pl][q]) ++mm.outside; }
                }
            ++mm.samples;
            e.ReleaseSlot(sa); eo.ReleaseSlot(sao);
        }
        sa = sb; sao = sbo;
    }
    const HudStats hs = e.Hud();
    std::printf("  HUD Lock parity %d-bit %dx%d, %d frames: mismatches state %zu, weight %zu of %zu pixel-pairs; counts %zu of %zu pairs; composed samples %zu "
                "(%zu where the rule leaves the frame as generated); %zu samples composed by the rule; locked max %u px; engine: %llu updates, %llu composed, %llu stale\n",
                bits, W, H, N, mm.state, mm.weight, mm.pixels, mm.counts, mm.samples, mm.composed, mm.outside, composedPx, maxLocked,
                (unsigned long long)hs.updates, (unsigned long long)hs.composed, (unsigned long long)hs.stale);
    CHECK_MSG(mm.state == 0 && mm.weight == 0, "HUD Lock parity %d-bit: state %zu, weight %zu mismatches", bits, mm.state, mm.weight);
    CHECK_MSG(mm.counts == 0, "HUD Lock parity %d-bit: count mismatches on %zu pairs", bits, mm.counts);
    CHECK_MSG(mm.composed == 0, "HUD Lock parity %d-bit: %zu composed samples differ (%zu outside the rule's)", bits, mm.composed, mm.outside);
    CHECK_MSG(maxLocked > 500 && composedPx > 0, "HUD Lock parity %d-bit: the overlays were locked (max %u px, %zu samples composed)", bits, maxLocked, composedPx);
    CHECK_MSG(hs.stale == 0 && hs.composed == uint64_t(N - 1 - (seek > 0)), "HUD Lock parity %d-bit: %llu stale, %llu composed", bits, (unsigned long long)hs.stale, (unsigned long long)hs.composed);
}

// "Areas left alone" on the GPU (support/areas_golden.h): against the engine without them and without the lock, with the lock's own weights where it runs
// runs: the lock's setting and the list; all of one size and depth share the pictures without either, made once
struct AreasRun { int hud; const char* list; };
static void TestAreas(logic_test::Counts& lt_counts_, int bits, int W, int H, const std::vector<AreasRun>& runs, Upscaler up = Upscaler::None)
{
    using namespace hudt;
    constexpr int kLesson = 38, kPairs = 2; constexpr std::array kModes{ 0, 2 };   // the lock is half way there then, so an area has weak pixels to win over; a made picture, and a cut's later half: the picture after it
    Config plain; plain.width = W; plain.height = H; plain.bits = bits; plain.quality = 1; plain.blockMatcherOnly = true; plain.hudLock = ph::kOff;
    if (up != Upscaler::None) { plain.outWidth = 2 * W; plain.outHeight = 2 * H; plain.upscaler = up; plain.byAuto = false; }
    std::vector<Pic> film; for (int i = 0; i < kLesson + kPairs; ++i) film.push_back(HudFrame(W, H, bits, i, true));
    std::string err; const auto made = [&](Engine& g, int pair, int slot, int mode, Pic& o) {
        o = Pic(g.OutWidth(), g.OutHeight(), bits); int out = -1; uint64_t tk = 0; const YuvOut to = o.Out();
        if (!(slot >= 0 ? g.Real(slot, out, tk, err) : g.Generate(pair, 0.5f, mode, out, tk, err)) || !g.Wait(tk, err)) return false;
        g.Read(out, to); o.FromBytes(); return true; };
    // the film from picture `from` on; look(pair of the last ones, its number, the slot before it)
    const auto play = [&](Engine& e, int from, const auto& look) {
        int s[2] = { -1, -1 };
        for (int i = from; i < int(film.size()); ++i) {
            if (s[1] = e.Upload(film[size_t(i)].View(), err); s[1] < 0) return false;
            if (i > from) { PairStats st; const int p = e.Estimate(s[0], s[1], -1, st, err); if (p < 0 || (i >= kLesson && !look(p, size_t(i - kLesson), s[0]))) return false; e.ReleasePair(p); e.ReleaseSlot(s[0]); }
            s[0] = s[1]; }
        return true; };
    Pic raw[kPairs][kModes.size()], real[kPairs]; Engine without;
    if (!MakeEngine(without, plain, err) || !play(without, kLesson - 1, [&](int p, size_t n, int slot) { return made(without, p, -1, kModes[0], raw[n][0]) && made(without, p, -1, kModes[1], raw[n][1]) && made(without, -1, slot, 0, real[n]); })) { CHECK_MSG(false, "areas: without: %s", err.c_str()); return; }
    for (const auto& [hud, list] : runs) {
        const pm::areas::List boxes = pm::areas::Read(list).value_or(pm::areas::List{}); Config c = plain; c.hudLock = hud; c.areas = { boxes };
        Engine e; areas_golden::Diff d; size_t weak = 0; const bool learns = hud != ph::kOff;
        const bool ok = MakeEngine(e, c, err) && play(e, learns ? 0 : kLesson - 1, [&](int p, size_t n, int) {
            for (size_t m = 0; m < kModes.size(); ++m) { Pic g; std::vector<float> lock; std::vector<uint16_t> state;
                if (!made(e, p, -1, kModes[m], g) || (e.Hud().state == 1 && !e.HudRead(lock, state, err))) return false;
                for (const float k : lock) weak += k > 0 && k < 1;
                d.Add(g.p, raw[n][m].p, real[n].p, g.w, g.h, boxes, lock.empty() ? nullptr : lock.data()); }
            return true; });
        const uint64_t composed = e.Hud().composed;
        CHECK_MSG(ok && d.Good() && (learns ? composed > 0 && weak > 0 : composed == 0), "areas \"%s\" %d-bit %dx%d, lock %d, %s: %s; the lock composed %llu; %s", list, bits, W, H, hud, UpscalerName(up), d.Say().c_str(), (unsigned long long)composed, err.c_str());
    }
}

// off and Auto on the null scene (pushmpc/hud_scene.h: no overlay, a pan): every generated frame bit-identical to the lock
// off, Auto ends counting without composing (state 4); and Off runs no lock at all
static void TestHudNull(logic_test::Counts& lt_counts_)
{
    using namespace hudt;
    const int W = 448, H = 256, N = 90;
    pushmpc::hud::scene::HudScene sc;
    sc.set("null"); sc.W = W; sc.H = H;
    std::vector<Pic> fr;
    std::vector<uint8_t> rgb, y, u, v;
    for (int i = 0; i < N; ++i) { sc.rgb(double(i), rgb); pushmpc::hud::scene::RgbToI420(rgb, W, H, y, u, v); Pic p(W, H, 8); ToPic(y, u, v, p); fr.push_back(p); }
    Config c; c.width = W; c.height = H; c.bits = 8; c.quality = 1; c.blockMatcherOnly = true; c.hudLock = ph::kAuto;
    Config co = c; co.hudLock = ph::kOff;
    Engine e, eo;
    std::string err;
    if (!MakeEngine(e, c, err) || !MakeEngine(eo, co, err)) { CHECK_MSG(false, "HUD Lock null: configure: %s", err.c_str()); return; }
    CHECK_MSG(eo.Hud().state == 0 && !eo.Hud().available, "HUD Lock off: state %u", eo.Hud().state);
    size_t differ = 0, frames = 0;
    int sa = -1, sao = -1, pr = -1, pro = -1;
    for (int i = 0; i < N; ++i) {
        const int sb = e.Upload(fr[size_t(i)].View(), err), sbo = eo.Upload(fr[size_t(i)].View(), err);
        if (sb < 0 || sbo < 0) { CHECK_MSG(false, "HUD Lock null: upload: %s", err.c_str()); return; }
        if (i > 0) {
            PairStats st;
            const int p = e.Estimate(sa, sb, pr, st, err), po = eo.Estimate(sao, sbo, pro, st, err);
            if (p < 0 || po < 0) { CHECK_MSG(false, "HUD Lock null: pair: %s", err.c_str()); return; }
            if (pr >= 0) e.ReleasePair(pr);
            if (pro >= 0) eo.ReleasePair(pro);
            pr = p; pro = po;
            for (float t : { 0.5f }) {
                Pic g(W, H, 8), go(W, H, 8);
                YuvOut o = g.Out(), oo = go.Out();
                int out = -1, outo = -1;
                uint64_t tk = 0, tko = 0;
                if (!e.Generate(p, t, 0, out, tk, err) || !e.Wait(tk, err) || !eo.Generate(po, t, 0, outo, tko, err) || !eo.Wait(tko, err)) {
                    CHECK_MSG(false, "HUD Lock null: generate: %s", err.c_str()); return;
                }
                e.Read(out, o); eo.Read(outo, oo);
                for (int pl = 0; pl < 3; ++pl) differ += g.bytes[pl] == go.bytes[pl] ? 0 : 1;
                ++frames;
            }
            e.ReleaseSlot(sa); eo.ReleaseSlot(sao);
        }
        sa = sb; sao = sbo;
    }
    const HudStats hs = e.Hud();
    std::printf("  HUD Lock null scene, Auto: %zu of %zu generated frames differ from the lock off; state %u, locked max %u, moving %u, %llu updates\n", differ, frames,
                hs.state, hs.maxLocked, hs.moving, (unsigned long long)hs.updates);
    CHECK_MSG(differ == 0, "HUD Lock Auto on the null scene: %zu planes differ from the lock off", differ);
    CHECK_MSG(hs.available && hs.state == 4 && hs.updates > 0, "HUD Lock Auto on the null scene: state %u (want 4), %llu updates", hs.state, (unsigned long long)hs.updates);
}

// through GpuBackend with Dedup (on twos, lookahead): pairs are estimated ahead of their outputs; every generated frame
// must be composed with its own pair's state (stale 0), and the rule fed the distinct frames in order ends where the
// engine ends
static void TestHudBackend(logic_test::Counts& lt_counts_)
{
    using namespace hudt;
    const int W = 320, H = 192, K = 2, N = 140;
    Harness hs;
    for (int i = 0; i < N; ++i) hs.src.push_back(HudFrame(W, H, 8, 2 * (i / 2), true));   // each drawing twice
    Config c; c.width = W; c.height = H; c.bits = 8; c.hudLock = ph::kOn;
    std::string err;
    if (!hs.Init(K, true, false, c, err)) { CHECK_MSG(false, "HUD Lock backend: init: %s", err.c_str()); return; }
    for (int64_t n = 0; n < int64_t(N - 4) * K; ++n) {
        Pic o; int kind = 0;
        if (!hs.Get(n, o, kind, err)) { CHECK_MSG(false, "HUD Lock backend: frame %lld: %s", (long long)n, err.c_str()); return; }
    }
    if (!hs.be.Flush(err)) { CHECK_MSG(false, "HUD Lock backend: flush: %s", err.c_str()); return; }
    const HudStats st = hs.be.engine.Hud();
    // the rule on the distinct frames (every other source frame), as many as the engine learned (its first update is the
    // reset of the first frame)
    ph::Lock lock;
    const int learned = int(st.updates);
    for (int k = 0; k < learned; ++k) {
        if (k == 0) lock.Update(HudView(hs.src[0]), HudView(hs.src[0]), W, H, true);
        else lock.Update(HudView(hs.src[size_t(2 * k)]), HudView(hs.src[size_t(2 * (k - 1))]), W, H, false);
    }
    std::vector<float> gw;
    std::vector<uint16_t> gs;
    Mismatch mm;
    if (!hs.be.engine.HudRead(gw, gs, err)) { CHECK_MSG(false, "HUD Lock backend: read: %s", err.c_str()); return; }
    CompareRule(lock, gw, gs, W, H, mm);
    std::printf("  HUD Lock through the backend (Dedup, x%d): %llu updates, %llu composed, %llu stale, %llu duplicates; final state %zu / weight %zu mismatches; "
                "locked %u (rule %u)\n", K, (unsigned long long)st.updates, (unsigned long long)st.composed, (unsigned long long)st.stale,
                (unsigned long long)hs.be.stats.duplicates, mm.state, mm.weight, st.locked, lock.LockedPixels());
    CHECK_MSG(st.stale == 0 && st.composed > 0, "HUD Lock backend: %llu generated frames composed with another pair's state (%llu composed)", (unsigned long long)st.stale, (unsigned long long)st.composed);
    CHECK_MSG(learned > 50 && mm.state == 0 && mm.weight == 0, "HUD Lock backend: %d learned, state %zu / weight %zu mismatches against the rule", learned, mm.state, mm.weight);
    CHECK_MSG(st.locked == lock.LockedPixels() && st.moving == lock.MovingPixels(), "HUD Lock backend: count %u / %u, rule %u / %u", st.locked, st.moving, lock.LockedPixels(), lock.MovingPixels());
}

// the seed's trial during an open stream: the stream holds every slot of its budget and an output; the trial runs in the
// engine's reserve: it measures, and the stream's slots and output stay (counts, the last slot's pixels); a trial whose
// Wait fails frees its reserve (the next trial measures), and one that found no time says so
struct WaitFails : Engine {
    mutable int fails = 0; bool timeless = false;
    GpuCalibration TrialCost(std::string& err) { const GpuCalibration c = Engine::TrialCost(err); return timeless ? GpuCalibration{} : c; }
    bool Wait(uint64_t t, std::string& err) const { const bool ok = Engine::Wait(t, err); if (fails <= 0) return ok; --fails; err = "planted Wait failure"; return false; }
};
static void TestTrialReserve(logic_test::Counts& lt_counts_)
{
    Config c; c.width = 320; c.height = 180; c.bits = 8; c.sourceSlots = 4; c.outSlots = 2;
    c.deviceReadback = true;   // ReadRect copies out of source slots (as the mpv route, which seeds during a stream, configures)
    {   // without Config::deviceReadback the slots have no copy-out use: ReadRect refuses with that reason and copies nothing
        Config n = c; n.deviceReadback = false; Engine ne; std::string e2; std::vector<uint8_t> pn[3];
        const bool made = MakeEngine(ne, n, e2), read = made && ne.ReadRect(0, 0, 0, n.width, n.height, pn, e2);
        CHECK_MSG(made && !read && e2.find("deviceReadback") != std::string::npos && pn[0].empty(), "trial: ReadRect refusal without deviceReadback (%s)", e2.c_str());
    }
    WaitFails e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "trial: engine: %s", err.c_str()); return; }
    std::vector<uint8_t> pl[3];
    YuvView v; v.width = c.width; v.height = c.height; v.bits = c.bits;
    for (int i = 0; i < 3; ++i) {
        const int w = i ? c.width / 2 : c.width, h = i ? c.height / 2 : c.height;
        pl[i].resize(size_t(w) * size_t(h));
        for (size_t k = 0; k < pl[i].size(); ++k) pl[i][k] = uint8_t(k * 7 + size_t(i) * 50);
        v.data[i] = pl[i].data(); v.stride[i] = w;
    }
    std::vector<int> held;
    for (int s; (s = e.Upload(v, err)) >= 0;) held.push_back(s);
    err.clear();
    PairStats ps;
    const int p = held.size() >= 2 ? e.Estimate(held[0], held[1], -1, ps, err) : -1;
    int out = -1; uint64_t ticket = 0;
    const bool gen = p >= 0 && e.Generate(p, 0.5f, 0, out, ticket, err) && e.Wait(ticket, err);
    std::vector<uint8_t> before[3], after[3];
    const bool rb = !held.empty() && e.ReadRect(held.back(), 0, 0, c.width, c.height, before, err);
    const int slots0 = e.FreeSlots(), outs0 = e.FreeOuts();
    auto hud = [&e](std::vector<float>& w, std::vector<uint16_t>& s) {   // the stream's HUD Lock: counters, gate, weight and state bytes
        std::string x; const HudStats h = e.Hud(); const bool r = e.HudRead(w, s, x);
        return std::make_tuple(r && h.available, h.state, h.locked, h.moving, h.samples, h.updates, h.composed, h.stale);
    };
    std::vector<float> w0, w1; std::vector<uint16_t> s0, s1;
    const auto h0 = hud(w0, s0);
    std::string why;
    const GpuCalibration cal = CalibrateGpu(e, &why);
    const auto h1 = hud(w1, s1);
    CHECK_MSG(std::get<0>(h0) && std::get<5>(h0) > 0 && h1 == h0 && w1 == w0 && s1 == s0, "trial: the stream's HUD state stays (updates %llu -> %llu, state bytes %s)",
          (unsigned long long)std::get<5>(h0), (unsigned long long)std::get<5>(h1), s1 == s0 && w1 == w0 ? "equal" : "differ");
    const bool ra = rb && e.ReadRect(held.back(), 0, 0, c.width, c.height, after, err);
    const bool same = ra && before[0] == after[0] && before[1] == after[1] && before[2] == after[2];
    CHECK_MSG(gen && slots0 == 0 && cal.ok && e.FreeSlots() == slots0 && e.FreeOuts() == outs0 && same,
          "trial: an open stream's slots stay (%zu held, trial %s, free slots %d -> %d, outs %d -> %d, pixels %s) %s", held.size(), cal.ok ? "ok" : "failed",
          slots0, e.FreeSlots(), outs0, e.FreeOuts(), same ? "equal" : "differ", (err + why).c_str());
    e.fails = 1;
    const bool failed = !CalibrateGpu(e).ok, next = CalibrateGpu(e).ok;
    CHECK_MSG(failed && next, "trial: a failed Wait frees its output (planted failure %s, next trial %s)", failed ? "failed" : "ok", next ? "ok" : "failed");
    e.timeless = true; why.clear();
    CHECK_MSG(!CalibrateGpu(e, &why).ok && why.find("no time was measured") != why.npos, "trial: one that measured no time says so: '%s'", why.c_str());
    e.timeless = false;
    // HUD Lock's passes are in the seed, with the user's setting as every GPU route puts it into Config (ApplySettings):
    // inside the trial's Generate (after the learn step) its HUD state runs in the setting's mode, with updates unless Off
    // (a Synthesizer, the engine's own interface, reads it there)
    struct Probe : Synthesizer {
        const Engine* e = nullptr; uint64_t updates = 0; int mode = -1;
        const char* Name() const override { return "probe"; }
        bool Record(VkCommandBuffer, const PairGpu&, float, const SynthTarget&, std::string&) override { updates = std::max(updates, e->Hud().updates); mode = e->Hud().mode; return true; }
    };
    uint64_t upd[3] = {}; int mode[3] = { -1, -1, -1 };   // [0] off, [1] Auto, [2] on
    bool semi = true;   // with Kodi's output, NV12 and P010: the trial once read it back into a buffer of the planar size
    for (int tri : { 0, -1, 1 }) {   // the setting: 0 off, -1 Auto, 1 on
        const int i = tri < 0 ? 1 : tri * 2;
        Engine he;
        Config hc = c;
        ApplySettings(hc, -1, "blocks", tri, {});
        auto probe = std::make_shared<Probe>();
        probe->e = &he;
        if (MakeEngine(he, hc, err)) { he.SetSynthesizer(probe); CalibrateGpu(he); }
        Engine se; Config sc = hc; sc.semiPlanarOut = sc.msbOut = true; sc.bits = tri ? 10 : 8;
        semi = semi && MakeEngine(se, sc, err) && CalibrateGpu(se, &err).ok;
        upd[i] = probe->updates; mode[i] = probe->mode;
    }
    CHECK_MSG(semi, "trial: with NV12 and P010 output: %s", err.c_str());
    CHECK_MSG(upd[0] == 0 && upd[1] > 0 && mode[1] == pushmpc::hud::kAuto && upd[2] > 0 && mode[2] == pushmpc::hud::kOn,
          "trial: HUD Lock's passes are in the seed (inside the trial: off %llu updates, Auto %llu mode %d, on %llu mode %d)",
          (unsigned long long)upd[0], (unsigned long long)upd[1], mode[1], (unsigned long long)upd[2], mode[2]);
    // the routes without a motion setting (Kodi, VLC) take it from their route's data, an option over it; the row's words in any case
    Config kc = c, vc = c, ac = c;
    const auto nvof = [](const char* n) { return std::string(std::string(n) == "motion" ? "nvof" : ""); };
    ApplySettings(kc, -1, pm::stored::OfRoute(pm::kRouteKodiPortable, nvof).portableMotion, -1, {});
    ApplySettings(vc, -1, pm::stored::OfRoute(pm::kRouteVlcPortable, nvof).portableMotion, -1, {});
    ApplySettings(ac, -1, "Auto", -1, {});
    CHECK_MSG(!kc.nvofHybrid && !kc.blockMatcherOnly && !vc.nvofHybrid && !vc.blockMatcherOnly && ac.nvofHybrid, "motion from the route data (Kodi %d%d, VLC %d%d, Auto %d)",
          kc.nvofHybrid, kc.blockMatcherOnly, vc.nvofHybrid, vc.blockMatcherOnly, ac.nvofHybrid);
}

// the engine's own pictures correct a trial's figure (1 s a step), with and without the optical flow's extra jobs: not while the film plays, at its end
static void TestLiveCost(logic_test::Counts& lt_counts_)
{
    for (const bool blocks : { true, false }) {
        Config c; c.width = 320; c.height = 180; c.blockMatcherOnly = blocks; c.nvofHybrid = !blocks;
        Pic a = Make(c.width, c.height, 8, 0, 0), b = Make(c.width, c.height, 8, 3, 1), out(c.width, c.height, 8);
        const YuvView views[] = { b.View(), a.View() }; const YuvOut to = out.Out();
        Engine e; std::string err;
        if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "live cost: engine: %s", err.c_str()); return; }
        const char* by = e.OpticalFlowActive() ? "optical flow" : "block matcher";
        if (!blocks && !e.OpticalFlowActive()) return;   // this card has none: it would be the first film again
        const auto stored = [&] { return Costs().Have(KeyOf(e.Device(), e.Cfg())).value_or(GpuCalibration{}); };
        const pm::PortableCosts first = PlanCosts(e);   // an open with nothing measured: an estimate (a software device: nothing known), and no work on the card
        CHECK_MSG(first.guess && first.pairMs > 0 && e.Times().pairs == 0 && (first.pairMs >= pm::PortableCosts::kNeverFits) == e.Device().cpu, "an open tries nothing (%s): %.1f + %.1f ms, %llu pairs made", by, first.pairMs, first.genMs, (unsigned long long)e.Times().pairs);
        Costs().Try(KeyOf(e.Device(), e.Cfg()), [] { return std::optional(GpuCalibration{ 1000, 1000, true }); });
        const bool planted = stored().meMs == 1000;
        int at = e.Upload(views[1], err); bool played = at >= 0;
        for (FilmLength i; played && i.more(); ++i) {
            const int next = e.Upload(views[i.n % 2], err);
            DedupStats ds; PairStats ps; int pic = -1; uint64_t ticket = 0;
            const int pair = next >= 0 && e.Duplicate(at, next, ds, err) ? e.Estimate(at, next, -1, ps, err) : -1;
            played = pair >= 0 && e.Generate(pair, 0.5f, 0, pic, ticket, err) && e.Wait(ticket, err);
            if (played) e.Read(pic, to);
            e.ReleasePair(pair); e.ReleaseSlot(at); at = next;
        }
        const GpuCalibration inside = stored();
        Config more = c; more.outSlots += 6;   // another slot count is the same cost
        const bool again = MakeEngine(e, more, err); const GpuCalibration after = stored(), trial = CalibrateGpu(e, &err);
        CHECK_MSG(planted && played && again && trial.ok && inside.meMs == 1000 && inside.genMs == 1000 && after.ok && after.meMs > 0 && after.meMs < 500 && after.genMs > 0 && after.genMs < 500,
                  "live cost (%s): a planted 1000 ms a step, %.0f while the film plays, then a source frame %.3f ms, an output %.3f ms; a trial on the engine set up again: %s %s", by, inside.meMs, after.meMs, after.genMs, trial.ok ? "ok" : "failed", err.c_str());
        std::printf("  live cost (%s): film %.3f + %.3f ms, trial %.3f + %.3f ms (printed, decides nothing)\n", by, after.meMs, after.genMs, trial.meMs, trial.genMs);
    }
}

// a card that was refused (three trials made no picture; one alone refuses nothing): the next set-up at that size is refused with the reason, so a player takes the way it has for a card that does not set up
static void TestTrialFailed(logic_test::Counts& lt_counts_)
{
    Config c; c.width = 352; c.height = 198; c.mergeSpread = 0.123f;   // a key of its own: a setting no picture uses without Config::merge
    Engine e, next, small; std::string err, why, none;
    if (!MakeEngine(e, c, err)) { CHECK_MSG(false, "a failed trial: engine: %s", err.c_str()); return; }
    (void)Costs().Try(KeyOf(e.Device(), e.Cfg()), [] { return std::optional<GpuCalibration>(); });
    { Engine again; CHECK_MSG(MakeEngine(again, c, none), "one failed trial: set up again: %s", none.c_str()); }
    Costs().Refuse(KeyOf(e.Device(), e.Cfg()), "it made no picture");
    const bool refused = !MakeEngine(next, c, why) && why.find("made no picture") != std::string::npos;
    c.width = 320; c.height = 180;
    CHECK_MSG(refused && MakeEngine(small, c, none), "a failed trial: set up again: %s (%s); a smaller size: %s", refused ? "refused" : "taken", why.c_str(), none.empty() ? "taken" : none.c_str());
}

// one film, one output in flight while the next pair is made, recMs of the processor's work in each output's recording: its cost.
// trial: one on the same engine, as warm as the film left it. // key: a setting no picture uses without Config::merge, so every film has a cost of its own
static GpuCalibration FilmCost(Config c, float key, double recMs, const YuvView (&views)[2], const YuvOut& to, GpuCalibration& trial, std::string& err)
{
    c.mergeSpread = key;
    Engine e;
    if (!MakeEngine(e, c, err)) return {};
    const pm::measure::EngineKey at = KeyOf(e.Device(), e.Cfg());
    int slot = e.Upload(views[1], err), before = -1; uint64_t due = 0; bool ok = slot >= 0;
    for (FilmLength i; ok && i.more(); ++i) {
        const int next = e.Upload(views[i.n % 2], err);
        DedupStats ds; PairStats ps; int pic = -1; uint64_t ticket = 0;
        const int pair = next >= 0 && e.Duplicate(slot, next, ds, err) ? e.Estimate(slot, next, -1, ps, err) : -1;
        ok = pair >= 0 && e.GenerateWith(pair, 0.5f, 0, [&](VkCommandBuffer, const Engine::PackedDesc&, std::string&) { for (const double t0 = pm::MonoMs(); pm::MonoMs() - t0 < recMs;) {} return true; }, pic, ticket, err);
        if (ok && before >= 0) { ok = e.Wait(due, err); e.Read(before, to); }
        e.ReleasePair(pair); e.ReleaseSlot(slot); slot = next; before = pic; due = ticket;
    }
    if (ok) trial = CalibrateGpu(e, &err);
    ok = ok && e.Wait(due, err) && MakeEngine(e, c, err);   // set up again: the film is over
    return ok ? Costs().Have(at).value_or(GpuCalibration{}) : GpuCalibration{};
}

// a trial and a film measure the same thing: logic_test's live_cost holds the rule, the times here are printed, for a busy PC turns them; and slow work of the processor is in a film's cost
static void TestSameMeasure(logic_test::Counts& lt_counts_)
{
    Config c; c.width = 640; c.height = 360; c.hudLock = 0;   // small: a software card plays every film here to its end. No lock: it draws in a film with a logo only: a cost of the film, not of the measure
    Pic a = Make(c.width, c.height, 8, 0, 0), b = Make(c.width, c.height, 8, 3, 1), out(c.width, c.height, 8);
    const YuvView views[2] = { b.View(), a.View() }; const YuvOut to = out.Out();
    std::string err; float key = 1;
    for (const bool blocks : { true, false }) {
        c.blockMatcherOnly = blocks; c.nvofHybrid = !blocks;
        Engine e; const GpuCalibration first = MakeEngine(e, c, err) ? CalibrateGpu(e, &err) : GpuCalibration{};
        if (!blocks && !e.OpticalFlowActive()) continue;   // the block matcher's film again
        GpuCalibration trial; const GpuCalibration film = FilmCost(c, ++key, 0, views, to, trial, err);
        const std::array<double, 6> m{ film.meMs, film.genMs, trial.meMs, trial.genMs, first.meMs, first.genMs };
        CHECK_MSG(*std::min_element(m.begin(), m.end()) > 0, "a trial and a film have a cost (%s): film %.3f + %.3f ms, trial %.3f + %.3f ms %s", blocks ? "block matcher" : "hybrid", m[0], m[1], m[2], m[3], err.c_str());
        std::printf("  same measure (%s): film %.3f + %.3f ms, trial %.3f + %.3f ms, a new engine's first trial %.3f + %.3f ms (printed, decides nothing)\n", blocks ? "block matcher" : "hybrid", m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    GpuCalibration trial; const GpuCalibration slow = FilmCost(c, ++key, 5, views, to, trial, err);
    CHECK_MSG(slow.genMs >= 5, "5 ms of the processor's work per output are in the film's cost: %.3f ms %s", slow.genMs, err.c_str());
}

// `gpu_test --tool timings [--device <name>]`: the calibration timings (they decide nothing); exit 1 on validation-layer errors
LOGIC_TOOL(timings)
{
    if (argc >= 2 && std::strcmp(argv[0], "--device") == 0) g_device = argv[1];
    if (!Device()) { std::printf("gpu_test: no Vulkan device (%s)\n", g_why.c_str()); return 1; }
    // hud: Config::hudLock (0 off, 1 on, 2 Auto): the seed with HUD Lock's passes (an instrument fact, decides nothing)
    for (auto [w, h, bits, up, blocks, hud] : { std::tuple{ 1920, 1080, 8, 0, 0, 2 }, std::tuple{ 1920, 1080, 8, 0, 0, 0 }, std::tuple{ 1920, 1080, 10, 1, 0, 2 },
                                               std::tuple{ 3840, 2160, 10, 0, 0, 2 }, std::tuple{ 3840, 2160, 10, 0, 0, 0 }, std::tuple{ 3840, 2160, 10, 0, 0, 1 }, std::tuple{ 3840, 2160, 10, 0, 1, 2 } }) {
        Config c; c.width = w; c.height = h; c.bits = bits; c.blockMatcherOnly = blocks != 0; c.hudLock = hud;
        if (up) { c.outWidth = 3840; c.outHeight = 2160; c.upscaler = Upscaler::Fsr; c.byAuto = false; }
        Engine e;
        std::string err;
        if (!MakeEngine(e, c, err)) { std::printf("  timing %dx%d: %s\n", w, h, err.c_str()); continue; }
        const GpuCalibration cal = CalibrateGpu(e);
        std::printf("  timing %dx%d %d-bit%s, HUD Lock %s: source frame (upload, dedup, motion) %.1f ms, one output %.1f ms%s\n", w, h, bits, up ? " -> 4K FSR1" : "",
                    hud == 0 ? "off" : hud == 1 ? "on" : "Auto", cal.meMs, cal.genMs,
                    e.OpticalFlowActive() ? " (optical flow)" : " (block matcher)");
        const auto& tm = e.Times();
        if (tm.uploads && tm.pairs) std::printf("    of which: upload %.1f ms, motion %.1f ms (means)\n", tm.uploadMs / double(tm.uploads), tm.meMs / double(tm.pairs));
    }
    const uint64_t ve = Device()->ValidationErrors();   // PUSHMPC_VK_VALIDATION=1 (CI gpu-linux): the set-ups cause none
    if (ve) std::printf("gpu_test: %llu validation errors in the timings\n", (unsigned long long)ve);
    return ve ? 1 : 0;
}

// a module's checks on the one device (none: skipped); modules run in name order, so each checks the validation-layer
// errors it caused itself
template <class Run> static void OnDevice(logic_test::Counts& lt_counts_, Run run)
{
    const auto& ctx = Device();
    if (!ctx) { logic_test::Skip(lt_counts_, "no Vulkan device (" + g_why + ")"); return; }
    const uint64_t before = ctx->ValidationErrors();
    run();
    const uint64_t ve = ctx->ValidationErrors() - before;
    CHECK_MSG(ve == 0, "validation errors: %llu", (unsigned long long)ve);
}

LOGIC_MODULE(engine) {
    OnDevice(lt_counts_, [&] {
        for (bool refined : { false, true }) for (int bits : { 8, 10 }) TestInterpParity(lt_counts_, bits, refined);
        TestMotion(lt_counts_, 1);
        TestMotion(lt_counts_, 2);
        TestOpticalFlow(lt_counts_);
        for (const auto m : { pm::PortableMotion::Blocks, pm::PortableMotion::Nvof, pm::PortableMotion::Hybrid }) TestBreak(lt_counts_, m);
        TestTap(lt_counts_, 8, 640, 360);
        TestTap(lt_counts_, 8, 128, 72);   // fewer samples than cells
        TestTap(lt_counts_, 10, 720, 480);
    });
}
LOGIC_MODULE(upscale) {
    OnDevice(lt_counts_, [&] {
        for (float sharp : { 0.5f, 0.f }) for (Upscaler u : { Upscaler::Fsr, Upscaler::Nis }) TestUpscale(lt_counts_, u, sharp);
        TestWays(lt_counts_);
        TestFilmFirst(lt_counts_); for (const int bits : { 8, 10 }) TestInterleaved(lt_counts_, bits);
        for (const Upscaler u : { Upscaler::Fsr, Upscaler::Nis }) TestSteps(lt_counts_, u);
    });
}
LOGIC_MODULE(costs) {
    OnDevice(lt_counts_, [&] {
        TestTrialReserve(lt_counts_);
        TestLiveCost(lt_counts_); TestTrialFailed(lt_counts_); TestSameMeasure(lt_counts_);
    });
}
LOGIC_MODULE(backend) {
    OnDevice(lt_counts_, [&] {
        TestBackendContract(lt_counts_, 8);
        TestBackendContract(lt_counts_, 10);
        TestBackendTwos(lt_counts_);
        TestBackendTwosAlone(lt_counts_);
        TestBackendTwosAtOne(lt_counts_);
        TestSubtitleHold(lt_counts_);
        TestHudBackend(lt_counts_);
    });
}
LOGIC_MODULE(grain_route) {
    OnDevice(lt_counts_, [&] {
        for (int bits : { 8, 10 }) TestBackendContract(lt_counts_, bits, true);
        TestGrainTruth(lt_counts_, 10, 1, 4); TestGrainTruth(lt_counts_, 8, 1, 0, 0);
        TestGrainTruth(lt_counts_, 8, 2, 0);   // the reference beside the first one only: it costs the processor most of the suite's time
        TestGrainPlaces(lt_counts_);
        TestGrainStill(lt_counts_);
        TestGrainOff(lt_counts_);
    });
}
LOGIC_MODULE(grain_back) {
    OnDevice(lt_counts_, [&] {
        TestGrainBack(lt_counts_, 8, 2, 1, {}); TestGrainBack(lt_counts_, 10, 3, 1, { 0.5, 0.0604 }, gs::kOther); TestGrainBack(lt_counts_, 10, 1, 2, { 0.5, 0.25 }, gs::kOther); TestGrainBack(lt_counts_, 16, 1, 1, {});
    });
}
LOGIC_MODULE(grain_costs) { OnDevice(lt_counts_, [&] { TestGrainBackCost(lt_counts_); TestGrainCost(lt_counts_); }); }
LOGIC_MODULE(grain_levels) { OnDevice(lt_counts_, [&] { for (const int bits : { 8, 12 }) TestGrainMeasured(lt_counts_, bits, 640, 480); }); }
LOGIC_MODULE(grain_wide) { OnDevice(lt_counts_, [&] { TestGrainMeasured(lt_counts_, 10, 1280, 720); }); }   // by itself: a hosted machine without a graphics card leaves it out (scripts/ci/vsplugin/gpu-test-no-card.sh)
LOGIC_TOOL(grain_route)   // the truth set through the backend at other sizes and strengths, beside --tool grain (the passes alone)
{
    if (argc < 5) { std::printf("gpu_test --tool grain_route <width> <height> <bits> <grain> <outputs a picture>\n"); return 2; }
    logic_test::Counts lt_counts_{}; TestGrainTruth(lt_counts_, std::atoi(argv[2]), std::atoi(argv[4]), 8, std::atof(argv[3]), std::atoi(argv[0]), std::atoi(argv[1])); return lt_counts_.failed ? 1 : 0;
}
LOGIC_MODULE(hud) {
    OnDevice(lt_counts_, [&] {
        TestHudGolden(lt_counts_);
        TestHudParity(lt_counts_, 8, 448, 256, 88, 25);
        TestHudParity(lt_counts_, 10, 333, 199, 64);   // odd size (the chroma's last column / row cover one luma pixel), 10-bit
        TestHudNull(lt_counts_);
    });
}
static void TestAreasBothDepths(logic_test::Counts& lt_counts_, int hud) { std::vector<AreasRun> runs; for (const char* list : areas_golden::kLists) runs.push_back({ hud, list }); for (const int bits : { 8, 10 }) TestAreas(lt_counts_, bits, 448, 256, runs); }
LOGIC_MODULE(areas) {
    OnDevice(lt_counts_, [&] {
        TestAreasBothDepths(lt_counts_, pushmpc::hud::kOff);
        for (const Upscaler up : { Upscaler::Fsr, Upscaler::Nis }) TestAreas(lt_counts_, 8, 448, 256, { { pushmpc::hud::kOff, "0,0,100,100" } }, up);   // before the upscaler: a box over the whole picture is the enlarged real one
    });
}
LOGIC_MODULE(areas_lock) {   // and what the lock found there
    OnDevice(lt_counts_, [&] {
        TestAreasBothDepths(lt_counts_, pushmpc::hud::kOn);
        TestAreas(lt_counts_, 10, 333, 199, { { pushmpc::hud::kOn, areas_golden::kLists[0] } });   // odd: a corner's box is whole in the last chroma samples too
    });
}
