// gpu_test: the portable GPU engine (engines/gpu) against the CPU reference, on synthetic clips. Runs on any Vulkan 1.2
// device; CI uses Mesa lavapipe (PUSHMPC_VK_ALLOW_CPU=1, PUSHMPC_VK_VALIDATION=1) and MoltenVK on macOS. With no
// device it says so and exits 0, unless --require.
//  - interpolation parity: the CPU reference's own fields injected, GPU vs CPU InterpolatePlanes at t = 1/4, 1/2, 3/4,
//    8 and 10 bits: at most 1 code value apart (float rounding: up to 2 % of the samples on drivers that fuse operations);
//  - motion: the GPU block matcher's field vs the CPU's, and the generated middle frame of a known sub-pixel motion
//    against the true one (GPU not worse than the CPU engine by more than 0.5 dB);
//  - PushFPS's scene-cut rule on a hard cut;
//  - the backend behind the Pipeline: a moving box at x4 (count, order, real frames byte-identical, box positions),
//    anime on twos with Dedup (the duplicate's place shows the midpoint), a hard cut (no blend);
//  - Subtitle Hold: static strokes over a moving picture stay sharper in generated frames than without it;
//  - NIS and FSR1 upscaling of a 2x-reduced picture against the original, next to bilinear;
//  - the optical-flow plumbing (VK_NV_optical_flow) when the device has it;
//  - no validation-layer errors; the calibration timings printed.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "gpu_backend.h"
#include "../../../logic/settings/stored.h"   // OfRoute
#include "portable_engine.h"
#include "veyra/portable/Motion.h"
#include "../../../engine/include/pushmpc/content_detect.h"   // PackedCellsRef / PackedClipRef: the reference for Engine::Tap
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
#include "../../../engine/include/pushmpc/hud_lock.h"
#include "../../../engine/include/pushmpc/hud_lock_golden.h"
#include "../../../engine/include/pushmpc/hud_scene.h"
#if defined(__clang__)
#pragma float_control(pop)
#elif defined(GPU_TEST_HUD_GCC)
#pragma GCC pop_options
#endif

using namespace pmvs;
using namespace pmvs::gpu;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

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

static bool g_require = false;
static std::string g_device;

static bool MakeEngine(Engine& e, Config c, std::string& err)
{
    DeviceRequest r;
    r.device = g_device;
    r.allowCpu = true;
    return e.Configure(c, r, err);
}

static void TestInterpParity(int bits, bool refined)
{
    const int W = 350, H = 238;
    Config c; c.width = W; c.height = H; c.bits = bits; c.quality = 1; c.blockMatcherOnly = true; c.refined = refined;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK(false, "configure: %s", err.c_str()); return; }
    Pic a = Make(W, H, bits, 0, 0), b = Make(W, H, bits, 5, 2);
    const portable::Picture pa = ToPicture(a), pb = ToPicture(b);
    veyra::portable::MotionSettings ms; ms.finestLevel = 1;
    const veyra::portable::MotionEstimator est(ms);
    const veyra::portable::MotionField f = est.estimate(*pa.pyramid, *pb.pyramid, nullptr), k = est.estimate(*pb.pyramid, *pa.pyramid, nullptr);
    const int sa = e.Upload(a.View(), err), sb = e.Upload(b.View(), err);
    PairStats st;
    const int pair = sa >= 0 && sb >= 0 ? e.Estimate(sa, sb, -1, st, err) : -1;
    if (pair < 0 || !e.InjectFields(pair, f, k, err)) { CHECK(false, "pair: %s", err.c_str()); return; }
    for (float t : { 0.25f, 0.5f, 0.75f }) {
        portable::Picture ref;
        if (refined) portable::InterpolatePlanesRefined(pa, pb, f, k, t, (1 << bits) - 1, ref, 1);
        else portable::InterpolatePlanes(pa, pb, f, k, t, (1 << bits) - 1, ref, 1);
        Pic g(W, H, bits);
        YuvOut o = g.Out();
        int out = -1; uint64_t ticket = 0;
        if (!e.Generate(pair, t, 0, out, ticket, err) || !e.Wait(ticket, err)) { CHECK(false, "generate: %s", err.c_str()); return; }
        e.Read(out, o);
        g.FromBytes();
        int worst = 0; size_t diff = 0, n = 0;
        for (int i = 0; i < 3; ++i)
            for (size_t q = 0; q < g.p[i].size(); ++q) {
                const int d = std::abs(int(g.p[i][q]) - int(ref.p[i].px[q]));
                worst = std::max(worst, d); diff += d ? 1 : 0; ++n;
            }
        CHECK(worst <= 1 && double(diff) <= 0.02 * double(n), "parity %s %d-bit t=%.2f: worst %d, %zu of %zu samples differ", refined ? "refined" : "classic", bits, t, worst, diff, n);
    }
}

