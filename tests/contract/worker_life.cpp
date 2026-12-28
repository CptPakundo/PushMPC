// Module "worker_life": engine/include/pushmpc/worker_life.h on a fake clock with a fake worker: whatever the worker does, the player's calls
// (is it ready, this frame, done with it) take no time, and its process is gone within its bounds. One thread: a player's call made while the
// worker's thread waits comes out of the fake's Wait, so a call that waited would show as time on the fake clock.
#include "logic_test.h"
#include "../../engine/include/pushmpc/worker_life.h"

namespace {
using namespace pmz;
constexpr double kNever = 1e12, kFrameMs = 40;
struct Row {
    const char* name;
    double startMs, answerMs;        // the initialisation's answer after; a frame's answer after
    uint64_t lastAnswered;           // the next frame is answered after stallMs (kNever: it and every later one never)
    bool diesThen, stops, killable;  // ends at the first unanswered frame; ends when asked; ends when killed
    double closeAt;
    // wanted: the frame time from which frames go to it (kNever: none), the loss and when, how long after the close its life is over, ended
    double servedFrom; const char* why; double lostAt, overAfter; bool ended;
    double cutAt = -1;               // a counted cut (-1: nothing counts cuts)
    // wanted: when the frames out were let go (late, loss or close; kNever: none), from when frames go to it again
    double stallMs = kNever, leadMs = 0, letGoAt = kNever, againFrom = kNever;   // leadMs: the player's own time for a frame, after it was given (0: it has no clock)
    double cut2At = kNever;
};
constexpr uint64_t kP = WorkerLife::kProbes;
// the frame given at 320 ms is the first unanswered one; its limit is the slowest answer (10) and a picture (40) later, or the player's own time
const Row rows[] = {
    { "slow start", 18000, 10, 9999, false, true, true, 20000, 18040, "", kNever, 0, true },
    { "never starts", kNever, 10, 0, false, true, true, 200000, kNever, "the worker did not answer its initialisation", 180000, -20000, true },
    { "hangs in its first probe", 100, 10, 0, false, true, true, 200000, kNever, "the worker did not answer its initialisation", 180000, -20000, true, -1, kNever, 0, 180000 },
    { "dies with a frame out", 100, 10, kP + 5, true, true, true, 10000, 120, "the worker stopped (code 7)", 320, -9680, true, -1, kNever, 0, 320 },
    { "never answers a frame", 100, 10, kP + 5, false, true, true, 10000, 120, "frame 6 took longer than 3000 ms", 3320, -6680, true, -1, kNever, 0, 370 },
    { "never answers, the player has time", 100, 10, kP + 5, false, true, true, 10000, 120, "frame 6 took longer than 3000 ms", 3320, -6680, true, -1, kNever, 200, 520 },
    { "stalls, nothing counts cuts", 100, 10, kP + 5, false, true, true, 10000, 120, "", kNever, 0, true, -1, 500, 0, 370, 840 },
    { "stalls, then a cut", 100, 10, kP + 5, false, true, true, 10000, 160, "", kNever, 0, true, 160, 500, 0, 410, 2000, 2000 },
    { "hangs at close, a frame out", 100, 10, kP + 5, false, false, true, 340, 120, "frame 6 took longer than 3000 ms", 3320, 2980, true, -1, kNever, 0, 340 },
    { "does not stop at close", 100, 10, 9999, false, false, true, 400, 120, "", kNever, 3000, true },
    { "cannot be ended", 100, 10, 9999, false, false, false, 400, 120, "", kNever, 6000, false },
    { "closed while it starts", 18000, 10, 9999, false, true, true, 5000, kNever, "", kNever, 0, true },
    { "waits for a cut", 100, 10, 9999, false, true, true, 10000, 520, "", kNever, 0, true, 500 },
    { "a cut before its answer", 100, 10, 9999, false, true, true, 10000, kNever, "", kNever, 0, true, 50 },
};

struct World final : WorkerPort {
    explicit World(const Row& r) : row(r), life(*this, { 180000, 3000 }, { [this] { return asked; }, [](uint64_t) {}, [this](uint64_t, uint64_t last) { if (letGoAt == kNever) letGoAt = now; unblocked = letGoTo = last; } }) {}
    const Row& row;
    double now = 0, caller = 0, nextFrame = 0, endAt = kNever, busyUntil = 0;
    double servedFrom = kNever, lostAt = kNever, letGoAt = kNever, againFrom = kNever;
    uint64_t asked = 0, unblocked = 0, letGoTo = 0; bool busy = false, closed = false, back = false;   // unblocked: the done fence, set by every answer too; back: it stood below a frame let go
    std::deque<std::pair<double, uint64_t>> answers;   // when, to which frame: one after the other
    WorkerLife life;
    TakeOver take;

