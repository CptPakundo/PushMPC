// pm_pcsr_test: the Direct3D 11 output's pushcore upscaler (pm_pcsr_core.h, the VLC-free part of the output fork's
// pm_pcsr_d3d11.cpp) sharing the process's one pushcore with PushMPC's frame generation filter, on WARP with the stub core
// and the real bridge, both on one D3D11 device (as in VLC):
//   1. pm_pc_decide says the open's multiplier without opening (x1 and x2: the stub log shows no open, flush or reload);
//   2. (a) the output holds the core, the filter at x1 decides and does not open: the output keeps the core;
//   3. (b) the filter at x2 opens and takes the core over: the output closes, waits (backoff, then as long as the filter has it), and
//      opens again after the filter closes;
//   4. (c) taken over again and again: the wait doubles up to 60 s, the output never gives the core up for the stream;
//   5. Auto: the scaler (no core) until the picture is measured as drawn, then pushcore with the anime model; back to the
//      scaler when it leaves drawn, at most one switch per 30 s (first at once); while the filter at x2 has the
//      core nothing runs here;
//   6. the draw: pushcore's P010 picture into an RGB10A2 target keeps 10-bit steps (an RGBA8 one cannot); NV12 into BGRA8;
//   7. timings: the per-picture work (push, wait, drain) on the stub;
//   8. one graph (pm_enlarged_test.h): while the filter has the core, its graph makes the enlarged pictures the output asks for.
//   pm_pcsr_test <pm_pushcore.dll> <folder with the stub pushcore.dll> <scratch folder>
#include "pm_pcsr_core.h"
#include "pm_pc_test_start.h"
#include "../../../platform/store/setting_seed.h"
#include "../../../platform/store/cost_file.h"
#include "../../../platform/store/settings_watch.h"
#include "../../../platform/gpu/adapter.h"
#include "../../../logic/auto/learned_costs.h"
#include <d3d11.h>
#include <dxgi.h>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>
#include <algorithm>

using Microsoft::WRL::ComPtr;
static int fails = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static const uint32_t W = 640, H = 360;   // small: WARP runners of any speed (the checks are on states, not speed)
static pmpc::BridgeFns g_b;
static pm_pc_decide_fn decide_;
static pm_pc_busy_fn busy_;
static ComPtr<ID3D11Device> g_dev;
static ComPtr<ID3D11DeviceContext> g_ctx;
static HANDLE g_mutex;
static ComPtr<ID3D11Texture2D> g_src;   // two NV12 slices (luma 60, 180)

static std::string StubLog()
{
    std::ifstream f(g_log, std::ios::binary);
    std::stringstream ss; ss << f.rdbuf();
    return ss.str();
}
// core-taking events in the stub log (an open, a reuse's flush, a reload)
static int CoreEvents()
{
    const std::string s = StubLog();
    int n = 0;
    for (const char* w : { "\nopen ", "\nflush", "\nreload", "\nsetSettings" })
        for (size_t p = s.find(w); p != std::string::npos; p = s.find(w, p + 1)) ++n;
    return n;
}

static pm_pc_cfg Base(int smoother)
{
    pm_pc_cfg c = {};
    c.abi = PM_PC_ABI; c.struct_size = sizeof(c);
    c.width = W; c.height = H; c.bits = 8; c.fps_num = 24; c.fps_den = 1;
    c.matrix = 1; c.transfer = 1; c.primaries = 1; c.range = 1; c.smoother = smoother; c.warp = 1; c.core_dir = g_stub.c_str();
    c.display_hz = 240;
    c.anime_model = PM_PC_ANIME_NONE;
    return c;
}

// the output's setup as pm_pcsr_d3d11.cpp makes it (sr to the screen, x1)
static pmpc::PcsrCore::Setup OutSetup(pmpc::PcsrMode mode)
{
    pmpc::PcsrCore::Setup s;
    s.dev = g_dev.Get(); s.mutex = g_mutex;
    s.cfg = Base(1);
    s.cfg.sr = 1; s.cfg.out_width = 1280; s.cfg.out_height = 720;
    s.mode = mode; s.autoModel = "artcnn-c4f16"; s.frameMs = 1000.0 / 24;
    return s;
}
static std::vector<std::string> g_lines;
static pmpc::PcsrCore::LogFn Logger(const char* who)
{
    return [who](bool warn, const std::string& s) { g_lines.push_back(s); std::printf("    [%s%s] %s\n", who, warn ? " warn" : "", s.c_str()); };
}

// the filter as pushmpc_vlc.c opens it on the zero-copy path: decide first, open only when it generates frames or takes grain out
struct Filter {
    pm_pc* pc = nullptr;
    int k = 1;
    bool Open(int smoother)
    {
        pm_pc_cfg c = Base(smoother); c.real_out = PM_PC_AUTO; c.waits = 1;
        char err[300] = "";
        int dk = 1;
        const int work = decide_(&c, &dk, err, sizeof(err));
        CHECK(work >= 0, "decide: %s", err);
        if (dk <= 1 && !work) { k = 1; return false; }
        pc = g_b.open(&c, g_dev.Get(), g_mutex, &k, err, sizeof(err));
        CHECK(pc != nullptr, "filter open: %s", err);
        return pc != nullptr;
    }
    void Close() { if (pc) g_b.close(pc); pc = nullptr; }
};

static int64_t g_pts = 0;
static double g_now = 100.0;
// one picture to the output (24 fps clock); returns Got()
static bool Feed(pmpc::PcsrCore& o, double dt = 1.0 / 24)
{
    g_now += dt;
    g_pts += 416667;
    const bool ok = o.Feed(g_src.Get(), unsigned((g_pts / 416667) & 1), g_pts, false, g_now);
    CHECK(ok, "Feed kept going");
    return o.Got();
}

static void TestDecide()
{
    std::printf("== 1. pm_pc_decide: the open's multiplier, without taking the core\n");
    for (int sm : { 1, 2 }) {
        pm_pc_cfg c = Base(sm);
        char err[300] = "";
        int dk = 0;
        const int before = CoreEvents();
        CHECK(decide_(&c, &dk, err, sizeof(err)) == 0, "decide x%d: %s", sm, err);
        CHECK(CoreEvents() == before, "decide x%d took the core (stub log)", sm);
        CHECK(!busy_(), "decide x%d left the core busy", sm);
        int ok = 0;
        pm_pc* pc = g_b.open(&c, g_dev.Get(), g_mutex, &ok, err, sizeof(err));
        CHECK(pc != nullptr, "open x%d: %s", sm, err);
        std::printf("  smoother %d: decide x%d (%s), open x%d\n", sm, dk, err, ok);
        CHECK(dk == ok, "decide x%d == open x%d", dk, ok);
        CHECK(busy_() == 1, "busy while open");
        if (pc) g_b.close(pc);
        CHECK(!busy_(), "free after close");
    }
}

