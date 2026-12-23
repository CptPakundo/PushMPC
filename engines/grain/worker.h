// engines/grain/worker.h: the thread that runs the grain meter's maths (logic/picture/grain_meter.h) on the pictures it is handed, away from the
// picture path. It takes a triplet (three pictures stacked as Layout says), converts it to 10-bit codes and checksums it first (the caller may
// release its buffer then), runs the front end one tile at a time at the caller's thread priority, and once per shot (its last triplet, a newer
// shot, or Drain) the back end; it logs the checksums per triplet and the per-band table + clip state per shot. What is measured of the shots is the
// film's memory: a new shot that its own first triplet confirms takes the film's levels until its own table stands.
// No GPU and no <format>, so every engine builds it; tests/contract/grain.cpp checks it on drawn and reference pictures.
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
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "../../base/fmt.h"
#include "../../base/fnv.h"
#include "../../logic/picture/grain_meter.h"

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

class Worker {
public:
    using Log = std::function<void(const std::string&)>;
    // log: one call per line (any thread: the worker's); onStart: runs first on the worker thread (e.g. its priority)
    // P506 threads: tile threads per triplet (the product: one tile at a time; the tests compare 4)
    explicit Worker(Log log, std::function<void()> onStart = {}, int threads = 1)
        : log_(std::move(log)), onStart_(std::move(onStart)), threads_(std::clamp(threads, 1, kTiles)), th_([this] { if (onStart_) onStart_(); Run(); }) {}
    int Threads() const { return threads_; }
    ~Worker()   // P404: an open shot is dropped at close, but said so in the log (shot, triplets measured, tiles done, triplets still waiting)
    {
        { std::lock_guard l(mu_); stop_ = true; abort_.store(true); } cv_.notify_all(); th_.join();
        const size_t waiting = raw_.size() + work_.size();
        const int partial = work_.empty() ? 0 : work_.front().next;
        if (trips_ > 0 || waiting > 0)
            log_(pm::Fmt("TEST ONLY grain meter: shot %llu dropped at close, no table (%d triplet(s) measured, %d tile(s) of the next done, %zu triplet(s) waiting)",
                         Ull(!work_.empty() ? work_.front().shot : !raw_.empty() ? raw_.front().shot : shot_), trips_, partial, waiting));
    }
    Worker(const Worker&) = delete; Worker& operator=(const Worker&) = delete;

