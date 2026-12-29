// reload_test: the settings reload of the filter (routes/dshow/src/PushMpcReload.h, used by CPushMpcFilter::DoReload) against
// a stub pushcore API whose reload and close can be fast, slow, blocked until released, or hang while the other one
// runs (the F-T1 interleaving: the idle quick graph's close in flight when the reload of the full graph starts).
// CPU only (no device, no pushcore.dll). Threads that stand for Receive and the deliverer's stats take the same core
// lock the reload uses, so a reload that held it would show up as a gap in their progress.
// Exit code 0 = all passed. One line per check and a RESULT line.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <random>
#include <vector>

#include "PushMpcReload.h"
#include "graph_life.h"   // OpenJob, TakeOpened
#include "PushMpcRouteCost.h"
#include "../../../logic/auto/step/admission.h"   // P492: pm::LadderLevelSent
#include "../../../logic/auto/step/gates.h"   // pm::step::SwapRetry (the swap retry's state)
#include "routes/dshow/src/config.h"   // UserSettings, ReadConfig: the filter's settings read

using namespace std::chrono_literals;
namespace rl = pm::reload;

static int g_fail = 0, g_checks = 0;
static std::string g_failed;   // repeated just before the RESULT line (CI shows only the last lines)
static void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok) { ++g_fail; g_failed += (g_failed.empty() ? "" : " | ") + what; }
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    std::fflush(stdout);
}
static bool g_coarse = false;
static std::mutex g_logLock;
static void Log(const std::string& s) { std::lock_guard<std::mutex> lk(g_logLock); std::printf("     log: %s\n", s.c_str()); std::fflush(stdout); }

// ------------------------------------------------------------------------------------------------ the stub pushcore
enum class Mode { Fast, Slow, Block, HangIfOther };   // HangIfOther: blocks while the other kind of call runs at its start
struct StubCore {
    int id = 0;
    Mode reload = Mode::Fast, close = Mode::Fast;
    int slowMs = 300;
    int result = PUSHCORE_OK;          // what reload returns
    std::atomic<bool> closed{ false };
    std::atomic<int> reloads{ 0 };
};
static std::atomic<int> g_inClose{ 0 }, g_inReload{ 0 }, g_overlap{ 0 };
static HANDLE g_release = nullptr;   // manual-reset: releases every blocked call
static StubCore* S(PushCore* c) { return reinterpret_cast<StubCore*>(c); }
static PushCore* P(StubCore& c) { return reinterpret_cast<PushCore*>(&c); }

static void Behave(Mode m, int slowMs, bool otherRuns)
{
    switch (m) {
    case Mode::Fast: Sleep(2); break;
    case Mode::Slow: Sleep(slowMs); break;
    case Mode::Block: WaitForSingleObject(g_release, INFINITE); break;
    case Mode::HangIfOther: if (otherRuns) WaitForSingleObject(g_release, INFINITE); else Sleep(2); break;
    }
}
static int StubReload(PushCore* c)
{
    const bool other = g_inClose.load() > 0;
    if (other) ++g_overlap;
    ++g_inReload;
    S(c)->reloads++;
    Behave(S(c)->reload, S(c)->slowMs, other);
    --g_inReload;
    return S(c)->result;
}
static void StubClose(PushCore* c)
{
    const bool other = g_inReload.load() > 0;
    if (other) ++g_overlap;
    ++g_inClose;
    Behave(S(c)->close, S(c)->slowMs, other);
    S(c)->closed = true;
    --g_inClose;
}
static int StubOutputInfo(PushCore* c, PushCoreOutputInfo* oi) { *oi = pmSized<PushCoreOutputInfo>(); oi->width = 1920; oi->height = 1080; oi->multiplier = 4; (void)c; return PUSHCORE_OK; }
static const char* StubLastError(PushCore*) { return "stub"; }
static PushCoreApi MakeApi()
{
    PushCoreApi a = {};
    a.structSize = sizeof(a);
    a.reload = &StubReload; a.outputInfo = &StubOutputInfo; a.lastError = &StubLastError; a.close = &StubClose;
    return a;
}
static const PushCoreApi g_api = MakeApi();
static void CloseFn(const PushCoreApi* a, PushCore* c) { a->close(c); }
static void Spawn(std::function<void()> f) { std::thread(std::move(f)).detach(); }

// ------------------------------------------------------------------------------------------------ a filter stand-in
// The core slot and its lock, a "Receive" thread (every 2 ms: the core lock, a submit when there is an instance, else a
// source frame shown) and a "deliverer" (every 10 ms: the core lock for stats, as at its 10-s stats line).
struct Filter {
    std::mutex coreLock;
    PushCore* core = nullptr;
    std::atomic<bool> quit{ false }, stopThreads{ false };
    std::atomic<int> sourceFrames{ 0 }, submits{ 0 }, delivered{ 0 };
    std::atomic<double> maxGapMs{ 0 };
    std::vector<std::thread> threads;
    void Start()
    {
        auto loop = [this](int periodMs, bool receive) {
            auto last = rl::Clock::now();
            while (!stopThreads) {
                {
                    std::lock_guard<std::mutex> lk(coreLock);   // blocking, as Receive's submit and the old stats line
                    if (receive) { if (core) ++submits; else ++sourceFrames; } else ++delivered;
                }
                const double gap = rl::MsSince(last);
                last = rl::Clock::now();
                double m = maxGapMs.load();
                while (gap > m && !maxGapMs.compare_exchange_weak(m, gap)) {}
                // PUSHMPC_TEST_COARSE_TIMER=1: as on a CI runner, where nothing raised the timer resolution and Sleep(2)
                // lasts one 15.6 ms tick (the counts below are judged against that)
                Sleep(g_coarse ? std::max(periodMs, 16) : periodMs);
            }
        };
        threads.emplace_back(loop, 2, true);
        threads.emplace_back(loop, 10, false);
    }
    void Stop() { stopThreads = true; for (auto& t : threads) t.join(); threads.clear(); }
    rl::Hooks Hooks()
    {
        rl::Hooks h;
        h.close = &CloseFn; h.log = &Log; h.spawn = &Spawn;
        h.quit = [this] { return quit.load(); };
        h.tick = [] {};
        h.keep = [] { return true; };
        h.describe = [](PushCore* c) { return c ? std::format("stub instance {} busy", S(c)->id) : std::string("stub graph lock"); };
        return h;
    }
};

// Hang guard: every wait below returns as soon as its condition holds; only a real hang reaches this bound (it is not a
// latency bound: those need a quiet PC and are listed on the quiet-PC perf list, printed here in the row messages only)
static constexpr double kHangMs = 30000;
static bool WaitIdle(double ms = kHangMs)
{
    const auto t = rl::Clock::now();
    while (!rl::Busy().Idle()) { if (rl::MsSince(t) > ms) return false; Sleep(5); }
    return true;
}
static void Reset() { ResetEvent(g_release); g_overlap = 0; }
// Waits until a stub call is in flight (block-and-release: the test acts on the state, not on a sleep racing a bound)
static bool InFlight(const std::atomic<int>& n) { const auto t = rl::Clock::now(); while (n.load() == 0) { if (rl::MsSince(t) > kHangMs) return false; Sleep(1); } return true; }

