// nvl_test: the Linux NVIDIA backend's pure parts, on every OS (no GPU, no CUDA, no VapourSynth):
//  - colour: YUV <-> RGB matrices, ranges, bit depths, packing, the chroma siting, the cut guard's luma;
//  - the cut guard (the CPU port of PushMPC's GPU pair test) on synthetic sequences: pans, held frames, hard cuts, a dark
//    cut, letterbox bars;
//  - Auto: the multiplier, VFG quality and VSR level against the Windows rules' known results (RTX 5090: 5x at 240 Hz),
//    the GPU classes, the RTX 30 gate, RTX Video HDR;
//  - Colour vision assist: its cost in the plan and in the store (the kernel's rule against the truth: tests/contract/colour_vision.cpp vision_nvl);
//  - the SM89 -> SM86 fatbin retarget on synthetic fatbins (accepted, rewritten, rejected);
//  - SHA-256 (FIPS 180-4 vectors); the settings words;
//  - HUD Lock: the CUDA kernels' thread bodies (nvl_hudlock.h) run on the CPU against the rule (hud::Lock,
//    hud::AutoGate) on its golden sequence and the shared scenes, 8-bit and RGB10A2; the golden hash on this compiler.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "nvl_auto.h"
#include "nvl_colour.h"
#include "nvl_cutguard.h"
#include "nvl_fatbin.h"
#include "nvl_settings.h"
#include "nvl_hudlock.h"
#include "pushmpc/hud_lock_golden.h"   // nvl.cmake: engine/include on the include path
#include "pushmpc/hud_scene.h"
#include "backend.h"
#include "../../../platform/gpu/nvidia/cuda_there.h"

using namespace pmvs::nvl;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static void TestColour()
{
    const Coeffs k709 = MatrixCoeffs(1), k601 = MatrixCoeffs(6), k2020 = MatrixCoeffs(9);
    CHECK(std::fabs(k709.kr - 0.2126f) < 1e-6 && std::fabs(k601.kr - 0.299f) < 1e-6 && std::fabs(k2020.kb - 0.0593f) < 1e-6, "matrix codes");
    InFormat f8; f8.bits = 8; f8.full = false; f8.matrix = 1;
    float Y, Cb, Cr, r, g, b;
    Normalise(f8, 16, 128, 128, Y, Cb, Cr); YuvToRgb(k709, Y, Cb, Cr, r, g, b);
    CHECK(r == 0 && g == 0 && b == 0, "limited black -> 0 (%f %f %f)", r, g, b);
    Normalise(f8, 235, 128, 128, Y, Cb, Cr); YuvToRgb(k709, Y, Cb, Cr, r, g, b);
    CHECK(std::fabs(r - 1) < 1e-5 && std::fabs(g - 1) < 1e-5 && std::fabs(b - 1) < 1e-5, "limited white -> 1");
    InFormat f10 = f8; f10.bits = 10;
    Normalise(f10, 940, 512, 512, Y, Cb, Cr);
    CHECK(std::fabs(Y - 1) < 1e-5 && std::fabs(Cb) < 1e-6, "10-bit limited white");
    InFormat ff = f8; ff.full = true;
    Normalise(ff, 255, 128, 128, Y, Cb, Cr);
    CHECK(std::fabs(Y - 1) < 1e-6 && std::fabs(Cb) < 1e-6, "full range");
    // round trips through every matrix at 8 and 10 bits: RGB -> YUV codes -> RGB within one step
    int worst8 = 0, worst10 = 0;
    for (int m : { 1, 6, 9 })
        for (int rr = 0; rr <= 255; rr += 17)
            for (int gg = 0; gg <= 255; gg += 51)
                for (int bb = 0; bb <= 255; bb += 85) {
                    const Coeffs k = MatrixCoeffs(m);
                    float y, cb, cr; RgbToYuv(k, rr / 255.f, gg / 255.f, bb / 255.f, y, cb, cr);
                    for (int bits : { 8, 10 }) {
                        InFormat f; f.bits = bits; f.matrix = m;
                        const pm::YuvCodes codes = pm::CodesOf(pm::YuvColour::kLimited, bits);
                        float Y2, Cb2, Cr2, r2, g2, b2;
                        Normalise(f, float(CodeY(y, codes)), float(CodeC(cb, codes)), float(CodeC(cr, codes)), Y2, Cb2, Cr2);
                        YuvToRgb(k, Y2, Cb2, Cr2, r2, g2, b2);
                        const uint32_t p = bits > 8 ? PackRgb10a2(r2, g2, b2) : PackRgba8(r2, g2, b2);
                        float r3, g3, b3; Unpack(p, bits > 8, r3, g3, b3);
                        const int s = bits > 8 ? 1023 : 255;
                        const int e = std::max({ std::abs(int(std::lround(r3 * s)) - int(std::lround(rr / 255.f * s))), std::abs(int(std::lround(g3 * s)) - int(std::lround(gg / 255.f * s))),
                                                 std::abs(int(std::lround(b3 * s)) - int(std::lround(bb / 255.f * s))) });
                        (bits > 8 ? worst10 : worst8) = std::max(bits > 8 ? worst10 : worst8, e);
                    }
                }
    CHECK(worst8 <= 2, "8-bit round trip within 2 codes (worst %d)", worst8);
    CHECK(worst10 <= 4, "10-bit round trip within 4 codes (worst %d)", worst10);
    // packing layouts (NvCVImage RGBA U8 chunky: bytes R, G, B, A; RGB10A2: r | g << 10 | b << 20 | a << 30)
    CHECK(PackRgba8(1, 0, 0) == 0xFF0000FFu && PackRgba8(0, 1, 0) == 0xFF00FF00u && PackRgba8(0, 0, 1) == 0xFFFF0000u, "RGBA8 layout");
    CHECK(PackRgb10a2(1, 0, 0) == 0xC00003FFu && PackRgb10a2(0, 0, 1) == (0xC0000000u | (1023u << 20)), "RGB10A2 layout");
    // left-sited 4:2:0: luma (2c, y) sits on chroma column c; luma rows 0/1 straddle chroma row 0
    ChromaTap t = ChromaAt(4, 2, 8, 8);
    CHECK(t.x0 == 2 && t.fx == 0.f && t.y0 == 0 && t.y1 == 1 && std::fabs(t.fy - 0.75f) < 1e-6, "chroma tap (4,2): x0 %d fx %f y0 %d fy %f", t.x0, t.fx, t.y0, t.fy);
    t = ChromaAt(0, 0, 8, 8);
    CHECK(t.x0 == 0 && t.y0 == 0 && t.y1 == 0, "chroma clamped at the edge");
    // and goes out where it came in: a colour that rises evenly across comes back as it was, whatever its light (the picture's edges aside)
    for (const bool ten : { false, true }) {
        const int bits = ten ? 10 : 8, step = ten ? 16 : 4, W = 32, H = 8; InFormat is; is.bits = bits; double off = 0;
        const auto film = [&](int plane, int x, int y) -> uint32_t { return uint32_t(plane == 0 ? (120 + (x * 7 + y * 3) % 16) << (bits - 8) : (100 << (bits - 8)) + step * x); };
        const auto packed = [&](int x, int y) { return PixelToPacked(is, k709, x, y, W / 2, H / 2, ten, film); };
        for (int cx = 1; cx < W / 2 - 1; ++cx) { float Cb, Cr; ChromaOf(k709, cx, 1, W, H, ten, packed, Cb, Cr); off += double(CodeC(Cb, pm::CodesOf(pm::YuvColour::kLimited, bits))) - film(1, cx, 1); }
        CHECK(std::fabs(off / (W / 2 - 2) / step) < 0.1, "%d bits: the colour comes back %.2f of its columns further right", bits, off / (W / 2 - 2) / step);
    }
    // a whole pixel through PixelToPacked: a flat red field
    InFormat fr; fr.bits = 8; fr.matrix = 1;
    float y, cb, cr; RgbToYuv(k709, 1, 0, 0, y, cb, cr);
    const pm::YuvCodes c8 = pm::CodesOf(pm::YuvColour::kLimited, 8);
    const uint32_t Yc = CodeY(y, c8), Uc = CodeC(cb, c8), Vc = CodeC(cr, c8);
    auto read = [&](int plane, int, int) -> uint32_t { return plane == 0 ? Yc : plane == 1 ? Uc : Vc; };
    const uint32_t px = PixelToPacked(fr, k709, 3, 3, 4, 4, false, read);
    CHECK((px & 0xFF) >= 253 && ((px >> 8) & 0xFF) <= 2 && ((px >> 16) & 0xFF) <= 2, "red pixel 0x%08X", px);
    CHECK(GuardLuma(16, 8, false) == 0 && GuardLuma(235, 8, false) == 255 && GuardLuma(940, 10, false) == 255 && GuardLuma(128, 8, true) == 128, "guard luma scale");
}

