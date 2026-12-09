// PushMpcReload.h: the settings reload (pushcore_reload, a graph rebuild) on its own thread, never under the filter's
// core lock, never at the same time as another pushcore close, and never waited for without a bound.
//
// Why (F-T1, 2026-11-27): DoReload ran pushcore_reload on the copier thread while holding the core lock, and the
// idle quick graph (fast start) was closed on another thread in the same millisecond (DrainCore -> CloseRetired). In
// 4 of 5 Auto rebuilds neither the close nor the reload ever returned; the deliverer then blocked on the core lock at
// its 10-s stats line (frozen picture) and Stop blocked joining the copier (MPC-HC's watchdog killed the process).
// The one rebuild that completed had the close finish first, then the reload. So here:
//   1. the idle quick graph (and any pushcore close still running on its own thread) is closed BEFORE the reload,
//      one after the other on the reload's thread, as in that working run (and as in 1.0.0, where no second graph was
//      alive at a reload);
//   2. the instance is taken out of the filter's slot under the core lock, then the lock is released: every other
//      thread (Receive, the deliverer's stats, EndFlush, Stop) only ever waits for short pushcore calls, and the
//      source frames are shown meanwhile;
//   3. the caller waits with a bound: on Stop it gives the reload a short grace and then abandons it; after the
//      timeout it abandons it too. An abandoned reload's thread closes the instance itself when (if) pushcore returns,
//      and touches nothing of the filter (it holds only the job and the API table).
// Fast reloads behave as before: the same instance goes back into the slot with its new output info.
// Header-only so filter/tools/reload_test.cpp drives this same code against a stub pushcore API (CPU only).
#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "pushmpc/pushcore_abi.h"