// Round 5: the copier's drain before a rebuild (PushMpcReload.h DrainVerdict), as CopierLoop runs it: one step per pass,
// the frames inside coming out one per pass, the stream clock moving one 1/240 s step per pass (23.976 fps source)
static void TestDrainVerdict()
{
    using DS = rl::DrainStep;
    const int64_t frame = 417083;   // 100 ns
    struct Sim { int passes = 0; uint64_t leftAtReload = 0; DS end = DS::Wait; };
    // inside: frames inside pushcore; perPass: frames out per pass; clockRuns: the stream clock moves; lead: how far the last
    // submitted source frame is ahead of the clock at the drain's start (pushcore's look-ahead); drainResultErr: drain errors
    auto run = [&](uint64_t inside, uint64_t perPass, bool clockRuns, int64_t lead, bool haveDrain = true, int drainResultErr = 0) {
        Sim s; int64_t now = 100 * frame; const int64_t last = now + lead;
        for (; s.passes < 2000; ++s.passes) {
            const int r = drainResultErr ? drainResultErr : inside == 0 ? PUSHCORE_OK : PUSHCORE_BUSY;
            s.end = rl::DrainVerdict(haveDrain, r, clockRuns, now, last, frame);
            if (s.end != DS::Wait) break;
            inside -= std::min(inside, perPass);
            if (clockRuns) now += 41667;   // 1/240 s
        }
        s.leftAtReload = inside;
        return s;
    };
    const Sim a = run(18, 2, true, 18 * frame);   // F3: 18 inside, 750 ms of look-ahead, the GPU keeps up
    Check(a.end == DS::Reload && a.leftAtReload == 0, "drain: 18 frames inside come out before the clock reaches them, then the reload drops nothing");
    const Sim b = run(18, 0, true, 3 * frame);    // the GPU gives nothing: the clock passes the last submitted frame
    Check(b.end == DS::ReloadLate && b.leftAtReload == 18 && b.passes > 0, "drain: the stream clock passes the last submitted frame: the reload goes ahead (what is left is late)");
    const Sim c = run(5, 1, false, 0);            // paused: no clock, the GPU finishes
    Check(c.end == DS::Reload && c.leftAtReload == 0 && c.passes == 5, "drain: paused (no clock) waits for the GPU, no time limit");
    const Sim d = run(5, 1, true, 5 * frame, false);
    Check(d.end == DS::ReloadNoDrain && d.passes == 0, "drain: a core without pushcore_drain reloads at once (as before)");
    const Sim e = run(5, 1, true, 5 * frame, true, PUSHCORE_ERROR);
    Check(e.end == DS::ReloadNoDrain && e.passes == 0, "drain: an error from pushcore_drain reloads at once (as before)");
    Check(rl::DrainVerdict(true, PUSHCORE_BUSY, true, 10 * frame, INT64_MIN, frame) == DS::Wait, "drain: nothing submitted yet (no last pts): no late verdict");
}

// P259: when a mid-play rebuild may swap seamlessly (a second graph beside the running one) or tears down as before
static void TestSwapVerdict()
{
    using SS = rl::SwapStep;
    rl::SwapIn ok; ok.settingsOnly = true; ok.haveCore = true;
    Check(rl::SwapVerdict(ok) == SS::Swap, "swap: a settings change with room for a second graph swaps");
    { auto i = ok; i.enabled = false; Check(rl::SwapVerdict(i) == SS::Off, "swap: SeamlessReload 0 tears down"); }
    { auto i = ok; i.legacy = true; Check(rl::SwapVerdict(i) == SS::Legacy, "swap: the legacy chain session tears down"); }
    { auto i = ok; i.settingsOnly = false; Check(rl::SwapVerdict(i) == SS::NotSettings, "swap: a forced reload, a display change or a step back with no generated frames tears down"); }
    { auto i = ok; i.haveCore = false; Check(rl::SwapVerdict(i) == SS::NoCore, "swap: no running graph tears down"); }
    { auto i = ok; i.busy = true; Check(rl::SwapVerdict(i) == SS::Busy, "swap: a handover in progress tears down"); }
    { auto i = ok; i.room.fits = false; Check(rl::SwapVerdict(i) == SS::NoMemory, "swap: no room for the new graph (TestGraphMemory)"); }
    Check(std::string(rl::SwapWhy(SS::NoMemory)).find("video memory") != std::string::npos, "swap: the log names the reason");
    // CAD-11: only a refusal with a running graph keeps it (Busy, NoMemory); the rest tear down. One plan's tries: back-off 5 s, 10 s, then off
    { bool keep[8], user = false; for (int i = 0; i < 8; ++i) keep[i] = rl::SwapKeepsRunning(SS(i), false), user |= rl::SwapKeepsRunning(SS(i), true);
      Check(keep[int(SS::Busy)] && keep[int(SS::NoMemory)] && keep[int(SS::Failed)] && !keep[int(SS::Swap)] && !keep[int(SS::Off)] && !keep[int(SS::Legacy)] && !keep[int(SS::NotSettings)] && !keep[int(SS::NoCore)] && !user,
            "swap refused (busy, no memory) or failed for Auto's plan: the running graph plays on (no tear-down); off, legacy, not settings, no graph, and the user's own change: in place"); }
    {   // change_over.h: the one rule of every route for a change while pictures play
        using pm::Way;
        const auto way = [](bool user, bool live, bool shape, bool room) { return pm::WayOf({ user, live, shape, room }); };
        bool same = true;
        for (const bool user : { false, true }) same &= way(user, true, false, false) == Way::Live && way(user, false, true, true) == Way::Beside;
        Check(same, "a change while pictures play: on the running graph, else by a second graph, whoever made it");
        for (const bool shape : { false, true }) same &= way(true, false, shape, false) == Way::Reopen && way(false, false, shape, false) == Way::Wait;
        Check(same && way(true, false, false, true) == Way::Reopen && way(false, false, false, true) == Way::Wait, "no second graph: the user's change opens in its place, Auto's waits");
    }
    { pm::step::SwapRetry r; r.Fail(7, 0);
      Check(r.Holds(7, 4999) && !r.Holds(7, 5000) && !r.Holds(8, 0), "swap refused -> keep + retry: the plan waits 5 s, then is tried again; another plan is never held");
      r.Fail(7, 5000); const bool second = r.Holds(7, 14999) && !r.Holds(7, 15000); r.Fail(7, 15000);
      Check(second && r.Holds(7, 1e12) && !r.Holds(8, 1e12), "swap abandoned -> keep: back-off doubles (10 s), after the third failure the plan stays off and the running graph plays on");
      using G = pm::step::SwapRetry::Gate; pm::step::SwapRetry d; d.Fail(7, 0);
      const bool due = d.At(7, 4999, false) == G::Hold && d.At(8, 5000, false) == G::None && d.At(7, 5000, false) == G::Due && d.At(7, 5001, false) == G::Due;
      d.Asked(8, true); const bool other = d.At(7, 5001, false) == G::Due; d.Asked(7, true); const bool taken = d.At(7, 5001, false) == G::None;
      d.Asked(7, false); const bool rearm = d.At(7, 5001, false) == G::Due; d.Asked(7, true);
      d.Fail(7, 5001); const bool again = d.At(7, 15001, false) == G::Due && other && taken && rearm;
      Check(due && again && r.At(7, 1e12, false) == G::Hold && r.At(7, 1e12, true) == G::None && !r.Holds(7, 1e12),
            "Auto's gate: a dropped plan waits its back-off, is asked again at it until it is handed over (Due; consumed by Asked at the apply, re-armed by a drop before it ran), stays off after the third; an input change starts the tries afresh"); }
    using HS = rl::HoldsStep;
    Check(rl::HoldsOnlyRoute(true, false, false) == HS::Swap, "holds only: through the seamless swap when it can be tried");
    Check(rl::HoldsOnlyRoute(false, false, false) == HS::Defer, "holds only: SeamlessReload 0 keeps them as they run");
    Check(rl::HoldsOnlyRoute(true, true, false) == HS::Defer, "holds only: the legacy session keeps them as they run");
    Check(rl::HoldsOnlyRoute(true, false, true) == HS::Defer, "holds only: a swap refused since the last input change keeps them as they run (no retry every tick)");
}

