// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode: from one engine to the next while the film plays. An engine takes its time to open, so that happens on a thread of its own
// (base/opening.h). The running engine goes on meanwhile; the new one then gets the same pictures and takes over at the refresh whose picture it holds.
// Captured pictures of another size or depth are nothing the running engine can take: they are shown as they came until their engine is there. Engines are
// closed on a thread as well, once nobody reads their pictures any more.
//   E, a route's engine:  bool (one is there), name, captured (none: the pictures as they came), Frames() (the pictures it holds, by number),
//                         Idle() (nobody reads from it any more), E::Captured(ask), less (it opened, but without a part it had planned: the room for it was not there),
//                         blind (captured alone: its pictures cannot be read here, so it has none to show)
// One owner calls all of it from its loop. Test: tests/unit/capture_test.cpp, module "over"
#pragma once
#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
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

template <class E> class ChangeOver {
public:
    using Open = std::function<E(const Ask&, std::string& why)>;   // on its own thread; no engine: why
    static constexpr double kSettle = 0.5;                         // seconds a size stands still before an engine is opened for it
    static constexpr std::chrono::milliseconds kLook{ 1 };                      // between two looks at an open that is waited for
    // waits: a file has no time to miss. It gets each picture from its engine, and the loop waits for that
    ChangeOver(Open open, bool waits) : m_open(std::move(open)), m_waits(waits) {}
    ~ChangeOver() { End(); }

    E& Runs() { return m_runs; }
    E* Next() { return m_next ? &m_next : nullptr; }   // gets every picture too
    const Ask& Asked() const { return m_ask; }
    void Want(const Ask& a, double at) { if (!(a == m_ask)) { m_ask = a; m_due = at; m_alone = false; } }
    // a picture came: is it one the engines were asked for? Else: another one, and what was captured stands in for it
    void Picture(const Ask& a, double now)
    {
        if (a.Takes(m_ask)) return;
        const bool first = !m_runs;
        if (!m_waits) Put(E::Captured(a));
        Want(a, first || m_waits ? now : now + kSettle);
    }
    // once a round, never waits (but for a file). false: no engine can run here; why: also when the running one goes on
    bool Step(double now, std::string& why)
    {
        Close();
        if (m_due >= 0 && now >= m_due && !m_opening.Busy() && (!m_alone || (m_runs.captured && m_old.empty() && !m_closing.Busy()))) {
            m_due = -1; if (m_waits) m_runs = E{};
            m_opening.Start([open = m_open, ask = m_ask] { Opened o; o.ask = ask; o.engine = open(ask, o.why); return o; });
        }
        auto got = m_opening.Take();
        for (; m_waits && m_opening.Busy(); got = m_opening.Take()) std::this_thread::sleep_for(kLook);
        if (!got) return true;
        if (!(got->ask == m_ask)) { Retire(std::move(got->engine)); return true; }   // something else is asked for by now
        const E& newest = m_next ? m_next : m_runs;
        if (!got->engine) { why = got->why; return newest && (!newest.captured || (m_alone && !newest.blind)); }   // it opened beside the one before and does not alone: the captured pictures go on until something is asked for again
        if (m_runs && !m_runs.captured && (got->engine.name != m_runs.name || (got->engine.less && !m_runs.less)) && !m_alone) {   // another one than runs, or less of it: beside that one there may have been no room. Once more, alone
            Retire(std::move(got->engine)); Put(E::Captured(m_ask)); m_alone = true; m_due = now; return true;
        }
        Put(std::move(got->engine));
        return true;
    }
    // pos: the film's place at this refresh. true: the next engine runs from here
    bool TakesOver(double pos)
    {
        const auto held = m_next ? m_next.Frames() : std::vector<uint64_t>{};
        if (held.empty() ? !(m_next && m_next.blind) : m_runs && double(held.front()) > pos) return false;   // a blind one takes over with nothing: the last picture stays on the screen, and the one before can close
        Retire(std::exchange(m_runs, std::exchange(m_next, E{})));
        return true;
    }
    void End() { m_opening = {}; m_closing = {}; m_old.clear(); m_next = E{}; m_runs = E{}; m_due = -1; }   // before what the engines run on goes
private:
    struct Opened { Ask ask; E engine; std::string why; };
    void Put(E e) { Retire(std::exchange(m_next, std::move(e))); }
    void Retire(E e) { if (e) m_old.push_back(std::make_shared<E>(std::move(e))); }
    void Close()
    {
        (void)m_closing.Take();
        const auto done = m_closing.Busy() ? m_old.end() : std::find_if(m_old.begin(), m_old.end(), [](const auto& e) { return e->Idle(); });
        if (done == m_old.end()) return;
        m_closing.Start([e = std::move(*done)]() mutable { e.reset(); return true; });
        m_old.erase(done);
    }
    Open m_open; bool m_waits = false, m_alone = false; double m_due = -1;
    Ask m_ask; E m_runs, m_next; std::vector<std::shared_ptr<E>> m_old;
    pm::Opening<Opened> m_opening; pm::Opening<bool> m_closing;
};

} // namespace pmc
