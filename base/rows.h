// base/rows.h - the rows of a picture split over threads, each share unbroken; back when all are done. Pure.
#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace pm {

// the threads that work on a picture: as many as asked for, else (0 or less) the machine's, at most 16
inline int RowThreads(int asked)
{
    constexpr int kMost = 16, kMostAsked = 64;
    return asked > 0 ? std::min(asked, kMostAsked) : std::clamp(int(std::thread::hardware_concurrency()), 1, kMost);
}

// Work nobody waits for. ends: once it is true no share is begun any more, and what the passes leave is worth nothing; begins: what each thread of the crew's own does first (its priority)
struct RowAside { const std::atomic<bool>* ends = nullptr; void (*begins)() = nullptr; bool Over() const { return ends && *ends; } };

// The threads for the passes over a picture: they are started at the first pass and stay as long as this does, looking for the next pass for a moment, then asleep. The caller is one
// of them. A thread that gets no turn holds no pass up: the shares are small ones, taken in turn, and the others take what it would have had. One that is stopped inside a share is
// waited for, by the caller of that pass alone: passes of several callers run side by side, each worked on by its own caller from the start, and the threads go round them. What a
// share throws comes out at its caller, once nobody works on that pass any more
class RowCrew {
public:
    static constexpr int kFew = 8;   // fewer rows of a whole picture than this are not worth a share
    using Aside = RowAside;
    explicit RowCrew(int threads, const Aside& aside = {}) : n_(RowThreads(threads)), aside_(aside) {}
    ~RowCrew() { { const std::lock_guard<std::mutex> lk(m_); ends_ = true; } wake_.notify_all(); for (std::thread& t : own_) t.join(); }
    RowCrew(const RowCrew&) = delete; RowCrew& operator=(const RowCrew&) = delete;
    // the process's one crew of so many threads, as long as somebody has it: two films at once share it
    static std::shared_ptr<RowCrew> Of(int threads)
    {
        static auto* const m = new std::mutex(); static auto* const all = new std::map<int, std::weak_ptr<RowCrew>>();   // never destroyed: an engine may close after the statics
        const std::lock_guard<std::mutex> lk(*m); auto& at = (*all)[RowThreads(threads)]; auto crew = at.lock();
        if (!crew) at = crew = std::shared_ptr<RowCrew>(new RowCrew(threads)); return crew;
    }
    int threads() const { return n_; }
    // rows(from, to); least: fewer rows than this are not worth a share
    template <class F> void operator()(int count, int least, const F& rows)
    {
        if (count <= 0) return;
        const int share = std::max({ least, 1, (count + shares() - 1) / shares() });
        if (aside_.ends && (n_ == 1 || count < 2 * least)) { for (int at = 0; at < count && !aside_.Over(); at += share) rows(at, std::min(at + share, count)); return; }
        if (n_ == 1 || count < 2 * least) { rows(0, count); return; }
        start();
        Pass* const p = std::find_if(passes_, passes_ + kPasses, [](Pass& x) { return !x.taken.exchange(true); });
        if (p == passes_ + kPasses) { rows(0, count); return; } 
        p->call = [](const void* f, int from, int to) { (*static_cast<const F*>(f))(from, to); }; p->rows = &rows; p->count = count;
        p->share = share; p->ends = &aside_; p->next.store(0);
        p->word.store(((p->word.load() / kNumber + 1) * kNumber) | kOpen);
        if (asleep_.load() > 0) { { const std::lock_guard<std::mutex> lk(m_); } wake_.notify_all(); }
        p->work(); p->word.fetch_and(~kOpen);
        while (p->word.load() & kInside) std::this_thread::yield();   // who took a share finishes it; who came too late never sees this pass
        const std::exception_ptr threw = std::exchange(p->threw, nullptr); p->failed.store(false); p->taken.store(false);
        if (threw) std::rethrow_exception(threw);
    }
    template <class F> void operator()(int count, const F& rows) { (*this)(count, kFew, rows); }

private:
    static constexpr int kShares = 3;   // shares for each thread
    static constexpr int kEnds = 64;    // ... and at least so many in a pass that may be told to end: it goes on for one of them at the most
    int shares() const { return aside_.ends ? std::max(n_ * kShares, kEnds) : n_ * kShares; }
    // how often a thread looks for the next pass before it sleeps: a step of a picture is mostly over in less. Each look gives its turn away, so on a small PC that is full many of them hold our
    // own pictures up. Measured with 640x360: on 4 full cores a picture took 112 to 150 ms with 2000 looks, 96 to 145 with 200, 80 to 91 with 20, 78 to 107 with none, and in a second series
    // 128 to 226 with 2000, 76 to 113 with 20, once 24; on 16 threads grain removal took 13.2, 14.1, 14.3 and 17.3 ms. A film that stands still costs nothing with any of them
    static constexpr int kLooks = 20;
    static constexpr int kPasses = 8;   // open at once: a film has two callers at most (who takes grain out, who makes pictures); more than so many callers work alone
    static constexpr uint64_t kInside = 0xffff, kOpen = 0x10000, kNumber = 0x20000;   // word: how many of the others work, whether one may begin, which pass of this place it is
    // one caller's pass: its place is taken from before it opens until nobody is inside any more, and only then written
    struct Pass {
        std::atomic<bool> taken{ false }, failed{ false }; std::atomic<uint64_t> word{ 0 }; std::atomic<int> next{ 0 };
        void (*call)(const void*, int, int) = nullptr; const void* rows = nullptr; int count = 0, share = 1; const Aside* ends = nullptr; std::exception_ptr threw;   // threw: what the first share that failed threw
        void work()
        {
            try { for (int at; !ends->Over() && (at = next.fetch_add(share)) < count;) call(rows, at, std::min(at + share, count)); }
            catch (...) { next.store(count); if (!failed.exchange(true)) threw = std::current_exception(); }   // the shares nobody took yet are not worth it any more
        }
    };
    void start()   // whoever comes first; another caller goes on meanwhile with those that are there
    {
        if (there_.load()) return;
        if (const std::unique_lock<std::mutex> lk(starts_, std::try_to_lock); lk) { while (int(own_.size()) < n_ - 1) own_.emplace_back([this] { stay(); }); there_.store(true); }
    }
    void stay()
    {
        if (aside_.begins) aside_.begins();
        uint64_t did[kPasses] = {}; const auto fresh = [&](int i, uint64_t w) { return (w & kOpen) && w / kNumber != did[i]; };
        const auto any = [&] { for (int i = 0; i < kPasses; ++i) if (fresh(i, passes_[i].word.load())) return true; return false; };
        for (int looks = 0, first = 0; !ends_;) {   // first: behind the pass it worked on last, or a caller of many would keep the threads from the others
            bool worked = false;
            for (int k = 0; k < kPasses && !worked; ++k) {
                const int i = (first + k) % kPasses; Pass& p = passes_[i];
                for (uint64_t w = p.word.load(); fresh(i, w);) if (p.word.compare_exchange_weak(w, w + 1)) { p.work(); did[i] = w / kNumber; p.word.fetch_sub(1); first = i + 1; worked = true; }
            }
            if (worked) { looks = 0; continue; }
            if (++looks < kLooks) { std::this_thread::yield(); continue; }
            std::unique_lock<std::mutex> lk(m_); ++asleep_; wake_.wait(lk, [&] { return ends_ || any(); }); --asleep_; looks = 0;
        }
    }
    const int n_; const Aside aside_; std::vector<std::thread> own_; Pass passes_[kPasses];
    std::atomic<int> asleep_{ 0 }; std::atomic<bool> ends_{ false }, there_{ false };
    std::mutex m_, starts_; std::condition_variable wake_;
};

}  // namespace pm
