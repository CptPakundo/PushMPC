// logic/auto/step/film.h: a late film in a host without the admission windows (Kodi, VapourSynth, VLC, mpv's engine): what gives way, in the preset's own order
// (../ladder.h LadderOrder, the table MPC's ladder walks), and when it comes back (given.h). The ONE rule of those hosts. Late: the pictures fall behind at
// the hand-over (logic/measure KeepingUp) AND the work timed here is over the frame's time; work that fits or was not timed gives nothing up, and the log
// says so. Where nobody knows the work of some pictures (Whole), one measured beside them may be a stall: three have to be there, near each other. Which
// lower count: the host's own plan knows what each costs (HostPlan; count.h GiveWay); without one the measured time guesses. What was given up comes back while the film plays, the last thing
// first: on time with time to spare, and room for it (Room): what it cost before, scaled by what the rest costs now, inside the preset's share. The made pictures come back to the most there
// is room for in one change (CountBack), since each change is seen. All of it also comes back where the film breaks.
// One per stream; the clock is passed in. No lock, log or thread
#pragma once
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "../../measure/account.h"
#include "../cadence.h"
#include "../policy_set.h"
#include "given.h"

namespace pm::step {

inline constexpr std::string_view kAnimeStep = "upscale.anime";   // the type a route with an anime model of Auto's can move
inline constexpr std::string_view kHdrStep = "hdr";                // an ordinary film shown in HDR because Auto said so: no preset names it (LateFilm::Last)
// whether the preset's list, walked down to that code (LateFilm::Code), has given a step of that type up
inline bool GivenUp(const LadderOrder& o, int code, std::string_view type)
{
    for (int k = code > 0 ? LadderDown(o, 0) : 0; k > 0; k = k == code ? 0 : LadderDown(o, k)) if (o.rungs[size_t(LadderAt(o, k)->via)].type == type) return true;
    return false;
}

// The work for one pair of source pictures, where who makes the pictures between them stops once the pair's time is over. wanted, made: how many; searchMs: the work before the first of
// them, makeMs: for those that were made; spanMs: the pair's own time (a held drawing lasts for more than one picture); inTime: it was begun before that was over; idleMs: how long
// there was nothing to do before it
struct PairWork { int wanted = 0, made = 0; double searchMs = 0, makeMs = 0, spanMs = 0; bool inTime = true; double idleMs = 0; };

class LateFilm {
public:
    // Auto's plan of this film with at most so many pictures: how many it makes and the share of the preset's budget they take (1: all of it). k 0: no plan. The host makes it
    // with what the pictures cost now (platform/core/core_film.h CatchUp). than: it makes the count that runs with cheaper pictures (-1) or better ones (1) than those that run
    struct HostPlan { int k = 0; double load = 0; int than = 0; };
    static HostPlan NoPlan(int) { return {}; }
    static bool fits(const HostPlan& p) { return p.load <= 1; }   // inside the preset's share, which is the reserve
    enum class Gives : uint8_t { Nothing, Pictures, Step };   // made pictures (Most says how many stay), a picture step (its type: Step)
    // pictures after an open, a step or a seek that say nothing (a cold GPU); a route that holds pictures longer asks for more. The route's
    // model may still load after an update: nothing is judged before its first picture in time, at most this long while it plays. Design choices, not measured
    static constexpr int kWarmUp = 12;
    static constexpr int64_t kFirstPicture = 10 * measure::kSecond;
    // fewer measured ones are kept while the film stays late and judged when the third is there, if they came near each other: a slow PC measures one in ten seconds or more often (three span
    // twenty, and the window they are looked at in), a stall comes more seldom than that. The fifteen seconds between stalls are a choice, not a measurement
    static constexpr int kLeastTimed = 3; static constexpr double kFewMs = 24e3;

    explicit LateFilm(const LadderOrder& o = policy::OrderOf(policy::Default()))
        : m_share(policy::NumberOf(o.policy, policy::Num::Share)), m_back(policy::NumberOf(o.policy, policy::Num::LateBack)),
          m_keeps({ measure::kKeepWindow, policy::NumberOf(o.policy, policy::Num::Late) }), m_spare({ measure::kKeepWindow, m_back })
    {
        for (int k = LadderDown(o, 0); k > 0; k = LadderDown(o, k)) m_down.push_back({ o.rungs[size_t(LadderAt(o, k)->via)].type, k, LadderLevel(o, k) });
    }
    // what the count is paced on: the screen's refresh rate and the film's pictures a second. Not known: only a whole part of the running count is even
    void Shown(double hz, double fps, bool vrr) { m_hz = hz; m_fps = fps; m_vrr = vrr; }
    // a step behind all that the preset names ("": none): it goes where not even the film's own pictures keep up, once, and does not come back: whoever shows this film in HDR would switch the
    // screen there and back
    void Last(std::string_view type) { m_end = type; m_endGone = false; }