// synthetic luma scenes (0..255) for the cut guard, 960 x 540
struct Scene { int kind; double dx; double gain; int bars; };
static uint32_t LumaAt(const Scene& s, int x, int y)
{
    if (s.bars && (y < s.bars || y >= 540 - s.bars)) return 2;
    const double X = x + s.dx;
    double v;
    if (s.kind == 0) v = 110 + 50 * std::sin(X * 0.031) * std::cos(y * 0.043) + 20 * std::sin((X + y) * 0.11);   // landscape
    else if (s.kind == 1) v = 60 + 150 * ((int(X / 37) + int(y / 29)) & 1) + 10 * std::sin(y * 0.2);                 // checkerboard room
    else if (s.kind == 2) v = 18 + 14 * std::sin(X * 0.05) + 10 * std::cos(y * 0.07);                                   // dark street
    else v = 20 + 22 * ((int(X / 53) + int(y / 41)) & 1) + 4 * std::sin(X * 0.3);                                       // dark interior
    v *= s.gain;
    return uint32_t(std::clamp(v, 0.0, 255.0));
}

static void TestCutGuard()
{
    CutGuard g; g.Configure(960, 540);
    int cuts = 0;
    // 30 frames of a pan (3 px a frame): no cut
    for (int i = 0; i < 30; ++i) { Scene s{ 0, 3.0 * i, 1.0, 0 }; cuts += g.Push([&](int x, int y) { return LumaAt(s, x, y); }, true).cut; }
    CHECK(cuts == 0, "pan: %d cuts", cuts);
    // a held frame (animation on twos): hold, no cut
    { Scene s{ 0, 87.0, 1.0, 0 }; CutDecision d = g.Push([&](int x, int y) { return LumaAt(s, x, y); }, true); CHECK(d.hold && !d.cut, "held pair: hold %d cut %d sad %f", d.hold, d.cut, d.m.sad); }
    // a hard cut to another scene
    { Scene s{ 1, 0, 1.0, 0 }; CutDecision d = g.Push([&](int x, int y) { return LumaAt(s, x, y); }, true);
      CHECK(d.cut, "hard cut: sad %.3f hist %.3f hist16 %.3f mrSad %.3f", d.m.sad, d.m.histogram, d.m.histogram16, d.m.mrSad); }
    // the new scene pans: no cut
    cuts = 0;
    for (int i = 1; i < 10; ++i) { Scene s{ 1, 2.0 * i, 1.0, 0 }; cuts += g.Push([&](int x, int y) { return LumaAt(s, x, y); }, true).cut; }
    CHECK(cuts == 0, "second pan: %d cuts", cuts);
    // a seek is never a cut
    { Scene s{ 0, 500, 1.0, 0 }; CutDecision d = g.Push([&](int x, int y) { return LumaAt(s, x, y); }, false); CHECK(!d.compared && !d.cut, "seek"); }
    // dark scenes: a slow pan, then a cut to another dark scene
    CutGuard dk; dk.Configure(960, 540);
    cuts = 0;
    for (int i = 0; i < 12; ++i) { Scene s{ 2, 1.0 * i, 1.0, 0 }; cuts += dk.Push([&](int x, int y) { return LumaAt(s, x, y); }, true).cut; }
    CHECK(cuts == 0, "dark pan: %d cuts", cuts);
    { Scene s{ 3, 0, 1.0, 0 }; CutDecision d = dk.Push([&](int x, int y) { return LumaAt(s, x, y); }, true);
      CHECK(d.cut, "dark cut: mrSadN %.3f histN16 %.3f mrSad %.3f hist16 %.3f dark %d adaptive %d", d.m.mrSadN, d.m.histogramN16, d.m.mrSad, d.m.histogram16, d.darkRule, d.adaptiveRule); }
    // a fast pan, a cut, then the cut back: past a still shot it is seen (the first cut is no measure of the pan); a drawing shown twice is no still shot
    for (const int shown : { 2, 12 }) {
        CutGuard st; st.Configure(960, 540);
        const auto put = [&](double dx, double gain) { Scene s{ 0, dx, gain, 0 }; return st.Push([&](int x, int y) { return LumaAt(s, x, y); }, true); };
        cuts = 0; for (int i = 0; i < 14; ++i) cuts += put(10.0 * i, 1.0).cut;
        const CutDecision first = put(0, 1.4); for (int i = 1; i < shown; ++i) cuts += put(0, 1.4).cut;
        const CutDecision back = put(140, 1.0);
        CHECK(!cuts && first.cut && back.cut == (shown > st.p.stillPairs), "a shot shown %d times: %d cuts inside the shots, into it %d, back %d (mrSad %.3f)", shown, cuts, first.cut, back.cut, back.m.mrSad);
    }
    // letterbox bars (12 % top and bottom) are found after the first frames and leave the measures
    CutGuard lb; lb.Configure(960, 540);
    for (int i = 0; i < 50; ++i) { Scene s{ 0, 2.0 * i, 1.0, 66 }; lb.Push([&](int x, int y) { return LumaAt(s, x, y); }, true); }
    CHECK(lb.Area().y0 >= 66 && lb.Area().y1 <= 540 - 66 && lb.Area().x0 == 0 && lb.Area().x1 == 960, "letterbox area %d..%d x %d..%d", lb.Area().y0, lb.Area().y1, lb.Area().x0, lb.Area().x1);
    // measures: identical grids
    std::array<uint8_t, kGridN> a{}; for (int i = 0; i < kGridN; ++i) a[size_t(i)] = uint8_t(i * 7);
    const CutMeasures m = pm::cut::Measure(a, a);
    CHECK(m.sad == 0 && m.histogram == 0 && m.mrSad == 0, "identical frames measure zero");
}

// the optional ways to enlarge and the areas left alone, as the plan hands them on; and supersampling's shrink (nvl_colour.h ShrinkPixel, the kernel's body)
static void TestSeen()
{
    using pm::vision::Wish; using pm::vision::Kind;
    // the plan: it counts over every picture that is shown, added pictures give way to it, and it goes where not even the film's own fit beside it. It alone does not open this engine
    Caps c; c.family = pm::kRtx50; c.vsr = c.hdr = c.vfg = true; Display d; d.refreshHz = 240; d.fullscreen = true; Source src; Settings plain, eyes; eyes.seen = Wish{ Kind::Green, 60 };
    Costs costs = CardCosts("NVIDIA GeForce RTX 5090", ArchOf(12, 0, "NVIDIA GeForce RTX 5090")); costs.who = { "card", "1", EngineOf(false) };
    const Plan off = Decide(plain, src, d, c, costs), on = Decide(eyes, src, d, c, costs);
    CHECK(!off.seen.On() && off.seenMs == 0 && on.seen == eyes.seen && on.seenMs > 0 && on.k == off.k && std::fabs(on.predictedMs - off.predictedMs - on.k * on.seenMs) < 1e-6, "its price over x%d: %.3f ms and %.3f each, without it x%d %.3f: %s", on.k, on.predictedMs, on.seenMs, off.k, off.predictedMs, on.why.c_str());
    const auto row = [&](const Plan& p, bool ten) { const auto rows = RowsOf("card", "1", p, { .tenBit = ten }, 2160); const auto it = std::find_if(rows.begin(), rows.end(), [](const auto& r) { return r.work.what == pm::measure::element::Vision; }); return it == rows.end() ? std::optional<pm::measure::CostKey>() : it->at; };
    CHECK(!row(off, false) && row(on, false) && row(on, true) && !(*row(on, false) == *row(on, true)) && row(on, false)->outW == on.outW, "its figure is kept where it runs, 8 and 10 bits apart");
    const auto took = [&](double ms) { Costs m = costs; m.here.put(*row(on, false), { 1, ms, 100, pm::measure::Taken::Film, false, "1", "" }, pm::measure::kWatched); return Decide(eyes, src, d, c, m); };
    const Plan slow = took(1.5), never = took(500);
    CHECK(slow.seenMs == 1.5 && slow.seen.On() && slow.k < on.k, "1.5 ms a picture, as measured here: added pictures make room, x%d: %s", slow.k, slow.why.c_str());
    CHECK(never.seen.On() && !never.seenFits && slow.seenFits && never.seenMs == 500 && never.seenLeftMs < 500 && never.k == 1 && never.why.find("Colour vision assist stays on, too slow here: 500.00 ms a picture") != std::string::npos, "500 ms a picture: it stays, the added pictures go, and the plan says so: x%d, %.1f ms left: %s", never.k, never.seenLeftMs, never.why.c_str());
    eyes.smoother = 1; eyes.sharper = -1; eyes.sdrToHdr = -1; const Plan alone = Decide(eyes, src, d, c, costs); CHECK(alone.seen.On() && !alone.Works(), "the assist alone does not open NVIDIA's engine");
    CHECK(!LoadSettings([](const char* n) { return std::string(std::string(n) == "ColourVision" ? "GreenWeak" : ""); }).seen.On(), "the stored wish alone asks for nothing: its host does, and not where its output draws it (Capture)");
}

