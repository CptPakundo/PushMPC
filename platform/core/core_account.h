// platform/core/core_account.h - how every host of the core (the DirectShow filter, VapourSynth's host with VLC's and Kodi's bridge, mpv's module)
// reads what the running pictures cost: the core's samples, one per source picture, kept in memory taken once, and the core's figure of each
// element. A host says when it looks and what it knows of the pictures; the figures are the same whoever asks, however often. No decision here.
// Contract: tests/contract/core_account.cpp
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <vector>
#include "../../base/ring.h"
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include "../../logic/measure/account.h"
#include "../../logic/measure/frame_time.h"
#include "core_notes.h"

namespace pm {

class CoreAccount {
public:
    // one source picture: the core's sample, the host's word on it (DirectShow: the ladder's level it was made at), when it was read (the host's clock)
    // and whether other programs used the card then, once that is judged (watched: somebody could tell)
    struct Picture { PushCoreGpuTiming t; int level = 0; int64_t at = 0; bool loaded = false, watched = false; };
    const std::shared_ptr<CoreNotes> notes = std::make_shared<CoreNotes>();   // what the host tells the core; its threads keep it as long as they run
    static constexpr uint32_t kWindowMs = uint32_t(measure::kWindow / 10000);
    struct Batch { std::array<PushCoreGpuTiming, 256> t; uint32_t n = 0; PushCoreElementCost grain{}, back{}; };   // grain: film grain removal runs in front of the graph, and putting it back (back) behind it, so no sample has them

    // in two steps, for a host that calls the core and reads the account under two locks: what the core has since the last call ...
    static void Take(const PushCoreApi& api, PushCore* core, Batch& b) { b.n = 0; if (core && api.takeGpuTimings) api.takeGpuTimings(core, b.t.data(), uint32_t(sizeof b.t[0]), uint32_t(b.t.size()), &b.n); b.grain = Of(api, core, measure::element::Grain); b.back = Of(api, core, measure::element::GrainBack); }
    // ... and into the account
    void Keep(const Batch& b, int level, int64_t at) { for (uint32_t i = 0; i < b.n; ++i) pictures_.push({ b.t[i], level, at }); grain_ = b.grain; back_ = b.back; }
    const PushCoreElementCost& Grain() const { return grain_; }   // as the core had it at the last look; count 0: it did not run
    const PushCoreElementCost& GrainBack() const { return back_; }   // ... for one shown picture
    // in one step, for the others: all there is, at most once a second (`second` = one of the host's clock)
    void Read(const PushCoreApi& api, PushCore* core, int64_t at, int64_t second)
    {
        if (core != core_) { Clear(); core_ = core; }   // another graph took over
        if (read_ && at - last_ < second) return;
        read_ = true; last_ = at;
        notes->Give(api, core);
        Batch b;
        do { Take(api, core, b); Keep(b, 0, at); } while (b.n == b.t.size());
    }
    // what the core's account says of one element, on the card, over the last window; count 0: nothing. Its state: whether other programs used the card then, as the host told the core
    static PushCoreElementCost Of(const PushCoreApi& api, PushCore* core, measure::Element e)
    {
        auto sum = pmSized<PushCoreAccountSum>(); std::array<PushCoreElementCost, 2 * size_t(measure::element::Count)> rows{}; uint32_t n = 0;
        if (core && api.account && api.account(core, kWindowMs, &sum, rows.data(), uint32_t(sizeof rows[0]), uint32_t(rows.size()), &n) == PUSHCORE_OK)
            for (uint32_t i = 0; i < n; ++i) if (rows[i].element == uint32_t(e) && !rows[i].side) return rows[i];
        return {};
    }
    void Clear() { pictures_.clear(); grain_ = {}; back_ = {}; read_ = false; }   // a new graph: what the one before cost is not its cost

    const Ring<Picture, 2048>& Pictures() const { return pictures_; }
    bool Empty() const { return pictures_.empty(); }
    int64_t Newest() const { return pictures_.empty() ? 0 : pictures_.back().at; }
    // what was judged of the pictures read in (from, to]
    void Judge(int64_t from, int64_t to, bool loaded, bool known) { for (auto& p : pictures_) if (p.at > from && p.at <= to) { p.loaded = loaded; p.watched = known; } }

    // the median GPU time of a source picture among those read from `from` on, all our work, < 0 = not measured
    double GpuMs(int64_t from) const { return Median([&](const Picture& p) { return p.at >= from ? measure::FrameTime(p.t).gpuMs : -1.0; }, pictures_.size()); }
    // the median of one time over the last `most` pictures that have it, 0 = none
    double Last(double PushCoreGpuTiming::* ms, size_t most) const { return std::max(0.0, Median([&](const Picture& p) { return p.t.*ms; }, most)); }

    // what each element costs, from the core's own account, as one log line
    static std::string Text(const PushCoreApi& api, PushCore* core, uint32_t windowMs = kWindowMs)
    {
        auto sum = pmSized<PushCoreAccountSum>(); std::array<PushCoreElementCost, 2 * size_t(measure::element::Count)> rows{}; uint32_t n = 0;
        if (!core || !api.account || api.account(core, windowMs, &sum, rows.data(), uint32_t(sizeof rows[0]), uint32_t(rows.size()), &n) != PUSHCORE_OK || !sum.pictures) return {};
        std::string s = std::format("time account: {} pictures, GPU {:.2f} / {:.2f} ms each (median / p95), from first to last {:.2f} ms{}{}{}; ms each time, x a picture:", sum.pictures, sum.busyMsP50, sum.busyMsP95,
            sum.spanMsP50, sum.state & measure::kResting ? ", the card hardly used (upper bounds)" : "", sum.state & measure::kCold ? ", just started" : sum.state & measure::kLoaded ? ", other programs used the card" : "", sum.untimed ? std::format(", {} passes untimed", sum.untimed) : "");
        for (uint32_t i = 0; i < n; ++i)
            s += std::format("{} {}{} {:.2f} / {:.2f} x{:.2f}", i ? "," : "", rows[i].element < uint32_t(measure::element::Count) ? measure::element::kRows[rows[i].element].name : "?",
                             rows[i].side ? " (processor)" : "", rows[i].msP50, rows[i].msP95, rows[i].perPicture);
        return s;
    }

private:
    template <class Ms> double Median(Ms&& ms, size_t most) const
    {
        std::array<double, 2048> x; size_t n = 0;
        for (size_t i = pictures_.size(); i-- > 0 && n < most;) if (const double v = ms(pictures_[i]); v >= 0) x[n++] = v;
        return measure::upperMedian(x.data(), n);
    }
    Ring<Picture, 2048> pictures_; PushCoreElementCost grain_{}, back_{};
    int64_t last_ = 0; bool read_ = false; const PushCore* core_ = nullptr;
};

}  // namespace pm