static void TestMotion(int quality)
{
    const int W = 480, H = 272;
    const double dx = 7.4, dy = -3.2;
    Config c; c.width = W; c.height = H; c.bits = 8; c.quality = quality; c.blockMatcherOnly = true;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK(false, "configure: %s", err.c_str()); return; }
    Pic a = Make(W, H, 8, 0, 0), m = Make(W, H, 8, dx / 2, dy / 2), b = Make(W, H, 8, dx, dy);
    const int sa = e.Upload(a.View(), err), sb = e.Upload(b.View(), err);
    PairStats st;
    const int pair = e.Estimate(sa, sb, -1, st, err);
    if (pair < 0) { CHECK(false, "estimate: %s", err.c_str()); return; }
    veyra::portable::MotionField gf, gk;
    CHECK(e.ReadFields(pair, gf, gk, err), "read fields: %s", err.c_str());
    size_t good = 0;
    for (size_t i = 0; i < gf.vx.size(); ++i) good += std::hypot(gf.vx[i] - dx, gf.vy[i] - dy) <= 1.0 ? 1 : 0;
    const double share = double(good) / double(std::max<size_t>(1, gf.vx.size()));
    Pic g(W, H, 8);
    YuvOut o = g.Out();
    int out = -1; uint64_t ticket = 0;
    CHECK(e.Generate(pair, 0.5f, 0, out, ticket, err) && e.Wait(ticket, err), "generate: %s", err.c_str());
    e.Read(out, o);
    g.FromBytes();
    // the CPU engine on the same pair
    const portable::Picture pa = ToPicture(a), pb = ToPicture(b);
    veyra::portable::MotionSettings ms; ms.finestLevel = 1;
    const veyra::portable::MotionEstimator est(ms);
    const auto cf = est.estimate(*pa.pyramid, *pb.pyramid, nullptr), ck = est.estimate(*pb.pyramid, *pa.pyramid, nullptr);
    portable::Picture ref;
    portable::InterpolatePlanes(pa, pb, cf, ck, 0.5f, 255, ref, 1);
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
    CHECK(share >= std::min(0.9, cshare - 0.05), "GPU field: %.2f within 1 px (CPU %.2f)", share, cshare);
    CHECK(pg >= pc - 0.5, "GPU %.2f dB vs CPU %.2f dB", pg, pc);
    CHECK(pg > pbl + 3, "GPU %.2f dB well above a blend %.2f dB", pg, pbl);
    CHECK(!st.cutRule, "no cut on motion");
    // a hard cut
    Pic x = Make(W, H, 8, 0, 0, 1);
    const int sx = e.Upload(x.View(), err);
    PairStats cs;
    const int cp = e.Estimate(sb, sx, pair, cs, err);
    const int decided = cp >= 0 ? DecideCut(cs) : 0;
    CHECK(decided != 0, "hard cut: decided %d (PushFPS's rule %d, %.2f / %.2f unexplained, agreement %.2f)", decided, cs.cutRule ? 1 : 0, cs.unexplainedF, cs.unexplainedB, cs.consistent);
}

