// Module "step_facts": the tick's facts (pm::step::Facts, kWriters in logic/auto/step/move.h): every writer against the tick, in every
// interleaving and on real threads; no tick that judges sees a mixed view.
#include "logic_test.h"
#include "logic/auto/step/move.h"
#include <atomic>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace {
// R9: the model of the tick's facts. The product's owner (pm::step::Facts) with model types, a word and a post beside it. The writer stamps
// its pass k into everything its row writes ([ ] its scope, N the new graph = P post + W word, E the word alone, S swap, O old graph, F
// multiplier, M mode, L reloading; held = the whole row in the core lock's hold); the tick reads in the order of its string (g gate, w word,
// p post, f the facts before the lock, v try lock + check + the hold's facts). A tick whose check passed on values that disagree on k judged a
// mixed view. Planted: Still = a gate that never moves; split = the first write in a scope of its own (the word's scope is not the facts')
struct StillGate { StillGate(uint32_t) {} uint32_t load() const { return 0; } void fetch_add(uint32_t) {} void fetch_sub(uint32_t) {} };
struct FlagGate { std::atomic<uint32_t> v; FlagGate(uint32_t x) : v(x) {} uint32_t load() const { return v.load(); } void fetch_add(uint32_t n) { v.fetch_add(n); } void fetch_sub(uint32_t) { v.fetch_and(~255u); } };   // planted: the first closer clears it
struct FactsCase { const char* name; pm::step::Writer w; std::string_view tick; int plant; bool holds; int mode = 0; };   // the host's row (R10); plant: 1 Still, 2 split, 3 Flag; mode (R16): 1 a mode run nested in the row, 2 a second thread running the mode row
template <class Gate> struct FactsModel {
    using F = pm::step::Facts<uint32_t, uint32_t, Gate>;
    F f; std::atomic<uint32_t> word{ 0 }, post{ 0 }; std::atomic<bool> hold{ false };
    const FactsCase& c; const pm::step::WriterRow& row; std::string_view seq; int steps = 0;   // steps: the writer's of one pass (a letter each, N two: post, word; then the pass's end)
    uint32_t seen = 0, tw = 0, tp = 0, tf = 0, tm = 0; bool tl = false; long judged = 0, mixed = 0;
    explicit FactsModel(const FactsCase& c) : c(c), row(pm::step::kWriters[size_t(c.w)]), seq(row.seq) { Pass(0, [&] { ++steps; }); }   // pass 0: every fact of the row starts on one stamp (the owner's multiplier starts at 4)
    // R14: one pass of the writer is the product's runner over the host's row, stamping k; between() runs before each step and at the pass's end
    template <class Fn> void Pass(uint32_t k, Fn&& between)
    {
        const auto run = [&](size_t from, size_t to) {
            if (row.held) while (hold.exchange(true)) std::this_thread::yield();
            size_t i = 0;
            f.Run(c.w, [&](char a, typename F::Change& ch) {
                if (const size_t at = i++; at < from || at >= to) return; else if (at == 1 && c.mode == 1) Mode(k);   // nested: inside the row's scope, after its first write
                between();
                switch (a) {
                case 'N': ch.Open(); post = k; between(); word = k; break;
                case 'E': ch.Open(); word = k; break;
                case 'S': ch.swap = k & 1; break;
                case 'O': ch.old = k; break;
                case 'F': ch.mult = k; break;
                case 'M': ch.mode = k; break;
                default: ch.reloading = k & 1;
                }
            });
            if (row.held) hold = false;
        };
        if (c.plant == 2) run(0, 1);   // split: the first letter in a run of its own
        run(c.plant == 2, seq.size()); between();
    }
    void Mode(uint32_t k) { f.Run(pm::step::Writer::Mode, [&](char, typename F::Change& ch) { ch.mode = k; }); }
    void Tick(char a)
    {
        if (a == 'g') seen = f.Seen(); else if (a == 'w') tw = word; else if (a == 'p') tp = post;
        else if (a == 'f') { tf = f->mult; tm = f->mode; tl = f->reloading; }
        else {
            const bool locked = !hold.exchange(true);
            if (!pm::step::FactsMoved(seen, f.Seen())) {
                ++judged;
                uint32_t k = 0; int have = 0, par = -1; bool ok = true;
                const auto same = [&](uint32_t v) { if (!have++) k = v; else ok = ok && v == k; };
                const auto parity = [&](bool b) { if (have) ok = ok && b == bool(k & 1); else if (par < 0) par = b; else ok = ok && int(b) == par; };
                for (char l : seq) { if (l == 'N') { same(tw); same(tp); } else if (l == 'E') same(tw); else if (l == 'F') same(tf); else if (l == 'M') same(tm); else if (l == 'O' && locked) same(f->old); }
                for (char l : seq) { if (l == 'L') parity(tl); else if (l == 'S' && locked) parity(f->swap); }
                if (!ok) ++mixed;
            }
            if (locked) hold = false;
        }
    }
};
// every interleaving of one pass of the writer and one tick
template <class Gate> void FactsEvery(const FactsCase& c, long& mixed, long& judged, long& ran)
{
    const int nw = FactsModel<Gate>(c).steps, n = nw + int(c.tick.size());
    for (int mask = 0; mask < 1 << n; ++mask) {   // bit i set: slot i is the writer's next step, else the tick's
        int bits = 0; for (int i = 0; i < n; ++i) bits += mask >> i & 1;
        if (bits != nw) continue;
        FactsModel<Gate> m(c); int slot = 0; size_t ti = 0;
        const auto ticks = [&] { for (; slot < n && !(mask >> slot & 1); ++slot) m.Tick(c.tick[ti++]); ++slot; };   // the tick's slots up to the writer's next one
        m.Pass(1, ticks); ticks();
        ++ran; mixed += m.mixed; judged += m.judged;
    }
}
// R11: two real threads on the same model: one replays the row n times (pass k = 1..n), one ticks until the writer ends; fixed seed, seeded
// yields between the steps of both. R47: what the ticks see is made by ORDER, not by the scheduler: a pause = two whole ticks end while the
// writer waits (the second starts and ends inside it). Every pass ends in a pause (a judged tick per pass on a row that holds); an odd pass
// also pauses at one of its steps (k / 2 cycles through them: a tick inside every point of the scope); an even pass runs whole while the
// ticker is parked after one of its letters (k / 2 cycles through them). The second thread (R16) runs the mode row once at each pause's start
template <class Gate> void FactsThreads(const FactsCase& c, int n, uint32_t seed, long& mixed, long& judged)
{
    FactsModel<Gate> m(c); std::atomic<bool> done{ false }; std::atomic<long> ticks{ 0 }, modeAsk{ 0 }, modeRan{ 0 }; std::atomic<int> park{ 0 }, parkAt{ 0 };   // park: 1 asked, 2 parked, 3 let go
    const auto rnd = [](uint32_t& x) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; };
    const auto until = [](auto&& ok) { while (!ok()) std::this_thread::yield(); };
    const auto pause = [&] { const long a = c.mode == 2 ? ++modeAsk : 0; until([&] { return modeRan >= a; }); const long t = ticks + 2; until([&] { return ticks >= t; }); };
    std::thread writer([&] {
        uint32_t x = seed; const int tl = int(c.tick.size()) - 1;
        for (int k = 1; k <= n; ++k) {
            if (k % 2 == 0) { parkAt = 1 + k / 2 % tl; park = 1; until([&] { return park == 2; }); }
            int b = 0; m.Pass(uint32_t(k), [&] { if (k % 2 && b++ == k / 2 % m.steps) pause(); else if (!(rnd(x) & 3)) std::this_thread::yield(); });
            if (k % 2 == 0) park = 3;
            pause(); for (int i = rnd(x) & 31; i > 0; --i) std::this_thread::yield();
        }
        done = true;
    });
    std::thread second([&] { for (uint32_t k = 1; c.mode == 2 && !done;) if (modeRan < modeAsk) { m.Mode(k++); ++modeRan; } else std::this_thread::yield(); });   // R16
    for (uint32_t x = seed * 2654435761u + 1; !done; ++ticks)
        for (int i = 0, at = park == 1 ? parkAt.load() : -1; i < int(c.tick.size()); ++i) {
            if (i == at) { park = 2; until([&] { return park == 3; }); }
            m.Tick(c.tick[i]); if (!(rnd(x) & 3)) std::this_thread::yield();
        }
    writer.join(); second.join();
    mixed = m.mixed; judged = m.judged;
}
}  // namespace