static void TestPictureOptions()
{
    Caps c; c.family = pm::kRtx50; c.vsr = c.vfg = true; const Costs costs = CardCosts("NVIDIA GeForce RTX 5090", ArchOf(12, 0, "NVIDIA GeForce RTX 5090"));
    Display d; d.refreshHz = 120; d.fullscreen = true;
    const auto plan = [&](int w, int h, bool two, bool above, int smoother = 2, bool hdr = false) { Settings s; s.smoother = smoother; s.sharper = 2; s.twoSteps = two; s.above = above; s.areas = pm::areas::Asked(pm::areas::TopRight, ""); Source f; f.w = w; f.h = h; f.hdr = hdr; return Decide(s, f, d, c, costs); };
    const struct { int w, h; bool two, above; pm::SrWay way; uint32_t vw, vh; int ow, oh; const char *words, *level; } rows[] = {
        { 854, 480, true, false, pm::SrWay::TwoSteps, 1810, 1018, 3840, 2158, "; two steps: 1810x1018, then 3840x2158", "2.two" }, { 1920, 1080, true, false, pm::SrWay::Once, 0, 0, 3840, 2160, "; two steps: not needed, 2.0x", "2" },
        { 1920, 1080, false, true, pm::SrWay::Above, 7680, 4320, 3840, 2160, "; supersampling: 7680x4320, then 3840x2160", "2.above" }, { 854, 480, true, true, pm::SrWay::TwoSteps, 1810, 1018, 3840, 2158, "; two steps: 1810x1018, then 3840x2158", "2.two" },
        { 854, 480, false, false, pm::SrWay::Once, 0, 0, 3840, 2158, "", "2" } };
    for (const auto& r : rows) for (const bool hdr : { false, true }) {   // an HDR film too, as in the core
        const Plan p = plan(r.w, r.h, r.two, r.above, 2, hdr), off = plan(r.w, r.h, false, false, 2, hdr); const auto films = RowsOf("card", "1", p, { .w = r.w, .h = r.h }, 2160);
        CHECK(p.vsr && p.way == r.way && p.via.w == r.vw && p.via.h == r.vh && p.outW == r.ow && p.outH == r.oh && p.why == off.why.substr(0, off.why.find("predicted")) + p.why.substr(p.why.find("predicted")) && p.why.ends_with(r.words) && (*r.words || p.why == off.why), "%dx%d, two %d, above %d: %s", r.w, r.h, r.two, r.above, p.why.c_str());
        CHECK((r.way == pm::SrWay::Once) == (p.predictedMs == off.predictedMs) && p.predictedMs >= off.predictedMs && films[0].at.level == r.level, "its price %.2f ms, without %.2f; kept as \"%s\"", p.predictedMs, off.predictedMs, films[0].at.level.c_str());
    }
    {   // what a film of ten bits took is kept apart from one of eight, in the flow's rows too; 8 bits under the name they always had
        for (const bool flow : { false, true }) {
            Plan p = plan(1920, 1080, false, false); p.nvof = flow; const auto of = [&](bool ten) { return RowsOf("card", "1", p, { .tenBit = ten }, 2160); }; const auto eight = of(false), ten = of(true); bool apart = eight.size() == ten.size() && eight.size() > 1;
            for (size_t i = 0; apart && i < ten.size(); ++i) { pm::measure::CostKey k = ten[i].at; apart = eight[i].at.engine == kEngine && k.engine != kEngine; k.engine = kEngine; apart = apart && k == eight[i].at; }
            CHECK(apart, "8 and 10 bits share a figure, %s", flow ? "the optical flow's" : "the networks'");
        }
        // the driver without its CUDA library is told; neither, both, or an engine picked by hand: nothing
        const std::string row = pm::CudaLack(false).row; CHECK(row == "NvidiaEngine" && pm::CudaLack(false, "/dev/null", "no-such-library.so").why.empty(), "another engine was picked by hand");
#if defined(__linux__) && defined(__x86_64__)
        CHECK(pm::CudaLack(true, "/dev/null", "no-such-library.so").why == "noCuda" && pm::CudaLack(true, "/dev/null", "libc.so.6").why.empty() && pm::CudaLack(true, "/no/such/file", "no-such-library.so").why.empty(), "the driver and its CUDA library");
#endif
        const struct { const char *says, *is; } drivers[] = { { "NVRM version: NVIDIA UNIX x86_64 Kernel Module  595.71.05  Wed Nov 12 04:11:02 UTC 2026", "595.71.05" }, { "NVRM version: NVIDIA UNIX Open Kernel Module for x86_64  595.58.03  Release Build  (builder@host)", "595.58.03" },
            { "NVRM version: NVIDIA UNIX aarch64 Kernel Module  610.3  Mon", "610.3" }, { "NVRM version: fake\nGCC version:  gcc version 13.2.0", "" }, { "", "" } };
        for (const auto& d : drivers) CHECK(DriverIn(d.says) == d.is, "the driver in \"%s\": \"%s\"", d.says, DriverIn(d.says).c_str());
    }
    CHECK(pm::areas::Any(plan(1920, 1080, false, false).areas.boxes) && !pm::areas::Any(plan(1920, 1080, false, false, 1).areas.boxes), "areas: with added frames alone");
    CHECK(LoadSettings([](const char* n) { return std::string(std::string(n) == "TwoSteps" ? "On" : ""); }).twoSteps && LoadSettings([](const char* n) { return std::string(std::string(n) == "Supersampling" ? "On" : ""); }).above && !Settings{}.twoSteps && !Settings{}.above, "their words");
    // the shrink: a flat picture keeps every code; black and white pixels in turn become half the light (sRGB 188), not half the code; a bright line on black in HDR leaves no code out of range
    for (const bool ten : { false, true }) {
        const std::vector<float> light = LinearTable(ten, ten); const uint32_t top = ten ? 1023 : 255, sh = ten ? 10 : 8; unsigned off = 0;
        for (uint32_t v = 0; v <= top; ++v) { const uint32_t px = v | (top - v) << sh | v / 2 << (2 * sh); const uint32_t o = ShrinkPixel(1, 0, 32, 32, 16, 16, ten, ten, light.data(), [&](int, int) { return px; }); off += (o & ((1u << (3 * sh)) - 1)) != px; }
        CHECK(!off, "shrink, %d-bit: %u flat codes changed", ten ? 10 : 8, off);
    }
    const std::vector<float> light = LinearTable(false, false), pq = LinearTable(true, true);
    const uint32_t turn = ShrinkPixel(8, 8, 32, 32, 16, 16, false, false, light.data(), [](int x, int) { return x & 1 ? 0xFFFFFFu : 0u; }) & 255;
    CHECK(turn == 188, "shrink: black and white in turn give code %u (half the light: 188)", turn);
    for (const auto& [in, out] : { std::pair{ 7680, 5120 }, std::pair{ 7680, 3840 } }) {   // 1.5 and 2 times: a slope in linear light stays where it is
        double worst = 0; for (int x = 10; x < 60; ++x) { const uint32_t o = ShrinkPixel(x, 4, in, 16, out, 16, true, true, pq.data(), [&](int px, int) { const uint32_t v = uint32_t(200 + px * 2); return v | v << 10 | v << 20; }) & 1023; worst = std::max(worst, std::abs(o - (200 + ((x + 0.5) * in / out - 0.5) * 2))); }
        CHECK(worst <= 1, "shrink %d to %d: a slope is off by %.2f codes", in, out, worst);
    }
}