namespace pm::reload {

using Clock = std::chrono::steady_clock;
inline double MsSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// The drain before a settings reload (round 5; pushcore_drain, PUSHCORE_FEATURE_DRAIN). The 9bf476f retest lost 10-18
// source frames at every Auto reload (F2 16, F3 18 with a 771 ms freeze, F4 10): the copier dropped the filter's own ready
// frames and every pushcore output, and pushcore dropped its queue. Now the copier drains first: pushcore sends its queue
// through the old graph, Receive waits (canSubmit 0), the copier keeps delivering, then the reload. One step per copier
// pass, from pushcore_drain's answer and the stream clock:
//   Reload      nothing is left inside: the reload drops nothing;
//   Wait        outputs still to come: poll and deliver, then ask again;
//   ReloadLate  the stream clock passed the last source frame given to pushcore by a frame: whatever is left would be
//               late anyway (the deliverer drops late frames), so the reload goes ahead and drops it (as before);
//   ReloadNoDrain  a core without the drain, or an error from it: the reload as before.
// No fixed time limit: a paused stream (no clock) waits for the GPU; a GPU that stops giving frames is output health's case
// (Health: the frames inside are owed output, so the copier shows the source frames after noOutputMs).
enum class DrainStep { Reload, Wait, ReloadLate, ReloadNoDrain };
inline DrainStep DrainVerdict(bool haveDrain, int drainResult, bool clockRunning, int64_t now100ns, int64_t lastSubmitPts100ns, int64_t frame100ns)
{
    if (!haveDrain) return DrainStep::ReloadNoDrain;
    if (drainResult == PUSHCORE_OK) return DrainStep::Reload;
    if (drainResult != PUSHCORE_BUSY) return DrainStep::ReloadNoDrain;
    if (clockRunning && lastSubmitPts100ns != INT64_MIN && now100ns > lastSubmitPts100ns + std::max<int64_t>(frame100ns, 0)) return DrainStep::ReloadLate;
    return DrainStep::Wait;
}

// Seamless settings reload (P259): instead of tearing the running graph down (the source frames shown for ~1.2 s while the
// new one builds), a new instance is opened beside it with the new settings, the running graph keeps playing, and the new
// one takes over at a source frame (the quick-start handover). Two graphs live for a moment, so it needs video memory for
// one more graph (the running one is already in the usage) plus a margin. Only for a mid-play settings change at the same
// format (Auto's plan, the user's settings); a forced or legacy reload, a display change or a step back with no generated
// frames keep the tear-down reload (a refused or failed swap keeps the running graph: SwapRetry below).
// Video memory of one graph (the quick-start estimate: the pools at the output size plus the frame generation buffers and
// the SDK contexts; 1.7 GB + 0.5 GB + ~0.4 GB at 3840x2080 8x, measured)
inline double GraphVideoBytes(uint32_t outW, uint32_t outH, uint32_t multiplier)
{
    const double frame = double(std::max(outW, 640u)) * std::max(outH, 360u) * 4.0;
    return frame * (200.0 + 4.0 * multiplier) + 600.0 * 1048576.0;
}
constexpr double kSwapMarginBytes = 1024.0 * 1048576.0;
enum class SwapStep { Swap, Off, Legacy, NotSettings, NoCore, Busy, NoMemory, Failed };   // Failed: never a start verdict; the started swap was abandoned (did not open, fit or take its first frame)
struct SwapIn {
    bool enabled = true;        // SeamlessReload (debug key, default on)
    bool legacy = false;        // the PushFPS chain session: its reload reads the session files
    bool settingsOnly = false;  // Auto's / the user's settings at the same format (no forced reload, no display change, no step back with no generated frames, no holds-only swap failed just before)
    bool haveCore = false;      // a running graph that is Active (not faulted, not on the source frames)
    bool busy = false;          // a handover or another swap runs
    bool memoryKnown = false;   // the adapter answered QueryVideoMemoryInfo
    double roomBytes = 0;       // budget - current usage
    double needBytes = 0;       // GraphVideoBytes for the new settings
};
inline SwapStep SwapVerdict(const SwapIn& in)
{
    if (!in.enabled) return SwapStep::Off;
    if (in.legacy) return SwapStep::Legacy;
    if (!in.settingsOnly) return SwapStep::NotSettings;
    if (!in.haveCore) return SwapStep::NoCore;
    if (in.busy) return SwapStep::Busy;
    if (!in.memoryKnown || in.roomBytes < in.needBytes + kSwapMarginBytes) return SwapStep::NoMemory;
    return SwapStep::Swap;
}
// CAD-11 (orchestrator ruling 12-08): a swap that is refused (Busy, NoMemory) or abandoned (the new graph did not open, did
// not fit or refused its first frame) while the running graph still plays at its own plan does NOT tear it down (the source
// frames meanwhile are the on-screen dip): the plan is dropped, the running graph plays on, and the same plan is tried again
// after a back-off; after kTries tries it stays on the running graph (until Auto plans something else). In place stays only
// where the running graph cannot continue: a display change, a step back with no generated frames, no running graph, swap
// off / legacy, a forced reload. This is P259's failed-swap memory (no retry storm), now bounded instead of "in place next".
// Back-off 5 s doubling (5, 10 s; 3 tries span ~15 s plus Auto's own measured-cost waits): a swap open measured 1.8-16 s
// (CAD-10, P259), Busy clears at the running swap's retire and a retired graph's memory at its quiet close; a refusal lasting
// past that is the card's state, not a moment.
// CAD-12 (ruling B): the change's origin decides. Keep + retry is for Auto's own plan only; the user's own setting change keeps
// the in-place rebuild when its swap is refused or failed (the user asked for the change and expects it now)
inline bool SwapKeepsRunning(SwapStep s, bool user) { return !user && (s == SwapStep::Busy || s == SwapStep::NoMemory || s == SwapStep::Failed); }
struct SwapRetry {
    static constexpr int kTries = 3;
    static constexpr double kBackoffMs = 5000.0;
    uint64_t key = 0; int tries = 0; double nextMs = 0; bool asked = false;
    void Fail(uint64_t k, double nowMs) { tries = k == key ? tries + 1 : 1; key = k; nextMs = nowMs + kBackoffMs * double(1 << (tries - 1)); asked = false; }
    // true = this plan waits (backing off, or given up after kTries); another plan is never held
    bool Holds(uint64_t k, double nowMs) const { return tries > 0 && k == key && (tries >= kTries || nowMs < nextMs); }
    // Auto's gate, one call: an input change starts the tries afresh (also for a plan given up on); Hold = the plan waits;
    // CAD-13 Due = its back-off ran out: the plan (already chosen, its cost passed Decide; only the swap failed) is asked again
    // as its own input, once per failure (no measured-cost upgrade gate: that one is for new upgrades); None = no retry state.
    // CAD-14: the gate does not consume Due; Asked(k, true) does when the plan is handed over (Auto's apply), Asked(k, false)
    // re-arms it when the plan was dropped before it ran (P765 swap-start drop), so a later skip on the tick does not lose it
    enum class Gate { None, Hold, Due };
    Gate At(uint64_t k, double nowMs, bool inputChange)
    {
        if (inputChange) *this = {};
        if (Holds(k, nowMs)) return Gate::Hold;
        return tries == 0 || k != key || asked ? Gate::None : Gate::Due;
    }
    void Asked(uint64_t k, bool on) { if (k == key) asked = on; }
};
// CAD-11/12: an abandoned swap's route (AbandonSwap): Clear = no retry asked (the holds-only flag goes); Holds = a holds-only change,
// kept as it runs (DrainBeforeReload); Keep = Auto's own plan: the running graph plays on, the plan backs off (DropPlan, SwapRetry);
// InPlace = the user's own change: the settings go the tear-down way once
enum class AbandonStep { Clear, Holds, Keep, InPlace };
inline AbandonStep AbandonRoute(bool retry, bool holdsOnly, bool user) { return !retry ? AbandonStep::Clear : holdsOnly ? AbandonStep::Holds : SwapKeepsRunning(SwapStep::Failed, user) ? AbandonStep::Keep : AbandonStep::InPlace; }
inline const char* AbandonText(AbandonStep a)
{
    switch (a) {
    case AbandonStep::Clear: return "";
    case AbandonStep::Holds: return ": the holds stay as they run";
    case AbandonStep::Keep: return ": the running graph plays on, the plan is tried again later (no rebuild in place)";
    case AbandonStep::InPlace: return ": the graph is rebuilt in place instead (the user's own setting change)";
    }
    return "";
}
// P260: a change of Auto's hold flags alone mid-play (no tear-down rebuild for them alone: fix 1) goes through the swap when
// one can be tried; it is kept as it runs (until the next rebuild for another reason) when the swap is off, in the legacy
// session, or was refused since the last input change (else Auto would ask again every tick)
enum class HoldsStep { Swap, Defer };
inline HoldsStep HoldsOnlyRoute(bool swapEnabled, bool legacy, bool refusedSinceInputs)
{
    return swapEnabled && !legacy && !refusedSinceInputs ? HoldsStep::Swap : HoldsStep::Defer;
}
inline const char* SwapWhy(SwapStep s)
{
    switch (s) {
    case SwapStep::Swap: return "a new graph opens beside the running one";
    case SwapStep::Off: return "switched off (SeamlessReload 0)";
    case SwapStep::Legacy: return "the PushFPS chain session reloads its own way";
    case SwapStep::NotSettings: return "not a settings change at the same display (or a step back with no generated frames)";
    case SwapStep::NoCore: return "no running graph";
    case SwapStep::Busy: return "a handover runs";
    case SwapStep::NoMemory: return "not enough free video memory for a second graph";
    case SwapStep::Failed: return "the new graph did not open, fit or take its first frame";
    }
    return "?";
}

// Process-wide count of pushcore work running on threads of its own (closes, reloads). A reload waits until no close
// runs; a close on the player's thread is made synchronously only when nothing runs (else pushcore's graph lock could
// be held by a stuck instance and the player would wait for it).
class Background {
public:
    void BeginClose() { std::lock_guard<std::mutex> lk(m_); ++closes_; }
    void EndClose() { { std::lock_guard<std::mutex> lk(m_); --closes_; } cv_.notify_all(); }
    void BeginReload() { std::lock_guard<std::mutex> lk(m_); ++reloads_; }
    void EndReload() { { std::lock_guard<std::mutex> lk(m_); --reloads_; } cv_.notify_all(); }
    int Closes() { std::lock_guard<std::mutex> lk(m_); return closes_; }
    int Reloads() { std::lock_guard<std::mutex> lk(m_); return reloads_; }
    bool Idle() { std::lock_guard<std::mutex> lk(m_); return closes_ == 0 && reloads_ == 0; }
    // the threads doing that work now and what each does (the exit watchdog samples / names them)
    void Enter(const char* what) { std::lock_guard<std::mutex> lk(m_); threads_[GetCurrentThreadId()] = what; }
    void Leave() { std::lock_guard<std::mutex> lk(m_); threads_.erase(GetCurrentThreadId()); }
    std::string Threads()
    {
        std::lock_guard<std::mutex> lk(m_);
        std::string s;
        for (const auto& [tid, what] : threads_) s += std::format("{}[thread {}: {}]", s.empty() ? "" : " ", tid, what);
        return s.empty() ? std::string("(none)") : s;
    }
    // true when no close runs (any more) within ms
    bool WaitNoClose(double ms)
    {
        std::unique_lock<std::mutex> lk(m_);
        return cv_.wait_for(lk, std::chrono::duration<double, std::milli>(ms), [&] { return closes_ == 0; });
    }
private:
    std::mutex m_;
    std::condition_variable cv_;
    int closes_ = 0, reloads_ = 0;
    std::map<DWORD, const char*> threads_;
};
inline Background& Busy() { static Background b; return b; }

using CloseFn = void (*)(const PushCoreApi*, PushCore*);              // exception-safe pushcore close, no filter state
using LogFn = void (*)(const std::string&);
using SpawnFn = std::function<void(std::function<void()>)>;            // runs a function on a detached thread

// A pushcore close on a thread of its own, counted in Busy() (the filter's CloseAsync goes through this)
inline void CloseDetached(const SpawnFn& spawn, const PushCoreApi* api, PushCore* core, CloseFn close, LogFn log, const char* what, unsigned delayMs = 0)
{
    if (!api || !core) return;
    Busy().BeginClose();
    spawn([api, core, close, log, what, delayMs] {
        if (delayMs) std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        Busy().Enter(what);
        const auto t = Clock::now();
        close(api, core);
        Busy().Leave();
        if (log) log(std::format("{} closed in {:.0f} ms (on its own thread)", what, MsSince(t)));
        Busy().EndClose();
    });
}

// A reload abandoned after the timeout that later succeeds: its instance is handed here instead of being closed, while
// the filter still wants it (same file, still playing, nothing newer); the filter adopts it (TakeLate) or gives it up
// (ReleaseLate: a deposited instance is closed then, a later one is closed by the job's thread). One lock decides.
struct Late {
    std::mutex lock;
    bool wanted = true;
    PushCore* core = nullptr;
    PushCoreOutputInfo oi = {};
    double reloadMs = 0;
};

// The adoption veto: every reason the file has to stay on the source frames (a runtime fallback for any reason, a lost
// device, an interlaced verdict) bumps the generation. A late reload is kept at the timeout only when the timeout's own
// fallback was the only veto during the reload, and adopted only while nothing vetoed since (critic of 4e0563f: a plain
// flag cannot tell "PassD3D because of the timeout" from "PassD3D because the file is interlaced").
class Veto {
public:
    uint32_t Bump() { return ++gen_; }
    uint32_t Now() const { return gen_.load(); }
    // at the timeout: before = Now() before the reload, timeoutFallback = the timeout's Bump()
    static bool KeepAtTimeout(uint32_t before, uint32_t timeoutFallback, bool deviceLost) { return !deviceLost && timeoutFallback == before + 1; }
    // at adoption: kept = the timeout's Bump()
    bool StillValid(uint32_t kept) const { return gen_.load() == kept; }
private:
    std::atomic<uint32_t> gen_{ 0 };
};

struct Job {
    std::mutex lock;
    std::condition_variable cv;
    bool done = false, abandoned = false;
    int result = PUSHCORE_ERROR;
    bool closesStuck = false;        // earlier closes did not finish in time: the reload was not started
    PushCoreOutputInfo oi = {};
    std::string err;
    double retiredMs = 0, waitMs = 0, reloadMs = 0;
    const char* stage = "starting";  // where the job's thread is: the quick graph's close, the wait for closes, pushcore_reload
    std::shared_ptr<Late> late;      // set when the caller abandons after the timeout: a later success goes there
};

// Starts the reload of `core` on its own thread: first `retired` is closed (if any), then it waits up to closesWaitMs
// for every other pushcore close to finish, then pushcore_reload + pushcore_outputInfo. The caller no longer touches
// `core` until the job is done (Wait), and never after it abandoned the job.
inline std::shared_ptr<Job> Start(const PushCoreApi* api, PushCore* core, PushCore* retired, CloseFn close, LogFn log, const SpawnFn& spawn, double closesWaitMs)
{
    auto job = std::make_shared<Job>();
    Busy().BeginReload();
    if (retired) Busy().BeginClose();
    spawn([job, api, core, retired, close, log, closesWaitMs] {
        auto stage = [&](const char* s) { { std::lock_guard<std::mutex> lk(job->lock); job->stage = s; } Busy().Enter(s); };
        if (retired) {
            stage("closing the idle quick graph (pushcore_close)");
            const auto t = Clock::now();
            close(api, retired);
            job->retiredMs = MsSince(t);
            if (log) log(std::format("quick start: the idle quick graph closed in {:.0f} ms, before the reload (on the reload's thread)", job->retiredMs));
            Busy().EndClose();
        }
        int r = PUSHCORE_ERROR;
        std::string err;
        PushCoreOutputInfo oi = {};
        stage("waiting for other pushcore closes to finish");
        const auto tw = Clock::now();
        const bool closesDone = Busy().WaitNoClose(closesWaitMs);
        const double waitMs = MsSince(tw);
        double reloadMs = 0;
        bool gaveUp = false;
        // given up at a Stop: no rebuild. Abandoned at the timeout with a late slot (job->late): the rebuild still runs, its
        // success is handed over (the live run with a 200 ms bound: the quick graph's close alone took 211 ms)
        {
            std::shared_ptr<Late> late;
            { std::lock_guard<std::mutex> lk(job->lock); gaveUp = job->abandoned; late = job->late; }
            if (gaveUp && late) { std::lock_guard<std::mutex> ll(late->lock); gaveUp = !late->wanted; }
        }
        if (!closesDone) {
            err = std::format("an earlier pushcore close still runs after {:.0f} ms: the reload was not started", waitMs);
        } else if (gaveUp) {
            err = "abandoned before it started: no rebuild";   // a Stop during the closes: straight to the close below
        } else {
            stage("pushcore_reload");
            const auto tr = Clock::now();
            r = api->reload(core);
            if (r == PUSHCORE_OK) r = api->outputInfo(core, &oi);
            else { const char* e = api->lastError ? api->lastError(core) : nullptr; err = e ? e : ""; }
            reloadMs = MsSince(tr);
        }
        bool abandoned = false;
        {
            std::lock_guard<std::mutex> lk(job->lock);
            job->result = r; job->err = err; job->oi = oi; job->closesStuck = !closesDone;
            job->waitMs = waitMs; job->reloadMs = reloadMs;
            job->done = true;
            abandoned = job->abandoned;
        }
        if (abandoned && job->late && r == PUSHCORE_OK && closesDone) {
            // F-T1 follow-up: the filter gave up waiting (20 s) but still wants the reloaded graph: hand it over
            std::lock_guard<std::mutex> ll(job->late->lock);
            if (job->late->wanted) {
                job->late->core = core; job->late->oi = oi; job->late->reloadMs = reloadMs;
                abandoned = false;   // not closed here: the filter adopts it (or ReleaseLate closes it)
                if (log) log(std::format("settings reload: the abandoned reload succeeded after {:.0f} ms; its graph is handed to the filter", reloadMs));
            }
        }
        job->cv.notify_all();
        if (abandoned) {
            // the filter gave up on this reload (stop, timeout): the instance is this thread's to close
            const auto t = Clock::now();
            Busy().BeginClose();
            Busy().Enter("closing the abandoned reload's instance (pushcore_close)");
            close(api, core);
            Busy().EndClose();
            if (log) log(std::format("settings reload: the abandoned reload returned {} after {:.0f} ms; its instance closed in {:.0f} ms (on its own thread)", r, reloadMs, MsSince(t)));
        }
        Busy().Leave();
        Busy().EndReload();
    });
    return job;
}

enum class Outcome { Done, Stopped, TimedOut };

// Waits for the job, calling tick() every few ms (flush acknowledgements). quit() true: a grace of quitGraceMs, then
// the job is abandoned (Stopped). timeoutMs over: abandoned (TimedOut). Done: the caller owns the instance again.
// beforeAbandon runs under the job's lock while the job still runs (its instances are alive): what it is doing, for the log.
inline Outcome Wait(Job& job, const std::function<bool()>& quit, const std::function<void()>& tick, double timeoutMs, double quitGraceMs,
                    const std::function<void(Outcome)>& beforeAbandon = {})
{
    const auto t0 = Clock::now();
    Clock::time_point quitAt{};
    bool quitting = false;
    std::unique_lock<std::mutex> lk(job.lock);
    for (;;) {
        if (job.done) return Outcome::Done;
        job.cv.wait_for(lk, std::chrono::milliseconds(5), [&] { return job.done; });
        if (job.done) return Outcome::Done;
        lk.unlock();
        if (tick) tick();
        const bool q = quit && quit();
        lk.lock();
        if (job.done) return Outcome::Done;
        if (q && !quitting) { quitting = true; quitAt = Clock::now(); }
        if (quitting && MsSince(quitAt) >= quitGraceMs) { if (beforeAbandon) beforeAbandon(Outcome::Stopped); job.abandoned = true; return Outcome::Stopped; }
        if (MsSince(t0) >= timeoutMs) { if (beforeAbandon) beforeAbandon(Outcome::TimedOut); job.abandoned = true; return Outcome::TimedOut; }
    }
}

// Output owed this long -> source frames. Measured: SWAP-2 GapHist healthy max gap 1516 ms (n=1372, p99.9 719 ms); held
// at 2000 until seek / start / pause samples exist, never below the healthy max.
inline constexpr double kOwedOutputMs = 2000;
struct Limits {
    double timeoutMs = 20000;      // the ONE bound: a reload (closes, then the rebuild), a swap's open, each dead-engine step
    double quitGraceMs = 1000;     // Stop: how long a nearly finished reload may still take
    double closesWaitMs = 15000;   // how long the reload waits for earlier closes before it gives up
    double noOutputMs = kOwedOutputMs;
};

// Output health: the never-freeze guarantee as ONE pure verdict, evaluated by the copier only. Every input timestamp has
// one writer and is never cleared; "owed" is derived by comparing them (no event-latched flag). All ms on one clock,
// -1 = never. A held frame that arrived before the last output counts from that output; `held` never moves the clock.
struct HealthIn {
    double now = 0;
    double lastOut = -1;           // copier: the last FRESH output (a stale trickle below the shown mark does not count)
    double firstInAfterOut = -1;   // Receive: the first source frame that arrived (or still waited) after lastOut
    bool held = false;             // Receive: a frame waits in back-pressure now
    double lastExcluded = -1;      // copier: the end of the last pause / seek / start / reload
    bool excluded = false;         // copier: paused, flushing, reloading, faulted or not yet active: nothing is owed
    bool openRunning = false;      // a swap's open runs (openStart valid)
    double openStart = -1, lastOpenEnd = -1;
    bool rebuiltForStall = false;  // the one dead-engine rebuild was used (cleared by a later output)
};
enum class OpenStep { Wait, Abandon };                         // Abandon: the swap's open ran timeoutMs
enum class OutStep { Healthy, ShowSource, Rebuild, GiveUp };   // Rebuild: reload the playing instance once; GiveUp: source frames to the end
struct HealthStep { OpenStep open = OpenStep::Wait; OutStep out = OutStep::Healthy; };
inline HealthStep Health(const HealthIn& in, const Limits& lim)
{
    HealthStep s;
    if (in.openRunning && in.now - in.openStart >= lim.timeoutMs) s.open = OpenStep::Abandon;
    const bool arrived = in.firstInAfterOut > in.lastOut;
    if (in.excluded || !(in.held || arrived)) return s;
    const double ref = std::max(arrived ? in.firstInAfterOut : in.lastOut, in.lastExcluded);
    if (in.now - ref < lim.noOutputMs && !in.rebuiltForStall) return s;   // after the rebuild: source frames at once (no 2nd wait)
    s.out = OutStep::ShowSource;   // while an open runs it is the suspect: Rebuild / GiveUp wait; the graph then gets timeoutMs alone
    if (in.openRunning || in.now - std::max(ref, in.lastOpenEnd) < lim.timeoutMs) return s;
    s.out = in.rebuiltForStall ? OutStep::GiveUp : OutStep::Rebuild;
    return s;
}
// The one drop rule for polled outputs (presented without delivery): a new graph's copy of the handover frame and before
// (the old graph delivers its own tail), and any graph's frame at or before the last source frame shown. INT64_MIN = no mark.
inline bool DropOutput(int64_t pts, bool isNewGraph, int64_t handoverUpTo, int64_t shownUpTo)
{
    return (isNewGraph && pts <= handoverUpTo) || pts <= shownUpTo;
}
// An output is FRESH (it moves lastOut) when no source frame was shown or it lies within the back-pressure depth (2 source
// frames) below the shown mark: the graph works, its pair was shown as source; a stale trickle below that does not. During an
// incident (from its first ShowSource) only frames submitted after it count: the in-flight tail (pts <= incidentFrom, the last
// frame submitted then) never ends ShowSource. INT64_MIN = no mark / no incident.
inline bool FreshOutput(int64_t pts, int64_t shownUpTo, int64_t srcFrame, int64_t incidentFrom)
{
    return pts > incidentFrom && (shownUpTo == INT64_MIN || pts >= shownUpTo - 2 * srcFrame);
}
// Receive, on every back-pressure pass: a frame is owed output from here; one still waiting when an output passes it counts
// from that output and stays owed after ShowSource releases it (no "output resumes" without an output). qpc stamps, 0 = never.
inline void StampOwed(std::atomic<int64_t>& firstInAfterOut, int64_t lastOut, int64_t now) { if (firstInAfterOut <= lastOut) firstInAfterOut = now; }
inline const char* OutName(OutStep s)
{
    static const char* k[] = { "output resumes", "the source frames are shown (ShowSource)", "the graph is rebuilt in place", "the rebuilt graph gave no frames either" };
    return k[uint8_t(s)];
}
// The copier's own output-health inputs (one writer: the copier), one Step per pass: the HealthIn it builds, the incident
// start FreshOutput keys on and the one rebuild's mark. lastOut is the raw stamp (0 = never), the other times ms (-1 = never).
struct CopierHealth {
    double lastExcl = -1, lastOpenEnd = -1; bool openWas = false; int64_t rebuiltAt = -1, incidentFrom = INT64_MIN;
    // a fresh output after the rebuild clears its mark; noShowSource (test only) keeps ShowSource out of the verdict
    HealthStep Step(double now, int64_t lastOut, double lastOutMs, double firstInMs, bool held, bool excluded, bool openRunning,
                    double openStartMs, int64_t lastSubmitPts, bool noShowSource)
    {
        if (lastOut != rebuiltAt) rebuiltAt = -1;
        HealthIn in{ now, lastOutMs, firstInMs, held, lastExcl, excluded, openRunning, openRunning ? openStartMs : -1, lastOpenEnd, rebuiltAt >= 0 };
        if (!openRunning && openWas) lastOpenEnd = in.lastOpenEnd = now;
        openWas = openRunning;
        HealthStep v = Health(in, {});
        if (noShowSource && v.out == OutStep::ShowSource) v.out = OutStep::Healthy;
        if (v.out == OutStep::Healthy) incidentFrom = INT64_MIN; else if (incidentFrom == INT64_MIN) incidentFrom = lastSubmitPts;
        if (v.out == OutStep::Rebuild) rebuiltAt = lastOut;
        return v;
    }
    bool Fresh(int64_t pts, int64_t shownUpTo, int64_t srcFrame) const { return FreshOutput(pts, shownUpTo, srcFrame, incidentFrom); }
};
struct Hooks {
    CloseFn close = nullptr;
    LogFn log = nullptr;
    SpawnFn spawn;
    std::function<bool()> quit;            // Stop / quit asked
    std::function<void()> tick;            // while waiting (the copier acknowledges flushes here)
    std::function<bool()> keep;            // under the core lock: may the reloaded instance go back (not faulted/stopped)
    // pushcore's own step for an instance (pushcore_debugPhase), nullptr = the holder of its graph lock; may be empty
    std::function<std::string(PushCore*)> describe;
};
struct Result {
    Outcome how = Outcome::Done;
    bool hadCore = false;
    int r = PUSHCORE_ERROR;
    bool closesStuck = false;
    bool reinstalled = false;              // the instance is back in the slot (r OK or DEVICE_LOST)
    PushCoreOutputInfo oi = {};
    std::string err;
    double retiredMs = 0, waitMs = 0, reloadMs = 0, totalMs = 0;
    std::string stuckAt;                   // abandoned or stuck behind a close: the job's stage and pushcore's steps (logged)
    std::shared_ptr<Late> late;            // TimedOut: where a later successful reload's instance arrives (TakeLate / ReleaseLate)
};

// The whole reload, as the filter's copier runs it: takes the instance out of `slot` (under coreLock), runs the job
// with the lock released, and puts the instance back (under coreLock) when it reloaded or reported a lost device.
// A failed reload's instance is closed on its own thread; a stopped / timed-out one is closed by the job's thread.
// `retired` (already taken out of the filter by the caller) is closed first, on the job's thread.
inline Result Run(const PushCoreApi* api, std::mutex& coreLock, PushCore*& slot, PushCore* retired, const Hooks& h, const Limits& lim)
{
    Result res;
    const auto t0 = Clock::now();
    PushCore* core = nullptr;
    { std::lock_guard<std::mutex> lk(coreLock); core = slot; slot = nullptr; }
    res.hadCore = core != nullptr;
    if (!core) {
        if (retired) CloseDetached(h.spawn, api, retired, h.close, h.log, "the quick graph");
        res.err = "no pushcore instance";
        res.totalMs = MsSince(t0);
        return res;
    }
    auto job = Start(api, core, retired, h.close, h.log, h.spawn, lim.closesWaitMs);
    auto describe = [&](const char* stage) {
        res.stuckAt = std::format("job at: {}", stage);
        if (h.describe) res.stuckAt += std::format("; this instance in pushcore: {}; graph lock: {}", h.describe(core), h.describe(nullptr));
        if (h.log) h.log("settings reload stuck: " + res.stuckAt);
    };
    res.how = Wait(*job, h.quit, h.tick, lim.timeoutMs, lim.quitGraceMs, [&](Outcome o) {   // under job->lock
        describe(job->stage);
        if (o == Outcome::TimedOut) { res.late = std::make_shared<Late>(); job->late = res.late; }
    });
    res.totalMs = MsSince(t0);
    if (res.how != Outcome::Done) return res;   // the job's thread closes the instance
    {
        std::lock_guard<std::mutex> jl(job->lock);
        res.r = job->result; res.oi = job->oi; res.err = job->err; res.closesStuck = job->closesStuck;
        res.retiredMs = job->retiredMs; res.waitMs = job->waitMs; res.reloadMs = job->reloadMs;
    }
    if (res.closesStuck) {   // the instance is idle (never reloaded); the stuck close holds or waits for the graph lock
        res.stuckAt = "job at: waiting for other pushcore closes to finish";
        if (h.describe) res.stuckAt += "; graph lock: " + h.describe(nullptr);
        if (h.log) h.log("settings reload not started: " + res.stuckAt);
    }
    if (!res.closesStuck && (res.r == PUSHCORE_OK || res.r == PUSHCORE_DEVICE_LOST)) {
        std::lock_guard<std::mutex> lk(coreLock);
        if (!slot && (!h.keep || h.keep())) { slot = core; res.reinstalled = true; }
    }
    if (!res.reinstalled) CloseDetached(h.spawn, api, core, h.close, h.log, "pushcore (after the settings reload)");
    return res;
}

// The late instance, if it arrived (the caller then owns it and adopts it); nullptr while the reload still runs, and for
// no slot (Run returns one only at TimedOut: a reload that finished first under load is Done, with no slot)
inline PushCore* TakeLate(const std::shared_ptr<Late>& l, PushCoreOutputInfo* oi, double* reloadMs = nullptr)
{
    if (!l) return nullptr;
    std::lock_guard<std::mutex> lk(l->lock);
    if (!l->wanted || !l->core) return nullptr;
    PushCore* c = l->core; l->core = nullptr; l->wanted = false;
    if (oi) *oi = l->oi;
    if (reloadMs) *reloadMs = l->reloadMs;
    return c;
}
// The filter no longer wants it (stop, close, another fallback, adopted elsewhere): a deposited instance closes on its
// own thread; one that arrives later is closed by the job's thread.
inline void ReleaseLate(const std::shared_ptr<Late>& l, const PushCoreApi* api, const Hooks& h)
{
    if (!l) return;
    PushCore* c = nullptr;
    { std::lock_guard<std::mutex> lk(l->lock); l->wanted = false; c = l->core; l->core = nullptr; }
    if (c) CloseDetached(h.spawn, api, c, h.close, h.log, "pushcore (a late reload not adopted)");
}

}  // namespace pm::reload
