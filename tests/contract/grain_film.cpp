// Module "grain_film": what the grain meter knows of a film: its memory on made-up blocks (logic/picture/grain_film.h), then drawn films (tests/support/grain_reel.h) through the feed and
// the worker (engines/grain/feed.h, worker.h) with an engine of the test's own that gives the worker all the time it wants. No GPU.
#include "logic_test.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>
#include "../../engines/grain/feed.h"
#include "../support/grain_reel.h"

namespace {
namespace gm = pushmpc::grainmeter; namespace re = grain_reel; using Word = gm::Film::Word; using logic_test::Fmt;
constexpr auto kLong = std::chrono::milliseconds(600000);
constexpr const char* kNames[] = {"measuring", "grain", "clean", "unsure"};

// ---- the memory alone ----
struct Memory {
    gm::Film film; int64_t t = 0; int places = 0; bool rest = false;
    // a round of the band around `light` with that grain: `each` blocks in a tile, no two tiles the same
    std::string Round(double grain, double light = 250, int each = 5)
    {
        const int64_t looks[] = {++t, ++t, ++t}; bool more = true; places = 0;
        for (int j = 0; more && j < gm::kTiles; ++j, ++places) { gm::Film::Blocks b;
            for (int64_t look : looks) for (int k = 0; k < each; ++k) { const double g = grain * (1 + 0.02 * double((look * 7 + j * 3) % 5 - 2)); b.push_back({g * g * gm::kKhp, 0.0f, 0.0, light, look, j}); }
            more = film.Place(b); }
        rest = film.End(); return Say();
    }
    std::string Say() const { const auto& s = film.Now(); return Fmt("%s %.1f %.1f", kNames[int(s.word)], s.level[1], s.level[2]); }
    void Fill(double grain) { for (int k = 0; k < 40 && film.Remembered() < gm::Film::kRemembers; ++k) Round(grain); }
};

// ---- a drawn film ----
struct Own final : gm::Buffers {   // the copies lie in normal memory; late: pictures a copy takes beyond the feed's own wait; never: a buffer that does not come back
    const uint16_t* picture = nullptr; std::vector<uint16_t> mem[gm::Feed::kBuffers]; int w = 0, open = 0, copies = 0, now = 0, late = 0, never = -1, copied[gm::Feed::kBuffers] = {}; bool fails = false;
    bool Make(const gm::Layout& l, int count) override { w = l.BufferW(); for (int k = 0; k < count; ++k) mem[k].assign(size_t(w) * size_t(l.BufferH()), 0); return true; }
    void Copy(int b, const gm::Box* x, int n) override { ++copies; copied[b] = now; for (; n--; ++x) for (int y = 0; y < x->h; ++y) std::copy_n(picture + size_t(x->y + y) * re::kW + x->x, x->w, &mem[b][size_t(x->toY + y) * size_t(w) + size_t(x->toX)]); }
    Back Open(int b, const uint8_t*& data, size_t& pitch) override
    { if (fails) return Back::Failed; if (b == never || now < copied[b] + late) return Back::NotYet; data = reinterpret_cast<const uint8_t*>(mem[b].data()); pitch = size_t(w) * 2; ++open; return Back::Open; }
    void Close(int) override { --open; }
};
struct Played { std::vector<gm::Film::Says> says; int copies = 0; std::string log; };   // what was known when each picture came
Played Play(const re::Reel& reel, bool seek = false, bool other = false)   // seek: every scene after a restart; other: behind which may be another film
{
    Played p; Own engine; std::mutex m; { gm::Feed feed(engine, [&](const std::string& l) { std::lock_guard g(m); p.log += l + "\n"; }, {}); int n = 0;
    for (size_t s = 0; s < reel.size(); ++s) for (int k = 0; k < reel[s].pictures; ++k, ++n) {
        const auto picture = re::Draw(reel, n); engine.picture = picture.data(); engine.now = n; feed.Next({re::kW, re::kH, gm::Sample::U16Codes, seek && !k, other && !k}); if (feed.Meter()) feed.Meter()->WaitIdleFor(kLong); p.says.push_back(feed.Now()); }
    p.copies = engine.copies; } if (engine.open) p.log += "a buffer stays open"; return p;
}
double Level(const gm::Film::Says& s) { return *std::max_element(s.level, s.level + gm::ref::NB); }
}  // namespace