// The never-freeze contract (PushMpcReload.h Health, SWAP-D design 5): one table, both failure replays.
static void TestHealth()
{
    using O = rl::OutStep; using W = rl::OpenStep; using H = rl::HealthIn;
    const rl::Limits lim; const double N = lim.noOutputMs, T = lim.timeoutMs;
    auto is = [&](const H& in, O out, W open = W::Wait) { const auto s = rl::Health(in, lim); return s.out == out && s.open == open; };
    constexpr int64_t none = INT64_MIN;
    const struct { const char* what; bool ok; } rows[] = {
        { "1 paused: nothing owed", is(H{ .now = 30000, .firstInAfterOut = 0, .held = true, .excluded = true }, O::Healthy) },
        { "2 no frame since the last output (starved decoder / end of file)", is(H{ .now = 30100, .lastOut = 100, .firstInAfterOut = 50 }, O::Healthy) },
        { "3 owed, 1 ms short of noOutputMs", is(H{ .now = 100 + N - 1, .lastOut = 0, .firstInAfterOut = 100 }, O::Healthy) },
        { "4 owed noOutputMs -> source frames", is(H{ .now = 100 + N, .lastOut = 0, .firstInAfterOut = 100 }, O::ShowSource) },
        { "5 SWAP-2 s1 replay: held frame, outputs released after it arrived", is(H{ .now = 100 + N, .lastOut = 100, .firstInAfterOut = 0, .held = true }, O::ShowSource) },
        { "5b frames each held briefly: the clock runs from the first arrival", is(H{ .now = 500 + N, .lastOut = 0, .firstInAfterOut = 500 }, O::ShowSource) },
        { "6 = 5, 1 ms earlier", is(H{ .now = 100 + N - 1, .lastOut = 100, .firstInAfterOut = 0, .held = true }, O::Healthy) },
        { "7 ST-HANG replay: catch-up only, stuck open -> source frames + abandon", is(H{ .now = T, .lastOut = 0, .firstInAfterOut = 40, .openRunning = true, .openStart = 0 }, O::ShowSource, W::Abandon) },
        { "8a start/seek grace: clock from the exclusion's end", is(H{ .now = 5000 + N - 1, .lastOut = 0, .firstInAfterOut = 40, .lastExcluded = 5000 }, O::Healthy) },
        { "8b start/seek grace over", is(H{ .now = 5000 + N, .lastOut = 0, .firstInAfterOut = 40, .lastExcluded = 5000 }, O::ShowSource) },
        { "9a open ended: the graph gets timeoutMs alone", is(H{ .now = 2 * T - 1, .lastOut = 0, .firstInAfterOut = 40, .lastOpenEnd = T }, O::ShowSource) },
        { "9b dead engine -> the one rebuild", is(H{ .now = 2 * T, .lastOut = 0, .firstInAfterOut = 40, .lastOpenEnd = T }, O::Rebuild) },
        { "10 rebuilt: source frames at once, still dead -> give up (source frames to the end)", is(H{ .now = 40 + T, .lastOut = 0, .firstInAfterOut = 40, .rebuiltForStall = true }, O::GiveUp)
            && is(H{ .now = 41, .lastOut = 0, .firstInAfterOut = 40, .lastExcluded = 40, .rebuiltForStall = true }, O::ShowSource) },
        { "11 a fresh output resumes", is(H{ .now = 5 * T, .lastOut = 4 * T, .firstInAfterOut = 40, .rebuiltForStall = true }, O::Healthy) },
        { "D3 an output is fresh within 2 source frames of what was shown as source, in an incident only frames submitted after it", rl::FreshOutput(80, 100, 10, none) && !rl::FreshOutput(79, 100, 10, none) && rl::FreshOutput(0, none, 10, none)
            && !rl::FreshOutput(90, 100, 10, 90) && rl::FreshOutput(91, 100, 10, 90) },
    };
    for (const auto& r : rows) Check(r.ok, std::string("health: ") + r.what);
}

