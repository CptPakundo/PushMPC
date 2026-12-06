// apple_test: the parts of the VideoToolbox backend that need no Apple API, on every OS (CI: Windows, Linux, macOS):
//  - planar <-> bi-planar conversion: lossless round trips (8-bit via '420v', 8/9/10-bit via 'x420'), the expected
//    rounding when the bi-planar format has fewer bits, odd chroma sizes, padded strides; limited-range and PQ code
//    values pass unchanged (no range or transfer conversion);
//  - the pixel-format pick (lossless first, range tag, then lossy, then none);
//  - the scene-cut guard on synthetic pictures: a moving box, a textured pan, a fade and small noise are not cuts; a
//    hard cut to another picture and a cut between two pans are;
//  - the phase plans (k = 2..8 on the 2^x grid; FRC exact; cut / off plans) and their worst phase error;
//  - Auto's multiplier and super-resolution decisions, the step-down ladder;
//  - backend selection with the apple backend (backend.h);
//  - apple_nn.h: the .pmnn parser and the ArtCNN float reference (padding, ReLU, long skip, DCR depth-to-space, clip),
//    the 10-bit recovery (a PQ gradient pan through a simulated 8-bit interpolator), the super-resolution order and the
//    real-time check;
//  - the temporal noise filter setting (DecideDenoise: Auto off, strengths).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>
#include "apple_convert.h"
#include "apple_nn.h"
#include "backend.h"

using namespace pmvs;
using namespace pmvs::apple;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// a planar picture with padded strides
struct Pic {
    int w = 0, h = 0, bits = 8, pad = 0;
    std::vector<uint8_t> p[3];
    ptrdiff_t stride[3] = {};
    Pic(int w_, int h_, int bits_, int pad_ = 0) : w(w_), h(h_), bits(bits_), pad(pad_)
    {
        const int bps = bits > 8 ? 2 : 1;
        for (int i = 0; i < 3; ++i) {
            const int pw = i ? ChromaW(w) : w, ph = i ? ChromaH(h) : h;
            stride[i] = ptrdiff_t(pw * bps + pad);
            p[i].assign(size_t(stride[i] * ph), 0xEE);   // padding bytes stay 0xEE
        }
    }
    int Get(int i, int x, int y) const
    {
        const uint8_t* r = p[i].data() + y * stride[i];
        if (bits <= 8) return r[x];
        uint16_t v; std::memcpy(&v, r + 2 * x, 2); return v;
    }
    void Set(int i, int x, int y, int v)
    {
        uint8_t* r = p[i].data() + y * stride[i];
        if (bits <= 8) r[x] = uint8_t(v); else { const uint16_t u = uint16_t(v); std::memcpy(r + 2 * x, &u, 2); }
    }
    PlanarView View() const { PlanarView v; v.width = w; v.height = h; v.bits = bits; for (int i = 0; i < 3; ++i) { v.data[i] = p[i].data(); v.stride[i] = stride[i]; } return v; }
    PlanarOut Out() { PlanarOut o; for (int i = 0; i < 3; ++i) { o.data[i] = p[i].data(); o.stride[i] = stride[i]; } return o; }
};
struct Bi {
    int w, h, bytes; std::vector<uint8_t> p[2]; ptrdiff_t stride[2];
    Bi(int w_, int h_, int bytes_, int pad = 16) : w(w_), h(h_), bytes(bytes_)
    {
        stride[0] = ptrdiff_t(w * bytes + pad); stride[1] = ptrdiff_t(ChromaW(w) * 2 * bytes + pad);
        p[0].assign(size_t(stride[0] * h), 0); p[1].assign(size_t(stride[1] * ChromaH(h)), 0);
    }
    BiView View() { BiView v; v.width = w; v.height = h; v.bytes = bytes; for (int i = 0; i < 2; ++i) { v.data[i] = p[i].data(); v.stride[i] = stride[i]; } return v; }
};

static void FillRandom(Pic& a, uint32_t seed, int lo, int hi)
{
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> d(lo, hi);
    for (int i = 0; i < 3; ++i)
        for (int y = 0; y < (i ? ChromaH(a.h) : a.h); ++y)
            for (int x = 0; x < (i ? ChromaW(a.w) : a.w); ++x) a.Set(i, x, y, d(rng));
}
static int MaxDiff(const Pic& a, const Pic& b)
{
    int m = 0;
    for (int i = 0; i < 3; ++i)
        for (int y = 0; y < (i ? ChromaH(a.h) : a.h); ++y)
            for (int x = 0; x < (i ? ChromaW(a.w) : a.w); ++x) m = std::max(m, std::abs(a.Get(i, x, y) - b.Get(i, x, y)));
    return m;
}
static bool PaddingIntact(const Pic& a)
{
    const int bps = a.bits > 8 ? 2 : 1;
    for (int i = 0; i < 3; ++i)
        for (int y = 0; y < (i ? ChromaH(a.h) : a.h); ++y)
            for (int x = (i ? ChromaW(a.w) : a.w) * bps; x < a.stride[i]; ++x) if (a.p[i][size_t(y * a.stride[i] + x)] != 0xEE) return false;
    return true;
}

static void TestConversion()
{
    struct Case { int w, h, bits, bytes, maxErr; const char* name; };
    const Case cases[] = {
        { 64, 36, 8, 1, 0, "8-bit via 420v" },   { 33, 17, 8, 1, 0, "8-bit odd size via 420v" },
        { 64, 36, 10, 2, 0, "10-bit via x420" }, { 33, 17, 10, 2, 0, "10-bit odd size via x420" },
        { 64, 36, 8, 2, 0, "8-bit via x420" },   { 64, 36, 9, 2, 0, "9-bit via x420" },
        { 64, 36, 16, 2, 0, "16-bit via 16-bit words" },
        { 64, 36, 10, 1, 3, "10-bit via 420v (lossy: rounds to 8 bits, clamps at 255)" },
    };
    for (const Case& c : cases) {
        Pic a(c.w, c.h, c.bits, 6), b(c.w, c.h, c.bits, 6);
        FillRandom(a, uint32_t(c.w * 31 + c.bits), 0, (1 << c.bits) - 1);
        Bi bi(c.w, c.h, c.bytes);
        PlanarToBi(a.View(), bi.View());
        BiToPlanar(bi.View(), b.Out(), c.bits);
        const int md = MaxDiff(a, b);
        CHECK(md <= c.maxErr, "%s: round trip max diff %d (allowed %d)", c.name, md, c.maxErr);
        CHECK(PaddingIntact(b), "%s: padding untouched", c.name);
    }
    // 10-bit samples sit in the high bits of x420 words; CbCr interleaved U, V
    Pic a(4, 2, 10);
    a.Set(0, 0, 0, 940); a.Set(0, 1, 0, 64); a.Set(1, 0, 0, 512); a.Set(2, 0, 0, 960); a.Set(1, 1, 0, 64); a.Set(2, 1, 0, 1);
    Bi bi(4, 2, 2, 0);
    PlanarToBi(a.View(), bi.View());
    auto w16 = [&](int plane, int i) { uint16_t v; std::memcpy(&v, bi.p[plane].data() + 2 * i, 2); return int(v); };
    CHECK(w16(0, 0) == 940 << 6 && w16(0, 1) == 64 << 6, "x420 luma high-aligned: %d %d", w16(0, 0), w16(0, 1));
    CHECK(w16(1, 0) == 512 << 6 && w16(1, 1) == 960 << 6 && w16(1, 2) == 64 << 6 && w16(1, 3) == 1 << 6, "x420 CbCr interleaved U,V");
    // a word with junk in the low 6 bits (a processor's output) rounds to the nearest 10-bit value
    Bi j(2, 2, 2, 0);
    const uint16_t words[] = { uint16_t((700 << 6) | 31), uint16_t((700 << 6) | 32), 0xFFFF, 0 };
    std::memcpy(j.p[0].data(), words, 8);
    Pic o(2, 2, 10);
    BiToPlanar(j.View(), o.Out(), 10);
    CHECK(o.Get(0, 0, 0) == 700 && o.Get(0, 1, 0) == 701 && o.Get(0, 0, 1) == 1023 && o.Get(0, 1, 1) == 0, "rounding from 16-bit words: %d %d %d %d", o.Get(0, 0, 0), o.Get(0, 1, 0), o.Get(0, 0, 1), o.Get(0, 1, 1));
    // limited range / PQ code values unchanged through 8-bit and 10-bit
    Pic pq(16, 16, 10), back(16, 16, 10);
    for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x) pq.Set(0, x, y, 64 + (x + 16 * y) * 3);
    for (int i = 1; i < 3; ++i) for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) pq.Set(i, x, y, 64 + 13 * (x + 8 * y));
    Bi b2(16, 16, 2);
    PlanarToBi(pq.View(), b2.View()); BiToPlanar(b2.View(), back.Out(), 10);
    CHECK(MaxDiff(pq, back) == 0, "PQ / limited code values pass unchanged");
    // CopyPlanar is bit-exact
    Pic c1(33, 17, 10, 4), c2(33, 17, 10, 4);
    FillRandom(c1, 7, 0, 1023);
    CopyPlanar(c1.View(), c2.Out());
    CHECK(MaxDiff(c1, c2) == 0 && PaddingIntact(c2), "CopyPlanar exact");
}

