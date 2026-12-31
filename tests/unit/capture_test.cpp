// SPDX-License-Identifier: GPL-3.0-or-later
// capture_test: capture mode's shared parts on synthetic input, on any OS (no window system, no GPU).
//   - the converter (BT.709 round trip), fingerprints
//   - the timeline on a 24 fps player that a 60 Hz screen shows in a 3:2 cadence (plus jitter): the fitted rate, the delay
//   - the whole host path (timeline -> pacer -> the CPU engine) on a moving square: the square's steps per screen
//     refresh must be even with frame generation (and are uneven without it, the 3:2 judder), never backwards; a pause
//     and a resume start the line again without a morph across the gap
//   - what it tells the app and the status text of the plan that runs
//   - from one engine to the next while the film plays: nothing waits for a slow open, the running engine's pictures stay, none is shown twice or left out
//   - copy-protection detection, the lip-sync part of mpv.conf, the options
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "cap_core.h"
#include "cap_engines.h"
#include "cap_over.h"
#include "portable_engine.h"   // the calibration fact
#include "../../base/bounded_calls.h"
#include "../../platform/os/exit_first.h"   // who sends an engine away asks for the program's end (base/program_end.h)
#ifdef _WIN32
#include "../../platform/store/setting_seed.h"
#include "../support/grain_film.h"
#endif
#include "../../platform/store/ini.h"
#include "../row_table.h"
#include "../support/held_threads.h"
#include "../contract/logic_test.h"   // the one runner: one module per part, CHECK_MSG, the verdict line

using namespace pmc;

// a white square on a dark grey ground at x (BGRX)
static void Draw(std::vector<uint8_t>& px, int w, int h, double x)
{
    px.assign(size_t(w) * size_t(h) * 4, 0);
    for (size_t i = 0; i < px.size(); i += 4) { px[i] = px[i + 1] = px[i + 2] = 40; px[i + 3] = 255; }
    const int sq = h / 4, y0 = h / 2 - sq / 2;
    for (int y = y0; y < y0 + sq; ++y)
        for (int xx = 0; xx < sq; ++xx) {
            const double fx = x + xx;
            const int ix = int(std::floor(fx));
            const double fr = fx - ix;   // anti-aliased left/right edges so sub-pixel motion is visible
            for (int k = 0; k < 2; ++k) {
                const int X = ix + k;
                if (X < 0 || X >= w) continue;
                const double cov = k == 0 ? 1 - fr : fr;
                uint8_t* p = &px[(size_t(y) * size_t(w) + size_t(X)) * 4];
                const int v = std::min(255, int(p[0] + cov * (255 - 40) + 0.5));
                p[0] = p[1] = p[2] = uint8_t(std::max<int>(p[0], v));
            }
        }
}

// the square's centre from luma (columns above mid grey, weighted)
static double Centroid(const I420& f)
{
    double s = 0, sx = 0;
    const int y = f.h / 2;
    for (int x = 0; x < f.w; ++x) {
        const double v = std::max(0, f.y[size_t(y) * size_t(f.w) + size_t(x)] - 60);
        s += v; sx += v * x;
    }
    return s > 0 ? sx / s : -1;
}

LOGIC_MODULE(plan)
{
    const struct { const char* engine; double fps; int smoother; const char* says; double out; } rows[] = {
        { "gpu", 0, PM_SMOOTHER_AUTO, "GPU engine (Vulkan)", 60 }, { "cpu", 24, 2, "2x CPU engine", 48 }, { "nvl", 24, 4, "4x NVIDIA Video Effects", 60 }, { "ml", 24, PM_SMOOTHER_OFF, "machine-learning frame generation", 24 } };
    for (const auto& r : rows) {
        const pm::live::Facts f = PlanFacts(r.engine, 1280, 720, 0, 0, r.fps, r.smoother, 60);
        CHECK_MSG(f.engine == r.says && f.fps == r.fps && f.outFps == r.out && f.w == 1280 && f.outW == 0, "%s at %.0f fps, smoother %d: %s, %.0f fps", r.engine, r.fps, r.smoother, f.engine.c_str(), f.outFps);
    }
}

LOGIC_MODULE(convert)
{
    const int w = 64, h = 36;
    std::vector<uint8_t> px(size_t(w) * h * 4), back(px.size());
    std::mt19937 rng(1);
    // smooth colours (chroma is subsampled): a gradient per channel
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { uint8_t* p = &px[(size_t(y) * w + x) * 4]; p[0] = uint8_t(x * 4); p[1] = uint8_t(y * 7); p[2] = uint8_t(255 - x * 3); p[3] = 255; }
    I420 f;
    ToI420(px.data(), w * 4, w, h, PixFmt::BGRX, f, *pm::RowCrew::Of(3));
    FromI420(f, back.data(), w * 4, PixFmt::BGRX);
    int worst = 0;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs(int(px[(size_t(y) * w + x) * 4 + c]) - int(back[(size_t(y) * w + x) * 4 + c])));
    CHECK_MSG(worst <= 6, "BT.709 round trip: worst channel error %d", worst);
    // white and black at the range ends
    std::vector<uint8_t> wpx(size_t(w) * h * 4, 255);
    ToI420(wpx.data(), w * 4, w, h, PixFmt::RGBX, f, *pm::RowCrew::Of(1));
    CHECK_MSG(f.y[0] == 235 && f.u[0] == 128 && f.v[0] == 128, "white -> Y %d U %d V %d", f.y[0], f.u[0], f.v[0]);
    std::vector<uint8_t> bpx(size_t(w) * h * 4, 0);
    ToI420(bpx.data(), w * 4, w, h, PixFmt::RGBX, f, *pm::RowCrew::Of(1));
    CHECK_MSG(f.y[0] == 16, "black -> Y %d", f.y[0]);
    // the same picture whoever works at it, also while the crew's threads get no turn (a full PC): the captured picture waits for none of them
    for (const PixFmt fmt : { PixFmt::BGRX, PixFmt::XBGR10 }) {
        constexpr int W = 322, H = 241; std::vector<uint8_t> in(size_t(W) * H * 4); for (uint8_t& x : in) x = uint8_t(rng()); const auto made = [&](pm::RowCrew& crew) { I420 o; ToI420(in.data(), W * 4, W, H, fmt, o, crew); return o; };
        const I420 want = made(*pm::RowCrew::Of(1)); const auto same = [&](const I420& o) { return o.y == want.y && o.u == want.u && o.v == want.v; }; pm::RowCrew crew(4); CHECK(same(made(crew)) && same(made(*pm::RowCrew::Of(16))));
#ifdef PM_HELD_THREADS
        std::this_thread::sleep_for(std::chrono::milliseconds(300)); I420 got; size_t stood; bool late; { pm::test::HeldThreads none(5000); got = made(crew); late = none.late(); stood = none.stood(); }
        CHECK_MSG(same(got) && !late && stood >= 3, "%d bit: %zu threads stood still, the picture waited for them: %d", got.bits, stood, int(late));
#endif
    }
    // fingerprints
    std::vector<uint8_t> a, b;
    Draw(a, 640, 360, 100); Draw(b, 640, 360, 104);
    CHECK_MSG(Fingerprint(a.data(), 640 * 4, 640, 360) != Fingerprint(b.data(), 640 * 4, 640, 360), "a moved square changes the fingerprint");
    CHECK_MSG(Fingerprint(a.data(), 640 * 4, 640, 360) == Fingerprint(a.data(), 640 * 4, 640, 360), "the same frame has the same fingerprint");
    std::printf("convert: worst round-trip error %d\n", worst);
}

// the arrival times of a 24000/1001 fps player on a 60 Hz screen: each frame appears at the first refresh at or after
// its own time (a 3:2 cadence), plus up to `jitter` seconds of capture delay
static std::vector<double> Arrivals(int n, double t0, double jitter, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> j(0, jitter);
    const double fps = 24000.0 / 1001, hz = 60.0;
    std::vector<double> t;
    for (int i = 0; i < n; ++i) {
        const double own = t0 + i / fps;
        t.push_back(std::ceil(own * hz - 1e-9) / hz + j(rng));
    }
    return t;
}

LOGIC_MODULE(timeline)
{
    Timeline tl;
    const auto arr = Arrivals(120, 10.0, 0.002, 7);
    bool disc = false;
    uint64_t last = 0;
    for (size_t i = 0; i < arr.size(); ++i) {
        last = tl.Add(arr[i], disc);
        if (i == 0) CHECK_MSG(disc, "the first frame starts the line");
        else CHECK_MSG(!disc, "frame %zu: no restart", i);
    }
    CHECK_MSG(last == 119, "indices follow the frames (last %llu)", (unsigned long long)last);
    CHECK_MSG(std::fabs(tl.Interval() - 1001.0 / 24000) < 0.0005, "fitted interval %.5f s (want %.5f)", tl.Interval(), 1001.0 / 24000);
    CHECK_MSG(tl.Delay() < tl.Interval() + 0.025, "delay %.1f ms", tl.Delay() * 1000);
    // a missed frame: the index skips it
    Timeline t2;
    for (int i = 0; i < 30; ++i) { if (i == 20) continue; last = t2.Add(arr[size_t(i)], disc); }
    CHECK_MSG(last == 29, "a missed frame is skipped in the indices (last %llu)", (unsigned long long)last);
    // a pause: the line starts again
    const uint64_t r = t2.Add(arr[29] + 2.0, disc);
    CHECK_MSG(disc && r == 30, "a pause restarts the line (disc %d, idx %llu)", int(disc), (unsigned long long)r);
    std::printf("timeline: %.3f fps, delay %.1f ms, lateness %.1f ms\n", tl.Fps(), tl.Delay() * 1000, tl.Lateness() * 1000);
    // while grain is removed a frame waits for the one after the next: one interval more, whatever the fit; the shown position lies that much further back
    Timeline tg; tg.later = 1; Timeline tn;
    for (const double t : arr) { tg.Add(t, disc); tn.Add(t, disc); }
    CHECK_MSG(std::fabs(tg.Delay() - tn.Delay() - tn.Interval()) < 1e-9 && std::fabs(tn.Position(arr.back()) - tg.Position(arr.back()) - 1) < 1e-6, "one picture later: delay %.1f ms, was %.1f ms", tg.Delay() * 1000, tn.Delay() * 1000);
    // exact frame times (the player's own) that reach the engine up to 30 ms later (a 30 Hz capture loop reads them):
    // the delay covers the lag, so the newer frame of every pair is there when a refresh needs it
    Timeline t3;
    double maxLag = 0;
    for (int i = 0; i < 64; ++i) {
        const double t = 5.0 + i * (1001.0 / 24000), lag = 0.030 * ((i * 7) % 11) / 10.0;
        maxLag = std::max(maxLag, lag);
        t3.Add(t, disc, t + lag);
    }
    CHECK_MSG(t3.Delay() >= t3.Interval() + maxLag - 0.0005, "the delay %.1f ms covers the arrival lag (interval %.1f + lag %.1f ms)",
          t3.Delay() * 1000, t3.Interval() * 1000, maxLag * 1000);
    CHECK_MSG(std::fabs(t3.Interval() - 1001.0 / 24000) < 0.0002, "arrival lag leaves the fitted interval alone (%.5f s)", t3.Interval());
    // a start-up burst (three frames 20 ms apart, then 41.7 ms) must not lock the fit at twice the rate; drawings held on twos,
    // then threes, after ones must not restart the line
    Timeline t4, t5;
    int restarts = 0;
    for (int i = 0, f = 0; i < 120; f += i < 40 ? 1 : i < 80 ? 2 : 3, ++i) {
        t4.Add(i < 3 ? 0.020 * i : 0.040 + (i - 2) * (1001.0 / 24000), disc);
        t5.Add(f * (1001.0 / 24000), disc); restarts += disc && i > 0;
    }
    CHECK_MSG(std::fabs(t4.Fps() - 24000.0 / 1001) < 0.1, "a start-up burst does not lock the rate (%.2f fps)", t4.Fps());
    CHECK_MSG(restarts == 0, "drawings held on twos and threes keep the line (%d restarts)", restarts);
}