// A graph beside the running one and its take-over (platform/core/change_over.h), on a core that writes down every call: "o" open, "s" submit,
// "d" drain, "h" the route's gate, "r" / "u" the native upscaler, "x" close, each with the graph's number
static std::string g_calls;
static void Call(const char* what, PushCore* c) { std::lock_guard<std::mutex> lk(g_logLock); g_calls += std::format("{}{}{}", g_calls.empty() ? "" : " ", what, c ? S(c)->id : 0); }
static PushCoreApi RecordingApi()
{
    PushCoreApi a = MakeApi();
    a.submit = [](PushCore* c, ID3D11Texture2D*, uint32_t, int64_t, uint32_t flags, const PushCoreSubmitTiming*) { Call(flags & PUSHCORE_SUBMIT_DISCONTINUITY ? "s!" : "s", c); return S(c)->result; };
    a.drain = [](PushCore* c, uint32_t) { Call("d", c); return int(PUSHCORE_BUSY); };
    a.routeHandover = [](PushCore* quick, PushCore* full) { Call("h", quick); Call(">", full); return int(PUSHCORE_OK); };
    a.releaseVideoSr = [](PushCore* c) { Call("r", c); return 1; };
    a.upgradeVideoSr = [](PushCore* c) { Call("u", c); return 1; };
    a.shareVideoSr = [](int on) { Call(on ? "share" : "/share", nullptr); return int(PUSHCORE_OK); };
    a.swapOpen = [](int on) { Call(on ? "light" : "/light", nullptr); return int(PUSHCORE_OK); };
    return a;
}
// the need of a graph is what the ones before took: a fake memory reader, graphs that take 2 GB at 1920x1080 x4
static void TestGraphMemory()
{
    using Mem = pm::GraphMemory;
    const uint64_t gb = 1ull << 30; uint64_t budget = 8 * gb, usage = gb; bool reads = true;
    const Mem::Read read = [&](uint64_t& b, uint64_t& u) { b = budget; u = usage; return reads; };
    static const PushCoreApi api = RecordingApi();
    const double size = Mem::Size(1920, 1080, 4);
    Mem m; std::string said; StubCore g; g.id = 1;
    Check(m.For(read, size).fits && !m.For(read, size).known, "memory: nothing measured yet refuses nothing");
    const auto opens = [&](uint64_t takes) { return m.Opened(api, read, [&] { usage += takes; return P(g); }, [&](const std::string& l) { said = l; }); };
    Check(opens(2 * gb) == P(g) && said.find("2.00 GB") != std::string::npos, "memory: a graph's own open is measured: " + said);
    opens(gb);   // 4 of 8 GB in use
    pm::GraphRoom r = m.For(read, size);
    Check(r.known && r.fits && !r.freeIdle && r.needBytes == 2.0 * gb && r.freeBytes == 4.0 * gb, "memory: fits; a smaller reading does not lower the need: " + r.Line());
    usage = 7 * gb; r = m.For(read, size, size);
    Check(r.fits && r.freeIdle, "memory: fits once the idle graph is closed");
    r = m.For(read, size);
    Check(!r.fits && !r.freeIdle, "memory: no idle graph, no room: refused");
    usage = 4 * gb;
    Check(!m.For(read, 3 * size).fits, "memory: a larger graph needs more by the ratio of the sizes");
    reads = false;
    Check(m.For(read, size).fits, "memory: no reading refuses nothing");
}
static void TestChangeOver()
{
    using Over = pm::ChangeOver; using Step = Over::Step; using Kind = Over::Kind;
    static const PushCoreApi api = RecordingApi();
    const auto now = [](std::function<void()> f) { f(); };   // the opening thread, in line
    const auto close = [](PushCore* c) { Call("x", c); S(c)->closed = true; };
    StubCore run, made; run.id = 1; made.id = 2;
    struct Out { Over over; PushCore* running; PushCoreOutputInfo info = pmSized<PushCoreOutputInfo>(); std::string line; pm::BesideEnd end; };
    const auto open = [&](Out& o, Kind k, PushCore* opened, const char* why = "") {
        g_calls.clear(); o.running = P(run); run.closed = made.closed = false;
        auto b = std::make_shared<pm::Beside>(); o.over.Expect(k, b);
        pm::OpenBeside(b, now, &api, k == Kind::Change, [=](pm::Beside&, std::string& err) { Call("o", opened); err = why; return opened; }, close, [&](const pm::BesideEnd& e) { o.end = e; });
    };
    const auto submit = [&](Out& o, int64_t pts) { Call("s", o.running); return o.over.AtSubmit(api, o.running, o.info, nullptr, 0, pts, pmSized<PushCoreSubmitTiming>(), [](PushCoreSubmitTiming&) {}, close); };
    const auto real = [](int64_t pts) { PushCoreFrame f{}; f.pts100ns = pts; f.kind = PUSHCORE_FRAME_REAL; return f; };
    {
        Out o; open(o, Kind::Change, P(made));
        const bool waits = o.over.Busy() && !o.over.Old() && o.end.kept;
        const Over::Taken t = submit(o, 100);
        Check(waits && t.step == Step::Over && o.running == P(made) && o.over.Old() == P(run) && o.over.Busy() && o.info.multiplier == 4, "change over: the new graph runs from the source picture it was given, the old one plays on");
        Check(o.over.Source(o.running) == P(run) && o.over.Drops(o.running, P(made), 100) && !o.over.Drops(o.running, P(run), 100) && !o.over.Last(P(run), real(99)) && !o.over.Last(P(made), real(100)) && o.over.Last(P(run), real(100)), "change over: the old graph's pictures go out up to that one, the new one's copy of it drops");
        o.over.Retire(api, o.running, [&](PushCore* old) { Call("gone", old); }, [&](const std::string& l) { o.line = l; });
        Check(g_calls == "share0 light0 o2 /light0 /share0 s1 s!2 d1 gone1 r1 u2" && !o.over.Busy() && !run.closed && o.line.find("release 1, upgrade 1") != std::string::npos,
              "change over: open beside (light, upscaler shared), the same picture to both, the old graph drains, retires idle, then its upscaler goes on: " + g_calls);
        Check(o.over.Source(o.running) == P(made) && submit(o, 200).step == Step::Nothing, "change over: from there the new graph's alone");
    }
    {   // the next change at the very next picture: the graph between them still holds its copy of the first take-over's picture
        Out o; open(o, Kind::Change, P(made)); submit(o, 100);
        o.over.Retire(api, o.running, [](PushCore*) {}, [](const std::string&) {});
        auto b = std::make_shared<pm::Beside>(); o.over.Expect(Kind::Change, b); b->Put(P(run), "", 0);
        const Over::Taken t = submit(o, 200);
        Check(t.step == Step::Over && o.over.Source(o.running) == P(made) && o.over.Drops(o.running, P(made), 100) && !o.over.Drops(o.running, P(made), 150) && !o.over.Drops(o.running, P(made), 200) && o.over.Drops(o.running, P(run), 200),
              "two changes in a row: the graph between them does not show the picture the first one showed");
    }
    {
        Out o; open(o, Kind::FastStart, P(made)); const Over::Taken t = submit(o, 100);
        o.over.Retire(api, o.running, [&](PushCore* old) { Call("gone", old); }, [&](const std::string& l) { o.line = l; });
        Check(t.step == Step::Over && t.gate == PUSHCORE_OK && g_calls == "o2 s1 h1 >2 s!2 gone1" && o.line.empty(), "fast start: the full graph takes the route's gate before its first picture; no drain, no upscaler to hand on: " + g_calls);
    }
    {   // the running graph is out of reach: nothing of it is asked for or waited for any more, and the new one's pictures begin with the one it was given
        Out o; open(o, Kind::Return, P(made)); const Over::Taken t = o.over.AtSubmit(api, o.running, o.info, nullptr, 0, 100, pmSized<PushCoreSubmitTiming>(), [](PushCoreSubmitTiming&) {}, close, true);
        Check(t.step == Step::Over && o.running == P(made) && run.closed && !o.over.Old() && !o.over.Busy() && !o.over.Drops(o.running, P(made), 100) && g_calls == "o2 s!2 x1", "in the place of a graph that is gone: " + g_calls);
    }
    {   // what does not fit leaves the running graph as it was
        Out o; open(o, Kind::FastStart, nullptr, "no room"); Over::Taken t = submit(o, 100);
        Check(t.step == Step::Stays && t.why == "did not open: no room" && o.running == P(run) && !o.over.Busy() && g_calls == "o0 s1 h1 >0", "fast start without a full graph: the quick one stays and its route arms: " + g_calls);
        open(o, Kind::Change, P(made)); o.info.hdrOutput = 1; t = submit(o, 100);
        Check(t.step == Step::Stays && o.running == P(run) && made.closed && !o.over.Busy() && g_calls.ends_with("s1 x2"), "change over: another output format: the new graph is closed, the running one plays on (" + t.why + ")");
        o.info.hdrOutput = 0; made.result = PUSHCORE_ERROR; open(o, Kind::Change, P(made)); t = submit(o, 100); made.result = PUSHCORE_OK;
        Check(t.step == Step::Stays && o.running == P(run) && made.closed && !o.over.Old(), "change over: a refused first picture: the same (" + t.why + ")");
    }
    {   // given up: what is open is closed by the host, what still opens by its own thread
        Out o; open(o, Kind::Change, P(made)); o.over.GiveUp(close);
        Check(made.closed && !o.over.Busy() && submit(o, 100).step == Step::Nothing, "change over given up with the graph open: it is closed, nothing takes over");
        made.closed = false; o.running = P(run);
        auto b = std::make_shared<pm::Beside>(); o.over.Expect(Kind::Change, b); std::function<void()> thread;
        pm::OpenBeside(b, [&](std::function<void()> f) { thread = std::move(f); }, &api, true, [&](pm::Beside&, std::string&) { o.over.GiveUp(close); return P(made); }, close, [&](const pm::BesideEnd& e) { o.end = e; });
        const bool opening = o.over.Opening(); thread();
        Check(opening && made.closed && o.end.opened && !o.end.kept && !o.over.Busy(), "change over given up while it opens: its thread closes it");
    }
}