static void TestDisplayFirst()
{
    std::printf("== 2. (a) the output first, then the filter at x1: the output keeps the core\n");
    pmpc::PcsrCore o;
    std::string why;
    CHECK(o.Init(g_b, OutSetup(pmpc::PcsrMode::Anime), Logger("out"), why), "init: %s", why.c_str());
    int got = 0;
    for (int i = 0; i < 6; ++i) got += Feed(o) ? 1 : 0;
    std::printf("  pushcore's picture in time for %d of 6\n", got);
    CHECK(o.Running() && o.Stat().opens == 1, "the output runs pushcore");
    const int before = CoreEvents();
    Filter f;
    CHECK(!f.Open(1), "the filter at x1 does not open");
    CHECK(CoreEvents() == before, "the filter's decision did not touch the core (stub log)");
    got = 0;
    for (int i = 0; i < 6; ++i) got += Feed(o) ? 1 : 0;
    std::printf("  after the decision: %d of 6 in time\n", got);
    CHECK(o.Running() && o.Stat().lost == 0 && o.Stat().opens == 1, "the output still has the core (lost %d)", o.Stat().lost);
}

static void TestFilterTakes()
{
    std::printf("== 3. (b) the filter at x2 takes the core over; the output waits, then opens again\n");
    pmpc::PcsrCore o;
    std::string why;
    CHECK(o.Init(g_b, OutSetup(pmpc::PcsrMode::Anime), Logger("out"), why), "init: %s", why.c_str());
    for (int i = 0; i < 4; ++i) Feed(o);
    CHECK(o.Running(), "the output runs pushcore");
    Filter f;
    CHECK(f.Open(2) && f.k == 2, "the filter at x2 opens (k %d)", f.k);
    Feed(o);
    CHECK(!o.Running() && o.Stat().lost == 1, "taken over: the output closed (lost %d)", o.Stat().lost);
    CHECK(std::fabs(o.Backoff().Delay() - 2.0) < 1e-9, "first wait 2 s (%.1f)", o.Backoff().Delay());
    const int opens = o.Stat().opens;
    for (int i = 0; i < 24; ++i) Feed(o);   // 1 s: inside the wait
    CHECK(o.Stat().opens == opens && !o.Running(), "no open inside the wait");
    for (int i = 0; i < 48; ++i) Feed(o);   // past it, the filter still has the core
    CHECK(o.Stat().opens == opens && !o.Running(), "the filter has the core: not opened");
    CHECK(std::fabs(o.Backoff().Delay() - 2.0) < 1e-9, "that does not grow the wait (%.1f)", o.Backoff().Delay());
    f.Close();
    int got = 0;
    for (int i = 0; i < 48; ++i) got += Feed(o) ? 1 : 0;
    std::printf("  after the filter closed: %d of 48 in time\n", got);
    CHECK(o.Running() && o.Stat().opens == opens + 1, "after the filter closed: the output opened again");
    const auto held = [] { return std::count_if(g_lines.begin(), g_lines.end(), [](const std::string& s) { return s.find("PushMPC's filter has the core") != std::string::npos; }); };
    CHECK(held() == 1, "who holds the core is said once (%d)", int(held()));
    // grain removal alone, no added pictures: the filter has the core all the same
    CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, L"On"), "store GrainRemoval");
    CHECK(f.Open(1) && f.k == 1, "with grain removal the filter opens at x1 (k %d)", f.k);
    for (int i = 0; i < 24 * 5; ++i) Feed(o);   // past the second wait, 4 s
    CHECK(!o.Running() && o.Stat().opens == opens + 1 && held() == 2, "with grain removal the output opens none: %d opens, said %d times", o.Stat().opens, int(held()));
    f.Close();
    CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, L"Off"), "store GrainRemoval Off");
}

// the next film in the same output: what runs goes on for it, and the bridge hears that it is another one
static int g_film = 0;
static void TestNextFilm()
{
    std::printf("== the next film in the same output\n");
    pmpc::BridgeFns b = g_b; b.update = [](pm_pc* pc, const pm_pc_cfg* c, char* err, size_t size) { g_film = c->film; return g_b.update(pc, c, err, size); };
    pmpc::PcsrCore o; std::string why; CHECK(o.Init(b, OutSetup(pmpc::PcsrMode::Anime), Logger("out"), why), "init: %s", why.c_str());
    const auto four = [&] { for (int i = 0; i < 4; ++i) Feed(o); }; four();
    const int opens = o.Stat().opens; const std::string model = o.Model(); g_film = 0; o.Film(); const int one = g_film; four(); o.Film(); const int two = g_film; four();
    CHECK(one > 0 && two > one && o.Running() && o.Stat().opens == opens && o.Model() == model && !o.Stat().lost, "the next films: numbers %d and %d, %d opens before and %d now, the model '%s' then '%s', lost %d",
          one, two, opens, o.Stat().opens, model.c_str(), o.Model().c_str(), o.Stat().lost);
}

