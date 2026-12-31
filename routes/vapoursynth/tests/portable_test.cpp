// portable_test: the R3 parts that need no VapourSynth and no GPU, on every OS (CI: windows, ubuntu, macos).
//  - backend selection (backend.h) and the portable CPU budget;
//  - settings.ini parsing and the Linux / macOS folders (platform.h);
//  - the planar interpolation against PushFPS's own interpolate() (bit-exact up to float rounding on grey pictures);
//  - the portable engine behind the Pipeline on synthetic clips: a moving box at 8 and 10 bits (the generated frames
//    put it where it should be), a hard cut (PushFPS's scene-cut rule fires once and no frame blends the two scenes),
//    a seek, and the output count and order;
//  - the calibration that Auto's budget uses (timings printed).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include "backend.h"
#include "platform.h"
#include "portable_backend.h"
#include "cadence.h"
#include "transitions.h"
#if __has_include("VapourSynth4.h")
#include "vs_content.h"
#define PM_TEST_VS_CONTENT 1
#endif
#include <functional>
#include "veyra/portable/Interpolate.h"
#include "../../../logic/content/content_detect.h"   // CombMeter (interlacing)
#include "pushmpc/hud_scene.h"   // HudScene::noise
#include "pushmpc/cadence_detect.h"   // CadenceMeter (telecine)
#include "pushmpc/interlace_verdict.h" // InterlaceMeter (both, with the give-up)
#include "../../../platform/store/engine_costs.h"   // CostHomeOf: the clock of the store
#include "../../../tests/comb_synth.h"

using namespace pmvs;
using namespace pmvs::portable;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// ------------------------------------------------------------------------------------------------ synthetic clips
struct Frame3 { int w = 0, h = 0, bits = 8; std::vector<uint8_t> p[3]; YuvView View() const; };
YuvView Frame3::View() const
{
    YuvView v; v.width = w; v.height = h; v.bits = bits;
    const int bps = bits > 8 ? 2 : 1;
    for (int i = 0; i < 3; ++i) { v.data[i] = p[i].data(); v.stride[i] = ptrdiff_t(i ? (w + 1) / 2 : w) * bps; }
    return v;
}
static void Put(Frame3& f, int plane, int x, int y, int v8)
{
    const int w = plane ? (f.w + 1) / 2 : f.w;
    const int v = v8 << (f.bits - 8);
    if (f.bits <= 8) f.p[plane][size_t(y) * size_t(w) + size_t(x)] = uint8_t(v);
    else { const uint16_t s = uint16_t(v); std::memcpy(&f.p[plane][(size_t(y) * size_t(w) + size_t(x)) * 2], &s, 2); }
}
static int Get(const std::vector<uint8_t>& p, int w, int bits, int x, int y)
{
    if (bits <= 8) return p[size_t(y) * size_t(w) + size_t(x)];
    uint16_t s; std::memcpy(&s, &p[(size_t(y) * size_t(w) + size_t(x)) * 2], 2); return s;
}
// scene 0: a horizontal gradient with a bright textured 64x64 box (U high) at (40 + 6 s, 30 + 2 s); scene 1: another picture
constexpr int kW = 384, kH = 224, kBox = 64;
static double BoxX(double s) { return 40 + 6 * s + (kBox - 1) / 2.0; }
static double BoxY(double s) { return 30 + 2 * s + (kBox - 1) / 2.0; }
static Frame3 MakeFrame(int s, int bits, int scene)
{
    Frame3 f; f.w = kW; f.h = kH; f.bits = bits;
    const int bps = bits > 8 ? 2 : 1;
    for (int i = 0; i < 3; ++i) f.p[i].assign(size_t(i ? (kW / 2) * (kH / 2) : kW * kH) * size_t(bps), 0);
    const int bx = 40 + 6 * s, by = 30 + 2 * s;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            int v;
            if (scene == 0) v = (x >= bx && x < bx + kBox && y >= by && y < by + kBox) ? 190 + (((x - bx) / 4 + (y - by) / 4) & 1) * 50 + ((x - bx) * 7 % 13) : 30 + x * 80 / kW;
            else v = 200 - ((x / 12 + y / 12) & 1) * 150;   // a checkerboard: nothing of scene 0 explains it
            Put(f, 0, x, y, v);
        }
    for (int y = 0; y < kH / 2; ++y)
        for (int x = 0; x < kW / 2; ++x) {
            const bool inBox = scene == 0 && 2 * x >= bx && 2 * x < bx + kBox && 2 * y >= by && 2 * y < by + kBox;
            Put(f, 1, x, y, inBox ? 200 : 128);
            Put(f, 2, x, y, scene == 1 ? 90 : 128);
        }
    return f;
}
// the centroid of the pixels above a threshold (8-bit units)
static bool Centroid(const std::vector<uint8_t>& p, int w, int h, int bits, int thr8, double& cx, double& cy, int& n)
{
    double sx = 0, sy = 0; n = 0;
    const int thr = thr8 << (bits - 8);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) if (Get(p, w, bits, x, y) > thr) { sx += x; sy += y; ++n; }
    if (!n) return false;
    cx = sx / n; cy = sy / n; return true;
}

// ------------------------------------------------------------------------------------------------ test backend glue
struct Harness {
    int bits = 8, k = 4, frames = 12, cutAt = -1;   // cutAt: the first frame of scene 1
    int hold = 1;                                   // held frames: each drawing shown for `hold` source frames (Dedup on when > 1)
    std::map<int64_t, Frame3> src;
    struct Buf { Frame3 f; bool live = false; int64_t pts = 0; bool generated = false; };
    std::vector<Buf> bufs;
    PortableBackend<int> be;
    Pipeline<int> pipe;
    void Init()
    {
        std::string err;
        Config c; c.width = kW; c.height = kH; c.bits = bits;
        be.engine.Configure(c, err);
        const double dur = SrcDur100ns(24000, 1001);
        pipe.Init(k, frames, dur);
        be.dedup = hold > 1; be.srcFrames = frames;
        pipe.SetLookahead(be.Lookahead());
        pipe.Reset();
        be.grid = &pipe.GridOf();
        be.source = [this](int64_t s, YuvView& v) {
            if (s < 0 || s >= frames) return false;
            auto it = src.find(s);
            if (it == src.end()) it = src.emplace(s, MakeFrame(int(s / hold * hold), bits, cutAt >= 0 && s >= cutAt ? 1 : 0)).first;
            v = it->second.View();
            return true;
        };
        be.alloc = [this](YuvOut& o, int& h) {
            size_t i = 0;
            while (i < bufs.size() && bufs[i].live) ++i;
            if (i == bufs.size()) bufs.emplace_back();
            Buf& b = bufs[i];
            b.live = true;
            b.f = MakeFrame(0, bits, 0);   // overwritten
            for (int p = 0; p < 3; ++p) { o.data[p] = b.f.p[p].data(); o.stride[p] = b.f.View().stride[p]; }
            h = int(i);
            return true;
        };
        be.release = [this](int h) { bufs[size_t(h)].live = false; };
        be.tag = [this](int64_t pts, bool gen, int h) { bufs[size_t(h)].pts = pts; bufs[size_t(h)].generated = gen; };
    }
    // output n as the plugin would ask for it; copies the frame out
    bool Produce(int64_t n, Frame3& out, bool& generated, bool& repeated, std::string& err)
    {
        int64_t from, to;
        pipe.Requests(n, from, to);
        auto r = pipe.Produce(n, from, be, 2000);
        if (!r.ok) { err = r.err; return false; }
        out = bufs[size_t(r.frame)].f; generated = bufs[size_t(r.frame)].generated; repeated = r.repeated;
        return true;
    }
};

static bool SamePlanes(const Frame3& a, const Frame3& b) { for (int i = 0; i < 3; ++i) if (a.p[i] != b.p[i]) return false; return true; }

