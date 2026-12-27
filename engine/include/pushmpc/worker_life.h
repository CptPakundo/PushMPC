#pragma once
// worker_life.h: the life of one worker process that answers a stream's frames in their order: started, judged and ended on a
// thread of its own (Run). Everyone else asks and tells and never waits for the process, for its start, its end or a frame's answer:
// a start took up to 18 s under load, an end takes up to three frame bounds. The clock and the process sit behind WorkerPort
// (ZludaVsrClient.h: the real one; tests/contract/worker_life.cpp: a fake).
//
// A frame past its limit is let go and shown without the worker, and so is every one behind it; the worker is late then and takes none until it
// has answered all it was asked. A frame's limit is the later of its own time (the player's) and the slowest of the worker's recent answers plus
// one picture's interval, counted from when the GPU had the frame's input ready: both measured. Its loss has the frame bound and costs no picture.
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include "pushcore_abi.h"   // PUSHCORE_CAP_*

namespace pmz {

struct WorkerAnswer { uint64_t sequence = 0; int32_t result = 0; float ms = -1; std::string message; };
struct WorkerPort {
    enum class Event { Time, Woken, Answer, Malformed, Ended };
    virtual ~WorkerPort() = default;
    virtual double NowMs() = 0;                           // any thread
    virtual bool Start(std::string& why) = 0;             // made and given its initialisation, which it answers as sequence 0
    virtual Event Wait(double ms, WorkerAnswer& a) = 0;   // the first of: an answer, its end, Wake(), the time gone by (ms < 0: no end)
    virtual void Wake() = 0;                              // any thread
    virtual bool Ask(uint64_t sequence) = 0;              // any thread: evaluate this frame
    virtual void Stop(uint64_t sequence) = 0;             // asks it to end
    virtual void Kill() = 0;                              // any thread
    virtual std::string ExitNote() = 0;                   // " (the worker exited with code N)", or "" while it runs
};

// When frames start going to a worker that answered while the picture plays: at a cut, as every late switch (NrCutHold's baseline: the count
// when it answered, and a counter that went down starts again) or at a reset; at once where nothing counts cuts (no frame generation), else
// nothing would ever bring it in. One Step per frame. A worker that is not ready takes none: a loss has no picture to hold until a cut.
struct TakeOver {
    bool on = false, waits = false;
    uint64_t base = 0;
    bool Step(bool ready, bool reset, bool counted, uint64_t cuts)
    {
        if (!ready) return on = waits = false;
        if (!waits || cuts < base) base = cuts;
        waits = true;
        return on = on || reset || !counted || cuts > base;
    }
};

// What an AMD card shows for the worker's upscaler (gpu_caps.cpp): both go with it, else Auto picks RTX VSR again
inline constexpr uint32_t kWorkerCaps = 1u << PUSHCORE_CAP_RTX_VSR | 1u << PUSHCORE_CAP_ZLUDA_VSR;
// The upscalers a core instance lost, as capability bits: no later graph of it tries them. Step (one per frame): those the running graph lost since it was
// built, said at a cut (TakeOver), for the host's plan to take the next choice (PushCoreStats.srLost)
struct GraphLosses {
    uint32_t bits = 0, built = 0;
    TakeOver said;
    bool Has(uint32_t cap) const { return (bits >> cap & 1u) != 0; }
    void Built() { built = bits; said = {}; }
    uint32_t Step(bool reset, bool counted, uint64_t cuts) { return said.Step(bits != built, reset, counted, cuts) ? bits & ~built : 0u; }
};

class WorkerLife {
public:
    struct Bounds { double startMs = 0, frameMs = 0; };   // until it is ready (the initialisation, its probes); the answer to a frame (its stop and its kill have a frame's)
    // What the GPU does for the frames; none is called after Release
    struct Frames {
        std::function<uint64_t()> begun;                   // the newest frame whose input is ready (Wake when it grows)
        std::function<void(uint64_t)> probe;               // an input nobody drew is ready: a probe's
        std::function<void(uint64_t, uint64_t)> letGo;     // first..last: shown without the worker, and nothing waits for them any more
    };
    // Frames it answers before it is ready, with no picture waiting: the first may build its kernels, the last is the first time it is measured by
    static constexpr uint64_t kProbes = 2;
    static constexpr size_t kRecent = 32;   // the answers it is measured by: as many as the core's hand-off (PushCoreGpu.cpp noteHandout)
    WorkerLife(WorkerPort& port, Bounds bounds, Frames frames) : port_(port), bounds_(bounds), frames_(std::move(frames)) {}

