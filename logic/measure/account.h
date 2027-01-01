// logic/measure/account.h - what each running element costs, kept all the time in one format by every engine that makes pictures: the Windows core,
// the Vulkan and the processor engine, and whatever comes next. An engine says add() when a time is there and close() when a picture has nothing
// left to come; whoever decides or shows something reads. Figures only: no rule of Auto lives here. Pure: no OS, no GPU, no clock of its own (every
// time is 100 ns on the machine's monotonic clock and comes in). Its memory is taken once, when the account is made: nothing is allocated per
// picture. The times themselves are kept, not a histogram of them: a plan read from buckets would not be the plan read from the times.
// Contract: tests/contract/account.cpp
#pragma once
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include "../../base/ring.h"
#include "pacing.h"
#include "robust.h"

namespace pm::measure {

inline constexpr int64_t kSecond = 10000000;   // of this file's times
inline constexpr int64_t kWindow = 20 * kSecond;   // what a figure looks back on, where its reader names nothing else
inline constexpr double kHigh = 0.95;

// ------------------------------------------------------------------------------------------------ the elements
// What can run for a picture: a role (the upscaler), not the method that fills it: the plan says which one does. Hosts of the core get these
// numbers (PushCoreStageSpan.stage, PushCoreElementCost.element): a new row goes to the end, none is taken out.
namespace element {
enum Element : int {
    Color, Sr, Flow, FgBatch, Fg1, VideoHdr,
    Unstaged,                                 // the graph's execution span minus its measured stages: queue waits and unmarked passes
    HeldTest, FlashTest,                      // the test for a repeated picture and the flash test, per tested picture
    Compose, ComposeLine, ComposeFlash, ComposeMask,   // the hold compose per composed pair, and by what the pair carried
    Repair,                                   // the source repair's work per repaired picture
    FgNext,                                   // each further made picture of a group (Fg1: the first, with the hand-off wait)
    Curve,                                    // the HDR output curve per curved output
    Deband, Nr, Grain,
    CutGuard,                                 // the cut guard's test of a pair: inside the first made picture (VFG) or before frame generation
    Ingress,                                  // the source picture's way into the engine
    Logo, Subtitle,                           // what stands still over a moving picture
    StatusText, PictureLook,                  // the painter of the status box; what is measured on a picture to know its kind
    Account,                                  // this account's own time
    Export,                                   // a finished picture's way out on the card
    CopyIn, MotionFit, CopyOut,               // the processor's own work of an engine outside its jobs on the card
    Player,                                   // the player's own drawing, where it is ours
    GrainBack,                                // grain put back, per shown picture
    Vision,                                   // Colour vision assist, per shown picture
    Count
};
// queue: whose time stamps a span of it has. parent: the element whose span holds this one's (-1 = none). inLine: the core's "stage cost" line names
// it. name: that line's (the harness reads it: keep it stable)
enum class Queue : uint8_t { Graph, Host, Processor };   // the engine's own queue on the card; its host's; none
struct Row { const char* name; Queue queue; int parent = -1; bool inLine = false; };
inline constexpr Row kRows[] = {
    { "color", Queue::Graph, -1, true }, { "sr", Queue::Graph, -1, true }, { "flow", Queue::Graph, -1, true }, { "fgBatch", Queue::Graph, -1, true },
    { "fg1", Queue::Graph, FgBatch, true }, { "videoHdr", Queue::Graph, -1, true }, { "unstaged", Queue::Graph, -1, true },
    { "heldTest", Queue::Host, -1, true }, { "flashTest", Queue::Host, -1, true }, { "compose", Queue::Host, -1, true },
    { "composeLine", Queue::Host, -1, true }, { "composeFlash", Queue::Host, -1, true }, { "composeMask", Queue::Host, -1, true },
    { "repair", Queue::Graph, -1, true }, { "fgNext", Queue::Graph, FgBatch, true }, { "curve", Queue::Graph, -1, true }, { "deband", Queue::Host, -1, true },
    { "nr", Queue::Graph }, { "grain", Queue::Host }, { "cutGuard", Queue::Graph, Fg1, true }, { "ingress", Queue::Host }, { "logo", Queue::Graph },
    { "subtitle", Queue::Graph }, { "statusText", Queue::Processor }, { "pictureLook", Queue::Processor }, { "account", Queue::Processor },
    { "export", Queue::Graph }, { "copyIn", Queue::Processor }, { "motionFit", Queue::Processor }, { "copyOut", Queue::Processor }, { "player", Queue::Host },
    { "grainBack", Queue::Graph, -1, true }, { "vision", Queue::Graph },
};
static_assert(std::size(kRows) == Count, "a row per element");
}  // namespace element
using element::Element;

// whose time: the card's, or the processor's own work for the same element (recording a job, painting); waiting is neither
enum class Side : uint8_t { Card, Processor };

// ------------------------------------------------------------------------------------------------ the last times of one thing
// The last N times in ms, each with when it came. A reader names what counts: the newest `span`, and whatever their age the newest `keep` (the last
// known cost stays usable). What is not > 0 is no measurement
template <size_t N> class Times {
public:
    using Room = std::array<double, N>;   // a reader's own, on its stack
    explicit Times(size_t keep = 0, int64_t span = kWindow) : keep_(keep), span_(span) {}
    void add(double ms, int64_t at) { if (ms > 0 && std::isfinite(ms)) ring_.push({ at, ms }); }
    size_t since(int64_t from, Room& to, size_t keep = 0) const   // the times from `from` on, newest first
    {
        size_t n = 0;
        for (size_t i = ring_.size(); i-- > 0 && (n < keep || ring_[i].at >= from);) to[n++] = ring_[i].ms;
        return n;
    }
    template <class F> void each(int64_t from, F&& f) const { for (size_t i = ring_.size(); i-- > 0 && ring_[i].at >= from;) f(ring_[i].at, ring_[i].ms); }   // newest first
    size_t window(int64_t now, Room& to) const { return since(now - span_, to, keep_); }
    uint32_t count(int64_t now) const { Room x; return uint32_t(window(now, x)); }
    double pct(double q, int64_t now) const { Room x; const size_t n = window(now, x); return nearestRank(x.data(), n, q); }
    bool empty() const { return ring_.empty(); }
    int64_t oldest() const { return ring_.empty() ? 0 : ring_.front().at; }
    void clear() { ring_.clear(); }
    void shift(int64_t by) { for (auto& t : ring_) t.at += by; }   // set aside for that long: the times keep their age
private:
    struct Timed { int64_t at; double ms; };
    Ring<Timed, N> ring_;
    size_t keep_; int64_t span_;
};

// ------------------------------------------------------------------------------------------------ one picture
// one piece of our work on a picture, whichever queue it ran on; graph = the frame graph's own work (the hosts count the passes beside it, the
// held-frame tests, the hold compose and the repair, at their own cost)
struct WorkSpan { int64_t begin = 0, end = 0; bool graph = false; };

// The closed account of one picture: busy = the union of its spans (a part inside its stage, or two queues at once, counts once), graph = the same
// over the graph's own; span = first begin to last end; what is left of it is waiting. All 0: not measured
struct FrameAccount { int64_t span = 0, busy = 0, graph = 0; };

// s[0..n) is sorted in place. beside: a stage that ran on another device and was timed there: no begin and end in our time, so it counts whole
inline FrameAccount CloseAccount(WorkSpan* s, size_t n, int64_t beside = 0)
{
    n = size_t(std::remove_if(s, s + n, [](const WorkSpan& x) { return x.end < x.begin; }) - s);   // not an interval: the mark was never written
    FrameAccount a;
    if (!n) return a;
    std::sort(s, s + n, [](const WorkSpan& x, const WorkSpan& y) { return x.begin < y.begin; });
    a.busy = a.graph = beside;
    int64_t all = s[0].begin, graph = all;   // counted up to here
    const auto add = [](int64_t& sum, int64_t& upTo, const WorkSpan& x) { if (x.end > upTo) { sum += x.end - std::max(x.begin, upTo); upTo = x.end; } };
    for (size_t i = 0; i < n; ++i) { add(a.busy, all, s[i]); if (s[i].graph) add(a.graph, graph, s[i]); }
    a.span = all - s[0].begin;
    return a;
}

// ------------------------------------------------------------------------------------------------ the account
// what the PC was doing while the times were taken: a figure is kept with it. Each is a stretch of time (Account::during), so an answer that comes late
// (who else used the card) still stands with the times it is about
enum State : uint32_t {
    kLoaded = 1,    // other programs used this card (the host says it)
    kBattery = 2,
    kCold = 4,      // the first seconds after a start: caches, clocks and the first batches (the first pairs of an optical flow take nearly twice as long)
    kResting = 8,   // our work fills little of a picture's time: such a card lowers its clock, so every figure is "at most this much"
    kWatched = 16,  // somebody looked whether other programs used the card; without it nobody knows
};
// declared, not measured (to be tuned in the test pass). Cold: the grace of the step rules after an activation (step/window.h graceStart, 8 windows
// of 250 ms). Resting: below half of a picture's time nothing asks the card for its full clock
inline constexpr int64_t kColdFor = 2 * kSecond;
inline constexpr double kRestingShare = 0.5;
// what measuring may cost per picture on the processor: the less of the two; over it one picture in kSparse is timed (the accepted design, 1.6)
inline constexpr double kOwnMostMs = 0.1, kOwnMostShare = 0.005;
inline constexpr uint64_t kSparse = 4;

// A figure is taken from the times whose state is good: not cold, and looked at for other programs. Only where the window has none of them it is taken
// from the others; a reader for whom the good ones are too few (anyWarm) has it from all that are not cold, looked at or not. state says what the times it
// was taken from have: kWatched only where all of them do, each of the others where one does
struct Reading {
    double p50 = -1, p95 = -1;   // ms each time it ran; < 0 = not measured
    uint32_t n = 0;              // how many times
    double perPicture = 0;       // times it ran per source picture
    bool atMost = false;         // an upper bound: the engine has only the wall's time of it, or the card was resting
    uint32_t state = 0;
};
struct PictureReading { Reading busy, graph, span; uint32_t state = 0; };   // p50 / p95 per closed picture; span - busy = waiting; state: busy's

class Account {
public:
    static constexpr size_t kTimes = 480;      // of one element: 20 s at 24 pictures a second
    static constexpr size_t kOpen = 8, kSpans = 128;   // pictures under way at once, and pieces of work of one: only bounds, what does not fit is counted (untimed)
    using Window = Times<kTimes>;