// the core is behind for a while and takes no picture until the ones it has made are fetched: the scaler draws those, the graph stays, and it goes on as soon as the core keeps up
static void TestBehind()
{
    std::printf("== the core is behind for a while\n");
    constexpr int kReadyMs = 1500, kBehind = 14, kAfter = 12, kFirst = 2; const char* const ready = "PUSHCORE_STUB_READY_MS";
    pmpc::PcsrCore o; std::string why; CHECK(o.Init(g_b, OutSetup(pmpc::PcsrMode::Anime), Logger("behind"), why), "init: %s", why.c_str());
    for (int i = 0; i < kAfter && !Feed(o); ++i) {}
    CHECK(o.Running(), "the anime upscaler runs"); const int opens = o.Stat().opens;
    SetEnvironmentVariableA(ready, std::to_string(kReadyMs).c_str()); int got = 0; for (int i = 0; i < kBehind; ++i) got += Feed(o);
    CHECK(o.Running() && !o.Stat().lost, "the core behind: the graph stays (lost %d times)", o.Stat().lost);
    SetEnvironmentVariableA(ready, nullptr); Sleep(kReadyMs); int again = 0; for (int i = 0; i < kAfter; ++i) again += Feed(o);
    std::printf("  %d of %d pictures while it was behind, then %d of %d; opened %d times\n", got, kBehind, again, kAfter, o.Stat().opens);
    CHECK(again >= kAfter - kFirst && o.Stat().opens == opens, "the core keeps up again: %d of %d pictures, opened %d times", again, kAfter, o.Stat().opens - opens);
}
// a call into the core does not come back: the output waits for it once, then the scaler draws and it asks again later, as for any core it lost; that costs nothing while the call stands, and
// once it is back the anime upscaler is
static void TestStands()
{
    std::printf("== a call into the core that stands\n");
    constexpr double kMostMs = 12000, kQuickMs = 500, kOnceMs = 5000;   // while the call stands: the middle one of the pictures that ask again, since a full PC holds up a single one (the others cost nothing); and none that waited for the call again
    constexpr int kLook = 24; constexpr size_t kAsks = 5; const char* const stands = "PUSHCORE_STUB_STANDS";
    for (const char* stage : { "submit", "poll", "presented" }) {
        pmpc::PcsrCore o; std::string why; CHECK(o.Init(g_b, OutSetup(pmpc::PcsrMode::Anime), Logger("stands"), why), "init: %s", why.c_str());
        for (int i = 0; i < kLook && !Feed(o); ++i) {}
        CHECK(o.Running(), "%s: the anime upscaler runs", stage);
        const auto feed = [&](double dt) { const ULONGLONG t = GetTickCount64(); Feed(o, dt); return double(GetTickCount64() - t); };
        SetEnvironmentVariableA(stands, stage); double held = 0, most = 0; std::vector<double> asks;
        for (int i = 0; i < kLook && o.Running(); ++i) held = std::max(held, feed(1.0 / 24));
        const bool left = !o.Running(); for (int i = 0; i < kLook * int(kAsks) && asks.size() < kAsks; ++i) { const int fails = o.Stat().openFails; const double ms = feed(1.0); most = std::max(most, ms); if (o.Stat().openFails > fails) asks.push_back(ms); }   // past every wait
        std::sort(asks.begin(), asks.end()); const double middle = asks.empty() ? most : asks[asks.size() / 2];
        const int opens = o.Stat().opens; SetEnvironmentVariableA(stands, nullptr); Sleep(200);
        bool again = false; for (int i = 0; i < 200 && !again; ++i) again = Feed(o, 1.0);
        std::printf("  a %s that stands: held for %.0f ms, then asked %zu times in %.0f ms, %.0f at most; back: %d\n", stage, held, asks.size(), middle, most, int(again));
        CHECK(left && held < kMostMs && asks.size() == kAsks && middle < kQuickMs && most < kOnceMs && o.Stat().opens > opens && again, "a %s that stands: left %d, held for %.0f ms, then asked %zu times in %.0f ms, %.0f at most, opened again %d, a picture again %d", stage, int(left), held, asks.size(), middle, most, o.Stat().opens - opens, int(again));
    }
}
static void TestTakenOverAgain()
{
    std::printf("== 4. (c) taken over again and again: a capped wait, never given up\n");
    pmpc::PcsrCore o;
    std::string why;
    CHECK(o.Init(g_b, OutSetup(pmpc::PcsrMode::Anime), Logger("out"), why), "init: %s", why.c_str());
    Feed(o);
    std::vector<double> waits;
    for (int round = 0; round < 8; ++round) {
        CHECK(o.Running(), "round %d: the output holds the core", round);
        Filter f;
        f.Open(2);
        Feed(o);                                        // taken over
        waits.push_back(o.Backoff().Delay());
        f.Close();
        const double until = o.Backoff().At();
        while (g_now < until) Feed(o, 0.5);              // the wait (skipped in big steps)
        Feed(o);                                         // free again: opened
    }
    std::printf("  waits:");
    for (double w : waits) std::printf(" %.0f", w);
    std::printf(" s\n");
    const double want[8] = { 2, 4, 8, 16, 32, 60, 60, 60 };
    for (int i = 0; i < 8; ++i) CHECK(std::fabs(waits[size_t(i)] - want[i]) < 1e-9, "wait %d: %.0f (want %.0f)", i, waits[size_t(i)], want[i]);
    CHECK(o.Running() && o.Stat().lost == 8, "the output runs pushcore after 8 takeovers (lost %d)", o.Stat().lost);
    // a discontinuity (a new file or a seek; VLC's picture dates are system dates: forward) resets the wait
    Filter f;
    f.Open(2);
    Feed(o);
    f.Close();
    CHECK(o.Backoff().Delay() == 60 && !o.Running(), "taken over again: 60 s");
    g_pts += 10 * 10000000LL;
    CHECK(o.Feed(g_src.Get(), 0, g_pts, true, g_now + 0.04), "new stream");
    g_now += 0.04;
    CHECK(o.Backoff().Delay() == 0 && o.Running(), "a discontinuity: no wait (%.0f), opened at once", o.Backoff().Delay());
    // and backwards (the clock starts over)
    f.Open(2);
    Feed(o);
    f.Close();
    g_pts = 0;
    CHECK(o.Feed(g_src.Get(), 0, 0, true, g_now + 0.04), "new stream");
    g_now += 0.04;
    CHECK(o.Backoff().Delay() == 0 && o.Running(), "a new stream: no wait (%.0f), opened at once", o.Backoff().Delay());
}

// Auto with a scripted measured class (the measuring instance is the real one; its class is replaced)
static pm_pc* g_meas = nullptr;
static int g_cls = 0;
static pm_pc_output_fn g_realOutput;
static pm_pc_measure_open_fn g_realMeasOpen;
static int ScriptOutput(pm_pc* pc, pm_pc_info* i)
{
    const int r = g_realOutput(pc, i);
    if (pc == g_meas && r == 0) { i->measured_class = g_cls; i->measured_cg = 0; }
    return r;
}
static pm_pc* ScriptMeasOpen(const pm_pc_cfg* c, void* d, void* m, char* e, size_t n)
{
    g_meas = g_realMeasOpen(c, d, m, e, n);
    return g_meas;
}