// ------------------------------------------------------------------------------------------------ tests
static void TestSelect()
{
    BackendProbe p;
    p.nvidiaBuilt = true; p.pushcoreLoaded = true; p.gpuFamily = 1; p.gpuName = "RTX 5090";
    auto c = SelectBackend("auto", p);
    CHECK(c.ok && c.kind == BackendKind::Nvidia, "%s", c.why.c_str());
    c = SelectBackend("", p); CHECK(c.kind == BackendKind::Nvidia, "empty = auto");
    p.rifeAvailable = true;
    c = SelectBackend("Auto", p); CHECK(c.kind == BackendKind::Nvidia, "RTX wins over rife: %s", c.why.c_str());
    p.gpuFamily = 5;   // GTX without any GPU frame generation files: not usable -> rife
    c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Rife, "GTX, no FG files -> rife: %s", c.why.c_str());
    p.capsAvailable = 1u << 3;   // FSR FG installed: pushcore on any DirectX 12 GPU (T5b item 1)
    c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Nvidia && c.why.find("DirectX 12") != std::string::npos, "GTX + FSR FG -> pushcore over rife: %s", c.why.c_str());
    p.anyGpuDisabled = true;     // off switch: the old RTX-only rule
    c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Rife && c.why.find("PUSHMPC_DISABLE_ANYGPUCORE") != std::string::npos, "%s", c.why.c_str());
    p.anyGpuDisabled = false; p.capsAvailable = 0;
    p.rifeAvailable = false;
    c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Portable, "GTX, no FG files, no rife -> portable: %s", c.why.c_str());
    p.gpuFamily = 7;   // RDNA 3
    c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Portable && c.why.find("no GPU frame generation method") != std::string::npos, "%s", c.why.c_str());
    for (uint32_t fam : { 6u, 7u, 8u, 9u, 11u, 12u }) {   // RDNA4..1, Intel, other (Snapdragon): PushFlow installed
        p.gpuFamily = fam; p.capsAvailable = 1u << 2;
        c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Nvidia, "family %u + PushFlow -> pushcore: %s", fam, c.why.c_str());
    }
    p.gpuFamily = 0; c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Portable, "unknown family (no hardware adapter) -> not pushcore: %s", c.why.c_str());
    c = SelectBackend("pushcore", p); CHECK(c.ok && c.kind == BackendKind::Nvidia, "pushcore is an alias of nvidia");
    p.gpuFamily = 7; p.capsAvailable = 0;
    p.gpuFamily = 1; p.pushcoreLoaded = false;   // RTX, but pushcore missing
    c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Portable && c.why.find("pushcore is not present") != std::string::npos, "%s", c.why.c_str());
    p.rifeAvailable = true;
    c = SelectBackend("auto", p); CHECK(c.kind == BackendKind::Rife, "%s", c.why.c_str());
    BackendProbe lin; lin.rifeAvailable = false;   // Linux / macOS build
    c = SelectBackend("auto", lin); CHECK(c.kind == BackendKind::Portable && c.why.find("no pushcore backend") != std::string::npos, "%s", c.why.c_str());
    c = SelectBackend("nvidia", lin); CHECK(!c.ok && c.kind == BackendKind::Nvidia, "nvidia asked on a build without it");
    c = SelectBackend("nvidia", p); CHECK(c.ok && c.kind == BackendKind::Nvidia, "nvidia asked: kept even without pushcore (its own error)");
    c = SelectBackend("rife", lin); CHECK(c.kind == BackendKind::Portable, "rife asked, absent -> portable");
    {   // the ml backend (pmml): after nvidia, before rife; only with its runtime installed
        BackendProbe m; m.mlBuilt = true; m.mlAvailable = true; m.rifeAvailable = true;
        c = SelectBackend("auto", m); CHECK(c.kind == BackendKind::Ml && c.why.find("pmml") != std::string::npos, "ml before rife: %s", c.why.c_str());
        m.nvidiaBuilt = true; m.pushcoreLoaded = true; m.gpuFamily = 2;
        c = SelectBackend("auto", m); CHECK(c.kind == BackendKind::Nvidia, "RTX wins over ml: %s", c.why.c_str());
        c = SelectBackend("ML", m); CHECK(c.kind == BackendKind::Ml, "ml asked: %s", c.why.c_str());
        m.mlAvailable = false;
        c = SelectBackend("ml", m); CHECK(c.kind == BackendKind::Portable && c.why.find("not installed") != std::string::npos, "%s", c.why.c_str());
        CHECK(std::string(BackendName(BackendKind::Ml)) == "ml", "name");
    }
    lin.rifeAvailable = true;
    c = SelectBackend("RIFE", lin); CHECK(c.kind == BackendKind::Rife, "rife asked");
    c = SelectBackend("portable", p); CHECK(c.kind == BackendKind::Portable, "portable asked on RTX");
    c = SelectBackend("cuda", p); CHECK(!c.ok, "unknown backend is an error");
}

// Auto's plan (logic/auto/portable_k.h) from the facts the rows below name in this order
static pm::PortablePlan Decide(int smoother, double fps, double hz, int h, double pairMs, double genMs, bool gpu = false, double showMs = -1, int vrr = -1)
{
    return pm::DecidePortable({ { smoother, fps, hz, h, vrr, gpu, showMs, false, pairMs, genMs }, pm::policy::Current().def, pm::kRouteVsPortable });   // the default preset
}

static void TestBudget()
{
    // capture renders any timestep per refresh: K1's measured fits fact (2.8 + 2 x 5.6 = 14.0 of 35.5 ms) plans every refresh, not x2
    const auto e = pm::DecidePortable({ { 0, 23.976, 60, 1080, -1, false, -1, true, 2.8, 5.6 }, pm::policy::Current().def, pm::kRouteCapture });
    CHECK(e.mode == pm::PortablePlan::EveryRefresh, "capture facts: every refresh, not x2 (mode %d, k %d)", int(e.mode), e.k);
    // 1080p23.976 on 240 Hz: display x10; cost 8 + (k - 1) x 3: x9 fits (8 + 24 = 32 <= 35.5), x10 not with its 1 ms spare; at a
    // fixed 240 Hz x6 to x9 hold frames as long as x5 (2 refreshes) and are uneven: x5, the even cadence
    auto r = Decide(0, 23.976, 240, 1080, 8, 3);
    CHECK(r.k == 5 && r.why.find("even cadence") != std::string::npos, "k %d: %s", r.k, r.why.c_str());
    // one new frame per refresh needs 1 ms spare: 30 fps x2 on 60 Hz costs 14 + 13.9 = 27.9 of 28.4 ms, + 1 does not fit -> x1
    r = Decide(0, 29.97, 60, 1080, 14, 13.9);
    CHECK(r.k == 1, "x2 at one frame per refresh needs the spare: %d (%s)", r.k, r.why.c_str());
    r = Decide(0, 23.976, 60, 1080, 8, 3); CHECK(r.k == 2, "60 Hz -> x2: %d", r.k);
    r = Decide(0, 23.976, 240, 2160, 8, 3); CHECK(r.k == 2 && r.why.find("capped") != std::string::npos, "4K capped at x2: %s", r.why.c_str());
    r = Decide(0, 23.976, 240, 2160, 40, 10); CHECK(r.k == 1 && r.why.find("too slow") != std::string::npos, "slow CPU: %s", r.why.c_str());
    r = Decide(0, 23.976, 0, 1080, 5, 2); CHECK(r.k == 2, "unknown display -> x2");
    r = Decide(0, 59.94, 60, 1080, 1, 1); CHECK(r.k == 1, "60 fps on 60 Hz -> x1");
    r = Decide(4, 23.976, 60, 2160, 40, 10); CHECK(r.k == 4 && r.why.find("over the CPU budget") != std::string::npos, "fixed x4 kept: %s", r.why.c_str());
    r = Decide(1, 23.976, 240, 1080, 1, 1); CHECK(r.k == 1, "off");
    r = Decide(0, 29.97, 120, 720, 2, 1); CHECK(r.k == 4, "720p30 on 120 Hz -> x4: %d", r.k);
    r = Decide(0, 23.976, 240, 1080, 8, 5, false, -1, 1); CHECK(r.k == 6, "VRR running (vrr_probe): the largest that fits, x6: %d", r.k);
    r = Decide(0, 23.976, 240, 2160, 2, 1, true, 0.0); CHECK(r.k == 10 && r.costMs < 12.0, "GPU, player full screen: no composition share, x10 (%d, %.1f ms)", r.k, r.costMs);
    {   // the DRM VRR probe runs without crashing anywhere (CI runners: no /dev/dri -> unknown); its answer is a tri-state
        const int w = VrrActive(-1), x = VrrActive(1);
        CHECK(w >= -1 && w <= 1 && x >= -1 && x <= 1, "VRR probes (unknown / full screen) %d / %d", w, x);
        std::printf("  VRR probe: %d\n", w);
    }
    {   // macOS varies the refresh rate for full-screen players only: 48 to 120 Hz screen, a fixed one, one that does not tell
        const int full = MacVrrActive(1, 1 / 120., 1 / 48.), window = MacVrrActive(0, 1 / 120., 1 / 48.), untold = MacVrrActive(-1, 1 / 120., 1 / 48.), fixed = MacVrrActive(1, 1 / 60., 1 / 60.), none = MacVrrActive(1, 0, 0);
        CHECK(full == 1 && window == 0 && untold == -1 && fixed == 0 && none == -1, "macOS VRR: full screen %d, window %d, not told %d, fixed screen %d, no intervals %d", full, window, untold, fixed, none);
    }
    {   // route VRR rows: two screens, the answer is the screen showing the player's window (facts through the one reader seam;
        // the which-screen rules are display.cpp's rows, the per-screen DRM rules vrr.cpp's)
        using pm::display::DisplayFacts; using pm::display::Rect; using DTri = pm::display::Tri; using Facts = std::vector<DisplayFacts>;
        auto scr = [](int64_t col, DTri vrr) { DisplayFacts f; f.desktop = { col * 1920, 0, (col + 1) * 1920, 1080 }; f.vrrOn = vrr; return f; };
        auto ask = [](Facts drm, Facts nv, int fs, Rect win) { return LinuxVrrActive(fs, LinuxVrrIo{ [=] { return drm; }, [=] { return nv; }, [=] { return std::optional<Rect>(win); } }); };
        const Rect onLeft{ 100, 100, 900, 600 }, onRight{ 2020, 100, 2820, 600 };
        const Facts onOff = { scr(0, DTri::Yes), scr(1, DTri::No) }, offOn = { scr(0, DTri::No), scr(1, DTri::Yes) };
        const int a = ask(onOff, {}, -1, onLeft), b = ask(offOn, {}, -1, onLeft), c = ask(offOn, {}, -1, onRight);
        CHECK(a == 1 && b == 0 && c == 1, "route VRR DRM: on/off %d, off/on %d, other window %d", a, b, c);
        // NV-CONTROL: enabled targets only (target 1 stale); one is the player's, several not known. The driver driving a DRM
        // screen picks the source: NV's driver's screen takes NV's answer (DRM's where NV has none), another's keeps DRM's
        auto by = [&](int64_t col, DTri vrr, const char* drv) { DisplayFacts f = scr(col, vrr); f.driver = drv; return f; };
        const Facts nv = NvFacts({ 0 }, true, [](int id) { return id == 0 ? 1 : 0; }), nvTwo = NvFacts({ 0, 1 }, true, [](int id) { return id; }),
                    nvOff = NvFacts({ 0 }, true, [](int) { return 0; }), nvUnk = NvFacts({ 0 }, true, [](int) { return -1; }), mixed = { by(0, DTri::No, "i915"), by(1, DTri::No, kNvDriver) };
        const int one = ask({}, nv, 1, onLeft), win = ask({}, nv, 0, onLeft), two = ask({}, nvTwo, 1, onLeft), off = ask({ by(0, DTri::No, kNvDriver) }, nv, 1, onLeft),
                  unk = ask({ by(0, DTri::Unknown, kNvDriver) }, nv, 1, onLeft), unkWin = ask({ by(0, DTri::Unknown, kNvDriver) }, nv, 0, onLeft),
                  low = ask({ by(0, DTri::Yes, kNvDriver) }, nvOff, 1, onLeft), unread = ask({ by(0, DTri::Yes, kNvDriver) }, nvUnk, 1, onLeft),
                  none = ask({ by(0, DTri::Yes, kNvDriver) }, {}, 1, onLeft), left = ask(mixed, nv, 1, onLeft), right = ask(mixed, nv, 1, onRight),
                  igUnk = ask({ by(0, DTri::Unknown, "i915") }, nv, 1, onLeft), igOn = ask({ by(0, DTri::Yes, "i915") }, nvOff, 1, onLeft),
                  twoScr = ask({ by(0, DTri::No, kNvDriver), by(1, DTri::No, kNvDriver) }, nv, 1, onLeft), twoTgt = ask({ by(0, DTri::Yes, kNvDriver) }, nvTwo, 1, onLeft);
        CHECK(one == 1 && win == 0 && two == -1 && off == 1 && unk == 1 && unkWin == 0 && low == 0 && unread == 1 && none == 1 && left == 0 && right == 1 && igUnk == -1 && igOn == 1
              && twoScr == 0 && twoTgt == 1,
              "route VRR NV: one %d, windowed %d, two %d, NV screen DRM off %d / unknown %d / windowed %d / NV off %d, NV unread %d / none %d, iGPU left %d right %d, iGPU alone unknown %d / on %d, unmatched two screens %d / two targets %d,",
              one, win, two, off, unk, unkWin, low, unread, none, left, right, igUnk, igOn, twoScr, twoTgt);
    }
    {   // X trap row: an error on our connection is recorded, another connection's goes to the player's handler, which is put back
        static XTrap::Handler cur = nullptr; static int forwarded = 0;
        XTrap::Handler player = [](void*, void*) { ++forwarded; return 0; };
        cur = player; int ours = 0, theirs = 0; bool before = true, after = false;
        {
            XTrap t(&ours, [](XTrap::Handler h) { const XTrap::Handler was = cur; cur = h; return was; }, [](void*, int) { return 0; });
            cur(&theirs, nullptr); before = t.failed();
            cur(&ours, nullptr); after = t.failed();
        }
        CHECK(!before && after && forwarded == 1 && cur == player, "X trap: foreign error seen %d, own seen %d, forwarded %d, restored %d", before, after, forwarded, cur == player);
    }
    // up to kPortableMaxK (16, PUSHCORE_MAX_MULTIPLIER): the display's multiple when it fits the budget
    r = Decide(0, 23.976, 240, 1080, 1, 1, true); CHECK(r.k == 10, "GPU 24p on 240 Hz -> x10: %d %s", r.k, r.why.c_str());
    r = Decide(0, 23.976, 360, 1080, 1, 1, true); CHECK(r.k == 15, "GPU 24p on 360 Hz -> x15: %d", r.k);
    r = Decide(0, 23.976, 480, 1080, 1, 1, true); CHECK(r.k == 10, "GPU 24p on a fixed 480 Hz -> x10, the even cadence (x16 holds as long, uneven): %d", r.k);
    r = Decide(0, 23.976, 480, 1080, 1, 1, true, -1, 1); CHECK(r.k == kPortableMaxK, "GPU 24p on 480 Hz with VRR -> x16: %d", r.k);
    r = Decide(12, 23.976, 240, 1080, 1, 1); CHECK(r.k == 12, "fixed x12: %d", r.k);
    r = Decide(20, 23.976, 240, 1080, 1, 1); CHECK(r.k == kPortableMaxK, "fixed above the ceiling -> x16: %d", r.k);
}