    // the player: a frame every kFrameMs until the close
    void Player()
    {
        const double t0 = now; busy = true;
        if (now >= row.closeAt) { closed = true; life.Release(); }
        else {
            nextFrame += kFrameMs;
            if (take.Step(life.Ready(), now == 0, row.cutAt >= 0, (now >= row.cutAt) + (now >= row.cut2At)) && life.Ask(life.Sent() + 1, row.leadMs > 0 ? now + row.leadMs : 0, kFrameMs))
                if (double& from = letGoAt == kNever ? servedFrom : againFrom; from == kNever) from = t0;
        }
        caller += now - t0; busy = false;
    }
    double NowMs() override { return now; }
    bool Start(std::string&) override { answers.push_back({ now + row.startMs, 0 }); return true; }
    Event Wait(double ms, WorkerAnswer& a) override
    {
        back = back || unblocked < letGoTo;
        const double player = closed || busy ? kNever : (std::min)(nextFrame, row.closeAt), until = ms < 0 ? kNever : now + ms;
        const double answerAt = answers.empty() ? kNever : answers.front().first;
        now = (std::max)(now, (std::min)({ player, until, answerAt, endAt }));
        if (now >= endAt) return Event::Ended;
        if (now >= answerAt) { a.sequence = unblocked = answers.front().second; answers.pop_front(); return Event::Answer; }
        if (now >= player) { Player(); return Event::Woken; }
        return Event::Time;
    }
    void Wake() override {}
    bool Ask(uint64_t n) override
    {
        asked = n;
        if (n == row.lastAnswered + 1 && row.diesThen) endAt = now;
        busyUntil = (std::max)(now, busyUntil) + (n == row.lastAnswered + 1 ? row.stallMs : row.answerMs);
        answers.push_back({ busyUntil, n });
        return true;
    }
    void Stop(uint64_t) override { if (row.stops) endAt = now; }
    void Kill() override { if (life.Lost() && lostAt == kNever) lostAt = now; if (row.killable) endAt = now; answers.clear(); }
    std::string ExitNote() override { return now >= endAt ? " (code 7)" : ""; }
};
}  // namespace

LOGIC_MODULE(worker_life)
{
    for (const Row& r : rows) {
        World w(r);
        int steps = 0;
        while (w.life.Step() && ++steps < 100000) {}
        const double over = w.now - r.closeAt;
        while (!w.closed) { w.now = (std::max)(w.now, (std::min)(w.nextFrame, r.closeAt)); w.Player(); }   // the player goes on without it
        CHECK_MSG(w.caller == 0, "%s: the player's calls waited: caller %.0f ms", r.name, w.caller);
        CHECK_MSG(w.servedFrom == r.servedFrom, "%s: frames go to it from %.0f ms (want %.0f)", r.name, w.servedFrom, r.servedFrom);
        CHECK_MSG(w.lostAt == r.lostAt && w.life.Error().starts_with(r.why) && w.life.Lost() == (*r.why != 0), "%s: lost at %.0f ms (want %.0f): %s", r.name, w.lostAt, r.lostAt, w.life.Error().c_str());
        CHECK_MSG(over == r.overAfter && w.life.AwaitGone() == r.ended, "%s: its life is over %.0f ms after the close (want %.0f)", r.name, over, r.overAfter);
        CHECK_MSG(!w.back, "%s: a late answer sets the fence back below the frames let go, and it is raised again at once", r.name);
        CHECK_MSG(w.letGoAt == r.letGoAt && w.againFrom == r.againFrom && (std::max)(w.unblocked, w.life.Answered()) == w.life.Sent(),
            "%s: the frames out are let go at %.0f ms (want %.0f), frames go to it again from %.0f (want %.0f); %d let go, %d answered, %d sent", r.name, w.letGoAt, r.letGoAt, w.againFrom, r.againFrom, int(w.unblocked), int(w.life.Answered()), int(w.life.Sent()));
    }
}