    // ---- any thread, never waiting for the worker
    bool Ready() const { std::lock_guard lk(m_); return TakesLocked(); }                // it answered its probes and is not late: frames can go to it
    bool Late() const { std::lock_guard lk(m_); return late_; }
    bool Lost() const { std::lock_guard lk(m_); return lost_; }                         // it did not start, stopped, hung or refused
    std::string Error() const { std::lock_guard lk(m_); return error_; }
    uint64_t Sent() const { std::lock_guard lk(m_); return sent_; }
    uint64_t Answered() const { std::lock_guard lk(m_); return answered_; }
    double LastMs() const { std::lock_guard lk(m_); return lastMs_; }
    // dueMs: the frame's own time on the port's clock (0: the caller has none); intervalMs: one source picture
    bool Ask(uint64_t n, double dueMs, double intervalMs)
    {
        {
            std::lock_guard lk(m_);
            if (!TakesLocked()) return false;
            SendLocked(n, dueMs); intervalMs_ = intervalMs;
        }
        return Tell(n);
    }
    void Lose(const std::string& why)
    {
        {
            std::lock_guard lk(m_);
            if (lost_) return;
            lost_ = true; error_ = why;
            LetGoLocked();
        }
        port_.Kill(); port_.Wake();
        cv_.notify_all();
    }
    void Release()   // the stream is done with it: its own thread ends it
    {
        {
            std::lock_guard lk(m_);
            quit_ = true;
            LetGoLocked();
            frames_ = {};
        }
        port_.Wake();
        cv_.notify_all();
    }

    // ---- callers that may wait
    bool AwaitReady() { std::unique_lock lk(m_); cv_.wait(lk, [&] { return ready_ || lost_ || gone_; }); return ready_ && !lost_; }
    bool AwaitGone() { std::unique_lock lk(m_); cv_.wait(lk, [&] { return gone_; }); return ended_; }   // false: the kill did not end it in its bound