static void TestAuto()
{
    Caps c5090; c5090.family = pm::kRtx50; c5090.vsr = c5090.hdr = c5090.vfg = true;   // the GPU rows: logic_test module nvl
    Costs costs = CardCosts("NVIDIA GeForce RTX 5090", ArchOf(12, 0, "NVIDIA GeForce RTX 5090"));
    // the checks below were written for the multiplier-first ladder (Auto before the presets): Prefer smoothness
    Settings s; s.preset = "smoothness"; Source src; src.w = 1920; src.h = 1080; src.fps = 24000.0 / 1001;
    Display d; d.refreshHz = 240; d.fullscreen = true;   // mpv full screen (display_fs); VRR is never known here: fixed refresh
    Plan p = Decide(s, src, d, c5090, costs);
    CHECK(p.k == 10 && p.vfgQuality == 1 && p.vsr && p.vsrLevel >= 1 && p.outW == 3840 && p.outH == 2160 && !p.hdr, "5090 1080p24 at 240 Hz: x10 (one new frame per refresh): %s", p.why.c_str());
    {   // the player's share per shown frame: a window's composition (10 x 0.33 ms more at 4K) leaves no 1 ms spare for x10 at a
        // fixed 240 Hz: x5, the even cadence; an HDR source on an SDR display adds mpv's tone map per shown frame
        Display w = d; w.fullscreen = false;
        Settings sm = s; sm.fgQuality = 1; sm.vsrStyle = 0;   // the budget edge at the quality and style it was written for
        const Plan pw = Decide(sm, src, w, c5090, costs);
        CHECK(pw.k == 5 && pw.why.find("does not fit the GPU budget") != std::string::npos, "windowed 240 Hz at the budget edge: x5 (even cadence): %s", pw.why.c_str());
        Source hs = src; hs.hdr = true;
        Settings f5 = s; f5.smoother = 5;
        const Plan sdr5 = Decide(f5, src, d, c5090, costs), hdr5 = Decide(f5, hs, d, c5090, costs);
        CHECK(hdr5.predictedMs > sdr5.predictedMs + 5 * 0.38 * 0.99 - 0.01 || hdr5.vsrLevel < sdr5.vsrLevel, "an HDR source on an SDR display: mpv's tone map counts per shown frame: %.2f vs %.2f ms", hdr5.predictedMs, sdr5.predictedMs);
    }
    { Source s15 = src; s15.fps = 15.0; const Plan p15 = Decide(s, s15, d, c5090, costs); CHECK(p15.k == 16, "15 fps at 240 Hz: x16 VFG (timestep mode above x8): %s", p15.why.c_str()); }
    { Settings f16 = s; f16.smoother = 16; const Plan pf = Decide(f16, src, d, c5090, costs); CHECK(pf.k == 16, "Smoother 16 is honoured: %s", pf.why.c_str()); }
    d.refreshHz = 0;
    p = Decide(s, src, d, c5090, costs);
    CHECK(p.k == 2, "unknown display -> x2: %s", p.why.c_str());
    d.refreshHz = 60;
    p = Decide(s, src, d, c5090, costs);
    CHECK(p.k == 2 && p.vfgQuality == 2, "60 Hz: x2 High (cheap enough with 3 ms to spare): %s", p.why.c_str());
    d.refreshHz = 120; d.hdr = true;
    p = Decide(s, src, d, c5090, costs);
    CHECK(p.hdr && p.k == 5, "HDR output: RTX Video HDR on, 120 Hz x5: %s", p.why.c_str());
    {   // film grain removal in front of it, too much for both: by hand it goes before Auto's HDR and is told that the film keeps its light; behind it where a default switched it on; HDR by hand stays; room for both: both
        const auto with = [&](int hdr, double share, bool byHand) {
            struct { Plan p; std::optional<double> hdrMs; int asked = 0; bool film = false; double back = 0; } r; Settings g = s; g.sdrToHdr = hdr; const double ms = share * p.budgetMs;
            r.p = DecideBehindGrain(g, src, d, c5090, costs, r.hdrMs, [&](pm::Extent, std::optional<double> hdrTakes) { ++r.asked; r.film = !hdrTakes; pm::GrainMs m; m.ms = ms; m.off = 1; m.byHand = byHand; if (!hdrTakes) m.back.ms = m.back.off = 1; return m; });
            r.back = g.grain.back.ms; return r;
        };
        constexpr double kMuch = 0.97, kLittle = 0.05;
        const auto hand = with(0, kMuch, true), behind = with(0, kMuch, false), both = with(1, kMuch, true), room = with(0, kLittle, true);
        CHECK(!hand.p.hdr && !hand.hdrMs && hand.asked == 2 && hand.film && hand.back > 0 && hand.p.why.find("beside film grain removal, which you switched on") != std::string::npos, "grain by hand, HDR by Auto: %s", hand.p.why.c_str());
        CHECK(behind.p.hdr && behind.hdrMs && behind.asked == 1 && both.p.hdr && both.hdrMs && !both.back && room.p.hdr && room.asked == 1, "grain by a default: HDR %d, HDR by hand %d, room for both %d", behind.p.hdr, both.p.hdr, room.p.hdr);
    }
    src.hdr = true;
    p = Decide(s, src, d, c5090, costs);
    CHECK(!p.hdr, "HDR source: no RTX Video HDR");
    src.hdr = false; d.hdr = false;
    Source uhd = src; uhd.w = 3840; uhd.h = 2160;
    p = Decide(s, uhd, d, c5090, costs);
    CHECK(!p.vsr && p.outW == 3840 && p.k >= 2, "4K source: no VSR: %s", p.why.c_str());
    Caps c3080; c3080.family = pm::kRtx30; c3080.vsr = c3080.hdr = true; c3080.vfg = false; c3080.vfgWhy = "self-test not passed";
    Costs c30 = CardCosts("GeForce RTX 3080", ArchOf(8, 6, "GeForce RTX 3080"));
    p = Decide(s, src, d, c3080, c30);
    CHECK(p.k == 1 && p.interpElsewhere && p.vsr, "RTX 30 before its self-test: upscale only: %s", p.why.c_str());
    c3080.vfg = true;
    p = Decide(s, src, d, c3080, c30);
    CHECK(p.k >= 2, "RTX 30 after its self-test: VFG: %s", p.why.c_str());
    Settings off = s; off.smoother = 1;
    p = Decide(off, src, d, c5090, costs);
    CHECK(p.k == 1 && !p.interpElsewhere && p.vsr, "Smoother off");
    Settings fix = s; fix.smoother = 3; fix.sharper = 2; fix.fgQuality = 0; fix.vsrStyle = 0;
    p = Decide(fix, src, d, c5090, costs);
    CHECK(p.k == 3 && p.vsrLevel == 2 && p.vfgQuality == 0 && p.vsrQuality == 2, "fixed choices kept: %s", p.why.c_str());
    {   // the Auto presets (the Windows rules, two since 2026-12-03): style high bitrate at every bitrate, never streaming;
        // Prefer visuals (the default) = VSR level 4 + VFG High (VSR lower only for VFG High 2x); Prefer smoothness never
        // fewer frames
        Display d240; d240.refreshHz = 240; d240.fullscreen = true;
        Settings v, pf; pf.preset = "smoothness";
        for (const double fps : { 24000.0 / 1001, 30000.0 / 1001, 60000.0 / 1001 }) {
            Source sx = src; sx.fps = fps;
            const Plan pv = Decide(v, sx, d240, c5090, costs), pp = Decide(pf, sx, d240, c5090, costs);
            printf("  presets %.3f fps at 240 Hz: visuals x%d q%d L%d | smoothness x%d q%d L%d\n", fps, pv.k, pv.vfgQuality, pv.vsrLevel, pp.k, pp.vfgQuality, pp.vsrLevel);
            CHECK(pv.k >= 2 && pv.vfgQuality == 2 && pv.vsrLevel >= 1 && (fps > 50 || pv.vsrLevel == 4) && pp.k >= pv.k,
                  "presets at %.2f fps: visuals VFG High, smoothness most frames", fps);
        }
        {   // no plan's predicted time exceeds its budget: 24/30/60p, both presets, 240 Hz fixed and VRR
            int over = 0;
            for (const bool vrr : { false, true }) for (const double fps : { 24000.0 / 1001, 30000.0 / 1001, 60000.0 / 1001 }) for (const char* pre : { "visuals", "smoothness" }) {
                Display dv = d240; dv.vrr = vrr; Settings sp = v; sp.preset = pre; Source sx = src; sx.fps = fps;
                const Plan a = Decide(sp, sx, dv, c5090, costs);
                if (a.predictedMs > a.budgetMs) { ++over; printf("  over budget: preset %s %.3f fps vrr %d: x%d q%d L%d %.2f/%.2f ms\n", pre, fps, vrr, a.k, a.vfgQuality, a.vsrLevel, a.predictedMs, a.budgetMs); }
            }
            CHECK(over == 0, "no plan's predicted time exceeds its budget (24/30/60p, both presets, 240 Hz fixed and VRR): %d over", over);
        }
        {   // Prefer visuals on a weak card, as properties over card factors 1.0..4.0, each against plans with the VSR level
            // and VFG quality pinned (the user, 2026-12-02: "Fall back to Medium", "Yes, step down", "Yes, allow Low"): (a) some
            // level lets VFG High reach 2x: High 2x at the highest such level; (b) else some level lets VFG Medium reach 2x:
            // Medium at the highest such level; (c) else some level lets VFG Low reach 2x: Low at the highest such level; (d)
            // else no frame generation and a plan that fits the budget. At least one factor takes (c); no plan overruns the
            // budget
            Caps cw; cw.family = pm::kRtx30; cw.vsr = cw.hdr = cw.vfg = true;
            Source s60 = src; s60.fps = 60000.0 / 1001;
            {
                Costs slow; slow.card = 3;
                const Plan pw = Decide(v, s60, d240, cw, slow);
                printf("  weak card 60p visuals: x%d q%d L%d: %s\n", pw.k, pw.vfgQuality, pw.vsrLevel, pw.why.c_str());
            }
            int nA = 0, nB = 0, nC = 0, nD = 0, nOver = 0, bad = 0;
            for (int ci = 10; ci <= 40; ++ci) {
                Costs cs; cs.card = ci / 10.0;
                const Plan a = Decide(v, s60, d240, cw, cs);
                auto pinned = [&](int lvl, int q) { Settings p = v; p.sharper = lvl; p.fgQuality = q; return Decide(p, s60, d240, cw, cs); };
                // the highest level where the pinned quality reaches 2x, and its multiplier there: High, else Medium, else Low
                int lv[3] = {}, kv[3] = {};
                for (int qi = 2; qi >= 0 && !(qi < 2 && lv[qi + 1]); --qi)
                    for (int l = 4; l >= 1 && !lv[qi]; --l) { const Plan c = pinned(l, qi); if (c.k >= 2) { lv[qi] = l; kv[qi] = c.k; } }
                const bool fits = a.predictedMs <= a.budgetMs;
                nOver += !fits;
                bool ok1;
                if (lv[2]) { ++nA; ok1 = a.k == kv[2] && a.vfgQuality == 2 && a.vsrLevel == lv[2]; }
                else if (lv[1]) { ++nB; ok1 = a.k == kv[1] && a.vfgQuality == 1 && a.vsrLevel == lv[1]; }
                else if (lv[0]) { ++nC; ok1 = a.k == kv[0] && a.vfgQuality == 0 && a.vsrLevel == lv[0]; }
                else { ++nD; ok1 = a.k < 2 && !a.why.empty(); }
                if (!ok1 || !fits) { ++bad; printf("  weak card scan card %.1f: x%d q%d L%d %.2f/%.2f ms; pinned High L%d x%d, Medium L%d x%d, Low L%d x%d\n", cs.card, a.k, a.vfgQuality, a.vsrLevel,
                                                   a.predictedMs, a.budgetMs, lv[2], kv[2], lv[1], kv[1], lv[0], kv[0]); }
            }
            printf("  weak card scan 1.0..4.0: %d VFG High, %d VFG Medium, %d VFG Low, %d no frame generation; %d over budget\n", nA, nB, nC, nD, nOver);
            CHECK(bad == 0 && nC > 0 && nOver == 0, "weak card scan: visuals VFG High, else Medium, else Low 2x at the highest level, else no frame generation; within budget (%d wrong)", bad);
        }
        // the setting and the option: no pick by default; balanced (the former third preset) reads as visuals;
        // smoothness, performance and preferperformance (its old name) as smoothness (the auto_preset option's words: settings_rows)
        auto load = [](const char* w) { return LoadSettings([w](const char* n) { return std::string(std::string(n) == "AutoPreset" ? w : ""); }).preset; };
        Settings dflt = LoadSettings([](const char*) { return std::string(); });
        CHECK(Settings{}.preset.empty() && dflt.preset.empty() && load("Visuals") == "visuals" && load("Balanced") == "visuals" && load("Smoothness") == "smoothness" &&
              load("Performance") == "smoothness" && load("PreferPerformance") == "smoothness" && load("s12") == "s12", "AutoPreset setting: default no pick, balanced = visuals, performance = smoothness, a user's own by its id");
    }
    p = Decide(s, src, d, c5090, costs);
    CHECK(p.vsrStyle == 1 && p.vsrQuality >= 16 && p.vsrQuality <= 19, "high bitrate style: %d", p.vsrQuality);
    CHECK(TargetForDisplay(1440) == 1440 && TargetForDisplay(1080) == 1440 && TargetForDisplay(2160) == 2160 && TargetForDisplay(2880) == 2880 && TargetForDisplay(0) == 2160, "display height -> upscale target (Windows rule)");
    CHECK(VsrQualityLevel(2, 1) == 21 && VsrQualityLevel(2, 4) == 23 && VsrQualityLevel(0, 3) == 3, "VSR quality levels");
    CHECK(pm::CadenceEven(240, 120) && !pm::CadenceEven(240, 143.86) && std::fabs(pm::HoldMs(240, false, 143.86) - 8.333) < 0.01, "cadence");
}