static void TestPlatform()
{
    auto m = ParseIni("# PushMPC\n[PushMPC]\nSmoother = 4\r\n; c\nEnable=0\nPortableQuality=\"fast\"\nbad line\nSmoother=3\n");
    CHECK(m["smoother"] == "3" && m["enable"] == "0" && m["portablequality"] == "fast" && m.count("bad line") == 0, "ini");
    // a comment behind a value needs the space before it; quotes keep a value whole
    auto c = ParseIni("Smoother=Off   ; Auto, Off or 2..16\nPortableMotion=blocks\t# note\nMlRuntime=/a;b/c#1\nMlModels=\"/a ; b\" ; note\nDedup= ; none\nBackend=;x\n");
    CHECK(c["smoother"] == "Off" && c["portablemotion"] == "blocks" && c["mlruntime"] == "/a;b/c#1" && c["mlmodels"] == "/a ; b" && c["dedup"].empty() && c["backend"] == ";x", "ini comments");
    auto get = [&](const char* n) { auto it = m.find(LowerAscii(n)); return it == m.end() ? std::string() : it->second; };
    PortableSettings s = LoadPortableSettings(get);
    CHECK(!s.enable && s.smoother == 3 && s.quality == 0 && s.threads == -1, "settings");
    // settings.ini is typed by hand: its spellings and its words without a version, by the one reader; the registry takes none of them
    const auto one = [](const char* key, const char* w, pm::stored::Store store) {
        return pm::stored::Read([&](const char* n) { const std::string v = std::string(n) == key ? w : ""; return pm::stored::Value{ std::wstring(v.begin(), v.end()) }; }, pm::settings::kTable, store); };
    const auto ini = [&](const char* key, const char* w) { return one(key, w, pm::stored::kIni); };
    CHECK(!ini("Enable", " no ").enable && ini("Enable", "Auto").enable && ini("Smoother", "x4").smoother == 4 && ini("Smoother", "1").smoother == pm::kOff && ini("FgQuality", "Medium").fgQuality == pm::FgQuality::Medium
          && ini("Upscaler", "off").upscaler == pm::Upscaler::Off && ini("PortableMotion", "optical-flow").portableMotion == pm::PortableMotion::Nvof, "settings.ini spellings");
    const auto host = [&](const char* key, const char* w) { return one(key, w, pm::stored::kRegistryTyped); };   // the same engines on Windows: typed words, versions
    CHECK(host("FgQuality", "Medium").fgQuality == pm::FgQuality::Auto && host("Upscaler", "off").upscaler == pm::Upscaler::Off && host("FgMethod", "VFG-EMA").fgMethod == pm::FgMethod::VfgEma
          && host("PortableDevice", "cpu").portableDevice == L"cpu", "the engines' own store on Windows");
    const auto reg = [&](const char* key, const char* w) { return one(key, w, pm::stored::kRegistry); };
    CHECK(reg("Enable", " no ").enable && reg("Smoother", "x4").smoother == pm::kAuto && reg("FgQuality", "Medium").fgQuality == pm::FgQuality::Auto && reg("Upscaler", "off").upscaler == pm::Upscaler::Auto
          && reg("PortableMotion", "nvof") == pm::Settings{}, "the registry's rules stay its own");
    auto opt = [](const char* k, const char* w, pm::Settings p = {}) { pm::stored::Over(p, [&](const char* n) { return std::string(std::string(n) == k ? w : ""); }); return ToPortable(p); };   // an option over the settings
    pm::Settings five, seven; five.smoother = 5; seven.smoother = 7;
    { pm::Settings nis; nis.upscaler = pm::Upscaler::Nis; CHECK(opt("sharper", "Off").upscaler == "off" && opt("sharper", "Off", nis).upscaler == "off" && opt("sharper", "Auto", nis).upscaler == "nis" && opt("sharper", "2").upscaler == "auto", "Upscaling: Off is every engine's"); }
    CHECK(opt("smoother", "Auto", five).smoother == 0 && opt("smoother", "Off").smoother == 1 && opt("smoother", "x4").smoother == 4 && opt("smoother", "9").smoother == 9 && opt("smoother", "x16").smoother == 16 && opt("smoother", "17").smoother == 0 && opt("smoother", "", seven).smoother == 7
          && opt("smoother", "1x", five).smoother == 1 && opt("smoother", "junk", five).smoother == 5, "smoother words");
    // the store's patch (platform/store/ini.h): only a changed key's value changes; every other line stays byte-equal; parse -> patch
    // -> parse again reads the change and keeps the rest
    struct PatchRow { const char* text; pm::ini::Changes changes; const char* want; };
    const PatchRow rows[] = {
        { "# PushMPC\r\n[PushMPC]\r\nSmoother = x4   ; note\r\nEnable=1 ; on\r\nUnknownKey=keep\r\n", { { "Enable", "0" } }, "# PushMPC\r\n[PushMPC]\r\nSmoother = x4   ; note\r\nEnable=0 ; on\r\nUnknownKey=keep\r\n" },
        { "smoother=3\nSMOOTHER=5\n; c\nDedup=1", { { "Smoother", "4" }, { "Dedup", std::nullopt }, { "MlModels", "/a ; b" } }, "smoother=4\nSMOOTHER=4\n; c\nMlModels=\"/a ; b\"\n" },
        { "MlModels=\"/a ; b\" ; note\nSmoother = x4\n", { { "MlModels", "/c" }, { "Smoother", "x4" } }, "MlModels=/c ; note\nSmoother = x4\n" },
    };
    for (const PatchRow& r : rows) {
        const std::string got = pm::ini::Patch(r.text, r.changes);
        auto want = ParseIni(r.text);
        for (const auto& [k, v] : r.changes) { if (v) want[LowerAscii(k)] = *v; else want.erase(LowerAscii(k)); }
        CHECK(got == r.want && ParseIni(got) == want, "ini patch row %d: [%s]", int(&r - rows), got.c_str());
    }
    pm::Settings six = pm::ini::Read("# mine\nCustomKey=1\nSmoother=x4 ; hand\n"); six.smoother = 6;
    const std::string saved = pm::ini::Patched("# mine\nCustomKey=1\nSmoother=x4 ; hand\n", six);
    CHECK(pm::ini::Read(saved) == six && saved.rfind("# mine\nCustomKey=1\nSmoother=6 ; hand\n", 0) == 0, "ini patch of settings reads back: [%s]", saved.c_str());
    // players read settings.ini again when it changed (live 1:1 with the app), a same-size save within one clock tick too: this
    // scratch file's time is set back to the first save's, as two saves in one tick leave it
    const std::string live = (std::filesystem::temp_directory_path() / "pm-ini-reread.ini").string();
    pm::ini::Replace(live, "Smoother=4\n"); const auto tick = std::filesystem::last_write_time(live); const std::string first = pm::ini::Get(live, "Smoother");
    pm::ini::Replace(live, "Smoother=6\n"); std::filesystem::last_write_time(live, tick); const std::string second = pm::ini::Get(live, "Smoother");
    // one load = one version: the app saves another version while the load looks keys up (the source writes it after its first read)
    const char* kWas = "Enable=0\nSmoother=4\nDedup=0\n";
    int reads = 0;
    const pm::Settings loaded = pm::ini::Load([&] { pm::ini::Replace(live, reads++ ? "Enable=1\nSmoother=16\nDedup=1\n" : kWas); return pm::ini::Current(live); });
    std::filesystem::remove(live);
    CHECK(first == "4" && second == "6", "ini re-read: %s then %s", first.c_str(), second.c_str());
    CHECK(loaded == pm::ini::Read(kWas), "one load, one version: Enable %d Smoother %d Dedup %d", int(loaded.enable), int(loaded.smoother), int(loaded.dedup));
    CHECK(ResolveSettingsIni("", "/home/u") == "/home/u/.config/pushmpc/settings.ini", "ini home");
    CHECK(ResolveSettingsIni("/x/cfg", "/home/u") == "/x/cfg/pushmpc/settings.ini", "ini xdg");
    CHECK(ResolveSettingsIni("relative", "/home/u") == "/home/u/.config/pushmpc/settings.ini", "relative XDG ignored (spec)");
    CHECK(ResolvePosixLogDir("", "", "/home/u", false) == "/home/u/.local/state/pushmpc/logs", "linux logs");
    CHECK(ResolvePosixLogDir("", "/st", "/home/u", false) == "/st/pushmpc/logs", "xdg state");
    CHECK(ResolvePosixLogDir("", "/st", "/Users/u", true) == "/Users/u/Library/Logs/PushMPC", "mac logs");
    CHECK(ResolvePosixLogDir("/tmp/l", "", "/home/u", true) == "/tmp/l", "override");
}

