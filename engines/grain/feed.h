// engines/grain/feed.h: the grain meter's clock, shared by every engine: when a scene begins, which of its pictures are copied, and when the copies
// go to the worker (worker.h). The engine only copies and says what is back (Buffers); the D3D11 one: engine/src/stages/grain_meter.cpp.
// No GPU, no <format>. Contract: tests/contract/grain.cpp, with an engine of its own.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include "worker.h"

namespace pushmpc::grainmeter {

// the shot clock of the capture schedule: a shot starts at the first frame after Reset, a discontinuity or a new cut count.
// Reset at open and at close, so a new stream's first shot is shot 1.
struct ShotClock {
    bool started = false; uint64_t cuts = 0, k = 0, shot = 0;
    void Reset() { *this = ShotClock{}; }
    uint64_t Next(bool discontinuity, uint64_t cutsNow, bool* newShot = nullptr)   // frame index since the shot start
    {
        const bool n = !started || discontinuity || cutsNow != cuts;
        if (n) { started = true; cuts = cutsNow; k = 0; ++shot; }
        if (newShot) *newShot = n;
        return k++;
    }
};

// P530: two cut sources feed the shot clock: the guard's count (FG on) and the merge's GPU cut flag. One real cut seen by both
// must start one shot: an increment of one source within N capture submits of an unmatched increment of the other (either order) is
// absorbed; a cut seen by one source only counts once. Two distinct cuts < N submits apart, each seen by one source only, count as one (known limit).
struct CutDedupe {
    static constexpr uint64_t N = 8;
    bool init = false; uint64_t g = 0, m = 0, eff = 0, sub = 0, absorbed = 0;
    uint64_t gPend = 0, mPend = 0, gAt = 0, mAt = 0;   // unmatched increments per source and the submit of the last one
    void Reset() { *this = CutDedupe{}; }
    // one call per capture submit; returns the effective cut count for ShotClock::Next; *absorbedNow = cuts absorbed in this call
    uint64_t Next(uint64_t guardNow, uint64_t mergeNow, bool discontinuity, uint64_t* absorbedNow = nullptr)
    {
        uint64_t ab = 0;
        if (!init || discontinuity) { init = true; gPend = mPend = 0; }
        else {
            if (gPend && sub - gAt > N) gPend = 0;
            if (mPend && sub - mAt > N) mPend = 0;
            for (uint64_t i = g; i < guardNow; ++i) { if (mPend) { --mPend; ++ab; } else { ++eff; ++gPend; gAt = sub; } }
            for (uint64_t i = m; i < mergeNow; ++i) { if (gPend) { --gPend; ++ab; } else { ++eff; ++mPend; mAt = sub; } }
        }
        g = guardNow; m = mergeNow; ++sub; absorbed += ab;
        if (absorbedNow) *absorbedNow = ab;
        return eff;
    }
};

// What an engine does for the feed, on its own thread: it copies pieces of the picture at hand into one of its buffers, and says whether a buffer's
// copies are back. It never waits for its graphics card.
struct Buffers {
    enum class Back { NotYet, Open, Failed };
    virtual ~Buffers() = default;
    virtual bool Make(const Layout& l, int count) = 0;                       // `count` buffers of this layout in place of those before; false: there are none, and it said why
    virtual void Copy(int buffer, const Box* boxes, int n) = 0;              // out of the picture at hand
    virtual Back Open(int buffer, const uint8_t*& data, size_t& pitch) = 0;  // Open: the copies are readable until Close; Failed: never again, and it said why
    virtual void Close(int buffer) = 0;
};

// what the feed is told of a picture: its visible size and samples, whether it follows the one before it, and how many cuts the engine's guard has counted
struct Picture { int w = 0, h = 0; Sample fmt = Sample::P010; bool restart = false; uint64_t guardCuts = 0; };

// The clock of the meter: which pictures of a scene are copied, when their copies go to the worker, and what is known of the scene. One call per picture;
// NoLevels may be asked from any thread.
class Feed {
public:
    static constexpr int kBuffers = 3;            // P533: with 2 triplets were skipped at a real picture rate
    static constexpr uint64_t kReadAfter = 2;     // pictures after a buffer's last copy before it is asked for
    static constexpr uint64_t kGiveUpAfter = 48;  // NO SOURCE yet: measure (P541's guard, "a guard, not a fix"): and before a buffer nobody could read is used again
    // log: the feed's lines and the worker's (its thread); onStart runs first on the worker's thread (its priority)
    Feed(Buffers& buffers, Worker::Log log, std::function<void()> onStart) : buffers_(buffers), log_(std::move(log)), onStart_(std::move(onStart)) {}
    ~Feed() { Drop(); }
    Feed(const Feed&) = delete; Feed& operator=(const Feed&) = delete;