static void TestAuto()
{
    std::printf("== 5. Auto: the scaler until drawn is measured, then the anime model; back when it leaves drawn\n");
    pmpc::BridgeFns b = g_b;
    b.output = ScriptOutput; b.measureOpen = ScriptMeasOpen;
    pmpc::PcsrCore o;
    std::string why;
    CHECK(o.Init(b, OutSetup(pmpc::PcsrMode::Auto), Logger("auto"), why), "init: %s", why.c_str());
    CHECK(o.MeasuresAlone() && !busy_(), "measured without the core");
    g_cls = 0;
    for (int i = 0; i < 12; ++i) Feed(o);
    CHECK(!o.Running(), "measuring: the scaler");
    g_cls = 3;
    for (int i = 0; i < 12; ++i) Feed(o);
    CHECK(!o.Running() && !busy_(), "not drawn: the scaler, the core free");
    g_cls = 1;
    const double t0 = g_now;
    int got = 0;
    for (int i = 0; i < 12; ++i) got += Feed(o) ? 1 : 0;
    std::printf("  drawn: %d of 12 in time\n", got);
    CHECK(o.Running() && o.Model() == "artcnn-c4f16", "drawn: pushcore with the anime model at once (%s)", o.Model().c_str());
    g_cls = 3;
    while (g_now < t0 + 20) Feed(o, 0.5);
    CHECK(o.Running(), "left drawn 20 s after the switch: still the anime model (30 s limit)");
    while (g_now < t0 + 31) Feed(o, 0.5);
    CHECK(!o.Running() && !busy_(), "31 s after: the scaler again, the core free");
    const double t1 = g_now;
    g_cls = 1;
    Feed(o);
    CHECK(!o.Running(), "drawn again right after a switch: waits for the 30 s limit");
    while (g_now < t1 + 30.5) Feed(o, 0.5);
    CHECK(o.Running(), "30 s later: the anime model again");
    // the filter at x2 has the core: nothing runs here
    Filter f;
    CHECK(f.Open(2), "the filter at x2 opens");
    Feed(o);
    CHECK(!o.Running(), "taken over: the scaler");
    while (g_now < t1 + 100) Feed(o, 0.5);
    CHECK(!o.Running(), "the filter holds the core: still the scaler");
    f.Close();
    while (g_now < t1 + 101) Feed(o, 0.25);
    CHECK(o.Running() && o.Model() == "artcnn-c4f16", "the filter closed: the anime model again");
}

// the window on a screen of another size: a film measured as drawn has its anime upscaler at the next picture, for that size, without another measuring or the 30 s between two switches; a
// picture that stands and was not ready in its time comes when it is drawn again
static void TestScreen()
{
    std::printf("== 5d. another screen: the same film goes on at its size\n");
    constexpr uint32_t kW = 3840, kH = 2160; constexpr int kReadyMs = 200;
    for (const pmpc::PcsrMode mode : { pmpc::PcsrMode::Auto, pmpc::PcsrMode::Anime }) {
        const char* const id = mode == pmpc::PcsrMode::Auto ? "Auto" : "pin"; static int measured; measured = 0;
        pmpc::BridgeFns b = g_b; b.output = ScriptOutput; b.measureOpen = [](const pm_pc_cfg* c, void* dev, void* mutex, char* err, size_t n) { ++measured; return ScriptMeasOpen(c, dev, mutex, err, n); };
        pmpc::PcsrCore o; std::string why; g_cls = 1; CHECK(o.Init(b, OutSetup(mode), Logger(id), why), "init: %s", why.c_str());
        for (int i = 0; i < 12; ++i) Feed(o);
        const unsigned was = o.OutW(); CHECK(o.Running() && was && was != kW, "%s: runs on the first screen, %u wide", id, was);
        o.Screen(kW, kH, "artcnn-c4f16"); CHECK(!o.Running() && !o.Got(), "%s: nothing of the old size is drawn", id);
        SetEnvironmentVariableA("PUSHCORE_STUB_READY_MS", std::to_string(kReadyMs).c_str()); const bool inTime = Feed(o); Sleep(kReadyMs); o.Fetch(); SetEnvironmentVariableA("PUSHCORE_STUB_READY_MS", nullptr);
        std::printf("  %s: %u wide, then %u; the first picture in its time %d, when it is drawn again %d; opened %d times, measured by %d\n", id, was, o.OutW(), int(inTime), int(o.Got()), o.Stat().opens, measured);
        CHECK(o.Running() && o.Model() == "artcnn-c4f16" && o.OutW() == kW && o.OutH() == kH, "%s: at the next picture: running %d, %ux%u", id, int(o.Running()), o.OutW(), o.OutH());
        CHECK(!inTime && o.Got(), "%s: a picture that stands: in its time %d, drawn again %d", id, int(inTime), int(o.Got()));
        CHECK(o.Stat().opens == 2 && measured == 1, "%s: opened %d times, measured by %d", id, o.Stat().opens, measured);
        int got = 0; for (int i = 0; i < 12; ++i) got += Feed(o); CHECK(got > 0, "%s: the film goes on there", id);
    }
    g_cls = 0;
}