static void TestFormats()
{
    bool lossy = true;
    CHECK(PickFormat({ k420v, kx420 }, 8, false, &lossy) == k420v && !lossy, "8-bit limited -> 420v");
    CHECK(PickFormat({ k420v, k420f, kx420 }, 8, true) == k420f, "8-bit full -> 420f");
    CHECK(PickFormat({ k420v }, 8, true) == k420v, "only the other range tag: taken (values unchanged)");
    CHECK(PickFormat({ k420v, kx420 }, 10, false, &lossy) == kx420 && !lossy, "10-bit -> x420");
    CHECK(PickFormat({ kx420 }, 8, false, &lossy) == kx420 && !lossy, "8-bit with only x420: lossless");
    CHECK(PickFormat({ k420v }, 10, false, &lossy) == k420v && lossy, "10-bit with only 420v: lossy");
    CHECK(PickFormat({ FourCC('B', 'G', 'R', 'A') }, 8, false) == 0, "no 4:2:0 format: 0");
    CHECK(PickFormat({}, 8, false) == 0, "nothing listed: 0");
    CHECK(FourCCText(kx420) == "x420" && FourCCText(k420v) == "420v", "FourCC text");
}

// synthetic scenes (8-bit unless asked)
static Pic Scene(int kind, int t, int bits = 8)
{
    const int W = 640, H = 360;
    Pic p(W, H, bits);
    const int s = bits > 8 ? 1 << (bits - 8) : 1;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            int v = 0;
            switch (kind) {
            case 0: v = (x >= 40 + 8 * t && x < 120 + 8 * t && y >= 120 && y < 200) ? 220 : 40; break;          // moving box
            case 1: v = 128 + int(60 * std::sin((x + 12 * t) * 0.07) * std::cos(y * 0.05)); break;              // textured pan
            case 2: v = 30 + 4 * t + (x * 100) / W; break;                                                      // slow fade
            case 3: v = 128; break;                                                                             // flat grey
            case 4: v = 200 - int(50 * std::cos((y + 9 * t) * 0.04)) - (x * 60) / W; break;                     // another pan
            }
            p.Set(0, x, y, std::clamp(v, 0, 255) * s);
        }
    for (int i = 1; i < 3; ++i) for (int y = 0; y < ChromaH(H); ++y) for (int x = 0; x < ChromaW(W); ++x) p.Set(i, x, y, 128 * s);
    return p;
}

static void TestCuts()
{
    auto cut = [](const Pic& a, const Pic& b, CutScore* sc = nullptr) { const CutScore s = ScoreCut(MakeThumb(a.View()), MakeThumb(b.View())); if (sc) *sc = s; return IsCut(s); };
    CutScore s;
    if (std::getenv("APPLE_TEST_SCORES"))
        for (int kind : { 0, 1, 2, 4 }) { double mm = 0, mh = 0; for (int t = 0; t < 20; ++t) { cut(Scene(kind, t), Scene(kind, t + 1), &s); mm = std::max(mm, s.mad); mh = std::max(mh, s.hist); } std::printf("scene %d: max mad %.1f max hist %.2f\n", kind, mm, mh); }
    bool any = false;
    for (int t = 0; t < 20; ++t) any |= cut(Scene(0, t), Scene(0, t + 1), &s);
    CHECK(!any, "moving box: no cut (last mad %.1f hist %.2f)", s.mad, s.hist);
    any = false;
    for (int t = 0; t < 20; ++t) any |= cut(Scene(1, t), Scene(1, t + 1), &s);
    CHECK(!any, "textured pan: no cut (last mad %.1f hist %.2f)", s.mad, s.hist);
    any = false;
    for (int t = 0; t < 20; ++t) any |= cut(Scene(2, t), Scene(2, t + 1), &s);
    CHECK(!any, "slow fade: no cut");
    CHECK(cut(Scene(0, 10), Scene(3, 0), &s), "box -> flat grey: cut (mad %.1f hist %.2f)", s.mad, s.hist);
    CHECK(cut(Scene(1, 5), Scene(4, 0), &s), "pan -> another pan: cut (mad %.1f hist %.2f)", s.mad, s.hist);
    CHECK(cut(Scene(3, 0), Scene(1, 0), &s), "grey -> texture: cut (mad %.1f hist %.2f)", s.mad, s.hist);
    // 10-bit thumbnails match 8-bit ones
    const Thumb t8 = MakeThumb(Scene(1, 3).View()), t10 = MakeThumb(Scene(1, 3, 10).View());
    CHECK(ScoreCut(t8, t10).mad < 0.6, "10-bit thumbnail = 8-bit thumbnail (mad %.2f)", ScoreCut(t8, t10).mad);
    // noise only
    Pic n1 = Scene(1, 0), n2 = Scene(1, 0);
    std::mt19937 rng(3); std::uniform_int_distribution<int> d(-12, 12);
    for (int y = 0; y < n2.h; ++y) for (int x = 0; x < n2.w; ++x) n2.Set(0, x, y, std::clamp(n2.Get(0, x, y) + d(rng), 0, 255));
    CHECK(!cut(n1, n2, &s), "grain: no cut (mad %.1f)", s.mad);
}

static void TestPlans()
{
    for (int k = 2; k <= kAppleMaxK; ++k) {   // x9-x15 on the sixteenth grid (x = 4: max error 1/32), x16 exact
        const int x = ExponentFor(k);
        const PhasePlan p = MakePlan(k, x);
        CHECK(int(p.slot.size()) == k - 1, "k=%d slots", k);
        const bool pow2 = (k & (k - 1)) == 0;
        CHECK(pow2 ? p.maxError < 1e-9 : p.maxError <= 1.0 / (1 << (x + 1)) + 1e-9, "k=%d grid 1/%d: max error %.4f", k, 1 << x, p.maxError);
        for (float t : p.phases) CHECK(t > 0 && t < 1 && std::fabs(t * (1 << x) - std::round(t * (1 << x))) < 1e-6, "k=%d phase %.4f on the grid", k, t);
        // slots in time order map to non-decreasing phases
        float lastT = 0; bool mono = true;
        for (int s : p.slot) { const float t = s == kPrev ? 0.f : s == kCur ? 1.f : p.phases[size_t(s)]; mono &= t >= lastT; lastT = t; }
        CHECK(mono, "k=%d phases in order", k);
        const PhasePlan e = MakePlan(k, x, true);
        CHECK(e.maxError < 1e-6 && int(e.phases.size()) == k - 1, "k=%d exact plan (FRC)", k);
    }
    CHECK(ExponentFor(2) == 1 && ExponentFor(4) == 2 && ExponentFor(8) == 3 && ExponentFor(3) == 3 && ExponentFor(5) == 4 && ExponentFor(6) == 4, "grid exponents");
    const PhasePlan off = MakePlan(5, 0);
    CHECK(off.phases.empty() && off.slot[0] == kPrev && off.slot[1] == kPrev && off.slot[2] == kCur && off.slot[3] == kCur, "off plan: nearer real frame");
    const PhasePlan mid = MakePlan(4, 1);
    CHECK(mid.phases.size() == 1 && mid.phases[0] == 0.5f, "one-phase plan for x4: 0.5 only");
    CHECK(MakePlan(2, 1).phases.size() == 1 && MakePlan(2, 1).phases[0] == 0.5f, "x2: one phase 0.5");
}

