// base/rows.h - the rows of a picture split over threads, each its own unbroken share; back when all are done. Pure.
#pragma once
#include <algorithm>
#include <thread>
#include <vector>

namespace pm {

// rows(from, to) on `threads` threads (0: the machine's, at most 16); too few rows for so many stay on the caller's
template <class F> void OverRows(int count, int threads, const F& rows)
{
    constexpr int kMost = 16, kMostAsked = 64, kFew = 8;
    const int n = threads > 0 ? std::min(threads, kMostAsked) : std::clamp(int(std::thread::hardware_concurrency()), 1, kMost);
    if (n == 1 || count < n * kFew) { if (count > 0) rows(0, count); return; }
    std::vector<std::thread> pool;   // Apple's and the NDK's library have no jthread
    for (int t = 0; t < n; ++t) pool.emplace_back([&rows, from = count * t / n, to = count * (t + 1) / n] { rows(from, to); });
    for (std::thread& t : pool) t.join();
}

}  // namespace pm