    Account() : mem_(std::make_unique<Memory>()) {}

    void start(int64_t now) { during(kCold, now, now + kColdFor); }   // a film, a seek, a new graph: what was measured before still counts, the first times after it do not
    // the PC was in that state from .. to; a stretch that meets one of the same state makes it longer
    void during(uint32_t state, int64_t from, int64_t to)
    {
        if (to <= from) return;
        if (Stretch* x = mem_->states.find([&](const Stretch& y) { return y.state == state && from <= y.to && to >= y.from; })) { x->from = std::min(x->from, from); x->to = std::max(x->to, to); }
        else mem_->states.push({ from, to, state });
    }
    void clear() { for (auto& side : mem_->times) for (auto& t : side) t.clear(); for (Window* w : { &mem_->busy, &mem_->graph, &mem_->span }) w->clear(); mem_->open.clear(); mem_->states.clear(); }
    void shift(int64_t by)
    {
        for (auto& side : mem_->times) for (auto& t : side) t.shift(by);
        for (Window* w : { &mem_->busy, &mem_->graph, &mem_->span }) w->shift(by);
        for (Stretch& x : mem_->states) { x.from += by; x.to += by; }
    }
    void interval(double ms) { intervalMs_ = ms; }         // one source picture's time at the playing speed
    void wall(Element e, Side side = Side::Card) { wall_[size_t(side)] |= 1ull << e; }   // only the wall's time of it is known

