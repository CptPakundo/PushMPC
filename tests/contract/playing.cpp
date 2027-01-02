// Module "playing": contract of logic/auto/step/playing.h, one table for every host. A film plays on a clock of the test's own; each host tells the object what it really can (the ways),
// and the same things have to follow: a film in time, one whose disk is slow, whose player asks late or whose window stands still gives nothing up; one whose work takes longer than
// its pictures does, never the user's own count; what went comes back at a seek, a pause, another speed and the user's change, and what then failed at once stays away.
#include "logic_test.h"
#include "../../logic/auto/step/failed.h"
#include "../../logic/auto/step/patience.h"
#include "../../logic/auto/step/playing.h"
#include <format>
#include <functional>
#include <ranges>

namespace {
using namespace pm; using step::PlayingFilm;
constexpr double kFps = 24, kFrame = 1 / kFps; constexpr int kMade = 5;

// how a host tells: numbers (the player asks for pictures by number), asked (it knows when), due (it knows when each is due), waits (it waits for a core's pictures, and how long), plan (it has Auto's)
struct Way { const char* id; bool numbers, asked, due, waits, plan; };
constexpr Way kWays[] = {
    { "mpv, the core", false, false, false, false, true }, { "mpv, the other engines", true, false, false, false, false },
    { "VapourSynth, the core", true, true, false, false, true }, { "VapourSynth, the other engines", true, true, false, false, false },
    { "the bridge: VLC and Kodi on the core", false, false, false, true, true }, { "VLC, the other engines", false, false, true, false, false }, { "Kodi, the other engines", false, false, false, false, false },
};
// what plays: work: our own time for a source picture, of that picture's time; source: how long the disk takes for one, of the same; asks: the player's own pace; held: so many
// seconds more our own calls hold the host for one, whatever the count: a full PC
struct Load { double work = 0.4, source = 0, asks = 1, held = 0; };

// a maker beside the player that leaves a pair when its time is over
struct Beside { const char* id; double ahead, picture, search; int each = 0; double stall = 0; int span = 1; bool late = false; double after = 0; };

struct Plays {
    const Way& way; PlayingFilm film; double t = 100, media = 0, due = 100.5, speed = 1, core = 0; int64_t n = 0; bool ours = true; Choice runs; std::vector<std::string> said;
    explicit Plays(const Way& w, bool own = false) : way(w), ours(!own)
    {
        runs.multiplier = kMade; film.Told([this](const std::string& s) { said.push_back(s); }); film.Open("a film", "visuals", t); film.Rate(kFps); film.Screen(120, false); film.Decided();
    }
    std::function<Choice(int, int, bool)> under = [this](int most, int, bool) { Choice c = runs; c.multiplier = most ? std::min(most, kMade) : kMade; c.predictedMs = 20.0 * c.multiplier; c.budgetMs = 45; return c; };   // a host's plan
    int K() const { return film.Most(kMade); }
    void Next(const Load& l)
    {
        const double frame = kFrame / speed, asked = std::max(t, due - 0.5 + (l.asks - 1) * frame); double work = l.work * frame * K() / kMade; const int k = K();
        t = asked + l.source * frame; const double from = t; t += l.held;   // the source first, then the engine
        if (way.waits) {   // the core works beside the player, one pair after the other; the host waits two and a half pictures for a pair, and what is given up is not caught up with for ever
            const double begin = std::max(core, from), until = from + 2.5 * frame; core = std::min(begin + work, from + 4 * frame);
            for (int i = 0; i < k; ++i) { const double ready = begin + l.held + work * (i + 1) / k; film.Came(ready <= until, t + frame * i / k, int64_t((media + frame * i / k) * 1e7), (std::max(t, std::min(ready, until)) - from) * 1000); }
        } else for (double told = from; const int i : std::views::iota(0, k)) {
            t = from + l.held + work * (i + 1) / k; const double at = due + frame * i / k; const int64_t when = int64_t(t * 1e7), m = int64_t((media + frame * i / k) * 1e7);
            pm_pacing p{ .handoff = when }; if (way.asked) p.asked = int64_t(asked * 1e7); if (way.due) p.due = int64_t(at * 1e7), p.ready = when;
            if (way.numbers) film.Handed(p, m, n, way.asked ? (t - told) * 1000 : -1); else film.Handed(p, m); told = t;
        }
        if (!way.waits && !(way.numbers && way.asked)) film.Worked((l.held + work) * 1000); if (!way.waits && !way.numbers) film.Source();
        if (way.plan) film.Look(t, runs, ours, [] {}, under);
        else film.Look(t, ours ? kMade : 1);
        media += frame; ++n; if (t > due + 1) due = t + 0.5; else due += frame;   // far behind: the player starts its clock again
    }
    void For(double seconds, const Load& l) { for (const double end = media + seconds; media < end;) Next(l); }
};
// An hour of a film without a break, in every host: how often the number of pictures changes, and what it is at the end. work, held: our work for a source picture with all its pictures, of its time, and the seconds
// something holds every tenth one up, by the film's time and the count that runs. The plan hosts plan again as they do (count.h PlanCount), by what the work took last; blind: by a plan that knows nothing of it
struct Hour { int moves = 0, k = kMade; std::vector<double> ups, downs; };
Hour Runs(const Way& way, const std::function<Load(double at, int k, const Hour&)>& load, bool own = false, bool blind = false, double seconds = 3600)
{
    Plays p(way, own); Hour h; double took = 0.4;
    const auto plan = [&](const Settings& s, const Running& r) {
        Choice c = p.runs; const int most = s.autoCap > 0 ? std::min(s.autoCap, kMade) : kMade; c.budgetMs = 0.85;
        for (c.multiplier = most; c.multiplier > std::max(1, r.countFloor) && (blind ? 0.4 : took) * c.multiplier / kMade > c.budgetMs; --c.multiplier) {}
        c.predictedMs = (blind ? 0.4 : took) * c.multiplier / kMade; return c;
    };
    p.under = [&](int most, int, bool beside) { Settings s; s.autoCap = most; return step::PlanCount({ .open = !beside }, p.runs, s, {}, plan); };
    while (p.media < seconds) {
        const Load l = load(p.media, p.K(), h); took = l.work; p.Next(l);
        if (way.plan && p.film.Moved()) { Settings s; s.autoCap = p.film.Cap(); p.runs = step::PlanCount(p.film.Happened(), p.runs, s, {}, plan); p.film.Decided(); }
        if (const int k = way.plan ? std::min(p.runs.multiplier, p.K()) : p.K(); k != h.k) { (k > h.k ? h.ups : h.downs).push_back(p.media); ++h.moves; h.k = k; }
    }
    return h;
}
}  // namespace