LOGIC_MODULE(grain_film) {
    {   // known after the first round that has enough, no sooner than two places in three looks allow; then a round is short, and once the memory is full there is no hurry
        Memory m; CHECK_EQ(m.Round(4), std::string("grain 4.0 4.0")); CHECK(m.places == 2 && !m.rest); m.Fill(4); CHECK_MSG(m.rest && m.places == 2 && m.film.Remembered() == gm::Film::kRemembers, "%zu tiles", m.film.Remembered());
        Memory thin; for (int k = 0; k < 2; ++k) { CHECK_EQ(thin.Round(4, 250, 0), std::string("measuring 0.0 0.0")); } CHECK(thin.places == gm::kTiles && !thin.rest);   // looks that say nothing: all places are tried, and it goes on
    }
    {   // a clean scene in a film with grain keeps its picture from its first round on, and the next scene with grain has the film's levels at once; also after so long that the film counts as clean
        for (int clean : {1, 40}) { Memory m; m.Fill(4); CHECK_EQ(m.Round(0.3), std::string("grain 0.0 4.0")); CHECK(!m.rest); for (int k = 1; k < clean; ++k) m.Round(0.3);
            CHECK_EQ(m.Say(), std::string(clean == 1 ? "grain 0.0 4.0" : "clean 0.0 0.0")); m.Round(4); CHECK_EQ(m.Say(), std::string("grain 4.0 4.0")); }
    }
    {   // one scene with grain takes nothing out of a clean film; when it goes on it is the film (one that begins with a clean emblem)
        Memory m; m.Fill(0.3); CHECK_EQ(m.Say(), std::string("clean 0.0 0.0")); for (int k = 0; k < 4; ++k) CHECK_EQ(m.Round(4), std::string("clean 0.0 0.0"));
        int more = 0; while (more < 40 && m.film.Now().word == Word::Clean) { m.Round(4); ++more; } CHECK_MSG(more < 12 && m.Say() == "grain 4.0 4.0", "after %d more rounds: %s", more, m.Say().c_str());
    }
    {   // one odd round turns nothing over, however old the film is and however often one comes: beside a film with grain, beside a clean one, after a short other beginning and after one as long as the memory
        const auto odd = [](Memory& m, double own, double other, int agree) { std::string all; for (int k = 0; k < 10; ++k) { m.Round(other); all += kNames[int(m.film.Now().word)][0]; for (int n = 0; n < agree; ++n) { m.Round(own); all += kNames[int(m.film.Now().word)][0]; } } return all; };
        const std::string grainy(60, 'g'), clean(60, 'c');
        Memory title; title.Round(0.3); title.Fill(4); CHECK_EQ(odd(title, 4, 0.3, 5), grainy); CHECK_EQ(title.Say(), std::string("grain 4.0 4.0"));
        Memory logo; logo.Round(5); logo.Fill(0.3); CHECK_EQ(odd(logo, 0.3, 3.5, 5), clean); CHECK_EQ(logo.Say(), std::string("clean 0.0 0.0"));
        Memory late; late.Fill(0.3); for (int k = 0; k < 40 && late.film.Now().word != Word::Grain; ++k) late.Round(4); CHECK_EQ(odd(late, 4, 0.3, 5), grainy);
        Memory over; over.Fill(5); for (int k = 0; k < 40 && over.film.Now().word != Word::Clean; ++k) over.Round(0.3); CHECK_EQ(odd(over, 0.3, 2, 5), clean);
        Memory back; back.Fill(4); for (int k = 0; k < 20; ++k) back.Round(0.3); back.Round(4); CHECK_EQ(odd(back, 4, 0.3, 5), grainy);   // the quick way back is there once
        Memory old; old.Fill(4); for (int k = 0; k < 80; ++k) old.Round(0.3); CHECK_EQ(old.Round(4), std::string("clean 0.0 0.0"));   // ... and while the turn is fresh
    }
    {   // a clean film that opens with a grainy emblem in a light of its own: what the other bands have from it alone goes with the first clean round, all of it soon after, and it does not come back; the same where the film's own noise decides nothing
        const auto levels = [](const Memory& m) { const auto& s = m.film.Now(); return std::pair(int(std::count_if(s.level, s.level + gm::ref::NB, [](double v) { return v > 0; })), *std::max_element(s.level, s.level + gm::ref::NB)); };
        for (double own : {0.3, 1.5}) { Memory m; m.Round(5, 150); const int opened = levels(m).first; m.Round(own, 500); const int second = levels(m).first; int gone = 0, again = 0; for (int k = 2; k <= 40; ++k) { m.Round(own, 500); const bool on = levels(m).second > 0; if (!on && !gone) gone = k; again += on && gone; }
            CHECK_MSG(opened == gm::ref::NB && (own > 1 || second == 1) && gone && gone <= 5 && !again, "its own grain %.1f: %d bands at the emblem, %d a round later, none from round %d on, back in %d", own, opened, second, gone, again); }
        Memory dark; dark.Fill(4); for (int k = 0; k < 6; ++k) { dark.Round(0.3, 500); dark.Round(4); } CHECK_MSG(dark.film.Now().word == Word::Grain && dark.film.Now().level[1] > 3.9, "%s", dark.Say().c_str());   // a film whose light bands have none keeps losing it where it has
    }
    {   // two stocks with grain: the memory slides from one to the other without a rest, and levels stand all the while
        Memory m; m.Fill(4); int rounds = 0; bool on = true; do { m.Round(8); on = on && m.film.Now().level[1] >= 4; } while (!m.rest && ++rounds < 40); CHECK_MSG(on && rounds < 16 && m.film.Now().level[1] > 7.6, "%d rounds: %s", rounds, m.Say().c_str());
        Memory b; b.Fill(4); b.Round(5, 380); CHECK_EQ(b.Say(), std::string("grain 4.0 5.0"));   // a band of light the film had not shown yet
        Memory bar; bar.Fill(4); for (int k = 0; k < 8; ++k) bar.Round(0, 66, 100); CHECK_EQ(bar.Say(), std::string("grain 4.0 4.0")); CHECK(!bar.film.Of().b[0].decidable);   // black bars are no dark band without grain
    }
    {   // faint grain: nothing goes out for its first word, and there is no hurry; once the whole memory says so it is the film's. Beside a band without any it is none at all
        Memory m; CHECK_EQ(m.Round(2), std::string("measuring 0.0 0.0")); CHECK(m.rest); m.Fill(2); CHECK_EQ(m.Say(), std::string("grain 2.0 2.0"));
        Memory odd; for (int k = 0; k < 30; ++k) CHECK(odd.Round(k % 2 ? 2 : 0.3, k % 2 ? 250 : 380).rfind("grain", 0) != 0); CHECK_EQ(odd.Say(), std::string("clean 0.0 0.0"));
        Memory known; known.Fill(4); for (int k = 0; k < 40; ++k) known.Round(2); CHECK_EQ(known.Say(), std::string("grain 2.0 2.0"));   // a film known to have it goes on losing it where it is fainter
    }
    {   // is a piece worth the search: dark, bars around light, light; a cut inside the look, before or after its middle picture
        constexpr int kS = 256; auto flat = [&](int v) { return std::vector<uint16_t>(size_t(kS) * kS, uint16_t(v)); }; auto bars = flat(400); std::fill(bars.begin(), bars.begin() + kS * kS / 2, uint16_t(64));
        const auto dark = flat(64), light = flat(400), other = flat(460); auto of = [&](const std::vector<uint16_t>& a, const std::vector<uint16_t>& b, const std::vector<uint16_t>& c) { return gm::WorthOf<uint16_t>({a.data(), b.data(), c.data()}, kS, kS, kS); };
        const gm::Worth w[] = {of(dark, dark, dark), of(bars, bars, bars), of(light, light, light), of(other, light, light), of(light, light, other)};
        CHECK(w[0].lit == 0 && !w[0].Any() && w[1].lit == 8 && !w[1].Any() && w[2].lit == 16 && !w[2].other && w[3].other && w[4].other && !w[4].Any());
    }
    {   // drawn films. first: the picture by which levels stand; then they never go, whatever the scene (kept), and are the grain that was drawn
        struct Case { const char* name; re::Reel reel; int first; double grain; bool seek = false; };
        const Case cases[] = { {"one scene", {{150, 5}}, 30, 5}, {"a whipped camera", {{60, 5}, {40, 5, 500, 41}, {40, 5}}, 30, 5}, {"it begins with one", {{40, 5, 500, 41}, {60, 5}}, 75, 5},
            {"a cut every half second", {{12, 5}, {12, 5, 420}, {12, 5, 560}, {12, 5}, {12, 5, 400}, {12, 5}, {12, 5, 420}, {12, 5, 560}}, 45, 5}, {"a seek every half second", {{12, 5}, {12, 5, 420}, {12, 5, 560}, {12, 5}, {12, 5, 400}}, 45, 5, true},
            {"black, then a fade", {{40, 0, 64, 0, 0, true}, {80, 5, 500, 0, 24}}, 95, 5} };
        for (const Case& c : cases) { const Played p = Play(c.reel, c.seek); int first = -1, gone = 0; for (size_t k = 0; k < p.says.size(); ++k) { const bool on = Level(p.says[k]) > 0; if (on && first < 0) first = int(k); gone += first >= 0 && !on; }
            const double level = Level(p.says.back()); CHECK_MSG(first >= 0 && first <= c.first && !gone && level > 0.8 * c.grain && level < 1.25 * c.grain, "%s: levels from picture %d, gone in %d, at the end %.2f of %.1f\n%s", c.name, first, gone, level, c.grain, p.log.c_str()); }
        const Played clean = Play({{60, 0.5}, {40, 0.5, 420}, {40, 0.5, 560, 3}}); CHECK_MSG(std::none_of(clean.says.begin(), clean.says.end(), [](const auto& s) { return Level(s) > 0; }) && clean.says.back().word == Word::Clean, "%s", clean.log.c_str());
        const Played mixed = Play({{100, 5}, {260, 0.5, 420}, {40, 5, 560}}); const int off = int(std::find_if(mixed.says.begin() + 100, mixed.says.end(), [](const auto& s) { return s.level[2] == 0 && s.level[3] == 0; }) - mixed.says.begin());   // a clean scene in it
        CHECK_MSG(off <= 100 + int(gm::Worker::kRest) + 20 && Level(mixed.says[359]) == 0 && Level(mixed.says.back()) > 4, "off from picture %d, %.2f before its end, %.2f at the end\n%s", off, Level(mixed.says[359]), Level(mixed.says.back()), mixed.log.c_str());
        // a player that says nothing of which film it is: a gap, behind which another film without grain begins, or the same one goes on. It looks at once, and what is known stays in force until that says otherwise
        for (const bool other : {true, false}) { constexpr int kGap = 200, kLook = 60; const Played next = Play({{kGap, 5}, {130, 0.5, 420}}, true, other), same = Play({{kGap, 5}, {40, 5, 420}, {40, 5, 560}, {40, 5}}, true, other);
            const int gone = int(std::find_if(next.says.begin() + kGap, next.says.end(), [](const auto& s) { return s.level[2] == 0 && s.level[3] == 0; }) - next.says.begin()) - kGap, back = int(std::count_if(same.says.begin() + kGap, same.says.end(), [](const auto& s) { return Level(s) <= 0; }));
            CHECK_MSG((other ? gone < kLook : gone >= kLook) && !back, "behind a gap, another film told of %d: nothing goes out from picture %d on; the same film: %d pictures without its levels\n%s", other, gone, back, next.log.c_str()); }
        const Played still = Play({{300, 5}}); CHECK_MSG(still.copies < 100, "%d of 300 pictures were copied", still.copies);   // it rests once it knows
    }
    {   // the clock against a slow card: copies that come late are taken when they are there, one that never comes is given up, a failed read ends it in words; the caller's buffers are free afterwards
        const re::Reel reel{{90, 5}}; std::vector<std::vector<uint16_t>> film; for (int k = 0; k < 90; ++k) film.push_back(re::Draw(reel, k));
        auto run = [&](Own& e, int pictures) { gm::Feed f(e, [](const std::string&) {}, {}); int first = -1; for (int k = 0; k < pictures; ++k) { e.picture = film[size_t(k)].data(); e.now = k; f.Next({re::kW, re::kH, gm::Sample::U16Codes}); if (f.Meter()) f.Meter()->WaitIdleFor(kLong); if (first < 0 && Level(f.Now()) > 0) first = k; }
            return std::pair(first, f.Knows()); };
        Own late, never, lost; late.late = 9; never.never = 1; lost.fails = true; const auto l = run(late, 90), n = run(never, 90), x = run(lost, 20);
        CHECK_MSG(l.first > 0 && n.first > 0 && x.second == Word::Unsure && lost.copies < 10 && !late.open && !never.open && !lost.open, "late %d, never %d, lost %s after %d copies", l.first, n.first, kNames[int(x.second)], lost.copies);
    }
    {   // a size that cannot be measured is said at once and copies nothing; the next size is a film to be measured
        Own e; const std::vector<uint16_t> grey(960 * 400, 400); e.picture = grey.data(); gm::Feed f(e, [](const std::string&) {}, {}); f.Next({960, 400, gm::Sample::U16Codes}); const Word wide = f.Knows();
        const auto p = re::Draw({{1, 5}}, 0); e.picture = p.data(); f.Next({re::kW, re::kH, gm::Sample::U16Codes}); CHECK_MSG(wide == Word::Unsure && e.copies == 1 && f.Knows() == Word::Measuring, "%s, then %s, %d copies", kNames[int(wide)], kNames[int(f.Knows())], e.copies);
    }
    {   // the same looks say the same, however long the worker is held up between them: a busy PC only delays. Whoever waits for its end lifts it, once
        const re::Reel reel{{60, 3}}; std::string said[2]; int lifted = 0; std::vector<gm::Film::Blocks> none;
        for (int held : {0, 1}) { std::vector<std::vector<uint8_t>> data; const gm::Layout l = gm::LayoutOf(re::kW, re::kH, gm::Sample::U16Codes); std::atomic<bool> go{!held}; std::array<std::atomic<int>, gm::kLooks> back{};
            for (int k = 0; k < gm::kLooks; ++k) { auto& d = data.emplace_back(size_t(l.BufferW()) * size_t(l.BufferH()) * 2); for (int s = 0; s < gm::kSlots; ++s) { const auto p = re::Draw(reel, 3 * k + s); std::copy_n(reinterpret_cast<const uint8_t*>(p.data()), p.size() * 2, d.data() + size_t(s) * p.size() * 2); } }
            gm::Worker w([](const std::string&) {}, { [&] { go.wait(false); }, [&](std::thread& t) { lifted += t.joinable(); } }); for (int k = 0; k < gm::kLooks; ++k) w.Take(3 * k + 1, l, data[size_t(k)].data(), size_t(l.BufferW()) * 2, &back[size_t(k)]);
            go = true; go.notify_all(); w.WaitIdleFor(kLong); const auto s = w.Now(); for (double v : s.level) said[held] += Fmt("%.17g ", v); CHECK(std::all_of(back.begin(), back.end(), [](const auto& r) { return r == 1; }) && w.Wants() == gm::kLooks); }
        CHECK_EQ(said[0], said[1]); CHECK_EQ(lifted, 2);
    }
}