LOGIC_MODULE(step_facts)
{
    // R9: every host writer of a tick fact against the tick, every interleaving: no judged tick has a mixed view, and some tick judges.
    // Below the line the plants: each must show a mixed view
    using pm::step::kTickFactsRead;
    using pm::step::Writer;
    std::vector<FactsCase> facts;
    for (size_t i = 0; i < std::size(pm::step::kWriters); ++i) facts.push_back({ "", Writer(i), kTickFactsRead, 0, true });   // R10: the host's own rows
    for (const FactsCase& p : {
        FactsCase{ "planted: the gate never moves: ", Writer::LateTakeOver, kTickFactsRead, 1, false },
        FactsCase{ "planted: the gate never moves, in a hold: ", Writer::Retire, kTickFactsRead, 1, false },
        FactsCase{ "planted: the word in a scope of its own, then the facts (the one bump of before: new view, old multiplier): ", Writer::LateTakeOver, kTickFactsRead, 2, false },
        FactsCase{ "planted: the multiplier in a scope of its own before the word (the reload before): ", Writer::Reload, kTickFactsRead, 2, false },
        FactsCase{ "planted: the tick reads the word before the gate: ", Writer::LateTakeOver, "wgpfv", 0, false },
        FactsCase{ "a mode run nested in: ", Writer::Reload, kTickFactsRead, 0, true, 1 }, FactsCase{ "a second thread writes the mode against: ", Writer::Reload, kTickFactsRead, 0, true, 2 },   // R16
        FactsCase{ "planted: a gate the first closer clears, a mode run nested in: ", Writer::Reload, kTickFactsRead, 3, false, 1 },
        FactsCase{ "planted: a gate the first closer clears, a second thread writes the mode against: ", Writer::Reload, kTickFactsRead, 3, false, 2 } }) facts.push_back(p);
    {   // R15: a scope whose writes change nothing never moves the gate; the first value that differs opens it, the scope's end closes it
        pm::step::Facts<uint32_t, uint32_t> f; const uint32_t g0 = f.Seen(); uint32_t same = 0, open = 0;
        f.Run(Writer::Retire, [&](char a, auto& ch) { if (a == 'O') ch.old = 0; else if (a == 'S') { same = f.Seen(); ch.swap = true; } else if (a == 'N') open = f.Seen(); });
        CHECK(same == g0 && open == g0 + 257 && f.Seen() == g0 + 256 && pm::step::FactsMoved(g0, f.Seen()) && f->swap && f->mult == 4);
    }
    {   // R18: two writers on ONE field. The reload's F step waits (a second thread stores the activation's 2 meanwhile), then names the 4 it found: the 4 is stored, the gate moved
        pm::step::Facts<uint32_t, uint32_t> f; const uint32_t g0 = f.Seen();
        f.Run(Writer::Reload, [&](char a, auto& ch) { if (a == 'F') { std::thread([&] { f.Run(Writer::Activate, [](char, auto& c) { c.mult = 2; }); }).join(); ch.mult = 4; } });
        std::printf("  step facts: two writers on the multiplier: stored %u, gate %u -> %u\n", uint32_t(f->mult), g0, f.Seen());
        CHECK(f->mult == 4 && f.Seen() == g0 + 512);
    }
    for (const FactsCase& w : facts) {
        long mixed = 0, judged = 0, ran = 0, tMixed = 0, tJudged = 0;
        const auto both = [&]<class Gate>(std::type_identity<Gate>) { FactsEvery<Gate>(w, mixed, judged, ran); FactsThreads<Gate>(w, 2000, 13, tMixed, tJudged); };   // R11: the same row on real threads, 2000 passes, seed 13
        if (w.plant == 1) both(std::type_identity<StillGate>{}); else if (w.plant == 3) both(std::type_identity<FlagGate>{}); else both(std::type_identity<std::atomic<uint32_t>>{});
        std::printf("  step facts: %s%s: %ld of %ld interleavings judged, %ld mixed\n", w.name, pm::step::kWriters[size_t(w.w)].where, judged, ran, mixed);
        CHECK(ran > 0 && judged > 0 && ((mixed == 0) == w.holds || w.mode == 2));   // a second thread's row has one writer in the interleavings: only its threads judge it
        std::printf("  step threads: %s%s: %ld ticks judged, %ld mixed\n", w.name, pm::step::kWriters[size_t(w.w)].where, tJudged, tMixed);
        CHECK(tJudged > 0 && (tMixed == 0) == w.holds);
    }
}
