// pm::step, the delivery check (a08): generated frames late or dropped at the applied multiplier although the GPU timings fit cap
// Auto one step lower for this file. Facts in (CapFacts: the clock, the cumulative counts, the applied multiplier), one pure step per
// Auto tick (CapTick: the 10-s window, the screen's word, the cap), actions out (CapOut: what to log and count). No clock, lock, log
// or thread. DeliveryOverloaded and DeliveryCap came word for word from the filter's Auto header.
#pragma once
#include "window.h"
#include "../../settings/settings.h"   // kMaxSmoother
#include "../../../pushmpc/include/pushmpc/pushcore_abi.h"   // PUSHCORE_FG_NVOF

namespace pm {

// The delivery check (the filter, every 10 s of playback): this many generated frames dropped or shown late in the window
// means the multiplier does not hold here even when the GPU timings fit (the renderer's own per-frame work, for one, is
// not in them): Auto caps the multiplier one step lower (DeliveryCap below)
inline bool DeliveryOverloaded(uint64_t lateFrames, uint64_t generatedFrames)
{
    return lateFrames >= 10 && lateFrames * 100 >= generatedFrames;
}
// The cap the delivery check keeps for one file: a multiplier that came late caps Auto one step below it; after a clean
// stretch (60 s, doubled for each time that multiplier failed, at most 16 min) the cap opens one step again, so Auto
// can go back up. Within the cap Auto's usual rules pick (VRR: the largest that fits; a fixed refresh: the shortest hold,
// a tie going to the even cadence).
struct DeliveryCap {
    int cap = 0;                 // 0 = none
    int fails[kMaxSmoother + 2] = {};
    double cleanMs = 0;          // clean playback since the last change
    static constexpr double kCleanMs = 60000.0, kCleanMaxMs = 960000.0;   // the clean stretch that opens the cap one step; its ceiling (16 min)
    // one 10-s window at the applied multiplier; true when the cap changed
    bool Update(bool overloaded, int applied, double windowMs)
    {
        if (overloaded && applied > 2) {
            ++fails[std::min(applied, kMaxSmoother + 1)];
            cap = applied - 1; cleanMs = 0;
            return true;
        }
        if (overloaded) { cleanMs = 0; return false; }
        if (!cap) return false;
        cleanMs += windowMs;
        const int n = std::max(1, fails[std::min(cap + 1, kMaxSmoother + 1)]);
        if (cleanMs < std::min(kCleanMs * double(1 << std::min(n - 1, 4)), kCleanMaxMs)) return false;
        cap = cap + 1 >= kMaxSmoother ? 0 : cap + 1; cleanMs = 0;
        return true;
    }
};

}  // namespace pm

namespace pm::step {

inline constexpr double kCapWindowMs = 10000.0;   // one window of the delivery check (the 10 s of DeliveryOverloaded's rule)
// cumulative counts: generated frames late or dropped (the excused taken off), generated, late by the old stamp (P376), and the
// screen's evidence (P460: trusted windows, confirming windows, frames expected, frames missing)
struct CapCounts { uint64_t late = 0, gen = 0, lateOld = 0, scrValid = 0, scrConf = 0, scrExp = 0, scrMiss = 0; };
// A late count with the excused taken off, never below 0 (the host reads the two counters apart): CapCounts' late and lateOld
inline uint64_t Unexcused(uint64_t all, uint64_t excused) { return all - std::min(excused, all); }
struct CapState { DeliveryCap cap; int64_t winQ = 0; CapCounts at; };   // the cap; the open window's start and the counts there
// settle: within 5 s of a start, rebuild or seek, a method above optical flow, or the end drain: the window starts over.
// applied: the applied multiplier. exemptNoNet: the held-on-time rule is on without its safety net (P376's counterfactual line)
struct CapFacts { int64_t q; double freq; CapCounts now; bool settle; int applied; bool exemptNoNet; };
// the settle of CapFacts. sinceMs: since the last start, rebuild or seek; fgRun: the running method's core id (above optical flow =
// a method whose late frames are not this check's); eos: the end drain after the stream's end (the last frames, not steady delivery)
inline constexpr double kCapSettleMs = 5000.0;   // the 5 s above
struct CapSettleFacts { double sinceMs; uint32_t fgRun; bool eos; };
inline bool CapSettling(const CapSettleFacts& f) { return f.sinceMs < kCapSettleMs || f.fgRun > PUSHCORE_FG_NVOF || f.eos; }
// closed: a window ended this tick (d = its deltas; the host stores the cap). unconfirmed: late, but the screen was full (no cap).
// oldWould: the old rule would have capped here (log only). changed: the cap moved (over: set, else lifted from capWas)
struct CapOut { bool closed = false, unconfirmed = false, oldWould = false, changed = false, over = false; int capWas = 0; CapCounts d; };

inline CapOut CapTick(CapState& st, const CapFacts& f)
{
    CapOut o;
    if (!st.winQ || f.settle) { st.winQ = f.q; st.at = f.now; return o; }
    const double winMs = TickMs(f.q - st.winQ, f.freq);
    if (winMs < kCapWindowMs) return o;
    o.closed = true;
    o.d = { f.now.late - st.at.late, f.now.gen - st.at.gen, f.now.lateOld >= st.at.lateOld ? f.now.lateOld - st.at.lateOld : 0,
            f.now.scrValid - st.at.scrValid, f.now.scrConf - st.at.scrConf, f.now.scrExp - st.at.scrExp, f.now.scrMiss - st.at.scrMiss };
    const bool lateNow = DeliveryOverloaded(o.d.late, o.d.gen);
    // P460: late frames cap only when the screen confirms them (P455 threshold over this window); no screen evidence -> the counts alone
    const bool lateConf = DeliveryCapConfirmed(lateNow, o.d.scrValid, o.d.scrConf);
    const bool canLower = f.applied > 2 && (!st.cap.cap || f.applied <= st.cap.cap);
    o.unconfirmed = lateNow && !lateConf && canLower;
    o.over = lateConf && canLower;
    o.oldWould = f.exemptNoNet && !lateNow && DeliveryOverloaded(o.d.lateOld, o.d.gen) && canLower;
    o.capWas = st.cap.cap;
    if (lateConf && !o.over) st.cap.cleanMs = 0;   // late, but nothing to lower: not a clean stretch either
    else o.changed = st.cap.Update(o.over, f.applied, winMs);
    st.winQ = f.q; st.at = f.now;
    return o;
}

}  // namespace pm::step