    void Next(const Picture& p)
    {
        if (broken_) return;
        ++pictures_;
        uint64_t absorbed = 0; bool begins = false;
        const uint64_t cuts = dedupe_.Next(p.guardCuts, mergeCuts_, p.restart, &absorbed);
        if (absorbed) log_(pm::Fmt("grain meter: %llu cut(s) absorbed (guard and merge flag within %llu submits) | guard %llu merge %llu effective %llu absorbed total %llu",
            Ull(absorbed), Ull(CutDedupe::N), Ull(p.guardCuts), Ull(mergeCuts_), Ull(cuts), Ull(dedupe_.absorbed)));
        const uint64_t k = clock_.Next(p.restart, cuts, &begins);
        if (begins) Begin();
        Judge(begins, k);
        HandOver();
        if (!broken_) Take(p, k);
    }
    void Reset()   // as at open; a feed whose buffers failed stays off
    {
        Drop(); layout_ = {}; clock_.Reset(); dedupe_.Reset(); answered_ = false; noLevels_ = false;
    }
    // ---- what the merge asks and tells: the scene that is counted, its levels (false: none, all 0), and what the merge's own statistic of each picture found.
    // Whatever more that statistic comes to say of a picture (whether it can be judged at all) enters here too, and goes to the clock in Next.
    uint64_t Shot() const { return clock_.shot; }
    bool Levels(double sd[6]) { return worker_ ? worker_->Levels(clock_.shot, sd) : Worker::LevelsOf(0, nullptr, clock_.shot, sd); }
    bool Coarse(ref::Likes& likes) { likes = {}; return worker_ && worker_->Coarse(clock_.shot, likes); }   // and how coarse its grain is
    uint64_t MergeCuts(uint64_t more = 0) { return mergeCuts_ += more; }
    bool NoLevels() const { return noLevels_.load(std::memory_order_relaxed); }   // the newest scene has none and gets none
    bool Broken() const { return broken_; }   // its engine failed: no picture is looked at any more
    Worker& Meter()   // made when first needed
    {
        if (!worker_) worker_ = std::make_unique<Worker>(log_, onStart_);
        return *worker_;
    }

private:
    enum class State { Free, Filling, Waiting, Open };   // Open: the worker reads it
    struct Buffer { State state = State::Free; uint64_t shot = 0; int triplet = -1; uint64_t lastCopy = 0; int misses = 0; bool full = false; std::chrono::steady_clock::time_point t0{}; std::atomic<int> released{0}; };