LOGIC_MODULE(playing)
{
    {   // an engine whose calls hang: out after the second time in a film, whether the player names it or not; another film, or another wish, is a new start. One that only failed: nothing is kept without a name
        for (const char* name : { "7", "" }) {
            step::FailedEngines<int> hung("no name"), failed; std::string why; const auto once = [&](auto& f) { f.Note(name, 1, "x", "hung"); return f.Out(name, 1, "x", why); };
            const bool one = once(hung), two = once(hung), other = hung.Out("8", 1, "x", why), wish = hung.Out(name, 2, "x", why), after = hung.Out(name, 1, "x", why); (void)once(failed); const bool plain = once(failed);
            CHECK_MSG(!one && two && !other && !wish && !after && plain == (*name != 0), "film '%s': out after one %d, after two %d, in another film %d, for another wish %d and then %d; only failed twice %d", name, one, two, other, wish, after, plain);
        }
    }
    {   // one that was to open again and did not: it rests for the pause, from wherever the film is by then, and has one more try. Neither that nor its failure before it is the other's second time
        constexpr int64_t kPause = step::FailedEngines<int>::kAgainUs; step::FailedEngines<int> f("no name"); std::string why; const auto is = [&](int64_t at) { return std::string(f.Out("", 1, "x", why) ? "out" : f.Rests("", 1, "x", at) ? "rests" : "may"); };
        f.Note("", 1, "x", "hung"); const std::string first = is(0); f.NotOpened("", 1, "x", "full", 5); const std::string got = first + " " + is(5) + " " + is(kPause + 4) + " " + is(kPause + 5) + " " + is(5 - kPause); f.NotOpened("", 1, "x", "full", kPause + 5); const std::string then = is(3 * kPause);
        CHECK_MSG(got == "may rests rests may may" && then == "out" && why.find("did not open again twice") != why.npos && !f.Rests("", 2, "x", kPause + 5) && !f.Out("", 2, "x", why), "it did not open again: %s, then %s (%s)", got.c_str(), then.c_str(), why.c_str());
    }
    // it comes back by itself, and does not go up and down (the user, 12-30 and 12-05)
    for (const Way& w : kWays) {
        const double minute = 60; std::string said; const auto say = [&](const char* what, const Hour& h) { said += std::format(", {} {} (x{})", what, h.moves, h.k); };
        const auto list = [](const std::vector<double>& v) { std::string s; for (const double x : v) s += std::format(" {:.0f}", x); return s; };
        const Hour stall = Runs(w, [](double at, int, const Hour&) { return Load{ 0.4, 0, 1, at > 600 && at < 600.3 ? 4.0 : 0 }; }); say("a stall", stall);
        CHECK_MSG(stall.ups.size() == 1 && stall.k == kMade && stall.ups[0] - stall.downs[0] < 2 * minute, "%s: a stall at 600 s: x%d after %d changes, down%s, up%s", w.id, stall.k, stall.moves, list(stall.downs).c_str(), list(stall.ups).c_str());
        const Hour busy = Runs(w, [](double at, int, const Hour&) { return Load{ at > 600 && at < 660 ? 1.6 : 0.4 }; }); say("a busy minute", busy);
        CHECK_MSG(busy.moves <= 3 && busy.k == kMade && busy.ups.back() > 660 && busy.ups.back() < 660 + 1.5 * minute, "%s: a busy minute from 600 s on: x%d after %d changes, down%s, up%s", w.id, busy.k, busy.moves, list(busy.downs).c_str(), list(busy.ups).c_str());
        const Hour opened = Runs(w, [](double at, int, const Hour&) { return Load{ at < 120 ? 6.0 : 0.4 }; }); say("opened on a full PC", opened);
        CHECK_MSG(opened.ups.size() == 1 && opened.k == kMade && opened.ups[0] > 120 && opened.ups[0] < 120 + 1.5 * minute, "%s: opened on a full PC, free after 120 s: x%d after %d changes, down%s, up%s", w.id, opened.k, opened.moves, list(opened.downs).c_str(), list(opened.ups).c_str());
        const Hour slow = Runs(w, [](double, int, const Hour&) { return Load{ 1.15 }; }); say("a little too slow for good", slow);
        CHECK_MSG(slow.moves <= 2 && slow.k < kMade, "%s: a little too slow: x%d after %d changes, down%s, up%s", w.id, slow.k, slow.moves, list(slow.downs).c_str(), list(slow.ups).c_str());
        const Hour later = Runs(w, [](double at, int, const Hour&) { return Load{ at > 600 ? 1.15 : 0.4 }; }); say("too slow from the tenth minute on", later);
        CHECK_MSG(later.moves <= 4 && later.k < kMade, "%s: too slow from 600 s on: x%d after %d changes, down%s, up%s", w.id, later.k, later.moves, list(later.downs).c_str(), list(later.ups).c_str());
        const Hour often = Runs(w, [](double at, int, const Hour&) { return Load{ std::fmod(at, 300) > 200 && std::fmod(at, 300) < 260 ? 1.6 : 0.4 }; }); say("a busy minute every five", often);
        CHECK_MSG(often.moves <= 16, "%s: a busy minute every five: %d changes, down%s, up%s", w.id, often.moves, list(often.downs).c_str(), list(often.ups).c_str());
        // each way back fails half a minute after it, so the wait grows; what the film has not given up does not come back, and a count of the user's never moves
        const Hour fails = Runs(w, [](double at, int k, const Hour& h) { return Load{ at > 600 && at < 610 ? 1.6 : k == kMade && !h.ups.empty() && at > h.ups.back() + 30 && h.ups.size() <= 3 ? 1.6 : 0.4 }; }); say("three ways back that fail", fails);
        bool grows = fails.ups.size() == 4 && fails.k == kMade; for (size_t i = 1; grows && i < 4; ++i) { const double wait = fails.ups[i] - *std::prev(std::ranges::lower_bound(fails.downs, fails.ups[i])), want = 60.0 * (1 << (i - 1)); grows = wait >= want - 1 && wait < want + 30; }
        CHECK_MSG(grows, "%s: three ways back fail: x%d, down%s, up%s", w.id, fails.k, list(fails.downs).c_str(), list(fails.ups).c_str());
        CHECK(Runs(w, [](double at, int, const Hour&) { return Load{ at > 600 && at < 660 ? 1.6 : 0.4 }; }, true).moves == 0);
        if (w.plan) { const Hour none = Runs(w, [](double at, int, const Hour&) { return Load{ at > 600 && at < 660 ? 1.6 : 0.4 }; }, false, true); say("a plan that knows nothing", none); CHECK_MSG(none.moves <= 4 && none.k == kMade, "%s: a plan that knows nothing: x%d, down%s, up%s", w.id, none.k, list(none.downs).c_str(), list(none.ups).c_str()); }
        std::printf("  %s, changes in an hour: %s\n", w.id, said.c_str() + 2);
    }
    const Load fits, heavy{ 1.6 }, disk{ 0.3, 1.5 }, stuck{ 0.3, 4 * kFps }, asks{ 0.3, 0, 1.4 }, held{ 0.3, 0, 1, 4 };
    for (const Way& w : kWays) {
        const auto stays = [&](const char* what, const Load& l) { Plays p(w); p.For(40, l); CHECK_MSG(p.K() == kMade && !p.film.Given(), "%s: %s: x%d (%s)", w.id, what, p.K(), p.said.empty() ? "" : p.said.back().c_str()); };
        stays("in time", fits); stays("the disk is slow", disk); stays("the disk takes four seconds a picture", stuck); stays("the player asks late", asks);
        { Plays p(w); for (int i = 0; i < 12; ++i) { p.For(3, fits); p.t += 2; p.due += 2; } CHECK_MSG(p.K() == kMade, "%s: the window stands still again and again: x%d", w.id, p.K()); }
        { Plays p(w, true); p.For(40, heavy); CHECK_MSG(p.K() == kMade, "%s: the user's own count: x%d", w.id, p.K()); }
        {   // a PC so full that our own calls take four seconds a picture: no pause of anybody's. The count goes down and stays down; a pause of the user's brings it back all the same
            Plays p(w); for (int i = 0; i < 40; ++i) p.Next(held); const int down = p.K(); int most = down; for (int i = 0; i < 20; ++i) p.Next(held), most = std::max(most, p.K());
            p.For(15, fits); const int still = p.K(); p.t += 4, p.due += 4, p.Next(fits);
            CHECK_MSG(down < kMade && most == down && still == down && p.K() == kMade, "%s: four seconds of our own work a picture: x%d, then x%d at most, in time again x%d, a pause of four seconds x%d", w.id, down, most, still, p.K());
        }
        // late: the count goes down until it fits; in time again it stays there at first (above: 20 s with time to spare); every break brings it back
        int late = 0;
        for (const char* const by : { "a seek", "a pause", "another speed", "the user's change", "the same film opened again" }) {
            Plays p(w); p.For(40, heavy); late = p.K(); const bool told = p.film.Moved() && p.film.Less(); p.film.Decided();
            p.For(1, fits); const int still = p.K();
            const std::string what = by; if (what == "a seek") p.film.Seek(p.t), p.n += 100; else if (what == "a pause") p.t += 5, p.due += 5, p.Next(fits); else if (what == "another speed") p.speed = 1.5, p.film.Speed(1.5, p.t);
            else if (what == "the user's change") p.film.User("visuals"); else p.film.Open("a film", "visuals", p.t);
            const step::Since since = p.film.Happened();
            CHECK_MSG(late >= 1 && late < kMade && told && still == late && p.K() == kMade && p.film.Due() && since.Free(), "%s: late x%d (told %d), in time again x%d, %s x%d (free %d)", w.id, late, int(told), still, by, p.K(), int(since.Free()));
            p.film.Decided(); CHECK(!p.film.Due());
        }
        {   // what came back and failed at once stays away for five minutes, also over a seek; another film knows nothing of it
            Plays p(w); p.For(40, heavy); p.film.Seek(p.t), p.n += 100; const int back = p.K(); p.For(9, heavy); const int again = p.K(); p.film.Seek(p.t), p.n += 100; const int barred = p.K(); PlayingFilm other = p.film; other.Open("another film", "visuals", p.t); const int fresh = other.Most(kMade); p.For(330, fits); p.film.Seek(p.t); const int after = p.K();
            CHECK_MSG(back == kMade && again < kMade && barred == again && fresh == kMade && after == kMade, "%s: back x%d, failed x%d, the next seek x%d, another film x%d, five minutes later x%d", w.id, back, again, barred, fresh, after);
        }
        std::printf("  %s: x%d, late x%d\n", w.id, kMade, late);
    }
    {   // a count that cannot change before the film is opened again (Fixed): it is owed, and the next filter opens with it once; the one after it has the count back
        Plays p(kWays[2]); p.film.Fixed("the clip's rate was declared to the player"); p.For(40, heavy); CHECK_MSG(p.K() == kMade && p.said.size() == 1 && p.said[0].find("from the next seek on: the clip's rate") != std::string::npos, "x%d, %d lines, %s", p.K(), int(p.said.size()), p.said.empty() ? "" : p.said.back().c_str());
        PlayingFilm next = p.film; next.Open("a film", "visuals", p.t); const int owed = next.Most(kMade); next.Decided(); next.Open("a film", "visuals", p.t + 60); CHECK_MSG(owed < kMade && next.Most(kMade) == kMade, "owed x%d, then x%d", owed, next.Most(kMade));
        next = p.film; next.Open("a film", "smoothness", p.t); CHECK(next.Most(kMade) == kMade);   // another preset: another rule
        next = p.film; next.Open("", "visuals", p.t); CHECK(next.Most(kMade) == kMade);              // a player that names no film
    }
    // the playing speed, where the pictures' times are the film's own (mpv, IINA, VapourSynth). work: our own time for a source picture, of that picture's time at normal speed; the player
    // takes a picture when its turn comes and not sooner, half a second ahead
    for (const auto& [what, speed, said, work, late] : { std::tuple{ "faster, too slow for it", 1.5, true, 0.9, true }, { "faster, in time", 1.5, true, 0.5, false }, { "slower, in time", 0.5, true, 1.6, false },
             { "slower and too slow even so", 0.5, true, 3.0, true }, { "slower, nobody says it", 0.5, false, 1.6, false }, { "normal, nobody says it, too slow", 1.0, false, 1.6, true }, { "faster, nobody says it", 1.5, false, 0.9, false } }) {
        step::KeptFilm film; double t = 100, due = 100.5;
        film.Play("", "visuals", kFps, 120, false, t, {}); film.Speed(said ? speed : 0, t);
        for (int64_t n = 0; n < int64_t(40 * kFps * speed); ++n) {
            t = std::max(t, due - 0.5); const int k = film.Most(kMade);
            for (int i = 0; i < k; ++i) { const double ms = work * kFrame * 1000 / kMade; t += ms / 1000; film.Worked(ms); film.Handed({ .handoff = int64_t(t * 1e7) }, int64_t((double(n) + double(i) / k) * kFrame * 1e7), n, kMade); }
            due = t > due + 1 ? t + 0.5 : due + kFrame / speed;
        }
        CHECK_MSG((film.Most(kMade) < kMade) == late, "the film plays at %.1fx (%s): x%d of x%d", speed, what, film.Most(kMade), kMade);
    }
    for (const auto& [known, of, seconds, down] : { std::tuple{ 1, 360, 180, false }, std::tuple{ 1, 240, 40, true }, std::tuple{ 2, 288, 40, true }, std::tuple{ 1, 72, 40, true }, std::tuple{ 8, 72, 40, true } }) {   // every picture late, and of most pairs nobody knows the work (VLC: none was made of them). One measured in fifteen seconds is a stall and says nothing, however long that goes on; one in ten, one or eight in every window (three seconds) are a slow PC
        PlayingFilm f; f.Open("a", "visuals", 100); f.Rate(kFps); f.Screen(120, false); f.Decided(); std::string said; f.Told([&](const std::string& line) { said = line; });
        for (int n = 0; n < seconds * int(kFps); ++n) { const double t = 100 + n * kFrame; const int64_t at = int64_t(t * 1e7); if (n % of < known) f.Worked(3000 * kFrame); f.Source(); f.Handed({ .due = at - 5000000, .ready = at, .handoff = at }, int64_t(n * kFrame * 1e7)); f.Look(t, kMade); }
        CHECK_MSG((f.Most(kMade) < kMade) == down, "late, the work of %d pairs in %d is known: x%d of x%d; %s", known, of, f.Most(kMade), kMade, said.c_str());
    }
    // who makes the pictures works beside the player, one pair after the other, and stops when a pair's time is over (film.h Whole). ahead: how long before its time a pair is asked for;
    // picture, search: our work, stall: one search in every `each` pairs takes so long; all in pictures of the film, span: what a pair lasts; after: ahead from the first stall on
    for (const auto& w : { Beside{ "in time", 5, .1, .1 }, Beside{ "asked for too late, a search held up now and then", -12, .1, .1, 24, 10 }, Beside{ "in time, a search held up now and then", 5, .1, .1, 24, 10 },
             Beside{ "in time until a search is held up, asked for too late from then on", 5, .1, .1, 24, 10, 1, false, -12 },
             Beside{ "asked for a little too late, drawings held for two", -1.5, .15, .2, 0, 0, 2 }, Beside{ "one picture takes three", 5, 3, .1, 0, 0, 1, true }, Beside{ "one picture takes six", 5, 6, .1, 0, 0, 1, true },
             Beside{ "the search alone takes more than there is", 5, .1, 1.3, 0, 0, 1, true }, Beside{ "four pictures take one and a half", 5, .375, .1, 0, 0, 1, true } }) {
        PlayingFilm f; f.Open("a", "visuals", 100); f.Rate(kFps); f.Screen(120, false); f.Decided(); std::string said; f.Told([&](const std::string& line) { said = line; }); double free = 0;
        for (int n = 0; n < 40 * int(kFps) / w.span; ++n) {
            const int k = f.Most(kMade), wanted = k * w.span - 1; const double span = w.span * kFrame, date = 100 + n * span, begun = std::max(free, date - (w.after && n >= w.each ? w.after : w.ahead) * kFrame), last = date + span * wanted / (wanted + 1), idle = n ? begun - free : 0;
            const double searched = begun + kFrame * (w.stall && n % w.each == w.each - 1 ? w.stall : w.search); int made = 0; double t = searched; std::vector<double> there;
            for (; made < wanted && t <= last; ++made) there.push_back(t += w.picture * kFrame);
            free = t; f.Pair({ wanted, made, (searched - begun) * 1000, (t - searched) * 1000, span * 1000, begun <= last, idle * 1000 });
            for (int i = 0; i < std::max(wanted, 1); ++i) { const double due = date + span * (i + 1) / (wanted + 1), at = i < made ? there[size_t(i)] : std::max(t, due + 1e-6); f.Handed({ .due = int64_t(due * 1e7), .ready = int64_t(at * 1e7), .handoff = int64_t(at * 1e7) }, int64_t(due * 1e7)); }
            f.Look(t, kMade);
        }
        CHECK_MSG((f.Most(kMade) < kMade) == w.late, "beside the player, %s: x%d of x%d; %s", w.id, f.Most(kMade), kMade, said.c_str());
    }
    {   // an engine that hangs (patience.h): the wait goes by what it has shown in this film, over the filter's rebuild at a seek, and never cuts what a sound one was seen to need
        step::Patience a("a film"); const double least = a.Ms(1000 / kFps), slow = a.Ms(5000);
        a.Busy(10); a.Busy(11); a.Moved(12.7); a.Moved(30); const double sound = a.Ms(1000 / kFps); a.Busy(40); a.Moved(43.5); const double shown = a.Ms(1000 / kFps); a.Busy(50); a.Moved(59, true);
        const step::Patience seek("a film"), another("another film"), none;
        CHECK_MSG(least >= 3500 && slow == 10000 && std::lround(sound) == 5400 && std::lround(shown) == 7000 && a.Ms(1000 / kFps) == shown && seek.Ms(1000 / kFps) == shown && another.Ms(1000 / kFps) == least && none.Ms(1000 / kFps) == least,
                  "least %.0f ms, pictures of 5 s %.0f, 2.7 s shown %.0f, 3.5 s shown %.0f, a start of 9 s %.0f, after a seek %.0f, another film %.0f", least, slow, sound, shown, a.Ms(1000 / kFps), seek.Ms(1000 / kFps), another.Ms(1000 / kFps));
    }
    {   // how long a call may take of an engine: until it has made a picture it starts (its shaders, its sessions), however many of the film's own it hands out before; then a picture's time; and
        // again after a seek or other settings, whose first call says nothing about a picture's
        const auto most = [](const step::CallTime& t) { return std::lround(t.Most()); }; step::CallTime t(kFps); const long at = most(t); t.Gave(false); t.Took(9000); const long own = most(t); t.Gave(true); const long made = most(t);
        t.Took(3000); const long slow = most(t); t.Starts(); const long again = most(t); t.Took(9000); t.Gave(true); const long then = most(t); step::CallTime none(kFps); for (int i = 0; i < 3; ++i) none.Gave(false); step::Started still; for (int i = 0; i < 6; ++i) still.Gave(false), still.Held(); const bool stood = !still; still.Gave(true);
        CHECK_MSG(at == 10000 && own == 10000 && made == 4000 && slow == 6000 && again == 10000 && then == 6000 && most(none) == 4000 && stood && still, "a call may take %ld ms at the start, %ld after one of the film's own pictures, %ld after a made one, %ld after one of 3 s, %ld after a seek, then %ld; an engine that makes none %ld; a film that stands still has not started it %d, its first made picture %d", at, own, made, slow, again, then, most(none), int(stood), int(bool(still)));
    }
    {   // one call that took long and came back counts as well as a wait; a shorter one changes nothing
        step::Patience a; a.Took(3000); a.Took(100); CHECK_MSG(std::lround(a.Ms(1000 / kFps)) == 6000, "a call of 3 s: %.0f ms", a.Ms(1000 / kFps));
    }
    {   // the screen: what it says at the open is no change, another one frees the count
        PlayingFilm f; f.Open("a", "visuals", 1); f.Screen(60, false); f.Decided(); f.Screen(60, false); CHECK(!f.Due()); f.Screen(120, false); CHECK(f.Due() && f.Happened().screen); f.Decided(); f.Screen(120, false, true); CHECK(f.Happened().screen);
    }
}