    // a triplet (shot, triplet 0..3) in the capture's stacked layout (slot s, tile j at row s * 2048 + (j / 4) * 512, column (j % 4) * 512,
    // pitch bytes a row). The worker reads `data` until it stores 1 in *released (soon: before any meter maths); with released null it copies
    // it when accepted (tests). False (and nothing read) when a shot's 4 triplets already wait (about 50 MB of floats each): the caller counts it as skipped.
    // P520: shotStart (optional) = the shot's first frame: the worker then logs the time from it to the shot's first (early) table and to its
    // final table, with a bit-level checksum of the block list.
    bool Submit(uint64_t shot, int triplet, const uint8_t* data, size_t pitch, Sample fmt, std::atomic<int>* released,
                std::chrono::steady_clock::time_point shotStart = {})
    {
        Raw r{shot, triplet, data, pitch, fmt, released, {}, shotStart};
        {   // P523: the queue-full check first, so a refused Submit reads nothing (also with released null); the test copy under the same lock
            std::lock_guard l(mu_); if (raw_.size() + work_.size() >= size_t(kTriplets)) return false;
            if (!released) { const size_t rows = size_t(kSlots) * 2048; r.own.assign(data, data + pitch * rows); r.data = r.own.data(); }
            raw_.push_back(std::move(r)); ++inFlight_; }
        cv_.notify_all();
        return true;
    }
    // P826g (grain SD path R2): an SD triplet (0..13) as its three W x H luma pictures in codes (slot 0 = centre - 1, 1 = centre, 2 = centre + 1),
    // the whole active picture each: ONE unit per triplet (frontUnitSd, 2x2 cell labels), t = SdCentre(triplet). The SD shot closes at its 14th
    // triplet, a newer shot or Drain. False (nothing taken) when 14 triplets already wait. R3 feeds it from the capture's SD staging read.
    bool SubmitSd(uint64_t shot, int triplet, std::array<ref::fe::Img, kSlots> pics, std::chrono::steady_clock::time_point shotStart = {})
    {
        Trip t{shot, triplet, {}, 0, shotStart, true};
        for (int s = 0; s < kSlots; ++s) t.slot[s].push_back(std::move(pics[size_t(s)]));
        { std::lock_guard l(mu_); if (raw_.size() + work_.size() >= size_t(kSdTriplets)) return false;
          work_.push_back(std::move(t)); ++inFlight_; }
        cv_.notify_all();
        return true;
    }
    // P833g (grain SD path R3a): an SD triplet (0..13) in the capture's SD staging layout: one W x 3H luma plane, slot s (0..2) = the FULL W x H picture
    // at row SdSlotRow(s, H) (stride H rows), pitch bytes a row. The worker reads it (ConvertSd: the active rect over the triplet, even, each slot cropped
    // to it), stores 1 in *released, then measures it as SubmitSd. released null: copied when accepted (tests). False (nothing read) when 14 triplets wait.
    bool SubmitSdRaw(uint64_t shot, int triplet, const uint8_t* data, size_t pitch, Sample fmt, int w, int h, std::atomic<int>* released,
                     std::chrono::steady_clock::time_point shotStart = {})
    {
        if (w <= 0 || h <= 0) return false;
        Raw r{shot, triplet, data, pitch, fmt, released, {}, shotStart, w, h};
        {   std::lock_guard l(mu_); if (raw_.size() + work_.size() >= size_t(kSdTriplets)) return false;
            if (!released) { const size_t rows = size_t(kSlots) * size_t(h); r.own.assign(data, data + pitch * rows); r.data = r.own.data(); }
            raw_.push_back(std::move(r)); ++inFlight_; }
        cv_.notify_all();
        return true;
    }
    // a new shot plays: from now on only its levels are asked for, so what still waits of the shots before it leaves at once (its buffers released), and the
    // one the worker is in ends after the tile at hand. Without it up to 4 old triplets (seconds on a busy PC) came first and the new shot's own found no place.
    void Only(uint64_t shot)
    {
        std::lock_guard l(mu_); only_ = shot;
        for (Raw& r : raw_) if (r.released) r.released->store(1, std::memory_order_release);
        inFlight_ -= int(raw_.size()); raw_.clear();
        for (; work_.size() > size_t(inHand_); work_.pop_back()) --inFlight_;
        done_.notify_all();
    }
    // waits until every submitted triplet is measured, then closes the open shot (its table is logged)
    void Drain()
    {
        std::unique_lock l(mu_);
        drain_ = true; cv_.notify_all();
        done_.wait(l, [this] { return !drain_; });
    }
    // P502 tests: waits until every submitted triplet is measured (an in-flight count, so a triplet
    // between its raw and work queues counts); does NOT close the open shot (the 4th triplet's last tile does). False on timeout.
    bool WaitIdleFor(std::chrono::milliseconds max)
    {
        std::unique_lock l(mu_);
        return done_.wait_for(l, max, [this] { return inFlight_ == 0; });
    }
    // the shots measured so far (shot, result), for tests
    std::vector<std::pair<uint64_t, ref::Result>> Results() { std::lock_guard l(mu_); return results_; }
    // P506 tests: the early tables (shot, triplets measured, result), published when rule A first decides; never in Results()
    struct EarlyTable { uint64_t shot; int trips; ref::Result res; };
    std::vector<EarlyTable> Early() { std::lock_guard l(mu_); return early_; }
    // P506 tests: keep each closed shot's block list ((t, j) order); call before the first Submit
    void KeepBlocks() { std::lock_guard l(mu_); keepBlocks_ = true; }
    std::vector<std::pair<uint64_t, std::vector<ref::Block>>> ShotBlocks() { std::lock_guard l(mu_); return shotBlocks_; }
    // P499 (2b-2): the merge levels of `shot` = the per-band levelOut of that shot's table (one frame-wide vector, never per tile);
    // P551: the merge's strength is pm::grain::MergeStrength of these (GrainStrength x level, logic/picture/grain.h), applied at the merge, not here.
    // False and sd = 0 (merge off, exact passthrough) before the shot's table exists (its 4th triplet, frames 21-23, + worker time),
    // for any other shot, when the clip abstained, and (P513) when every level is 0 (clean). Before its own table: the film's levels, once the shot confirmed them.
    bool Levels(uint64_t shot, double sd[6]) { std::lock_guard l(mu_); return LevelsOf(lvShot_, lvOk_ ? lvSd_ : nullptr, shot, sd); }
    // how coarse that shot's grain is (grain_meter.h Likes), from the table its levels are from; false and all 0 where Levels is false
    bool Coarse(uint64_t shot, ref::Likes& likes) { std::lock_guard l(mu_); const bool ok = lvOk_ && lvShot_ == shot && shot != 0; likes = ok ? lvLikes_ : ref::Likes{}; return ok; }
    // it is known what that shot has: levels (its table's, or the film's it confirmed), or a clean picture (every level 0); false: not yet, or its table abstained
    bool Answered(uint64_t shot) { std::lock_guard l(mu_); return lvShot_ == shot && (lvOk_ || lvClean_); }
    static bool LevelsOf(uint64_t have, const double* lv, uint64_t shot, double sd[6])
    {
        const bool ok = lv && have == shot && shot != 0;
        for (int b = 0; b < ref::NB; ++b) sd[b] = ok ? lv[b] : 0.0;
        return ok;
    }
    // the published snapshot of a result: false (levels unusable, all 0) on clip abstain; P513: also false when every level is 0
    // (a clean clip publishes nothing; the merge stays on its exact passthrough either way)
    static bool Publishable(const ref::Result& r, double sd[6])
    {
        bool any = false; for (int b = 0; b < ref::NB; ++b) any = any || r.b[b].levelOut > 0;
        const bool ok = r.clip != "abstain" && any;
        for (int b = 0; b < ref::NB; ++b) sd[b] = ok ? r.b[b].levelOut : 0.0;
        return ok;
    }
    static bool ShowsGrain(const ref::Band& e) { return ref::speaks(e) && e.ciLo > ref::FLOOR; }
    // the film's levels hold for a shot when a band of its own shows grain and no band that speaks contradicts them: clean where the film would take
    // grain out, or (both are estimates) an interval apart from the film's
    static bool Confirms(const ref::Result& own, const ref::Result& film)
    {
        bool grain = false;
        for (int m = 0; m < ref::NB; ++m) {
            const ref::Band& e = own.b[m]; const ref::Band& f = film.b[m];
            if (!ref::speaks(e)) continue;
            if (e.ciHi < ref::FLOOR ? f.levelOut > 0 : f.decidable && (e.ciHi < f.ciLo || e.ciLo > f.ciHi)) return false;
            grain = grain || ShowsGrain(e);
        }
        return grain;
    }
    static const char* PublishWord(const ref::Result& r, bool ok) { return ok ? "published" : r.clip == "abstain" ? "not published (clip abstain)" : "not published (clean: every level 0)"; }

private:
    struct Raw { uint64_t shot; int triplet; const uint8_t* data; size_t pitch; Sample fmt; std::atomic<int>* released; std::vector<uint8_t> own;
                 std::chrono::steady_clock::time_point shotStart; int sdW = 0, sdH = 0; };   // P833g: sdW > 0 = an SD raw triplet
    struct Trip { uint64_t shot; int triplet; std::vector<ref::fe::Img> slot[kSlots]; int next = 0; std::chrono::steady_clock::time_point shotStart{};
                  bool sd = false; };   // P826g: an SD triplet (slot[s] = one W x H picture)
    std::chrono::steady_clock::time_point shotStart_{}; bool firstTimed_ = false;   // P520 (worker thread)
    void ShotStartOf(const Trip& t) { shotStart_ = t.shotStart; firstTimed_ = false; }
    // P520: one line per table (the first, early or final, and the final) when the shot start is known: seconds since it
    // and FNV-1a over the block list's bytes (pb, fm, ge, lvl, t, j per block) so two runs compare bit for bit
    void TimeLine(const char* what, bool pub)
    {
        if (shotStart_ == std::chrono::steady_clock::time_point{}) return;
        uint32_t h = pm::kFnvBasis;
        auto add = [&](const auto& v) { h = pm::Fnv1a32(&v, sizeof v, h); };
        for (const ref::Block& b : blocks_) { add(b.pb); add(b.fm); add(b.ge); add(b.lvl); add(b.t); add(b.j); }
        log_(pm::Fmt("TEST ONLY grain meter: shot %llu %s table (%d triplet(s)) %.3f s after the shot start, levels %s; %zu blocks fnv %08x",
                     Ull(shot_), what, trips_, SecondsSince(shotStart_), pub ? "published" : "not published", blocks_.size(), h));
    }
    Log log_;
    std::function<void()> onStart_; int threads_ = 1; std::atomic<bool> abort_{false};   // P506
    std::vector<EarlyTable> early_; bool keepBlocks_ = false; std::vector<std::pair<uint64_t, std::vector<ref::Block>>> shotBlocks_;   // P506 tests (under mu_)
    std::chrono::steady_clock::time_point shotT0_{};   // P506: the shot's first tile (worker thread only)
    std::mutex mu_; std::condition_variable cv_, done_;
    std::deque<Raw> raw_; std::deque<Trip> work_;
    bool stop_ = false, drain_ = false; int inFlight_ = 0;   // P502: triplets submitted and not yet fully measured
    uint64_t only_ = 0; bool inHand_ = false;   // Only(): the oldest shot still asked for; the worker is measuring work_.front() (it stays where it is)
    uint64_t shot_ = 0; std::vector<ref::Block> blocks_; int trips_ = 0;
    static constexpr int64_t kShotT = 100;   // the film's t of a triplet = shot x this + its centre frame (SdCentre's last is 43), so every triplet is its own
    std::vector<ref::Block> film_;   // the film's memory (worker thread): the newest tiles of the shots before this one, without the shots that had none
    std::vector<std::pair<uint64_t, ref::Result>> results_;
    uint64_t lvShot_ = 0; bool lvOk_ = false, lvClean_ = false; double lvSd_[6] = {}; ref::Likes lvLikes_;   // P499: the newest shot's levels (under mu_)
    std::thread th_;   // last: starts after the members above exist