// a synthetic fatbin: header + entries (kind, sm, ELF payload with e_flags)
static std::vector<uint8_t> Fatbin(const std::vector<std::pair<int, uint32_t>>& entries, bool badMachine = false)
{
    std::vector<uint8_t> b(16, 0);
    auto put32 = [](std::vector<uint8_t>& v, size_t p, uint32_t x) { std::memcpy(v.data() + p, &x, 4); };
    auto put16 = [](std::vector<uint8_t>& v, size_t p, uint16_t x) { std::memcpy(v.data() + p, &x, 2); };
    for (auto [sm, flags] : entries) {
        const size_t p = b.size();
        b.resize(p + 64 + 128, 0);
        put16(b, p, 2); put16(b, p + 2, 0x101); put32(b, p + 4, 64);
        const uint64_t bytes = 128; std::memcpy(b.data() + p + 8, &bytes, 8);
        put32(b, p + 28, uint32_t(sm));
        const size_t e = p + 64;
        put32(b, e, 0x464c457f); b[e + 4] = 2; b[e + 5] = 1; put16(b, e + 18, badMachine ? 62 : 190); put32(b, e + 48, flags);
    }
    put32(b, 0, kFatbinMagic); put16(b, 4, 1); put16(b, 6, 16);
    const uint64_t payload = b.size() - 16; std::memcpy(b.data() + 8, &payload, 8);
    return b;
}

static void TestFatbin()
{
    auto in = Fatbin({ { 89, 0x00590559 }, { 90, 0x005a055a }, { 120, 0x00780578 } });
    CHECK(FatbinSize(in.data()) == in.size(), "fatbin size from the header");
    std::vector<uint8_t> out; FatbinChanges ch; std::string why;
    CHECK(RetargetVfgFatbin(in.data(), in.size(), out, ch, why) && ch.containers == 1 && ch.entries == 3, "retarget: %s", why.c_str());
    uint32_t sm = 0, flags = 0; std::memcpy(&sm, out.data() + 16 + 28, 4); std::memcpy(&flags, out.data() + 16 + 64 + 48, 4);
    CHECK(sm == 86 && flags == 0x00560556, "SM89 entry rewritten to SM86 (%u, 0x%08X)", sm, flags);
    std::memcpy(&sm, in.data() + 16 + 28, 4);
    CHECK(sm == 89, "the input is never written");
    CHECK(std::memcmp(out.data() + 16 + 192, in.data() + 16 + 192, in.size() - 16 - 192) == 0, "other entries unchanged");
    auto odd = Fatbin({ { 89, 0x00590000 } });
    CHECK(!RetargetVfgFatbin(odd.data(), odd.size(), out, ch, why) && why.find("SM89") != std::string::npos, "unknown SM89 layout rejected");
    auto mach = Fatbin({ { 89, 0x00590559 } }, true);
    CHECK(!RetargetVfgFatbin(mach.data(), mach.size(), out, ch, why), "non-CUDA ELF machine rejected");
    auto trunc = in; trunc.resize(trunc.size() - 10);
    CHECK(!RetargetVfgFatbin(trunc.data(), trunc.size(), out, ch, why), "truncated fatbin rejected");
    auto none = Fatbin({ { 90, 0x005a055a } });
    CHECK(RetargetVfgFatbin(none.data(), none.size(), out, ch, why) && ch.containers == 0, "no SM89 entry: unchanged");
    CHECK(VfgReportedAttribute(6, 76, 0, 0, 0) == 9 && VfgReportedAttribute(6, 75, 0, 0, 0) == 6 && VfgReportedAttribute(6, 76, 1, 0, 0) == 6 && VfgReportedAttribute(9, 76, 0, 0, 0) == 9, "attribute spoof");
}

