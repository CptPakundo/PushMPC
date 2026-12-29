// engines/grain/feed.h: the grain meter's eyes, shared by every engine: which pictures are copied, and when the copies go to the worker (worker.h), which says how many
// looks it wants and from when on. The film's grain is asked for here. Cuts are nothing to it: a look with one inside is seen in its own pixels (grain_film.h Worth).
// The engine only copies and says what is back (Buffers); the D3D11 one: engine/src/stages/grain_meter.cpp.
// No GPU, no <format>. Contract: tests/contract/grain_film.cpp, with an engine of its own.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include "worker.h"

namespace pushmpc::grainmeter {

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

// what the feed is told of a picture: its visible size and samples, whether it follows the one before it, and whether it may be the first one of another film
struct Picture { int w = 0, h = 0; Sample fmt = Sample::P010; bool restart = false, other = false; };

// One call per picture; Word may be asked from any thread.
class Feed {
public:
    using Word = Film::Word;
    static constexpr int kBuffers = 3;            // P533: with 2 looks were skipped at a real picture rate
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
        if (p.restart) for (Buffer& b : buffer_) if (b.state == State::Filling) b.state = State::Free;   // a look is three pictures in a row; what is known of the film stays
        if (p.other && worker_) worker_->Soon(int64_t(pictures_));
        HandOver();
        if (!broken_) Take(p);
        if (!broken_) Tell(worker_ ? worker_->Now().word : Word::Unsure);   // no worker: a picture of this size cannot be measured
    }
    void Reset() { Drop(); layout_ = {}; began_ = 0; word_ = Word::Measuring; }   // as at open; a feed whose buffers failed stays off
    // what goes out of a picture now: the film's levels (all 0: nothing) and how coarse its grain is
    Film::Says Now() { return worker_ && !broken_ ? worker_->Now() : Film::Says{}; }
    Word Knows() const { return word_.load(std::memory_order_relaxed); }
    bool Broken() const { return broken_; }   // its engine failed: no picture is looked at any more
    Worker* Meter() { return worker_.get(); }   // for tests: null before the first picture

private:
    enum class State { Free, Filling, Waiting, Open };   // Open: the worker reads it
    struct Buffer { State state = State::Free; int slot = 0; uint64_t last = 0; std::atomic<int> released{0}; };   // slot: how many of its pictures are in; last: the newest one's number

    void Tell(Word now)
    {
        if (word_.exchange(now, std::memory_order_relaxed) == now) return;
        static constexpr const char* kSays[] = { "the film's grain is measured anew", "the film's grain is known and goes out from here on", "the film has no grain, its pictures stay as they are", "no grain levels measured, the pictures keep their grain" };
        log_(pm::Fmt("grain meter: picture %llu: %s", Ull(pictures_), kSays[int(now)]));
    }
    void HandOver()   // before this picture's copies: never the buffer being filled
    {
        for (int i = 0; i < kBuffers; ++i) if (Buffer& b = buffer_[i]; b.state == State::Open && b.released.load(std::memory_order_acquire)) { buffers_.Close(i); b.state = State::Free; }
        for (int i = 0; i < kBuffers; ++i) {
            Buffer& b = buffer_[i];
            if (b.state != State::Waiting || pictures_ < b.last + kReadAfter) continue;
            if (pictures_ >= b.last + kGiveUpAfter) { b.state = State::Free; log_(pm::Fmt("grain meter: the look at picture %llu never came back", Ull(b.last - 1))); continue; }
            const uint8_t* data = nullptr; size_t pitch = 0;
            const Buffers::Back back = buffers_.Open(i, data, pitch);
            if (back == Buffers::Back::NotYet) continue;
            if (back == Buffers::Back::Failed) { b.state = State::Free; Break(); return; }
            b.released.store(0); b.state = State::Open; worker_->Take(int64_t(b.last) - 1, layout_, data, pitch, &b.released);
        }
    }
    void Take(const Picture& p)   // this picture's copies, when a look is begun or the worker wants one
    {
        const Layout now = LayoutOf(p.w, p.h, p.fmt);
        if (!(now == layout_)) {
            Drop(); layout_ = now; began_ = 0; if (!now.Measured()) return;
            if (!buffers_.Make(now, kBuffers)) { Break(); return; }
            worker_ = std::make_unique<Worker>(log_, onStart_);
            log_(pm::Fmt("grain meter on: %dx%d, %d piece(s) of a picture, %d looks a round, %d pictures from one to the next", now.w, now.h, now.Pieces(), kLooks, now.Every()));
        }
        if (!worker_) return;   // a size without pieces
        Buffer* b = std::find_if(std::begin(buffer_), std::end(buffer_), [](const Buffer& c) { return c.state == State::Filling; });
        if (b == std::end(buffer_)) {
            const auto under = std::count_if(std::begin(buffer_), std::end(buffer_), [](const Buffer& c) { return c.state != State::Free; });   // looks on their way
            if (worker_->Wants() <= under || int64_t(pictures_) < worker_->From() || (began_ && pictures_ < began_ + uint64_t(now.Every()))) return;
            b = std::find_if(std::begin(buffer_), std::end(buffer_), [](const Buffer& c) { return c.state == State::Free; });
            if (b == std::end(buffer_)) return;
            b->state = State::Filling; b->slot = 0; began_ = pictures_;
        }
        Box boxes[kTiles]; const int n = now.Boxes(b->slot, boxes);
        buffers_.Copy(int(b - buffer_), boxes, n); b->last = pictures_;
        if (++b->slot == kSlots) b->state = State::Waiting;
    }
    void Break() { broken_ = true; Tell(Word::Unsure); }
    void Drop()   // the worker first: it may be reading an open buffer
    {
        worker_.reset();
        for (int i = 0; i < kBuffers; ++i) { if (buffer_[i].state == State::Open) buffers_.Close(i); buffer_[i].state = State::Free; }
    }

    Buffers& buffers_; Worker::Log log_; std::function<void()> onStart_;
    Layout layout_; Buffer buffer_[kBuffers];
    uint64_t pictures_ = 0, began_ = 0;   // since the open; when the newest look began
    bool broken_ = false; std::atomic<Word> word_{Word::Measuring};
    std::unique_ptr<Worker> worker_;
};

}   // namespace pushmpc::grainmeter