    void Begin()   // a scene: a triplet cut short goes, and a full one that was not handed over yet
    {
        shotT0_ = std::chrono::steady_clock::now();
        std::string w;
        for (Buffer& b : buffer_) {
            if (b.state != State::Open) b.state = State::Free;
            else w += pm::Fmt(" staging %d:%llu/%d", int(b.state), Ull(b.shot), b.triplet);
        }
        if (worker_) worker_->Only(clock_.shot);
        log_(pm::Fmt("grain meter: shot %llu starts at submit %llu; still waiting (state:shot/triplet):%s", Ull(clock_.shot), Ull(pictures_), w.empty() ? " none" : w.c_str()));
    }
    // a scene without levels is said: the one before ended so, or all that is read of this one is measured and gave none
    void Judge(bool begins, uint64_t k)
    {
        if (begins && clock_.shot > 1 && !answered_) Tell(true);
        answered_ = worker_ && worker_->Answered(clock_.shot);
        const uint64_t last = uint64_t(SdCentre(kSdTriplets - 1) + 1);   // of either schedule
        if (answered_) Tell(false);
        else if (k > last && std::none_of(std::begin(buffer_), std::end(buffer_), [](const Buffer& b) { return b.state == State::Filling || b.state == State::Waiting; })
                 && (!worker_ || worker_->WaitIdleFor(std::chrono::milliseconds(0)))) Tell(true);
    }
    void Tell(bool none)
    {
        if (noLevels_.exchange(none, std::memory_order_relaxed) == none) return;
        log_(pm::Fmt("grain meter: shot %llu: %s", Ull(clock_.shot), none ? "no grain levels measured, the picture keeps its grain" : "its levels are known again"));
    }
    void HandOver()   // before this picture's copies: never the buffer being filled
    {
        for (int i = 0; i < kBuffers; ++i) if (Buffer& b = buffer_[i]; b.state == State::Open && b.released.load(std::memory_order_acquire)) { buffers_.Close(i); b.state = State::Free; }
        for (int i = 0; i < kBuffers; ++i) {
            Buffer& b = buffer_[i];
            if (b.state != State::Waiting || pictures_ < b.lastCopy + kReadAfter) continue;
            if (pictures_ >= b.lastCopy + kGiveUpAfter) { b.state = State::Free; ++skipped_; continue; }
            const uint8_t* data = nullptr; size_t pitch = 0;
            const Buffers::Back back = buffers_.Open(i, data, pitch);
            if (back == Buffers::Back::NotYet) { ++b.misses; continue; }
            if (back == Buffers::Back::Failed) { Break(); b.state = State::Free; return; }
            b.released.store(0);
            if (!(layout_.sd ? Meter().SubmitSdRaw(b.shot, b.triplet, data, pitch, layout_.fmt, layout_.w, layout_.h, &b.released, b.t0)
                             : Meter().Submit(b.shot, b.triplet, data, pitch, layout_.fmt, &b.released, b.t0))) {
                buffers_.Close(i); ++b.misses;   // P545: every place of the worker is taken: the buffer waits on, until one is free or kGiveUpAfter
                if (!std::exchange(b.full, true)) { ++fullWaits_;
                    log_(pm::Fmt("grain meter: shot %llu triplet %d: the worker has %d triplets waiting; the staging waits (state 2) for a free slot, %llu wait(s) so far", Ull(b.shot), b.triplet, layout_.Triplets(), Ull(fullWaits_))); }
                continue;
            }
            ++read_;
            log_(pm::Fmt("grain meter: shot %llu triplet %d (frames %d-%d since the shot start) read back %llu submit(s) after its last copy (%d not ready), %llu read, %llu skipped; to the worker",
                Ull(b.shot), b.triplet, layout_.Centre(b.triplet) - 1, layout_.Centre(b.triplet) + 1, Ull(pictures_ - b.lastCopy), b.misses, Ull(read_), Ull(skipped_)));
            b.state = State::Open;
        }
    }
    void Take(const Picture& p, uint64_t k)   // this picture's copies, when the schedule wants it
    {
        const Layout now = LayoutOf(p.w, p.h, p.fmt);
        int t = -1; const int slot = now.SlotOf(k, t);
        if (slot < 0 || !now.Measured()) return;
        if (!(now == layout_)) {
            Drop(); layout_ = now;
            if (!buffers_.Make(now, kBuffers)) { Break(); return; }
            Box at[kTiles]; std::string places; const int n = now.Boxes(0, at);
            for (int j = 0; j < n; ++j) places += pm::Fmt(" (%d,%d)", at[j].x, at[j].y);
            log_(pm::Fmt("grain meter capture on%s: %dx%d, %d piece(s) of %dx%d at (x,y)%s; %d triplets a shot, the first at frames %d-%d, the last at %d-%d, %d stagings of %dx%d", now.sd ? " (SD)" : "", now.w, now.h, n,
                at[0].w, at[0].h, places.c_str(), now.Triplets(), now.Centre(0) - 1, now.Centre(0) + 1, now.Centre(now.Triplets() - 1) - 1, now.Centre(now.Triplets() - 1) + 1, kBuffers, now.BufferW(), now.BufferH()));
        }
        // a triplet's first picture takes a free buffer, the others the one it took (none was free: the triplet is skipped)
        Buffer* b = std::find_if(std::begin(buffer_), std::end(buffer_), [&](const Buffer& c) {
            return slot == 0 ? c.state == State::Free : c.state == State::Filling && c.shot == clock_.shot && c.triplet == t; });
        if (b == std::end(buffer_)) {
            if (slot) return;
            std::string ss; for (const Buffer& c : buffer_) ss += pm::Fmt(" %d:%llu/%d", int(c.state), Ull(c.shot), c.triplet);
            ++skipped_;
            log_(pm::Fmt("grain meter: shot %llu triplet %d skipped (no free capture staging; state/shot/triplet:%s) at submit %llu, %llu skipped", Ull(clock_.shot), t, ss.c_str(), Ull(pictures_), Ull(skipped_)));
            return;
        }
        if (slot == 0) { b->state = State::Filling; b->shot = clock_.shot; b->triplet = t; b->misses = 0; b->full = false; b->t0 = shotT0_; }
        Box boxes[kTiles]; const int n = now.Boxes(slot, boxes);
        buffers_.Copy(int(b - buffer_), boxes, n);
        b->lastCopy = pictures_;
        if (slot == kSlots - 1) b->state = State::Waiting;
    }
    void Break() { broken_ = true; Tell(true); }
    void Drop()   // the worker first: it may be reading an open buffer
    {
        worker_.reset();
        for (int i = 0; i < kBuffers; ++i) { if (buffer_[i].state == State::Open) buffers_.Close(i); buffer_[i].state = State::Free; }
    }

    Buffers& buffers_; Worker::Log log_; std::function<void()> onStart_;
    Layout layout_; Buffer buffer_[kBuffers];
    ShotClock clock_; CutDedupe dedupe_; uint64_t mergeCuts_ = 0;   // only ever grows, as the guard's count does
    std::chrono::steady_clock::time_point shotT0_{};                // the scene's first picture
    uint64_t pictures_ = 0, skipped_ = 0, read_ = 0, fullWaits_ = 0;
    bool answered_ = false, broken_ = false; std::atomic<bool> noLevels_{false};
    std::unique_ptr<Worker> worker_;
};

}   // namespace pushmpc::grainmeter
