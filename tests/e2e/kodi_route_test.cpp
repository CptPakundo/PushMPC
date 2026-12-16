// win_anime_route_test: Auto's anime upscaler decisions of the Kodi add-on (routes/kodi/src/engine/win_anime_route.h), CPU
// only, no Kodi, no FFmpeg, no GPU. The decisions for given inputs (the Windows plan, the SR method rules, the step down, the
// pushcore gate's switch hold) are the kodi rows of tests/data/route_output.txt; here: those rows' rules, the keep-up traces
// and the property checks. The model pick and the switch's hold rule are logic/auto/anime_switch.h's: tests/contract/anime_switch.cpp.
#include "win_anime_route.h"
#include "../../logic/auto/anime_sr.h"
#include "../../logic/auto/anime_keepup.h"
#include "../row_table.h"
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <string>

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using namespace pushmpc::content;

// Auto's anime upscaler keeps up (logic/auto/anime_keepup.h, every route's rule): grace, a verdict over 3 s
// of source time, no window decides the rest of the stream (every trip backs off and retries), trips decay, refused
// changes do not count, pushcore's grace waits for its first picture, the step down is priced on the on-time speed
static void KeepUp()
{
    using pm::AnimeKeepUp;
    using T = AnimeKeepUp::Trip;
    const double fps = 24.0, f = 1000.0 / fps, dt = 1.0 / fps;
    double t = 0;   // source time (s)
    // feeds n frames at ms each from source time t (the clock: now); the first trip (or None)
    auto run = [&](AnimeKeepUp& g, int n, double ms, double now, int* at = nullptr) {
        for (int i = 0; i < n; ++i) { const T r = g.FeedMs(ms, f, t, now); t += dt; if (r != T::None) { if (at) *at = i + 1; return r; } }
        return T::None;
    };
    const int window = int(std::ceil(AnimeKeepUp::kWindowS * fps)) + 1;   // samples a verdict covers (>= kMinPictures)
    {   // grace, sustained, transient back-off doubling; the kMaxTrips-th trip waits kRealRearmS (never for the stream)
        AnimeKeepUp g; g.NewModel(); t = 0;
        int at = 0;
        CHECK(run(g, AnimeKeepUp::kGracePictures, 10 * f, 0) == T::None);   // a cold model, a reload
        CHECK(run(g, 12, 3 * f, 1) == T::None);                              // the old rule's 12 in a row: no trip
        CHECK(run(g, 3 * window, 0.3 * f, 2) == T::None && g.WasOnTime() && g.OnTimeMs() > 0 && g.OnTimeMs() <= 3 * f);
        for (int i = 0; i < 4 * window; ++i) { CHECK(g.FeedMs(i % 3 == 0 ? 1.5 * f : 0.5 * f, f, t, 3) == T::None); t += dt; }   // a third late
        CHECK(run(g, 4 * window, 5 * f, 100, &at) == T::Transient && g.Trips() == 1 && g.LastWaitS() == AnimeKeepUp::kRearmFirstS && g.Waiting());
        CHECK(g.LastLate() * 2 > g.LastSeen() && g.LastSeen() >= AnimeKeepUp::kMinPictures && g.LastWindowS() >= AnimeKeepUp::kWindowS);
        CHECK(!g.RetryDue(100 + AnimeKeepUp::kRearmFirstS - 1) && g.RetryDue(100 + AnimeKeepUp::kRearmFirstS) && !g.Waiting());
        CHECK(run(g, 4 * window, 5 * f, 200, &at) == T::Transient && at > AnimeKeepUp::kGracePictures && g.LastWaitS() == 2 * AnimeKeepUp::kRearmFirstS);
        CHECK(g.RetryDue(200 + 2 * AnimeKeepUp::kRearmFirstS));
        CHECK(run(g, 4 * window, 5 * f, 400) == T::Real && g.Trips() == AnimeKeepUp::kMaxTrips && g.LastWaitS() == AnimeKeepUp::kRealRearmS && g.Waiting());
        CHECK(!g.RetryDue(400 + AnimeKeepUp::kRealRearmS - 1) && g.RetryDue(400 + AnimeKeepUp::kRealRearmS));   // the model again
    }
    // never on time (real for kRealRearmS, within kSlowFactor transient), D (trips decay) and G (a refused change does not
    // count): the kodi/keepup rows
    {   // a gap over kMaxGapS (or a step back) starts the window over; sparse samples never decide
        AnimeKeepUp g; g.NewModel(); t = 0;
        CHECK(run(g, AnimeKeepUp::kGracePictures, f, 0) == T::None);
        for (int i = 0; i < 10 * window; ++i) { CHECK(g.FeedMs(5 * f, f, t, 0) == T::None); t += 1.5; }
        t = 100;
        CHECK(run(g, window / 2, 5 * f, 0) == T::None);
        t -= 50;
        int at = 0;
        CHECK(run(g, 4 * window, 5 * f, 0, &at) == T::Real && at >= AnimeKeepUp::kMinPictures);
    }
    {   // pushcore's pictures: no time known, so transient until the kMaxTrips-th (B); the grace waits for the first
        // delivered picture after an update (C), at most kFirstPictureMaxS of source time
        const int k = 5, grace = (14 + 3) * k;
        AnimeKeepUp g; g.NewModel(); g.Restart(grace, true); t = 0;
        for (int i = 0; i < 20 * k; ++i) { CHECK(g.FeedPicture(false, t, f, 0) == T::None); t += dt / k; }   // the model still loading
        CHECK(g.FeedPicture(true, t, f, 0) == T::None); t += dt / k;                                           // its first picture
        for (int i = 0; i < grace; ++i) { CHECK(g.FeedPicture(false, t, f, 0) == T::None); t += dt / k; }      // then the grace
        T r = T::None;
        int n = 0;
        while (r == T::None && n < 10 * window * k) { r = g.FeedPicture(false, t, f, 0); t += dt / k; ++n; }
        CHECK(r == T::Transient && g.LastMedianMs() < 0 && n <= window * k + 1);   // never on time, yet transient
        AnimeKeepUp h; h.NewModel(); h.Restart(grace, true); t = 0;
        int m = 0;
        r = T::None;
        while (r == T::None && m < 100 * window * k) { r = h.FeedPicture(false, t, f, 0); t += dt / k; ++m; }   // never delivers
        CHECK(r == T::Transient && t >= AnimeKeepUp::kFirstPictureMaxS);   // the wait for the first picture is bounded
    }
    {   // the step down (fixed answers: the kodi/stepdown rows): a variant steps down like its base; every step down is
        // cheaper at the same scale and never DVD-only
        CHECK(pm::AnimeSrStepDown(1, 6.0, 1920, 1080, 3840, 2160, 24.0) == pm::AnimeSrStepDown(0, 6.0, 1920, 1080, 3840, 2160, 24.0));
        for (int m = 0; m < pm::kAnimeSrModels; ++m) {
            const int d = pm::AnimeSrStepDown(m, 1.0, 1920, 1080, 3840, 2160, 24.0);
            const int b = pm::AnimeSrModel(m).variantOf >= 0 ? pm::AnimeSrModel(m).variantOf : m;
            CHECK(d == -1 || (pm::AnimeSrModel(d).msPerMpx < pm::AnimeSrModel(b).msPerMpx && pm::AnimeSrModel(d).scale == pm::AnimeSrModel(b).scale && !pm::AnimeSrModel(d).dvdOnly));
        }
    }
}

