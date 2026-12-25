// Module "account": contract of logic/measure/account.h, the one live account of what each running element costs, and of the late rule beside it.
// Synthetic times on a clock of the test's own; every answer is a row named by its id.
#include "logic_test.h"
#include <cstdlib>
#include <new>
#include <vector>
#include "../../logic/measure/account.h"

namespace ms = pm::measure;
namespace el = pm::measure::element;

// every allocation of this thread counted, while a row asks for it
static thread_local size_t tAllocations = 0;
void* operator new(size_t n) { ++tAllocations; if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {
constexpr int64_t kMs = 10000;   // of the account's times
std::string Us(double ms) { return ms < 0 ? "-" : std::to_string(std::llround(ms * 1000)); }
std::string Say(const ms::Reading& r) { return Us(r.p50) + "/" + Us(r.p95) + "/" + std::to_string(r.n) + " x" + std::to_string(r.perPicture).substr(0, 4) + (r.atMost ? " at most" : ""); }
int64_t At(uint64_t picture) { return int64_t(picture) * 417 * kMs / 10; }
// a 24 fps film on an engine: an upscaler of `sr` ms, three made pictures of `made` ms each, the account's own time `own` ms
void Play(ms::Account& a, uint64_t from, int pictures, double sr, double made, double own = 0.02)
{
    for (uint64_t i = from; i < from + uint64_t(pictures); ++i) {
        int64_t t = At(i);
        if (!a.timed(i)) { a.close(i, t); continue; }
        const auto add = [&](el::Element e, double ms) { a.add(e, i, t, t + int64_t(ms * kMs)); t += int64_t(ms * kMs); };
        add(el::Sr, sr);
        for (int k = 0; k < 3; ++k) add(el::FgNext, made);
        a.time(el::Account, own, t, ms::Side::Processor);
        a.close(i, t, { .due = At(i) + 40 * kMs, .ready = t });
    }
}
}  // namespace

LOGIC_MODULE(account) {
    const auto row = [&](const char* id, const std::string& got, const std::string& want) { logic_test::Eq(lt_counts_, got, want, id, __FILE__, __LINE__); };
    ms::Account a; a.interval(41.7);
    a.start(0);
    const size_t before = tAllocations;
    Play(a, 0, 10000, 5, 2);
    const ms::Reading sr = a.read(el::Sr, At(10000)), made = a.read(el::FgNext, At(10000)), none = a.read(el::Nr, At(10000));
    const ms::PictureReading whole = a.pictures(At(10000), 20 * ms::kSecond);
    const size_t taken = tAllocations - before;
    row("allocations/10000-pictures", std::to_string(a.closed()) + " pictures, " + std::to_string(taken) + " allocations", "10000 pictures, 0 allocations");
    row("read/an-element-and-how-often", Say(sr) + ", " + Say(made) + ", " + Say(none), "5000/5000/96 x1.00 at most, 2000/2000/288 x3.00 at most, -/-/0 x0.00");
    row("read/pictures", Us(whole.busy.p50) + " n " + std::to_string(whole.busy.n) + " state " + std::to_string(whole.state) + " untimed " + std::to_string(a.untimedPasses()), "11000 n 479 state 8 untimed 0");

    // the last times: a full ring keeps its newest; the newest `keep` whatever their age; what was set aside keeps its age; no time <= 0
    {
        ms::Times<4> t(2); ms::Times<4>::Room x;
        for (int i = 1; i <= 6; ++i) t.add(i, i * ms::kSecond);
        t.add(0, 7 * ms::kSecond); t.add(std::nan(""), 7 * ms::kSecond);
        const auto list = [&](size_t n) { std::string s; for (size_t i = 0; i < n; ++i) s += Us(x[i]) + " "; return s; };
        row("times/last-n", list(t.since(0, x)) + "| " + list(t.window(24 * ms::kSecond, x)) + "| " + list(t.window(60 * ms::kSecond, x)), "6000 5000 4000 3000 | 6000 5000 4000 | 6000 5000 ");
        t.shift(20 * ms::kSecond);
        row("times/set-aside", std::to_string(t.count(43 * ms::kSecond)) + " " + Us(t.pct(0.5, 43 * ms::kSecond)), "4 4000");
        std::vector<double> v{ 4, 1, 3, 2 }, w = v, z = v;
        row("rank/nearest-upper-between", Us(ms::nearestRank(v.data(), 4, 0.5)) + " " + Us(ms::upperMedian(w.data(), 4)) + " " + Us(ms::quantile(z.data(), 4, 0.5)) + " " + Us(ms::nearestRank(nullptr, 0, 0.5)), "2000 3000 2500 -");
    }

    // what the PC was doing, in stretches of time: cold after a start, loaded / watched as the host says it, also late; resting while our work fills less than
    // half of a picture's time; what only the wall timed is a bound
    {
        ms::Account b; b.interval(41.7); b.start(At(100));
        const auto said = [&](uint64_t i, int64_t span = ms::kWindow) { const auto r = b.read(el::Sr, At(i), span); return Say(r) + " state " + std::to_string(r.state); };
        Play(b, 100, 24, 35, 2); std::string s = said(124); Play(b, 124, 72, 20, 2); s += " | " + said(196);
        row("state/cold-times-count-only-alone", s, "35000/35000/24 x1.00 state 4 | 20000/20000/48 x1.00 state 0");
        Play(b, 196, 24, 30, 2); b.during(ms::kWatched, At(196), At(208)); b.during(ms::kLoaded, At(202), At(204)); s = said(220);
        b.during(ms::kWatched, At(208), At(220)); s += " | " + said(220) + " | " + said(220, ms::kSecond / 2);
        row("state/watched-before-unwatched", s, "30000/30000/12 x1.00 state 17 | 30000/30000/24 x1.00 state 17 | 30000/30000/12 x1.00 state 16");
        Play(b, 220, 144, 5, 1); s = said(364, 3 * ms::kSecond); Play(b, 364, 96, 20, 2);
        row("state/resting-is-at-most", s + " | " + said(460, 2 * ms::kSecond) + " | " + said(460, 6 * ms::kSecond), "5000/5000/72 x1.00 at most state 8 | 20000/20000/48 x1.00 state 0 | 20000/20000/144 x1.00 at most state 8");
        // more stretches than are kept: the oldest go, no memory is taken; set aside they keep their age
        ms::Account m; const size_t held = tAllocations; for (uint64_t i = 0; i < 1000; ++i) m.during(ms::kLoaded, At(2 * i), At(2 * i + 1));
        const size_t took = tAllocations - held; const auto at = [&](uint64_t i) { return std::to_string(m.state(At(i))); };
        s = at(0) + at(1998); m.shift(At(11)); s += " " + at(1998) + at(2009); m.clear();
        row("state/fixed-memory-set-aside-cleared", std::to_string(took) + " allocations " + s + " " + at(2009), "0 allocations 01 01 0");
        b = {}; b.interval(41.7); Play(b, 124, 48, 20, 2);
        b.wall(el::Sr);
        row("state/wall-time-is-a-bound", Say(b.read(el::Sr, At(172), ms::kSecond)) + " | " + Say(b.read(el::FgNext, At(172), ms::kSecond)), "20000/20000/24 x1.00 at most | 2000/2000/72 x3.00");
    }

    // a picture counts whole or not at all: too many pieces, or too many pictures under way = no account, and it is counted; a stage timed on another device is in it
    {
        ms::Account c; std::string s;
        for (size_t i = 0; i < ms::Account::kSpans + 1; ++i) c.work(1, { int64_t(i) * 10, int64_t(i) * 10 + 5 });
        c.work(2, { 0, 40, true }); c.work(2, { 30, 50 }); c.beside(2, 0.001);
        for (uint64_t id : { 2, 1, 7 }) { const auto f = c.close(id, 0); s += std::to_string(f.busy) + "/" + std::to_string(f.graph) + "/" + std::to_string(f.span) + " "; }
        for (uint64_t id = 10; id < 11 + ms::Account::kOpen; ++id) c.work(id, { 0, 10 });
        s += std::to_string(c.close(10, 0).busy) + " "; s += std::to_string(c.close(11, 0).busy);
        row("close/whole-or-not", s + " untimed " + std::to_string(c.untimedPasses()), "60/50/50 0/0/0 0/0/0 0 10 untimed 2");
        // an element's own queue says whose work it is: the upscaler is the graph's, the host's removal of banding is not
        ms::Account h; h.add(el::Sr, 1, 0, 40); h.add(el::Deband, 1, 40, 60); const auto f = h.close(1, 0);
        row("close/the-graph-apart-from-the-host", std::to_string(f.busy) + "/" + std::to_string(f.graph), "60/40");
    }

    // what measuring may cost: over 0.1 ms, or over 0.5 % of a picture's time, one picture in four is timed, and every one again once it is cheap; one slow look is no reason
    {
        const auto share = [](const ms::Account& x) { int n = 0; for (uint64_t i = 0; i < 100; ++i) n += x.timed(i); return std::to_string(n) + " "; };
        ms::Account d; d.interval(41.7); std::string s;
        Play(d, 0, 96, 5, 2); d.time(el::Account, 9, At(96), ms::Side::Processor); Play(d, 96, 48, 5, 2); s += share(d);
        Play(d, 144, 192, 5, 2, 0.15); s += share(d); Play(d, 336, 480, 5, 2, 0.15); s += share(d); Play(d, 816, 480, 5, 2); s += share(d);
        ms::Account fast; fast.interval(4.2); Play(fast, 0, 96, 1, 0.2, 0.05); s += share(fast);
        row("own-cost/one-in-four", s, "100 25 25 100 25 ");
    }

    // a seek's first pairs at nearly twice the time (a cold optical flow: 7.8 ms, then 4.5) do not move its cost, not even its p95
    {
        ms::Account f; for (int i = 0; i < 48; ++i) f.time(el::Flow, 4.5, At(i));
        f.start(At(48)); for (int i = 48; i < 58; ++i) f.time(el::Flow, 7.8, At(i));
        row("cold/first-pairs-do-not-count", Say(f.read(el::Flow, At(58))), "4500/4500/48 x0.00");
    }

    // do the pictures come in time? 8 s at 24 fps, ms: due and ready after a common mark, asked after the hand-over before (kNo: not known), the film's step
    {
        constexpr double kNo = -1;
        const struct { const char* id; double due, ready, askAfter, filmStep; const char* want; } rows[] = {
            { "due/finished-before-it", 40, 30, kNo, 41.7, "in time" }, { "due/finished-after-it", 40, 45, kNo, 41.7, "too slow" },
            { "asked/left-idle", kNo, kNo, 10, 30, "in time" }, { "asked/never-idle-at-the-film's-speed", kNo, kNo, -5, 41.7, "in time" },
            { "asked/never-idle-and-behind", kNo, kNo, -5, 30, "too slow" }, { "asked/filling-its-store", kNo, kNo, -5, 80, "in time" },
            { "handed-over-only/behind", kNo, kNo, kNo, 30, "too slow" }, { "handed-over-only/at-the-film's-speed", kNo, kNo, kNo, 41.7, "in time" } };
        const auto say = [](ms::Keeps k) { return std::string(k == ms::Keeps::InTime ? "in time" : k == ms::Keeps::TooSlow ? "too slow" : "unknown"); };
        const auto play = [](ms::KeepingUp& k, const auto& r, double& wall, double& film, int pictures) {
            const auto at = [](double x) { return int64_t(std::llround(x * kMs)); };
            for (int i = 0; i < pictures; ++i, wall += 41.7, film += r.filmStep)
                k.note({ .due = r.due >= 0 ? at(wall - 40 + r.due) : 0, .asked = r.askAfter != kNo ? at(wall - 41.7 + r.askAfter) : 0, .ready = r.ready >= 0 ? at(wall - 40 + r.ready) : 0, .handoff = at(wall) }, at(film));
        };
        for (const auto& r : rows) { ms::KeepingUp k; double wall = 1000, film = 0; play(k, r, wall, film, 192); row((std::string("keeps-up/") + r.id).c_str(), say(k.read()), r.want); }
        // a start, a seek and a pause are left out: no answer before a whole window is over, and none that spans one
        ms::KeepingUp k; double wall = 1000, film = 100000; std::string s; const auto& slow = rows[4];
        play(k, slow, wall, film, 60); s += say(k.read()) + ", "; play(k, slow, wall, film, 60); s += say(k.read()) + ", ";
        film -= 60000; play(k, slow, wall, film, 60); s += say(k.read()) + ", "; wall += 60000; play(k, slow, wall, film, 60); s += say(k.read());
        row("keeps-up/start-seek-pause", s, "unknown, too slow, unknown, unknown");
    }
}