// E04-27: the file's graph over the pins' reconnects (graph_life.h TakeOpened, asked by Receive while the source frames show). An input
// pin's disconnect closes the graph and drops the job (CloseCore), the output pin's leaves both
static void TestReconnect()
{
    StubCore a, b; a.id = 31; b.id = 32;
    const PushCoreApi* api = nullptr; PushCore* core = nullptr; std::string err;
    OpenJob job; job.api = &g_api;
    const auto ask = [&](OpenJob& j, bool faulted = false) { return TakeOpened(j, api, core, err, faulted); };
    Check(ask(job) == Opened::NotYet && !core, "open: still running, nothing is taken");
    job.core = P(a); job.done = true;
    Check(ask(job) == Opened::Runs && core == P(a) && api == &g_api && !job.core, "open: its graph is taken");
    Check(ask(job) == Opened::Runs && core == P(a), "reconnect, output pin only: the running graph is kept");
    core = P(b);   // a settings rebuild put another graph in its place
    Check(ask(job) == Opened::Runs && core == P(b), "reconnect, output pin only, after a rebuild: the graph that runs is kept");
    Check(ask(job, true) == Opened::None, "reconnect, output pin only, after a fault: the source frames stay");
    Check(core == P(b), "reconnect, output pin only, after a fault: the graph stays where the close finds it");
    core = nullptr;   // the input pin's disconnect, alone or with the output's: the graph is closed, the next open is another job
    OpenJob next; next.api = &g_api; next.core = P(a); next.done = true;
    Check(ask(next) == Opened::Runs && core == P(a), "reconnect, input pin alone or both pins: the new open's graph is taken");
    core = nullptr;
    OpenJob bad; bad.err = "no"; bad.done = true;
    const bool first = ask(bad) == Opened::None && err == "no";
    Check(first && ask(bad) == Opened::None && err == "no", "a failed open: the source frames, also after a reconnect");
}

