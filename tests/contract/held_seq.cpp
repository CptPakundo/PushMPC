// The held-frame table's seeded runs (rule seq of tests/data/held.txt): subjects of the shared sequence runner (step_seq.h), one per owner.
// Each op is one step of a small model around the product's rule; a field counts over all seeds, a fault counter stays 0.
#include "step_seq.h"
#include "../../logic/picture/HeldFrames.h"
#include "../../logic/picture/HeldQueue.h"
#include "../../logic/picture/HoldDefer.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <initializer_list>
#include <map>
#include <memory>
#include <random>
#include <set>

namespace {
using namespace pushmpc::held;
using Tally = std::map<std::string, int>;

void Fields(SeqSubject& r, const std::shared_ptr<Tally>& n, std::initializer_list<const char*> names)
{
    for (const std::string name : names) r.fields[name] = [n, name] { return double((*n)[name]); };
}

// The hold compose deferred (HoldDefer.h) on a model of pushcore's batches: a pair a tick goes to the graph, a held one takes a
// snapshot slot or, with none free, is composed the old way; the GPU completes batches at random; the host polls each tick; a
// flush now and then drops what is queued.
struct Defer {
    struct Batch { uint64_t ready12; int slot; uint32_t outputs; };   // slot: the snapshot its compose still waits with, -1 none
    std::mt19937 rng;
    SnapshotRing ring{ 4 };
    std::deque<Batch> queue;
    std::set<int> unread;   // the slots whose compose was not issued yet
    uint64_t sent12 = 0, done12 = 0, value11 = 0;
    void Tick(Tally& n)
    {
        if (queue.size() < 6) {
            const bool held = rng() % 3 == 0;
            Batch b{ 0, -1, 2 + uint32_t(rng() % 3) };
            b.ready12 = sent12 += 1 + rng() % 2;
            if (held) {
                b.slot = ring.Acquire(sent12);
                ++n[b.slot < 0 ? "fallback" : "deferred"];
                if (b.slot >= 0) n["taken"] += !unread.insert(b.slot).second;
            }
            queue.push_back(b);
        }
        if (done12 < sent12 && rng() % 2) done12 += 1 + rng() % 2;
        done12 = std::min(done12, sent12);
        for (int k = 0; k < 4 && !queue.empty(); ++k) {
            Batch& b = queue.front();
            if (!HoldBatchReady(b.slot >= 0, done12, b.ready12)) break;
            if (b.slot >= 0) {
                n["early"] += done12 < b.ready12;
                ring.Composed(b.slot, ++value11);
                unread.erase(b.slot);
                b.slot = -1;
            }
            ++n["out"];
            if (--b.outputs == 0) queue.pop_front();
        }
        if (rng() % 97 == 0) {
            ++n["flushes"];
            queue.clear(); unread.clear(); ring.Release();
            for (int s = 0; s < int(ring.Size()); ++s) n["stuck"] += ring.Pending(s);
        }
    }
};

// The source repair's steps (HeldQueue.h) on a model of the graph loop: frames into an ingress ring as long as the queue's cap, so only
// IngressSlotQueued keeps the slot of the frame under repair; a frame's repair is its cascade's future ends, then itself; a step may
// have nothing to lay in; a flush drops everything.
struct Repair {
    static constexpr uint32_t kSlots = 12;
    struct Frame { uint32_t slot; uint64_t seq; };
    std::mt19937 rng;
    RepairSequence steps;
    std::map<uint64_t, Frame> waiting;
    std::deque<uint64_t> ready;
    std::set<uint64_t> ahead;   // repaired as a future end
    std::set<uint32_t> inUse;
    std::map<uint64_t, int> layIns;
    bool active = false;
    Frame job{};
    uint64_t nextSeq = 0, nextSlot = 0;
    bool Queued(uint32_t slot) const { return IngressSlotQueued(slot, std::deque<Frame>{}, waiting, active, job.slot); }
    void LayIn(Tally& n, uint64_t target)
    {
        if (rng() % 4 == 0) return;
        ++n["layins"];
        n["twice"] += ++layIns[target] > 1;
    }
    bool Finish(Tally& n)   // every step of the frame under repair in this pass, then the frame goes to the graph
    {
        uint64_t end = 0;
        int guard = 0;
        for (RepairSequence::Act a; guard < 64 && (a = steps.Next(end)) != RepairSequence::Act::Done; ++guard) {
            if (a == RepairSequence::Act::RepairOwn) LayIn(n, job.seq);
            else if (!ahead.count(end) && waiting.count(end)) { LayIn(n, end); ahead.insert(end); ++n["ends"]; }
        }
        if (guard == 64) { ++n["endless"]; return false; }
        n["open"] += steps.Active();
        ++n["sent"];
        inUse.erase(job.slot);
        active = false;
        return true;
    }
    void Tick(Tally& n, int pump)
    {
        if (waiting.size() < kSlots && rng() % 3 != 0) {
            const uint32_t slot = uint32_t(nextSlot % kSlots);
            if (!Queued(slot)) {
                n["taken"] += !inUse.insert(slot).second;
                ++nextSlot;
                waiting[nextSeq] = { slot, nextSeq };
                ready.push_back(nextSeq++);
            }
        }
        for (int k = 0; k < pump && rng() % 4 != 0; ++k) {
            if (active) { if (!Finish(n)) break; continue; }
            if (ready.empty()) break;
            const uint64_t seq = ready.front(); ready.pop_front();
            job = waiting.at(seq); waiting.erase(seq);
            active = true;
            if (ahead.erase(seq)) { steps.Start({}, false); continue; }
            std::vector<uint64_t> ends;
            for (uint64_t d = 1; d <= 3; ++d) if (rng() % 3 == 0) ends.push_back(seq + d);
            steps.Start(ends, rng() % 5 != 0);
        }
        if (rng() % 131 == 0) {
            ++n["flushes"];
            waiting.clear(); ready.clear(); ahead.clear(); inUse.clear();
            active = false;
            steps.Reset();
            n["stuck"] += steps.Active();
        }
    }
};

// The flash test's reads without a CPU wait (HeldFrames.h TransientReadMustWait, ReadTransientPair): frame f comes in at a tick, its two
// results 0 - 6 ticks later, the second never before the first; frame 20 is a discontinuity. Result = the frame's number.
struct Reads {
    static constexpr int kFrames = 60;
    static constexpr size_t kRing = 8;
    std::mt19937 rng;
    int ready1[kFrames] = {}, ready2[kFrames] = {}, reads[kFrames] = {}, tick = 0, in = 0, out = 0;
    TransientRead kept[kFrames];
    std::deque<int> queue;
    explicit Reads(uint32_t seed = 0) : rng(seed)
    {
        for (int f = 0; f < kFrames; ++f) { ready1[f] = f + int(rng() % 7); ready2[f] = ready1[f] + int(rng() % 3); }
    }
    void Tick(Tally& n, bool ahead)
    {
        if (out == kFrames) return;
        if (in < kFrames && queue.size() < size_t(kTransientLookahead) + 3) queue.push_back(in++);
        const bool nearDeadline = ahead && rng() % 11 == 0;
        while (!queue.empty()) {
            const int f = queue.front();
            const bool wait = TransientReadMustWait(false, nearDeadline, queue.size(), kRing), one = f >= 1 && f != 20, two = one && f >= 2;
            const auto read1 = [&](DiffStats& x, bool w) { if (!w && tick < ready1[f]) return false; ++reads[f]; x.valid = true; x.sumMean = uint64_t(f); return true; };
            const auto read2 = [&](DiffStats& x, bool w) { if (!w && tick < ready2[f]) return false; x.valid = true; x.sumQ = uint64_t(f); return true; };
            DiffStats d, d2;
            bool have2 = false;
            if (!ReadTransientPair(kept[f], one, f >= 2, wait, read1, read2, d, d2, have2)) break;
            n["waits"] += wait;
            n["wrong"] += d.valid != one || have2 != two || (one && d.sumMean != uint64_t(f)) || (two && d2.sumQ != uint64_t(f));
            n["reread"] += reads[f] != int(one);
            queue.pop_front();
            n["done"] += ++out == kFrames;
        }
        n["over"] += queue.size() > kRing / 2;
        ++tick;
    }
};

// One tick of that part of the queue: defer; repair pump=<steps the graph has room for at most: 3 ahead of the feed, 1 behind it>; reads
// [ahead] (the rule one interval ahead of the deadline, at random)
SeqSubject QueueSubject()
{
    struct S { Tally n; Defer defer; Repair repair; Reads reads; };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.seed = [s](uint32_t seed) {
        s->defer = {}; s->defer.rng.seed(seed);
        s->repair = {}; s->repair.rng.seed(seed * 7919u);
        s->reads = Reads(seed);
    };
    r.ops["defer"] = [s](SeqArgs&) { s->defer.Tick(s->n); return std::string(); };
    r.ops["repair"] = [s](SeqArgs& a) { s->repair.Tick(s->n, int(a.Num("pump"))); return std::string(); };
    r.ops["reads"] = [s](SeqArgs& a) { s->reads.Tick(s->n, a.Flag("ahead")); return std::string(); };
    Fields(r, { s, &s->n }, { "out", "early", "taken", "stuck", "flushes", "deferred", "fallback", "sent", "twice", "open", "endless", "layins", "ends", "wrong", "reread", "over", "waits", "done" });
    return r;
}

// The route gate's cadence lock (HeldFrames.h CadenceLock): live share=: one frame of live action, near-still by chance
SeqSubject LockSubject()
{
    struct S { Tally n; std::mt19937 rng; CadenceLock lock; };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.seed = [s](uint32_t seed) { s->rng.seed(seed); s->lock.Reset(); };
    r.ops["live"] = [s](SeqArgs& a) {
        std::uniform_real_distribution<double> chance(0, 1);
        s->n["locks"] += s->lock.Push(true, chance(s->rng) < a.Num("share"));
        ++s->n["pushed"];
        return std::string();
    };
    Fields(r, { s, &s->n }, { "locks", "pushed" });
    return r;
}

// The repeat the strict held test misses (HeldFrames.h RepeatCadence), one frame per step of a feed: pull every= [scale=] [plain]: 24 fps content
// drawn every so many film frames in 29.97, scale x the codes, plain without jitter; ease: native 30p motion that slows and speeds up; live:
// live action with cuts; still: a still shot's noise with a louder phase; threes: 30p on threes; gap: a discontinuity. Fields: taken (frames
// marked a repeat), since (of them since the gap), wrong (no repeat of the feed), repeats (of the feed), missed (of them)
SeqSubject CadenceSubject()
{
    struct S {
        Tally n;
        std::mt19937 rng;
        RepeatCadence cadence;
        std::lognormal_distribution<double> change{ 0.5, 0.6 };
        int frame = 0;
        double Any(double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); }
        double Jitter() { return Any(0.85, 1.15); }
        void Push(double mean, double over8, bool repeat = false)
        {
            DiffStats d;
            d.valid = true; d.cells = 129600; d.over[2] = uint32_t(over8); d.over[1] = d.over[2] * 2; d.over[0] = d.over[2] * 4;
            d.sumQ = uint64_t(mean * 16.0 * d.cells); d.sumMean = uint64_t(100.0 * 16.0 * d.cells);
            const bool took = cadence.Push(true, d, IsHeld(d));
            n["taken"] += took; n["since"] += took; n["wrong"] += took && !repeat; n["repeats"] += repeat; n["missed"] += repeat && !took;
        }
    };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.seed = [s](uint32_t seed) { s->rng.seed(seed); s->cadence.Reset(); s->change.reset(); s->frame = 0; };
    r.ops["pull"] = [s](SeqArgs& a) {
        const int every = int(a.Num("every")), f = int(std::floor(0.8 * (s->frame + 1))), before = int(std::floor(0.8 * s->frame));
        const double scale = a.Opt("scale", 1);
        const bool plain = a.Flag("plain");
        const auto jitter = [&] { return plain ? 1.0 : s->Jitter(); };
        if (every < 1) { a.bad = "every below 1"; return std::string(); }
        ++s->frame;
        if (f == before) s->Push(0.65 * scale * jitter(), 400 * jitter(), true);   // the pulldown repeat, with coding noise
        else if (f / every == before / every) s->Push(0.03 * jitter(), 0);          // a drawing held
        else s->Push(3.0 * scale * jitter(), 60000 * jitter());
        return std::string();
    };
    const auto feed = [&r, s](const char* name, void (*step)(S&, int)) { r.ops[name] = [s, step](SeqArgs&) { step(*s, s->frame++); return std::string(); }; };
    feed("ease", [](S& c, int f) { const double v = 0.4 + 2.6 * (0.5 + 0.5 * std::sin(f * 0.013)) * c.Jitter(); c.Push(v, 20000 * v); });
    feed("live", [](S& c, int f) { const double v = f % 120 == 0 ? 40.0 : c.change(c.rng); c.Push(v, 15000 * v); });
    feed("still", [](S& c, int f) { const double v = c.Any(0.4, 0.9) * (f % 5 == 0 ? 1.6 : 1.0); c.Push(v, 300 * v); });
    feed("threes", [](S& c, int f) { if (f % 3 == 0) c.Push(3.0 * c.Jitter(), 50000); else c.Push(0.02, 0); });
    r.ops["gap"] = [s](SeqArgs&) { s->cadence.Push(false, DiffStats{}, false); s->n["since"] = 0; return std::string(); };
    Fields(r, { s, &s->n }, { "taken", "since", "wrong", "repeats", "missed" });
    return r;
}
}   // namespace

const SeqSubjects& HeldSubjects()
{
    static const SeqSubjects subjects = {
        { "queue", QueueSubject },
        { "lock", LockSubject }, { "cadence", CadenceSubject } };
    return subjects;
}