    // ---- the worker's own thread
    void Run() { while (Step()) {} }
    bool Step()   // false: its life is over
    {
        if (!started_) {
            { std::lock_guard lk(m_); since_ = port_.NowMs(); if (quit_) return FinishLocked(true); }
            std::string why;
            started_ = true;
            if (!port_.Start(why)) { Lose(why); return Finish(true); }
            return true;
        }
        double ms = -1; bool starting = false, over = false;
        {
            std::lock_guard lk(m_);
            starting = !ready_;
            over = quit_ && (starting || !OwesLocked());   // a frame still out is waited for, in its bound
            if (OwesLocked()) ms = (std::max)(0.0, (std::min)(LossAtLocked(), LimitLocked()) - port_.NowMs());
        }
        if (over) return End();
        const std::string unanswered = "the worker did not answer its initialisation";
        WorkerAnswer a;
        switch (port_.Wait(ms, a)) {
        case WorkerPort::Event::Answer: Take(a); break;
        case WorkerPort::Event::Malformed: Lose(starting ? unanswered : "malformed reply"); break;
        case WorkerPort::Event::Ended: Lose((starting ? unanswered : "the worker stopped") + port_.ExitNote()); return Finish(true);
        case WorkerPort::Event::Time:
            if (const uint64_t frame = Overdue()) Lose(starting ? unanswered : std::format("frame {} took longer than {:.0f} ms: the worker was stopped", frame - kProbes, bounds_.frameMs));
            break;
        case WorkerPort::Event::Woken: break;
        }
        return true;
    }

private:
    bool TakesLocked() const { return ready_ && !lost_ && !quit_ && !late_; }
    bool OwesLocked() const { return !lost_ && (!ready_ || answered_ < sent_); }
    void SendLocked(uint64_t n, double dueMs)
    {
        sent_ = n; due_.push_back(dueMs);
        if (ready_) since_ = port_.NowMs();
    }
    bool Tell(uint64_t n)
    {
        if (!port_.Ask(n)) { Lose("the worker pipe is closed" + port_.ExitNote()); return false; }
        port_.Wake();   // its thread judges the frame's time from here
        return true;
    }
    void LetGoLocked() { if (frames_.letGo && answered_ < sent_) frames_.letGo(answered_ + 1, sent_); }
    // the oldest frame out: when the worker could begin with it (its input ready and the frame before it answered; < 0: not yet)
    double TurnLocked()
    {
        if (turn_ < 0 && answered_ < sent_ && frames_.begun && frames_.begun() > answered_) turn_ = port_.NowMs();
        return turn_;
    }
    double LossAtLocked() { return !ready_ ? since_ + bounds_.startMs : (TurnLocked() < 0 ? since_ : turn_) + bounds_.frameMs; }
    double LimitLocked()
    {
        if (!ready_ || late_ || TurnLocked() < 0) return std::numeric_limits<double>::infinity();   // nothing it could be blamed for
        return (std::max)(due_.front(), turn_ + *std::max_element(took_.begin(), took_.end()) + intervalMs_);
    }
    uint64_t Overdue()   // the time went by: past the bound, the frame it is lost with; past the oldest frame's limit it is late
    {
        std::lock_guard lk(m_);
        const double now = port_.NowMs();
        if (!OwesLocked()) return 0;
        if (now >= LossAtLocked()) return answered_ + 1;
        if (now >= LimitLocked()) { late_ = true; LetGoLocked(); }
        return 0;
    }
    void AnsweredLocked(float ms)   // the oldest frame out
    {
        const bool timed = TurnLocked() >= 0 && !late_ && answered_ + 1 >= kProbes;   // a late one's time is not what it takes, the first probe's neither
        if (timed) { took_.push_back(port_.NowMs() - turn_); if (took_.size() > kRecent) took_.pop_front(); }
        ++answered_; due_.pop_front(); turn_ = -1; lastMs_ = ms;
        late_ = late_ && answered_ < sent_;
    }
    void Take(const WorkerAnswer& a)
    {
        std::string why; uint64_t probe = 0;
        {
            std::lock_guard lk(m_);
            if (a.result != 0) why = !ready_ ? "the worker refused: " + a.message : std::format("frame {}: {}", a.sequence - kProbes, a.message);
            else if (a.sequence != (sent_ ? answered_ + 1 : 0)) why = "an answer out of order";
            else {
                if (sent_) AnsweredLocked(a.ms);
                if (late_) LetGoLocked();   // its own signal set the fence back to this answer
                ready_ = answered_ >= kProbes;
                if (!ready_ && !lost_ && frames_.probe) { probe = sent_ + 1; SendLocked(probe, 0); turn_ = port_.NowMs(); frames_.probe(probe); }
            }
        }
        if (!why.empty()) { Lose(why); return; }
        if (probe) Tell(probe);
        cv_.notify_all();
    }
    bool EndsInBound()
    {
        const double until = port_.NowMs() + bounds_.frameMs;
        WorkerAnswer a;
        for (double left = bounds_.frameMs; left > 0; left = until - port_.NowMs())
            if (port_.Wait(left, a) == WorkerPort::Event::Ended) return true;
        return false;
    }
    bool End()   // the one end of its life: asked when it answers, killed otherwise or when it does not go
    {
        bool polite = false; uint64_t last = 0;
        { std::lock_guard lk(m_); polite = ready_ && !lost_; last = sent_ + 1; }
        if (polite) { port_.Stop(last); if (EndsInBound()) return Finish(true); }
        port_.Kill();
        return Finish(EndsInBound());
    }
    bool Finish(bool ended) { std::lock_guard lk(m_); return FinishLocked(ended); }
    bool FinishLocked(bool ended) { gone_ = true; ended_ = ended; cv_.notify_all(); return false; }

    WorkerPort& port_;
    const Bounds bounds_;
    Frames frames_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    bool started_ = false;                                                              // its own thread's
    bool ready_ = false, lost_ = false, quit_ = false, gone_ = false, ended_ = false;   // under m_, as the rest
    uint64_t sent_ = 0, answered_ = 0;
    double since_ = 0, lastMs_ = -1;                                                    // since_: the start's or the last frame's ask
    bool late_ = false;                                                                 // past a frame's limit, not yet through with what it was asked
    double turn_ = -1, intervalMs_ = 0;                                                 // TurnLocked; one source picture
    std::deque<double> due_, took_;                                                     // the frames out, oldest first: their own time; the recent answers' times
    std::string error_;
};

}  // namespace pmz