// the planar port against PushFPS's interpolate() on a grey picture (R = G = B = Y)
static void TestPortMatchesCore()
{
    using namespace veyra::portable;
    const Frame3 fa = MakeFrame(2, 8, 0), fb = MakeFrame(3, 8, 0);
    Picture pa, pb;
    Bgra ba(kW, kH), bb(kW, kH);
    for (int i = 0; i < 3; ++i) {
        const int w = i ? kW / 2 : kW, h = i ? kH / 2 : kH;
        pa.p[i].w = pb.p[i].w = w; pa.p[i].h = pb.p[i].h = h;
        pa.p[i].px.resize(size_t(w) * h); pb.p[i].px.resize(size_t(w) * h);
        for (size_t j = 0; j < pa.p[i].px.size(); ++j) { pa.p[i].px[j] = fa.p[i][j]; pb.p[i].px[j] = fb.p[i][j]; }
    }
    for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) {
        uint8_t* a = ba.pixel(x, y); uint8_t* b = bb.pixel(x, y);
        a[0] = a[1] = a[2] = fa.p[0][size_t(y) * kW + x]; b[0] = b[1] = b[2] = fb.p[0][size_t(y) * kW + x];
    }
    const Pyramid ya = Pyramid::of(lumaOf(ba), 4), yb = Pyramid::of(lumaOf(bb), 4);
    const MotionEstimator est;
    const MotionField f = est.estimate(ya, yb), k = est.estimate(yb, ya);
    CHECK(!f.sceneCut && !k.sceneCut, "no cut on a moving box");
    for (float t : { 0.25f, 0.5f, 0.75f }) {
        Bgra core;
        interpolate(ba, bb, f, k, nullptr, t, core, 1);
        Picture mine;
        InterpolatePlanes(pa, pb, f, k, t, 255, mine, *pm::RowCrew::Of(3));
        int maxd = 0; size_t diff = 0;
        for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) {
            const int d = std::abs(int(core.pixel(x, y)[1]) - int(mine.p[0].px[size_t(y) * kW + x]));
            maxd = std::max(maxd, d); diff += d ? 1 : 0;
        }
        CHECK(maxd <= 1 && diff * 1000 <= size_t(kW) * kH, "t %.2f: max diff %d, %zu pixels differ", double(t), maxd, diff);
    }
}

static void TestMovingBox(int bits)
{
    Harness hs; hs.bits = bits; hs.k = 4; hs.frames = 12;
    hs.Init();
    double worst = 0, worstC = 0; int generated = 0;
    std::string err;
    for (int64_t n = 0; n < 4 * 10; ++n) {
        Frame3 f; bool gen = false, rep = false;
        if (!hs.Produce(n, f, gen, rep, err)) { CHECK(false, "produce %lld: %s", (long long)n, err.c_str()); return; }
        const double s = double(n) / hs.k;
        CHECK(gen == (n % hs.k != 0) && !rep, "n %lld: generated %d repeated %d", (long long)n, gen, rep);
        if (n % hs.k == 0) { CHECK(SamePlanes(f, MakeFrame(int(n / hs.k), bits, 0)), "real frame %lld unchanged", (long long)n); continue; }
        ++generated;
        double cx, cy; int cnt;
        if (!Centroid(f.p[0], kW, kH, bits, 150, cx, cy, cnt)) { CHECK(false, "no box in %lld", (long long)n); continue; }
        const double e = std::hypot(cx - BoxX(s), cy - BoxY(s));
        worst = std::max(worst, e);
        CHECK(e <= 1.25 && cnt > kBox * kBox * 8 / 10 && cnt < kBox * kBox * 12 / 10, "%d-bit n %lld: box at %.2f,%.2f expected %.2f,%.2f (%d px)", bits, (long long)n, cx, cy, BoxX(s), BoxY(s), cnt);
        if (Centroid(f.p[1], kW / 2, kH / 2, bits, 164, cx, cy, cnt)) {
            const double ec = std::hypot(2 * cx + 0.5 - BoxX(s), 2 * cy + 0.5 - BoxY(s));
            worstC = std::max(worstC, ec);
            CHECK(ec <= 2.0, "%d-bit n %lld: chroma box off by %.2f px (luma px; one chroma sample = 2)", bits, (long long)n, ec);
        } else CHECK(false, "no chroma box in %lld", (long long)n);
    }
    CHECK(generated == 30, "generated %d", generated);
    CHECK(hs.be.engine.Stat().cuts == 0, "no cuts on a moving box: %llu", (unsigned long long)hs.be.engine.Stat().cuts);
    std::printf("  moving box %d-bit: %d generated frames, worst position error %.3f px (luma), %.3f px (chroma)\n", bits, generated, worst, worstC);
}

static void TestHardCut()
{
    Harness hs; hs.bits = 8; hs.k = 4; hs.frames = 12; hs.cutAt = 6;
    hs.Init();
    std::string err;
    const Frame3 before = MakeFrame(5, 8, 0), after = MakeFrame(6, 8, 1);
    for (int64_t n = 0; n < 4 * 10; ++n) {
        Frame3 f; bool gen = false, rep = false;
        if (!hs.Produce(n, f, gen, rep, err)) { CHECK(false, "produce %lld: %s", (long long)n, err.c_str()); return; }
        if (n > 5 * 4 && n < 6 * 4) {   // the pair (5, 6): the nearer real frame, never a blend
            const int j = int(n % 4);
            CHECK(SamePlanes(f, j * 2 < 4 ? before : after), "cut pair n %lld (t %.2f) is the nearer real frame", (long long)n, j / 4.0);
        }
    }
    CHECK(hs.be.engine.Stat().cuts == 1, "exactly one scene cut: %llu", (unsigned long long)hs.be.engine.Stat().cuts);
}

// the block rule alone errs both ways, the agreement of the two motion fields says which: a ripple that moves is explained nowhere, and is no cut; two soft shots of one palette explain each other, and are one
static void TestCutVerdict()
{
    using Scene = pushmpc::hud::scene::HudScene;
    const auto picture = [](int moved, uint32_t shot, uint32_t ripple, int bits) {
        Frame3 f = MakeFrame(0, bits, 0);
        for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x)
            Put(f, 0, x, y, int(60 + 130 * Scene::noise(x + moved, y, 32, shot) + (ripple ? 40 * (double(Scene::hash(uint32_t(x / 2), uint32_t(y / 2), ripple) & 0xFFFF) / 65535 - 0.5) : 0)));
        return f;
    };
    for (const int bits : { 8, 10 }) for (const bool cut : { false, true }) {
        const Frame3 a = picture(0, 1, cut ? 0 : 7, bits), b = cut ? picture(0, 2, 0, bits) : picture(4, 1, 8, bits);
        const auto gray = [&](const Frame3& f) { veyra::portable::Gray g(kW, kH); for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) g.at(x, y) = uint8_t(Get(f.p[0], kW, bits, x, y) >> (bits - 8)); return veyra::portable::Pyramid::of(g, 4); };
        const veyra::portable::MotionEstimator est; const auto ya = gray(a), yb = gray(b); const bool blocks = est.estimate(ya, yb).sceneCut || est.estimate(yb, ya).sceneCut;
        Engine e; Config c; c.width = kW; c.height = kH; c.bits = bits; c.hudLock = 0; std::string err; Frame3 out = a; YuvOut o; for (int i = 0; i < 3; ++i) { o.data[i] = out.p[i].data(); o.stride[i] = out.View().stride[i]; }
        CHECK(e.Configure(c, err) && e.Push(a.View(), false, err) && e.Push(b.View(), true, err), "%s", err.c_str());
        e.Generate(0.25f, o);
        CHECK(blocks != cut && e.PairIsCut() == cut && SamePlanes(out, a) == cut, "%d bits, %s: the block rule %d, the verdict %d, the first picture held %d", bits, cut ? "two shots of one palette" : "a ripple that moves", int(blocks), int(e.PairIsCut()), int(SamePlanes(out, a)));
    }
}