static void TestDecisions()
{
    CHECK(DecideAppleK(0, 23.976, 0).k == 2, "Auto, display unknown: x2");
    CHECK(DecideAppleK(0, 23.976, 120).k == 5, "Auto 24 -> 120 Hz: x5");
    CHECK(DecideAppleK(0, 23.976, 240).k == 10, "Auto 24 -> 240 Hz: x10, one refresh per frame (with the old x8 ceiling: x5)");
    CHECK(DecideAppleK(0, 60, 60).k == 1, "Auto 60 -> 60: x1");
    CHECK(DecideAppleK(0, 29.97, 59.94).k == 2, "Auto 30 -> 60: x2");
    CHECK(DecideAppleK(1, 24, 120).k == 1 && DecideAppleK(3, 24, 60).k == 3, "fixed / off");
    CHECK(kAppleMaxK == 16 && DecideAppleK(16, 24, 60).k == 16 && DecideAppleK(20, 24, 60).k == 16 && DecideAppleK(12, 24, 60).k == 12, "fixed up to x16 (the other engines' ceiling)");
    CHECK(DecideAppleK(0, 24, 400).k == 16, "Auto 24 -> 400 Hz: x16 (shortest hold, no even cadence below it)");
    CHECK(DecideAppleK(0, 23.976, 480).k == 10, "Auto 24 -> 480 Hz: x10, the even cadence (x16 holds as long)");
    // the engine runs what was decided, up to x16 (Configure once clamped to 8: 24p at 240 Hz ran x8, x16's grid never)
    CHECK(EngineK(DecideAppleK(0, 23.976, 240).k) == 10 && EngineK(16) == 16 && EngineK(9) == 9 && EngineK(40) == 16 && EngineK(0) == 1 && EngineK(-3) == 1, "engine k: 1..16");
    { bool g4 = true; for (int k = 9; k <= 16; ++k) g4 &= ExponentFor(k) == 4; CHECK(g4, "x9-x16: the sixteenth grid"); }
    {   // held frames at x16: a span of 8 makes 127 frames (the engine's largest pair), exact under FRC
        const PhasePlan h = MakePlan(16 * 8, 0, true);
        CHECK(int(h.slot.size()) == 127 && int(h.phases.size()) == 127 && h.maxError < 1e-6, "x16 span 8: 127 exact phases");
        const PhasePlan g = MakePlan(16 * 8, 4);
        CHECK(int(g.slot.size()) == 127 && g.maxError <= 1.0 / 32 + 1e-9, "x16 span 8 on the sixteenth grid: max error %.4f", g.maxError);
    }
    // the upscaler order's content hint: pinned setting wins, else the measured class (1 drawn = anime)
    CHECK(SrContentFor("", 0).anime == false && !SrContentFor("", 0).pinned, "measuring: live action, not pinned");
    CHECK(SrContentFor("auto", 1).anime && !SrContentFor("auto", 1).pinned, "measured drawn: anime");
    CHECK(!SrContentFor("", 3).anime && !SrContentFor("", 2).anime, "measured not drawn / CG class: live action");
    CHECK(SrContentFor("Anime", 3).anime && SrContentFor("Anime", 3).pinned && !SrContentFor("LIVE", 1).anime && SrContentFor("LIVE", 1).pinned, "pinned setting wins over the measurement");
    {
        const SrContent live = SrContentFor("", 0), pin = SrContentFor("live", 0);
        CHECK(SrContentRedo(live, 1, "auto", true), "chosen while measuring, then anime: set up again");
        CHECK(!SrContentRedo(live, 0, "auto", true) && !SrContentRedo(live, 3, "auto", true), "still measuring / live: no change");
        CHECK(!SrContentRedo(live, 1, "auto", false), "no super resolution running: nothing to change");
        CHECK(!SrContentRedo(pin, 1, "auto", true), "pinned: the measurement does not change it");
        CHECK(SrContentRedo(live, 1, "x2", true) && SrContentRedo(live, 1, "", true) && !SrContentRedo(live, 1, "4", true) && !SrContentRedo(live, 1, "artcnn", true) && !SrContentRedo(live, 1, "off", true),
              "only Auto's / x2's order follows the content");
        CHECK(SrContentRedo(SrContentFor("", 1), 3, "auto", true), "chosen for anime, then measured live: set up again");
    }
    const std::vector<float> f24 = { 2.0f, 4.0f };
    CHECK(DecideSr("auto", 1920, 1080, f24).factor == 2, "Auto SR 1080p -> x2");
    CHECK(DecideSr("auto", 1280, 720, f24).factor == 2, "Auto SR 720p -> x2");
    CHECK(DecideSr("auto", 3840, 2160, f24).factor == 0, "Auto SR 4K: off");
    CHECK(DecideSr("auto", 1920, 1080, {}).factor == 0, "Auto SR unavailable: off");
    CHECK(DecideSr("auto", 1920, 1080, f24, 1280).factor == 0, "Auto SR beyond the size limit: off");
    CHECK(DecideSr("off", 1280, 720, f24).factor == 0, "SR off");
    CHECK(DecideSr("x4", 640, 360, f24).factor == 4, "SR x4 asked");
    CHECK(DecideSr("4", 640, 360, { 2.0f }).factor == 0, "SR x4 asked, not offered: off");

    Ladder l; l.Init(24, true, 2);
    for (int i = 0; i < 100; ++i) l.Record(10);
    CHECK(l.Level() == 0 && l.SrActive() && l.Exponent() == 2, "fast pairs: full");
    int changes = 0;
    for (int i = 0; i < Ladder::kOverRun; ++i) changes += l.Record(80);
    CHECK(changes == 1 && l.Level() == 1 && !l.SrActive() && l.Exponent() == 2, "slow: drop SR first");
    for (int i = 0; i < Ladder::kOverRun - 1; ++i) l.Record(80);
    l.Record(5);   // one fast pair resets the run
    for (int i = 0; i < Ladder::kOverRun - 1; ++i) l.Record(80);
    CHECK(l.Level() == 1, "the run must be consecutive");
    l.Record(80);
    CHECK(l.Level() == 2 && l.Exponent() == 1, "then one phase");
    for (int i = 0; i < Ladder::kOverRun; ++i) l.Record(80);
    CHECK(l.Level() == 3 && l.Exponent() == 0, "then off");
    for (int i = 0; i < 200; ++i) l.Record(1);
    CHECK(l.Level() == 3, "never steps back up");
    Ladder n; n.Init(24, false, 1);
    for (int i = 0; i < Ladder::kOverRun; ++i) n.Record(80);
    CHECK(n.Level() == 3, "no SR, single phase: straight to off");
}

