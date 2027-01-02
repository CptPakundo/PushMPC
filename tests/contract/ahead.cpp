// Module "ahead": reading a film ahead of the player (logic/picture/ahead_*.h): the loop of the program itself on an invented clock, film, decoder, network and player; whose doing a lost picture is;
// the word and which playing picture it is for; the bytes between the program, the player and the file.
#include "logic_test.h"
#include <cmath>
#include <functional>
#include <random>
#include "../../logic/picture/ahead_read.h"
#include "../../logic/picture/ahead_word.h"

namespace {
using namespace pm::ahead;
constexpr double kNever = 1e9;

// One evening on a PC that was made up. Times in seconds of the clock, places in seconds of the film
struct Evening {
    const char* id;
    double speed = 119;                      // pictures read a second
    double cold = 1800, card = 20, processor = 1100;   // ms a window takes: the first on the card, a later one, one on the processor
    double at = 0;                           // where the film stands at the start
    bool playing = true;
    double seekAt = kNever, to = 0;          // the clock of a seek, and where to
    double first = 0, afterSeek = 0;         // wanted: the first answer for the place that plays, at most so long after the start and the seek
    double answered = 0;                     // wanted: the share of the time after the first answer for which there is one
    bool onCard = true; int fails = 0;       // wanted at the end; its runs on the card fail from this one on (0: none)
    double key = 10, load = 2.7;             // a key picture every; the network can be asked after
    double lateAt = kNever, lateAgain = kNever, idle = 0; int lateBefore = 0;   // ... and again; pictures a second where it is in no hurry (0: as ever), as on a full PC; late ones before this film
    double opens = 0, loses = 0, hurt = 0; bool loadHurts = false; int costs = 0;   // the film is open only then; heaps of 1 to 5 pictures the player loses a second whoever reads, and while this program reads (loadHurts: and while its network loads, which nothing can stop); wanted: heaps lost by the reading at most
    double pauseAt = kNever, length = 1400, secs = 60;   // a picture shown late; the film is paused
    State end = State::Opening;              // wanted at the end; Opening: whatever comes
    bool gentle = false;
};
struct World {
    const Evening& e; Plan plan{ 0 }; Film film; bool onCard = true; int runs = 0;
    double t = 0, first = -1, sought = -1, have = 0, since = 0; int64_t read = 0; bool fresh = true, jumped = false;
    double busyUntil = -1; bool busy = false, ran = false; Ran out; Scan scan; State state = State::Opening; double onProcessor = 0, lastWait = 0; double readAt = -1; int lost = 0, taken = 0; std::mt19937 rnd{ 7 }; bool falseEnd = false, falseHurry = false; int hurries = 0; bool hurry = true; int64_t pictures = 0;
    explicit World(const Evening& x) : e(x)
    {
        t = x.opens;
        film = { 840'000, 840'000 + int64_t(x.length * 1e7), 417'083 };   // a file whose clock does not begin at 0, 23.976 pictures a second
        plan.Know(film, x.gentle); scan.Start(film);
    }
    double Place() const { const double run = std::min(t, e.pauseAt); return t >= e.seekAt ? e.to + (e.playing ? std::max(0.0, run - e.seekAt) : 0) : e.at + (e.playing ? run : 0); }
    int64_t Playing() const { return film.start + int64_t(Place() * 1e7); }
    void Go(double ms)   // the clock goes on, and it is looked every 10 ms whether the picture that plays has an answer
    {
        for (const double end = t + ms / 1000; t < end;) {
            const double step = std::min(0.01, end - t); t += step;
            if (!jumped && t >= e.seekAt) { jumped = true; since = t; }
            double& f = jumped ? sought : first;
            const bool is = scan.Find(Playing()).has_value();
            if (is && f < 0) f = t - since;
            if (is) have += step;
            if (Going()) { lost += Heap(e.loses * step); if (t - readAt < 0.05 || (e.loadHurts && !Ready())) { const int n = Heap(e.hurt * step); lost += n; taken += n > 0; } }
        }
    }
    int Heap(double chance) { const auto roll = [&] { return std::uniform_real_distribution<double>(0, 1)(rnd); }; constexpr double kMostAtOnce = 5; return roll() < chance ? 1 + int(roll() * kMostAtOnce) : 0; }
    bool Going() const { return e.playing && t < e.pauseAt; }
    // ---- ahead_read.h World
    double Now() const { return t * 1000; }
    bool Gone() const { return t >= e.secs; }
    Heard Listen() const { return { Playing(), 1, Going(), false, int(t >= e.seekAt), e.lateBefore + int(t >= e.lateAt) + int(t >= e.lateAgain) + lost }; }
    void Wait(double ms, Do::Why) { Go(busy && busyUntil > t ? std::min(ms, (busyUntil - t) * 1000 + 0.1) : ms); }
    bool Ready() const { return t >= e.load; }
    bool Seek(int64_t to)
    {
        Go(100);
        read = int64_t(std::floor(double(std::max<int64_t>(0, to - film.start)) / 1e7 / e.key) * e.key * 1e7) / film.picture;
        if (read * film.picture < int64_t(std::floor(double(std::max<int64_t>(0, to - film.start)) / 1e7 / e.key) * e.key * 1e7)) ++read;
        return true;
    }
    Got Read(Small& s)
    {
        readAt = t;
        Go(1000 / (e.idle && !hurry ? e.idle : e.speed));
        readAt = t;
        s.at = film.start + read++ * film.picture;
        s.rgb.fill(uint8_t(read % 200)); ++pictures;
        return s.at > film.end ? Got::End : Got::Picture;
    }
    void Ask(const Windows::Window& w, bool card)
    {
        for (size_t i = 1; i < w.size(); ++i) if (w[i]->at < w[i - 1]->at) falseEnd = true;
        runs += card; onCard = card; out = { {}, card, card && e.fails && runs >= e.fails, card ? (ran ? e.card : e.cold) : e.processor }; ran = ran || card; busy = true; busyUntil = t + out.ms / 1000;
        if (!card) onProcessor += out.ms / 1000;
    }
    bool Answer(Ran& r) { if (!busy || t < busyUntil) return false; busy = false; r = out; return true; }
    void Say(const Block& b) { scan.Add(b); }
    void Hurry(bool on)   // only while the film plays into a place with few answers
    {
        ++hurries; hurry = on;
        if (on && (!Listen().playing || plan.Lead(Listen()) >= Plan::kSafeS)) falseHurry = true;
    }
    void Say(const At& a) { state = a.state; if (state == State::Covered && !scan.Find(Playing())) falseEnd = true; }
};

const Evening evenings[] = {
    { .id = "from the beginning", .first = 5.5, .answered = 0.999 },
    { .id = "reads 40 a second", .speed = 40, .first = 9, .answered = 0.999 },
    { .id = "no faster than the film", .speed = 24, .first = 50, .answered = 0.9, .secs = 200 },
    { .id = "slower than the film: in stretches", .speed = 19, .first = 60, .answered = 0.5, .secs = 400 },
    { .id = "from the middle", .at = 604, .first = 6.5, .answered = 0.999 },
    { .id = "the card fails after its first runs: on the processor", .first = 5.5, .answered = 0.7, .onCard = false, .fails = 5 },
    { .id = "a seek, 9 s behind a key picture", .seekAt = 30, .to = 709, .first = 5.5, .afterSeek = 4, .answered = 0.9 },
    { .id = "the same, 40 a second", .speed = 40, .seekAt = 30, .to = 709, .first = 9, .afterSeek = 8, .answered = 0.8 },
    { .id = "a seek back to what was read", .at = 300, .seekAt = 30, .to = 310, .first = 6.5, .afterSeek = 0.1, .answered = 0.999 },
    { .id = "starts paused in the middle", .at = 300, .playing = false, .first = 7, .answered = 0.999, .secs = 30, .end = State::Ahead },
    { .id = "a seek while paused", .playing = false, .seekAt = 20, .to = 709, .first = 5.5, .afterSeek = 5, .answered = 0.8 },
    { .id = "paused before the first answer of a seek", .seekAt = 30, .to = 709, .first = 5.5, .afterSeek = 7, .answered = 0.8, .pauseAt = 32.1 },
    { .id = "a full PC: pictures late, 30 a second", .speed = 30, .cold = 4000, .card = 200, .first = 23, .answered = 0.6, .load = 6, .lateAt = 5, .secs = 120 },
    { .id = "a full PC: the player loses pictures as it starts and at a seek, and lost some in the film before", .seekAt = 30, .to = 709, .first = 5.5, .afterSeek = 6.5, .answered = 0.88, .lateAt = 1, .lateAgain = 32.6, .idle = 2, .lateBefore = 31 },
    { .id = "a full PC: a second film opens after 9 s, many were lost in the one before", .first = 14, .answered = 0.999, .idle = 2, .lateBefore = 97, .opens = 9 },
    { .id = "a full PC: one lost in mid-film, then a seek", .seekAt = 30, .to = 709, .first = 5.5, .afterSeek = 4.5, .answered = 0.9, .lateAt = 18, .idle = 20 },
    { .id = "a full PC: one lost in mid-film", .first = 5.5, .answered = 0.999, .lateAt = 9, .idle = 2, .secs = 120 },
    { .id = "a full PC: a player that loses some every 2 s, whoever reads", .first = 9, .answered = 0.9, .idle = 2, .loses = 0.5, .secs = 200 },
    { .id = "the same, every 20 s", .first = 9, .answered = 0.9, .idle = 2, .loses = 0.05, .secs = 200 },
    { .id = "a player that loses pictures by the reading alone, and lost many in the film before", .first = kNever, .lateBefore = 97, .opens = 9, .hurt = 4, .costs = 21, .secs = 600 },
    { .id = "the same, a seek in a long rest", .seekAt = 300, .to = 709, .first = 9, .afterSeek = 5, .hurt = 4, .costs = 42, .secs = 600 },
    { .id = "the same by all the program does, whose network loads for 8 s", .first = kNever, .load = 8, .hurt = 4, .loadHurts = true, .costs = 53, .secs = 600 },
    { .id = "one that loses some by itself and more by the reading", .first = 9, .loses = 0.2, .hurt = 4, .costs = 24, .secs = 600 },
    { .id = "a slow disk", .first = 5.5, .answered = 0.999, .gentle = true },
    { .id = "a short film to its end", .first = 5.5, .answered = 0.95, .length = 50, .secs = 50, .end = State::Covered },
    { .id = "a seek close to the end", .seekAt = 20, .to = 1380, .first = 5.5, .afterSeek = 4.5, .answered = 0.8, .secs = 39, .end = State::Covered },
};
}  // namespace

LOGIC_MODULE(ahead) {
    for (const Evening& e : evenings) {
        World w(e);
        const bool lives = ReadAhead(w, w.plan);
        const double after = e.seekAt < kNever ? w.sought : 0, share = w.have / (e.secs - std::max(0.0, w.first));
        const std::string says = logic_test::Fmt("%s: %d heaps lost by the reading; first %.1f s, after the seek %.1f s, answered %.3f, on the %s, state %d, lead %.0f s, %lld pictures read", e.id, w.taken, w.first, after, share, w.onCard ? "card" : "processor", int(w.state), w.plan.Lead(w.Listen()), static_cast<long long>(w.pictures));
        if (logic_test::Option("say") == "1") std::printf("  %s\n", says.c_str());
        CHECK_MSG(lives && !w.falseEnd, "%s: \"read to the end\" without an answer, or pictures out of their order", says.c_str());
        CHECK_MSG(!w.falseHurry && (w.hurries > 0 || !e.answered) && w.hurries < 12 + e.secs / (e.idle ? 4 : 20), "%s: %d times in a hurry or out of it", says.c_str(), w.hurries);
        CHECK_MSG(e.first == kNever || (w.first >= 0 && w.first <= e.first), "%s (wanted %.1f)", says.c_str(), e.first);
        CHECK_MSG(e.seekAt == kNever || (w.sought >= 0 && w.sought <= e.afterSeek), "%s (wanted %.1f)", says.c_str(), e.afterSeek);
        CHECK_MSG(share >= e.answered, "%s (wanted %.3f)", says.c_str(), e.answered);
        CHECK_MSG(w.taken <= e.costs, "%s (wanted %d)", says.c_str(), e.costs);
        CHECK_MSG(w.onCard == e.onCard, "%s", says.c_str());
        CHECK_MSG(e.end == State::Opening || w.state == e.end, "%s (wanted state %d)", says.c_str(), int(e.end));
        CHECK_MSG(w.plan.Lead(w.Listen()) <= Plan::kFarS + 5, "%s: read on with enough ahead", says.c_str());
    }
    {   // the last pictures, and a film shorter than a window: each answered once, in order
        for (const int n : { 1, 30, 50, 51, 75, 120, 333 }) {
            Windows w; w.Begin(0, { 0, kForever, 10 }); std::vector<int64_t> got; int windows = 0;
            const auto run = [&] { while (w.Has()) { Windows::Scores s{}; const auto v = w.Next(); for (size_t i = 0; i < s.size(); ++i) s[i] = float(v[i]->at) / 10 / 255; const Block b = w.Answered(s);
                CHECK(b.fresh == !windows++); for (const Picture& p : b.pictures) { CHECK_EQ(int(p.score), int(p.at / 10 % 256)); got.push_back(p.at); } } };
            for (int i = 0; i < std::min(n, 255); ++i) { Small s; s.at = i * 10; w.Push(s); run(); }
            w.End(); run();
            CHECK_MSG(got.size() == size_t(std::min(n, 255)) && std::is_sorted(got.begin(), got.end()), "%d pictures, %d answered", n, int(got.size()));
        }
    }
    {   // the word: at the peak alone, from kSure on, between neighbours
        const Film film{ 0, kForever, 100 }; Scan s; s.Start(film);
        const auto at = [](int i, double score) { return Picture{ i * 100, ToByte(float(score)), 0, 0 }; };
        s.Add({ true, { at(0, .9), at(1, .2), at(2, .61), at(3, .3), at(4, .59), at(5, .1), at(6, .7), at(7, .7), at(8, 0), at(9, .8) } });
        s.Add({ true, { at(12, .1), at(13, .9), at(14, 0) } });
        std::string got; for (int i = -1; i < 16; ++i) got += "-01"[int(WordOf(s, i * 100 + 20, i * 100 + 120))];
        CHECK_EQ(got, std::string("--01000100----1--"));   // not the first or the last of a run: what is beside it is not known
        CHECK(WordOf(s, 200, 400) == Word::Unknown); CHECK(WordOf(s, 200, 200) == Word::Unknown);
    }
    {   // which picture plays: a clock that begins elsewhere, a seek, another film; drawn on twos, and a still picture, which says nothing
        std::mt19937 rnd(7); std::uniform_real_distribution<float> u(0, 1);
        const Film film{ 14'000'000, kForever, 417'083 };
        for (const bool twos : { false, true }) for (const int64_t shift : { int64_t(0), film.start, film.start + 2 * film.picture, int64_t(-900'000) }) {
            Scan s; s.Start(film); Block b; std::vector<float> light(600);
            for (size_t i = 0; i < light.size(); ++i) light[i] = twos && i % 2 ? light[i - 1] : 0.3f + 0.2f * u(rnd);
            std::vector<float> change(600); for (size_t i = 1; i < 600; ++i) change[i] = twos && i % 2 ? 0.001f : 0.01f + 0.05f * u(rnd) * u(rnd);
            for (size_t i = 0; i < 600; ++i) b.pictures.push_back({ film.start + int64_t(i) * film.picture, 0, ToByte(light[i]), ChangeToByte(change[i]) });
            s.Add(b);
            Matching m; int64_t now = 5000; int seen = 0;
            for (size_t i = 200; i < 320 && !m.Found(); ++i, ++seen) { m.Saw({ b.pictures[i].at - shift, change[i] * (0.9f + 0.2f * u(rnd)), light[i] + 0.004f * u(rnd) }); m.Look(s, now += 1100); }
            CHECK_MSG(m.Found() && std::llabs(m.Shift() - shift) * 2 < film.picture, "twos %d, shift %lld: found %d, %lld, alike %.2f", int(twos), static_cast<long long>(shift), int(m.Found()), static_cast<long long>(m.Shift()), m.Alike());
            CHECK_MSG(seen <= 60, "%d pairs", seen);
            for (size_t i = 0; i < 200; ++i) m.Saw({ b.pictures[i].at - shift, u(rnd) * 0.2f, u(rnd) });   // another film plays
            m.Look(s, now += match::kCheckMs); CHECK(!m.Found());
        }
        Scan still; still.Start(film); Block b; for (int i = 0; i < 300; ++i) b.pictures.push_back({ film.start + i * film.picture, 0, 90, 0 });
        still.Add(b); Matching m; for (int i = 0; i < 100; ++i) m.Saw({ i * film.picture, 0, 0.35f }); m.Look(still, 9000); CHECK(!m.Found());
    }
    {   // the bytes: there and back, in pieces, torn
        Block b{ true, { { -5, 1, 2, 3 }, { 417'078, 255, 0, 9 }, { 834'161, 4, 5, 6 }, { 90'000'000'000, 7, 8, 9 } } }, got; Film f{ 84, 900, 41 }, gotFilm; Said gotSaid;
        CHECK(Unpack(Pack(b), got) && got == b); CHECK(Unpack(Pack(f), gotFilm) && gotFilm == f);
        CHECK(Unpack(Pack(Said{ State::Failed, "why" }), gotSaid) && gotSaid.state == State::Failed && gotSaid.text == "why");
        Heard h{ 77, 1.5, true, false, 3, 9 }, gotHeard; CHECK(Unpack(Pack(h), gotHeard) && gotHeard == h); h.rate = 0; CHECK(!Unpack(Pack(h), gotHeard));
        CHECK(!Unpack(std::string_view(Pack(b)).substr(0, 9), got)); CHECK(!Unpack(std::string_view("\x01\xff\xff\xff\xff\x0f", 6), got)); CHECK(!Unpack("\x20", gotSaid));
        Block even; for (int i = 0; i < 1000; ++i) even.pictures.push_back({ i * 417'083LL, 1, 2, 3 });
        CHECK_MSG(Pack(even).size() < 4020, "%d bytes", int(Pack(even).size()));
        const std::string all = Message(Kind::Film, Pack(f)) + Message(Kind::Block, Pack(b)); Kind k{}; std::string_view body;
        std::string_view v(all); CHECK(Take(v, k, body) == Took::One && k == Kind::Film); CHECK(Take(v, k, body) == Took::One && k == Kind::Block && body == Pack(b)); CHECK(v.empty() && Take(v, k, body) == Took::NotYet);
        v = std::string_view(all).substr(0, all.size() - 1); CHECK(Take(v, k, body) == Took::One); CHECK(Take(v, k, body) == Took::NotYet);
        std::string torn = all; torn[kHead + 1] ^= 1; v = torn; CHECK(Take(v, k, body) == Took::Torn);
    }
}