// ---- the backend on int handles
struct Harness {
    std::map<int, Pic> outs;
    std::map<int, int> kinds;
    std::map<int, int64_t> ptsOf;
    std::vector<Pic> src;
    int next = 1;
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
        be.grid = pipe.GridOf();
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
static void TestTap(int bits, int W, int H)
{
    Pic p = Make(W, H, bits, 3.0, 1.0);
    const int s8 = 1 << (bits - 8);
    for (int y = 0; y < p.PH(1); ++y)
        for (int x = 0; x < p.PW(1); ++x) { p.At(1, x, y) = uint16_t((40 + (x * 7 + y * 3) % 180) * s8); p.At(2, x, y) = uint16_t((200 - (x + 2 * y) % 150) * s8); }
    Config c; c.width = W; c.height = H; c.bits = bits;
    Engine e; std::string err;
    if (!MakeEngine(e, c, err)) { CHECK(false, "engine (tap, %d-bit): %s", bits, err.c_str()); return; }
    if (!e.TapAvailable()) { std::printf("  content tap (%d-bit): skipped, this build has no tap shader\n", bits); return; }
    const int s = e.Upload(p.View(), err);
    CHECK(s >= 0, "upload: %s", err.c_str());
    if (s < 0) return;
    std::vector<uint32_t> words; int cw = 0, ch = 0;
    CHECK(e.Tap(s, true, words, cw, ch, err), "Tap: %s", err.c_str());
    const auto ref = pushmpc::content::PackedCellsRef(p.p[0].data(), W, p.p[1].data(), p.p[2].data(), p.PW(1), W, H, bits);
    const auto clip = pushmpc::content::PackedClipRef(p.p[0].data(), W, p.p[1].data(), p.p[2].data(), p.PW(1), W, H, bits);
    CHECK(cw == pushmpc::content::kCellsW && ch == pushmpc::content::CellsHeight(W, H) && words.size() == ref.size() + clip.size(),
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
    CHECK(dy <= 1 && dc <= 1, "tap cells vs the CPU (%d-bit, %dx%d): luma %d / 256 code, chroma %d codes", bits, W, H, dy, dc);
    CHECK(cy <= 2 && cc <= 1, "tap thumbnail vs the CPU (%d-bit, %dx%d): luma %d / 256 code, chroma %d codes", bits, W, H, cy, cc);
    std::printf("  content tap (%d-bit, %dx%d): cells %dx%d, worst luma %d / 256, chroma %d; thumbnail luma %d / 256, chroma %d\n", bits, W, H, cw, ch, dy, dc, cy, cc);
}

// The held-drawing repair (Engine::Cells / RepairSlot): a background panning 2 px a frame (on ones) and a dark sprite on
// twos (drawn at sx in d0 = A and held in s = S, drawn at sx + 12 in d1 = B). The part's mask covers the sprite's sweep;
// RepairSlot(S, pair (A, B), t 0.5) must put the sprite halfway (sx + 6) and keep S bit-exact away from the mask.
// Tolerances: sprite centre within 1.5 px of sx + 6; background inside the mask (sprite band excluded) mean |error|
// <= 3 codes (8-bit scale) against the true frame; outside the mask + feather (12 px off) 0 codes; cell means within
// 0.05 codes of the CPU means, Cb within 0.125.
static void TestRegionRepair(int bits)
{
    const int W = 640, H = 360, SW = 24, sy = 160, sx = 300;
    const int s8 = 1 << (bits - 8);
    auto frame = [&](int f, int spriteX) {
        Pic p = Make(W, H, bits, 2.0 * f, 0);
        for (int y = sy; y < sy + SW; ++y) for (int x = spriteX; x < spriteX + SW; ++x) p.At(0, x, y) = uint16_t(4 * s8);
        return p;
    };
    Pic A = frame(0, sx), S = frame(1, sx), B = frame(2, sx + 12), T = frame(1, sx + 6);   // T: the truth at s
    Config c; c.width = W; c.height = H; c.bits = bits; c.regionRepair = true; c.sourceSlots = 6;
    Engine e; std::string err;
    if (!MakeEngine(e, c, err)) { CHECK(false, "engine (repair, %d-bit): %s", bits, err.c_str()); return; }
    if (!e.RepairAvailable()) { std::printf("  region repair (%d-bit): skipped, this build has no repair shaders\n", bits); return; }
    const int a = e.Upload(A.View(), err), s = e.Upload(S.View(), err), b = e.Upload(B.View(), err);
    CHECK(a >= 0 && s >= 0 && b >= 0, "uploads: %s", err.c_str());
    if (a < 0 || s < 0 || b < 0) return;
    // the cell grid of S (against A): means and chroma as the CPU computes them
    Engine::CellGridOut g;
    CHECK(e.Cells(s, a, g, err), "Cells: %s", err.c_str());
    const int f = std::max(2, W / 480);
    CHECK(g.cell == f && g.w == W / f && g.h == H / f, "cell grid %dx%d of %d px (expected %dx%d of %d)", g.w, g.h, g.cell, W / f, H / f, f);
    // the CPU twin the other routes use (HeldRepair.h CellsFromPlanes: a sample x 255 / (2^bits - 1), as cells.comp and
    // the HLSL CS_Held; not >> (bits - 8)); the Cb the GPU packs is rounded to 1/8 code
    const pushmpc::held::CellGrid ref = pushmpc::held::CellsFromPlanes(S.p[0].data(), S.w, S.p[1].data(), S.p[2].data(), S.PW(1), nullptr, W, H, bits);
    CHECK(ref.ok() && int(ref.w) == g.w && int(ref.h) == g.h, "CPU cell grid %ux%u (GPU %dx%d)", ref.w, ref.h, g.w, g.h);
    if (!ref.ok() || int(ref.w) != g.w || int(ref.h) != g.h) return;
    double worstMean = 0, worstCb = 0;
    for (int cy = 0; cy < g.h; cy += 7)
        for (int cx = 0; cx < g.w; cx += 7) {
            const size_t i = size_t(cy) * size_t(g.w) + size_t(cx);
            worstMean = std::max(worstMean, std::fabs(double(ref.v[i]) - g.v[i]));
            worstCb = std::max(worstCb, std::fabs(double(ref.cb[i]) - double((g.aux[i] >> 10) & 2047u) / 8.0));
        }
    CHECK(worstMean <= 0.05 && worstCb <= 0.125 + 1e-6, "cell means vs the CPU (%d-bit): worst %.3f codes, Cb %.3f", bits, worstMean, worstCb);
    // the part: the sprite's sweep plus 16 px (sx - 16 .. sx + 12 + SW + 16, sy - 16 .. sy + SW + 16) in cells
    std::vector<uint8_t> mask(size_t(g.w) * size_t(g.h), 0);
    const int x0 = (sx - 16) / f, x1 = (sx + 12 + SW + 16) / f, y0 = (sy - 16) / f, y1 = (sy + SW + 16) / f;   // + 12 px of background
    for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) mask[size_t(y) * size_t(g.w) + size_t(x)] = 255;
    Engine::RepairPart part; part.slotA = a; part.slotB = b; part.t = 0.5f; part.mask = &mask;
    CHECK(e.RepairSlot(s, &part, 1, 1.0f, true, err), "RepairSlot: %s", err.c_str());
    int out = -1; uint64_t tk = 0;
    Pic R(W, H, bits);
    if (!e.Real(s, out, tk, err) || !e.Wait(tk, err)) { CHECK(false, "read back: %s", err.c_str()); return; }
    YuvOut o = R.Out(); e.Read(out, o); R.FromBytes();
    // the sprite's centre (dark pixels inside the mask box)
    double sxs = 0, n = 0;
    for (int y = y0 * f; y < (y1 + 1) * f; ++y) for (int x = x0 * f; x < (x1 + 1) * f; ++x) if (R.At(0, x, y) < 16 * s8) { sxs += x; ++n; }
    const double cxs = n > 0 ? sxs / n - (SW - 1) / 2.0 : -1;
    CHECK(std::fabs(cxs - (sx + 6)) <= 1.5, "repaired sprite at x %.2f (truth %d, held %d), %d-bit", cxs, sx + 6, sx, bits);
    // background inside the mask, away from the sprite (sweep band +-4 px): against the true frame
    double eb = 0; int nb = 0;
    for (int y = y0 * f; y < (y1 + 1) * f; ++y)
        for (int x = x0 * f; x < (x1 + 1) * f; ++x) {
            if (y >= sy - 4 && y < sy + SW + 4 && x >= sx - 4 && x < sx + 12 + SW + 4) continue;
            eb += std::fabs(double(R.At(0, x, y)) - double(T.At(0, x, y))) / s8; ++nb;
        }
    CHECK(nb > 0 && eb / nb <= 3.0, "background in the mask: mean |error| %.2f codes over %d px (%d-bit)", nb ? eb / nb : -1.0, nb, bits);
    // away from the mask and its feather: S as it was
    int changed = 0;
    for (int pl = 0; pl < 3; ++pl) {
        const int sc = pl ? 2 : 1;
        for (int y = 0; y < R.PH(pl); ++y)
            for (int x = 0; x < R.PW(pl); ++x) {
                const int X = x * sc, Y = y * sc;
                if (X >= x0 * f - 12 && X < (x1 + 1) * f + 12 && Y >= y0 * f - 12 && Y < (y1 + 1) * f + 12) continue;
                changed += R.At(pl, x, y) != S.At(pl, x, y);
            }
    }
    CHECK(changed == 0, "outside the mask: %d samples changed (%d-bit)", changed, bits);
    for (int sl : { a, s, b }) e.ReleaseSlot(sl);
}

static void TestBackendBox(int bits)
{
    const int W = 320, H = 240, K = 4, N = 20;
    Harness hs;
    for (int i = 0; i < N; ++i) hs.src.push_back(Box(W, H, bits, 30 + 8 * i, 90));
    Config c; c.width = W; c.height = H; c.bits = bits; c.sourceSlots = 8; c.outSlots = 6;
    std::string err;
    if (!hs.Init(K, true, false, c, err)) { CHECK(false, "init: %s", err.c_str()); return; }
    double worst = 0;
    int realSame = 0, gen = 0;
    for (int64_t n = 0; n < int64_t(N) * K - K; ++n) {
        Pic o; int kind = 0;
        if (!hs.Get(n, o, kind, err)) { CHECK(false, "frame %lld: %s", (long long)n, err.c_str()); return; }
        double cx, cy; Centroid(o, cx, cy);
        const double want = 30 + 8 * (double(n) / K) + 19.5;
        worst = std::max(worst, std::fabs(cx - want));
        if (n % K == 0) { bool same = true; const Pic& s = hs.src[size_t(n / K)]; for (int i = 0; i < 3; ++i) same = same && s.p[i] == o.p[i]; realSame += same ? 1 : 0; }
        else gen += kind == 1 ? 1 : 0;
    }
    std::printf("  box %d-bit x%d: worst position error %.2f px; %d real frames byte-identical; %d generated; %llu pairs, %.1f ms motion a pair\n", bits, K, worst, realSame, gen,
                (unsigned long long)hs.be.stats.pairs, hs.be.stats.pairs ? hs.be.stats.meMs / double(hs.be.stats.pairs) : 0.0);
    CHECK(worst <= 1.5, "box position error %.2f px", worst);
    CHECK(realSame == N - 1, "real frames identical: %d", realSame);
    CHECK(gen == (N - 1) * (K - 1), "generated: %d", gen);
    CHECK(hs.be.stats.cuts == 0, "no cut");
}

static void TestBackendTwos()
{
    const int W = 320, H = 240, K = 2, N = 24;
    Harness hs;
    for (int i = 0; i < N; ++i) hs.src.push_back(Box(W, H, 8, 30 + 10 * (i / 2 * 2), 90));   // each drawing twice, 20 px a drawing
    Config c; c.width = W; c.height = H; c.bits = 8;
    std::string err;
    if (!hs.Init(K, true, false, c, err)) { CHECK(false, "init: %s", err.c_str()); return; }
    double worst = 0, worstNo = 0;
    for (int64_t n = 0; n < int64_t(N - 4) * K; ++n) {
        Pic o; int kind = 0;
        if (!hs.Get(n, o, kind, err)) { CHECK(false, "frame %lld: %s", (long long)n, err.c_str()); return; }
        double cx, cy; Centroid(o, cx, cy);
        const double want = 30 + 10 * (double(n) / K) + 19.5;   // smooth: the drawings' motion spread over both frames
        worst = std::max(worst, std::fabs(cx - want));
    }
    // without Dedup the box stands still every other frame: the same measure is large
    Harness h2;
    h2.src = hs.src;
    if (!h2.Init(K, false, false, c, err)) { CHECK(false, "init: %s", err.c_str()); return; }
    for (int64_t n = 0; n < int64_t(N - 4) * K; ++n) {
        Pic o; int kind = 0;
        if (!h2.Get(n, o, kind, err)) break;
        double cx, cy; Centroid(o, cx, cy);
        worstNo = std::max(worstNo, std::fabs(cx - (30 + 10 * (double(n) / K) + 19.5)));
    }
    std::printf("  on twos x2: worst distance from smooth motion %.2f px with Dedup, %.2f px without; %llu duplicates found\n", worst, worstNo, (unsigned long long)hs.be.stats.duplicates);
    CHECK(hs.be.stats.duplicates >= uint64_t(N / 2 - 2), "duplicates found: %llu", (unsigned long long)hs.be.stats.duplicates);
    CHECK(worst <= 2.0, "smooth with Dedup: %.2f px", worst);
    CHECK(worstNo >= 5.0, "judder without Dedup: %.2f px", worstNo);
}

static void TestBackendCut()
{
    const int W = 320, H = 240, K = 4, N = 12;
    Harness hs;
    for (int i = 0; i < N; ++i) hs.src.push_back(i < 6 ? Make(W, H, 8, 4.0 * i, 0) : Make(W, H, 8, 3.0 * i, 0, 1));
    Config c; c.width = W; c.height = H; c.bits = 8;
    std::string err;
    if (!hs.Init(K, true, false, c, err)) { CHECK(false, "init: %s", err.c_str()); return; }
    int blends = 0;
    for (int64_t n = 0; n < int64_t(N - 3) * K; ++n) {
        Pic o; int kind = 0;
        if (!hs.Get(n, o, kind, err)) { CHECK(false, "frame %lld: %s", (long long)n, err.c_str()); return; }
        if (n > 5 * K && n < 6 * K) {
            // the cut pair's frames are one real frame or the other
            const bool isA = o.p[0] == hs.src[5].p[0], isB = o.p[0] == hs.src[6].p[0];
            blends += isA || isB ? 0 : 1;
        }
    }
    CHECK(hs.be.stats.cuts == 1, "one cut: %llu (%llu by the guard)", (unsigned long long)hs.be.stats.cuts, (unsigned long long)hs.be.stats.guardCuts);
    CHECK(blends == 0, "no blend across the cut: %d", blends);
}

// static strokes (bright with dark outline, like subtitles) in the band, the picture behind moving
static void TestSubtitleHold()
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
    if (!run(true, with) || !run(false, without)) { CHECK(false, "subtitle hold run: %s", err.c_str()); return; }
    std::printf("  subtitle strokes in generated frames: RMS error %.1f with Subtitle Hold, %.1f without\n", with, without);
    CHECK(with < without * 0.7, "Subtitle Hold keeps the strokes: %.1f vs %.1f", with, without);
}