static void TestSelection()
{
    BackendProbe mac; mac.appleBuilt = true; mac.appleAvailable = true; mac.appleWhy = "VideoToolbox low-latency frame interpolation";
    auto c = SelectBackend("auto", mac);
    CHECK(c.ok && c.kind == BackendKind::Apple && std::string(BackendName(c.kind)) == "apple", "%s", c.why.c_str());
    mac.rifeAvailable = true;
    c = SelectBackend("auto", mac); CHECK(c.kind == BackendKind::Apple, "apple beats rife on a Mac: %s", c.why.c_str());
    c = SelectBackend("rife", mac); CHECK(c.kind == BackendKind::Rife, "rife asked");
    c = SelectBackend("portable", mac); CHECK(c.kind == BackendKind::Portable, "portable asked");
    c = SelectBackend("Apple", mac); CHECK(c.kind == BackendKind::Apple, "apple asked");
    BackendProbe vm; vm.appleBuilt = true; vm.appleAvailable = false; vm.appleWhy = "not supported";
    c = SelectBackend("auto", vm); CHECK(c.kind == BackendKind::Portable, "no VT interpolator: portable: %s", c.why.c_str());
    c = SelectBackend("apple", vm); CHECK(c.ok && c.kind == BackendKind::Portable && c.why.find("no VideoToolbox interpolator") != std::string::npos, "%s", c.why.c_str());
    BackendProbe lin;
    c = SelectBackend("apple", lin); CHECK(c.kind == BackendKind::Portable && c.why.find("macOS only") != std::string::npos, "%s", c.why.c_str());
    BackendProbe rtx; rtx.nvidiaBuilt = true; rtx.pushcoreLoaded = true; rtx.gpuFamily = 1; rtx.appleAvailable = true;
    c = SelectBackend("auto", rtx); CHECK(c.kind == BackendKind::Nvidia, "nvidia first");
    c = SelectBackend("metal", mac); CHECK(!c.ok, "unknown backend is an error");
    // VFG-EMA through pmml ahead of VideoToolbox only when this Mac's measurement shows it fits at x2 or more
    BackendProbe ml = mac; ml.mlBuilt = true; ml.mlAvailable = true;
    c = SelectBackend("auto", ml); CHECK(c.kind == BackendKind::Apple && !c.mlVfg && c.why.find("not measured yet") != std::string::npos, "unmeasured: apple: %s", c.why.c_str());
    ml.mlVfgK = 0;   // also the probe Enhance asks again with when MlCreate declined VFG-EMA for the clip (pushmpc_vs.cpp)
    c = SelectBackend("auto", ml); CHECK(c.kind == BackendKind::Apple && c.why.find("does not fit") != std::string::npos, "does not fit: apple: %s", c.why.c_str());
    ml.mlVfgK = 1;   // P791: VfgOnlyEstimate's x1 (display rate not above the clip's): say so, not "does not fit at x2"
    c = SelectBackend("auto", ml); CHECK(c.kind == BackendKind::Apple && c.why.find("x1 at this rate") != std::string::npos && c.why.find("does not fit") == std::string::npos, "x1: apple: %s", c.why.c_str());
    ml.mlVfgK = 0;
    ml.mlVfgK = 2;
    c = SelectBackend("auto", ml); CHECK(c.kind == BackendKind::Ml && c.mlVfg && c.interp == "vfg" && c.why.find("ahead of VideoToolbox") != std::string::npos, "fits: VFG-EMA: %s", c.why.c_str());
    c = SelectBackend("apple", ml); CHECK(c.kind == BackendKind::Apple && !c.mlVfg, "apple asked: apple");
    c = SelectBackend("ml", ml); CHECK(c.kind == BackendKind::Ml && !c.mlVfg, "ml asked: ml's own Auto");
    // the off switch wins over a measured fit
    ml.mlVfgOff = true;
    c = SelectBackend("auto", ml); CHECK(c.kind == BackendKind::Apple && !c.mlVfg && c.why.find("switched off") != std::string::npos, "off: apple: %s", c.why.c_str());
    ml.mlVfgOff = false;
    c = SelectBackend("auto", ml); CHECK(c.why.find(kVfgEmaName) != std::string::npos && c.why.find("Experimental") != std::string::npos, "user-facing name + mark: %s", c.why.c_str());
    CHECK(IsVfgEmaMethod("DmlVfg") && IsVfgEmaMethod("VFG-EMA") && IsVfgEmaMethod("vfgport") && IsVfgEmaMethod(" VfgEma ") && !IsVfgEmaMethod("VFG") && !IsVfgEmaMethod("PushFlow") && !IsVfgEmaMethod(""), "fg_method words");
    CHECK(VfgEmaLabel("webgpu") == std::string(kVfgEmaName) + " on webgpu (Experimental)", "label: %s", VfgEmaLabel("webgpu").c_str());
    // P746 (critic P730 item 5): the mark per EP: unmarked only where the gate ran here (cpu, dml, trt-rtx)
    CHECK(!VfgEmaExperimental("cpu") && !VfgEmaExperimental("dml") && !VfgEmaExperimental("trt-rtx") && VfgEmaLabel("trt-rtx") == std::string(kVfgEmaName) + " on trt-rtx",
          "label: measured EPs unmarked: %s", VfgEmaLabel("trt-rtx").c_str());
    CHECK(VfgEmaExperimental("webgpu") && VfgEmaExperimental("openvino") && VfgEmaExperimental("coreml") && VfgEmaExperimental("migraphx") &&
          VfgEmaExperimental("qnn") && VfgEmaExperimental("") && VfgEmaExperimental("cuda"), "label: unmeasured EPs and the Mac's empty EP marked");
    {   // P746 (c): a pinned VFG-EMA on the Mac: no "fits ... (measured)", the user's setting instead
        BackendProbe pm = ml; pm.mlVfgK = 2; pm.mlVfgPinned = true;
        const BackendChoice cp = SelectBackend("auto", pm);
        CHECK(cp.kind == BackendKind::Ml && cp.mlVfg && cp.why.find("your setting") != std::string::npos && cp.why.find("may not keep up") != std::string::npos &&
              cp.why.find("fits") == std::string::npos && cp.why.find("(measured)") == std::string::npos, "Mac pinned VFG-EMA text: %s", cp.why.c_str());
        pm.mlVfgPinned = false;
        CHECK(SelectBackend("auto", pm).why.find("fits on this Mac at x2 (measured)") != std::string::npos, "Mac measured fit text kept when not pinned");
        // P759: pinned and the measured row keeps up: "your setting (x2, measured)"; pinned at the x2 below real time: "may not keep up"
        pm.mlVfgPinned = true; pm.mlVfgFits = true;
        const std::string fit = SelectBackend("auto", pm).why;
        CHECK(fit.find("VFG-EMA is your setting (x2, measured)") != std::string::npos && fit.find("may not keep up") == std::string::npos && fit.find("fits") == std::string::npos,
              "Mac pinned VFG-EMA that fits: measured: %s", fit.c_str());
        pm.mlVfgFits = false;
        const std::string slow = SelectBackend("auto", pm).why;
        CHECK(slow.find("VFG-EMA is your setting (x2, may not keep up on this Mac)") != std::string::npos && slow.find("measured)") == std::string::npos,
              "Mac pinned VFG-EMA below real time: may not keep up: %s", slow.c_str());
    }
    {   // P746 (a): Linux NVIDIA without VFG: a pinned VFG-EMA wins over the optical-flow tier at any multiplier
        BackendProbe nv; nv.nvidiaBuilt = nv.pushcoreLoaded = true; nv.nvidiaNoFg = true; nv.gpuFamily = 4; nv.mlBuilt = nv.mlAvailable = true;
        nv.nvidiaNvof = true; nv.nvofK = 5; nv.mlK = 2;
        std::string w;
        CHECK(PickInterp(nv, &w) == "", "no pin: optical flow x5 beats pmml x2: %s", w.c_str());
        nv.mlVfgPinned = true;
        for (int k : { -1, 0, 1, 2, 3 }) {
            nv.mlK = k;
            CHECK(PickInterp(nv, &w) == "ml" && w.find("your setting") != std::string::npos && w.find(kVfgEmaName) != std::string::npos, "pinned VFG-EMA at mlK %d: ml: %s", k, w.c_str());
        }
        nv.mlAvailable = false;
        CHECK(PickInterp(nv, &w) == "", "pinned but no pmml runtime: optical flow: %s", w.c_str());
    }
    {   // P791: the Linux x1 check (MlMeasuredMultiplier's non-VFG path returns 1 when MlPassesThrough, before the cache)
        CHECK(MlPassesThrough(0, 50, 60) && MlPassesThrough(0, 60, 60), "Auto, 50 / 60 fps on 60 Hz: x1 (the clip passes through)");
        CHECK(!MlPassesThrough(0, 24, 60) && !MlPassesThrough(0, 23.976, 48), "Auto, 24 on 60 Hz / 23.976 on 48 Hz: not x1");
        CHECK(!MlPassesThrough(3, 60, 60) && !MlPassesThrough(0, 60, 0), "smoother 3 at 60 / 60, or the display unknown (x2): not x1");
        CHECK(MlPassesThrough(0, 0, 23.976) && !MlPassesThrough(0, 0, 48), "no rate: MlCreate's 23.976 (x1 on 23.976 Hz, x2 on 48 Hz)");
        // what the 1 does in PickInterp (Linux, no VFG): not pinned, no optical-flow fit -> pmml passes through; pinned: says x1
        BackendProbe nv; nv.nvidiaBuilt = nv.pushcoreLoaded = true; nv.nvidiaNoFg = true; nv.gpuFamily = 4; nv.mlBuilt = nv.mlAvailable = true;
        nv.nvidiaNvof = true; nv.nvofK = 1; nv.mlK = 1;
        std::string w;
        CHECK(PickInterp(nv, &w) == "ml" && w == "RIFE through pmml", "mlK 1, optical flow x1: pmml (passes through): %s", w.c_str());
        nv.mlVfgPinned = true;
        CHECK(PickInterp(nv, &w) == "ml" && w.find("x1 at this rate") != std::string::npos && w.find("no measured fit") == std::string::npos, "pinned, mlK 1: x1 at this rate: %s", w.c_str());
    }
    CHECK(VfgEmaSwitchedOff("1", "") && VfgEmaSwitchedOff("", "0") && VfgEmaSwitchedOff(" 1\n", "") && VfgEmaSwitchedOff("", " 0 "), "off: env 1 or setting 0");
    CHECK(!VfgEmaSwitchedOff("", "") && !VfgEmaSwitchedOff("0", "") && !VfgEmaSwitchedOff("", "1") && !VfgEmaSwitchedOff("yes", "off"), "not off: absent, env 0, setting 1 (never a bypass), other text");
    // P734: one VFG-EMA row rule for MlMeasuredMultiplier and MlCreate from the same fg_method (VfgRowsFor), the create-fail
    // retry (VfgRetryWithoutIt) and ml_backend + a VFG word (VfgPinOnBackend)
    CHECK(VfgRowsFor("PushFlow", false, true) == VfgRows::None && VfgRowsFor(" pushflow ", false, true) == VfgRows::None, "PushFlow argument: no VFG-EMA rows in the multiplier");
    CHECK(VfgRowsFor("VFG-EMA", false, true) == VfgRows::Pinned && VfgRowsFor("DmlVfg", false, false) == VfgRows::Pinned, "VFG pin argument: kept (no weights: MlCreate's error names it)");
    CHECK(VfgRowsFor("", false, true) == VfgRows::GatePassed && VfgRowsFor("", false, false) == VfgRows::None, "Auto: gate-passed rows; no weights: none");
    CHECK(VfgRowsFor("VFG-EMA", true, true) == VfgRows::None && VfgRowsFor("", false, true, false) == VfgRows::None, "off switch / policy off: none");
    CHECK(VfgRetryWithoutIt("vfg384", false, "") && !VfgRetryWithoutIt("balanced", false, ""), "Auto's VFG-EMA did not start: choose again; PushFlow failing: no retry");
    CHECK(!VfgRetryWithoutIt("vfg384", true, "") && !VfgRetryWithoutIt("vfg384", false, "vfg384"), "pinned (fg_method / ml_backend pin, ml_tier vfg*): the error stays");
    CHECK(VfgPinOnBackend("VFG-EMA", "dml", "", false) && VfgPinOnBackend("vfgport", "trt-rtx", "vfg448", false), "ml_backend + VFG word: the pin wins on that backend");
    CHECK(!VfgPinOnBackend("VFG-EMA", "", "", false) && !VfgPinOnBackend("PushFlow", "dml", "", false) && !VfgPinOnBackend("VFG-EMA", "dml", "balanced", false) && !VfgPinOnBackend("VFG-EMA", "dml", "", true), "no backend / PushFlow / explicit non-vfg tier / switched off: not this pin");
    // P739: a pinned VFG-EMA below real time routes to ml at x2 (VfgPinnedMultiplier); an ml_backend pin without a device
    // number matches the adapter in use, with one that device only (PinBackendMatches)
    CHECK(VfgPinnedMultiplier(0, false, true, true) == 2 && VfgPinnedMultiplier(3, true, true, true) == 3, "pinned, below real time + gate-passed row: x2; fits: the measured multiplier");
    CHECK(VfgPinnedMultiplier(0, false, false, true) == 0 && VfgPinnedMultiplier(0, false, true, false) == 0 && VfgPinnedMultiplier(-1, false, true, false) == -1, "Auto below real time / pinned without a gate-passed row: unchanged");
    // P770: a pin below real time runs MlCreate's pinK (the asked multiplier with a fixed setting); a fit stays the measured K
    CHECK(VfgPinnedMultiplier(0, false, true, true, 4) == 4 && VfgPinnedMultiplier(3, true, true, true, 4) == 3 && VfgPinnedMultiplier(0, false, true, false, 4) == 0, "pinned below real time: pinK; fit: measured; no gate-passed row: unchanged");
    {   // P770: the Mac's VFG-EMA rows (VfgOnlyRows) are MlCreate's: a pre-gate row it drops no longer changes the printed xK
        struct Cand { std::string tier; std::string variant; };
        struct Res { bool ok; Cand candidate; };
        auto tiers = [](const std::vector<Res>& r) { std::string s; for (const auto& x : r) s += x.candidate.tier + " "; return s; };
        const std::vector<Res> mix = { { true, { "balanced", "" } }, { true, { "vfg16", "default" } }, { true, { "vfg17", "" } }, { false, { "vfg18", "default" } } };
        auto r = mix; VfgOnlyRows(&r, true);
        CHECK(tiers(r) == "vfg16 vfg18 ", "pinned: vfg* only, pre-gate vfg17 dropped, failed-gate vfg18 kept (choose skips it): %s", tiers(r).c_str());
        auto s = mix; s[2].candidate.variant = "default"; VfgOnlyRows(&s, true);
        CHECK(tiers(s) == "vfg16 vfg17 vfg18 ", "sensitivity: vfg17 with its gate variant: kept: %s", tiers(s).c_str());
        r = mix; VfgOnlyRows(&r, false);
        CHECK(tiers(r) == "vfg16 ", "not pinned: gate-passed vfg* only: %s", tiers(r).c_str());
        r = { { true, { "vfg17", "" } } }; VfgOnlyRows(&r, true);
        CHECK(r.empty(), "pinned, only a pre-gate row: none (the multiplier reads -1, not measured since the gate)");
    }
    {   // P830: VFG-EMA alone through the mpv-native ml engine (the Mac's module Auto and the IINA bridge, ahead of VideoToolbox)
        CHECK(VfgOnlyBlock("", false, false, false).empty() && VfgOnlyBlock("VFG-EMA", false, false, false).empty(), "vfg only: Auto and a VFG pin may run");
        CHECK(VfgOnlyBlock("", true, false, false).find("switched off") != std::string::npos, "vfg only: switched off blocks");
        CHECK(!VfgOnlyBlock("PushFlow", false, false, false).empty(), "vfg only: fg_method PushFlow keeps it out (VfgEmaInAuto)");
        CHECK(!VfgOnlyBlock("", false, true, false).empty() && VfgOnlyBlock("VFG-EMA", false, true, true).empty(), "vfg only: ml_backend without a VFG word blocks, with one runs");
        CHECK(VfgOnlyAccepts("vfg16", 2) && VfgOnlyAccepts("vfg17", 8) && !VfgOnlyAccepts("vfg16", 1) && !VfgOnlyAccepts("balanced", 4) && !VfgOnlyAccepts("", 2),
              "vfg only: a vfg* tier at x2+ only (PushFlow or x1: the next engine)");
        CHECK(BridgeTriesVfgFirst(2, "") && BridgeTriesVfgFirst(10, "") && !BridgeTriesVfgFirst(1, "") && !BridgeTriesVfgFirst(4, "apple"),
              "IINA bridge: VFG-EMA first at x2+, not at x1 nor with a forced engine");
    }
    {   // P783: the Mac's whole VFG-EMA estimate (VfgOnlyEstimate, MlMeasuredMultiplier's vfgOnly body) = what MlCreate runs
        struct Cand { std::string tier, variant, backend; };
        struct Res { bool ok; Cand candidate; double perT; };   // cost at m: (m - 1) x perT (pmml's per-t form, no pack)
        struct Ch { bool ok = false; int multiplier = 1; };
        auto cost = [](const Res& x, int m) { return (m - 1) * x.perT; };
        // pmml::choose's loop: from max(2, wantK) down to 2, the best rank (vfg* all equal) then the cheaper, within 0.8 of the frame
        auto choose = [&](const std::vector<Res>& rs, double fps, int wantK) {
            Ch c; const double budget = 0.8 * 1000.0 / fps;
            for (int m = std::max(2, wantK); m >= 2; --m) {
                const Res* pick = nullptr;
                for (const auto& x : rs) if (x.ok && cost(x, m) <= budget && (!pick || cost(x, m) < cost(*pick, m))) pick = &x;
                if (pick) { c.ok = true; c.multiplier = m; return c; }
            }
            return c;
        };
        auto rank = [](const Cand&) { return 16; };
        auto est = [&](const std::vector<Res>& rs, const VfgOnlyAsk& q, bool* fits = nullptr) {
            return VfgOnlyEstimate(rs, q, choose, [&](const Res& x) { return x.candidate.backend == q.reqBackend; }, rank, cost, fits);
        };
        const std::vector<Res> fast = { { true, { "vfg384", "default", "coreml" }, 2.0 } };    // fits x5 at 24 fps (budget 33.3 ms)
        const std::vector<Res> slow = { { true, { "vfg384", "default", "coreml" }, 100.0 } };  // fits nothing
        VfgOnlyAsk q; q.fps = 24; q.displayHz = 120; q.method = "Auto";
        bool fits = false;
        CHECK(est(fast, q, &fits) == 5 && fits, "Auto, a fit at 24 fps on 120 Hz: x5 measured");
        // (1a) Auto without VFG-EMA's weights: MlCreate drops its rows and declines -> -1; arm: the pin keeps its rows
        q.weightsFound = false;
        CHECK(est(fast, q) == -1, "Auto, weights missing: -1 (MlCreate declines: VideoToolbox)");
        q.pinned = true; q.method = "VFG-EMA";
        CHECK(est(fast, q) == 5, "pinned, weights missing: the pin still runs (MlCreate does not drop a pin's rows)");
        q.pinned = false; q.method = "Auto"; q.weightsFound = true;
        // (1b) ml_backend set: MlCreate skips choose; a VFG word runs its best gate-passed row there at pinK (x2), not x5
        q.method = "VFG-EMA"; q.reqBackend = "coreml";
        CHECK(est(fast, q, &fits) == 2 && fits, "ml_backend + VFG word, a gate-passed row there: pinK x2 (keeps up), not choose's x5");
        q.fixedK = 3;
        CHECK(est(slow, q, &fits) == 3 && !fits, "ml_backend + VFG word, smoother 3, below real time: x3, may not keep up");
        q.fixedK = 0;
        q.reqBackend = "webgpu";
        CHECK(est(fast, q) == 0, "ml_backend + VFG word, no row on that backend: 0 (MlCreate runs PushFlow there, not VFG-EMA)");
        q.reqBackend = "coreml"; q.method = "Auto";
        CHECK(est(fast, q) == 0, "ml_backend without a VFG word: 0 (PushFlow on that backend)");
        q.method = "VFG-EMA"; q.reqTier = "balanced";
        CHECK(est(fast, q) == 0, "ml_backend + VFG word + ml_tier balanced: 0 (that tier, not VFG-EMA)");
        q.reqTier.clear(); q.reqBackend.clear(); q.method = "Auto";
        // (2) x1: MlCreate passes the clip through at wantK <= 1 (choose would start at x2)
        q.fps = 50; q.displayHz = 60;
        CHECK(est(fast, q) == 1, "Auto, 50 fps on 60 Hz: x1 pass-through (without the rule CadenceK(2, 50, 60) = 2)");
        q.fps = 60; q.pinned = true; q.method = "VFG-EMA";
        CHECK(est(slow, q) == 1, "pinned, 60 fps on 60 Hz, below real time: x1 pass-through (without the rule: pinK 2)");
        q.fps = 24; q.displayHz = 120;
        // (5) the pinned rules through the estimate: below real time + a gate-passed row = pinK; only pre-gate rows = -1
        CHECK(est(slow, q, &fits) == 2 && !fits, "pinned below real time: x2, may not keep up");
        const std::vector<Res> preGate = { { true, { "vfg384", "", "coreml" }, 2.0 } };
        CHECK(est(preGate, q) == -1, "pinned, only a pre-gate row: -1 (MlCreate fails: not measured since the gate)");
        q.pinned = false; q.method = "Auto";
        CHECK(est(preGate, q) == -1, "Auto, only a pre-gate row: -1");
    }
    {
        struct B { std::string runtime, flavor, ep; int device = 0; };
        const B parsedShort{ "ort", "directml", "dml", 0 }, row0{ "ort", "directml", "dml", 0 }, row1{ "ort", "directml", "dml", 1 }, trt1{ "ort", "nv", "trt-rtx", 1 };
        CHECK(PinBackendMatches("dml", parsedShort, row1, 1) && !PinBackendMatches("dml", parsedShort, row0, 1), "no device number: the adapter in use (1), not a parsed 0");
        CHECK(PinBackendMatches("ort:directml:dml", parsedShort, row1, 1) && PinBackendMatches("dml", parsedShort, row0, 0), "three parts (no device) / in use 0: matched");
        const B parsed1{ "ort", "directml", "dml", 1 };
        CHECK(PinBackendMatches("ort:directml:dml:0", parsedShort, row0, 1) && !PinBackendMatches("ort:directml:dml:0", parsedShort, row1, 1) && PinBackendMatches("ort:directml:dml:1", parsed1, row1, 0), "a device number: that device only, whatever is in use");
        CHECK(!PinBackendMatches("dml", parsedShort, trt1, 1), "another EP: never");
    }
    // fg_method and VFG-EMA's candidates (ApplyVfgMethod / BestGatePassed: the native mpv ml engines' rule, as ml_vs.cpp).
    // Each row has a sensitivity arm: the same input with one thing wrong must give a different answer.
    {
        struct Cand { std::string tier; int rank; std::string variant; };
        struct Res { bool ok; Cand candidate; double ms = 0; };   // ms: the measured cost (BestGatePassed's tie-break)
        const std::vector<Res> all = { { true, { "fast", 5, "" } }, { true, { "balanced", 6, "" } }, { true, { "vfg16", 16, "default" } }, { false, { "vfg18", 18, "default" } } };
        {   // P680: a pre-gate cache row (ok, no variant: written before the gate existed) never counts as gate-passed
            std::vector<Res> pre = { { true, { "balanced", 6, "" } }, { true, { "vfg17", 17, "" } } };
            ApplyVfgMethod(&pre, "Auto", false, false, 1920, 1080, true);
            CHECK(pre.size() == 1 && pre[0].candidate.tier == "balanced", "pre-gate vfg row, policy on: dropped (%zu)", pre.size());
            pre = { { true, { "balanced", 6, "" } }, { true, { "vfg17", 17, "default" } } };
            ApplyVfgMethod(&pre, "Auto", false, false, 1920, 1080, true);
            CHECK(pre.size() == 2, "sensitivity: same row with its gate variant, policy on: kept (%zu)", pre.size());
            CHECK(!VfgGatePassed(Res{ true, { "vfg17", 17, "" } }) && VfgGatePassed(Res{ true, { "vfg17", 17, "default" } }) && !VfgGatePassed(Res{ false, { "vfg17", 17, "default" } }), "VfgGatePassed: ok AND a variant");
        }
        auto hasVfg = [](const std::vector<Res>& r) { for (const auto& x : r) if (x.candidate.tier.rfind("vfg", 0) == 0) return true; return false; };
        auto onlyVfg = [](const std::vector<Res>& r) { for (const auto& x : r) if (x.candidate.tier.rfind("vfg", 0) != 0) return false; return !r.empty(); };
        auto rank = [](const Cand& c) { return c.rank; };
        auto cost = [](const Res& x) { return x.ms; };
        // pin: only vfg* stay (Auto's choose cannot pick the faster PushFlow), the gate-passed best is vfg16 (vfg18 failed its gate)
        auto r = all; auto p = ApplyVfgMethod(&r, "VFG-EMA", false, false, 1920, 1080);
        CHECK(p.pinned && p.error.empty() && onlyVfg(r) && r.size() == 2, "pin: only vfg* kept (%zu)", r.size());
        const Res* b = BestGatePassed(r, rank, cost);
        CHECK(b && b->candidate.tier == "vfg16", "pin: best gate-passed vfg16: %s", b ? b->candidate.tier.c_str() : "none");
        {   // P685: pinned, a pre-gate row (ok, no variant) with the highest rank is never the pick; the same row with its variant is
            std::vector<Res> pre = { { true, { "vfg16", 16, "default" }, 5 }, { true, { "vfg17", 17, "" }, 5 } };
            b = BestGatePassed(pre, rank, cost);
            CHECK(b && b->candidate.tier == "vfg16", "pin: pre-gate vfg17 skipped: %s", b ? b->candidate.tier.c_str() : "none");
            pre[1].candidate.variant = "default";
            b = BestGatePassed(pre, rank, cost);
            CHECK(b && b->candidate.tier == "vfg17", "sensitivity: vfg17 with its gate variant: %s", b ? b->candidate.tier.c_str() : "none");
            // equal rank (the three VFG-EMA sizes): the cheapest; flip arm: costs reversed -> the pick follows the cost
            std::vector<Res> tie = { { true, { "vfg540", 16, "default" }, 9 }, { true, { "vfg448", 16, "default" }, 4 }, { true, { "vfg384", 16, "default" }, 6 } };
            b = BestGatePassed(tie, rank, cost);
            CHECK(b && b->candidate.tier == "vfg448", "rank tie: cheapest vfg448: %s", b ? b->candidate.tier.c_str() : "none");
            tie[0].ms = 4; tie[1].ms = 9;
            b = BestGatePassed(tie, rank, cost);
            CHECK(b && b->candidate.tier == "vfg540", "flip: costs reversed -> vfg540: %s", b ? b->candidate.tier.c_str() : "none");
        }
        {   // P691 held-pair bypass (mpv-native ML engines): true -> the nearer original, false -> the generator. Real 16-bit
            // plane buffers 64x32 4:2:0 at 8- and 10-bit code ranges
            for (int bits : { 8, 10 }) {
                const int W = 64, H = 32, top = (1 << bits) - 1;
                std::vector<uint16_t> A[3], B[3];
                for (int i = 0; i < 3; ++i) {
                    const int w = i ? W / 2 : W, h = i ? H / 2 : H;
                    A[i].resize(size_t(w) * h);
                    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) A[i][size_t(y) * w + x] = uint16_t((x * top / (w - 1) + y) % (top + 1) / 2 + 1);   // a ramp, codes >= 1
                }
                auto held = [&](unsigned maxCodes = kHeldPairMaxCodes) {
                    const uint16_t* const a[3] = { A[0].data(), A[1].data(), A[2].data() };
                    const uint16_t* const b[3] = { B[0].data(), B[1].data(), B[2].data() };
                    const size_t n[3] = { A[0].size(), A[1].size(), A[2].size() };
                    return HeldPair(a, b, n, maxCodes);
                };
                for (int i = 0; i < 3; ++i) B[i] = A[i];
                CHECK(held(), "held pair %d-bit: identical -> original", bits);
                for (int i = 0; i < 3; ++i) for (size_t x = 0; x < B[i].size(); ++x) B[i][x] = uint16_t(A[i][x] + ((x & 1) ? 1 : -1));
                CHECK(held(), "held pair %d-bit: every sample +-1 code -> original", bits);
                CHECK(!held(0), "threshold arm %d-bit: the same +-1 pair at 0 codes -> generated", bits);
                for (int i = 0; i < 3; ++i) B[i] = A[i];
                B[2][B[2].size() - 1] += 2;
                CHECK(!held(), "sensitivity %d-bit: one V sample +2 -> generated", bits);
                for (int i = 0; i < 3; ++i) {   // a moving pair: the ramp shifted by 1 px
                    const int w = i ? W / 2 : W;
                    for (size_t x = 0; x < B[i].size(); ++x) B[i][x] = (x % w) ? A[i][x - 1] : A[i][x];
                }
                CHECK(!held(), "moving pair %d-bit: ramp shifted 1 px -> generated", bits);
            }
            CHECK(kHeldPairMaxCodes == 1, "held-pair threshold 1 code");
            CHECK(RegionRepairForTier("balanced") && RegionRepairForTier("fast") && RegionRepairForTier("") && !RegionRepairForTier("vfg384") && !RegionRepairForTier("vfg448"),
                  "P750: the VS route's held-drawing repair is off for VFG-EMA tiers only");
        }
        {   // P691: pinned, a pre-gate row (ok, no variant) never runs, even when it fits; failed-gate rows (ok false) stay
            std::vector<Res> pin = { { true, { "balanced", 6, "" } }, { true, { "vfg16", 16, "default" } }, { true, { "vfg17", 17, "" } }, { false, { "vfg18", 18, "default" } } };
            auto pp = ApplyVfgMethod(&pin, "VFG-EMA", false, false, 1920, 1080);
            CHECK(pp.pinned && pp.error.empty() && pin.size() == 2 && pin[0].candidate.tier == "vfg16" && pin[1].candidate.tier == "vfg18", "pin: pre-gate vfg17 dropped, vfg16 + vfg18 kept (%zu)", pin.size());
            pin = { { true, { "vfg16", 16, "default" } }, { true, { "vfg17", 17, "default" } } };
            pp = ApplyVfgMethod(&pin, "VFG-EMA", false, false, 1920, 1080);
            CHECK(pp.error.empty() && pin.size() == 2, "flip: vfg17 with its gate variant kept (%zu)", pin.size());
            pin = { { true, { "balanced", 6, "" } }, { true, { "vfg17", 17, "" } } };
            pp = ApplyVfgMethod(&pin, "VFG-EMA", false, false, 1920, 1080);
            CHECK(pp.pinned && pin.empty() && pp.error.find("before its correctness gate") != std::string::npos, "pin, only a pre-gate row: an error, never an empty list without one: %s", pp.error.c_str());
            pin = { { true, { "balanced", 6, "" } } };
            pp = ApplyVfgMethod(&pin, "VFG-EMA", false, false, 1920, 1080);
            CHECK(pp.pinned && pp.error.find("is not measured at") != std::string::npos, "sensitivity: no vfg row at all -> not measured: %s", pp.error.c_str());
        }
        for (const char* wd : { "DmlVfg", "vfgema", " VfgPort ", "vfg-ema" }) { r = all; p = ApplyVfgMethod(&r, wd, false, false, 1920, 1080); CHECK(p.pinned && onlyVfg(r), "pin word %s", wd); }
        // P665: Auto (no pin word) keeps vfg* only under the Auto policy and only gate-passed ones; the policy is on (P725)
        r = all; p = ApplyVfgMethod(&r, "Auto", false, false, 1920, 1080);
        CHECK(!p.pinned && r.size() == 3 && hasVfg(r), "Auto, default policy (on): gate-passed vfg16 kept, failed vfg18 dropped (%zu)", r.size());
        r = all; p = ApplyVfgMethod(&r, "Auto", false, false, 1920, 1080, false);
        CHECK(!p.pinned && !hasVfg(r) && r.size() == 2, "sensitivity: Auto, policy off: vfg* dropped (%zu)", r.size());
        r = all; p = ApplyVfgMethod(&r, "VFG", false, false, 1920, 1080);
        CHECK(!p.pinned && hasVfg(r), "'VFG' is not a pin word: Auto (policy on) keeps vfg16");
        r = all; p = ApplyVfgMethod(&r, "VFG", false, false, 1920, 1080, false);
        CHECK(!p.pinned && !hasVfg(r), "sensitivity: 'VFG', policy off: Auto without vfg*");
        // pin + off switch: off wins (vfg* dropped, not pinned, a note)
        r = all; p = ApplyVfgMethod(&r, "DmlVfg", true, false, 1920, 1080);
        CHECK(!p.pinned && p.error.empty() && !hasVfg(r) && r.size() == 2 && p.note.find("switched off") != std::string::npos, "pin + off: off wins: %s", p.note.c_str());
        r = all; p = ApplyVfgMethod(&r, "DmlVfg", false, false, 1920, 1080);
        CHECK(p.pinned && hasVfg(r) && p.note.empty(), "sensitivity: same pin, off false: pinned");
        r = all; p = ApplyVfgMethod(&r, "", true, false, 1920, 1080);
        CHECK(!p.pinned && !hasVfg(r) && r.size() == 2 && p.note.empty(), "off alone: vfg* dropped, no note");
        // PushFlow: no vfg*, never pinned
        r = all; p = ApplyVfgMethod(&r, "PushFlow", false, false, 1920, 1080);
        CHECK(!p.pinned && !hasVfg(r) && r.size() == 2, "PushFlow: vfg* dropped (%zu)", r.size());
        r = all; p = ApplyVfgMethod(&r, " pushflow ", false, false, 1920, 1080);
        CHECK(!hasVfg(r), "PushFlow any case / spaces");
        r = all; p = ApplyVfgMethod(&r, "PushFlowX", false, false, 1920, 1080, true);
        CHECK(hasVfg(r) && r.size() == 3, "sensitivity: another word, policy on, keeps gate-passed vfg*");
        r = all; p = ApplyVfgMethod(&r, "PushFlow", false, false, 1920, 1080, true);
        CHECK(!p.pinned && !hasVfg(r) && r.size() == 2, "(iv) PushFlow, policy on: never vfg*");
        // pinned but unmeasured at this size: the VapourSynth route's failure message
        std::vector<Res> pf = { { true, { "fast", 5, "" } } };
        p = ApplyVfgMethod(&pf, "VfgPort", false, false, 1280, 720);
        CHECK(p.pinned && pf.empty() && p.error == std::string("fg_method VfgPort: ") + kVfgEmaName + " is not measured at 1280x720 (pmml_cli auto with the weights installed)", "pin unmeasured: %s", p.error.c_str());
        r = all; p = ApplyVfgMethod(&r, "VfgPort", false, false, 1280, 720);
        CHECK(p.error.empty(), "sensitivity: measured: no error");
        // pinned, measured, none passed its gate: nullptr and the VapourSynth route's message
        std::vector<Res> bad = { { false, { "vfg16", 16, "default" } } };
        CHECK(BestGatePassed(bad, rank, cost) == nullptr, "no gate-passed candidate: none");
        CHECK(VfgPinNoGateMessage("DmlVfg", "x") == std::string("fg_method DmlVfg: no measurement of ") + kVfgEmaName + " passed its correctness gate (x)", "no-gate message");
        // ml_backend asked: the pin does not apply (as ml_vs.cpp: vfgPinned needs no ml_backend)
        r = all; p = ApplyVfgMethod(&r, "VFG-EMA", false, true, 1920, 1080);
        CHECK(!p.pinned && r.size() == 3 && hasVfg(r), "ml_backend asked: pin not applied (Auto policy on: gate-passed vfg16 kept, %zu)", r.size());
        r = all; p = ApplyVfgMethod(&r, "VFG-EMA", false, true, 1920, 1080, false);
        CHECK(!p.pinned && !hasVfg(r) && r.size() == 2, "sensitivity: ml_backend asked, policy off: vfg* dropped (%zu)", r.size());
        // P665 rows: Auto's pick (best rank among ok, as pmml::choose when all fit) on the same fixtures
        auto pick = [](const std::vector<Res>& v) { const Res* q = nullptr; for (const auto& x : v) if (x.ok && (!q || x.candidate.rank > q->candidate.rank)) q = &x; return q ? q->candidate.tier : std::string("none"); };
        const std::vector<Res> noVfgFix = { { true, { "fast", 5 } }, { true, { "balanced", 6 } } };
        const std::vector<Res> failedFix = { { true, { "fast", 5 } }, { true, { "balanced", 6 } }, { false, { "vfg18", 18 } } };
        for (bool pol : { false, true }) {
            // (i) gate absent / failed: the pick is today's (the vfg-free one)
            r = noVfgFix; ApplyVfgMethod(&r, "", false, false, 1920, 1080, pol);
            CHECK(pick(r) == pick(noVfgFix) && pick(r) == "balanced", "(i) gate absent, policy %d: %s", int(pol), pick(r).c_str());
            r = failedFix; ApplyVfgMethod(&r, "", false, false, 1920, 1080, pol);
            CHECK(pick(r) == pick(failedFix) && pick(r) == "balanced", "(i) gate failed, policy %d: %s", int(pol), pick(r).c_str());
            // (iii) pin: VFG-EMA whatever the policy
            r = all; p = ApplyVfgMethod(&r, "VFG-EMA", false, false, 1920, 1080, pol);
            CHECK(p.pinned && onlyVfg(r) && BestGatePassed(r, rank, cost) && BestGatePassed(r, rank, cost)->candidate.tier == "vfg16", "(iii) pin, policy %d", int(pol));
            // (iv) PushFlow: never
            r = all; p = ApplyVfgMethod(&r, "PushFlow", false, false, 1920, 1080, pol);
            CHECK(!hasVfg(r) && pick(r) == "balanced", "(iv) PushFlow, policy %d", int(pol));
        }
        // (ii) gate passed: eligible and labelled only under the policy (the default since P725); policy off keeps the PushFlow pick
        r = all; ApplyVfgMethod(&r, "", false, false, 1920, 1080);
        CHECK(pick(r) == "vfg16" && VfgEmaLabel("webgpu").find("(Experimental)") != std::string::npos, "(ii) gate passed, default policy (on): vfg16 picked + Experimental: %s", pick(r).c_str());
        r = all; ApplyVfgMethod(&r, "", false, false, 1920, 1080, false);
        CHECK(pick(r) == "balanced", "(ii') gate passed, policy off: not eligible: %s", pick(r).c_str());
        CHECK(kVfgEmaAutoEligible, "Auto policy on (P725: gate-passed rows only, every PC gates before a row counts)");
        CHECK(VfgEmaInAuto("") && VfgEmaInAuto("Auto") && !VfgEmaInAuto("PushFlow") && !VfgEmaInAuto(" pushflow ") && VfgEmaInAuto("VFG-EMA") && VfgEmaInAuto(" dmlvfg "), "VfgEmaInAuto, default policy: on, never with PushFlow");
        CHECK(!VfgEmaInAuto("", false) && !VfgEmaInAuto("PushFlow", false) && VfgEmaInAuto("VFG-EMA", false) && VfgEmaInAuto("PushFlowX", true), "sensitivity: VfgEmaInAuto policy off: pin only; another word, policy on: in");
        CHECK(IsPushFlowMethod(" PUSHFLOW ") && !IsPushFlowMethod("PushFlowX") && !IsPushFlowMethod(""), "PushFlow word: any case, spaces ignored, exact");
    }
    ml.appleAvailable = false;
    c = SelectBackend("auto", ml); CHECK(c.kind == BackendKind::Ml && c.mlVfg, "no VT interpolator, VFG-EMA fits: %s", c.why.c_str());
    ml.mlVfgK = -1;
    c = SelectBackend("auto", ml); CHECK(c.kind == BackendKind::Ml && !c.mlVfg && c.why.find("ml (pmml)") != std::string::npos, "no VT interpolator, unmeasured: ml (pmml): %s", c.why.c_str());
    BackendProbe win; win.mlBuilt = true; win.mlAvailable = true; win.mlVfgK = 4;
    c = SelectBackend("auto", win); CHECK(c.kind == BackendKind::Ml && !c.mlVfg, "not a Mac: the macOS rule does not apply: %s", c.why.c_str());
    BackendProbe rtxMl = rtx; rtxMl.appleBuilt = true; rtxMl.mlBuilt = true; rtxMl.mlAvailable = true; rtxMl.mlVfgK = 4;
    c = SelectBackend("auto", rtxMl); CHECK(c.kind == BackendKind::Nvidia, "pushcore still first");
}