// the Anime mode is a pin (pinned values win): the model from the first picture on any measured class, kept over 30 s
// on live action; late for a whole window: it keeps running (Feed true, no close) with one over-budget line; Auto with
// the same lateness hands the picture back to the scaler
static pm_pc_poll_d3d11_fn g_realPoll;
static bool g_starve = false;
static const pm_pc_tex* NoDest(void*, int64_t) { return nullptr; }
static void NoDone(void*, int64_t) {}
static int StarvePoll(pm_pc* pc, uint32_t ms, pm_pc_dest_tex_fn dest, pm_pc_done_fn done, void* user, char* err, size_t n)
{
    if (g_starve) return g_realPoll(pc, ms, NoDest, NoDone, nullptr, err, n);
    return g_realPoll(pc, ms, dest, done, user, err, n);
}
static bool HasLine(const char* s)
{
    for (const auto& l : g_lines) if (l.find(s) != std::string::npos) return true;
    return false;
}
static void TestPin()
{
    std::printf("== 5c. Anime is a pin: the model from the first picture on any content; late: it keeps running\n");
    pmpc::BridgeFns b = g_b;
    b.output = ScriptOutput; b.measureOpen = ScriptMeasOpen; b.pollTex = StarvePoll;
    {
        pmpc::PcsrCore o;
        std::string why;
        CHECK(o.Init(b, OutSetup(pmpc::PcsrMode::Anime), Logger("pin"), why), "pin init: %s", why.c_str());
        g_cls = 0;   // still measuring
        Feed(o);
        CHECK(o.Running() && o.Model() == "artcnn-c4f16", "pin: the anime model from the first picture (%s)", o.Model().c_str());
        g_cls = 3;   // live action
        const double t0 = g_now;
        while (g_now < t0 + 31) Feed(o, 0.5);
        CHECK(o.Running() && o.Model() == "artcnn-c4f16" && o.Stat().opens == 1 && o.Stat().updates == 0,
              "pin on live action after 31 s: the model, no switch (opens %d, updates %d)", o.Stat().opens, o.Stat().updates);
    }
    // late: pushcore's pictures never come (the poll is starved); frameMs 8 -> each wait is the 12 ms floor
    for (const auto& [mode, speed] : { std::pair{ pmpc::PcsrMode::Anime, 1.0 }, { pmpc::PcsrMode::Auto, 1.0 }, { pmpc::PcsrMode::Auto, 1.5 }, { pmpc::PcsrMode::Auto, 0.0 } }) {   // speed: the film breaks by a seek (1) or by another playing speed; 0: the next film begins, whose own pictures say nothing of a break
        const bool pin = mode == pmpc::PcsrMode::Anime;
        pmpc::PcsrCore o;
        std::string why;
        pmpc::PcsrCore::Setup s = OutSetup(mode);
        s.frameMs = 8;
        g_cls = 1;   // drawn (Auto runs the model too)
        CHECK(o.Init(b, s, Logger(pin ? "pin-late" : "auto-late"), why), "late init: %s", why.c_str());
        for (int i = 0; i < 4; ++i) Feed(o);
        CHECK(o.Running() && o.Model() == "artcnn-c4f16", "%s: the model runs before the lateness", pin ? "pin" : "Auto");
        g_lines.clear();
        g_starve = true;
        bool ok = true;
        int n = 0;
        for (; n < 200; ++n) {   // the grace and two 3 s windows (24 fps source times)
            g_now += 1.0 / 24; g_pts += 416667;
            ok = o.Feed(g_src.Get(), unsigned((g_pts / 416667) & 1), g_pts, false, g_now) && ok;
        }
        g_starve = false;
        if (pin) {
            CHECK(ok, "pin late: Feed never returned false");
            CHECK(HasLine("is over the budget here and keeps running"), "pin late: the trip fired, over-budget line logged");
            int lines = 0;
            for (const auto& l : g_lines) if (l.find("over the budget") != std::string::npos) ++lines;
            CHECK(lines == 1, "pin late: logged once (%d)", lines);
            CHECK(o.Running() && o.Model() == "artcnn-c4f16" && o.Stat().opens == 1 && o.Stat().lost == 0,
                  "pin late: the model keeps running, no close (opens %d, lost %d)", o.Stat().opens, o.Stat().lost);
            int got = 0;
            for (int i = 0; i < 12; ++i) got += Feed(o) ? 1 : 0;
            std::printf("  pin: after the lateness %d of 12 in time\n", got);
            CHECK(got > 0, "pin: pushcore's pictures come again after the lateness");
        } else {
            CHECK(ok, "Auto late: Feed true (Auto does not end the stream)");
            CHECK(!o.Running() && HasLine("from pushcore came too late"), "Auto late: the scaler draws (trip logged)");
            // the closed upscaler is not timed, so the clock alone brings nothing back; a seek does
            for (int i = 0; i < 24 * 40; ++i) Feed(o);
            CHECK(!o.Running() && o.Stat().opens == 1, "Auto late: 40 s on time without it: still the scaler (opens %d)", o.Stat().opens);
            g_now += 1.0 / 24; g_pts += 416667; if (!speed) o.Film();
            CHECK(o.Feed(g_src.Get(), unsigned((g_pts / 416667) & 1), g_pts, speed == 1, g_now, speed ? speed : 1), "Auto late: the break");
            int got = 0;
            for (int i = 0; i < 12; ++i) got += Feed(o) ? 1 : 0;
            CHECK(o.Running() && o.Model() == "artcnn-c4f16" && got > 0, "Auto late: tried again after a seek, at speed %.1f or (0) in the next film (opens %d, %d of 12 in time)", speed, o.Stat().opens, got);
        }
    }
}

// how late is late is the user's preset's number: one that puts up with every late picture keeps the model where the default one gives it up (TestPin)
static void TestPreset()
{
    std::printf("== 5d. the late film is judged by the user's preset\n");
    std::string mine; for (const auto& f : pm::policy::builtin::kFiles) if (std::string(f.id) == "visuals") mine = f.bytes;   // the shipped default with one number of its own
    for (const auto& [was, is] : { std::pair<std::string, std::string>{ "\"id\": \"visuals\"", "\"id\": \"patient\"" }, { "\"readOnly\": true", "\"readOnly\": false" }, { "\"holds\": []", "\"holds\": [], \"numbers\": [{\"name\": \"late\", \"value\": 1}]" } })
        if (const size_t at = mine.find(was); at != std::string::npos) mine.replace(at, was.size(), is);
    pm::policy::Install(pm::policy::Build({ { "patient", mine } }));
    CHECK(pm::policy::IdOf(pm::policy::Resolve("patient")) == "patient", "the preset is loaded: %s", pm::policy::Current().report.c_str());
    pmpc::BridgeFns b = g_b;
    b.output = ScriptOutput; b.measureOpen = ScriptMeasOpen; b.pollTex = StarvePoll;
    pmpc::PcsrCore o; std::string why; pmpc::PcsrCore::Setup s = OutSetup(pmpc::PcsrMode::Auto);
    s.frameMs = 8; s.preset = "patient"; g_cls = 1;
    CHECK(o.Init(b, s, Logger("preset"), why), "init: %s", why.c_str());
    for (int i = 0; i < 4; ++i) Feed(o);
    g_starve = true; for (int i = 0; i < 200; ++i) Feed(o); g_starve = false;
    CHECK(o.Running() && o.Model() == "artcnn-c4f16", "the user's preset puts up with late pictures: the model keeps running (%s)", o.Model().c_str());
    pm::policy::InstallDefault();
}

// an older bridge (no pm_pc_busy, no pm_pc_measure_*): Auto does not run (it cannot measure without the core); the
// anime mode opens without asking (the display shell then keeps the older rule: not with the filter in the chain) and
// measures through pushcore itself
static void TestOldBridge()
{
    std::printf("== 8. an older bridge\n");
    pmpc::BridgeFns b = g_b;
    b.busy = nullptr; b.measureOpen = nullptr; b.measurePush = nullptr;
    {
        pmpc::PcsrCore o;
        std::string why;
        CHECK(!o.Init(b, OutSetup(pmpc::PcsrMode::Auto), Logger("old"), why), "Auto refuses without measurement");
        std::printf("  Auto: %s\n", why.c_str());
    }
    pmpc::PcsrCore o;
    std::string why;
    CHECK(o.Init(b, OutSetup(pmpc::PcsrMode::Anime), Logger("old"), why), "anime mode: %s", why.c_str());
    CHECK(!o.MeasuresAlone(), "no measuring instance");
    for (int i = 0; i < 6; ++i) Feed(o);
    CHECK(o.Running() && o.Stat().opens == 1, "anime mode opens and runs");
}