    // the made count that still runs of k
    int Most(int k) const { return m_count.most && m_count.most < k ? m_count.most : k; }
    int Cap() const { return m_count.most; }   // the most pictures the film still takes, 0: none were given up
    void Restart(int pictures = kWarmUp, bool waitFirst = false) { m_keeps.restart(); m_spare.restart(); m_now = {}; m_kept.clear(); m_untimed = 0; m_good = false; m_goodMs = -1; m_skip = pictures; m_wait = waitFirst; m_waited = m_last = 0; }
    // The film breaks: the made pictures come back (true) unless they failed just now, or a step the list names behind them is still out and comes first
    bool Break(double nowS, Broke what = Broke::Stand)
    {
        Restart(); ++m_breaks; m_owesMs = 0;
        const double now = nowS * 1e3; const bool anew = what == Broke::Anew; bool behind = false;
        for (Rung& r : m_down) {
            if (anew) { r.bar = {}; r.refusedMs = 0; }
            if (r.given && !r.bar.Holds(now)) { r.due = true; behind = behind || r.level > 0; }
        }
        const bool back = (anew || !behind) && m_count.Back(now, anew);
        if (anew) m_top = 0;
        if (back || anew || (m_cheaper && !m_count.most && !m_count.bar.HoldsAtBreak(now))) m_countOpens = m_countOpens || back || m_cheaper, m_cheaper = false, m_was = {};   // the host plans freely here
        return back;
    }
    uint32_t Breaks() const { return m_breaks; }   // so many so far: at a new one the count may move (count.h Since)

    // so long since the last picture our engine worked, or the host waited for one of ours: a PC that is full, no pause
    void Busy(double ms) { m_busy += int64_t(std::max(0.0, ms) * 1e4); }
    // one picture handed over; media: its time in the film, 100 ns. None for as long as a window, and nobody busy with one: the film stood still, a pause no host here is told of
    void Picture(const pm_pacing& p, int64_t media)
    {
        const int64_t gap = m_last ? p.handoff - m_last : 0, busy = std::min(gap, std::exchange(m_busy, 0)); const bool stood = gap - busy > measure::kKeepWindow;
        if (stood && !m_wait) Break(double(p.handoff) / double(measure::kSecond));
        m_last = p.handoff;
        if (m_wait) {
            m_waited += stood ? busy : gap;   // on the clock: in the film's own time the latest film would wait the longest
            if (p.due && p.ready > p.due && m_waited < kFirstPicture) return;
            m_wait = false; return;
        }
        if (m_skip > 0) { --m_skip; return; }
        m_keeps.note(p, media, busy); m_spare.note(p, media, busy);
    }
    // the work of a whole pair for each frame of it, ms: a pair that was cut short counts as if all of it had been made, or a slow one would always fit. One of which nothing was made
    // came too late. Was it our work before it that took too long, nobody knows what this one costs: -1. That is so from a pair begun in time until one that fits, or until there was
    // nothing to do for as long as that work took too long: a film that waits for us leaves no such time. Else it was asked for too late, and what was timed stands: work that fits
    // speaks against the few that did not
    double Whole(const PairWork& p, double frameMs)
    {
        const double ms = p.searchMs + (p.made ? p.makeMs * p.wanted / p.made : 0), span = p.spanMs > 0 ? p.spanMs : frameMs;
        m_owesMs = std::max(0.0, m_owesMs - p.idleMs); const bool over = ms > span, all = p.made || !p.wanted, known = all || over || m_owesMs <= 0;
        if (over && p.inTime) m_owesMs += std::max(0.0, p.searchMs + p.makeMs - span); else if (all && p.inTime) m_owesMs = 0;
        return known && span > 0 ? ms * frameMs / span : -1;
    }
    // the work timed here for one source frame, against that frame's time; ms < 0: nobody knows it
    void Work(double ms, double frameMs) { if (!Judges() || frameMs <= 0) return; if (ms < 0) { ++m_untimed; return; } ++m_now.timed; m_now.over += ms > frameMs; m_now.sumMs += ms; m_frameMs = frameMs; }
    // a picture the route waited for, as long as it may. One that did not come took longer than that: the wait itself is the time measured, so the
    // preset's share of late pictures decides alone here. What the work cost is not known. waitedMs, frameMs: how long it was waited for, against a source
    // picture's time: a player that asked late, or a slow source, left no time for it, and says nothing of the work here (less than the preset's share of
    // that time: Auto plans that much). Not given: the route waits far longer than that
    void Waited(bool came, double nowS, int64_t media, double waitedMs = 0, double frameMs = 0)
    {
        const int64_t t = int64_t(nowS * 1e7); Busy(waitedMs);
        Picture({ .due = t, .ready = t + !came, .handoff = t }, media);
        m_waits = true;
        if (Judges()) { ++m_now.timed; m_now.missed += !came; m_now.over += !came && waitedMs >= m_share * frameMs; }
    }