static void TestUpscale(Upscaler u, float sharp = 0.5f)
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
    Config c; c.width = W; c.height = H; c.bits = 8; c.outWidth = OW; c.outHeight = OH; c.upscaler = u; c.sharpness = sharp;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK(false, "configure: %s", err.c_str()); return; }
    const int s = e.Upload(small.View(), err);
    Pic up(OW, OH, 8);
    YuvOut o = up.Out();
    int out = -1; uint64_t ticket = 0;
    CHECK(s >= 0 && e.Real(s, out, ticket, err) && e.Wait(ticket, err), "upscale: %s", err.c_str());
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
    CHECK(pu > 30 && (sharp > 0.3f || pu >= pb - 1.0), "%s %.2f dB vs bilinear %.2f dB", UpscalerName(u), pu, pb);
}

static void TestOpticalFlow()
{
    Config c; c.width = 480; c.height = 272; c.bits = 8; c.quality = 2; c.blockMatcherOnly = false;
    Engine e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK(false, "configure: %s", err.c_str()); return; }
    if (!e.OpticalFlowActive()) { std::printf("  optical flow: VK_NV_optical_flow not on this device (skipped)\n"); return; }
    Pic a = Make(480, 272, 8, 0, 0), b = Make(480, 272, 8, 6.5, 2.0);
    const int sa = e.Upload(a.View(), err), sb = e.Upload(b.View(), err);
    PairStats st;
    const int p = e.Estimate(sa, sb, -1, st, err);
    veyra::portable::MotionField f, k;
    CHECK(p >= 0 && e.ReadFields(p, f, k, err), "optical flow: %s", err.c_str());
    size_t good = 0;
    for (size_t i = 0; i < f.vx.size(); ++i) good += std::hypot(f.vx[i] - 6.5, f.vy[i] - 2.0) <= 1.0 ? 1 : 0;
    std::printf("  optical flow: %.0f %% of blocks within 1 px, %.1f ms\n", 100.0 * double(good) / double(f.vx.size()), st.ms);
    CHECK(double(good) >= 0.8 * double(f.vx.size()), "optical-flow field");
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
static void TestHudGolden()
{
    const uint64_t h = pushmpc::hud::golden::Hash();
    std::printf("  HUD Lock golden hash 0x%016llx (want 0x7b0ca81d6caf3215)\n", (unsigned long long)h);
    CHECK(h == 0x7b0ca81d6caf3215ull, "HUD Lock golden hash 0x%016llx", (unsigned long long)h);
}