    // --- what an engine says. begin, end: one clock
    void add(Element e, uint64_t picture, int64_t begin, int64_t end, Side side = Side::Card)
    {
        time(e, double(end - begin) / 1e4, end, side);
        if (side == Side::Card) work(picture, { begin, end, element::kRows[e].queue == element::Queue::Graph });
    }
    // its parts, for an engine whose times are not all spans: the time of an element alone, and a piece of work of a picture alone
    void time(Element e, double ms, int64_t at, Side side = Side::Card) { if (e >= 0 && e < element::Count) mem_->times[size_t(side)][size_t(e)].add(ms, at); }
    void work(uint64_t picture, const WorkSpan& s) { Picture& p = open(picture); if (p.n < kSpans) p.work[p.n++] = s; else p.whole = false; }
    void beside(uint64_t picture, double ms) { if (ms > 0) open(picture).beside += int64_t(ms * 1e4); }
    void untimed(uint64_t passes = 1) { untimed_ += passes; }   // a pass that ran without a time stamp (no query was free)
    // nothing of this picture is left to come. `pace` is the one pacing record (pacing.h), as far as the route knows it; `now` = when it closed.
    // A picture whose work did not all fit has no account: a part of it would read as a cheap picture
    FrameAccount close(uint64_t picture, int64_t now, const pm_pacing& pace = {})
    {
        FrameAccount a;
        if (Picture* p = mem_->open.find([&](const Picture& x) { return x.id == picture; })) {
            if (p->whole) a = CloseAccount(p->work.data(), p->n, p->beside); else ++untimed_;
            p->id = kGone;
            while (!mem_->open.empty() && mem_->open.front().id == kGone) mem_->open.pop();
        }
        if (a.busy) { mem_->busy.add(double(a.busy) / 1e4, now); mem_->graph.add(double(a.graph) / 1e4, now); mem_->span.add(double(a.span) / 1e4, now); }
        ++closed_; last_ = pace;
        if (closed_ % kOwnLook == 0) { sparse_ = own(now) > ownMost(); if (resting(now)) during(kResting, now - kRestLook, now); }
        return a;
    }
    // whether this picture is to be timed at all: every one, or one in four while the account itself costs too much. A picture is timed whole or
    // not at all, and only a timed one says what the account costs, so the answer does not swing by itself
    bool timed(uint64_t picture) const { return !sparse_ || picture % kSparse == 0; }