    // after each source frame. k: the made pictures Auto may lower here (1: none, or the user's own count); runs(type, code): a picture step of the preset's
    // list that Auto runs here and this route can take back or make cheaper; code: the step's place in the list (Running.ladderUpCap); plan(most): HostPlan. Pictures: Most is
    // lower from here. Step: the route takes it (StepGiven) or cannot (Refused)
    template <class Runs, class Plan = HostPlan (*)(int)> Gives Judge(double nowS, int k, Runs&& runs, Plan&& plan = NoPlan)
    {
        const double now = nowS * 1e3; const int made = Most(k);
        m_level = made <= 1 ? 2 : made == 2 ? 1 : 0; m_top = std::max(m_top, made);
        if (made < std::exchange(m_made, made)) m_count.bar.Gone(now);   // for whatever reason: Auto takes pictures for the anime upscaler too, and what came back did not hold
        measure::Keeps keeps = m_keeps.take(); const measure::Keeps spare = m_spare.take();
        std::erase_if(m_kept, [&](const Work_& w) { return now - w.atMs > kFewMs; }); Work_ all = m_now; for (const Work_& w : m_kept) { all.timed += w.timed; all.over += w.over; all.missed += w.missed; all.sumMs += w.sumMs; }
        if (keeps == measure::Keeps::Unknown && !m_kept.empty() && all.timed >= kLeastTimed) keeps = measure::Keeps::TooSlow;   // as the windows before
        if (keeps == measure::Keeps::Unknown) return Gives::Nothing;
        if (keeps == measure::Keeps::TooSlow && (m_untimed || !m_kept.empty()) && all.timed && all.timed < kLeastTimed) { if (m_now.timed) { m_now.atMs = now; m_kept.push_back(m_now); } m_now = {}; m_untimed = 0; m_goodMs = -1; return Keep("too little of its work measured yet: nothing given up"); }
        if (m_countOpens) { m_countOpens = false; m_count.bar.Came(now); }   // what came back is watched from the first window that counts, not from the request
        for (Rung& r : m_down) if (r.opens && runs(std::string_view(r.type), r.code)) { r.opens = false; r.bar.Came(now); }
        const auto [at_, timed, over, missed, sumMs] = all; const double mean = timed && !m_waits ? sumMs / timed : -1;
        m_now = {}; m_kept.clear(); m_untimed = 0;
        for (Rung& r : m_down) if (r.given && r.was.restMs < 0) r.was.restMs = mean;
        if (m_was.restMs < 0) m_was.restMs = mean;
        m_meanMs = mean;
        m_good = spare == measure::Keeps::InTime && over <= m_back * timed; m_goodMs = !m_good ? -1 : m_goodMs < 0 ? now : m_goodMs;
        for (Rung& r : m_down) if (!r.given) r.bar.Ran(GoodFor(now));   // on time as it runs: with all that is not given up
        if (!m_count.most && !m_cheaper) m_count.bar.Ran(GoodFor(now));
        if (keeps != measure::Keeps::TooSlow) { m_why = nullptr; return Gives::Nothing; }
        m_lastTimed = timed; m_lastOver = over;
        if (over * 2 <= (m_waits ? missed : timed)) return Keep(m_waits ? "but its pictures were asked for too late to be made: nothing given up" : timed ? "its measured work fits the film's time: nothing given up" : "nothing measured here yet: nothing given up");
        const HostPlan p = plan(made);
        m_knew = p.k && !(p.k >= made && fits(p) && p.than >= 0);   // a plan by which what runs fits does not know why the film is late
        for (size_t i = 0; i < m_down.size(); ++i) {
            const Rung& r = m_down[i];
            if (r.level > m_level || now < r.refusedMs || (r.given && MoreOf(i)) || !runs(std::string_view(r.type), r.code)) continue;
            m_step = i; m_stepMs = mean; m_why = nullptr; return Gives::Step;
        }
        if (made > 1 && p.k >= made && fits(p) && p.than < 0 && !m_cheaper) { m_step = kCheaper; m_stepMs = mean; m_why = nullptr; return Gives::Step; }   // the preset would rather have this count
        if (made < 2 && !m_end.empty() && !m_endGone) { m_step = kEnd; m_why = nullptr; return Gives::Step; }
        if (made < 2) return Keep("nothing left to give up");
        const auto even = [&](int t) { return Even(t, made); };
        int to = 0;
        if (p.k && !(p.k >= made && fits(p))) {
            to = 1;
            for (int t = made - 1; t > 1 && to == 1; --t) if (even(t) || t == 2) if (const HostPlan q = plan(t); q.k && fits(q) && (q.k <= 2 || even(q.k))) to = std::min(q.k, t);
        }
        // no plan: what could fit at best: all of the time measured goes with the made pictures. Not measured: half
        if (!to) to = NextCount(made, mean > 0 ? 1 + int((made - 1) * m_share * m_frameMs / mean) : (made + 1) / 2, even);
        m_count.Give(to, now); m_countOpens = false; m_was.Gone(mean, m_knew);
        Restart(); m_why = nullptr; return Gives::Pictures;
    }
    // The made pictures come back while the film plays, and with them the better ones that gave way for them: true; how many: Most. The last thing given up comes back first, so what the list
    // names behind them goes before. k: the count that runs without a limit here; plan as for Judge
    template <class Plan = HostPlan (*)(int)> bool CountBack(double nowS, int k, Plan&& plan = NoPlan)
    {
        const double now = nowS * 1e3; const int made = Most(k);
        if (!(m_count.most || m_cheaper || made < m_top) || !m_count.bar.Open(now, GoodFor(now))) return false;
        for (const Rung& r : m_down) if (r.given && r.level > 0 && !r.bar.Holds(now)) return false;
        const HostPlan p = plan(m_top);
        if (p.k ? !fits(p) || !(p.k > made || (made == m_top && p.than > 0)) : !m_count.most) return false;
        int to = p.k ? std::min(p.k, m_top) : m_top;
        const double all = m_was.Now(m_meanMs), most = m_share * m_frameMs;
        if ((m_count.most || m_cheaper) && !m_count.bar.Stalled(now)) {   // where Auto itself went lower at a break, its plan alone knows
            if (all <= 0 && !m_was.knew) return false;
            const auto room = [&](int t) { return (t == m_top || Even(t, m_top)) && (t == m_top ? all : m_meanMs + (all - m_meanMs) * (t - made) / (m_top - made)) <= most; };   // each made picture takes as much as the next
            while (all > 0 && to > made && !room(to)) --to;
            if (to == made && !(made == m_top && room(to))) return false;
        }
        m_count.Lift(to < m_top ? to : 0, now); m_countOpens = true; m_cheaper = false;
        m_was = to < m_top ? Was{ all, -1, m_was.knew } : Was{};
        Restart(); return true;
    }
    int Top() const { return m_top; }   // the most pictures the film has had
    const std::string& Step() const { static const std::string cheaper = "fg.quality"; return m_step == kEnd ? m_end : m_step == kCheaper ? cheaper : m_down[m_step].type; }   // the type Judge asked for
    bool Cheaper() const { return m_step == kCheaper; }   // ... which was the pictures' quality: the host's plan makes the same count for less
    int Code() const { int c = 0; for (const Rung& r : m_down) if (r.given) c = r.code; return c; }   // how far down the list the film is, for a route that plans under it
    void StepGiven(double nowS)
    {
        if (m_step == kEnd) { m_endGone = true; Restart(); m_why = nullptr; return; }
        const double now = nowS * 1e3;
        if (m_step == kCheaper) { m_cheaper = true; m_count.bar.Gone(now); m_was.Gone(m_stepMs, m_knew); Restart(); m_why = nullptr; return; }
        Rung& r = m_down[m_step];
        if (!r.given) r.was = { m_stepMs, -1, m_knew };   // a cheaper one of the same type after it: its own first one comes back
        r.given = true; r.due = r.opens = false; r.was.restMs = m_was.restMs = -1; r.atMs = now; r.bar.Gone(now);
        Restart(); m_why = nullptr;
    }
    void Refused(double nowS) { if (m_step == kEnd) m_endGone = true; else if (m_step == kCheaper) m_cheaper = true; else m_down[m_step].refusedMs = nowS * 1e3 + kParams.failedUpgradeBarMs; Restart(); }
    // the last picture step given up may run again (its type), "" = not now. fits(code): the host's plan with the list walked down to that code fits, where its cost is not measured here
    std::string_view StepBack(double nowS) { return StepBack(nowS, [](int) { return false; }); }
    template <class Fits> std::string_view StepBack(double nowS, Fits&& fits)
    {
        const double now = nowS * 1e3;
        for (size_t i = m_down.size(); i-- > 0;) {
            Rung& r = m_down[i];
            if (!r.given) continue;
            const bool turn = !m_count.most || (r.level > 0 && m_level >= r.level);   // the list read upward: before the count only what stands behind it
            const double cost = r.was.Now(m_meanMs);
            const auto room = [&] { return r.bar.Stalled(now) || (cost > 0 ? cost <= m_share * m_frameMs : r.was.knew && (r.given = false, fits(Code()))); };
            const bool back = !r.bar.Holds(now) && (r.due || (turn && m_good && now - r.atMs >= kParams.costChangeWaitMs && room())); r.given = true;
            if (!back) return {};
            if (r.was.costMs > 0 && m_was.restMs > 0) m_was.restMs = r.was.costMs;   // the rest, as it was with this in it
            r.given = r.due = false; r.opens = true; Restart();
            return r.type;
        }
        return {};
    }