// the engine's update, weight, count and compose passes against hud::Lock: every pair's state and weights, the count
// (one sample late), and the composed planes (the lock-off engine's frame through ComposeYuv) must be identical
static void TestHudParity(int bits, int W, int H, int N)
{
    using namespace hudt;
    Config c; c.width = W; c.height = H; c.bits = bits; c.quality = 1; c.blockMatcherOnly = true; c.hudLock = ph::kOn; c.hudWaitCount = true;
    Config co = c; co.hudLock = ph::kOff;
    Engine e, eo;
    std::string err;
    if (!MakeEngine(e, c, err) || !MakeEngine(eo, co, err)) { CHECK(false, "HUD Lock parity: configure: %s", err.c_str()); return; }
    if (!e.Hud().available) { CHECK(false, "HUD Lock parity %d-bit: %s", bits, e.HudLine().c_str()); return; }
    std::vector<Pic> fr;
    for (int i = 0; i < N; ++i) fr.push_back(HudFrame(W, H, bits, i, true));
    ph::Lock lock;
    Mismatch mm;
    unsigned maxLocked = 0;
    size_t composedPx = 0;
    int sa = -1, sao = -1, pr = -1, pro = -1;
    for (int i = 0; i < N; ++i) {
        const int sb = e.Upload(fr[size_t(i)].View(), err), sbo = eo.Upload(fr[size_t(i)].View(), err);
        if (sb < 0 || sbo < 0) { CHECK(false, "HUD Lock parity: upload: %s", err.c_str()); return; }
        if (i > 0) {
            PairStats st;
            const int p = e.Estimate(sa, sb, pr, st, err), po = eo.Estimate(sao, sbo, pro, st, err);
            if (p < 0 || po < 0) { CHECK(false, "HUD Lock parity: pair: %s", err.c_str()); return; }
            if (pr >= 0) e.ReleasePair(pr);
            if (pro >= 0) eo.ReleasePair(pro);
            pr = p; pro = po;
            Pic g(W, H, bits), go(W, H, bits);
            YuvOut o = g.Out(), oo = go.Out();
            int out = -1, outo = -1;
            uint64_t tk = 0, tko = 0;
            if (!e.Generate(p, 0.5f, 0, out, tk, err) || !e.Wait(tk, err) || !eo.Generate(po, 0.5f, 0, outo, tko, err) || !eo.Wait(tko, err)) {
                CHECK(false, "HUD Lock parity: generate: %s", err.c_str()); return;
            }
            e.Read(out, o); eo.Read(outo, oo);
            g.FromBytes(); go.FromBytes();
            // the rule on the same frames: Update(A, reset) at the start, then Update(B, A) per pair
            if (i == 1) lock.Update(HudView(fr[0]), HudView(fr[0]), W, H, true);
            lock.Update(HudView(fr[size_t(i)]), HudView(fr[size_t(i - 1)]), W, H, false);
            std::vector<float> gw;
            std::vector<uint16_t> gs;
            if (!e.HudRead(gw, gs, err)) { CHECK(false, "HUD Lock parity: read: %s", err.c_str()); return; }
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
    CHECK(mm.state == 0 && mm.weight == 0, "HUD Lock parity %d-bit: state %zu, weight %zu mismatches", bits, mm.state, mm.weight);
    CHECK(mm.counts == 0, "HUD Lock parity %d-bit: count mismatches on %zu pairs", bits, mm.counts);
    CHECK(mm.composed == 0, "HUD Lock parity %d-bit: %zu composed samples differ (%zu outside the rule's)", bits, mm.composed, mm.outside);
    CHECK(maxLocked > 500 && composedPx > 0, "HUD Lock parity %d-bit: the overlays were locked (max %u px, %zu samples composed)", bits, maxLocked, composedPx);
    CHECK(hs.stale == 0 && hs.composed == uint64_t(N - 1), "HUD Lock parity %d-bit: %llu stale, %llu composed", bits, (unsigned long long)hs.stale, (unsigned long long)hs.composed);
}

// off and Auto on the null scene (pushmpc/hud_scene.h: no overlay, a pan): every generated frame bit-identical to the lock
// off, Auto ends counting without composing (state 4); and Off runs no lock at all
static void TestHudNull()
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
    if (!MakeEngine(e, c, err) || !MakeEngine(eo, co, err)) { CHECK(false, "HUD Lock null: configure: %s", err.c_str()); return; }
    CHECK(eo.Hud().state == 0 && !eo.Hud().available, "HUD Lock off: state %u", eo.Hud().state);
    size_t differ = 0, frames = 0;
    int sa = -1, sao = -1, pr = -1, pro = -1;
    for (int i = 0; i < N; ++i) {
        const int sb = e.Upload(fr[size_t(i)].View(), err), sbo = eo.Upload(fr[size_t(i)].View(), err);
        if (sb < 0 || sbo < 0) { CHECK(false, "HUD Lock null: upload: %s", err.c_str()); return; }
        if (i > 0) {
            PairStats st;
            const int p = e.Estimate(sa, sb, pr, st, err), po = eo.Estimate(sao, sbo, pro, st, err);
            if (p < 0 || po < 0) { CHECK(false, "HUD Lock null: pair: %s", err.c_str()); return; }
            if (pr >= 0) e.ReleasePair(pr);
            if (pro >= 0) eo.ReleasePair(pro);
            pr = p; pro = po;
            for (float t : { 0.5f }) {
                Pic g(W, H, 8), go(W, H, 8);
                YuvOut o = g.Out(), oo = go.Out();
                int out = -1, outo = -1;
                uint64_t tk = 0, tko = 0;
                if (!e.Generate(p, t, 0, out, tk, err) || !e.Wait(tk, err) || !eo.Generate(po, t, 0, outo, tko, err) || !eo.Wait(tko, err)) {
                    CHECK(false, "HUD Lock null: generate: %s", err.c_str()); return;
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
    CHECK(differ == 0, "HUD Lock Auto on the null scene: %zu planes differ from the lock off", differ);
    CHECK(hs.available && hs.state == 4 && hs.updates > 0, "HUD Lock Auto on the null scene: state %u (want 4), %llu updates", hs.state, (unsigned long long)hs.updates);
}

// through GpuBackend with Dedup (on twos, lookahead): pairs are estimated ahead of their outputs; every generated frame
// must be composed with its own pair's state (stale 0), and the rule fed the distinct frames in order ends where the
// engine ends
static void TestHudBackend()
{
    using namespace hudt;
    const int W = 320, H = 192, K = 2, N = 140;
    Harness hs;
    for (int i = 0; i < N; ++i) hs.src.push_back(HudFrame(W, H, 8, 2 * (i / 2), true));   // each drawing twice
    Config c; c.width = W; c.height = H; c.bits = 8; c.hudLock = ph::kOn; c.hudWaitCount = true;
    std::string err;
    if (!hs.Init(K, true, false, c, err)) { CHECK(false, "HUD Lock backend: init: %s", err.c_str()); return; }
    for (int64_t n = 0; n < int64_t(N - 4) * K; ++n) {
        Pic o; int kind = 0;
        if (!hs.Get(n, o, kind, err)) { CHECK(false, "HUD Lock backend: frame %lld: %s", (long long)n, err.c_str()); return; }
    }
    if (!hs.be.Flush(err)) { CHECK(false, "HUD Lock backend: flush: %s", err.c_str()); return; }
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
    if (!hs.be.engine.HudRead(gw, gs, err)) { CHECK(false, "HUD Lock backend: read: %s", err.c_str()); return; }
    CompareRule(lock, gw, gs, W, H, mm);
    std::printf("  HUD Lock through the backend (Dedup, x%d): %llu updates, %llu composed, %llu stale, %llu duplicates; final state %zu / weight %zu mismatches; "
                "locked %u (rule %u)\n", K, (unsigned long long)st.updates, (unsigned long long)st.composed, (unsigned long long)st.stale,
                (unsigned long long)hs.be.stats.duplicates, mm.state, mm.weight, st.locked, lock.LockedPixels());
    CHECK(st.stale == 0 && st.composed > 0, "HUD Lock backend: %llu generated frames composed with another pair's state (%llu composed)", (unsigned long long)st.stale, (unsigned long long)st.composed);
    CHECK(learned > 50 && mm.state == 0 && mm.weight == 0, "HUD Lock backend: %d learned, state %zu / weight %zu mismatches against the rule", learned, mm.state, mm.weight);
    CHECK(st.locked == lock.LockedPixels() && st.moving == lock.MovingPixels(), "HUD Lock backend: count %u / %u, rule %u / %u", st.locked, st.moving, lock.LockedPixels(), lock.MovingPixels());
}

// the seed's trial during an open stream: the stream holds every slot of its budget and an output; the trial runs in the
// engine's reserve: it measures, and the stream's slots and output stay (counts, the last slot's pixels); a trial whose
// Wait fails frees its reserve (the next trial measures)
struct WaitFails : Engine {
    mutable int fails = 0;
    bool Wait(uint64_t t, std::string& err) const { const bool ok = Engine::Wait(t, err); if (fails <= 0) return ok; --fails; err = "planted Wait failure"; return false; }
};
static void TestTrialReserve()
{
    Config c; c.width = 320; c.height = 180; c.bits = 8; c.sourceSlots = 4; c.outSlots = 2;
    c.deviceReadback = true;   // ReadRect copies out of source slots (as the mpv route, which seeds during a stream, configures)
    WaitFails e;
    std::string err;
    if (!MakeEngine(e, c, err)) { CHECK(false, "trial: engine: %s", err.c_str()); return; }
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
    const GpuCalibration cal = CalibrateGpu(e);
    const auto h1 = hud(w1, s1);
    CHECK(std::get<0>(h0) && std::get<5>(h0) > 0 && h1 == h0 && w1 == w0 && s1 == s0, "trial: the stream's HUD state stays (updates %llu -> %llu, state bytes %s)",
          (unsigned long long)std::get<5>(h0), (unsigned long long)std::get<5>(h1), s1 == s0 && w1 == w0 ? "equal" : "differ");
    const bool ra = rb && e.ReadRect(held.back(), 0, 0, c.width, c.height, after, err);
    const bool same = ra && before[0] == after[0] && before[1] == after[1] && before[2] == after[2];
    CHECK(gen && slots0 == 0 && cal.ok && e.FreeSlots() == slots0 && e.FreeOuts() == outs0 && same,
          "trial: an open stream's slots stay (%zu held, trial %s, free slots %d -> %d, outs %d -> %d, pixels %s) %s", held.size(), cal.ok ? "ok" : "failed",
          slots0, e.FreeSlots(), outs0, e.FreeOuts(), same ? "equal" : "differ", err.c_str());
    e.fails = 1;
    const bool failed = !CalibrateGpu(e).ok, next = CalibrateGpu(e).ok;
    CHECK(failed && next, "trial: a failed Wait frees its output (planted failure %s, next trial %s)", failed ? "failed" : "ok", next ? "ok" : "failed");
    // HUD Lock's passes are in the seed, with the user's setting as every GPU route puts it into Config (ApplySettings):
    // inside the trial's Generate (after the learn step) its HUD state runs in the setting's mode, with updates unless Off
    // (a Synthesizer, the engine's own interface, reads it there)
    struct Probe : Synthesizer {
        const Engine* e = nullptr; uint64_t updates = 0; int mode = -1;
        const char* Name() const override { return "probe"; }
        bool Record(VkCommandBuffer, const PairGpu&, float, const SynthTarget&, std::string&) override { updates = std::max(updates, e->Hud().updates); mode = e->Hud().mode; return true; }
    };
    uint64_t upd[3] = {}; int mode[3] = { -1, -1, -1 };   // [0] off, [1] Auto, [2] on
    for (int tri : { 0, -1, 1 }) {   // the setting: 0 off, -1 Auto, 1 on
        const int i = tri < 0 ? 1 : tri * 2;
        Engine he;
        Config hc = c;
        ApplySettings(hc, -1, "blocks", tri);
        auto probe = std::make_shared<Probe>();
        probe->e = &he;
        if (MakeEngine(he, hc, err)) { he.SetSynthesizer(probe); CalibrateGpu(he); }
        upd[i] = probe->updates; mode[i] = probe->mode;
    }
    CHECK(upd[0] == 0 && upd[1] > 0 && mode[1] == pushmpc::hud::kAuto && upd[2] > 0 && mode[2] == pushmpc::hud::kOn,
          "trial: HUD Lock's passes are in the seed (inside the trial: off %llu updates, Auto %llu mode %d, on %llu mode %d)",
          (unsigned long long)upd[0], (unsigned long long)upd[1], mode[1], (unsigned long long)upd[2], mode[2]);
    // the routes without a motion setting (Kodi, VLC) take it from their route's data, an option over it; the row's words in any case
    Config kc = c, vc = c, ac = c;
    const auto nvof = [](const char* n) { return std::string(std::string(n) == "motion" ? "nvof" : ""); };
    ApplySettings(kc, -1, pm::stored::OfRoute(pm::kRouteKodiPortable, nvof).portableMotion, -1);
    ApplySettings(vc, -1, pm::stored::OfRoute(pm::kRouteVlcPortable, nvof).portableMotion, -1);
    ApplySettings(ac, -1, "Auto", -1);
    CHECK(!kc.nvofHybrid && !kc.blockMatcherOnly && !vc.nvofHybrid && !vc.blockMatcherOnly && ac.nvofHybrid, "motion from the route data (Kodi %d%d, VLC %d%d, Auto %d)",
          kc.nvofHybrid, kc.blockMatcherOnly, vc.nvofHybrid, vc.blockMatcherOnly, ac.nvofHybrid);
}

static void Timings()
{
    // hud: Config::hudLock (0 off, 1 on, 2 Auto): the seed with HUD Lock's passes (an instrument fact, decides nothing)
    for (auto [w, h, bits, up, blocks, hud] : { std::tuple{ 1920, 1080, 8, 0, 0, 2 }, std::tuple{ 1920, 1080, 8, 0, 0, 0 }, std::tuple{ 1920, 1080, 10, 1, 0, 2 },
                                               std::tuple{ 3840, 2160, 10, 0, 0, 2 }, std::tuple{ 3840, 2160, 10, 0, 0, 0 }, std::tuple{ 3840, 2160, 10, 0, 0, 1 }, std::tuple{ 3840, 2160, 10, 0, 1, 2 } }) {
        Config c; c.width = w; c.height = h; c.bits = bits; c.blockMatcherOnly = blocks != 0; c.hudLock = hud;
        if (up) { c.outWidth = 3840; c.outHeight = 2160; c.upscaler = Upscaler::Fsr; }
        Engine e;
        std::string err;
        if (!MakeEngine(e, c, err)) { std::printf("  timing %dx%d: %s\n", w, h, err.c_str()); continue; }
        const GpuCalibration cal = SeedGpu(e);
        std::printf("  timing %dx%d %d-bit%s, HUD Lock %s: source frame (upload, dedup, motion) %.1f ms, one output %.1f ms%s\n", w, h, bits, up ? " -> 4K FSR1" : "",
                    hud == 0 ? "off" : hud == 1 ? "on" : "Auto", cal.meMs, cal.genMs,
                    e.OpticalFlowActive() ? " (optical flow)" : " (block matcher)");
        const auto& tm = e.Times();
        if (tm.uploads && tm.pairs) std::printf("    of which: upload %.1f ms, motion %.1f ms (means)\n", tm.uploadMs / double(tm.uploads), tm.meMs / double(tm.pairs));
    }
}

int main(int argc, char** argv)
{
    bool timings = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--require") == 0) g_require = true;
        else if (std::strcmp(argv[i], "--no-timings") == 0) timings = false;
        else if (std::strcmp(argv[i], "--device") == 0 && i + 1 < argc) g_device = argv[++i];
    }
    std::string why;
    const auto list = Context::List(why);
    for (size_t i = 0; i < list.size(); ++i) std::printf("  device %zu: %s\n", i, list[i].Describe().c_str());
    DeviceRequest r; r.device = g_device; r.allowCpu = true;
    auto ctx = Context::Get(r, why);
    if (!ctx) {
        std::printf("gpu_test: no Vulkan device (%s): %s\n", why.c_str(), g_require ? "FAILED (--require)" : "skipped");
        return g_require ? 1 : 0;
    }
    std::printf("gpu_test on %s%s\n", ctx->Info().Describe().c_str(), ctx->OpticalFlow() ? " (VK_NV_optical_flow)" : "");
    TestInterpParity(8, false);
    TestInterpParity(10, false);
    TestInterpParity(8, true);
    TestInterpParity(10, true);
    TestMotion(1);
    TestMotion(2);
    TestBackendBox(8);
    TestBackendBox(10);
    TestBackendTwos();
    TestBackendCut();
    TestSubtitleHold();
    TestUpscale(Upscaler::Fsr);
    TestUpscale(Upscaler::Nis);
    TestUpscale(Upscaler::Nis, 0.f);
    TestUpscale(Upscaler::Fsr, 0.f);
    TestOpticalFlow();
    TestRegionRepair(8);
    TestRegionRepair(10);
    TestTap(8, 640, 360);
    TestTap(10, 720, 480);
    TestHudGolden();
    TestHudParity(8, 448, 256, 72);
    TestHudParity(10, 333, 199, 64);   // odd size (the chroma's last column / row cover one luma pixel), 10-bit
    TestHudNull();
    TestHudBackend();
    TestTrialReserve();
    if (timings) Timings();
    const uint64_t ve = ctx->ValidationErrors();
    CHECK(ve == 0, "validation errors: %llu", (unsigned long long)ve);
    std::printf("gpu_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