static void TestSettings()
{
    auto get = [](const char* n) -> std::string {
        const std::string k = n;
        return k == "Smoother" ? "4" : k == "Sharper" ? "Off" : k == "FgQuality" ? "High" : k == "SdrToHdr" ? "On" : k == "VsrStyle" ? "Streaming" : k == "UpscaleTarget" ? "1440p" : k == "DisplayPeak" ? "800" : "";
    };
    pm::Settings p = pmvs::StoredSettings(get);
    Settings s = ToNvl(p);
    auto arg = [&](const char* k, const char* w) { pm::stored::Over(p, [&](const std::string& n) { return std::string(n == k ? w : ""); }); s = ToNvl(p); };
    CHECK(s.enable && s.smoother == 4 && s.sharper == -1 && s.fgQuality == 2 && s.sdrToHdr == 1 && s.vsrStyle == 2 && s.targetH == 1440 && s.hdrPeak == 800, "settings.ini words");
    arg("smoother", "off"); arg("sharper", "3"); arg("fg_quality", "auto");
    CHECK(s.smoother == 1 && s.sharper == 3 && s.fgQuality == -1, "arguments override");
    p.smoother = 4; arg("smoother", "1"); CHECK(s.smoother == 1, "smoother=1 is 1x: off");
    Settings d = LoadSettings([](const char*) { return std::string(); });
    CHECK(d.smoother == 0 && d.sharper == 0 && d.fgQuality == -1 && d.sdrToHdr == 0 && d.targetH == 2160 && d.wire == pm::wire::Values{}, "defaults are Auto");
    CHECK(d.targetScreen && !d.hdrPeakSet && !s.targetScreen && s.hdrPeakSet, "Screen target and the peak: the display decides unless set");
    // the wire rows, one table: every row's every word lands what wire::Parse gives through settings.ini (the registry name)
    // and the hosts' argument list (stored.h Over: the row's option name; mpv's engines lower-case it in their own lambdas)
    bool all = true;
    for (int i = 0; i < pm::wire::kRowCount; ++i) {
        const pm::settings::Desc& dd = pm::settings::kTable[pm::wire::kRows[i].desc];
        const std::string name = pm::wire::Name(pm::wire::kRows[i]);
        for (int j = 0; j < dd.nWords; ++j) {
            const std::string w = dd.words[j].word; int want = 0;
            const Settings ini = LoadSettings([&](const char* n) { return std::string(name == n ? w : ""); });
            // the argument over a planted value that is neither the row's default nor this word's: the word is applied even where
            // it equals the default, an empty argument (= not given) leaves the planted value alone. A row of two values has no third: the other one
            std::vector<int> legal;   // the row's own values: its words, the ends of its range
            for (int q = 0; q < dd.nWords; ++q) if (*dd.words[q].word) legal.push_back(int(dd.words[q].v));
            if (dd.ranged) { legal.push_back(int(dd.lo)); legal.push_back(int(dd.hi)); }
            int planted = d.wire.v[i];
            for (const int c : legal) if (c != d.wire.v[i] && c != int(dd.words[j].v)) { planted = c; break; }
            pm::Settings pa;
            pm::settings::Visit(pa, pm::wire::kRows[i].desc, [&](auto& m) { if constexpr (!pm::stored::kText<std::remove_reference_t<decltype(m)>>) m = std::remove_reference_t<decltype(m)>(planted); });
            pm::stored::Over(pa, [&](const std::string& k) { return std::string(k == dd.option ? w : ""); });
            all = all && pm::wire::Parse(pm::wire::kRows[i], std::string_view(w), want) && planted != want
                  && ini.wire.v[i] == want && ToNvl(pa).wire.v[i] == (w.empty() ? planted : want);
        }
    }
    CHECK(all, "every wire row: settings.ini and the argument list land wire::Parse, over a planted value too");
}


// ---- HUD Lock (nvl_hudlock.h) ----------------------------------------------------------------------------------------
// The engine's HUD Lock path with the kernels' own thread bodies run over every pixel on the CPU (what the GPU runs,
// one thread per pixel), against the rule (hud::Lock, hud::AutoGate): state, weights, counts, proof, the Auto gate and
// the composed frames, on packed frames with a row pitch wider than the picture.
namespace hudt {
namespace hd = pushmpc::hud;
struct Port {
    int w = 0, h = 0; bool ten = false;
    HudCadence cad; hd::AutoGate gate;
    std::vector<HudCell> state; std::vector<float> weight;
    unsigned host[2] = { 0, 0 };   // the pinned readback of the count (the GPU has always written it here)
    explicit Port(int mode = hd::kAuto) : gate(mode) {}
    // HudGpu::Update with every frame's weights built
    void Update(const uint32_t* cur, const uint32_t* prev, unsigned pitch, int W, int H, bool tenBit, bool reset)
    {
        if (W != w || H != h) { w = W; h = H; state.assign(size_t(w) * h, HudCell{ 0, 0 }); weight.assign(size_t(w) * h, 0.f); }
        ten = tenBit;
        const unsigned proof = cad.Begin(w, h, reset, [&](unsigned& l, unsigned& m) { l = host[0]; m = host[1]; });
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) HudUpdateThread(x, y, cur, pitch, prev, pitch, ten, w, h, reset, proof, state.data());
        const bool counted = cad.CountNow(reset);
        cad.End(counted);
        gate.Poll(cad, reset);
        unsigned count[2] = { 0, 0 };
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            bool l = false, m = false;
            HudWeightThread(x, y, state.data(), w, h, 0, weight.data(), l, m);
            count[0] += l ? 1u : 0u; count[1] += m ? 1u : 0u;
        }
        if (counted) { host[0] = count[0]; host[1] = count[1]; }
    }
    void Compose(uint32_t* dst, const uint32_t* src, const uint32_t* held, unsigned pitch) const
    {
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) HudComposeThread(x, y, dst, pitch, src, pitch, held, pitch, weight.data(), HudAreas{}, w, h, ten);
    }
};
// RGBA8 bytes -> packed words with a wider pitch (padding words that must never be read back)
inline void Pack8(const std::vector<uint8_t>& rgba, int w, int h, unsigned pitchWords, std::vector<uint32_t>& out)
{
    out.assign(size_t(pitchWords) * h, 0xA5A5A5A5u);
    for (int y = 0; y < h; ++y) std::memcpy(&out[size_t(y) * pitchWords], &rgba[size_t(y) * w * 4], size_t(w) * 4);
}
// the rule's view of RGB10A2 words (Rgba8View's arithmetic at / 1023)
struct Rgb10View {
    const uint32_t* data = nullptr; size_t pitchWords = 0;
    void channels(int x, int y, float c[3]) const { const uint32_t v = data[size_t(y) * pitchWords + x]; c[0] = float(v & 1023u) / 1023.f; c[1] = float((v >> 10) & 1023u) / 1023.f; c[2] = float((v >> 20) & 1023u) / 1023.f; }
    float luma(int x, int y) const { float c[3]; channels(x, y, c); return c[0] * 0.2126f + c[1] * 0.7152f + c[2] * 0.0722f; }
};
inline uint64_t BitsDiff(float a, float b) { uint32_t x, y; std::memcpy(&x, &a, 4); std::memcpy(&y, &b, 4); return x != y ? 1u : 0u; }
}