// held frames (Dedup, held_dedup.h) on the CPU route: the box drawn on twos / threes (a drawing every `hold` source
// frames, the same 6 px per source frame as TestMovingBox) must still move evenly: every output that is not a drawing's
// own real frame is generated, with the box where linear motion puts it at output time n / k
static void TestHeldSpan(int hold, int k)
{
    Harness hs; hs.bits = 8; hs.k = k; hs.hold = hold; hs.frames = 16;
    hs.Init();
    double worst = 0;
    std::string err;
    const int64_t last = int64_t(k) * 12;   // outputs 0 .. 12 k - 1 (the clip's end is TestHeldStill's)
    for (int64_t n = 0; n < last; ++n) {
        Frame3 f; bool gen = false, rep = false;
        if (!hs.Produce(n, f, gen, rep, err)) { CHECK(false, "held %d: produce %lld: %s", hold, (long long)n, err.c_str()); return; }
        const int64_t s = n / k;
        const bool drawing = n % k == 0 && s % hold == 0;
        CHECK(gen == !drawing && !rep, "held %d n %lld: generated %d repeated %d (expected generated %d)", hold, (long long)n, gen, rep, !drawing);
        if (drawing) { CHECK(SamePlanes(f, MakeFrame(int(s), 8, 0)), "held %d: drawing %lld unchanged", hold, (long long)s); continue; }
        double cx, cy; int cnt;
        if (!Centroid(f.p[0], kW, kH, 8, 150, cx, cy, cnt)) { CHECK(false, "held %d: no box in %lld", hold, (long long)n); continue; }
        const double t = double(n) / k, e = std::hypot(cx - BoxX(t), cy - BoxY(t));   // expected: BoxX(n / k), BoxY(n / k)
        worst = std::max(worst, e);
        CHECK(e <= 1.5, "held %d n %lld: box at %.2f,%.2f expected %.2f,%.2f", hold, (long long)n, cx, cy, BoxX(t), BoxY(t));
    }
    // every non-drawing source frame submitted is a repeat (the Pipeline submits only as far as the outputs asked for
    // need: through 14 here, the last output being already made by the span that ends at drawing 12 / 14)
    int64_t expect = 0;
    for (int64_t s = 0; s < hs.pipe.NextSubmit(); ++s) expect += s % hold ? 1 : 0;   // submitted 0..14: twos 7, threes 9
    CHECK(hs.pipe.NextSubmit() >= 13, "held %d: submitted through %lld", hold, (long long)hs.pipe.NextSubmit() - 1);
    CHECK(int64_t(hs.be.repeats) == expect, "held %d: %llu repeats (expected %lld)", hold, (unsigned long long)hs.be.repeats, (long long)expect);
    std::printf("  held frames on %ss, x%d: worst position error %.3f px, %llu repeats\n", hold == 2 ? "two" : "three", k, worst, (unsigned long long)hs.be.repeats);
}
// a run longer than the lookahead (a drawing every 5 source frames: 4 repeats) is a still: shown as it is, and only its
// last interval moves (the pair (drawing 0, drawing 5) at t = j / k)
static void TestHeldStill()
{
    Harness hs; hs.bits = 8; hs.k = 2; hs.hold = 5; hs.frames = 12;
    hs.Init();
    std::string err;
    const Frame3 d0 = MakeFrame(0, 8, 0), d5 = MakeFrame(5, 8, 0);
    for (int64_t n = 0; n <= 10; ++n) {
        Frame3 f; bool gen = false, rep = false;
        if (!hs.Produce(n, f, gen, rep, err)) { CHECK(false, "still: produce %lld: %s", (long long)n, err.c_str()); return; }
        if (n <= 8) CHECK(SamePlanes(f, d0) && !gen, "still n %lld: drawing 0 as it is (generated %d)", (long long)n, gen);   // outputs 0..8
        else if (n == 9) {                                                                                  // between 4 and 5: t = 0.5 of (0, 5)
            double cx, cy; int cnt;
            CHECK(gen && Centroid(f.p[0], kW, kH, 8, 150, cx, cy, cnt) && std::hypot(cx - BoxX(2.5), cy - BoxY(2.5)) <= 3.0,
                  "still n 9: generated %d, box at %.2f expected %.2f (half way from drawing 0 to drawing 5)", gen, cx, BoxX(2.5));
        } else CHECK(SamePlanes(f, d5) && !gen, "still n 10: drawing 5");
    }
    // the clip's end: frames 10 (a drawing) and 11 (a repeat, nothing after it) - output 23 is frame 11 as it is
    Frame3 f; bool gen = false, rep = false;
    CHECK(hs.Produce(23, f, gen, rep, err) && SamePlanes(f, MakeFrame(10, 8, 0)), "the clip's end: the last repeat shows drawing 10: %s", err.c_str());
}

static void TestSeekAndOrder()
{
    Harness hs; hs.bits = 8; hs.k = 3; hs.frames = 40;
    hs.Init();
    std::string err;
    Frame3 f; bool gen, rep;
    for (int64_t n = 0; n < 9; ++n) CHECK(hs.Produce(n, f, gen, rep, err), "seq %lld: %s", (long long)n, err.c_str());
    // a seek forward far beyond kMaxGap, then a generated frame first
    const int64_t n = 30 * 3 + 1;
    CHECK(hs.Produce(n, f, gen, rep, err) && gen && !rep, "after the seek: %s", err.c_str());
    double cx, cy; int cnt;
    CHECK(Centroid(f.p[0], kW, kH, 8, 150, cx, cy, cnt) && std::hypot(cx - BoxX(30 + 1 / 3.0), cy - BoxY(30 + 1 / 3.0)) <= 1.0, "seek: box at %.2f,%.2f", cx, cy);
    CHECK(hs.pipe.Count().discontinuities >= 2, "the seek was a reset: %llu", (unsigned long long)hs.pipe.Count().discontinuities);
    // the last source frame: its generated outputs fall back to the real frame
    const int64_t last = 39 * 3 + 2;
    CHECK(hs.Produce(39 * 3, f, gen, rep, err) && hs.Produce(last, f, gen, rep, err) && rep, "the clip's end repeats the last real frame: %s", err.c_str());
    size_t live = 0; for (auto& b : hs.bufs) live += b.live ? 1 : 0;
    CHECK(live <= 96 + 8, "cache bounded: %zu frames live", live);
}