    // --- what a reader gets
    const Window& of(Element e, Side side = Side::Card) const { return mem_->times[size_t(side)][size_t(e)]; }
    Reading read(Element e, int64_t now, int64_t span = 4 * kSecond, Side side = Side::Card, bool anyWarm = false) const
    {
        Window::Room x; Reading r = reading(of(e, side), now, span, x, anyWarm);
        uint32_t pictures = 0; mem_->busy.each(now - span, [&](int64_t when, double) { pictures += rank(at(when), anyWarm) == rank(r.state, anyWarm); });   // those of the same times
        r.perPicture = pictures ? double(r.n) / double(pictures) : 0;
        r.atMost = r.n && ((wall_[size_t(side)] >> e & 1) || (side == Side::Card && (r.state & kResting)));
        return r;
    }
    PictureReading pictures(int64_t now, int64_t span = 4 * kSecond) const
    {
        Window::Room x;
        const Reading busy = reading(mem_->busy, now, span, x);
        return { busy, reading(mem_->graph, now, span, x), reading(mem_->span, now, span, x), busy.state };
    }
    uint32_t state(int64_t now) const { return at(now) | (resting(now) ? uint32_t(kResting) : 0u); }   // just now
    uint64_t closed() const { return closed_; }
    uint64_t untimedPasses() const { return untimed_; }
    const pm_pacing& lastPace() const { return last_; }

private:
    static constexpr uint64_t kGone = UINT64_MAX, kOwnLook = 48;   // the own cost is looked at every 48 pictures (the least that teach a cost: live_cost.h)
    static constexpr int64_t kRestLook = 4 * kSecond;
    static constexpr size_t kStretches = 64;   // only a bound: the states of the last windows; the oldest goes
    struct Stretch { int64_t from = 0, to = 0; uint32_t state = 0; };   // [from, to)
    struct Picture { uint64_t id = kGone; int64_t beside = 0; size_t n = 0; bool whole = true; std::array<WorkSpan, kSpans> work; };
    struct Memory { std::array<std::array<Window, element::Count>, 2> times; Window busy, graph, span; Ring<Picture, kOpen> open; Ring<Stretch, kStretches> states; };
    Picture& open(uint64_t id)
    {
        if (Picture* p = mem_->open.find([&](const Picture& x) { return x.id == id; })) return *p;
        if (mem_->open.full()) ++untimed_;   // the oldest one goes without its account
        Picture& p = mem_->open.push({}); p.id = id; return p;
    }
    uint32_t at(int64_t t) const { uint32_t s = 0; for (const Stretch& x : mem_->states) if (t >= x.from && t < x.to) s |= x.state; return s; }
    bool resting(int64_t now) const
    {
        Window::Room x; const size_t n = mem_->busy.since(now - kRestLook, x);
        return n && intervalMs_ > 0 && nearestRank(x.data(), n, kHigh) < kRestingShare * intervalMs_;
    }
    // the window's times that count (Reading says which), and the state they have in common
    struct Taken { uint32_t n = 0, state = 0; };
    static int rank(uint32_t s, bool anyWarm) { return (s & kCold ? 2 : 0) + (s & kWatched || (anyWarm && !(s & kCold)) ? 0 : 1); }   // 0 = the best
    Taken take(const Window& w, int64_t now, int64_t span, Window::Room& x, bool anyWarm) const
    {
        Taken t; int best = INT_MAX; uint32_t all = kWatched;
        w.each(now - span, [&](int64_t when, double ms) {
            const uint32_t s = at(when); const int r = rank(s, anyWarm);
            if (r > best) return;
            if (r < best) { best = r; t = {}; all = kWatched; }
            x[t.n++] = ms; t.state |= s & ~uint32_t(kWatched); all &= s;
        });
        if (t.n) t.state |= all | (resting(now) ? uint32_t(kResting) : 0u);
        return t;
    }
    Reading reading(const Window& w, int64_t now, int64_t span, Window::Room& x, bool anyWarm = false) const
    {
        const Taken t = take(w, now, span, x, anyWarm);
        return { .p50 = nearestRank(x.data(), t.n, 0.5), .p95 = nearestRank(x.data(), t.n, kHigh), .n = t.n, .state = t.state };
    }
    double own(int64_t now) const { Window::Room x; const size_t n = of(element::Account, Side::Processor).since(now - 4 * kSecond, x); return nearestRank(x.data(), n, 0.5); }
    double ownMost() const { return intervalMs_ > 0 ? std::min(kOwnMostMs, kOwnMostShare * intervalMs_) : kOwnMostMs; }