static void TestHudLock()
{
    namespace hd = pushmpc::hud;
    namespace gd = pushmpc::hud::golden;
    using namespace hudt;
    // (1) the rule on this compiler / CPU
    const uint64_t golden = gd::Hash();
    CHECK(golden == 0x7b0ca81d6caf3215ull, "HUD Lock golden hash 0x%016llx (want 0x7b0ca81d6caf3215)", (unsigned long long)golden);
    // the state's half packing: exact both ways for every finite half, and RoundHalf keeps every half
    unsigned packBad = 0;
    for (uint32_t hb = 0; hb < 0x10000u; ++hb) {
        if ((hb & 0x7C00u) == 0x7C00u) continue;
        const float f = HudHalfFloat(hb);
        packBad += HudHalfBits(f) != hb || BitsDiff(hd::RoundHalf(f), f) ? 1u : 0u;
    }
    CHECK(packBad == 0, "half packing: %u of 63488 halves not exact", packBad);

    // (2) the kernels' bodies on the golden sequence (8-bit, pitch of w + 5 words) against hud::Lock, frame by frame
    {
        Port port(hd::kAuto);
        hd::AutoGate ref(hd::kAuto);
        const auto script = gd::Script();
        const unsigned pw = unsigned(gd::kW) + 5;
        std::vector<uint32_t> cur, prev, gen, gen2;
        std::vector<uint8_t> genIn;
        uint64_t hash = 1469598103934665603ull, stateBad = 0, weightBad = 0, byteBad = 0, countBad = 0, gateBad = 0, padBad = 0, frames = 0, locked = 0;
        gd::Run([&](int k, const hd::Lock& lock, const std::vector<uint8_t>& composed, const std::vector<uint8_t>& held) {
            const gd::Step& st = script[size_t(k)];
            std::vector<uint8_t> pic; gd::Picture(st.shift, st.hud, st.drift, pic);
            Pack8(pic, gd::kW, gd::kH, pw, cur); Pack8(held, gd::kW, gd::kH, pw, prev);
            port.Update(cur.data(), prev.data(), pw * 4, gd::kW, gd::kH, false, st.reset);
            ref.Poll(lock, st.reset);
            std::vector<float> lw(size_t(gd::kW) * gd::kH, 0.f);
            for (const auto& e : lock.Weights()) lw[e.index] = e.weight;
            for (int y = 0; y < gd::kH; ++y) for (int x = 0; x < gd::kW; ++x) {
                const size_t i = size_t(y) * gd::kW + x;
                const hd::State s = HudUnpack(port.state[i]), r = lock.StateAt(x, y);
                stateBad += BitsDiff(s.x, r.x) | BitsDiff(s.y, r.y) | BitsDiff(s.w, r.w);
                weightBad += BitsDiff(port.weight[i], lw[i]);
                locked += port.weight[i] > 0.5f ? 1u : 0u;
                gd::Fnv(hash, &s.x, 4); gd::Fnv(hash, &s.y, 4); gd::Fnv(hash, &s.w, 4);
            }
            countBad += port.cad.LockedPixels() != lock.LockedPixels() || port.cad.MovingPixels() != lock.MovingPixels() || port.cad.ProofMode() != lock.ProofMode() ? 1u : 0u;
            gateBad += port.gate.State() != ref.State() ? 1u : 0u;
            const uint32_t counts[3] = { port.cad.LockedPixels(), port.cad.MovingPixels(), port.cad.ProofMode() };
            gd::Fnv(hash, counts, sizeof counts);
            // compose in place on the generated frame (as after VFG / the warp)
            gd::Generated(k, genIn);
            Pack8(genIn, gd::kW, gd::kH, pw, gen);
            port.Compose(gen.data(), gen.data(), prev.data(), pw * 4);
            std::vector<uint8_t> out(size_t(gd::kW) * gd::kH * 4);
            for (int y = 0; y < gd::kH; ++y) {
                std::memcpy(&out[size_t(y) * gd::kW * 4], &gen[size_t(y) * pw], size_t(gd::kW) * 4);
                for (unsigned x = unsigned(gd::kW); x < pw; ++x) padBad += gen[size_t(y) * pw + x] != 0xA5A5A5A5u ? 1u : 0u;
            }
            for (size_t i = 0; i < out.size(); ++i) byteBad += out[i] != composed[i] ? 1u : 0u;
            gd::Fnv(hash, out.data(), out.size());
            // the cut guard's soft hold: B (cur) stands in for the generated frame, composed from A into the output
            gen2.assign(gen.size(), 0u);
            port.Compose(gen2.data(), cur.data(), prev.data(), pw * 4);
            for (int y = 0; y < gd::kH; ++y) for (int x = 0; x < gd::kW; ++x) {
                const size_t i = size_t(y) * pw + x;
                byteBad += gen2[i] != HudComposeWord(cur[i], prev[i], port.weight[size_t(y) * gd::kW + x], false) ? 1u : 0u;
            }
            ++frames;
        });
        CHECK(stateBad == 0 && weightBad == 0 && byteBad == 0 && countBad == 0 && gateBad == 0 && padBad == 0,
              "kernel bodies vs hud::Lock (golden): state %llu, weight %llu, bytes %llu, count %llu, gate %llu, padding %llu mismatches",
              (unsigned long long)stateBad, (unsigned long long)weightBad, (unsigned long long)byteBad, (unsigned long long)countBad, (unsigned long long)gateBad, (unsigned long long)padBad);
        CHECK(hash == golden, "kernel bodies' golden hash 0x%016llx (rule 0x%016llx)", (unsigned long long)hash, (unsigned long long)golden);
        CHECK(locked > 0, "the golden sequence locks something (%llu pixel-frames)", (unsigned long long)locked);
        std::printf("HUD Lock (nvl kernel bodies): %llu golden frames: state %llu, weight %llu, composed byte %llu, count/proof %llu, gate %llu mismatches; hash 0x%016llx (rule 0x%016llx)\n",
                    (unsigned long long)frames, (unsigned long long)stateBad, (unsigned long long)weightBad, (unsigned long long)byteBad, (unsigned long long)countBad,
                    (unsigned long long)gateBad, (unsigned long long)hash, (unsigned long long)golden);
    }

    // (3) the shared scenes (448 x 256, a pan): logo opens the Auto gate, null keeps it closed; 8-bit and RGB10A2
    for (const char* name : { "logo", "null" })
        for (int ten = 0; ten <= 1; ++ten) {
            hd::scene::HudScene sc; sc.set(name); sc.W = 448; sc.H = 256;
            const int w = int(sc.W), h = int(sc.H);
            const unsigned pw = unsigned(w) + 3;
            hd::Lock lock(0); hd::AutoGate ref(hd::kAuto); Port port(hd::kAuto);
            std::vector<uint8_t> rgb, rgba(size_t(w) * h * 4), prevRgba;
            std::vector<uint32_t> cur(size_t(pw) * h, 0xA5A5A5A5u), prev;
            uint64_t stateBad = 0, weightBad = 0, byteBad = 0, countBad = 0, gateBad = 0;
            bool opened = false;
            for (int f = 0; f < 150; ++f) {
                sc.rgb(double(f), rgb);
                for (size_t i = 0; i < size_t(w) * h; ++i) {
                    const uint32_t r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
                    rgba[i * 4] = uint8_t(r); rgba[i * 4 + 1] = uint8_t(g); rgba[i * 4 + 2] = uint8_t(b); rgba[i * 4 + 3] = 255;
                    // RGB10A2: the 8-bit value with two low bits from a hash (a 10-bit picture, not a scaled 8-bit one)
                    const uint32_t lo = uint32_t(hd::scene::HudScene::hash(uint32_t(i), 7u, 0u)) & 3u;
                    const size_t q = (i / size_t(w)) * pw + i % size_t(w);
                    if (ten) cur[q] = (r * 4 + lo) | ((g * 4 + (lo ^ 1)) << 10) | ((b * 4 + (lo ^ 2)) << 20) | 0xC0000000u;
                    else cur[q] = r | (g << 8) | (b << 16) | 0xFF000000u;
                }
                if (prev.empty()) { prev = cur; prevRgba = rgba; }
                const bool reset = f == 0 || f == 25;   // a seek at a picture no count falls on
                if (ten) lock.Update(Rgb10View{ cur.data(), pw }, Rgb10View{ prev.data(), pw }, w, h, reset);
                else lock.Update(hd::Rgba8View{ rgba.data(), size_t(w) * 4 }, hd::Rgba8View{ prevRgba.data(), size_t(w) * 4 }, w, h, reset);
                ref.Poll(lock, reset);
                port.Update(cur.data(), prev.data(), pw * 4, w, h, ten != 0, reset);
                for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                    const hd::State s = HudUnpack(port.state[size_t(y) * w + x]), r = lock.StateAt(x, y);
                    stateBad += BitsDiff(s.x, r.x) | BitsDiff(s.y, r.y) | BitsDiff(s.w, r.w);
                    weightBad += BitsDiff(port.weight[size_t(y) * w + x], lock.WeightAt(x, y));
                }
                countBad += port.cad.LockedPixels() != lock.LockedPixels() || port.cad.MovingPixels() != lock.MovingPixels() || port.cad.ProofMode() != lock.ProofMode() ? 1u : 0u;
                gateBad += port.gate.State() != ref.State() ? 1u : 0u;
                opened = opened || ref.Composing();
                if (!ten) {   // compose: the rule's ComposeRgba8 on a pattern frame against the compose body
                    std::vector<uint8_t> g8(size_t(w) * h * 4);
                    for (size_t i = 0; i < g8.size(); ++i) g8[i] = uint8_t((uint32_t(i) * 2654435761u + uint32_t(f) * 40503u) >> 13);
                    std::vector<uint32_t> gp; Pack8(g8, w, h, pw, gp);
                    lock.ComposeRgba8(g8.data(), size_t(w) * 4, prevRgba.data(), size_t(w) * 4);
                    port.Compose(gp.data(), gp.data(), prev.data(), pw * 4);
                    for (int y = 0; y < h; ++y) byteBad += std::memcmp(&gp[size_t(y) * pw], &g8[size_t(y) * w * 4], size_t(w) * 4) ? 1u : 0u;
                }
                prev = cur; prevRgba = rgba;
            }
            const bool wantOpen = std::strcmp(name, "logo") == 0;
            CHECK(stateBad == 0 && weightBad == 0 && byteBad == 0 && countBad == 0 && gateBad == 0,
                  "scene %s %s: state %llu, weight %llu, composed rows %llu, count %llu, gate %llu mismatches", name, ten ? "RGB10A2" : "RGBA8",
                  (unsigned long long)stateBad, (unsigned long long)weightBad, (unsigned long long)byteBad, (unsigned long long)countBad, (unsigned long long)gateBad);
            CHECK(opened == wantOpen, "scene %s %s: the Auto gate %s (want %s)", name, ten ? "RGB10A2" : "RGBA8", opened ? "opened" : "stayed closed", wantOpen ? "open" : "closed");
            std::printf("HUD Lock (nvl kernel bodies): scene %s %s 448x256, 150 frames: state %llu, weight %llu, composed rows %llu, count %llu, gate %llu mismatches; Auto %s; last count %u locked, %u moving\n",
                        name, ten ? "RGB10A2" : "RGBA8", (unsigned long long)stateBad, (unsigned long long)weightBad, (unsigned long long)byteBad, (unsigned long long)countBad,
                        (unsigned long long)gateBad, opened ? "composing" : "counting only", port.cad.LockedPixels(), port.cad.MovingPixels());
        }

    // (4) compose identities on both packings: weight 0 keeps the generated word, 1 takes A's colour (alpha kept), and
    // lerp(A, A) is A for every code (the cut guard's hold of A needs no compose)
    unsigned idBad = 0;
    const float ws[] = { 0.f, 1e-7f, 0.25f, 0.5f, 0.999f, 1.f };
    for (int ten = 0; ten <= 1; ++ten) {
        const uint32_t top = ten ? 1023u : 255u, sh = ten ? 10u : 8u, alpha = ten ? 0x80000000u : 0x7F000000u;
        for (uint32_t v = 0; v <= top; ++v) {
            const uint32_t a = v | ((top - v) << sh) | ((v / 2) << (2 * sh)) | alpha;
            const uint32_t g = (top - v) | (v << sh) | ((v / 3) << (2 * sh)) | (ten ? 0x40000000u : 0x11000000u);
            for (float wt : ws) idBad += HudComposeWord(a, a, wt, ten != 0) != a ? 1u : 0u;
            idBad += HudComposeWord(g, a, 0.f, ten != 0) != g ? 1u : 0u;
            idBad += HudComposeWord(g, a, 1.f, ten != 0) != ((a & ~(ten ? 0xC0000000u : 0xFF000000u)) | (g & (ten ? 0xC0000000u : 0xFF000000u))) ? 1u : 0u;
        }
    }
    CHECK(idBad == 0, "compose identities: %u failures", idBad);

    // (4b) the areas left alone, by the same body: inside a box the word is A's to the last code, outside the picture as made, on the edge the mix by the larger weight
    for (int ten = 0; ten <= 1; ++ten) for (int locked = 0; locked <= 1; ++locked) for (const char* list : { "BottomRight;30.5,20,25.3,30.1", "TopRight;0,70,20,25" }) {
        constexpr int w = 333, h = 199; const pm::areas::List boxes = *pm::areas::Read(list); const HudAreas areas = HudAreasOf(boxes, h); const unsigned pitch = w * 4;
        std::vector<uint32_t> made(size_t(w) * h), a(made.size()), got; std::vector<float> lock(made.size()); uint32_t r = 7; size_t in = 0, out = 0, edge = 0, filled = 0;
        for (size_t i = 0; i < made.size(); ++i) { made[i] = r = r * 1664525u + 1013904223u; a[i] = r = r * 1664525u + 1013904223u; lock[i] = i % 5 ? 0.f : float(r >> 24) / 255.f; }
        got = made;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) HudComposeThread(x, y, got.data(), pitch, got.data(), pitch, a.data(), pitch, locked ? lock.data() : nullptr, areas, w, h, ten != 0);
        const uint32_t alpha = ten ? 0xC0000000u : 0xFF000000u;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + size_t(x); const float k = std::max(locked ? lock[i] : 0.f, pm::areas::Weight(float(x) + 0.5f, float(y) + 0.5f, w, h, pm::areas::Feather(h), boxes));
            if (k >= 1) { ++filled; in += got[i] != ((a[i] & ~alpha) | (made[i] & alpha)); } else if (k <= 0) out += got[i] != made[i]; else edge += got[i] != HudComposeWord(made[i], a[i], k, ten != 0);
        }
        CHECK(!in && !out && !edge && filled > 500, "areas \"%s\", %s, lock %d: wrong inside %zu of %zu, outside %zu, on the edge %zu", list, ten ? "RGB10A2" : "RGBA8", locked, in, filled, out, edge);
    }

    // (5) the setting: HudLock / hud_lock words, the default Auto, the plan carries it only with frame generation
    auto get = [](const char* n) -> std::string { return std::string(n) == "HudLock" ? " Off " : ""; };
    Settings s = LoadSettings(get);
    CHECK(s.hudLock == hd::kOff, "HudLock=Off from the ini (%d)", s.hudLock);
    CHECK(LoadSettings([](const char*) { return std::string(); }).hudLock == hd::kAuto, "HUD Lock defaults to Auto");
    CHECK(LoadSettings([](const char* n) { return std::string(std::string(n) == "HudLock" ? "-1" : ""); }).hudLock == hd::kAuto && LoadSettings([](const char* n) { return std::string(std::string(n) == "HudLock" ? "1" : ""); }).hudLock == hd::kOn,
          "the registry's -1 / 1");
    Caps c; c.family = pm::kRtx50; c.vsr = c.hdr = c.vfg = true;
    Source src; src.w = 1920; src.h = 1080; src.fps = 24000.0 / 1001;
    Display d; d.refreshHz = 240;
    Settings sa; Plan p = Decide(sa, src, d, c, Costs{});
    Settings sf = sa; sf.smoother = 1; Plan pf = Decide(sf, src, d, c, Costs{});
    CHECK(p.k >= 2 && p.hudLock == hd::kAuto && pf.k == 1 && pf.hudLock == hd::kOff, "plan: HUD Lock %d at x%d, %d without frame generation", p.hudLock, p.k, pf.hudLock);
    CHECK(std::strcmp(HudModeName(hd::kAuto), "auto") == 0 && std::strcmp(HudModeName(hd::kOn), "on") == 0 && std::strcmp(HudModeName(hd::kOff), "off") == 0, "mode names");
}