static void PutU32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); }
static void PutF32(std::vector<uint8_t>& v, float f) { uint32_t x; std::memcpy(&x, &f, 4); PutU32(v, x); }
static std::vector<uint8_t> Serialize(const NnModel& m)
{
    std::vector<uint8_t> v = { 'P', 'M', 'N', 'N' };
    PutU32(v, 1); PutU32(v, uint32_t(m.layers.size()));
    for (auto& l : m.layers) {
        PutU32(v, uint32_t(l.cin)); PutU32(v, uint32_t(l.cout)); PutU32(v, l.flags); PutF32(v, l.lo); PutF32(v, l.hi);
        for (float f : l.w) PutF32(v, f);
        for (float f : l.b) PutF32(v, f);
    }
    return v;
}

static void TestNn()
{
    // layer 0: 1 -> 4, channel c = 0.1 (c + 1) * centre tap, saved as the skip; layer 1: 4 -> 4, all-ones 3x3 on
    // channel 0 only into output channel 0 (tests the zero padding), ReLU on a negative bias for channel 3;
    // layer 2: 4 -> 4 identity + the skip, final (depth-to-space, clip to [0, 1])
    NnModel m;
    NnLayer a; a.cin = 1; a.cout = 4; a.flags = NnLayer::kSaveSkip; a.w.assign(36, 0); a.b.assign(4, 0);
    for (int c = 0; c < 4; ++c) a.w[size_t(c) * 9 + 4] = 0.1f * float(c + 1);
    NnLayer b; b.cin = 4; b.cout = 4; b.flags = NnLayer::kRelu; b.w.assign(144, 0); b.b = { 0, 0, 0, -5 };
    for (int t = 0; t < 9; ++t) b.w[size_t(0 * 4 + 0) * 9 + size_t(t)] = 1.0f;
    for (int c = 1; c < 4; ++c) b.w[size_t(c * 4 + c) * 9 + 4] = 1.0f;
    NnLayer f; f.cin = 4; f.cout = 4; f.flags = NnLayer::kFinal | NnLayer::kAddSkip; f.w.assign(144, 0); f.b.assign(4, 0);
    for (int c = 0; c < 4; ++c) f.w[size_t(c * 4 + c) * 9 + 4] = 1.0f;
    m.layers = { a, b, f };
    const auto bytes = Serialize(m);
    NnModel p; std::string err;
    CHECK(p.Parse(bytes.data(), bytes.size(), err), "parse: %s", err.c_str());
    CHECK(p.layers.size() == 3 && p.Parameters() == m.Parameters(), "parsed sizes");
    NnModel bad; auto trunc = bytes; trunc.resize(trunc.size() - 3);
    CHECK(!bad.Parse(trunc.data(), trunc.size(), err), "truncated file refused");
    const int w = 5, h = 4;
    std::vector<float> in(size_t(w * h), 1.0f), out(size_t(4 * w * h));
    NnReference(p, in.data(), w, h, out.data(), 2);
    auto at = [&](int x, int y) { return out[size_t(y) * size_t(2 * w) + size_t(x)]; };
    // interior pixel (2, 1): channel 0 = 9 taps x 0.1 + skip 0.1 = 1.0 (clip); channel 1 = 0.2 + 0.2; channel 2 =
    // 0.3 + 0.3; channel 3 = relu(0.4 - 5) = 0, + skip 0.4
    CHECK(std::fabs(at(4, 2) - 1.0f) < 1e-5f, "DCR (0,0) = channel 0 (clipped): %f", at(4, 2));
    CHECK(std::fabs(at(5, 2) - 0.4f) < 1e-5f, "DCR (0,1) = channel 1: %f", at(5, 2));
    CHECK(std::fabs(at(4, 3) - 0.6f) < 1e-5f, "DCR (1,0) = channel 2: %f", at(4, 3));
    CHECK(std::fabs(at(5, 3) - 0.4f) < 1e-5f, "DCR (1,1) = channel 3 after ReLU + skip: %f", at(5, 3));
    // corner (0, 0): channel 0 sees 4 taps (zero padding): 0.4 + skip 0.1
    CHECK(std::fabs(at(0, 0) - 0.5f) < 1e-5f, "zero padding at the corner: %f", at(0, 0));
    std::vector<float> o2 = out; o2[7] += 0.01f;
    const double ps = PsnrUnit(out.data(), o2.data(), out.size());
    CHECK(ps > 55 && ps < 70, "PSNR of one small difference: %.2f", ps);
}