// ---- the draw
static bool ReadPixels(ID3D11Texture2D* t, std::vector<uint32_t>& px, unsigned& w, unsigned& h, DXGI_FORMAT& f)
{
    D3D11_TEXTURE2D_DESC d = {};
    t->GetDesc(&d);
    w = d.Width; h = d.Height; f = d.Format;
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &st))) return false;
    g_ctx->CopyResource(st.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(g_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    px.resize(size_t(w) * h);
    for (unsigned y = 0; y < h; ++y) memcpy(&px[size_t(y) * w], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
    g_ctx->Unmap(st.Get(), 0);
    return true;
}
static void TestDraw()
{
    std::printf("== 6. the draw: P010 into RGB10A2 keeps 10-bit steps; NV12 into BGRA8\n");
    // a P010 picture: the left half luma code 500, the right half 501 (10-bit), chroma neutral 512
    const unsigned w = 64, h = 32;
    std::vector<uint16_t> p010(size_t(w) * h * 3 / 2);
    for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) p010[size_t(y) * w + x] = uint16_t((x < w / 2 ? 500 : 501) << 6);
    for (size_t i = size_t(w) * h; i < p010.size(); ++i) p010[i] = uint16_t(512 << 6);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_P010; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = { p010.data(), w * 2, 0 };
    ComPtr<ID3D11Texture2D> pic;
    CHECK(SUCCEEDED(g_dev->CreateTexture2D(&td, &init, &pic)), "P010 picture");
    D3D11_SHADER_RESOURCE_VIEW_DESC v = {};
    v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> sy, suv;
    v.Format = DXGI_FORMAT_R16_UNORM; g_dev->CreateShaderResourceView(pic.Get(), &v, &sy);
    v.Format = DXGI_FORMAT_R16G16_UNORM; g_dev->CreateShaderResourceView(pic.Get(), &v, &suv);
    pmpc::PcsrDraw d;
    std::string why;
    CHECK(d.Init(g_dev.Get(), why), "draw init: %s", why.c_str());
    for (DXGI_FORMAT tf : { DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM }) {
        D3D11_TEXTURE2D_DESC o = {};
        o.Width = w + 16; o.Height = h + 8; o.MipLevels = 1; o.ArraySize = 1; o.Format = tf; o.SampleDesc.Count = 1;
        o.Usage = D3D11_USAGE_DEFAULT; o.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> out;
        CHECK(SUCCEEDED(g_dev->CreateTexture2D(&o, nullptr, &out)), "target");
        // the player's own pipeline state is kept (the draw runs in a state of its own)
        D3D11_VIEWPORT keep = { 1, 2, 3, 4, 0, 1 };
        g_ctx->RSSetViewports(1, &keep);
        CHECK(d.Draw(g_ctx.Get(), sy.Get(), suv.Get(), true, { pm::YuvColour::kBt2020, pm::YuvColour::kLimited }, out.Get(), 8, 4, w, h, why), "draw: %s", why.c_str());
        UINT n = 1; D3D11_VIEWPORT after = {};
        g_ctx->RSGetViewports(&n, &after);
        CHECK(n == 1 && after.TopLeftX == 1 && after.Width == 3, "the player's viewport kept");
        std::vector<uint32_t> px; unsigned ow, oh; DXGI_FORMAT of;
        CHECK(ReadPixels(out.Get(), px, ow, oh, of), "read back");
        const bool ten = tf == DXGI_FORMAT_R10G10B10A2_UNORM;
        auto g = [&](unsigned x, unsigned y) { const uint32_t p = px[size_t(y) * ow + x]; return ten ? double((p >> 10) & 1023) : double((p >> 8) & 255); };
        // inside the place, away from the 500 | 501 edge (bilinear): the expected full-range code
        const double l = g(8 + 4, 4 + 8), r = g(8 + w - 5, 4 + 8), bar = g(2, 2);
        const double yl = (500.0 - 64) / 876, yr = (501.0 - 64) / 876;
        const double wl = yl * (ten ? 1023 : 255), wr = yr * (ten ? 1023 : 255);
        std::printf("  %s: left %.0f (want %.1f), right %.0f (want %.1f), outside the place %.0f\n", ten ? "RGB10A2" : "RGBA8", l, wl, r, wr, bar);
        CHECK(std::fabs(l - wl) <= 1 && std::fabs(r - wr) <= 1, "codes within 1");
        if (ten) CHECK(r - l >= 1, "RGB10A2 keeps the one-code 10-bit step (%.0f -> %.0f)", l, r);
        CHECK(bar == 0, "outside the place untouched");
    }
    // NV12 into BGRA8 (an 8-bit source on the driver scaler's usual texture)
    std::vector<uint8_t> nv12(size_t(w) * h * 3 / 2, 128);
    memset(nv12.data(), 180, size_t(w) * h);
    td.Format = DXGI_FORMAT_NV12;
    D3D11_SUBRESOURCE_DATA i8 = { nv12.data(), w, 0 };
    ComPtr<ID3D11Texture2D> p8;
    CHECK(SUCCEEDED(g_dev->CreateTexture2D(&td, &i8, &p8)), "NV12 picture");
    ComPtr<ID3D11ShaderResourceView> y8, uv8;
    v.Format = DXGI_FORMAT_R8_UNORM; g_dev->CreateShaderResourceView(p8.Get(), &v, &y8);
    v.Format = DXGI_FORMAT_R8G8_UNORM; g_dev->CreateShaderResourceView(p8.Get(), &v, &uv8);
    D3D11_TEXTURE2D_DESC o = {};
    o.Width = w; o.Height = h; o.MipLevels = 1; o.ArraySize = 1; o.Format = DXGI_FORMAT_B8G8R8A8_UNORM; o.SampleDesc.Count = 1;
    o.Usage = D3D11_USAGE_DEFAULT; o.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> out8;
    g_dev->CreateTexture2D(&o, nullptr, &out8);
    CHECK(d.Draw(g_ctx.Get(), y8.Get(), uv8.Get(), false, {}, out8.Get(), 0, 0, w, h, why), "draw NV12: %s", why.c_str());
    std::vector<uint32_t> px; unsigned ow, oh; DXGI_FORMAT of;
    ReadPixels(out8.Get(), px, ow, oh, of);
    const double gv = double((px[size_t(10) * ow + 10] >> 8) & 255), want = (180.0 - 16) / 219 * 255;
    std::printf("  BGRA8: %.0f (want %.1f)\n", gv, want);
    CHECK(std::fabs(gv - want) <= 1, "NV12 -> BGRA8 code");
}

// a picture fed to the output's upscaler and drawn: the source's colour (H.273), whatever its matrix and range, in the range the scaler's texture holds
static void TestColour()
{
    std::printf("== 6b. fed and drawn: the source's matrix and range\n");
    const struct { const char* name; int matrix, range; uint8_t y, u, v; int rgb[3]; int to = pm::YuvColour::kFull; } rows[] = {
        { "BT.601", 6, 1, 120, 90, 170, { 188, 102, 44 } }, { "BT.709 full range", 1, 2, 30, 120, 136, { 43, 28, 15 } }, { "full range white", 1, 2, 255, 128, 128, { 255, 255, 255 } }, { "BT.601, beside the driver's limited pictures", 6, 1, 120, 90, 170, { 177, 104, 54 }, pm::YuvColour::kLimited } };
    for (const auto& r : rows) {
        std::vector<uint8_t> f(size_t(W) * H * 3 / 2);
        memset(f.data(), r.y, size_t(W) * H);
        for (size_t i = size_t(W) * H; i < f.size(); i += 2) { f[i] = r.u; f[i + 1] = r.v; }
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = W; td.Height = H; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init = { f.data(), W, 0 };
        ComPtr<ID3D11Texture2D> src, out;
        CHECK(SUCCEEDED(g_dev->CreateTexture2D(&td, &init, &src)), "%s: source", r.name);
        pmpc::PcsrCore o;
        std::string why;
        pmpc::PcsrCore::Setup s = OutSetup(pmpc::PcsrMode::Anime);
        s.cfg.matrix = r.matrix; s.cfg.range = r.range; s.targetRange = r.to;
        CHECK(o.Init(g_b, s, Logger("out"), why), "%s: init: %s", r.name, why.c_str());
        for (int i = 0; i < 24 && !o.Got(); ++i) { g_now += 1.0 / 24; g_pts += 416667; o.Feed(src.Get(), 0, g_pts, false, g_now); }
        td.Width = td.Height = 64; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        g_dev->CreateTexture2D(&td, nullptr, &out);
        CHECK(o.Draw(g_ctx.Get(), out.Get(), 0, 0, td.Width, td.Height), "%s: drawn", r.name);
        std::vector<uint32_t> px; unsigned ow, oh; DXGI_FORMAT of;
        if (!ReadPixels(out.Get(), px, ow, oh, of)) { CHECK(false, "%s: read back", r.name); continue; }
        const uint32_t p = px[size_t(ow) * (oh / 2) + ow / 2];
        const int got[3] = { int(p & 255), int(p >> 8 & 255), int(p >> 16 & 255) };
        std::printf("  %s: %d %d %d (want %d %d %d)\n", r.name, got[0], got[1], got[2], r.rgb[0], r.rgb[1], r.rgb[2]);
        CHECK(std::abs(got[0] - r.rgb[0]) <= 2 && std::abs(got[1] - r.rgb[1]) <= 2 && std::abs(got[2] - r.rgb[2]) <= 2, "%s: %d %d %d, want %d %d %d", r.name, got[0], got[1], got[2],
              r.rgb[0], r.rgb[1], r.rgb[2]);
    }
}

// the device's adapter is a software one (WARP / the Microsoft Basic Render Driver)
static bool SoftwareAdapter()
{
    ComPtr<IDXGIDevice> dd;
    ComPtr<IDXGIAdapter> a;
    ComPtr<IDXGIAdapter1> a1;
    DXGI_ADAPTER_DESC1 d = {};
    if (FAILED(g_dev.As(&dd)) || FAILED(dd->GetAdapter(&a)) || FAILED(a.As(&a1)) || FAILED(a1->GetDesc1(&d))) return true;
    std::printf("  adapter: %ls (vendor 0x%04x)%s\n", d.Description, d.VendorId, (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ? ", software" : "");
    return (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || (d.VendorId == 0x1414 && d.DeviceId == 0x8c);
}

// Auto's rules shared with every player (content_detect.h): next to the driver's Super Resolution the anime model runs
// above DVD size (P305, the MPC filter's rule), the driver's first at 576 lines and below; HDR is allowed (pushcore's
// SDR-like proxy)
static void TestAutoRule()
{
    std::printf("== 5b. Auto's shared rules: the driver's Super Resolution first at DVD size and below, HDR allowed\n");
    const bool before = pushmpc::content::kAnimeSrBeforeDriverVsr;
    CHECK(pmpc::PcsrAutoRefusal(false, 1, 480).empty() && pmpc::PcsrAutoRefusal(false, 1, 1080).empty(), "NIS scaler, SDR: the anime model may run");
    CHECK(pmpc::PcsrAutoRefusal(true, 1, 576).empty() == before && pmpc::PcsrAutoRefusal(true, 1, 480).empty() == before,
          "driver Super Resolution at DVD size: %s", pmpc::PcsrAutoRefusal(true, 1, 576).c_str());
    CHECK(pmpc::PcsrAutoRefusal(true, 1, 720).empty() && pmpc::PcsrAutoRefusal(true, 1, 1080).empty(), "driver Super Resolution above DVD size: the anime model may run");
    CHECK(pmpc::PcsrAutoRefusal(false, 16, 1080).empty() && pmpc::PcsrAutoRefusal(false, 18, 1080).empty(), "PQ / HLG on the NIS scaler: allowed");
}

static void TestTimings()
{
    std::printf("== 7. per-picture work on the stub (the output thread's share)\n");
    pmpc::PcsrCore o;
    std::string why;
    CHECK(o.Init(g_b, OutSetup(pmpc::PcsrMode::Anime), Logger("out"), why), "init: %s", why.c_str());
    int got = 0;
    for (int i = 0; i < 120; ++i) got += Feed(o) ? 1 : 0;
    const auto& s = o.Stat();
    std::printf("  pushcore's picture in time for %d of 120 pictures\n", got);
    const double bound = std::clamp(1.5 * 1000.0 / 24, 12.0, 50.0);
    std::printf("  wait (push .. drain) %.2f ms on average, %.2f ms at most over %d pictures (bound %.0f ms + the drain);"
                " whole call %.2f ms on average, %.2f ms at most; the open %.1f ms (once, not bounded)\n",
                s.waitMsSum / std::max(1, s.waits), s.waitMsMax, s.waits, bound, s.feedMsSum / std::max(1, s.feeds), s.feedMsMax, s.openMsMax);
    CHECK(s.waits == 120, "a wait measured for every picture (%d)", s.waits);
    // the bound is a speed check: on a software adapter (WARP, here also with the stub core) the time depends on the
    // machine's CPU share (a hosted 4-vCPU runner measured 67-83 ms at most, 32 ms on average), so it is reported there;
    // on a hardware adapter it is enforced
    if (SoftwareAdapter())
        std::printf("  REPORT (not checked on a software adapter): wait %.2f ms at most vs bound %.0f ms + 10\n", s.waitMsMax, bound);
    else
        CHECK(s.waitMsMax <= bound + 10, "the wait stays within the bound (%.2f ms)", s.waitMsMax);
}

// Sharper as it is stored when the output opens the upscaler: Off wins over the caller's wish, and no other word changes what the caller gets
static void TestSharperAtOpen()
{
    std::printf("== Sharper stored before the open\n");
    for (const auto& [word, on] : { std::pair{ L"Off", 0 }, std::pair{ L"Auto", 1 }, std::pair{ L"On", 1 } }) {
        CHECK(pm::test::SeedSetting(pm::settings::kRow_sharper, word), "store Sharper %ls", word);
        const pm_pc_cfg c = OutSetup(pmpc::PcsrMode::Anime).cfg; int k = 0; char err[300] = "";
        pm_pc* pc = g_b.open(&c, g_dev.Get(), g_mutex, &k, err, sizeof(err)); CHECK(pc != nullptr, "Sharper %ls: open: %s", word, err); if (!pc) continue;
        pm_pc_info i = {}; i.struct_size = sizeof(i); const bool told = g_b.output(pc, &i) == 0; std::printf("  Sharper %ls: sr %d, x%d, %ux%u\n", word, i.sr, k, i.width, i.height);
        CHECK(told && i.sr == on && k == 1 && (i.width == c.width && i.height == c.height) == !on, "Sharper %ls at the open: sr %d, x%d, %ux%u", word, i.sr, k, i.width, i.height);
        g_b.close(pc);
    }
    CHECK(pm::test::SeedSetting(pm::settings::kRow_sharper, L"Auto"), "store Sharper Auto");
}

// another upscaler picked in PushMPC's settings: the user's word, so a drawn film gets no anime upscaler from the core in the output's own path; Auto brings it, and a pick in the film ends it
static void TestPicked()
{
    std::printf("== 5b. another upscaler picked: no anime one\n");
    pmpc::BridgeFns b = g_b; b.output = ScriptOutput; b.measureOpen = ScriptMeasOpen; pmpc::PcsrCore o; std::string why; CHECK(o.Init(b, OutSetup(pmpc::PcsrMode::Auto), Logger("picked"), why), "init: %s", why.c_str());
    const auto stored = [&](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_upscaler, word), "store %ls", word); o.User(pm::StoredWatch(pm::kRoutePcBridgeSr).Last()); };
    g_cls = 1;
    for (const wchar_t* word : { L"NIS", L"FSR", L"RTX" }) { stored(word); for (int i = 0; i < 6; ++i) Feed(o); CHECK(!o.Running() && o.Other(), "%ls: the output's own scaler, running %d", word, o.Running()); }
    stored(L"Auto"); for (int i = 0; i < 6; ++i) Feed(o); CHECK(o.Running(), "Auto again: the anime upscaler");
    stored(L"NIS"); for (int i = 0; i < 3; ++i) Feed(o); CHECK(!o.Running() && !busy_(), "NIS picked in the film: the core is free again");
    pmpc::PcsrCore all; CHECK(all.Init(b, OutSetup(pmpc::PcsrMode::Anime), Logger("every picture"), why), "init: %s", why.c_str()); all.User(pm::StoredWatch(pm::kRoutePcBridgeSr).Last()); Feed(all); CHECK(!all.Other() && all.Running(), "the anime upscaler for every picture, chosen in the player: it runs");
    CHECK(pm::test::SeedSetting(pm::settings::kRow_upscaler, L"Auto"), "store Auto"); g_cls = 0;
}

#include "pm_enlarged_test.h"   // 8. one graph

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4) { std::printf("usage: pm_pcsr_test <pm_pushcore.dll> <stub core folder> <scratch folder> [card]   card: on the graphics card, where the wait's bound is checked\n"); return 2; }
    const BridgeStart start(L"pcsr", argv); const HMODULE b = start.bridge;
    if (!b) return 1;
    g_b = pmpc::BridgeFns::From(b);
    decide_ = reinterpret_cast<pm_pc_decide_fn>(GetProcAddress(b, "pm_pc_decide"));
    busy_ = reinterpret_cast<pm_pc_busy_fn>(GetProcAddress(b, "pm_pc_busy"));
    if (!g_b.open || !g_b.update || !g_b.output || !g_b.Sharing() || !g_b.Measures() || !decide_ || !busy_) { std::printf("FAIL: exports missing\n"); return 1; }
    flush_ = reinterpret_cast<pm_pc_flush_fn>(GetProcAddress(b, "pm_pc_flush")); came_ = reinterpret_cast<pm_pc_came_fn>(GetProcAddress(b, "pm_pc_came")); pair_ = reinterpret_cast<pm_pc_pair_fn>(GetProcAddress(b, "pm_pc_pair")); copy_ = reinterpret_cast<pm_pc_copy_d3d11_fn>(GetProcAddress(b, "pm_pc_copy_d3d11"));
    g_realOutput = g_b.output; g_realMeasOpen = g_b.measureOpen; g_realPoll = g_b.pollTex;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    const bool card = argc > 4 && !wcscmp(argv[4], L"card");
    if (FAILED(D3D11CreateDevice(nullptr, card ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx))) {
        std::printf("FAIL: no %s device\n", card ? "hardware" : "WARP"); return 1;
    }
    g_mutex = CreateMutexExW(nullptr, nullptr, 0, SYNCHRONIZE);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 2; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint8_t> f0(size_t(W) * H * 3 / 2, 128), f1(f0.size(), 128);
    memset(f0.data(), 60, size_t(W) * H); memset(f1.data(), 180, size_t(W) * H);
    D3D11_SUBRESOURCE_DATA init[2] = { { f0.data(), W, 0 }, { f1.data(), W, 0 } };
    if (FAILED(g_dev->CreateTexture2D(&td, init, &g_src))) { std::printf("FAIL: source\n"); return 1; }
    const auto part = [&](const wchar_t* word) { for (int i = 4; i + 1 < argc; ++i) if (!wcscmp(argv[i], word) && !wcscmp(argv[i + 1], L"graph")) return true; return false; };   // the runner's: --module graph, or --but graph
    if (!part(L"--module")) {
    TestDecide();
    TestSharperAtOpen();
    TestDisplayFirst();
    TestFilterTakes();
    TestNextFilm(); TestBehind(); TestStands(); TestTakenOverAgain();
    TestAuto();
    TestPin();
    TestScreen();
    TestPreset();
    TestOldBridge();
    TestDraw();
    TestColour();
    TestAutoRule();
    TestTimings();
    TestPicked();
    }
    if (!part(L"--but")) TestOneGraph();
    CloseHandle(g_mutex);
    std::printf(fails ? "pm_pcsr_test: %d of %d checks FAILED\n" : "pm_pcsr_test: %d checks passed\n", fails ? fails : checks, checks);
    return fails ? 1 : 0;
}