// the optical-flow tier, the interpolator choice without VFG, the flow arithmetic
static void TestFlowTier()
{
    Caps c20; c20.family = pm::kRtx20; c20.vsr = c20.hdr = true; c20.vfg = false; c20.nvof = true; c20.vfgWhy = "Turing";
    Costs k20 = CardCosts("GeForce RTX 2070", ArchOf(7, 5, "GeForce RTX 2070"));
    Settings s; Source src; src.w = 1920; src.h = 1080; src.fps = 24000.0 / 1001;
    Display d; d.refreshHz = 144;
    Plan p = Decide(s, src, d, c20, k20);
    CHECK(p.nvof && p.k >= 2 && !p.interpElsewhere,"RTX 20: the optical-flow tier generates: %s", p.why.c_str());
    k20.flowMeasured = 40; k20.warpMeasured = 5;   // a slow measurement: the budget limits the multiplier
    Plan slow = Decide(s, src, d, c20, k20);
    CHECK(slow.k < p.k, "measured costs decide (x%d -> x%d): %s", p.k, slow.k, slow.why.c_str());
    Caps none = c20; none.nvof = false;
    p = Decide(s, src, d, none, Costs());
    CHECK(p.k == 1 && p.interpElsewhere && !p.nvof, "no VFG, no NVOFA: interpolation elsewhere");
    Caps c50; c50.family = pm::kRtx50; c50.vsr = c50.hdr = c50.vfg = c50.nvof = true;
    Settings of = s; of.fgMethod = 1;
    p = Decide(of, src, d, c50, Costs());
    CHECK(p.nvof && p.k >= 2, "optical flow asked for on an RTX 50: %s", p.why.c_str());
    p = Decide(s, src, d, c50, Costs());
    CHECK(!p.nvof && p.k >= 2, "RTX 50: VFG: %s", p.why.c_str());
    // PickInterp
    pmvs::BackendProbe b; b.nvidiaBuilt = b.pushcoreLoaded = true; b.nvidiaNoFg = true; b.gpuFamily = 4;
    std::string why;
    b.mlBuilt = b.mlAvailable = true; b.mlK = 3; b.nvidiaNvof = true; b.nvofK = 3;
    CHECK(pmvs::PickInterp(b, &why) == "ml", "ml measured as high as the optical flow: ml (%s)", why.c_str());
    b.nvofK = 5;
    CHECK(pmvs::PickInterp(b, &why) == "", "the optical flow reaches more: the nvidia backend generates (%s)", why.c_str());
    b.mlK = -1; b.srcHeight = 2160; b.nvofK = 2;
    CHECK(pmvs::PickInterp(b, &why) == "", "4K, ml not measured: optical flow (%s)", why.c_str());
    b.srcHeight = 1080;
    CHECK(pmvs::PickInterp(b, &why) == "ml", "1080p, ml not measured: ml (%s)", why.c_str());
    b.mlAvailable = false; b.nvidiaNvof = false; b.rifeAvailable = true;
    CHECK(pmvs::PickInterp(b, &why) == "rife", "then rife");
    b.rifeAvailable = false;
    CHECK(pmvs::PickInterp(b, &why) == "portable", "then portable");
    // flow arithmetic: at t = 0 the sample for A is the pixel itself, at t = 1 B's; a consistent pair weighs by time
    float a0x, a0y, a1x, a1y;
    IntermediateFlows(0.f, 8.f, 2.f, -8.f, -2.f, a0x, a0y, a1x, a1y);
    CHECK(a0x == 0 && a0y == 0 && a1x == 8 && a1y == 2, "t = 0: A in place, B one full vector away");
    IntermediateFlows(0.5f, 8.f, 0.f, -8.f, 0.f, a0x, a0y, a1x, a1y);
    CHECK(std::fabs(a0x + 4.f) < 1e-6 && std::fabs(a1x - 4.f) < 1e-6, "t = 0.5 linear motion: half a vector each way (%f, %f)", a0x, a1x);
    CHECK(RoundTripWeight(0.5f, 0.f) == 0.5f && RoundTripWeight(0.5f, 4.f) < 0.1f, "a vector that does not come back loses its weight");
}

int main()
{
    TestColour(); TestSeen();
    TestCutGuard();
    TestAuto();
    TestPictureOptions();
    TestFatbin();
    TestSettings();
    TestFlowTier();
    TestHudLock();
    std::printf("nvl_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