static void TestRecovery()
{
    // a smooth 10-bit gradient (codes 300..360 over 256 px: banding territory) panning 3.5 px per frame
    const int w = 256, h = 16;
    const double pan = 3.5;
    auto truth = [&](double x) { return 300.0 + 60.0 * std::clamp(x, 0.0, double(w - 1)) / double(w - 1); };
    auto plane = [&](double shift) {
        Plane16 p; p.w = w; p.h = h; p.v.resize(size_t(w * h));
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) p.v[size_t(y * w + x)] = uint16_t(std::lround(truth(x - shift)));
        return p;
    };
    const Plane16 A = plane(0), B = plane(pan);
    for (float t : { 0.25f, 0.5f, 0.75f }) {
        Plane16 T = plane(pan * t), G8; G8.w = w; G8.h = h; G8.v.resize(T.v.size());
        for (size_t i = 0; i < T.v.size(); ++i) G8.v[i] = uint16_t(To8(T.v[i]));   // an ideal 8-bit interpolator
        std::vector<float> fx(size_t(w * h), float(pan)), fy(size_t(w * h), 0.f);
        Plane16 R, R0;
        RecoverTenBitPlane(A, B, G8, fx, fy, t, R);
        RecoverTenBitPlane(A, B, G8, {}, {}, t, R0);   // no flow
        double e8 = 0, er = 0, e0 = 0; int maxr = 0, n = 0;
        for (int y = 2; y < h - 2; ++y) for (int x = 8; x < w - 8; ++x) {
            const size_t i = size_t(y * w + x);
            e8 += std::fabs(4.0 * G8.v[i] - T.v[i]); er += std::fabs(double(R.v[i]) - T.v[i]); e0 += std::fabs(double(R0.v[i]) - T.v[i]);
            maxr = std::max(maxr, std::abs(int(R.v[i]) - int(T.v[i]))); ++n;
        }
        e8 /= n; er /= n; e0 /= n;
        std::printf("recovery t=%.2f: mean error 8-bit %.3f, recovered %.3f (no flow %.3f), max %d codes\n", t, e8, er, e0, maxr);
        CHECK(er < 0.6 * e8, "t=%.2f: recovered mean error %.3f codes vs plain 8-bit %.3f", t, er, e8);
        CHECK(maxr <= 2, "t=%.2f: recovered max error %d codes", t, maxr);
        CHECK(e0 <= e8 + 0.5, "t=%.2f: without flow never much worse than 8-bit (%.3f vs %.3f)", t, e0, e8);
    }
    CHECK(Residual(1023) == 3 && Residual(2) == -2 && Residual(1) == 1 && To8(1023) == 255, "residual range");
}