    // late and nothing given up: why, once for each reason
    const char* Kept() { const char* w = m_why == m_told ? nullptr : m_why; m_told = m_why; return w; }
    double TookMs() const { return m_meanMs; }   // the work for one source picture, as Judge measured it last; < 0: nobody knows
    std::string Counts() const
    {
        const std::string n = std::to_string(m_lastOver) + " of " + std::to_string(m_lastTimed);
        return n + (m_waits ? " pictures did not come in the time this route can wait" : " frames took longer than a frame's time, and the film fell behind");
    }

private:
    // what was given up. costMs: a frame's work while it was too slow with it; restMs: right after it went, < 0: not measured; knew: the host's plan had it that this does not fit
    struct Was {
        double costMs = -1, restMs = 0; bool knew = false;
        double Now(double meanMs) const { return costMs > 0 && restMs > 0 && meanMs > 0 ? costMs * meanMs / restMs : -1; }   // what a frame would take with it, by what the rest takes now
        void Gone(double ms, bool plan) { const double all = Now(ms); *this = { all > 0 ? all : ms, -1, plan }; }                 // once more less: what the first of it takes, by the work of now
    };
    // one picture step of the preset's list, in its order. level: the made pictures it stands behind (step/ladder.h)
    struct Rung { std::string type; int code = 0, level = 0; bool given = false, due = false, opens = false; double atMs = 0, refusedMs = 0; Was was; Bar bar; };
    double GoodFor(double now) const { return m_goodMs < 0 ? -1 : now - m_goodMs; }   // on time with time to spare, for so long without a break
    bool Judges() const { return !m_wait && !m_skip; }
    bool MoreOf(size_t i) const { for (size_t k = i + 1; k < m_down.size(); ++k) if (m_down[k].type == m_down[i].type) return true; return false; }
    bool Even(int t, int made) const { return m_hz > 0 && m_fps > 0 ? m_vrr || CadenceEven(m_hz, m_fps * t) : made % t == 0; }
    Gives Keep(const char* why) { m_why = why; return Gives::Nothing; }
    std::vector<Rung> m_down;
    double m_share, m_back;
    measure::KeepingUp m_keeps, m_spare;   // late by the preset's `late`; on time by its `lateBack`
    FilmCount m_count; bool m_countOpens = false; uint32_t m_breaks = 0;
    Was m_was; int m_top = 0, m_made = 0; bool m_cheaper = false, m_knew = false;   // the made pictures' part: what they took, the most the film had, what it had at the last look, whether cheaper ones run at their count (kCheaper)
    double m_hz = 0, m_fps = 0; bool m_vrr = false;
    struct Work_ { double atMs = 0; int timed = 0, over = 0, missed = 0; double sumMs = 0; } m_now; std::vector<Work_> m_kept;   // m_kept: the windows before with too few, and when they were looked at
    int m_untimed = 0, m_lastTimed = 0, m_lastOver = 0, m_skip = kWarmUp, m_level = 0;
    double m_meanMs = -1, m_goodMs = -1, m_frameMs = 0, m_stepMs = -1; size_t m_step = 0;
    static constexpr size_t kEnd = ~size_t(0), kCheaper = kEnd - 1; std::string m_end; bool m_endGone = false;   // Last
    bool m_wait = false, m_waits = false, m_good = false; double m_owesMs = 0;   // m_owesMs: how far our own work held the film up (Whole)
    int64_t m_waited = 0, m_last = 0, m_busy = 0;
    const char* m_why = nullptr; const char* m_told = nullptr;
};

}  // namespace pm::step
