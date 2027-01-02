// engines/grain/worker.h: the thread that measures a film's grain, away from the picture path. It takes looks (three pictures in a row, stacked as Layout says), keeps
// those worth the search until a round is full, measures the round place by place (logic/picture/grain_meter.h) until the film's memory has heard enough
// (logic/picture/grain_film.h), and says what is known. It is the one that knows how many looks it wants, and from which picture on; the feed (feed.h) asks.
// No GPU and no <format>, so every engine builds it; tests/contract/grain_film.cpp checks it on drawn pictures.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "../../base/fmt.h"
#include "../../logic/picture/grain_film.h"

namespace pushmpc::grainmeter {

using Ull = unsigned long long;   // what %llu prints

// the per-band table as one log text: band, n, triplets, tiles>=5, decidable, sigma, CI, state, state out, level out; clip; limits
inline std::string FormatResult(const ref::Result& r)
{
    std::string s;
    for (int m = 0; m < ref::NB; ++m) {
        const ref::Band& e = r.b[m];
        s += pm::Fmt(" | %s n %d trip %d tiles5 %d dec %d sigma %.6f ci %.6f..%.6f %s -> %s level %.6f", ref::NAMES[m], e.n, e.nTrip, e.nTiles5, int(e.decidable),
                     e.sigma, e.ciLo, e.ciHi, e.state.empty() ? "-" : e.state.c_str(), e.stateOut.c_str(), e.levelOut);
    }
    s += pm::Fmt(" | clip %s | limits gated %d rule_drops %d clipped_lo %d clipped_hi %d", r.clip.c_str(), r.gated, r.ruleDrops, r.clippedLo, r.clippedHi);
    const ref::Likes& k = r.likes;
    return s + pm::Fmt(" | likeness across %.3f %.3f down %.3f %.3f", k.across1, k.across2, k.down1, k.down2);
}

// a look as the worker holds it: 10-bit codes, and which of its pieces are worth the search
struct Look {
    int64_t picture = 0; Layout layout; std::vector<uint16_t> codes; Rect part;   // picture: its middle one's number in the film; part: of a small picture, what lies between the bars
    std::vector<Worth> worth;                                                     // of each piece
    int W() const { return layout.sd ? part.x1 - part.x0 : kTile; }
    int H() const { return layout.sd ? part.y1 - part.y0 : kTile; }
    const uint16_t* At(int piece, int slot) const   // a piece's first sample in one of the three pictures
    {
        const size_t row = size_t(layout.BufferW()), top = layout.sd ? size_t(SdSlotRow(slot, layout.h) + part.y0) : size_t(slot * kGrid + piece / kGrid) * kTile;
        return codes.data() + top * row + size_t(layout.sd ? part.x0 : (piece % kGrid) * kTile);
    }
    bool Any() const   // enough of it for a table: two tiles, or the whole small picture (its four corners count as tiles)
    { return std::count_if(worth.begin(), worth.end(), [](const Worth& w) { return w.Any(); }) >= (layout.sd ? 1 : ref::kRuleTiles); }
};
inline Look LookOf(int64_t picture, const Layout& l, const uint8_t* data, size_t pitch)   // of a buffer in the layout's own form, `pitch` bytes a row
{
    Look k{ picture, l, std::vector<uint16_t>(size_t(l.BufferW()) * size_t(l.BufferH())), {}, {} };
    for (int y = 0; y < l.BufferH(); ++y) { const uint8_t* p = data + size_t(y) * pitch; uint16_t* o = &k.codes[size_t(y) * size_t(l.BufferW())];
        for (int x = 0; x < l.BufferW(); ++x) if (l.fmt == Sample::NV12) o[x] = uint16_t(p[x] << 2); else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); o[x] = l.fmt == Sample::P010 ? uint16_t(u >> 6) : u; } }
    if (l.sd) {
        const uint16_t* planes[kSlots]; for (int s = 0; s < kSlots; ++s) planes[s] = &k.codes[size_t(SdSlotRow(s, l.h)) * size_t(l.w)];
        k.part = ActiveRect(planes, kSlots, l.w, l.h, size_t(l.w), 10, true); if (k.H() <= 0 || k.W() <= 0) k.part = Rect{ 0, l.h, 0, l.w, true, false };   // a row or column rounded away
    }
    for (int j = 0; j < l.Pieces(); ++j) k.worth.push_back(WorthOf<uint16_t>({ k.At(j, 0), k.At(j, 1), k.At(j, 2) }, size_t(l.BufferW()), k.W(), k.H()));
    return k;
}
// the blocks of one piece of a look, measured (the long part: about 0.2 s of a thread for a tile)
inline Film::Blocks Measured(const Look& k, int piece)
{
    std::array<ref::fe::Img, kSlots> im; const size_t row = size_t(k.layout.BufferW());
    for (int s = 0; s < kSlots; ++s) { im[size_t(s)] = { k.H(), k.W(), std::vector<float>(size_t(k.H()) * size_t(k.W())) }; const uint16_t* p = k.At(piece, s); float* o = im[size_t(s)].v.data();
        for (int y = 0; y < k.H(); ++y) o = std::copy_n(p + size_t(y) * row, k.W(), o); }
    Film::Blocks out;
    if (k.layout.sd) { std::vector<int64_t> cell; const ref::fe::Unit u = ref::fe::frontUnitSd(im[1], im[0], im[2], cell); ref::fe::blocksOf(u, k.picture, [&](size_t i) { return cell[i]; }, out); }
    else ref::fe::blocksOf(ref::fe::frontUnit(im[1], im[0], im[2], false), k.picture, [&](size_t) { return int64_t(piece); }, out);
    return out;
}
// the places of a round in the order they are measured: the most light blocks worth it in all looks first
inline std::vector<int> PlacesOf(const std::deque<Look>& round)
{
    std::vector<int> lit(round.empty() ? 0 : round.front().worth.size()), order(lit.size()); std::iota(order.begin(), order.end(), 0);
    for (const Look& k : round) for (size_t j = 0; j < lit.size(); ++j) if (k.worth[j].Any()) lit[j] += k.worth[j].lit;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return lit[size_t(a)] > lit[size_t(b)]; });
    order.erase(std::find_if(order.begin(), order.end(), [&](int j) { return !lit[size_t(j)]; }), order.end()); return order;
}