// the temporal noise filter's setting: Auto and absent are off (grain is picture), On takes the strength names or 0..1
static void TestDenoise()
{
    CHECK(!DecideDenoise("auto", "").on, "Auto is off");
    CHECK(!DecideDenoise("", "strong").on, "absent is off");
    CHECK(!DecideDenoise("Off", "strong").on, "Off");
    const DenoisePick on = DecideDenoise("On", "");
    CHECK(on.on && std::fabs(on.strength - 0.5f) < 1e-6f, "On without a strength: balanced 0.5 (%.2f)", double(on.strength));
    CHECK(std::fabs(DecideDenoise("on", "Subtle").strength - 0.25f) < 1e-6f, "subtle 0.25");
    CHECK(std::fabs(DecideDenoise("on", "STRONG").strength - 0.75f) < 1e-6f, "strong 0.75");
    CHECK(std::fabs(DecideDenoise("1", "0.9").strength - 0.9f) < 1e-6f, "a number");
    CHECK(std::fabs(DecideDenoise("on", "7").strength - 1.0f) < 1e-6f, "clamped to 1");
    CHECK(std::fabs(DecideDenoise("on", "junk").strength - 0.5f) < 1e-6f, "junk keeps balanced");
    CHECK(!DecideDenoise("on", "0").on, "strength 0 is off");
}