// ------------------------------------------------------------------------------------------------ GPU engine logic
// cadence.h (Dedup's re-timing), the GPU K rule and the upscale decision: pure C++, no GPU
static std::map<int64_t, pmvs::gpu::Shot> RunCadence(int k, int look, int64_t frames, const std::vector<bool>& dup)
{
    pmvs::gpu::Cadence c;
    c.Configure(k, look, frames);
    std::map<int64_t, pmvs::gpu::Shot> out;
    for (int64_t s = 0; s < int64_t(dup.size()); ++s) {
        c.Push(s, dup[size_t(s)]);
        std::vector<pmvs::gpu::Settled> st;
        c.Settle(st);
        for (auto& x : st) out[x.n] = x.shot;
    }
    return out;
}
static void TestCadence()
{
    using pmvs::gpu::Shot;
    auto approx = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    // no Dedup: plain interpolation, every output settled at once
    auto m = RunCadence(4, 0, 100, std::vector<bool>(6, false));
    CHECK(m.size() == 6 + 5 * 3, "plain: %d outputs", int(m.size()));
    CHECK(m[4].kind == Shot::Real && m[4].src == 1, "plain real");
    CHECK(m[5].kind == Shot::Generated && m[5].d0 == 1 && m[5].d1 == 2 && approx(m[5].t, 0.25f), "plain generated 1/4");
    CHECK(m[7].kind == Shot::Generated && approx(m[7].t, 0.75f), "plain generated 3/4");
    // anime on twos (A A B B C C D D), x2, lookahead 2: the duplicates' places get the midpoints
    m = RunCadence(2, 2, 100, { false, true, false, true, false, true, false, true });
    CHECK(m.count(1) && m[1].kind == Shot::Generated && m[1].d0 == 0 && m[1].d1 == 2 && approx(m[1].t, 0.25f), "twos: tau 0.5 -> 0.25 of A..B");
    CHECK(m.count(2) && m[2].kind == Shot::Generated && approx(m[2].t, 0.5f), "twos: the duplicate's place is the midpoint");
    CHECK(m.count(3) && m[3].kind == Shot::Generated && approx(m[3].t, 0.75f), "twos: tau 1.5");
    CHECK(m.count(4) && m[4].kind == Shot::Real && m[4].src == 2, "twos: B real");
    CHECK(!m.count(12), "twos: not settled beyond the lookahead");
    // threes (A A A B B B), x2
    m = RunCadence(2, 2, 100, { false, true, true, false, true, true, false });
    CHECK(m.count(2) && m[2].kind == Shot::Generated && m[2].d0 == 0 && m[2].d1 == 3 && approx(m[2].t, 1.f / 3.f), "threes: 1/3");
    CHECK(m.count(4) && m[4].kind == Shot::Generated && approx(m[4].t, 2.f / 3.f), "threes: 2/3");
    // a still picture longer than the lookahead: held, only its last interval moves
    m = RunCadence(2, 2, 100, { false, true, true, true, true, true, false, false, false });
    CHECK(m.count(4) && m[4].kind == Shot::Hold && m[4].src == 2, "still: held");
    CHECK(m.count(10) && m[10].kind == Shot::Hold, "still: tau 5 held");
    CHECK(m.count(11) && m[11].kind == Shot::Generated && m[11].d0 == 0 && m[11].d1 == 6 && approx(m[11].t, 0.5f), "still: the last interval moves");
    m = RunCadence(1, 2, 100, { false, true, true, true, true, true, false, false, false });
    CHECK(m.count(5) && m[3].kind == Shot::Hold && m[5].kind == Shot::Hold, "still at 1x: held as at any multiplier");
    // the count changes from pair to pair (24p x5, then 30p x4), a drawing held on the way: every output in turn, at its own place in its pair
    {
        pmvs::gpu::Cadence c; c.Configure(5, 2, 100);
        std::vector<pmvs::gpu::Settled> st;
        const int ks[] = { 5, 5, 4, 4, 5 }; const bool held[] = { false, false, true, false, false };
        for (int s = 0; s < 5; ++s) c.Push(s, held[s], ks[s]), c.Settle(st);
        c.Finish(); c.Settle(st);
        size_t i = 0; bool right = st.size() == 1 + 5 + 4 + 4 + 5;
        for (int s = 0; s < 5 && right; ++s) for (int j = s ? 1 : 0; j <= (s ? ks[s] : 0) && right; ++j, ++i)
            right = st[i].n == int64_t(i) && st[i].src == s && st[i].j == (j == ks[s] ? 0 : j) && st[i].k == ks[s];
        CHECK(right, "counts per pair: output %d of %d out of its place", int(i), int(st.size()));
        CHECK(right && approx(st[7].shot.t, 0.25f) && st[7].shot.d0 == 1 && st[7].shot.d1 == 3 && approx(st[6].shot.t, 0.125f) && approx(st[10].shot.t, 0.625f), "counts per pair: the phases over a held drawing");
    }
    // the end of the clip settles everything
    m = RunCadence(2, 2, 4, { false, false, false, false });
    CHECK(m.count(6) && m[6].kind == Shot::Real && m[6].src == 3, "end: all settled");
    // the GPU's K rule has no 1080p cap; the upscale decision
    // 4K: 2 + (k - 1) + k x 1.0 (the player's share per shown frame) + 1 spare fits up to x11; x10 holds each frame one refresh, the even cadence
    auto r = Decide(0, 23.976, 240, 2160, 2, 1, true);
    CHECK(r.k == 10, "GPU at 4K: the display multiple x10 when it fits with the player's share and the spare (%d)", r.k);
    r = Decide(0, 23.976, 240, 2160, 2, 1, true, 3.0);   // a heavy player share: x5 costs 2 + 4 + 15 = 21 ms, x7 29 (over)
    CHECK(r.k == 5 && r.costMs > 20, "GPU: the player's share counts (%d, %.1f ms)", r.k, r.costMs);
    // windowed vs full screen at a fixed 240 Hz: x10 needs 2 + 27 + 10 + 1 spare = 40 ms windowed (over; x8 32 fits), 30 ms full screen
    r = Decide(0, 23.976, 240, 2160, 2, 3, true);
    CHECK(r.k == 5, "GPU at 4K windowed, x10 over the budget: x5, the even cadence (%d: %s)", r.k, r.why.c_str());
    r = Decide(0, 23.976, 240, 2160, 2, 3, true, 0.0);
    CHECK(r.k == 10, "GPU at 4K full screen: x10 (%d: %s)", r.k, r.why.c_str());
    r = Decide(0, 23.976, 240, 2160, 2, 3, true, -1, 1);
    CHECK(r.k == 9, "GPU at 4K windowed with VRR: the largest that fits, x9 (%d: %s)", r.k, r.why.c_str());
    auto u = DecideUpscale("auto", "screen", 3840, 2160, 1920, 1080);
    CHECK(u.kind == kAutoUpscaler && u.w == 3840 && u.h == 2160, "upscale to the screen: %s", u.why.c_str());
    u = DecideUpscale("nis", "screen", 0, 0, 1920, 1080); CHECK(u.kind == GpuUpscaler::None, "unknown screen: none");
    u = DecideUpscale("auto", "4k", 0, 0, 1920, 800); CHECK(u.w == 3840 && u.h == 1600, "scope 4K keeps the aspect: %dx%d", u.w, u.h);
    u = DecideUpscale("off", "4k", 0, 0, 1280, 720); CHECK(u.kind == GpuUpscaler::None, "off");
    u = DecideUpscale("fsr", "screen", 1920, 1080, 1920, 1080); CHECK(u.kind == GpuUpscaler::None, "same size: none");
    CHECK(DecideUpscale("auto", "4k", 0, 0, 1280, 720).byAuto && DecideUpscale("", "4k", 0, 0, 1280, 720).byAuto && !DecideUpscale("NIS", "4k", 0, 0, 1280, 720).byAuto && !DecideUpscale("fsr", "4k", 0, 0, 1280, 720).byAuto, "who chose it");
}

// transitions.h: a dissolve is a linear ramp, motion is not; a flash is a bright frame between two matching ones
static pmvs::gpu::Thumb MakeThumb(int w, int h, std::function<int(int, int)> f)
{
    pmvs::gpu::Thumb t; t.w = w; t.h = h; t.px.resize(size_t(w) * size_t(h));
    double s = 0;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const int v = std::clamp(f(x, y), 0, 255); t.px[size_t(y) * size_t(w) + size_t(x)] = uint8_t(v); s += v; }
    t.mean = s / double(t.px.size());
    return t;
}
static void TestTransitions()
{
    using namespace pmvs::gpu;
    auto sceneA = [](int x, int y) { return 60 + int(50 * std::sin(x * 0.4) * std::cos(y * 0.3)); };
    auto sceneB = [](int x, int y) { return 180 - int(40 * std::sin(x * 0.25 + y * 0.2)); };
    auto mix = [&](double a) { return MakeThumb(64, 36, [&](int x, int y) { return int(std::lround(sceneA(x, y) * (1 - a) + sceneB(x, y) * a)); }); };
    CHECK(LinearTransition(mix(0.25), mix(0.5), mix(0.75)), "dissolve: linear");
    auto fade = [&](double g) { return MakeThumb(64, 36, [&](int x, int y) { return int(std::lround(sceneA(x, y) * g)); }); };
    CHECK(LinearTransition(fade(1.0), fade(0.8), fade(0.6)), "fade: linear");
    auto moved = [&](int dx) { return MakeThumb(64, 36, [&](int x, int y) { return sceneA(x + dx, y); }); };
    CHECK(!LinearTransition(moved(0), moved(2), moved(4)), "motion: not linear");
    CHECK(!LinearTransition(moved(0), moved(0), moved(0)), "still: no transition");
    auto bright = MakeThumb(64, 36, [&](int x, int y) { return sceneA(x, y) + 70; });
    CHECK(Flash(moved(0), bright, moved(0)), "flash");
    CHECK(!Flash(fade(0.6), fade(0.8), fade(1.0)), "a fade is not a flash");
    CHECK(!Flash(moved(0), moved(1), moved(2)), "motion is not a flash");
}

void TestGrain(int& passed, int& failed);   // tests/unit/portable_grain_test.cpp
void TestThreads(int& passed, int& failed);   // tests/unit/portable_threads_test.cpp