LOGIC_MODULE(choose)
{
    const std::vector<uint64_t> f = { 10, 11, 12 };
    Pick p = Choose(10.5, 0, f, {});
    CHECK_MSG(p.valid && p.a == 10 && p.b == 11 && std::fabs(p.t - 0.5f) < 1e-6, "mid pair");
    p = Choose(12.7, 0, f, {});
    CHECK_MSG(p.a == 12 && !p.generated(), "the newest frame is held");
    p = Choose(9.0, 0, f, {});
    CHECK_MSG(p.a == 10 && !p.generated(), "before the first: the first");
    p = Choose(11.3, 0, f, { 12 });
    CHECK_MSG(p.a == 11 && !p.generated(), "no pair across a restart");
    p = Choose(10.6, 4, f, {});
    CHECK_MSG(std::fabs(p.t - 0.5f) < 1e-6, "x4 grid: 0.6 -> 0.5 (got %.3f)", p.t);
    p = Choose(10.6, 1, f, {});
    CHECK_MSG(!p.generated() && p.a == 10, "off: the real frame of the moment");
    const std::vector<uint64_t> g = { 10, 12 };
    p = Choose(11.0, 0, g, {});
    CHECK_MSG(p.a == 10 && p.b == 12 && std::fabs(p.t - 0.5f) < 1e-6, "a gap: t over two indices");
}

struct RunResult { double meanStep = 0, sdStep = 0, minStep = 0; int frames = 0, generated = 0, backwards = 0, steps = -1; };

// the CPU engine's costs as fixed facts (no clock decides a row), at 480x180, 23.976 fps on 60 Hz: budget 1000 / fps x 0.6 = 25.0 ms.
// FITS: this PC's real calibration (CAP1, notes-cap1/result.md: me 2.6-2.9, gen 5.4-5.7 ms): every refresh 2.8 + 2 x 5.6 = 14.0 ms
// OVER: a forced probe (CAP1's shape at the 35.5 ms budget): every refresh 12 + 2 x 14 = 40 ms is over, x2 at 26 ms (+ 1 spare) fits
static const pmvs::portable::Calibration kFits{ 2.8, 5.6, 0, 1 }, kOver{ 12, 14, 0, 1 };

// the player (a 24 fps square at `speed` px per source frame, 3:2 on 60 Hz), capture, timeline, engine, 60 Hz screen;
// cal: the CPU engine's calibration fact (null: it calibrates itself)
static RunResult Simulate(logic_test::Counts& lt_counts_, int smoother, const std::string& engine, bool withPause, const pmvs::portable::Calibration* cal)
{
    const int w = 480, h = 180;
    const double speed = 4.0, fps = 24000.0 / 1001, hz = 60.0;
    auto arr = Arrivals(96, 100.0, 0.003, 3);
    std::vector<double> x(arr.size());
    for (size_t i = 0; i < arr.size(); ++i) x[i] = 10 + speed * double(i);
    if (withPause) for (size_t i = 48; i < arr.size(); ++i) arr[i] += 1.0;   // the player pauses for a second after frame 47
    EngineRequest req; req.w = w; req.h = h; req.srcFps = fps; req.displayHz = hz; req.smoother = smoother == 1 ? 1 : 0;
    req.calibration = cal;
    Keeping keeping;   // as the program asks it: the engine's plan, by the film's own rate
    std::string why;
    auto eng = OpenHostEngine(engine, req, why);
    RunResult rr;
    if (!eng) { CHECK_MSG(false, "engine %s: %s", engine.c_str(), why.c_str()); return rr; }
    std::printf("engine: %s\n", eng->Describe().c_str());
    CHECK_MSG(eng->Steps() == 0, "an engine that makes any phase: Steps %d", eng->Steps());
    keeping.Open("visuals", hz, smoother == 0, 0, [](const std::string& line) { std::printf("%s\n", line.c_str()); }, eng->Plan("visuals", -1), false); keeping.Rate(fps); rr.steps = keeping.Smoother(smoother);
    const int eff = rr.steps;
    HostPipeline pipe(std::move(eng));
    Timeline tl;
    size_t next = 0;
    std::vector<uint8_t> px;
    std::vector<double> pos;
    double lastC = -1;
    const double tEnd = arr.back() + 0.2;
    bool morphAcrossPause = false;
    for (double T = arr.front(); T < tEnd; T += 1.0 / hz) {
        while (next < arr.size() && arr[next] <= T) {
            Draw(px, w, h, x[next]);
            I420 f;
            ToI420(px.data(), w * 4, w, h, PixFmt::BGRX, f, *pm::RowCrew::Of(1));
            bool disc = false;
            const uint64_t idx = tl.Add(arr[next], disc);
            pipe.Add(idx, disc, std::move(f));
            ++next;
        }
        const double p = tl.Position(T);
        const Pick pk = Choose(p, eff, pipe.Frames(), pipe.Discontinuities());
        if (!pk.valid) continue;
        if (withPause && pk.generated() && pk.a < 48 && pk.b >= 48) morphAcrossPause = true;
        std::string err;
        const I420* pic = pipe.Get(pk, err);
        CHECK_MSG(pic, "frame: %s", err.c_str());
        if (!pic) break;
        const double c = Centroid(*pic);
        if (lastC >= 0 && c < lastC - 0.5) ++rr.backwards;
        lastC = c;
        if (withPause ? T < arr[47] : T < arr.back() - 0.1) pos.push_back(c);
        ++rr.frames;
        if (pk.generated()) ++rr.generated;
    }
    CHECK_MSG(!morphAcrossPause, "no generated frame across a pause");
    // steps between screen refreshes in steady motion (skip the start)
    std::vector<double> st;
    for (size_t i = 12; i + 1 < pos.size(); ++i) st.push_back(pos[i + 1] - pos[i]);
    if (st.empty()) return rr;
    double m = 0; for (double s : st) m += s; m /= double(st.size());
    double v = 0; for (double s : st) v += (s - m) * (s - m); v /= double(st.size());
    rr.meanStep = m; rr.sdStep = std::sqrt(v); rr.minStep = *std::min_element(st.begin(), st.end());
    return rr;
}

#ifdef _WIN32
// a film with grain through the pipeline, in front of the processor's engine and of a stand-in for each kind of engine there is, the setting read out of the store: once the meter has read it, what is
// shown and what the engine is handed is nearer to the clean film. Off: nothing waits, and the engine is handed what was captured
struct Kind { const char* name; int steps; bool enhances; pm::grain::Finished is = kAsCaptured; };
struct StandIn final : HostEngine {
    Kind kind; std::shared_ptr<int> pushes; I420 last; StandIn(const Kind& k, std::shared_ptr<int> n) : kind(k), pushes(std::move(n)) {}
    std::string Describe() const override { return kind.name; } int Steps() const override { return kind.steps; } bool EnhancesReal() const override { return kind.enhances; } pm::grain::Finished Finished() const override { return kind.is; }
    bool Push(const I420& f, bool, std::string&) override { ++*pushes; last = f; return true; }
    bool Render(float, I420& out, std::string&) override { return RenderReal(out, unused); }   // shows what it was handed
    bool RenderReal(I420& out, std::string&) override
    {
        if (!kind.is.w) { out = last; return true; }
        out.Resize(kind.is.w, kind.is.h); for (int y = 0; y < out.h; ++y) for (int x = 0; x < out.w; ++x) out.y[size_t(y) * out.w + size_t(x)] = last.y[size_t(y * last.h / out.h) * last.w + size_t(x * last.w / out.w)]; return true;
    }
    std::string unused;
};
LOGIC_MODULE(grain)
{
    constexpr int W = grain_film::kW, H = grain_film::kH, kWant = 25, kFilm = 600; EngineRequest req; req.w = W; req.h = H; req.srcFps = 1; req.displayHz = 60; req.smoother = PM_SMOOTHER_OFF; std::string why;   // one picture a second: any machine has the time
    std::mt19937 rng(3); std::normal_distribution<double> noise(0, grain_film::kGrain); std::vector<I420> grainy(grain_film::kDrawn);
    for (int i = 0; i < grain_film::kDrawn; ++i) { I420& p = grainy[size_t(i)]; p.Resize(W, H); std::fill(p.u.begin(), p.u.end(), uint8_t(100 + i)); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) p.y[size_t(y) * W + size_t(x)] = uint8_t(grain_film::Luma(i, x, y) + noise(rng) + 0.5); }
    const auto apart = [](const I420& p, int drawn) { double e = 0; for (int y = 0; y < p.h; ++y) for (int x = 0; x < p.w; ++x) { const double d = p.y[size_t(y) * p.w + size_t(x)] - grain_film::Luma(drawn, x * W / p.w, y * H / p.h); e += d * d; } return e / (double(p.w) * p.h); };
    const Kind kinds[] = { { "the processor's", 0, false }, { "any phase", 0, false }, { "two steps", 2, false }, { "the film's own pictures too", 2, true }, { "it enlarges", 2, true, { 2 * W, 2 * H, pm::grain::ShownAs::Films() } }, { "HDR made of it", 2, true, { W, H, pm::grain::ShownAs::Hdr(0) } } };
    struct Lane { const Kind& kind; std::unique_ptr<HostPipeline> pipe; std::shared_ptr<int> pushes = std::make_shared<int>(0); std::string line; int cleaned = 0, nearer = 0, other = 0, same = 0, came = 0; double is = 0, was = 0; };
    for (const auto& [on, back] : { std::pair{ true, false }, std::pair{ false, false }, std::pair{ true, true } }) {   // back: as far from the clean film as it came, and each picture the same however often it is shown
        CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRestore, back ? L"On" : L"Off")); CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, on ? L"On" : L"Off"));
        std::vector<Lane> lanes; std::vector<std::string> said;
        for (const Kind& k : kinds) {
            Lane l{ k }; auto eng = &k == kinds ? OpenHostEngine("cpu", req, why) : Bounded(k.name, std::make_unique<StandIn>(k, l.pushes), 1); CHECK_MSG(eng != nullptr, "%s", why.c_str()); if (!eng) return;
            l.pipe = std::make_unique<HostPipeline>(std::move(eng), req, [&said](const std::string& s) { said.push_back(s); }); l.line = l.pipe->GrainLine();
            CHECK_MSG(l.pipe->Later() == int(on) && l.line.rfind(on ? "grain removal: on, strength 0.50, on the processor" : "grain removal: off", 0) == 0 && (!back || l.line.ends_with(k.is.light.film() ? ", as much grain put back" : ", not put back, the picture is shown as HDR")), "%s: %s", k.name, l.line.c_str());
            lanes.push_back(std::move(l));
        }
        const auto over = [&] { return std::all_of(lanes.begin(), lanes.end(), [&](const Lane& l) { return l.cleaned >= kWant; }); }; const int film = on ? kFilm : 5; int i = 0;
        for (; i < film && !over(); ++i) {
            for (Lane& l : lanes) l.pipe->Add(uint64_t(i), i == 0, I420(grainy[grain_film::At(i)]));
            std::this_thread::sleep_for(std::chrono::milliseconds(on ? grain_film::Pause(i, std::all_of(lanes.begin(), lanes.end(), [](const Lane& l) { return l.cleaned > 0; })) : 0));
            for (Lane& l : lanes) {
                const int at = i - l.pipe->Later(), drawn = int(grain_film::At(at < 0 ? 0 : at)); if (at < 1 || l.cleaned >= kWant) continue;
                Pick p; p.valid = true; p.a = p.b = uint64_t(at); if (&l != &lanes[0] && !l.kind.enhances) p.a = uint64_t(at) - 1, p.t = 0.5f;   // a stand-in's: what the engine was handed for the newer one
                const I420* pic = l.pipe->Get(p, why); if (!pic) { ++l.other; continue; } const I420& came = grainy[size_t(drawn)]; ++l.came;
                if (!l.kind.is.w) { l.other += pic->u != came.u; if (pic->y == came.y) continue; } else if (!on || l.pipe->Cleaned() == 0) continue;
                ++l.cleaned; const double e = apart(*pic, drawn), e0 = apart(came, drawn); l.nearer += e < 0.6 * e0; l.is += e; l.was += e0; const auto once = pic->y; l.same += l.pipe->Get(p, why)->y == once;
            }
        }
        for (Lane& l : lanes) {
            const bool lays = back && l.kind.is.light.film(); const double is = l.is / std::max(l.cleaned, 1), was = l.was / std::max(l.cleaned, 1);
            std::printf("capture, a film with grain, %s, removal %s%s: %d pictures cleaned, %d nearer, error %.3f of %.3f\n", l.kind.name, on ? "on" : "off", back ? ", put back" : "", l.cleaned, l.nearer, is, was);
            CHECK_MSG(!l.other && l.same == l.cleaned && (on ? l.cleaned >= kWant && l.pipe->Cleaned() >= uint64_t(l.cleaned) : !l.cleaned && !l.pipe->Cleaned() && l.came == film - 1) && (lays ? is > 0.72 * was && is < 1.32 * was : l.cleaned == l.nearer),
                      "%s, removal %d, back %d: %d cleaned, %d nearer, %d the same twice, %d missing or of another colour, %d of %d shown, error %.3f of %.3f", l.kind.name, on, back, l.cleaned, l.nearer, l.same, l.other, l.came, film - 1, is, was);
            if (&l != &lanes[0]) CHECK_MSG(*l.pushes == l.came + !l.kind.enhances || l.cleaned >= kWant, "%s: %d pushes for %d pictures", l.kind.name, *l.pushes, l.came);
        }
        for (const Lane& l : lanes) if (back) {   // its engine stands: the captured pictures go on from here, and what is said of their grain is true of them
            l.pipe->StandIn(); Pick p; p.valid = true; p.a = p.b = l.pipe->Frames().front(); const I420* const pic = l.pipe->Get(p, why); const std::string line = l.pipe->GrainLine();
            CHECK_MSG(pic && pic->w == W && pic->h == H && line.ends_with(l.kind.is.light.film() ? ", as much grain put back" : ", not put back, the engine that showed it as HDR does not answer"), "%s, the captured pictures in its place: %dx%d, %s", l.kind.name, pic ? pic->w : 0, pic ? pic->h : 0, line.c_str());
        }
        if (!on || back) continue;
        HostPipeline& one = *lanes[0].pipe; const auto more = [&] { one.Add(uint64_t(i), false, I420(grainy[grain_film::At(i)])); ++i; return one.GrainLine(); }; said.clear();   // the film's rate, once it is seen
        one.Rate(1e6); const std::string off = more(); one.Rate(1); const std::string again = more();
        CHECK_MSG(off.rfind("grain removal: off, too slow here: ", 0) == 0 && again.rfind("grain removal: on", 0) == 0 && said.size() == 2 && one.Later() == 1, "a rate that leaves no time: %s; then %s; %zu lines", off.c_str(), again.c_str(), said.size());
    }
}
#endif