static void TestSrOrder()
{
    SrInputs in; in.w = 1920; in.h = 1080; in.editing = true; in.artcnn32 = in.artcnn16 = true;
    auto r = DecideSrOrder(in);
    CHECK(r.order.size() == 3 && r.order[0].kind == SrKind::Editing && r.order[1].kind == SrKind::ArtCnn32, "live: editing first: %s", r.why.c_str());
    in.anime = true; r = DecideSrOrder(in);
    CHECK(r.order.size() == 3 && r.order[0].kind == SrKind::ArtCnn32 && r.order[2].kind == SrKind::Editing, "anime: ArtCNN first: %s", r.why.c_str());
    in.anime = false; in.editingModel = 0; r = DecideSrOrder(in);
    CHECK(r.wantModelDownload && !r.order.empty() && r.order[0].kind == SrKind::ArtCnn32, "model missing: download asked, ArtCNN now: %s", r.why.c_str());
    in.editingModel = 1; r = DecideSrOrder(in);
    CHECK(!r.wantModelDownload && !r.order.empty() && r.order[0].kind == SrKind::ArtCnn32 && r.why.find("downloading") != std::string::npos, "downloading: %s", r.why.c_str());
    in.editingModel = 2; in.w = 3840; in.h = 2160; r = DecideSrOrder(in);
    CHECK(r.order.empty(), "4K source: no SR: %s", r.why.c_str());
    SrInputs sd; sd.w = 640; sd.h = 360; sd.llFactors = { 2, 4 }; sd.llMaxDim2 = 960;
    r = DecideSrOrder(sd); CHECK(r.order.size() == 1 && r.order[0].kind == SrKind::LowLatency, "only LL: %s", r.why.c_str());
    sd.mode = "off"; r = DecideSrOrder(sd); CHECK(r.order.empty(), "off");
    sd.mode = "4"; r = DecideSrOrder(sd); CHECK(r.order.size() == 1 && r.order[0].factor == 4, "x4 asked: LL x4");
    SrInputs e; e.w = 1280; e.h = 720; e.editing = true; e.artcnn16 = true; e.mode = "artcnn";
    r = DecideSrOrder(e); CHECK(r.order.size() == 1 && r.order[0].kind == SrKind::ArtCnn16, "artcnn asked");
    double cost = 0;
    CHECK(FitsRealTime(8, 10, 2, 2, 23.976, &cost) && std::fabs(cost - 28) < 1e-9, "x2 at 24 fps: 28 ms fits");
    CHECK(!FitsRealTime(12, 10, 2, 4, 23.976), "x4 with 12 ms SR does not fit");
}

int main()
{
    TestConversion();
    TestFormats();
    TestCuts();
    TestPlans();
    TestDecisions();
    TestSelection();
    TestNn();
    TestRecovery();
    TestSrOrder();
    TestDenoise();
    std::printf("apple_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