    std::unique_ptr<Memory> mem_;
    double intervalMs_ = 0;
    uint64_t wall_[2] = {}, untimed_ = 0, closed_ = 0;
    bool sparse_ = false;
    pm_pacing last_{};
};

// ------------------------------------------------------------------------------------------------ do the pictures come in time?
// From the pacing records of a route, by what the route knows. The due time (DirectShow, VLC's output): the share of pictures finished after it. Without
// it (Kodi, VapourSynth, mpv): the player left us idle once between a hand-over and its next request, or the film went on at the clock's speed =
// enough; the film fell behind the clock = too slow. One answer per whole window; a start, a seek or a pause begins a new one. An answer is a
// suspicion: the step rules ask the measured work too (step/window.h, step/film.h)
enum class Keeps : uint8_t { Unknown, InTime, TooSlow };
// design choices, not measured: the window; the share of types.json late (a host hands its preset's own)
inline constexpr int64_t kKeepWindow = 3 * kSecond;
inline constexpr double kKeepLate = 0.25;
struct KeepRule { int64_t window = kKeepWindow; double late = kKeepLate; };

class KeepingUp {
public:
    explicit KeepingUp(KeepRule r = {}) : rule_(r) {}
    void restart() { *this = KeepingUp(rule_); }
    // media: the picture's time in the film at the playing speed, 100 ns. Pictures come in the order they are handed over. ours: so much of the time since the last one our own work
    // took: no pause
    void note(const pm_pacing& p, int64_t media, int64_t ours = 0)
    {
        if (!p.handoff) return;
        const int64_t step = any_ ? media - media_ : 0, gap = any_ ? p.handoff - last_ : 0;
        if (step < 0 || step > rule_.window || gap - ours > rule_.window) restart();   // a seek or a pause the route did not name
        if (!any_) { any_ = true; from_ = p.handoff; film_ = media; }
        else {
            most_ = std::max(most_, step);
            if (p.due) { ++due_; late_ += (p.ready ? p.ready : p.handoff) > p.due; }
            idle_ += p.asked > last_;
        }
        last_ = p.handoff; media_ = media;
        if (last_ - from_ < rule_.window) return;
        const bool behind = (last_ - from_) - (media_ - film_) > most_;   // more than one picture: less is only when the window began
        said_ = due_ ? (double(late_) > rule_.late * double(due_) ? Keeps::TooSlow : Keeps::InTime) : !idle_ && behind ? Keeps::TooSlow : Keeps::InTime;
        from_ = last_; film_ = media_; due_ = late_ = idle_ = 0; most_ = 0;
    }
    Keeps read() const { return said_; }
    Keeps take() { const Keeps k = said_; said_ = Keeps::Unknown; return k; }   // each answer once
private:
    KeepRule rule_;
    bool any_ = false;
    int64_t from_ = 0, film_ = 0, last_ = 0, media_ = 0, most_ = 0;
    uint32_t due_ = 0, late_ = 0, idle_ = 0;
    Keeps said_ = Keeps::Unknown;
};

}  // namespace pm::measure
