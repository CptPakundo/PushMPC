// base/rows.h - the rows of a picture split over threads, each its own unbroken share; back when all are done. Pure.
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
// rows(from, to) on so many threads; too few rows for so many stay on the caller's
template <class F> void OverRows(int count, int threads, const F& rows)
{
    constexpr int kFew = 8; const int n = RowThreads(threads);
    if (n == 1 || count < n * kFew) { if (count > 0) rows(0, count); return; }
    std::vector<std::thread> pool;   // Apple's and the NDK's library have no jthread
    for (int t = 0; t < n; ++t) pool.emplace_back([&rows, from = count * t / n, to = count * (t + 1) / n] { rows(from, to); });
    for (std::thread& t : pool) t.join();
}

// The same for work of many short passes over one picture, where starting threads for each would take longer than the pass: they are started at the first pass and stay as long as
// this does, looking for the next pass for a moment, then asleep. The caller is one of them. Passes of several callers take turns. A thread that is held up holds nobody else up: the
// shares are small ones, taken in turn. What a share throws comes out at its caller, once nobody works on that pass any more
class RowCrew {
public:
    explicit RowCrew(int threads) : n_(RowThreads(threads)) {}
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
        if (n_ == 1 || count < 2 * least) { rows(0, count); return; }
        const std::lock_guard<std::mutex> turn(turn_);
        while (int(own_.size()) < n_ - 1) own_.emplace_back([this] { stay(); });
        call_ = [](const void* f, int from, int to) { (*static_cast<const F*>(f))(from, to); }; rows_ = &rows; count_ = count;
        share_ = std::max({ least, 1, (count + n_ * kShares - 1) / (n_ * kShares) }); next_.store(0);
        word_.store(((word_.load() / kPass + 1) * kPass) | kOpen);
        if (asleep_.load() > 0) { { const std::lock_guard<std::mutex> lk(m_); } wake_.notify_all(); }
        work(); word_.fetch_and(~kOpen);
        while (word_.load() & kInside) std::this_thread::yield();   // who took a share finishes it; who came too late never sees this pass
        if (threw_) std::rethrow_exception(std::exchange(threw_, nullptr));
    }

private:
    static constexpr int kShares = 3, kLooks = 2000;   // shares for each thread; how often it looks for the next pass before it sleeps
    static constexpr uint64_t kInside = 0xffff, kOpen = 0x10000, kPass = 0x20000;   // word_: how many of the others work, whether one may begin, which pass it is
    void work()
    {
        try { for (int at; (at = next_.fetch_add(share_)) < count_;) call_(rows_, at, std::min(at + share_, count_)); }
        catch (...) { next_.store(count_); const std::lock_guard<std::mutex> lk(m_); if (!threw_) threw_ = std::current_exception(); }   // the shares nobody took yet are not worth it any more
    }
    void stay()
    {
        uint64_t did = 0; auto fresh = [&](uint64_t w) { return (w & kOpen) && w / kPass != did; };
        for (int looks = 0; !ends_;) {
            uint64_t w = word_.load();
            if (fresh(w)) { if (word_.compare_exchange_weak(w, w + 1)) { work(); did = w / kPass; word_.fetch_sub(1); looks = 0; } continue; }
            if (++looks < kLooks) { std::this_thread::yield(); continue; }
            std::unique_lock<std::mutex> lk(m_); ++asleep_; wake_.wait(lk, [&] { return ends_ || fresh(word_.load()); }); --asleep_; looks = 0;
        }
    }
    const int n_; std::vector<std::thread> own_;
    void (*call_)(const void*, int, int) = nullptr; const void* rows_ = nullptr; int count_ = 0, share_ = 1;   // the pass; written only while nobody is inside
    std::atomic<int> next_{ 0 }, asleep_{ 0 }; std::atomic<uint64_t> word_{ 0 }; std::atomic<bool> ends_{ false };
    std::mutex m_, turn_; std::condition_variable wake_; std::exception_ptr threw_;   // turn_: whose pass it is; threw_: what the first share that failed threw
};

}  // namespace pm