int main()
{
    g_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    { char b[8] = {}; g_coarse = GetEnvironmentVariableA("PUSHMPC_TEST_COARSE_TIMER", b, sizeof(b)) > 0 && b[0] == '1'; }
    TestDrainVerdict();
    TestSwapVerdict();
    TestHealth();
    TestGraphMemory();
    TestChangeOver();
    TestReconnect();
    {   // the test-only PUSHMPC_FILTER_Enable: UserSettings applies it, for the start-up read (ReadConfig) and the reload alike
        const bool stored = pm::LoadSettings().enable;
        SetEnvironmentVariableW(L"PUSHMPC_FILTER_Enable", stored ? L"0" : L"1");
        const bool set = UserSettings().enable == !stored && ReadConfig(UserSettings()).enable == !stored;
        SetEnvironmentVariableW(L"PUSHMPC_FILTER_Enable", nullptr);
        Check(set && UserSettings().enable == stored, "settings read: PUSHMPC_FILTER_Enable wins over the stored Enable (start-up read and reload); without it, the stored value");
    }

    {   // 1. a fast reload: the same instance back in the slot, quickly, as before
        Reset();
        Filter f; StubCore c; c.id = 1; f.core = P(c);
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), rl::Limits{});
        // its time is a latency (quiet-PC perf list), printed only
        Check(r.how == rl::Outcome::Done && r.r == PUSHCORE_OK && r.reinstalled && f.core == P(c), std::format("fast reload: done, the instance is back in the slot ({:.0f} ms)", r.totalMs));
        Check(r.oi.width == 1920 && r.oi.multiplier == 4, "fast reload: the new output info is returned");
        Check(!c.closed && c.reloads == 1 && WaitIdle(), "fast reload: nothing closed, nothing left running");
    }
    {   // 2. control: the OLD interleaving (the quick graph's close started on another thread, the reload at once) hangs this stub
        Reset();
        StubCore quick; quick.id = 2; quick.close = Mode::Block;
        StubCore full; full.id = 3; full.reload = Mode::HangIfOther;
        std::thread closer([&] { StubClose(P(quick)); });
        InFlight(g_inClose);
        std::atomic<bool> returned{ false };
        std::thread reloader([&] { StubReload(P(full)); returned = true; });
        InFlight(g_inReload);
        Check(!returned.load() && g_overlap.load() > 0, "control: close in flight + reload started at once -> the stub reload hangs (the F-T1 interleaving)");
        SetEvent(g_release);
        closer.join(); reloader.join();
    }
    {   // 3. the F-T1 case through the fix: the retired quick graph is closed first, then the reload; never both at once
        Reset();
        Filter f; f.Start();
        StubCore quick; quick.id = 4; quick.close = Mode::HangIfOther;
        StubCore full; full.id = 5; full.reload = Mode::HangIfOther;
        f.core = P(full);
        rl::Limits lim; lim.timeoutMs = kHangMs;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, P(quick), f.Hooks(), lim);
        Check(r.how == rl::Outcome::Done && r.reinstalled && f.core == P(full), "retired quick graph + reload: done, the full graph is back");
        Check(g_overlap.load() == 0, "retired quick graph + reload: the close and the reload never overlapped");
        Check(quick.closed.load() && !full.closed.load(), "retired quick graph + reload: the quick graph is closed, the full graph kept");
        f.Stop();
    }
    {   // 4. a close started earlier (CloseAsync at a pause) still runs: the reload waits for it, then runs alone
        Reset();
        Filter f; f.Start();
        StubCore old; old.id = 6; old.close = Mode::Block;   // blocked until the waiter has ticked a while (released below)
        StubCore full; full.id = 7; full.reload = Mode::HangIfOther;
        f.core = P(full);
        rl::CloseDetached(&Spawn, &g_api, P(old), &CloseFn, &Log, "the quick graph (earlier close)");
        InFlight(g_inClose);
        rl::Hooks h = f.Hooks();
        int ticks = 0; int reloadsAtRelease = -1;
        h.tick = [&] { if (++ticks == 20) { reloadsAtRelease = full.reloads.load(); SetEvent(g_release); } };
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, h, rl::Limits{});
        // a reload started beside the blocked close would overlap it (and hang until the release): the property, not a time
        Check(r.how == rl::Outcome::Done && r.reinstalled && g_overlap.load() == 0 && reloadsAtRelease == 0 && old.closed.load(),
              std::format("earlier close in flight: the reload waited for it ({:.0f} ms), then ran alone", r.waitMs));
        f.Stop();
        Check(WaitIdle(), "earlier close in flight: nothing left running");
    }
    {   // 5. the reload blocks (pushcore never returns): frames keep flowing, the deliverer never stalls, Stop returns in bound
        Reset();
        Filter f; f.Start();
        StubCore full; full.id = 8; full.reload = Mode::Block; full.close = Mode::Fast;
        f.core = P(full);
        // for 11 s (past the 10-s stats tick of the old code) another thread takes the core lock every 50 ms while the
        // reload is blocked inside pushcore: try_lock retried, so it fails only if the lock is held across the reload
        int probes = 0, held = 0, s0 = 0, d0 = 0;
        rl::Clock::time_point tq;
        std::thread stopper([&] {
            InFlight(g_inReload);
            s0 = f.sourceFrames.load(); d0 = f.delivered.load(); f.maxGapMs = 0;
            for (const auto t0 = rl::Clock::now(); rl::MsSince(t0) < 11000; Sleep(50)) {
                bool got = false;
                for (const auto t = rl::Clock::now(); !got && rl::MsSince(t) < kHangMs; ) { got = f.coreLock.try_lock(); if (!got) Sleep(1); }
                if (got) f.coreLock.unlock(); else ++held;
                ++probes;
            }
            tq = rl::Clock::now(); f.quit = true;
        });
        rl::Limits lim5; lim5.timeoutMs = 11000 + 2 * kHangMs;   // Stop, not the timeout, ends it (by construction)
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), lim5);
        const double afterQuit = rl::MsSince(tq);
        stopper.join();
        // latency (Stop-to-return, longest gap a lock user saw) is judged on a quiet PC only (quiet-PC perf list); printed here
        Check(r.how == rl::Outcome::Stopped && f.core == nullptr,
              std::format("reload blocked: Stop abandons it, the filter no longer holds the instance ({:.0f} ms after the ask, grace 1000)", afterQuit));
        Check(probes > 0 && held == 0 && f.sourceFrames.load() > s0 && f.delivered.load() > d0,
              std::format("reload blocked: the core lock stayed free for 11 s ({} probes; source frames {}, deliverer ticks {}; longest gap {:.0f} ms)",
                          probes, f.sourceFrames.load() - s0, f.delivered.load() - d0, f.maxGapMs.load()));
        // the player's close and the next file while the stuck reload still runs
        Check(!rl::Busy().Idle(), "reload blocked: Busy() reports it (CloseCore closes on its own thread instead of waiting)");
        Check(rl::Busy().Threads().find("pushcore_reload") != std::string::npos, "reload blocked: the exit watchdog can name the thread (" + rl::Busy().Threads() + ")");
        StubCore next; next.id = 9;
        Filter g; g.core = P(next);
        rl::Limits lim; lim.timeoutMs = kHangMs;   // a next reload held up by the stuck one would time out: Done is the property
        const rl::Result r2 = rl::Run(&g_api, g.coreLock, g.core, nullptr, g.Hooks(), lim);
        Check(r2.how == rl::Outcome::Done && r2.reinstalled, std::format("reload blocked: the next instance's reload still returns ({:.0f} ms)", r2.totalMs));
        f.Stop();
        Check(!full.closed.load(), "reload blocked: the abandoned instance is not closed under the stuck call");
        SetEvent(g_release);
        Check(WaitIdle() && full.closed.load(), "reload blocked: once pushcore returns, the job's thread closes the abandoned instance");
        Check(rl::Busy().Threads() == "(none)", "reload blocked: no thread listed once the work ended");
    }
    {   // 6. a slow reload past the timeout: abandoned (source frames stay), closed by its thread when it returns
        Reset();
        Filter f; f.Start();
        StubCore full; full.id = 10; full.reload = Mode::Block;   // released only after it was given up: TimedOut by construction
        f.core = P(full);
        rl::Limits lim; lim.timeoutMs = 500;
        rl::Hooks h = f.Hooks(); h.tick = [&] { InFlight(full.reloads); };   // the timeout is judged once the stub's reload was entered
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, h, lim);
        Check(r.how == rl::Outcome::TimedOut && r.totalMs >= 500 && f.core == nullptr, std::format("slow reload: abandoned after {:.0f} ms (timeout 500)", r.totalMs));
        Check(r.stuckAt.find("job at: pushcore_reload") != std::string::npos && r.stuckAt.find("stub instance 10 busy") != std::string::npos && r.stuckAt.find("stub graph lock") != std::string::npos,
              "slow reload: the log names the job's stage and pushcore's steps (" + r.stuckAt + ")");
        f.Stop();
        rl::ReleaseLate(r.late, &g_api, f.Hooks());   // the filter stopped / gave up before it returned: not adopted
        SetEvent(g_release);
        Check(WaitIdle() && full.closed.load() && full.reloads == 1, "slow reload given up before it returned: closed by its own thread (not adopted)");
    }
    {   // 7. a close that never returns: the reload is not started beside it; bounded; the instance is not reinstalled
        Reset();
        Filter f; f.Start();
        StubCore stuck; stuck.id = 11; stuck.close = Mode::Block;
        StubCore full; full.id = 12;
        f.core = P(full);
        rl::CloseDetached(&Spawn, &g_api, P(stuck), &CloseFn, &Log, "a stuck close");
        InFlight(g_inClose);
        rl::Limits lim; lim.closesWaitMs = 400; lim.timeoutMs = kHangMs;   // Done (not TimedOut): ended by the closes' wait
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), lim);
        Check(r.how == rl::Outcome::Done && r.closesStuck && !r.reinstalled && full.reloads == 0 && r.totalMs >= 400,
              std::format("stuck close: the reload was not started beside it; reported after {:.0f} ms", r.totalMs));
        Check(f.core == nullptr, "stuck close: the filter falls back (no instance in the slot)");
        Check(r.stuckAt.find("waiting for other pushcore closes") != std::string::npos && r.stuckAt.find("stub graph lock") != std::string::npos, "stuck close: the log names the wait and the graph lock holder");
        f.Stop();
        SetEvent(g_release);
        Check(WaitIdle() && stuck.closed.load() && full.closed.load(), "stuck close: everything closed once pushcore returns");
    }
    {   // 8. Stop during a reload that finishes inside the grace: the instance is kept, as before
        Reset();
        Filter f; f.Start();
        StubCore full; full.id = 13; full.reload = Mode::Block;
        f.core = P(full);
        std::thread stopper([&] { InFlight(g_inReload); f.quit = true; });
        rl::Hooks h = f.Hooks();   // released once the waiter has seen the Stop: it returns inside the grace (path taken)
        h.quit = [&] { const bool q = f.quit.load(); if (q) SetEvent(g_release); return q; };
        rl::Limits lim; lim.quitGraceMs = kHangMs;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, h, lim);
        stopper.join();
        Check(r.how == rl::Outcome::Done && r.reinstalled && f.core == P(full), "Stop during a short reload: it finishes in the grace and is kept");
        f.Stop();
        Check(WaitIdle(), "Stop during a short reload: nothing left running");
    }

    {   // 9. Stop while the quick graph still closes (before the rebuild started): no rebuild for a stopped player
        Reset();
        Filter f; f.Start();
        StubCore quick; quick.id = 14; quick.close = Mode::Block;
        StubCore full; full.id = 15;
        f.core = P(full);
        std::thread stopper([&] { InFlight(g_inClose); f.quit = true; });
        rl::Limits lim; lim.quitGraceMs = 100;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, P(quick), f.Hooks(), lim);
        stopper.join();
        SetEvent(g_release);
        Check(r.how == rl::Outcome::Stopped, std::format("Stop during the quick graph's close: abandoned after {:.0f} ms", r.totalMs));
        Check(r.stuckAt.find("closing the idle quick graph") != std::string::npos, "Stop during the quick graph's close: the log names that stage");
        f.Stop();
        Check(WaitIdle() && quick.closed.load() && full.closed.load() && full.reloads == 0, "Stop during the quick graph's close: both closed, no rebuild started");
    }

    {   // 10. F-T1 follow-up: a reload abandoned at the timeout that succeeds later is handed over (adopted), not closed
        Reset();
        Filter f; f.Start();
        StubCore full; full.id = 16; full.reload = Mode::Block;   // returns once released below: TimedOut by construction
        f.core = P(full);
        rl::Limits lim; lim.timeoutMs = 200;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), lim);
        SetEvent(g_release);
        Check(r.how == rl::Outcome::TimedOut && r.late != nullptr && f.core == nullptr, "late reload: abandoned at the timeout, a hand-over slot is returned");
        PushCore* got = nullptr; PushCoreOutputInfo oi = {};
        const auto t = rl::Clock::now();
        while (!got && rl::MsSince(t) < kHangMs) { got = rl::TakeLate(r.late, &oi); if (!got) Sleep(10); }
        Check(got == P(full) && !full.closed.load() && oi.width == 1920 && oi.multiplier == 4, "late reload: the successful instance arrives with its output info and is not closed");
        Check(rl::TakeLate(r.late, &oi) == nullptr, "late reload: taken once");
        f.Stop();
        Check(WaitIdle() && !full.closed.load(), "late reload: nothing left running, the adopted instance stays open");
    }
    {   // 12. given up after it arrived (never adopted): closed then
        Reset();
        Filter f;
        StubCore full; full.id = 18; full.reload = Mode::Block;
        f.core = P(full);
        rl::Limits lim; lim.timeoutMs = 100;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), lim);
        SetEvent(g_release);
        const auto t = rl::Clock::now();
        while (rl::MsSince(t) < kHangMs) { { std::lock_guard<std::mutex> lk(r.late->lock); if (r.late->core) break; } Sleep(10); }
        rl::ReleaseLate(r.late, &g_api, f.Hooks());
        Check(WaitIdle() && full.closed.load(), "late reload given up after it arrived: closed on its own thread");
    }
    {   // 13. Stop (not the timeout): no hand-over, the job's thread closes it as before
        Reset();
        Filter f;
        StubCore full; full.id = 19; full.reload = Mode::Block;   // released after Run returned: Stopped by construction
        f.core = P(full);
        std::thread stopper([&] { InFlight(g_inReload); f.quit = true; });
        rl::Limits lim; lim.quitGraceMs = 100;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), lim);
        stopper.join();
        SetEvent(g_release);
        Check(r.how == rl::Outcome::Stopped && r.late == nullptr && WaitIdle() && full.closed.load(), "Stop: no late hand-over, closed by its own thread");
    }

    {   // 14. a late reload that fails after the timeout: never handed over, closed by its own thread
        Reset();
        Filter f;
        StubCore full; full.id = 20; full.reload = Mode::Block; full.result = PUSHCORE_ERROR;
        f.core = P(full);
        rl::Limits lim; lim.timeoutMs = 80;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), lim);
        SetEvent(g_release);
        Check(r.how == rl::Outcome::TimedOut && r.late != nullptr, "late failure: abandoned at the timeout");
        Check(WaitIdle() && full.closed.load() && rl::TakeLate(r.late, nullptr) == nullptr, "late failure: closed by its own thread, nothing to take over");
    }
    {   // 15. stress: random reload times and bounds, a thread taking or giving up the late slot at a random moment;
        //     every instance ends exactly once: back in the slot (in time), taken over, or closed
        Reset();
        std::mt19937 rng(12345);
        int bad = 0, inTime = 0, taken = 0, closed = 0;
        const int kIter = 400;
        for (int i = 0; i < kIter; ++i) {
            Filter f;
            auto* c = new StubCore; c->id = 1000 + i; c->reload = Mode::Slow; c->slowMs = int(rng() % 12); c->close = Mode::Fast;
            f.core = P(*c);
            rl::Limits lim; lim.timeoutMs = double(rng() % 10);
            const bool take = rng() % 2 == 0; const int delay = int(rng() % 15);
            const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, nullptr, f.Hooks(), lim);
            bool tookIt = false;
            if (r.late) {
                std::thread t([&] {
                    Sleep(delay);
                    if (take) { PushCore* got = rl::TakeLate(r.late, nullptr); if (got) { if (got != P(*c)) ++bad; tookIt = true; } }
                    rl::ReleaseLate(r.late, &g_api, f.Hooks());   // the filter gives up whatever is left
                });
                t.join();
            }
            if (!WaitIdle()) ++bad;
            const bool back = f.core == P(*c), cl = c->closed.load();
            if (int(back) + int(tookIt) + int(cl) != 1) { ++bad; std::printf("     iteration %d: back %d taken %d closed %d (slow %d, bound %.0f)\n", i, back, tookIt, cl, c->slowMs, lim.timeoutMs); }
            inTime += back; taken += tookIt; closed += cl;
            delete c;
        }
        Check(bad == 0, std::format("stress, {} reloads: each instance once (in time {}, taken over {}, closed {})", kIter, inTime, taken, closed));
        Check(taken > 0 && closed > 0 && inTime > 0, "stress: all three endings occurred");
    }
    {   // 16. the adoption veto (the filter's rule, PushMpcReload.h Veto)
        rl::Veto v;
        const uint32_t g0 = v.Now();
        const uint32_t g1 = v.Bump();   // the timeout's own fallback
        Check(rl::Veto::KeepAtTimeout(g0, g1, false) && v.StillValid(g1), "veto: only the timeout's fallback: kept and adoptable");
        v.Bump();                        // interlaced verdict / another fallback after the timeout
        Check(!v.StillValid(g1), "veto: a fallback or an interlaced verdict after the timeout: not adopted");
        rl::Veto w; const uint32_t h0 = w.Now(); w.Bump(); /* interlace during the reload */ const uint32_t h1 = w.Bump();
        Check(!rl::Veto::KeepAtTimeout(h0, h1, false), "veto: a fallback during the reload (before the timeout): not kept");
        rl::Veto d; const uint32_t d0 = d.Now(); const uint32_t d1 = d.Bump();
        Check(!rl::Veto::KeepAtTimeout(d0, d1, true), "veto: a lost device: not kept");
    }

    {   // 17. the timeout passes while the idle quick graph still closes (live run, 200 ms bound: the close took 211 ms):
        //     the rebuild still runs after the close and its success is handed over (before: "returned -1 after 0 ms")
        Reset();
        Filter f;
        StubCore quick; quick.id = 21; quick.close = Mode::Block;   // released after Run timed out
        StubCore full; full.id = 22; full.reload = Mode::Fast;
        f.core = P(full);
        rl::Limits lim; lim.timeoutMs = 100;
        const rl::Result r = rl::Run(&g_api, f.coreLock, f.core, P(quick), f.Hooks(), lim);
        SetEvent(g_release);
        PushCore* got = nullptr;
        const auto t = rl::Clock::now();
        while (!got && rl::MsSince(t) < kHangMs) { got = rl::TakeLate(r.late, nullptr); if (!got) Sleep(10); }
        Check(r.how == rl::Outcome::TimedOut && got == P(full) && full.reloads == 1 && !full.closed.load() && quick.closed.load(),
              "timeout during the quick graph's close: the rebuild still runs and is handed over");
        Check(WaitIdle(), "timeout during the quick graph's close: nothing left running");
    }
    {
        // round 12b: the hosts' one reader of the route's measured work (PushMpcRouteCost.h; the filter and the mpv engine).
        auto a = pmSized<PushCoreStats>(); a.routeArmed = 1; a.testMsP50 = 0.35; a.repairMsP50 = 4.1; a.repairShare = 0.66f; a.composeMsP50 = 0.49; a.composeShare = 1.0f;
        a.composeLineMsP50 = 0.49;
        const pm::RouteCost r = pm::RouteCostFromStats(a, true);
        Check(r.lineInCompose && r.testMs == 0.35 && r.repairMs == 4.1 && r.composeMs == 0.49 && r.composeShare == 1.0f && std::fabs(pm::RouteMeanMs(r) - (0.35 + 4.1 * 0.66f + 0.49)) < 1e-6,
              "route cost reader: the route block, and line art measured in the compose (stage block)");
        PushCoreStats b = a; b.composeLineMsP50 = -1;   // not measured in the window (line art off, or shed)
        Check(!pm::RouteCostFromStats(b, true).lineInCompose && pm::RouteCostFromStats(b, true).composeMs == 0.49, "route cost reader: no line-art compose measured: the flag stays off");
        PushCoreStats d = a; d.routeArmed = 0;
        Check(pm::RouteMeanMs(pm::RouteCostFromStats(d, true)) == 0.0 && !pm::RouteCostFromStats(d, true).lineInCompose && pm::RouteMeanMs(pm::RouteCostFromStats(a, false)) == 0.0
              && !pm::RouteCostFromStats(a, false).lineInCompose,
              "route cost reader: disarmed or a failed call: nothing measured, no flag");
    }
    {
        // P492: the rung-2 reader (PushMpcRouteCost.h Rung2Available): VFG + fast model loaded
        auto a = pmSized<PushCoreStats>(); a.fgBackend = PUSHCORE_FG_VFG; a.vfgFastLoaded = 1;
        Check(pm::Rung2Available(a, true), "rung 2 reader: VFG with the fast model loaded: available");
        Check(!pm::Rung2Available(a, false), "rung 2 reader: a failed stats call: not available");
        PushCoreStats noFast = a; noFast.vfgFastLoaded = 0;
        Check(!pm::Rung2Available(noFast, true), "rung 2 reader: VFG without the fast model (VFG Low, declined, test switch off): not available");
        PushCoreStats vpl = a; vpl.fgBackend = PUSHCORE_FG_VPL;
        PushCoreStats pf = a; pf.fgBackend = PUSHCORE_FG_PUSHFLOW;
        Check(!pm::Rung2Available(vpl, true) && !pm::Rung2Available(pf, true), "rung 2 reader: VPL / PushFlow: not available (even with a stray flag)");
        Check(pm::LadderLevelSent(3, pm::Rung2Available(a, true)) == 3 && pm::LadderLevelSent(3, pm::Rung2Available(vpl, true)) == 0, "rung 2 map: VFG + fast model sends 3; VPL sends 0 (rung skipped)");
    }
    if (g_fail) std::printf("FAILED: %s\n", g_failed.c_str());
    std::printf("RESULT %s: %d of %d checks passed\n", g_fail ? "FAIL" : "PASS", g_checks - g_fail, g_checks);
    return g_fail ? 1 : 0;
}