static void TestCalibrate()
{
    double warm[] = { 30, 10, 12, 11 };   // a cold first run 3x the warm ones: the seed is the warm median, never the cold run
    int calls = 0;
    std::array<double, 1> m{};
    pm::measure::WarmMedian(3, [&](std::array<double, 1>& s) { s[0] = warm[std::min(calls++, 3)]; return true; }, m);
    CHECK(m[0] == 11 && calls == 4, "seed: warm-up dropped, median of the warm samples (%.1f ms, %d runs)", m[0], calls);
    {   // the engine's own pictures correct a trial's figure (1 s a step): not while the film plays, at its end (the store's rules: logic_test live_cost)
        const auto none = PlanCosts(64, 48, 8, 0, 1, true)(); const auto tried = Measure(64, 48, 8, 0, 1); const auto known = PlanCosts(64, 48, 8, 0, 1, true)();
        CHECK(none.guess && !none.here && none.pairMs >= pm::PortableCosts::kNeverFits && tried && !known.guess && known.genMs == tried->genMs && known.pairMs == PairMs(*tried, true),
              "live cost: an open tries nothing (guess %d), a trial's figure is what the next one reads (%.2f, %.2f ms)", int(none.guess), known.pairMs, known.genMs);
        const auto stored = [] { return Costs().Have(KeyOf(kW, kH, 8, 0, 1)).value_or(Calibration{}); };
        Costs().Try(KeyOf(kW, kH, 8, 0, 1), [] { return std::optional(Calibration{ 1000, 1000, 1000 }); });
        Costs().Give(KeyOf(kW, kH, 10, 0, 1), { 1000, 1000, 1000 });   // a given cost stays
        const auto wall = pm::CostHomeOf(pm::measure::Side::Processor).wallMs;   // the store's clock: a figure of the planted one's own millisecond is not newer than it
        for (const int64_t planted = wall(); wall() == planted;) {}
        Calibration inside; bool slow = false;
        for (const int bits : { 8, 10 }) {
            Harness hs; hs.bits = bits; hs.k = 2; hs.frames = 100000;
            hs.Init();
            std::string e; Frame3 f; bool gen = false, rep = false, made = true;
            // the store's film: after the account's cold seconds, until the window it looks back on holds enough pairs and to spare; an end of its own on a PC too slow for that
            constexpr double kMs = 1e4, kEnd = 45000; std::vector<double> at; size_t from = 0; const double t0 = pm::MonoMs();
            for (int64_t n = 0; made && at.size() - from < 3 * pm::measure::kLeastTimes && n < 2 * hs.frames; ++n) {
                made = hs.Produce(n, f, gen, rep, e);
                const double now = pm::MonoMs() - t0;
                if (now > kEnd) { slow = true; break; }
                if (now > 1.1 * pm::measure::kColdFor / kMs) at.push_back(now);
                while (from < at.size() && at[from] < now - 0.9 * pm::measure::kWindow / kMs) ++from;
            }
            CHECK(made, "live cost: the film plays (%s)", e.c_str());
            if (bits == 8) inside = stored();
        }
        const Calibration after = stored(), given = Costs().Have(KeyOf(kW, kH, 10, 0, 1)).value_or(Calibration{});
        const auto own = [](double ms) { return ms > 0 && ms != 1000; };   // the film's, however fast this PC is
        if (slow) std::printf("NOT EXERCISED: live cost: too slow here: no %d pairs in the %d s a film's figure looks back on\n", int(pm::measure::kLeastTimes), int(pm::measure::kWindow / pm::measure::kSecond));
        else CHECK(inside.meMs == 1000 && inside.genMs == 1000 && own(after.meMs) && own(after.genMs) && own(after.hudMs) && given.meMs == 1000,
              "live cost: a planted 1000 ms a step, %.0f while the film plays, then motion %.2f, picture %.2f, HUD Lock %.2f ms; a given one %.0f", inside.meMs, after.meMs, after.genMs, after.hudMs, given.meMs);
    }
    for (const auto& [w, h] : { std::pair{ 480, 180 }, std::pair{ 1920, 1080 } }) {   // the seed's instrument: printed, decides nothing
        double lo = 1e9, hi = 0, ratio = 0;
        for (int r = 0; r < 3; ++r) {
            const Calibration s = Calibrate(w, h, 8, 0, 1);
            const double ms = s.meMs + s.genMs;
            lo = std::min(lo, ms); hi = std::max(hi, ms); ratio = std::max(ratio, s.coldMs / ms);
        }
        std::printf("  seed %dx%d: warm median %.2f..%.2f ms over 3 calls (spread %.0f %%), cold run up to %.2fx the warm median\n", w, h, lo, hi, 100 * (hi - lo) / lo, ratio);
    }
    const Calibration c = Calibrate(1920, 1080, 8, 0, 1);
    CHECK(c.meMs > 0 && c.genMs > 0, "calibration");
    CHECK(c.hudMs > 0 && PairMs(c, true) == c.meMs + c.hudMs && PairMs(c, false) == c.meMs, "calibration counts HUD Lock's update (%.1f ms) in the per-pair cost", c.hudMs);
    const auto k = Decide(0, 23.976, 240, 1080, PairMs(c, true), c.genMs);
    std::printf("  calibration 1080p 8-bit, %d threads: motion %.1f ms, one generated frame %.1f ms -> %s\n", c.threads, c.meMs, c.genMs, k.why.c_str());
    const Calibration c1 = Calibrate(1920, 1080, 8, 1, 1);
    std::printf("  calibration 1080p 8-bit, 1 thread: motion %.1f ms, one generated frame %.1f ms\n", c1.meMs, c1.genMs);
    const Calibration c4 = Calibrate(3840, 2160, 10, 0, 1);
    const auto k4 = Decide(0, 23.976, 240, 2160, PairMs(c4, true), c4.genMs);
    std::printf("  calibration 2160p 10-bit, %d threads: motion %.1f ms, one generated frame %.1f ms -> %s\n", c4.threads, c4.meMs, c4.genMs, k4.why.c_str());
}

// ContentDetect on the VapourSynth routes: a stream whose measured rate differs from the declared one starts the next
// instance (mpv reloads the script) with the measured rate; the same rate stays as declared
static void TestMeasuredRate()
{
#if PM_TEST_VS_CONTENT
    VSVideoInfo vi{}; vi.width = 1920; vi.height = 1080; vi.format.bitsPerSample = 8; vi.fpsNum = 30000; vi.fpsDen = 1001;
    const std::string key = pmvs::StreamKey(vi);
    VSVideoInfo a = vi; pmvs::ApplyMeasuredRate(a);
    CHECK(a.fpsNum == 30000 && a.fpsDen == 1001, "nothing measured: the declared rate stays (%lld/%lld)", (long long)a.fpsNum, (long long)a.fpsDen);
    { std::lock_guard<std::mutex> lk(pmvs::MemoLock()); pmvs::Memo()[key] = pmvs::StreamMemo{ 23.98, 1 }; }
    VSVideoInfo b = vi; std::string note; pmvs::ApplyMeasuredRate(b, &note);
    CHECK(b.fpsNum == 24000 && b.fpsDen == 1001 && !note.empty(), "a 29.97 tag on a 24p body: 24000/1001 from the measurement (%lld/%lld)", (long long)b.fpsNum, (long long)b.fpsDen);
    { std::lock_guard<std::mutex> lk(pmvs::MemoLock()); pmvs::Memo()[key] = pmvs::StreamMemo{ 29.95, 3 }; }
    VSVideoInfo c = vi; pmvs::ApplyMeasuredRate(c);
    CHECK(c.fpsNum == 30000 && c.fpsDen == 1001 && pmvs::Recall(key).cls == 3, "a measurement within 5 %% keeps the exact declared fraction");
    {   // P791: RunFps, the one rate MlCreate and Choose's estimate use (own stream key: 1280x720)
        VSVideoInfo r{}; r.width = 1280; r.height = 720; r.format.bitsPerSample = 10; r.fpsNum = 30000; r.fpsDen = 1001;
        CHECK(std::fabs(pmvs::RunFps(r) - 29.97) < 0.01, "RunFps, nothing remembered: the declared 29.97 (%.3f)", pmvs::RunFps(r));
        { std::lock_guard<std::mutex> lk(pmvs::MemoLock()); pmvs::Memo()[pmvs::StreamKey(r)] = pmvs::StreamMemo{ 23.98, 1 }; }
        CHECK(std::fabs(pmvs::RunFps(r) - 23.976) < 0.01 && r.fpsNum == 30000, "RunFps, a 24p body remembered under a 29.97 tag: 23.976, the declared vi untouched (%.3f)", pmvs::RunFps(r));
        VSVideoInfo z{}; z.width = 640; z.height = 360; z.format.bitsPerSample = 8;
        CHECK(std::fabs(pmvs::RunFps(z) - 23.976) < 0.001, "RunFps, no rate declared or remembered: 23.976 (%.3f)", pmvs::RunFps(z));
    }
    {   // P798: RunFpsOf, SelectBackend's numbers (pushmpc.vpy passes bits): the rate MlCreate remembered for the node's stream
        // (own stream key: 3840x2160 10-bit; the memo set from a full vi, as MlCreate's node has it)
        VSVideoInfo n{}; n.width = 3840; n.height = 2160; n.format.bitsPerSample = 10; n.format.colorFamily = cfYUV;
        n.format.subSamplingW = n.format.subSamplingH = 1; n.fpsNum = 30000; n.fpsDen = 1001; n.numFrames = 100000;
        CHECK(std::fabs(pmvs::RunFpsOf(3840, 2160, 10, 30000, 1001) - 29.97) < 0.01, "RunFpsOf, nothing remembered: the declared 29.97");
        { std::lock_guard<std::mutex> lk(pmvs::MemoLock()); pmvs::Memo()[pmvs::StreamKey(n)] = pmvs::StreamMemo{ 23.98, 1 }; }
        const double withBits = pmvs::RunFpsOf(3840, 2160, 10, 30000, 1001), noBits = pmvs::RunFpsOf(3840, 2160, 0, 30000, 1001);
        CHECK(std::fabs(withBits - 23.976) < 0.01, "RunFpsOf with bits: the 24p rate remembered under the node's key (%.3f)", withBits);
        CHECK(std::fabs(withBits - pmvs::RunFps(n)) < 1e-9, "RunFpsOf = RunFps of the node itself (MlCreate's rate) (%.3f vs %.3f)", withBits, pmvs::RunFps(n));
        CHECK(std::fabs(noBits - 29.97) < 0.01, "RunFpsOf without bits (an older script): no stream matches, the declared 29.97 (%.3f)", noBits);
        CHECK(std::fabs(pmvs::RunFpsOf(3840, 2160, 10, 0, 1) - 23.976) < 0.001 && std::fabs(pmvs::RunFpsOf(3840, 2160, 10, 0, 0) - 23.976) < 0.001,
              "RunFpsOf, no rate given: 23.976");
    }
#endif
}