// the names the kodi rows use (rows::Quantity): the keep-up trace's units at 24 fps, kAnimeSrBeforeDriverVsr
static const rows::Names kNames = {{"win", std::ceil(pm::AnimeKeepUp::kWindowS * 24) + 1}, {"f", 1000.0 / 24}, {"s", 1}, {"pic", 1}, {"grace", pm::AnimeKeepUp::kGracePictures},
    {"rearm", pm::AnimeKeepUp::kRearmFirstS}, {"real", pm::AnimeKeepUp::kRealRearmS}, {"decay", pm::AnimeKeepUp::kTripDecayS},
    {"before_vsr", kAnimeSrBeforeDriverVsr ? 1.0 : 0.0}};

// the kodi rows of tests/data/route_output.txt (grammar in its head): rule + input -> the output text
static std::string KodiRow(rows::Row& r)
{
    rows::Cells& in = r.in;
    std::string out;
    auto put = [&out](const std::string& x) { out += (out.empty() ? "" : " ") + x; };
    auto b = [](bool v) { return std::string(v ? "1" : "0"); };
    auto size = [&in](int& w, int& h) { char x = 0; in >> w >> x >> h; };
    auto has = [](const std::string& s, char c) { return s.find(c) != std::string::npos; };
    auto cls = [](char c) { return int(c == 'D' ? kDrawn : c == 'L' ? kLive : c == 'G' ? kGame : kUnknown); };
    auto name = [](const std::string& m) { return m.empty() ? std::string("-") : m; };
    if (r.rule == "vsr") { int screen = 0; in >> screen; for (int w; in.Next(w);) put(b(pmk::KodiVsrSuitable(w, screen))); return out; }
    if (r.rule == "plan") {
        pmk::WinAnimeIn x; std::string dar, model, flags;
        size(x.srcW, x.srcH); size(x.screenW, x.screenH); in >> dar >> model >> flags;
        const size_t c = dar.find(':');
        x.dar = c == std::string::npos ? std::stod(dar) : std::stod(dar.substr(0, c)) / std::stod(dar.substr(c + 1));
        x.autoModel = model == "-" ? "" : model;
        x.pushcore = has(flags, 'p'); x.pushcoreSr = has(flags, 's'); x.upscaleSet = has(flags, 'u');
        const pmk::WinAnimePlan p = pmk::PlanWindowsAnime(x);
        put(p.route == pmk::WinUpscale::PushcoreSr ? "pushcore" : "kodi"); put(std::to_string(p.outW) + "x" + std::to_string(p.outH));
        put(b(p.vsr)); put(p.autoModel.empty() ? "-" : p.autoModel);
        return out;
    }
    if (r.rule == "sr") { int sr = 0; in >> sr; for (unsigned m; in.Next(m);) put(b(pmk::PushcoreSrDriverVsr(sr != 0, m))); return out; }
    if (r.rule == "allowed") { int sr = 0; unsigned m = 0; in >> sr >> m; for (unsigned h; in.Next(h);) put(b(pmk::PushcoreAnimeAllowed(sr != 0, m, h))); return out; }
    if (r.rule == "stepdown") {
        int m = 0, sw = 0, sh = 0, ow = 0, oh = 0; double fps = 0;
        in >> m; size(sw, sh); size(ow, oh); in >> fps;
        for (double ms; in.Next(ms);) put(std::to_string(pm::AnimeSrStepDown(m, ms, sw, sh, ow, oh, fps)));
        return out;
    }
    if (r.rule == "transfer") {
        std::string feed; in >> feed;
        for (int tc; in.Next(tc);) put(b(AutoAnimeSrTakesTransfer(feed == "proxy" ? AnimeSrFeed::PushcoreProxy : AnimeSrFeed::CodedPlanes, tc)));
        return out;
    }
    if (r.rule == "override") { for (std::string t; in.Next(t);) put(std::to_string(pmk::KodiDrawnOverride(t == "null" ? nullptr : t == "empty" ? "" : t.c_str()))); return out; }
    if (r.rule == "keepup") {   // one AnimeKeepUp at 24 fps; time columns through Cells::Qty (bare number or none: a red row)
        pm::AnimeKeepUp g;
        double t = 0;
        auto q = [&in](const std::string& s) { return in.Qty(s, kNames); };
        for (std::string op; in.Next(op);) {
            std::string a[5];
            std::istringstream o(op);
            for (std::string& p : a) std::getline(o, p, ':');
            if (a[0] == "new") g.NewModel();
            else if (a[0] == "defer") g.Defer(q(a[1]));
            else if (a[0] == "due") put(b(g.RetryDue(q(a[1]))));
            else if (a[0] == "feed") {
                auto trip = pm::AnimeKeepUp::Trip::None;
                const double n = q(a[1]), ms = a[2] == "none" ? -1 : q(a[2]), now = q(a[3]);
                for (int i = 0; i < n && trip == pm::AnimeKeepUp::Trip::None; ++i, t += 1 / 24.0) trip = g.FeedMs(ms, q("1f"), t, now);
                put(std::string(1, "NTR"[int(trip)]));
            }
            else if (a[0] == "pic") {
                auto trip = pm::AnimeKeepUp::Trip::None;
                const double n = q(a[1]), now = q(a[3]), dt = a[4].empty() ? 1 / 24.0 : q(a[4]);
                for (int i = 0; i < n && trip == pm::AnimeKeepUp::Trip::None; ++i, t += dt) trip = g.FeedPicture(a[2] == "on", t, q("1f"), now);
                put(std::string(1, "NTR"[int(trip)]));
            }
            else if (a[0] == "trips") put(std::to_string(g.Trips()));
            else if (a[0] == "waiting") put(b(g.Waiting()));
            else if (a[0] == "wait") put(rows::Num(g.LastWaitS()));
            else if (a[0] == "median") put(rows::Num(g.LastMedianMs()));
            else if (a[0] == "ontime") put(g.OnTimeMs() < 0 ? "unknown" : rows::Num(g.OnTimeMs()));
            else if (a[0] == "gaveup") put(b(g.GaveUp()));
            else if (a[0] == "changed") g.ModelChanged();
            else if (a[0] == "was") put(b(g.WasOnTime()));
            else return "no op '" + op + "'";
        }
        return out;
    }
    if (r.rule == "switch") {   // one AnimeAutoSwitch armed with the first column's model
        std::string model; in >> model;
        pmk::AnimeAutoSwitch s; s.Arm(model);
        for (std::string op; in.Next(op);) {
            const std::string w = op.substr(0, op.find(':')), v = op.substr(std::min(op.size(), w.size() + 1));
            if (w == "pause") s.Pause(); else if (w == "resume") s.Resume(); else if (w == "stop") s.Stop();
            else if (w == "commit") s.Commit(in.Lead(v));
            else if (w == "step") s.StepDown(v.substr(v.find(':') + 1), in.Lead(v));
            else if (w == "armed") put(b(s.Armed())); else if (w == "paused") put(b(s.Paused())); else if (w == "running") put(name(s.Running()));
            else if (op[0] >= 'A' && op[0] <= 'Z') put(s.Update(cls(op[0]), has(op, 'c'), in.Lead(op.substr(1))) ? "1:" + name(s.Next()) : "0");
            else return "no op '" + op + "'";
        }
        return out;
    }
    if (r.rule != "gate") return "no rule '" + r.rule + "'";
    std::string model, running; int up = 0, drawn = 0, ovr = -1;
    in >> model >> up >> drawn >> ovr;
    pmk::AnimeAutoSwitch sw;
    if (model != "-") sw.Arm(model);
    pmk::PushcoreContentGate g;
    g.SetDrawn(drawn != 0, ovr);
    for (std::string op; in.Next(op);) {
        if (op == "a") { put(b(sw.Armed())); continue; }
        if (op[0] == '?') { put(b(g.WantDrawn(cls(op[1]), has(op, 'c')))); continue; }
        const double t = in.Lead(op.substr(1));
        const bool ok = !has(op, '!');
        const pmk::PushcoreContentGate::Ask a = g.Update(cls(op[0]), has(op, 'c'), t, sw, up != 0, running);
        if (a.update) { g.Done(a, ok, t, sw); if (ok) running = a.model; }
        std::string s = a.update ? "u" : "-";
        if (a.update) s += std::string(a.switched ? "s" : "") + (a.cg ? "c" : "") + (a.drawnChanged ? "d" : "") + (a.drawn ? "D" : "") + ":" + (a.model.empty() ? "-" : a.model);
        put(s + "/" + b(g.Drawn()));
    }
    return out;
}

int main()
{
    KeepUp();
    const int rowsFailed = rows::Check(rows::Table("route_output.txt"), "kodi/", KodiRow, kNames);
    std::printf(g_fail ? "win_anime_route_test: %d of %d check(s) failed\n" : "win_anime_route_test: all %d checks passed\n", g_fail ? g_fail : g_checks, g_checks);
    return g_fail || rowsFailed ? 1 : 0;
}