// the worker's rank (platform/os/quiet_thread.h): starts runs first on its thread, ends where somebody waits for that thread's end
struct Rank { std::function<void()> starts; std::function<void(std::thread&)> ends; };

class Worker {
public:
    using Log = std::function<void(const std::string&)>;
    // pictures from a round to the next once the film's memory is full: five seconds of film for the second or so of one thread that a round takes
    static constexpr int64_t kRest = 120;
    // log: one call per line (the worker's thread)
    explicit Worker(Log log, Rank rank = {}) : log_(std::move(log)), rank_(std::move(rank)), th_([this] { if (!stop_ && rank_.starts) rank_.starts(); Run(); }) {}
    ~Worker() { { std::lock_guard l(mu_); stop_.store(true); } cv_.notify_all(); if (rank_.ends) rank_.ends(th_); th_.join(); }   // an engine's end waits here: a quiet thread on a full PC has kept it for more than 14 s
    Worker(const Worker&) = delete; Worker& operator=(const Worker&) = delete;

    // a look, its middle picture's number in the film; `data` is read until 1 is stored in *released, and by then Wants() has counted it
    void Take(int64_t picture, const Layout& l, const uint8_t* data, size_t pitch, std::atomic<int>* released)
    {
        { std::lock_guard lk(mu_); raw_.push_back({ picture, l, data, pitch, released }); } cv_.notify_all();
    }
    int Wants() const { return wants_.load(std::memory_order_acquire); }       // looks still missing in the round; 0 while it is measured
    int64_t From() const { return from_.load(std::memory_order_acquire); }     // the picture from which on it wants them
    Film::Says Now() { std::lock_guard l(mu_); return now_; }
    void Soon(int64_t picture) { std::lock_guard l(mu_); other_ = picture; from_.store(0, std::memory_order_release); }   // from that picture on it may be another film: no rest until a round has seen it
    bool WaitIdleFor(std::chrono::milliseconds max)   // for tests: all that was handed over is looked at, and a full round measured
    { std::unique_lock l(mu_); return idle_.wait_for(l, max, [this] { return raw_.empty() && !busy_; }); }

private:
    struct Raw { int64_t picture; Layout layout; const uint8_t* data; size_t pitch; std::atomic<int>* released; };
    void Run()
    {
        std::unique_lock l(mu_);
        for (;;) {
            cv_.wait(l, [this] { return stop_ || !raw_.empty(); });
            if (stop_) { for (const Raw& r : raw_) r.released->store(1, std::memory_order_release); return; }
            const Raw r = raw_.front(); raw_.pop_front(); busy_ = true; l.unlock();
            Look k = LookOf(r.picture, r.layout, r.data, r.pitch); const bool any = k.Any();
            if (any) { round_.push_back(std::move(k)); wants_.store(std::max(0, kLooks - int(round_.size())), std::memory_order_release); }
            r.released->store(1, std::memory_order_release);
            if (int(round_.size()) >= kLooks) Round();
            l.lock(); busy_ = false; idle_.notify_all();
        }
    }
    void Round()
    {
        const auto began = std::chrono::steady_clock::now(); int places = 0, tiles = 0; bool more = true;
        for (const int j : PlacesOf(round_)) { if (!more) break;
            Film::Blocks found; for (const Look& k : round_) if (k.worth[size_t(j)].Any()) { if (stop_) return; const Film::Blocks b = Measured(k, j); found.insert(found.end(), b.begin(), b.end()); ++tiles; }
            more = film_.Place(found); ++places; }
        const int64_t first = round_.front().picture, last = round_.back().picture; const bool rest = film_.End(); round_.clear(); tiles_ += Ull(tiles); ++rounds_;
        static constexpr const char* kWords[] = { "not known yet", "has grain", "has no grain", "cannot be told" };
        log_(pm::Fmt("grain meter: round %llu, its last look at picture %lld: %d place(s), %d tile(s) (%llu so far) in %.1f s (%s); the film %s, %zu tiles remembered, %zu beside%s", rounds_, static_cast<long long>(last), places, tiles, tiles_,
            std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(), ref::fe::FastPathName(), kWords[int(film_.Now().word)], film_.Remembered(), film_.Beside(), FormatResult(film_.Of()).c_str()));
        { std::lock_guard l(mu_); now_ = film_.Now(); from_.store(rest && first >= other_ ? last + kRest : 0, std::memory_order_release); }
        wants_.store(kLooks, std::memory_order_release);
    }

    Log log_; Rank rank_;
    std::mutex mu_; std::condition_variable cv_, idle_; std::deque<Raw> raw_; bool busy_ = false; Film::Says now_; int64_t other_ = 0;   // under mu_
    std::atomic<bool> stop_{false}; std::atomic<int> wants_{kLooks}; std::atomic<int64_t> from_{0};
    std::deque<Look> round_; Film film_; Ull rounds_ = 0, tiles_ = 0;   // the thread's own
    std::thread th_;   // last: starts after the members above exist
};

}   // namespace pushmpc::grainmeter