// ------------------------------------------------------------------------------------------------ interlacing
// CombMeter (content_detect.h), the meter every route uses for interlaced input (the VapourSynth routes:
// vs_interlace.h), on synthetic luma (tests/comb_synth.h): woven fields from different moments are interlaced within the
// filter's 24 moving frames, the same motion as progressive frames is not, a still never decides (the routes then count
// it as progressive after CombMeter::kGiveUp frames), and 10-bit words measure as 8-bit codes.
static void TestInterlace()
{
    using pushmpc::content::CombMeter;
    const int w = 320, h = 240;
    auto run8 = [&](int woven, int still, int frames, int& at) {
        CombMeter m; std::vector<uint8_t> y(size_t(w) * h); at = -1;
        for (int n = 0; n < frames && m.verdict() == CombMeter::kMeasuring; ++n) {
            pm_comb_synth8(y.data(), w, w, h, n, woven, still);
            if (m.Push(y.data(), w, w, h, 0) != CombMeter::kMeasuring) at = n;
        }
        return m;
    };
    int at = 0;
    CombMeter c = run8(1, 0, 60, at);
    // the field order of a frame needs the frame after it: the kNeed-th judged frame is decided one push later
    CHECK(c.verdict() == CombMeter::kInterlaced && at == CombMeter::kNeed + 1, "woven fields: interlaced after %d frames (%d of %d combed, top/bottom first %d/%d of %d)", at, c.combed(), c.measured(), c.topFirst(), c.bottomFirst(), c.parityMeasured());
    std::printf("interlace: woven 8-bit -> %s, %d of %d moving frames combed\n", c.verdict() == CombMeter::kInterlaced ? "interlaced" : "not interlaced", c.combed(), c.measured());
    c = run8(0, 0, 60, at);
    CHECK(c.verdict() == CombMeter::kProgressive && c.combed() == 0, "progressive motion: progressive (%d of %d combed)", c.combed(), c.measured());
    std::printf("interlace: progressive 8-bit -> %s, %d of %d moving frames combed\n", c.verdict() == CombMeter::kProgressive ? "progressive" : "not progressive", c.combed(), c.measured());
    c = run8(1, 1, CombMeter::kGiveUp, at);
    CHECK(c.verdict() == CombMeter::kMeasuring && c.measured() == 0, "a still: no verdict (%d measured)", c.measured());
    {   // 10-bit (LSB-aligned words, shift 2) and P010 (MSB-aligned, shift 8)
        for (int sh : { 2, 8 }) {
            CombMeter m; std::vector<uint16_t> y(size_t(w) * h);
            for (int n = 0; n < 40 && m.verdict() == CombMeter::kMeasuring; ++n) { pm_comb_synth16(y.data(), w, w, h, n, 1, 0, sh); m.Push(y.data(), w, w, h, sh); }
            CHECK(m.verdict() == CombMeter::kInterlaced, "woven fields in 16-bit words (shift %d): interlaced", sh);
        }
    }
    CHECK(CombMeter::kGiveUp == 240 && CombMeter::kProbe == 400 && CombMeter::kProbeFlagged == 120, "the filter's and Kodi's look");
}

// telecine (cadence_detect.h CadenceMeter): 24p film carried as 60i by 2:3 pulldown (frames AA BB BC CD DD of the film
// frames A..D) is telecine; the same pan woven from two moments per frame (60i video) and as whole frames is not; film
// with a video section after it is still found on the film part
static void TelecineFrame(std::vector<uint8_t>& y, int w, int h, int n, bool video)
{
    // the film frame on the top and on the bottom lines of output frame n (2:3 cycle of five); video: two moments each
    static const int top[5] = { 0, 1, 1, 2, 3 }, bot[5] = { 0, 1, 2, 3, 3 };
    const double tt = video ? n : (4 * (n / 5) + top[n % 5]) * 1.25, tb = video ? n + 0.5 : (4 * (n / 5) + bot[n % 5]) * 1.25;
    for (int r = 0; r < h; ++r)
        for (int c = 0; c < w; ++c) y[size_t(r) * w + c] = uint8_t(pm_comb_synth_value(c, r, (r & 1) ? tb : tt));
}
static void TestTelecine()
{
    using pushmpc::content::CadenceMeter;
    const int w = 320, h = 240;
    std::vector<uint8_t> y(size_t(w) * h);
    auto run = [&](int kind, int videoFrom, int& at) {   // kind 0 telecine, 1 woven video, 2 progressive
        CadenceMeter m; at = -1;
        for (int n = 0; n < CadenceMeter::kGiveUp && m.verdict() == CadenceMeter::kMeasuring; ++n) {
            if (kind == 2) pm_comb_synth8(y.data(), w, w, h, n, 0, 0);
            else TelecineFrame(y, w, h, n, kind == 1 || (videoFrom >= 0 && n >= videoFrom));
            if (m.Push(y.data(), w, w, h, 0) != CadenceMeter::kMeasuring) at = n;
        }
        return m;
    };
    int at = 0;
    CadenceMeter c = run(0, -1, at);
    CHECK(c.verdict() == CadenceMeter::kTelecine, "2:3 pulldown: telecine (%d of %d moving frames combed, phase %d holds %.0f %%, at frame %d)", c.combed(), c.measured(), c.phase(), 100 * c.phaseShare(), at);
    CHECK(c.topFieldFirst(), "2:3 pulldown, top field first: the order measured");
    std::printf("telecine: 2:3 pulldown -> %s, %d of %d moving frames combed, phases %d-%d hold %.0f %%, after %d frames\n", c.verdict() == CadenceMeter::kTelecine ? "telecine" : "not telecine",
                c.combed(), c.measured(), c.phase(), (c.phase() + 1) % 5, 100 * c.phaseShare(), at + 1);
    c = run(1, -1, at);
    CHECK(c.verdict() == CadenceMeter::kNone, "60i video: no telecine (%d of %d combed)", c.combed(), c.measured());
    std::printf("telecine: woven 60i video -> %s, %d of %d moving frames combed\n", c.verdict() == CadenceMeter::kNone ? "no telecine" : "telecine", c.combed(), c.measured());
    c = run(2, -1, at);
    CHECK(c.verdict() == CadenceMeter::kNone, "progressive: no telecine (%d of %d combed)", c.combed(), c.measured());
    c = run(0, 150, at);
    CHECK(c.verdict() == CadenceMeter::kTelecine, "film with a video section later: telecine on the film part");
    {   // progressive pictures with sensor-like noise (combs some frames at random phases): no telecine, decided early
        CadenceMeter m; uint32_t seed = 7; int n = 0;
        for (; n < CadenceMeter::kGiveUp && m.verdict() == CadenceMeter::kMeasuring; ++n) {
            pm_comb_synth8(y.data(), w, w, h, n, 0, 0);
            for (auto& p : y) { seed = seed * 1664525u + 1013904223u; p = uint8_t(std::clamp(int(p) + int((seed >> 24) % 21) - 10, 0, 255)); }
            m.Push(y.data(), w, w, h, 0);
        }
        CHECK(m.verdict() == CadenceMeter::kNone && n < 120, "noisy progressive: no telecine (%d of %d combed, phase share %.2f, after %d frames)", m.combed(), m.measured(), m.phaseShare(), n);
        std::printf("telecine: noisy progressive -> %s, %d of %d moving frames combed, after %d frames\n", m.verdict() == CadenceMeter::kNone ? "no telecine" : "telecine", m.combed(), m.measured(), n);
    }
}

#ifdef PM_TEST_VS_CONTENT
// The VapourSynth routes' flag (vs_content.h IlFlag): _FieldBased 1 / 2 -> interlaced, 0 and not set -> unknown (0 is
// what mpv and the source filters write on any frame not marked interlaced). A 1-line-per-field roll (the same pixels as a
// line-doubled progressive scroll) through InterlaceMeter: flagged interlaced -> interlaced; _FieldBased 0 -> the give-up
// as progressive, said as doubled-ambiguous (GiveUpWhy), not as a still.
static void TestInterlaceFlagVs()
{
    using pushmpc::content::CombMeter;
    using pushmpc::content::InterlaceMeter;
    CHECK(IlFlag(0) == -1 && IlFlag(-1) == -1 && IlFlag(1) == 1 && IlFlag(2) == 1, "IlFlag: 0 / unset -> unknown, 1 / 2 -> interlaced (%d %d %d %d)",
          IlFlag(0), IlFlag(-1), IlFlag(1), IlFlag(2));
    const int w = 720, h = 480;
    auto sv = [](int x, int y) { const double v = 128 + 50 * std::sin(x * 0.05 + y * 0.11) * std::cos(y * 0.3) + 25 * std::sin(y * 0.9 + x * 0.013);
                                 return uint8_t(v < 16 ? 16 : v > 235 ? 235 : v); };
    std::vector<uint8_t> f(size_t(w) * h);
    auto roll = [&](int fr) {   // top field first, rolling down: field k shows the still k lines further on (content_test's roll)
        for (int y = 0; y < h; ++y) { const int k = 2 * fr + (y & 1); for (int x = 0; x < w; ++x) f[size_t(y) * w + x] = sv(x, y - k); } };
    for (int fb : { 2, 0 }) {
        InterlaceMeter im;
        for (int i = 0; i < InterlaceMeter::kGiveUp && im.verdict() == InterlaceMeter::kMeasuring; ++i) { roll(i); im.Push(f.data(), w, w, h, 0, IlFlag(fb)); }
        if (fb == 2)
            CHECK(im.verdict() == InterlaceMeter::kInterlaced && !im.still(), "roll, _FieldBased 2: interlaced (verdict %d after %d frames)", int(im.verdict()), im.frames());
        else
            CHECK(im.verdict() == InterlaceMeter::kProgressive && im.frames() == InterlaceMeter::kGiveUp && im.doubledAmbiguous() &&
                      std::strstr(GiveUpWhy(im.comb()), "doubled-ambiguous") != nullptr,
                  "roll, _FieldBased 0: give-up as progressive, doubled-ambiguous (verdict %d after %d frames, skipped doubled %d)", int(im.verdict()), im.frames(),
                  im.comb().skippedDoubled());
    }
}
#endif

int main()
{
    TestMeasuredRate();
    TestSelect();
    TestBudget();
    TestPlatform();
    TestPortMatchesCore();
    TestMovingBox(8);
    TestMovingBox(10);
    TestHardCut();
    TestCutVerdict();
    TestSeekAndOrder();
    TestHeldSpan(2, 2);
    TestHeldSpan(3, 2);
    TestHeldStill();
    TestCadence();
    TestTransitions();
    TestInterlace();
#ifdef PM_TEST_VS_CONTENT
    TestInterlaceFlagVs();
#endif
    TestTelecine();
    TestGrain(g_pass, g_fail);
    TestThreads(g_pass, g_fail);
    TestCalibrate();
    std::printf("portable_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