LOGIC_MODULE(pipeline)
{
    const double want = 4.0 * (24000.0 / 1001) / 60.0;   // px per refresh
    const RunResult on = Simulate(lt_counts_, 0, "cpu", false, &kFits);
    const RunResult over = Simulate(lt_counts_, 0, "cpu", false, &kOver);
    const RunResult off = Simulate(lt_counts_, 1, "cpu", false, nullptr);   // the product's own calibration: off decides nothing from it
    std::printf("pipeline (cpu, Auto): %d refreshes, %d generated, step %.2f px (want %.2f), sd %.2f, min %.2f, backwards %d\n",
                on.frames, on.generated, on.meanStep, want, on.sdStep, on.minStep, on.backwards);
    std::printf("pipeline (cpu, off):  %d refreshes, %d generated, step %.2f px, sd %.2f, min %.2f (the 3:2 judder)\n",
                off.frames, off.generated, off.meanStep, off.sdStep, off.minStep);
    std::printf("pipeline (cpu, Auto, over budget): %d refreshes, %d generated, sd %.2f, min %.2f\n", over.frames, over.generated, over.sdStep, over.minStep);
    CHECK_MSG(on.steps == 0, "fits: every refresh its own frame (Steps %d)", on.steps);
    CHECK_MSG(over.steps == 2, "over budget: x2 (Steps %d)", over.steps);
    CHECK_MSG(std::fabs(on.meanStep - want) < 0.25, "mean step %.2f px, want %.2f", on.meanStep, want);
    CHECK_MSG(on.sdStep < 0.25 * want, "even motion with frame generation: sd %.2f px of %.2f", on.sdStep, want);
    CHECK_MSG(on.backwards == 0, "never backwards (%d)", on.backwards);
    CHECK_MSG(on.generated > on.frames / 3, "most refreshes generated (%d of %d)", on.generated, on.frames);
    CHECK_MSG(off.sdStep > 2 * on.sdStep, "without frame generation the steps are uneven (sd %.2f vs %.2f)", off.sdStep, on.sdStep);
    CHECK_MSG(off.generated == 0, "off: no generated frames");
    const RunResult pz = Simulate(lt_counts_, 0, "cpu", true, &kFits);
    std::printf("pipeline (cpu, pause): %d refreshes, %d generated, backwards %d\n", pz.frames, pz.generated, pz.backwards);
    CHECK_MSG(pz.backwards == 0, "pause: never backwards (%d)", pz.backwards);
    // the processor's engine is planned for the film that plays, at any rate, and what is not known of it adds nothing: its count is that of the plan of every player on that engine's facts
    {
        int plans = 0, apart = 0, fast = 0, over = 0; const pmvs::portable::Calibration kSlow{ 3, 9, 0, 1 };
        for (const auto* cal : { &kFits, &kOver, &kSlow }) for (const double fps : { 23.976, 25.0, 30.0, 50.0, 60.0 }) for (const double hz : { 60.0, 120.0, 143.86 }) for (const int vrr : { -1, 1 }) {
            EngineRequest q; q.w = 480; q.h = 180; q.calibration = cal; std::string e; const auto eng = OpenHostEngine("cpu", q, e); if (!eng) { CHECK_MSG(false, "%s", e.c_str()); return; }
            pm::PortableFacts f = pm::PortableFactsFor(true, PM_SMOOTHER_AUTO, fps, hz, q.h, -1, false, -1, pm::PortableCosts{ cal->meMs, cal->genMs }, [vrr](int) { return vrr; }); f.anyPhasePerRefresh = true; const auto p = pm::DecidePortable({ f, "visuals", pm::kRouteCapture });
            Keeping k, was; for (Keeping* x : { &k, &was }) x->Open("visuals", hz, true, 0, {}, eng->Plan("visuals", vrr), false); was.Rate(24); k.Rate(fps); const int at24 = was.Smoother(0);
            const int full = std::max(1, int(hz / fps + 0.5)), want = p.mode == pm::PortablePlan::EveryRefresh ? PM_SMOOTHER_AUTO : std::min(p.k, full) <= 1 ? PM_SMOOTHER_OFF : std::min(p.k, full), is = k.Smoother(0);
            // what it makes of each picture of the film fits the time the plan has for it, whatever the count is called. Every refresh its own: one of them shows the film's own picture (decide.h)
            const double made = is == PM_SMOOTHER_OFF ? 0 : is == PM_SMOOTHER_AUTO ? std::ceil(hz / fps) - 1 : is - 1, ms = made > 0 ? cal->meMs + made * cal->genMs : 0; over += ms > p.budgetMs + 0.01;
            ++plans; apart += is != want; fast += is != at24;
            if (vrr < 0) std::printf("processor, %g + %g ms, %g pictures a second on %g Hz: planned for 24 before %d, now %d (0: every refresh its own, 1: none added)\n", cal->meMs, cal->genMs, fps, hz, at24, is);
        }
        CHECK_MSG(!apart && fast, "the processor's engine against the plan of every player: %d of %d differ; %d are not the plan for 24", apart, plans, fast);
        CHECK_MSG(!over, "the processor's engine: %d of %d plans take more than their time", over, plans);
        Keeping none; none.Open("visuals", 120, true, 0, {}, PlanAsk(pm::PortableCosts::Unknown(), 1080, -1, "visuals", false), true); none.Rate(24); CHECK_MSG(none.Smoother(0) == PM_SMOOTHER_OFF, "a processor nobody has measured: %d", none.Smoother(0));
    }
    {   // the same film through one engine as it is and through the bound: every picture byte for byte
        struct Plain final : HostEngine {
            pmvs::portable::Engine e; bool Open(std::string& why) { pmvs::portable::Config c; c.width = 160; c.height = 90; c.bits = 8; c.threads = 2; return e.Configure(c, why); }
            std::string Describe() const override { return "the processor's"; } pm::grain::Finished Finished() const override { return kAsCaptured; }
            bool Push(const I420& f, bool contiguous, std::string& why) override { pmvs::portable::YuvView v; v.width = f.w; v.height = f.h; v.bits = 8; v.data[0] = f.y.data(); v.data[1] = f.u.data(); v.data[2] = f.v.data(); v.stride[0] = f.w; v.stride[1] = v.stride[2] = f.cw(); return e.Push(v, contiguous, why); }
            bool Render(float t, I420& o, std::string&) override { o.Resize(160, 90, 8); pmvs::portable::YuvOut y; y.data[0] = o.y.data(); y.data[1] = o.u.data(); y.data[2] = o.v.data(); y.stride[0] = o.w; y.stride[1] = y.stride[2] = o.cw(); e.Generate(t, y); return true; }
        };
        const auto film = [&](bool bound) {
            std::string why, all; auto e = std::make_unique<Plain>(); if (!e->Open(why)) return why; std::unique_ptr<HostEngine> own = std::move(e); HostPipeline hp(bound ? Bounded("bytes", std::move(own), 24) : std::move(own));
            for (uint64_t i = 0; i < 8; ++i) {
                std::vector<uint8_t> px; Draw(px, 160, 90, 20.0 + 6 * double(i)); I420 pic; ToI420(px.data(), 160 * 4, 160, 90, PixFmt::BGRX, pic, *pm::RowCrew::Of(1)); hp.Add(i, i == 0, std::move(pic));
                for (const float t : { 0.f, 0.25f, 0.5f, 0.75f }) { Pick p; p.valid = true; p.a = i ? i - 1 : 0; p.b = i; p.t = i ? t : 0.f; if (const I420* const o = hp.Get(p, why)) { all.append(o->y.begin(), o->y.end()); all.append(o->u.begin(), o->u.end()); all.append(o->v.begin(), o->v.end()); } else all += "none: " + why; }
            }
            return all + std::to_string(hp.Generated());
        };
        const std::string raw = film(false), bound = film(true); CHECK_MSG(raw.size() == size_t(160 * 90 * 3 / 2) * 32 + 2 && raw == bound, "the same film with a bound on every call: %zu bytes against %zu, equal %d", bound.size(), raw.size(), int(raw == bound));
    }
    for (const int at : { 2, 3 }) {   // an engine that stands in a call (a driver that hangs), a push or a made picture: the pipeline says so in time and shows the captured picture, then and from there on, and the pictures stay with that call until it is back
        struct Of { std::mutex lock; std::condition_variable on; bool holds = false, gone = false, saw = false; int calls = 0; };
        struct Standing final : HostEngine {
            std::shared_ptr<Of> of; int at; Standing(std::shared_ptr<Of> o, int a) : of(std::move(o)), at(a) {}
            pm::grain::Finished Finished() const override { return kAsCaptured; }
            ~Standing() override { const std::lock_guard<std::mutex> lk(of->lock); of->gone = true; of->on.notify_all(); }
            bool Stand() { std::unique_lock<std::mutex> lk(of->lock); if (++of->calls != at) return false; of->holds = true; of->on.wait(lk, [&] { return !of->holds; }); return true; }
            std::string Describe() const override { return "one that stands"; }
            bool Push(const I420& f, bool, std::string&) override { if (Stand()) of->saw = f.w == 64 && f.y.size() == 64 * 36 && f.y[7] == 41; return true; }   // the picture as it was
            bool Render(float, I420& out, std::string&) override { const bool late = Stand(); out.Resize(64, 36, 8); std::fill(out.y.begin(), out.y.end(), uint8_t(late ? 255 : 90)); if (late) of->saw = true; return true; }
        };
        const auto of = std::make_shared<Of>(); constexpr double kMost = 700; std::string err; double took = 0; bool came = false;
        {
            HostPipeline hp(Bounded("standing", std::make_unique<Standing>(of, at), 24, kMost));
            for (uint64_t i = 0; i < 2; ++i) { I420 p; p.Resize(64, 36, 8); std::fill(p.y.begin(), p.y.end(), uint8_t(40 + i)); hp.Add(i, i == 0, std::move(p)); }
            Pick p; p.valid = true; p.a = 0; p.b = 1; p.t = 0.5f; const auto captured = [&] { const I420* const x = hp.Get(p, err); return x && x->y[0] == 40; }; const double from = pm::MonoMs(); came = captured() && hp.Engine()->Stands(); took = pm::MonoMs() - from; const double again = pm::MonoMs(); came = came && captured() && pm::MonoMs() - again < kMost;
        }   // the pipeline and its pictures are gone
        const double closed = pm::MonoMs(); const bool away = pm::EnginesAway::Is("standing"); std::string why; EngineRequest q; q.w = 64; q.h = 36;
        { std::unique_lock<std::mutex> lk(of->lock); CHECK_MSG(of->holds && !of->gone, "stands in call %d: holds %d, gone %d", at, of->holds, of->gone); of->holds = false; of->on.notify_all(); of->on.wait_for(lk, std::chrono::seconds(20), [&] { return of->gone; }); }
        for (int i = 0; i < 2000 && pm::EnginesAway::Is("standing"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK_MSG(came && took >= kMost - 60 && took < 10 * kMost && err.rfind("the engine stands (", 0) == 0 && away && of->gone && of->saw && !pm::EnginesAway::Is("standing"),
                  "stands in call %d: the captured picture %d after %.0f ms, '%s', away %d, back %d, its picture as it was %d (%.0f)", at, came, took, err.c_str(), away, of->gone, of->saw, pm::MonoMs() - closed);
    }
    {   // the engine before it is late with its end: the next one waits for that and opens; while a call of it stands it does not
        constexpr int kLate = 500; EngineRequest q; q.w = 64; q.h = 36; q.smoother = PM_SMOOTHER_OFF; std::string why, no; pm::EnginesAway::Goes("cpu"); const bool refused = !OpenHostEngine("cpu", q, no); pm::EnginesAway::Back("cpu");
        pm::EnginesAway::Goes("cpu", pm::EnginesAway::Out::End); std::thread over([] { std::this_thread::sleep_for(std::chrono::milliseconds(int(kLate))); pm::EnginesAway::Back("cpu", pm::EnginesAway::Out::End); }); const double from = pm::MonoMs(); const auto eng = OpenHostEngine("cpu", q, why); const double took = pm::MonoMs() - from; over.join();
        CHECK_MSG(refused && no == "a call of it has not come back yet" && eng && took >= kLate - 60, "behind an end that is late: refused while a call stands %d ('%s'), opened %d after %.0f ms (%s)", int(refused), no.c_str(), int(eng != nullptr), took, why.c_str());
    }
    // F35: with Smoother Off the plan reads no costs, so the engine calibrates nothing (the one cost store stays without this size)
    EngineRequest so; so.w = 64; so.h = 36; so.smoother = PM_SMOOTHER_OFF;
    std::string sw;
    const bool opened = OpenHostEngine("cpu", so, sw) != nullptr;
    const size_t sized = pmvs::portable::Costs().Count([](const pm::measure::EngineKey& k) { return k.at.inW == 64 && k.at.inH == 36; });
    CHECK_MSG(opened && sized == 0, "capture CPU engine, Smoother Off: no calibration (opened %d, seeded %zu)", int(opened), sized);
}

// Does the engine keep up with the screen (Keeping)? A film at 24 a second on 120 Hz, a picture made in so many ms: too slow, fewer phases are made until it fits; a jump in the film
// brings them back; the user's own count stays, and so does an engine that is quick enough
LOGIC_MODULE(keeping)
{
    int plans = 0, apart = 0, close = 0;   // its count is that of the plan of every player, whatever the PC, the film and the screen; close: a count of as many as the screen has refreshes for, which is not every refresh its own picture
    for (const char* preset : { "visuals", "smoothness" }) for (const int h : { 480, 1080, 2160 }) for (const double pair : { 0.5, 3.0, 6.0, 12.0 }) for (const double gen : { 0.5, 4.0, 8.0, 14.0 }) for (const double fps : { 23.976, 30.0, 48.0, 60.0 }) for (const double hz : { 60.0, 100.0, 120.0, 239.76 }) for (const int vrr : { -1, 1 }) {
        pm::PortableFacts f = pm::PortableFactsFor(true, PM_SMOOTHER_AUTO, fps, hz, h, -1, true, -1, pm::PortableCosts{ pair, gen }, [vrr](int) { return vrr; }); f.anyPhasePerRefresh = true; const auto p = pm::DecidePortable({ f, preset, pm::kRouteCapture });
        Keeping k; k.Open(preset, hz, true, 100, {}, PlanAsk({ pair, gen }, h, vrr, preset)); k.Rate(fps); const int full = std::max(1, int(hz / fps + 0.5)), takes = std::min(p.k, full), want = p.mode == pm::PortablePlan::EveryRefresh ? PM_SMOOTHER_AUTO : takes <= 1 ? PM_SMOOTHER_OFF : takes; ++plans; close += p.mode != pm::PortablePlan::EveryRefresh && p.k >= full; apart += k.Smoother(0) != want;
    }
    CHECK_MSG(!apart && close, "Capture's count against the plan of every player: %d of %d differ, %d of them close", apart, plans, close);
    for (const bool gpu : { true, false }) {   // into a file: a card makes every picture, whatever it takes; the processor's plan counts there too
        Keeping k; k.Open("visuals", 120, true, 100, {}, PlanAsk({ 12, 14 }, 1080, -1, "visuals", gpu), false); k.Rate(24); const int file = k.Smoother(0);
        CHECK_MSG(gpu ? file == PM_SMOOTHER_AUTO : file == 2, "into a file, %s: %d", gpu ? "a card" : "the processor", file);
    }
    const struct { const char* id; double madeMs; int asked; bool late; } rows[] = { { "in time", 4, 0, false }, { "too slow", 15, 0, true }, { "too slow, the user's own count", 15, 5, false } };
    // what this PC measured of the engine is a plan from the first picture on: fewer where not every refresh fits, and nothing given up later; a first estimate, or costs that fit, change nothing
    for (const auto& c : { std::pair<const char*, pm::PortableCosts>{ "measured, slow", { 5, 15 } }, { "measured, quick", { 1, 2 } }, { "a first estimate", { 5, 15, true, 1.5 } }, { "measured, slow, for a film of 60", { 5, 15 } } }) {
        const bool fast = std::string(c.first).ends_with("60"); std::string said; Keeping k; k.Open("visuals", 120, true, 100, [&](const std::string& s) { said = s; }, PlanAsk(c.second, 1080, -1, "visuals")); k.Rate(24); k.Rate(24.1); const int at24 = k.Smoother(0); if (fast) k.Rate(60);
        const int now = k.Smoother(0), own = k.Smoother(5); const bool slow = !c.second.guess && c.second.genMs > 10;
        CHECK_MSG((slow ? at24 >= 2 && at24 < 5 && !said.empty() : at24 == 0 && said.empty()) && now == (fast ? 1 : at24) && own == 5, "%s: %d phases a picture (0: every refresh), at 60 %d, the user's own %d; %s", c.first, at24, now, own, said.c_str());
    }
    for (const auto& w : rows) {
        const double hz = 120, fps = 24; double t = 100; Keeping k; std::string said; k.Open("visuals", hz, w.asked == 0, t, [&](const std::string& s) { said = s; }); k.Rate(fps);
        const auto phases = [&](double seconds) {   // how many different pictures a source picture shows
            int shown = 0; const double from = t;
            while (t - from < seconds) {
                const double pos = (t - 100) * fps, asked = t; std::vector<uint64_t> f; for (uint64_t i = pos < 2 ? 0 : uint64_t(pos) - 2; i < uint64_t(pos) + 3; ++i) f.push_back(i);
                const Pick p = Choose(pos, k.Smoother(w.asked), f, {}); if (k.Same(p)) { t += 1 / hz; continue; }
                const double work = p.generated() ? w.madeMs / 1000 : 0; t = asked + std::max(1 / hz, work); k.Shown(p, pos, asked, asked + work, work); ++shown;
            }
            return shown / (seconds * fps);
        };
        const double open = phases(1), end = (phases(20), phases(3)); k.Restarted(t); const double back = phases(1);
        std::printf("keeping, %s: %.1f pictures for each of the film's, then %.1f, after a jump %.1f (%s)\n", w.id, open, end, back, said.c_str());
        CHECK_MSG(w.late ? k.Smoother(0) == 0 && end < open - 0.5 && back > end + 0.3 : std::abs(end - open) < 0.2 && (w.asked || said.empty()), "%s: %.1f, then %.1f, back %.1f", w.id, open, end, back);
    }
}

// From one engine to the next (cap_over.h), each open as slow as the test wants it: a film of flat pictures, each as bright as its number, 24 a second on 60 Hz
namespace {
struct Engine {
    std::unique_ptr<HostPipeline> host; std::string name; Ask ask; bool captured = false; std::shared_ptr<int> alive; bool less = false, blind = false;
    static Engine Captured(const Ask& a) { return { CapturedPictures(), "none", a, true, {} }; }
    explicit operator bool() const { return host != nullptr; }
    std::vector<uint64_t> Frames() const { return host ? host->Frames() : std::vector<uint64_t>{}; }
    static inline int looks = 0;   // how often one that makes pictures was asked: what it borrowed goes back then
    static inline std::atomic<bool> back = false; bool Stands() const { return !captured && host && host->Engine()->Stands(); } static bool Back(const std::string&) { return back; }
    void StandIn() { host->StandIn(); name = "none"; captured = true; }
    bool Idle() { looks += !captured; return captured || alive.use_count() <= 1; }   // nobody else holds it: the screen (Show::shown), or somebody who never lets go
    pm::live::Facts Facts(double fps, double hz, int smoother) const { return PlanFacts(name, ask.w, ask.h, ask.w, ask.h, fps, smoother, hz); }
};
struct Blend final : HostEngine {   // what an engine makes of two flat pictures; plus: its mark on the colour
    I420 a, b; int plus = 0; bool stuck = false;
    bool Stands() const override { return stuck; }
    std::string Describe() const override { return "blend"; } pm::grain::Finished Finished() const override { return kAsCaptured; }
    bool Push(const I420& f, bool, std::string&) override { a = std::move(b); b = f; return true; }
    bool Render(float t, I420& o, std::string&) override { if (stuck) return false; o = b; std::fill(o.y.begin(), o.y.end(), uint8_t(std::lround(a.y[0] * (1 - t) + b.y[0] * t))); std::fill(o.u.begin(), o.u.end(), uint8_t(128 + plus)); return true; }
};
struct Show {   // the loop of cap_main in small: a picture every 1/24 s, a refresh every 1/60
    std::atomic<bool> go{ false }, sticks{ false }, hangs{ false }; std::atomic<int> hanging{ 0 }, opens{ 0 }, closed{ 0 }, failed{ 0 }; std::string next = "one"; bool works = true, falls = false; double t = 100; int w = 32; bool tight = false, unread = false, onlyBeside = false, stands = false; double start = 100; Ask more; uint64_t n = 0; Timeline tl; std::string why; bool on = true;   // more: of the wish, beside the size and the settings; stands: the film is paused; falls: as under auto, where the engine whose call is away is refused the next one opens
    std::shared_ptr<int> shown[2], held; int cur = 0; bool gives = true;   // shown: the engines of the last two pictures, which the screen holds until it is asked for the next but one; gives: it lets go where nothing is shown (Screen::Rest)
    int waited = 0, back = 0, off = 0, none = 0, wrongSize = 0, made = 0, asCame = 0, took = 0; double last = -1;
    ChangeOver<Engine> over;
    explicit Show(bool file = false) : over([this](const Ask& a, std::string& no) {
        ++opens; const std::string name = a.smoother == kOther ? "other" : falls && !Engine::back ? "the next" : next; const bool beside = opens - 1 - failed > closed, works_ = works && a.smoother != kNone && !(onlyBeside && !beside);   // beside: another one is open; tight: then there is no room to add pictures
        while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (hangs.exchange(false)) { ++hanging; while (sticks) std::this_thread::sleep_for(std::chrono::milliseconds(1)); --hanging; }   // an open that does not answer
        if (!works_) { ++failed; no = "it cannot"; return Engine{}; }
        auto e = std::make_unique<Blend>(); e->plus = int(name.size()); return Engine{ std::make_unique<HostPipeline>(std::move(e)), name, a, false, std::shared_ptr<int>(new int(0), [this](int* x) { if (*x && sticks) { ++hanging; while (sticks) std::this_thread::sleep_for(std::chrono::milliseconds(1)); --hanging; } delete x; ++closed; }), tight && beside };
    }, file) {}
    ~Show() { go = true; sticks = false; shown[0] = shown[1] = held = nullptr; over.End(); }
    static constexpr int kOther = 90, kNone = 91;   // a wish that another engine answers, and one that none does
    Ask ask(int settings = 0) const { Ask a = more; a.w = w; a.h = 32; a.settings = settings; return a; }
    void play(double seconds)
    {
        for (const double end = t + seconds; t < end; t += 1 / 60.0) {
            const auto from = std::chrono::steady_clock::now();
            if (stands) start += 1 / 60.0;
            if (!stands && t >= start + double(n) / 24) {
                over.Picture(ask(over.Asked().settings), t); on = over.Step(t, why) && on; bool disc = false; const uint64_t idx = tl.Add(start + double(n) / 24, disc);
                for (Engine* e : { &over.Runs(), over.Next() }) if (e && *e && e->ask.Takes(over.Asked())) { if (e->captured && unread) { e->blind = true; continue; } e->blind = false; I420 p; p.Resize(w, 32); std::fill(p.y.begin(), p.y.end(), uint8_t(20 + idx)); e->host->Add(idx, disc, std::move(p)); }
                ++n;
            }
            on = over.Step(t, why) && on;
            const double pos = tl.Position(t); const bool ran(over.Runs()), over_ = over.TakesOver(ran ? pos : 0); Engine& e = over.Runs(); took += over_; off += over_ && ran && !e.blind && double(e.Frames().front()) > pos;
            waited += std::chrono::steady_clock::now() - from > std::chrono::milliseconds(500);
            if (!e) { ++none; continue; }
            if (e.blind) { ++none; if (gives) shown[0] = shown[1] = nullptr; continue; }
            shown[cur ^= 1] = e.alive;
            const Pick k = Choose(pos, e.captured ? PM_SMOOTHER_OFF : PM_SMOOTHER_AUTO, e.Frames(), e.host->Discontinuities()); std::string err; const I420* p = e.host->Get(k, err); if (!p) { ++none; continue; }
            const double shown = p->y[0]; const double want = std::max(0.0, std::min(pos, double(n) - 1)); back += shown < last - 0.5; off += std::abs(shown - 20 - want) > 1.6; last = shown; wrongSize += p->w != w; made += k.generated(); asCame += e.captured;
        }
    }
    void until(const std::function<bool()>& there) { for (int i = 0; i < 3000 && !there(); ++i) { on = over.Step(t, why) && on; std::this_thread::sleep_for(std::chrono::milliseconds(1)); } }   // the open's own thread comes to its end; the film stands still
    bool even() const { return !waited && !back && !off && !none; }
    // what the status text says of the picture on the screen: the engine that runs, or that the video plays as it is and why
    std::string says() const { const pm::live::Facts f = over.Says(24, 60, PM_SMOOTHER_AUTO); return f.off.empty() ? f.engine : "off, " + pm::live::Plain(f.off) + (f.engine.empty() ? "" : ", but " + f.engine); }
};
}

LOGIC_MODULE(over)
{
    Show s; s.play(0.5); const int first = s.asCame; s.until([&] { return s.opens == 1; }); CHECK_MSG(s.even() && first > 20 && !s.made && s.opens == 1, "the first engine is slow: %d refreshes show the captured pictures; waited %d, back %d, far %d, none %d", first, s.waited, s.back, s.off, s.none);
    {   // ... and one that opens before the first captured picture has shown: that one shows first, the engine has none of its own before the film's next
        Show q; q.go = true; q.over.Picture(q.ask(), q.t); q.on = q.over.Step(q.t, q.why); const bool ready = q.over.Next() && q.over.Next()->captured; I420 p; p.Resize(32, 32); if (ready) q.over.Next()->host->Add(0, true, std::move(p));
        q.until([&] { return q.opens == 1; }); for (int i = 0; i < 50; ++i) { q.over.Step(q.t, q.why); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        const bool shows = q.over.TakesOver(0) && q.over.Runs().captured && q.over.Runs().Frames().size() == 1; q.until([&] { return q.over.Next() != nullptr; }); CHECK_MSG(ready && shows && q.over.Next() && !q.over.Next()->captured, "the first engine is fast: a captured picture stood ready %d and shows %d, then the engine %d", ready, shows, q.over.Next() != nullptr);
    }
    const char* const kStarts = "an engine is starting, the video plays as it is"; CHECK_MSG(s.says() == kStarts, "the first engine is on its way: %s", s.says().c_str());
    s.go = true; s.until([&] { return s.over.Next() != nullptr; }); s.play(0.5); CHECK_MSG(s.even() && s.over.Runs().name == "one" && s.made > 5 && !s.over.Next(), "then it runs: %s, %d made", s.over.Runs().name.c_str(), s.made); CHECK_MSG(s.says() == "one", "it runs, the status: %s", s.says().c_str());
    // the user changes a setting: the running engine goes on, making its pictures, until the new one holds the picture of the moment
    s.go = false; s.made = s.asCame = s.took = 0; s.over.Want(s.ask(1), s.t); s.play(0.5); const int meanwhile = s.made; const bool same = s.over.Runs().ask.settings == 0;
    s.go = true; s.until([&] { return s.over.Next() != nullptr; }); const bool notYet = !s.over.TakesOver(s.tl.Position(s.t)); s.play(0.5); s.until([&] { return s.closed == 1; });
    CHECK_MSG(same && meanwhile > 10 && notYet && s.even() && !s.asCame && s.took == 1 && s.over.Runs().ask.settings == 1 && s.closed == 1, "a change: %d made meanwhile, %d times over, back %d, far %d, none %d, waited %d, closed %d", meanwhile, s.took, s.back, s.off, s.none, s.waited, s.closed.load());
    // asked for something else while one opens: that one is closed unseen, the last wish runs
    s.go = false; int opens = s.opens; s.over.Want(s.ask(2), s.t); s.play(0.1); s.over.Want(s.ask(3), s.t); s.play(0.1); s.until([&] { return s.opens > opens; }); const int one = s.opens - opens; s.go = true; s.until([&] { return s.over.Next() != nullptr; }); const bool last = s.over.Next() && s.over.Next()->ask.settings == 3; s.play(0.3); s.until([&] { return s.closed == 3; });
    CHECK_MSG(one == 1 && last && s.opens - opens == 2 && s.over.Runs().ask.settings == 3 && s.even() && s.closed == 3, "two wishes: %d opened at once, %d in all, runs %d, closed %d", one, s.opens - opens, s.over.Runs().ask.settings, s.closed.load());
    // one that cannot open leaves the running one, and is not tried again
    s.works = false; opens = s.opens; s.over.Want(s.ask(4), s.t); s.play(0.2); s.until([&] { return !s.why.empty(); }); s.play(0.3);
    CHECK_MSG(s.on && s.why == "it cannot" && s.opens - opens == 1 && s.over.Runs().ask.settings == 3 && s.even() && s.says() == "one", "it cannot open: %d tries, %s; the status: %s", s.opens - opens, s.why.c_str(), s.says().c_str());
    // the captured size changes: the running engine cannot take it; the new pictures are shown as they came until the size has settled and its engine is there
    s.works = true; s.go = false; opens = s.opens; s.asCame = 0; s.w = 48; s.play(0.3); const int early = s.opens - opens; s.play(0.4); const int shown = s.asCame; s.wrongSize = 0; s.play(0.2); const int wrong = s.wrongSize; CHECK_MSG(s.says() == kStarts, "another size: %s", s.says().c_str());
    s.go = true; s.until([&] { return s.over.Next() != nullptr; }); s.play(0.5); CHECK_MSG(!early && s.opens - opens == 1 && shown > 25 && !wrong && s.even() && s.over.Runs().ask.w == 48 && !s.over.Runs().captured, "another size: %d refreshes as they came, %d of the old size, opened %d early, back %d, far %d, none %d", shown, wrong, early, s.back, s.off, s.none);
    // another engine than the one that runs: beside that one there may have been no room for its like, so once more when it is closed
    opens = s.opens; const int before = s.closed; s.next = "other"; s.over.Want(s.ask(5), s.t); s.until([&] { return s.over.Next() != nullptr; }); const bool stands = s.over.Next() && s.over.Next()->captured; s.play(0.5); s.until([&] { return s.over.Next() != nullptr; }); s.play(0.3);
    CHECK_MSG(stands && s.opens - opens == 2 && s.closed - before == 2 && s.over.Runs().name == "other" && s.even(), "another engine: %d opens, %d closed, %s runs", s.opens - opens, s.closed - before, s.over.Runs().name.c_str());
    // the same engine, but beside the running one it had no room to add pictures: once more, alone; where the one that runs adds none either, that is no news
    opens = s.opens; s.tight = true; s.over.Want(s.ask(6), s.t); s.until([&] { return s.over.Next() != nullptr; }); const bool poor = s.over.Next() && !s.over.Next()->captured; s.play(0.5); s.until([&] { return s.over.Next() != nullptr; }); s.play(0.3);
    CHECK_MSG(!poor && s.opens - opens == 2 && s.over.Runs().ask.settings == 6 && !s.over.Runs().less && s.even(), "no room beside it: %d opens, the one that runs adds %s pictures", s.opens - opens, s.over.Runs().less ? "no" : "its");
    s.over.Runs().less = true; opens = s.opens; s.over.Want(s.ask(7), s.t); s.until([&] { return s.over.Next() != nullptr; }); s.play(0.3); CHECK_MSG(s.opens - opens == 1 && s.over.Runs().ask.settings == 7, "neither adds any: %d opens", s.opens - opens); s.tight = false;
    // captured pictures nobody can read (a dma-buf that cannot be mapped) stand in with nothing to show: the running engine closes all the same, and the second open comes
    s.unread = true; s.next = "third"; opens = s.opens; s.over.Want(s.ask(8), s.t); s.until([&] { return s.over.Next() != nullptr; }); s.play(0.2); s.until([&] { return s.opens - opens == 2; }); s.until([&] { return s.over.Next() != nullptr; }); s.play(0.3); s.unread = false;
    CHECK_MSG(s.opens - opens == 2 && s.over.Runs().name == "third" && s.over.Runs().ask.settings == 8, "unreadable pictures: %d opens, %s runs", s.opens - opens, s.over.Runs().name.c_str());
    // it opened beside the running one and does not alone: the captured pictures go on, with the reason, and the next change opens again
    s.next = "fourth"; s.onlyBeside = true; s.why.clear(); opens = s.opens; s.over.Want(s.ask(9), s.t); s.until([&] { return s.over.Next() != nullptr; }); s.play(0.2); s.until([&] { return !s.why.empty(); }); s.play(0.2); const bool goes = s.on && s.over.Runs().captured; const std::string told = s.why, status = s.says(); s.onlyBeside = false;
    s.over.Want(s.ask(10), s.t); s.until([&] { return s.over.Next() != nullptr; }); s.play(0.3); CHECK_MSG(goes && told == "it cannot" && s.opens - opens == 3 && s.over.Runs().name == "fourth" && s.on, "the second open fails: goes on %d, %s, then %s runs after %d opens", goes, told.c_str(), s.over.Runs().name.c_str(), s.opens - opens);
    CHECK_MSG(status == "off, the video plays as it is: it cannot" && s.says() == "fourth", "the second open fails, the status: %s; then: %s", status.c_str(), s.says().c_str());
    // a size that is back before the new one settled: the engine from before goes on, whether the captured pictures took over meanwhile or not
    Show z; z.go = true; z.w = 48; z.play(0.2); z.until([&] { return z.over.Next() != nullptr || !z.over.Runs().captured; }); z.play(0.5);
    for (const double away : { 0.04, 0.3 }) {
        opens = z.opens; const int closed = z.closed; z.back = z.off = z.none = z.asCame = 0; z.w = 32; const int looks = Engine::looks; z.play(away); const int came = z.asCame; const bool lent = away > 0.1 && Engine::looks - looks < 5; z.w = 48; z.play(1); z.until([&] { return true; });
        CHECK_MSG(opens == 1 && z.opens == opens && z.closed == closed && !z.over.Runs().captured && z.even() && !lent && (away < 0.1 || came), "another size for %.2f s: it keeps what it borrowed %d, %d opened, %d closed, %s runs, %d as they came, back %d, far %d, none %d", away, lent, z.opens - opens, z.closed - closed, z.over.Runs().name.c_str(), came, z.back, z.off, z.none);
    }
    {   // ... and the same for the window alone, which the running engine enlarges for
        opens = z.opens; const int closed = z.closed; Ask was = z.over.Asked(), wide = was; wide.outW = 999; z.over.Want(wide, z.t + z.over.kSettle); z.play(0.2); z.over.Want(was, z.t + z.over.kSettle); z.play(1);
        CHECK_MSG(z.opens == opens && z.closed == closed && !z.over.Next() && z.even(), "another window for 0.2 s: %d opened, %d closed", z.opens - opens, z.closed - closed);
    }
    {   // ... and one that settles: the engine from before is closed first, then the new one opens
        opens = z.opens; z.w = 64; z.play(0.3); const bool kept = z.closed == 0; z.play(0.3); z.until([&] { return z.over.Next() != nullptr; }); z.play(0.5);
        CHECK_MSG(kept && z.opens - opens == 1 && z.closed == 1 && z.over.Runs().ask.w == 64 && !z.over.Runs().captured && z.even(), "another size that stays: kept %d, %d opened, %d closed", kept, z.opens - opens, z.closed.load());
    }
    // the end while an engine opens, and while the one that runs does not close: the program is told that it would wait; beside an open the one that runs is closed all the same
    for (const bool closes : { false, true }) {
        Show y; y.go = true; y.play(0.2); y.until([&] { return y.over.Next() != nullptr || !y.over.Runs().captured; }); y.play(0.5); opens = y.opens;
        if (closes) y.sticks = true, *y.over.Runs().alive = 1; else { y.go = false; y.over.Want(y.ask(1), y.t); y.until([&] { return y.opens > opens; }); }
        const bool hangs = !y.over.End(std::chrono::milliseconds(50), [&] { y.shown[0] = y.shown[1] = nullptr; }); for (int i = 0; i < 3000 && !closes && !y.closed; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const int closed = y.closed; y.go = true; y.sticks = false; const bool ends = y.over.End(std::chrono::seconds(20)); CHECK_MSG(hangs && closed == !closes && ends && y.closed == (closes ? 1 : 2), "the end beside %s: it would wait %d, %d closed meanwhile, then it ends %d with %d closed", closes ? "a running engine that does not close" : "an open that takes its time", hangs, closed, ends, y.closed.load());
    }
    // a wish that comes before the engine of the one before has taken over, and settles after it: it is opened too
    { Show y; y.go = true; y.play(0.2); y.until([&] { return y.over.Next() != nullptr || !y.over.Runs().captured; }); y.play(0.5); opens = y.opens; y.over.Want(y.ask(1), y.t); y.until([&] { return y.over.Next() != nullptr; }); y.over.Want(y.ask(2), y.t + y.over.kSettle); y.play(1); y.until([&] { return y.over.Next() != nullptr || y.over.Runs().ask.settings == 2; }); y.play(0.5);
      CHECK_MSG(y.opens - opens == 2 && y.over.Runs().ask.settings == 2, "a wish before the take-over: %d opens, want 2, runs the settings %d", y.opens - opens, y.over.Runs().ask.settings); }
    // another engine is wished while no picture comes at all: the captured pictures cannot take over, so it opens beside the one that runs and then once more after a while, and is taken as it is
    { Show y; y.go = true; y.play(0.2); y.until([&] { return y.over.Next() != nullptr || !y.over.Runs().captured; }); y.play(0.5); opens = y.opens; y.stands = true; y.more.smoother = Show::kOther; y.over.Want(y.ask(1), y.t); for (int i = 0; i < 90; ++i) { y.play(0.1); y.until([&] { return !y.over.Busy(); }); }
      const int paused = y.opens - opens; y.stands = false; y.play(1); y.until([&] { return !y.over.Busy(); }); y.play(0.3); CHECK_MSG(paused == 2 && y.opens - opens == 2 && y.over.Runs().name == "other", "another engine in a pause: %d opens in it, %d in all, %s runs", paused, y.opens - opens, y.over.Runs().name.c_str()); }
    // ... and whatever else can meet between an open and its take-over, or before the first engine, two by two in every order: in the end the engine that runs answers what was asked last (or
    // the video plays as it is where none does), the next setting is taken, and nothing is left open. The same beside what does not end: a screen that gives the old engine back only with the
    // next pictures, an engine that never is idle, one whose close hangs, an open that hangs: the ones after it are held up for a while and no longer
    enum { Setting, Window, Rate, Size, Other, None, Pause, Unread, kEvents, First = kEvents };
    static constexpr const char* const kNames[] = { "setting", "window", "rate", "size", "another engine", "none can", "pause", "unreadable", "the first engine" };
    enum { Well, Lent, Never, Close, Open, kTroubles }; static constexpr const char* const kIn[] = { "", ", lent to the screen", ", one never idle", ", a close that hangs", ", an open that hangs" };
    int orders = 0, ends = 0, more = 0; std::string which;
    for (const int trouble : { int(Well), int(Lent), int(Never), int(Close), int(Open) }) for (const int begins : { int(First), int(Setting), int(Size), int(Other) }) for (int one = 0; one < kEvents; ++one) for (int two = 0; two < kEvents; ++two) for (const double gap : { 0.0, 0.05, 0.6 }) for (const bool slow : { false, true }) {   // slow: the first open lasts until both have come
        if (trouble != Well && (gap != 0.05 || slow || (begins == First && trouble != Open))) continue;
        Show y; int set = 0; y.gives = trouble != Lent; y.sticks = trouble == Close || trouble == Open;
        const auto soon = [&] { for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20); (y.on = y.over.Step(y.t, y.why) && y.on, int(y.over.Busy()) > y.hanging) && std::chrono::steady_clock::now() < until;) std::this_thread::yield(); };   // the threads come to their end, but for those that hang; the film stands still
        const auto none = [&] { return y.over.Asked().smoother == Show::kNone; };
        const auto answers = [&] { const Engine& r = y.over.Runs(); return none() ? r && !y.why.empty() : r && !r.captured && r.ask == y.over.Asked() && !y.over.Next(); };
        const auto comes = [&](int e) {
            y.stands = false; if (none() && e != Size && e != Pause && e != None && e != Unread) y.more.smoother = PM_SMOOTHER_AUTO;   // another picture or a pause changes no wish
            if (e == Setting) ++set; else if (e == Window) y.more.outW = y.more.outW ? 0 : 999; else if (e == Rate) y.more.hz = y.more.hz ? 0 : 30; else if (e == Size) y.w = y.w == 32 ? 48 : 32; else if (e == Other) y.more.smoother = y.more.smoother ? PM_SMOOTHER_AUTO : Show::kOther;
            else if (e == Pause) y.stands = true; else if (e == Unread) y.unread = !y.unread; else if (!none()) y.more.smoother = Show::kNone, y.why.clear();
            if (Ask a = y.ask(set); e < Size || e == Other || e == None) a.w = y.over.Asked().w, y.over.Want(a, y.t + (e == Window || e == Rate ? y.over.kSettle : 0));   // of the pictures that came last, as the program asks
        };
        const auto settles = [&](int most) { y.stands = false; for (int i = 0; i < most && y.on && !(i > 7 && answers()); ++i) { y.play(0.1); soon(); } return answers(); };
        y.go = !(begins == First && slow); if (begins == First && trouble == Open) y.hangs = true;
        y.play(0.1); if (y.go) soon();
        if (begins != First) { y.play(0.3); if (trouble == Never) y.held = y.over.Runs().alive; if (trouble == Close) *y.over.Runs().alive = 1; if (trouble == Open) y.hangs = true; y.go = !slow; comes(begins); if (begins == Size) y.play(0.6); if (y.go) soon(); else y.play(0.02); }
        comes(one); y.play(gap); const bool failed = none(); comes(two); y.play(gap); y.go = true;
        const int most = trouble == Well ? 40 : trouble == Open ? int((y.over.kOpens + 6) * 10) : 80; const bool first = settles(most) || trouble == Open; soon(); y.play(0.05); soon(); const int beside = y.opens - y.failed - y.closed;
        const bool may = (failed || none()) && (begins == First || y.unread || one == Unread || two == Unread);   // nothing to show and no engine: then capture mode ends, as it should
        if (!y.on && may) { ++orders; continue; }
        const bool wished = none(); if (wished) y.more.smoother = PM_SMOOTHER_AUTO; Ask last = y.ask(++set); last.w = y.over.Asked().w; y.over.Want(last, y.t); const bool then = settles(most); soon(); y.play(0.05); soon(); const int left = y.opens - y.failed - y.closed, want = trouble == Never || trouble == Close || trouble == Open ? 2 : 1;
        ++orders; more += trouble != Well; if (first && then && y.on && left <= want && (beside <= want || wished)) continue;
        ++ends; if (which.size() < 900) which += std::string("; ") + kNames[begins] + ", " + kNames[one] + ", " + kNames[two] + kIn[trouble] + pm::Printed(" (%.2f s apart%s): answered %d, the next setting %d, goes on %d, %d and %d open, %s runs settings %d of %d, window %d of %d, next %s, %d opens", gap, slow ? ", a slow open" : "", first, then, y.on, beside, left, y.over.Runs().name.c_str(), y.over.Runs().ask.settings, y.over.Asked().settings, y.over.Runs().ask.outW, y.over.Asked().outW, y.over.Next() ? y.over.Next()->name.c_str() : "-", y.opens.load());
    }
    CHECK_MSG(!ends, "two events before a take-over: %d of %d orders end wrong%s", ends, orders, which.c_str()); std::printf("two events before a take-over: %d orders, %d of them beside what does not end\n", orders, more);
    // a call of the running engine does not come back: the captured pictures from there on, none missing; as soon as it is back the same engine opens again, once; the second time, and where the
    // call never comes back, the capture ends and says why
    {
        Show y; y.go = true; const auto starts = [&] { y.play(0.2); y.until([&] { return y.over.Next() != nullptr || !y.over.Runs().captured; }); y.play(0.5); }; const auto stands = [&] { if (!y.over.Runs().captured) static_cast<Blend*>(y.over.Runs().host->Engine())->stuck = true; }; starts();
        const int bare = std::exchange(y.none, 0);   // the start's own, told apart from what the call costs
        opens = y.opens; Engine::back = false; stands(); y.play(1); const std::string says = y.says(); const bool waits = y.on && y.opens == opens && y.even(); Engine::back = true; y.play(0.1); y.until([&] { return y.over.Next() != nullptr; }); y.play(0.5); y.until([&] { return y.closed == 1; });
        CHECK_MSG(waits && says == "off, the video plays as it is: the engine does not answer" && y.on && y.opens - opens == 1 && !y.over.Runs().Stands() && y.says() == "one" && y.even() && !bare, "slow once: waits %d, '%s', then %d opens, '%s', back %d, far %d, none %d (at the start %d)", waits, says.c_str(), y.opens - opens, y.says().c_str(), y.back, y.off, y.none, bare);
        stands(); y.play(0.1); CHECK_MSG(!y.on && y.opens - opens == 1 && y.why.find("for the second time") != y.why.npos && !y.none, "twice: goes on %d, %d opens, %s", y.on, y.opens - opens, y.why.c_str());
        Show v; v.go = true; v.play(0.2); v.until([&] { return v.over.Next() != nullptr || !v.over.Runs().captured; }); v.play(0.5); opens = v.opens; Engine::back = false; static_cast<Blend*>(v.over.Runs().host->Engine())->stuck = true; v.play(pm::step::kGoneMs / 1000 - 0.5); const bool till = v.on; v.play(1);
        CHECK_MSG(till && !v.on && v.opens == opens && v.why.rfind(v.over.kStands, 0) == 0 && !v.none, "never back: goes on for ten seconds %d, then %d, %d opens, %s", till, v.on, v.opens - opens, v.why.c_str());
    }
    // ... and what is asked for meanwhile, another size, window or setting, waits for that engine: under auto the next one would have its place for the rest of the capture. (far: a picture that came at
    // the other size alone is gone before its turn, and nothing can be made in its place)
    {
        const auto starts = [](Show& y) { y.go = true; y.play(0.2); y.until([&] { return y.over.Next() != nullptr || !y.over.Runs().captured; }); y.play(0.5); y.none = 0; y.falls = true; return y.opens.load(); };   // none: as above
        const auto stands = [](Show& y) { Engine::back = false; if (!y.over.Runs().captured) static_cast<Blend*>(y.over.Runs().host->Engine())->stuck = true; y.play(0.5); };
        const auto comes = [](Show& y) { Engine::back = true; y.play(0.1); y.until([&] { return y.over.Next() != nullptr; }); y.play(0.5); };
        const auto settled = [](Show& y) { y.play(1); y.until([&] { return !y.over.Busy(); }); y.play(0.2); };
        enum { Blink, Away, Window, Setting }; static constexpr const char* const kAsked[] = { "another size for 0.04 s", "another size for 0.3 s", "another window", "a setting" };
        for (const int asked : { int(Blink), int(Away), int(Window), int(Setting) }) {
            Show y; opens = starts(y); stands(y); Ask wide = y.ask(asked == Setting); wide.outW = asked == Window ? 999 : 0; y.more.outW = wide.outW;
            if (asked <= Away) { y.w = 48; y.play(asked == Blink ? 0.04 : 0.3); y.w = 32; } else y.over.Want(wide, y.t + (asked == Window ? y.over.kSettle : 0));
            settled(y); const int early = y.opens - opens; const std::string says = y.says(); const bool waits = y.on && y.over.Runs().captured && says == "off, the video plays as it is: the engine does not answer"; y.made = 0; comes(y); const Engine& r = y.over.Runs();
            CHECK_MSG(waits && !early && y.on && y.opens - opens == 1 && r.name == "one" && r.ask == y.over.Asked() && y.made > 5 && !y.waited && !y.back && !y.none && y.off <= 1, "%s while the engine is away: waits %d ('%s'), %d opens meanwhile, then %d, '%s' runs, %d made, back %d, far %d, none %d (%s)", kAsked[asked], waits, says.c_str(), early, y.opens - opens, r.name.c_str(), y.made, y.back, y.off, y.none, y.why.c_str());
            if (asked == Window) y.more.outW = 500, y.over.Want(y.ask(), y.t);   // in the same round as the second stall
            stands(y); CHECK_MSG(y.on == (asked == Setting), "%s, and it stands once more: goes on %d, %s", kAsked[asked], y.on, y.why.c_str());   // a changed setting counts anew
        }
        {   // never back, but something was asked for: that opens, whichever engine there is
            Show y; starts(y); stands(y); y.over.Want(y.ask(1), y.t); y.play(pm::step::kGoneMs / 1000 - 1); const bool till = y.over.Runs().captured; y.play(1); y.until([&] { return y.over.Next() != nullptr; }); y.play(0.5); CHECK_MSG(till && y.on && y.over.Runs().name == "the next", "never back, a setting asked for: waits %d, then goes on %d with '%s'", till, y.on, y.over.Runs().name.c_str());
        }
        {   // never back, and nothing opens for what was asked for: as long again, then the capture ends with that reason
            Show y; starts(y); stands(y); y.works = false; y.over.Want(y.ask(1), y.t); const double from = y.t; while (y.on && y.t < from + 40) { y.play(0.1); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
            const double took = y.t - from; CHECK_MSG(!y.on && took > 18 && took < 22 && !y.why.rfind("no engine opens again (it cannot)", 0), "never back, and nothing opens: goes on %d after %.1f s, %s", y.on, took, y.why.c_str());
        }
        enum { Soon, Slow, Never, Hangs, Asked }; static constexpr const char* const kOpens[] = { "refused for a second", "slow, 14 s", "refused for good", "one that hangs", "one that hangs, and a setting is changed" };
        for (const int how : { int(Soon), int(Slow), int(Never), int(Hangs), int(Asked) }) {   // its call is back, and it does not open at once: a refused one is tried again, and not for ever; one that is slow has its time, as on a full PC
            Show y; starts(y); stands(y); y.works = how != Soon && how != Never; y.go = how != Slow; y.hangs = y.sticks = how >= Hangs; Engine::back = true; const double from = y.t, most = how == Hangs ? y.over.kOpens : pm::step::kGoneMs / 1000;
            const auto runs = [&](double seconds) { for (const double end = y.t + seconds; y.t < end && y.on;) { y.play(0.1); std::this_thread::sleep_for(std::chrono::milliseconds(2)); } }; runs(1); const bool early = y.on; if (how == Soon) y.works = true; if (how == Asked) y.over.Want(y.ask(1), y.t); if (how == Slow) runs(13), y.go = true; const double opened = y.t; y.made = 0; runs(from + 26 - opened);
            const double took = y.t - from; y.sticks = false; const char* const last = how == Never ? "no engine opens again (it cannot)" : "no engine opens again (it has not opened for 20 s)"; CHECK_MSG(early && (how != Never && how != Hangs ? y.on && y.over.Runs().name == "one" && !y.over.Runs().captured && y.made > 5 : !y.on && took > most - 1 && took < most + 2 && !y.why.rfind(last, 0)), "its call is back, the open is %s: goes on %d after %.1f s, '%s' runs, %s", kOpens[how], y.on, took, y.over.Runs().name.c_str(), y.why.c_str());
        }
    }
    {   // the picture it stands in comes behind made ones of the same pair: that pair's second picture then, not its first again
        HostPipeline hp(std::make_unique<Blend>()); for (int i = 0; i < 3; ++i) { I420 p; p.Resize(32, 32); std::fill(p.y.begin(), p.y.end(), uint8_t(40 * i + 20)); hp.Add(uint64_t(i), !i, std::move(p)); }
        std::string no; const auto at = [&](uint64_t i, float t) { Pick p; p.valid = true; p.a = i; p.b = t > 0 ? i + 1 : i; p.t = t; const I420* const x = hp.Get(p, no); return x ? int(x->y[0]) : -1; };
        const int made = at(0, 0.75f); static_cast<Blend*>(hp.Engine())->stuck = true; const int first = at(0, 0.9f); hp.StandIn(); const int then = at(0, 0), next = at(1, 0), last = at(2, 0);
        CHECK_MSG(made == 50 && first == 60 && then == 60 && next == 60 && last == 100, "never backwards: made %d, then %d, %d, %d, %d", made, first, then, next, last);
    }
    // a file misses nothing: it waits, and gets no captured picture
    Show f(true); f.go = true; f.play(0.3); f.over.Want(f.ask(1), f.t); f.play(0.3); CHECK_MSG(!f.asCame && f.opens == 2 && f.over.Runs().ask.settings == 1 && f.took == 2, "a file: %d as they came, %d opens", f.asCame, f.opens.load());
    // none at all: the capture ends
    Show n; n.works = false; n.go = true; n.play(0.1); n.until([&] { return !n.on; }); CHECK_MSG(!n.on, "no engine at all: %s", n.why.c_str());
}

// the screen's rate while the film plays: which screen of several a Wayland window is on, and an engine that was late on a fast screen is judged anew on a slower one
LOGIC_MODULE(rate)
{
    const int a = 0, b = 0, c = 0; ScreenRates r; CHECK(r.Now() == 0);
    r.Rate(&a, 0); r.Rate(&b, 60); r.Rate(&c, 144); CHECK_MSG(r.Now() == 60, "before the first picture: the first one known, %.0f", r.Now());
    r.Entered(&c, true); CHECK_MSG(r.Now() == 144, "the one the compositor names: %.0f", r.Now());
    r.Entered(&b, true); const double both = r.Now(); r.Entered(&b, false); CHECK_MSG(both == 60 && r.Now() == 144, "over two: the one it came onto last, %.0f; then back, %.0f", both, r.Now());
    r.Rate(&c, 120); CHECK_MSG(r.Now() == 120, "another mode: %.0f", r.Now());
    r.Entered(&a, true); CHECK_MSG(r.Now() == 0, "a screen that says no rate borrows no other's: %.0f", r.Now());
    r.Gone(&a); r.Gone(&c); CHECK_MSG(r.Now() == 60, "unplugged: %.0f", r.Now());

    double hz = 120, t = 100; const double fps = 24, workS = 0.015; Keeping k; k.Open("visuals", hz, true, t, [](const std::string&) {}); k.Rate(fps);
    const auto phases = [&](double seconds) {
        int shown = 0; const double from = t;
        while (t - from < seconds) {
            const double pos = (t - 100) * fps, asked = t; std::vector<uint64_t> f; for (uint64_t i = pos < 2 ? 0 : uint64_t(pos) - 2; i < uint64_t(pos) + 3; ++i) f.push_back(i);
            const Pick p = Choose(pos, k.Smoother(0), f, {}); if (k.Same(p)) { t += 1 / hz; continue; }
            const double work = p.generated() ? workS : 0; t = asked + std::max(1 / hz, work); k.Shown(p, pos, asked, asked + work, work); ++shown;
        }
        return shown / (seconds * fps);
    };
    phases(20); const int late = k.Smoother(0); hz = 60; k.Screen(hz, t); const double slower = phases(20);
    CHECK_MSG(late != 0 && k.Smoother(0) == 0 && std::abs(slower - hz / fps) < 0.1, "late on 120 Hz (%d), in time on 60: %.2f pictures for each of the film's", late, slower);
}

LOGIC_MODULE(protected)
{
    const int w = 320, h = 180;
    std::vector<uint8_t> black(size_t(w) * h * 4, 0), pic;
    for (size_t i = 3; i < black.size(); i += 4) black[i] = 255;
    Draw(pic, w, h, 50);
    Protected pr;
    bool told = false;
    int hid = 0, toldAt = -1, shown = 0;
    for (int i = 0; i < 24 * 6; ++i) {
        const int r = pr.Feed(black.data(), w * 4, w, h, i / 24.0, told);
        if (r == 1) hid = i;
        if (told) toldAt = i;
    }
    CHECK_MSG(hid >= 35 && hid <= 37, "hidden after 1.5 s (frame %d)", hid);
    CHECK_MSG(toldAt >= 95 && toldAt <= 97, "told after 4 s (frame %d)", toldAt);
    shown = pr.Feed(pic.data(), w * 4, w, h, 7.0, told);
    CHECK_MSG(shown == -1 && !pr.Hidden(), "a picture shows the overlay again");
    // a dark scene is not black: dark grey with a square
    CHECK_MSG(!Protected::Black(pic.data(), w * 4, w, h), "a normal picture is not black");
    // letterboxed black with a picture inside (60 %) is not "protected"
    std::vector<uint8_t> lb = pic;
    for (int y = 0; y < h / 5; ++y) std::memset(&lb[size_t(y) * w * 4], 0, size_t(w) * 4);
    CHECK_MSG(!Protected::Black(lb.data(), w * 4, w, h), "letterbox bars are not protection");
}

LOGIC_MODULE(audio)
{
    const auto put = [](std::string t, const std::string& what, const std::string& by) { for (size_t at = 0; (at = t.find(what, at)) != std::string::npos; at += by.size()) t.replace(at, what.size(), by); return t; };
    const std::string mark = kDelayMark, line = "audio-delay=+0.080", end = kDelayEnd;
    const auto text = [&](std::string t, const std::string& nl) {   // a cell of the table
        for (const auto& [what, by] : { std::pair<std::string, std::string>{ "@", mark + " (removed when it stops)" + nl + line + nl + end }, { "~", mark + " (removed when PushFPS closes)" + nl + line + nl + end }, { "{", mark + nl + line }, { "}", end },
                                        { "\\n", "\n" }, { "\\r", "\r" }, { "\\s", " " }, { "\\B", "\xEF\xBB\xBF" } }) t = put(t, what, by);
        return t; };
    const int n = rows::Lines(rows::Table("capture_delay.txt"), [&](const std::string& row, int) {
        std::vector<std::string> c(1);
        for (const char x : row) if (x == '|') c.emplace_back(); else c.back() += x;
        for (std::string& x : c) { x.erase(0, x.find_first_not_of(' ')); x.erase(x.find_last_not_of(' ') + 1); }
        CHECK_MSG(c.size() == 4, "%s: 4 cells", row.c_str());
        if (c.size() != 4) return;
        const std::string nl = row.find("\\r") != std::string::npos ? "\r\n" : "\n", before = text(c[1], nl), runs = text(c[2], nl), after = text(c[3], nl);
        if (c[1] != "-") { CHECK_MSG(SetAudioDelayText(before, 80) == runs, "%s: put in", c[0].c_str()); CHECK_MSG(SetAudioDelayText(SetAudioDelayText(before, 95), 80) == runs, "%s: changed, not repeated", c[0].c_str()); }
        CHECK_MSG(ClearAudioDelayText(runs) == after, "%s: taken out", c[0].c_str());
    });
    CHECK_MSG(n > 0, "the table");

    // the file itself: replaced at once, a link to it stays one, who may read it stays as it was; made by us = gone again
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("pmc-audio-" + std::to_string(std::random_device{}())), file = dir / "real.conf", link = dir / "mpv.conf"; std::error_code e;
    fs::create_directories(dir); std::string why;
    CHECK_MSG(SetAudioDelay((dir / "new.conf").string(), 80, why) && fs::exists(dir / "new.conf") && ClearAudioDelay((dir / "new.conf").string()) && !fs::exists(dir / "new.conf"), "a file we made goes: %s", why.c_str());
    std::ofstream(file, std::ios::binary) << "volume=40";
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write, e); const auto may = fs::status(file).permissions();
    fs::create_symlink("real.conf", link, e);
    if (e) { std::printf("audio: a link: skipped (this PC lets nobody make one)\n"); fs::create_hard_link(file, link, e); }
    const bool linked = fs::is_symlink(link);
    CHECK_MSG(SetAudioDelay(link.string(), 80, why) && pm::ini::Text(link.string()) == SetAudioDelayText("volume=40", 80) && fs::is_symlink(link) == linked, "put in through the link: %s", why.c_str());
    CHECK_MSG(ClearAudioDelay(link.string()) && pm::ini::Text(link.string()) == "volume=40" && fs::is_symlink(link) == linked, "taken out through the link");
    CHECK_MSG(!linked || (pm::ini::Text(file.string()) == "volume=40" && fs::status(file).permissions() == may), "the file behind it has the same bytes, and the same readers");
    int left = 0; for (const auto& f : fs::directory_iterator(dir)) left += f.path().filename().string().find(".tmp") != std::string::npos;
    CHECK_MSG(left == 0, "nothing is left beside it");
    fs::remove_all(dir, e);

    // what ends the program lets it take its part out first
    static int ended; ended = 0;
    std::vector<int> all{ SIGINT, SIGTERM };
#ifdef SIGHUP
    all.push_back(SIGHUP);
#endif
    for (const int s : all) { OnEnd([](int) { ++ended; }); std::raise(s); }
    CHECK_MSG(ended == int(all.size()), "asked to end %d times, heard %d", int(all.size()), ended);
#ifdef SIGHUP
    std::signal(SIGHUP, SIG_IGN); OnEnd([](int) { ++ended; }); std::raise(SIGHUP);
    CHECK_MSG(ended == int(all.size()), "started with nohup it goes on");
#endif
    for (const int s : all) std::signal(s, SIG_DFL);
}

LOGIC_MODULE(options)
{
    const char* argv[] = { "x", "--player", "celluloid", "--smoother", "x4", "--display-hz", "144", "--no-present", "--frames", "10", "--audio-conf", "/tmp/mpv.conf", "--audio-off", "/tmp/old.conf" };
    Options o; std::string why;
    CHECK_MSG(ParseOptions(14, const_cast<char**>(argv), o, why), "parse: %s", why.c_str());
    CHECK_MSG(o.player == "celluloid" && o.smoother == 4 && o.displayHz == 144 && !o.present && o.frames == 10 && o.audioConf == "/tmp/mpv.conf" && o.audioOff == "/tmp/old.conf", "values");
    const char* measured[] = { "x", "--trial", "3", "--ids", "", "--pc", "a card | 1.2 | capture=1.0" }; Options t;
    CHECK_MSG(!o.trial && ParseOptions(7, const_cast<char**>(measured), t, why) && t.trial == 3 && t.trialGiven.empty() && t.trialPc == "a card | 1.2 | capture=1.0", "a trial's words: %s", why.c_str());
    const char* bad[] = { "x", "--smoother", "12" };
    Options o2;
    CHECK_MSG(!ParseOptions(3, const_cast<char**>(bad), o2, why), "x12 is refused");
}