    // P833g (SD R3a): the SD staging read: codes per slot (NV12 << 2, P010 >> 6, U16 as is), the active rect over the triplet (judgedec temporal max,
    // 10-bit thresholds, even corners; a whole-dark triplet = the full picture), each slot cropped to it; FNV-1a per slot over the full slot's raw bytes.
    Trip ConvertSd(const Raw& r)
    {
        Trip t{r.shot, r.triplet, {}, 0, r.shotStart, true};
        const int W = r.sdW, H = r.sdH; const size_t bpp = r.fmt == Sample::NV12 ? 1 : 2;
        std::vector<uint16_t> codes[kSlots]; const uint16_t* planes[kSlots]; std::string sums;
        for (int s = 0; s < kSlots; ++s) {
            codes[s].resize(size_t(W) * H); uint32_t h = pm::kFnvBasis;
            for (int y = 0; y < H; ++y) {
                const uint8_t* p = r.data + (size_t(SdSlotRow(s, H)) + y) * r.pitch;
                h = pm::Fnv1a32(p, size_t(W) * bpp, h);
                uint16_t* o = codes[s].data() + size_t(y) * W;
                for (int x = 0; x < W; ++x) {
                    if (bpp == 1) o[x] = uint16_t(uint32_t(p[x]) << 2);
                    else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); o[x] = uint16_t(r.fmt == Sample::P010 ? u >> 6 : u); }
                }
            }
            planes[s] = codes[s].data();
            sums += pm::Fmt(" %08x", h);
        }
        if (r.released) r.released->store(1, std::memory_order_release);
        Rect a = ActiveRect(planes, kSlots, W, H, size_t(W), 10, true);
        if (a.y1 <= a.y0 || a.x1 <= a.x0) a = Rect{ 0, H, 0, W, true, false };   // a 1-row/col rect rounded away: the full picture (frontUnitSd: < 208 px = no blocks)
        for (int s = 0; s < kSlots; ++s) {
            ref::fe::Img im; im.H = a.y1 - a.y0; im.W = a.x1 - a.x0; im.v.resize(size_t(im.H) * im.W);
            for (int y = 0; y < im.H; ++y) { const uint16_t* p = codes[s].data() + size_t(a.y0 + y) * W + a.x0; float* o = im.v.data() + size_t(y) * im.W;
                for (int x = 0; x < im.W; ++x) o[x] = float(p[x]); }
            t.slot[s].push_back(std::move(im));
        }
        log_(pm::Fmt("TEST ONLY grain meter: shot %llu SD triplet %d (frames %d-%d since the shot start) taken by the worker; %dx%d, active rows %d:%d cols %d:%d%s; luma FNV-1a per slot (full picture):%s",
                     Ull(r.shot), r.triplet, SdCentre(r.triplet) - 1, SdCentre(r.triplet) + 1, W, H, a.y0, a.y1, a.x0, a.x1, a.dark ? " (dark: full picture)" : a.bars ? " (bars)" : "", sums.c_str()));
        return t;
    }
    Trip Convert(const Raw& r)
    {
        Trip t{r.shot, r.triplet, {}, 0, r.shotStart};
        const size_t bpp = r.fmt == Sample::NV12 ? 1 : 2;
        std::string sums;
        for (int s = 0; s < kSlots; ++s) {
            sums += s ? " |" : "";
            t.slot[s].resize(kTiles);
            for (int j = 0; j < kTiles; ++j) {
                ref::fe::Img& im = t.slot[s][j]; im.H = im.W = kTile; im.v.resize(size_t(kTile) * kTile);
                const size_t y0 = size_t(s) * 2048 + size_t(j / kGrid) * kTile, x0 = size_t(j % kGrid) * kTile * bpp;
                uint32_t h = pm::kFnvBasis;
                for (int y = 0; y < kTile; ++y) {
                    const uint8_t* p = r.data + (y0 + y) * r.pitch + x0;
                    h = pm::Fnv1a32(p, size_t(kTile) * bpp, h);
                    float* o = im.v.data() + size_t(y) * kTile;
                    for (int x = 0; x < kTile; ++x) {
                        if (bpp == 1) o[x] = float(uint32_t(p[x]) << 2);
                        else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); o[x] = float(r.fmt == Sample::P010 ? u >> 6 : u); }
                    }
                }
                sums += pm::Fmt(" %08x", h);
            }
        }
        if (r.released) r.released->store(1, std::memory_order_release);
        log_(pm::Fmt("TEST ONLY grain meter: shot %llu triplet %d (frames %d-%d since the shot start) taken by the worker; luma FNV-1a per tile, slots |:%s",
                     Ull(r.shot), r.triplet, kCentre[r.triplet] - 1, kCentre[r.triplet] + 1, sums.c_str()));
        return t;
    }
    static double SecondsSince(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count(); }
    void CloseShot()
    {
        if (trips_ == 0) return;
        const ref::Result res = ref::meter(blocks_, kKhp, true);
        double sdTmp[6]; const bool pub = Publishable(res, sdTmp);
        log_(pm::Fmt("TEST ONLY grain meter: shot %llu measured (%d triplet(s), %zu flat blocks, rule G3, levels %s)%s", Ull(shot_), trips_, blocks_.size(), PublishWord(res, pub), FormatResult(res).c_str()));
        log_(pm::Fmt("TEST ONLY grain meter: shot %llu table after %.1f s of worker time since its first tile (%d tile thread(s), front end %s)", Ull(shot_), SecondsSince(shotT0_), threads_, ref::fe::FastPathName()));
        if (!firstTimed_) { firstTimed_ = true; TimeLine("first", pub); }
        TimeLine("final", pub);
        { std::lock_guard l(mu_); results_.emplace_back(shot_, res); if (trips_ >= ref::kRuleTrips) Publish(res); if (keepBlocks_) shotBlocks_.emplace_back(shot_, blocks_); }
        EndShot(res);
    }
    void Publish(const ref::Result& r) { lvShot_ = shot_; lvOk_ = Publishable(r, lvSd_); lvLikes_ = r.likes; lvClean_ = !lvOk_ && r.clip != "abstain"; }   // under mu_
    // the shot at hand is over (r = what its blocks say): they go into the film's memory, which keeps as many tiles as one shot's schedule has,
    // when they show grain or are too few to say (short shots add up)
    void EndShot(const ref::Result& r)
    {
        if (std::any_of(std::begin(r.b), std::end(r.b), ShowsGrain) || std::none_of(std::begin(r.b), std::end(r.b), ref::speaks)) {
            for (ref::Block b : blocks_) { b.t += int64_t(shot_) * kShotT; film_.push_back(b); }
            std::set<std::pair<int64_t, int64_t>> tiles; size_t from = film_.size();
            for (; from > 0; --from) { tiles.emplace(film_[from - 1].t, film_[from - 1].j); if (tiles.size() > size_t(kTriplets * kTiles)) break; }
            film_.erase(film_.begin(), film_.begin() + ptrdiff_t(from));
        }
        blocks_.clear(); trips_ = 0; sdDecided_ = false;
    }
    // a shot without kRuleTrips triplets: the film's levels, once its own blocks confirm them; its own table replaces them
    void Seed()
    {
        if (film_.empty() || (lvShot_ == shot_ && lvOk_)) return;
        const ref::Result film = ref::meter(film_, kKhp, true), own = ref::meter(blocks_, kKhp, true);
        double sd[6]; const bool ok = Publishable(film, sd) && Confirms(own, film);
        log_(pm::Fmt("grain meter: shot %llu: the film's levels are %s after %d triplet(s), %.3f s after the shot start | film:%s | shot:%s", Ull(shot_), ok ? "taken" : "not confirmed", trips_,
                     SecondsSince(shotStart_), FormatResult(film).c_str(), FormatResult(own).c_str()));
        if (ok) { std::lock_guard l(mu_); Publish(film); }
    }
    // P506: a triplet's 16 tiles are done: the 4th closes the shot (unchanged); from the 3rd measured triplet on, rule A can decide (nTrip >= 3):
    // the levels so far are published as soon as the clip is not abstain (the 4th refines them); nothing is published while it abstains
    // P826g SD (P793g schedule): the table is read and logged after EVERY SD triplet from the 3rd; only the FIRST decided one (clip not abstain)
    // publishes (when Publishable); later early reads do not re-publish; the 14th triplet (or a newer shot / Drain) closes and re-publishes the final.
    bool sdDecided_ = false;   // P826g: the open SD shot's first decided early table was seen (worker thread)
    void TripletDone(int triplet, bool sd = false)
    {
        ++trips_;
        if (trips_ < ref::kRuleTrips) Seed();   // too few for a table of its own, also when the schedule ends here (the others were lost)
        if (triplet == (sd ? kSdTriplets : kTriplets) - 1) { CloseShot(); return; }
        if (trips_ < ref::kRuleTrips) return;
        const ref::Result res = ref::meter(blocks_, kKhp, true);
        double sdTmp[6]; const bool pub = Publishable(res, sdTmp);   // P513: the same rule as the final table (abstain or every level 0 -> nothing)
        log_(pm::Fmt("TEST ONLY grain meter: shot %llu early levels (%d triplet(s), %zu flat blocks, rule G3, %.1f s since its first tile, %d tile thread(s)): %s%s", Ull(shot_), trips_,
                     blocks_.size(), SecondsSince(shotT0_), threads_, sd && sdDecided_ ? "read only (SD: the first decided table stays published)" : PublishWord(res, pub), FormatResult(res).c_str()));
        if (!firstTimed_) { firstTimed_ = true; TimeLine("first", pub); }
        std::lock_guard l(mu_); early_.push_back({shot_, trips_, res});
        if (sdDecided_) return;
        sdDecided_ = sd && res.clip != "abstain";
        Publish(res);   // from here on its own table counts: a seed goes, also when the table says clean or abstains
    }
    // P826g: an SD triplet = one unit (the whole active picture; CPU seed + align), blocks labelled by their 2x2 cell, t = SdCentre(triplet)
    void SdUnit(Trip& t)
    {
        std::vector<int64_t> jj; const ref::fe::Unit u = ref::fe::frontUnitSd(t.slot[1][0], t.slot[0][0], t.slot[2][0], jj);
        ref::fe::blocksOf(u, SdCentre(t.triplet), [&](size_t i) { return jj[i]; }, blocks_);
        t.next = kTiles; TripletDone(t.triplet, true);
    }
    void Unit(Trip& t)   // one tile of the triplet: centre slot 1, neighbours slots 0 and 2
    {
        if (t.shot != shot_) { CloseShot(); shot_ = t.shot; }
        if (trips_ == 0 && t.next == 0 && blocks_.empty()) { shotT0_ = std::chrono::steady_clock::now(); ShotStartOf(t); }
        if (t.sd) { SdUnit(t); return; }
        const int j = t.next;
        const ref::fe::Unit u = ref::fe::frontUnit(t.slot[1][j], t.slot[0][j], t.slot[2][j], false);
        ref::fe::blocksOf(u, kCentre[t.triplet], [j](size_t) { return int64_t(j); }, blocks_);
        if (++t.next == kTiles) TripletDone(t.triplet);
    }
    // P506 (threads > 1): the whole triplet on threads_ threads (this one + threads_ - 1 helpers spawned for it and joined; no pool). Each tile's
    // blocks go to its own buffer; after the join they are appended in tile order, so the shot's block list (and its table) is bit-exact to 1 thread.
    // Called without mu_; the helpers stop between tiles on close (abort_). False when stopped (the triplet's blocks are dropped).
    bool Triplet(Trip& t)
    {
        if (t.shot != shot_) { CloseShot(); shot_ = t.shot; }
        if (trips_ == 0 && blocks_.empty()) { shotT0_ = std::chrono::steady_clock::now(); ShotStartOf(t); }
        if (t.sd) { if (abort_.load()) return false; SdUnit(t); return true; }   // P826g: one unit, no helper threads
        std::vector<std::vector<ref::Block>> per(kTiles); std::atomic<int> next{0}, done{0};
        auto body = [&] {
            for (int j; !abort_.load() && (j = next.fetch_add(1)) < kTiles;) {
                const ref::fe::Unit u = ref::fe::frontUnit(t.slot[1][j], t.slot[0][j], t.slot[2][j], false);
                ref::fe::blocksOf(u, kCentre[t.triplet], [j](size_t) { return int64_t(j); }, per[j]);
                done.fetch_add(1);
            }
        };
        std::vector<std::thread> helpers;
        for (int h = 1; h < std::min(threads_, kTiles); ++h) helpers.emplace_back([&] { if (onStart_) onStart_(); body(); });
        body();
        for (auto& h : helpers) h.join();
        t.next = done.load();
        if (t.next != kTiles) return false;
        for (int j = 0; j < kTiles; ++j) blocks_.insert(blocks_.end(), per[j].begin(), per[j].end());
        TripletDone(t.triplet);
        return true;
    }
    void Run()
    {
        std::unique_lock l(mu_);
        for (;;) {
            cv_.wait(l, [this] { return stop_ || drain_ || !raw_.empty() || !work_.empty(); });
            if (stop_) return;
            for (; !work_.empty() && work_.front().shot < only_; work_.pop_front()) { --inFlight_; done_.notify_all(); }   // Only(): what was in hand then
            if (shot_ < only_ && !blocks_.empty()) { l.unlock(); EndShot(ref::meter(blocks_, kKhp, true)); l.lock(); continue; }   // and that shot gets no table
            if (shot_ < only_) { trips_ = 0; sdDecided_ = false; }
            if (!raw_.empty()) {   // read the caller's buffer first, so it is released before any meter maths
                Raw r = std::move(raw_.front()); raw_.pop_front();
                l.unlock(); Trip t = r.sdW > 0 ? ConvertSd(r) : Convert(r); l.lock();   // P833g: SD raw triplets read apart (tile Convert unchanged)
                work_.push_back(std::move(t));
                continue;
            }
            if (!work_.empty()) {
                Trip* t = &work_.front(); inHand_ = true;
                if (threads_ > 1) {   // P506: the whole triplet at once
                    l.unlock(); const bool ok = Triplet(*t); l.lock(); inHand_ = false;
                    if (!ok) continue;   // stopped: stop_ is set, the loop returns
                    work_.pop_front(); if (inFlight_ > 0) --inFlight_; done_.notify_all();
                    continue;
                }
                l.unlock(); Unit(*t); l.lock(); inHand_ = false;
                if (t->next == kTiles) { work_.pop_front(); if (inFlight_ > 0) --inFlight_; done_.notify_all(); }
                continue;
            }
            if (drain_) { l.unlock(); CloseShot(); l.lock(); drain_ = false; done_.notify_all(); }
        }
    }
};

}   // namespace pushmpc::grainmeter
