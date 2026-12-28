// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode: from one engine to the next while the film plays. An engine takes its time to open, so that happens on a thread of its own
// (base/opening.h). The running engine goes on meanwhile; the new one then gets the same pictures and takes over at the refresh whose picture it holds.
// Captured pictures of another size or depth are nothing the running engine can take: they are shown as they came until their engine is there. Engines are
// closed on a thread as well, once nobody reads their pictures any more. While a size settles the engine before it stays open: when its size comes back (a window
// pulled to and fro, full screen and back) it goes on, and nothing is opened.
//   E, a route's engine:  bool (one is there), name, captured (none: the pictures as they came), Frames() (the pictures it holds, by number),
//                         Idle() (nobody reads from it any more; what it is done with goes back to the source), E::Captured(ask), less (it opened, but without a part it had planned: the room for it was not there),
//                         blind (captured alone: its pictures cannot be read here, so it has none to show), Facts(fps, hz, smoother) (what it does, for the status text)
// One owner calls all of it from its loop. Test: tests/unit/capture_test.cpp, module "over"
#pragma once
#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "../../../base/opening.h"
#include "cap_core.h"
#include "cap_engines.h"

namespace pmc {

// what an engine is opened for
struct Ask {
    int w = 0, h = 0, bits = 8; bool pq = false;   // the captured pictures
    int outW = 0, outH = 0; bool hdrOut = false;   // the window
    double hz = 0; int smoother = PM_SMOOTHER_AUTO;
    int settings = 0;                              // how often the user changed a setting
    double fps = 0;                                // the film's rate, where another answer to it needs another engine (GpuPipeline::OtherAt); 0: judged before it was seen
    bool operator==(const Ask&) const = default;
    bool Takes(const Ask& a) const { return w == a.w && h == a.h && bits == a.bits && pq == a.pq; }
};

// the captured pictures as they came, in the place of an engine
inline std::unique_ptr<HostPipeline> CapturedPictures()
{
    struct None final : HostEngine {
        std::string Describe() const override { return "the captured pictures as they came"; }
        bool Push(const I420&, bool, std::string& err) override { err = "no engine"; return false; }
        bool Render(float, I420&, std::string& err) override { err = "no engine"; return false; }
    };
    return std::make_unique<HostPipeline>(std::make_unique<None>());
}

// what the status text and the app say while the captured pictures show: nothing is made, and why ("": an engine is on its way, which is no fault)
inline pm::live::Facts CapturedFacts(const Ask& a, double fps, const std::string& why)
{
    pm::live::Facts f; f.w = unsigned(a.w); f.h = unsigned(a.h); f.fps = fps;
    if (why.empty()) f.engine = "an engine is starting, the video plays as it is"; else f.off = L"the video plays as it is: " + pm::stored::Wide(why);
    return f;
}

template <class E> class ChangeOver {
public:
    using Open = std::function<E(const Ask&, std::string& why)>;   // on its own thread; no engine: why
    static constexpr double kSettle = 0.5;                         // seconds a size stands still before an engine is opened for it
    // declared: how long an open waits for room, seconds from when it is due: for the engines from before to close, and for an open that does not answer (longer than any here takes)
    static constexpr double kRoom = 2, kAnswers = 10;
    static constexpr std::chrono::milliseconds kLook{ 1 };                      // between two looks at an open that is waited for
    // waits: a file has no time to miss. It gets each picture from its engine, and the loop waits for that
    ChangeOver(Open open, bool waits) : m_open(std::move(open)), m_waits(waits) {}
    ~ChangeOver() { (void)End(std::chrono::milliseconds(0)); }   // m_ending goes first and waits

    E& Runs() { return m_runs; }
    E* Next() { return m_next ? &m_next : nullptr; }   // gets every picture too
    const Ask& Asked() const { return m_ask; }
    size_t Busy() const { return size_t(m_opening.Busy()) + m_late.size() + m_closing.size(); }   // how many open or close on threads of their own; Step takes what came of it
    std::string Note() { return std::exchange(m_note, {}); }   // what the log should know; once
    // of the pictures on the screen, whoever makes them; fps: the film's rate, hz: the screen's; smoother: as the pictures are chosen now (Choose)
    pm::live::Facts Says(double fps, double hz, int smoother) const { return m_runs.captured ? CapturedFacts(m_runs.ask, fps, m_no) : m_runs.Facts(fps, hz, smoother); }
    std::optional<std::string> Captured() const { return m_runs.captured ? std::optional(m_no) : std::nullopt; }   // the captured pictures show, and why: when that is another answer, Says is news
    void Want(const Ask& a, double at)   // of the pictures that came last, for another window, screen or setting; other pictures: Picture
    {
        if (a == m_ask) return;
        m_ask = a; m_due = at; m_no.clear();
        if (Answers(m_next, a)) m_due = -1;   // what was asked for in between is over: the one that is about to run, or runs, is the one wanted
        else if (Answers(m_runs, a)) { m_due = -1; Put(E{}); }
    }
    // a picture came: is it one the engines were asked for? Else: another one, and what was captured stands in for it
    void Picture(const Ask& a, double now)
    {
        if (a.Takes(m_ask)) return;
        if (Answers(m_runs, a)) return Want(a, now);
        if (Answers(m_kept, a)) {   // not settled yet, and these are the pictures from before again
            const auto held = m_kept.Frames();
            Put(std::exchange(m_kept, E{})); m_after = held.empty() ? 0 : held.back() + 1;
            m_ask = a; m_due = -1; m_no.clear(); return;
        }
        const bool first = !m_runs;
        if (!m_waits) Put(E::Captured(a));
        Want(a, first || m_waits ? now : now + kSettle);
    }
    // once a round, never waits (but for a file). false: no engine can run here, and none ever did; why: also when the running one goes on.
    // An engine opens beside the one that runs. Where the captured pictures stand in, it waits until nothing else is open, since two may not fit: a wish, read from what is there, and only for
    // so long. An engine somebody still holds, a close or an open that does not come back holds no later one up for good: that one opens beside it
    bool Step(double now, std::string& why)
    {
        Close();
        const bool due = m_due >= 0 && now >= m_due;
        if (due || m_due < 0) Retire(std::exchange(m_kept, E{}));   // the size settled
        const bool clear = !Newest().captured || ((!m_runs || m_runs.captured) && m_old.empty() && m_closing.empty()), tired = due && now >= m_due + kRoom;
        if (due && m_opening.Busy() && now >= m_due + kAnswers) { m_late.push_back(std::move(m_opening)); m_note = "an engine asked for before has not opened yet: the next one opens beside it"; }
        if (due && !m_opening.Busy() && (clear || tired)) {
            if (!clear) m_note = "an engine from before is still open (its pictures are lent, or its driver does not answer): the next one opens beside it";
            m_due = -1; if (m_waits) m_runs = E{};
            m_opening.Start([open = m_open, ask = m_ask, alone = Newest().captured] { Opened o; o.ask = ask; o.alone = alone; o.engine = open(ask, o.why); return o; });
        }
        auto got = m_opening.Take();
        for (; m_waits && m_opening.Busy(); got = m_opening.Take()) std::this_thread::sleep_for(kLook);
        if (!got) return true;
        m_ran = m_ran || bool(got->engine);
        if (!(got->ask == m_ask)) { Retire(std::move(got->engine)); return true; }   // something else is asked for by now
        m_no = got->engine ? std::string() : got->why; m_due = -1;   // it may have been asked for twice, with something else in between
        if (!got->engine) { why = got->why; return m_ran && Newest() && !Newest().blind; }   // what shows goes on until something is asked for again, the captured pictures too where an engine has run before
        if (!got->alone && m_runs && !m_runs.captured && (got->engine.name != m_runs.name || (got->engine.less && !m_runs.less))) {   // another one than runs, or less of it: beside that one there may have been no room. Once more, alone
            Retire(std::move(got->engine)); Put(E::Captured(m_ask)); m_due = now; return true;
        }
        Put(std::move(got->engine));
        return true;
    }
    // pos: the film's place at this refresh. true: the next engine runs from here
    bool TakesOver(double pos)
    {
        auto held = m_next ? m_next.Frames() : std::vector<uint64_t>{};
        std::erase_if(held, [this](uint64_t i) { return i < m_after; });   // one that comes back still holds pictures from before
        if (held.empty() ? !(m_next && m_next.blind) : m_runs && double(held.front()) > pos) return false;   // a blind one takes over with nothing: the last picture stays on the screen, and the one before can close
        E before = std::exchange(m_runs, std::exchange(m_next, E{})); m_after = 0;
        if (m_due >= 0 && m_runs.captured && before && !before.captured) Retire(std::exchange(m_kept, std::move(before))); else Retire(std::move(before));   // it may be wanted again before the size settles
        return true;
    }
    // the program's end, before what the engines run on goes. The one that runs closes first, what the film measured of it is kept then; the others follow, all on a thread of its own, behind
    // `lent`, which lets go of what others still hold of it (the screen).
    // false: after so long one still opens or closes, in its driver, and nothing here can end it; called again it waits on. Nothing else is called after it
    bool End(std::chrono::milliseconds most = std::chrono::hours(24), std::function<void()> lent = {})
    {
        if (!std::exchange(m_ends, true)) m_ending.Start([this, lent = std::move(lent)] { if (lent) lent(); m_due = -1; m_runs = E{}; m_next = E{}; m_kept = E{}; m_old.clear(); m_closing.clear(); m_late.clear(); m_opening = {}; return true; });
        return m_ending.Ends(most);
    }
private:
    struct Opened { Ask ask; E engine; std::string why; bool alone = false; };   // alone: the captured pictures stood in already; what comes is taken
    static bool Answers(const E& e, const Ask& a) { return e && !e.captured && e.ask == a; }
    const E& Newest() const { return m_next ? m_next : m_runs; }
    void Put(E e) { Retire(std::exchange(m_next, std::move(e))); m_after = 0; }
    void Retire(E e) { if (e) m_old.push_back(std::make_shared<E>(std::move(e))); }
    void Close()
    {
        std::erase_if(m_closing, [](auto& c) { return c.Take().has_value(); });
        std::erase_if(m_late, [this](auto& o) { auto got = o.Take(); if (got) Retire(std::move(got->engine)); return got.has_value(); });   // nobody waits for it any more
        if (m_kept) (void)m_kept.Idle();   // what it still had of the source's pictures goes back meanwhile
        std::erase_if(m_old, [this](auto& e) {   // each on its own thread: one that hangs holds up no other
            if (!e->Idle()) return false;
            m_closing.emplace_back().Start([gone = std::move(e)]() mutable { gone.reset(); return true; });
            return true;
        });
    }
    Open m_open; bool m_waits = false, m_ran = false; double m_due = -1; std::string m_no;   // ran: an engine opened here before; no: why the newest open gave none
    Ask m_ask; E m_runs, m_next, m_kept;   // kept: ran until a size came that has not settled; only while the captured pictures show
    uint64_t m_after = 0;   // the next engine's pictures count from this number on
    std::vector<std::shared_ptr<E>> m_old;
    pm::Opening<Opened> m_opening; std::vector<pm::Opening<Opened>> m_late; std::vector<pm::Opening<bool>> m_closing;   // late: opens given up, whose engine closes when it comes
    std::string m_note;
    bool m_ends = false; pm::Opening<bool> m_ending;   // last: its thread works on all of the above
};

} // namespace pmc
