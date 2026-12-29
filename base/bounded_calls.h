// base/bounded_calls.h - an engine whose calls come back, for every host that owns one: each runs on a thread of the engine's own, and who calls waits as long as the film can (the host says
// how long: logic/auto/step/patience.h). A call that is not back by then (a driver that stands) is left to itself, and the engine with it: the caller hears so, at once from then on, and the
// film goes on without it. What that call was lent, and the engine, are let go when it comes back, on its own thread; then the host is told that nothing uses what is its own any more, and
// until then nobody should open this engine again, which would wait for the same thing (EnginesAway). An open is no part of this.
// The end of the program with such a call: program_end.h.
// Test: tests/e2e/mpv_engine_test_module.h "bounded", and a row in each host's own suite
#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#include "clock.h"
#include "program_end.h"

namespace pm {

// the engines of this process, by name, with a call that has not come back
class EnginesAway {
public:
    static bool Is(const std::string& engine) { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); return a.of.count(engine) != 0; }
    static bool Any() { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); return !a.of.empty(); }   // for a module that has one engine
    static std::string Names() { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); std::string s; for (const auto& [name, n] : a.of) s += (s.empty() ? "" : ", ") + name; return s; }
    static void Goes(const std::string& engine) { ProgramEnd::Ask(Names); UnderWay(1); All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); ++a.of[engine]; }
    static void Back(const std::string& engine) { UnderWay(-1); All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); if (--a.of[engine] <= 0) a.of.erase(engine); }
private:
    struct All { std::mutex lock; std::map<std::string, int> of; };
    static All& Now() { static All* a = new All(); return *a; }   // never destroyed: a call may come back after the statics
};

struct BoundedHost {
    // What the host does once when a call has not come back. why: which one, and for how long, in words; ends: it was the engine's own end, so the film is over or has another engine already.
    // Whoever watches the film has to hear of the others, so this has no default: a host that gives no word here does not compile
    class Left {
    public:
        template <class Says, class = std::enable_if_t<std::is_invocable_v<Says&, const std::string&, bool>>> Left(Says says) : m_says(std::move(says)) {}
        void operator()(const std::string& why, bool ends) const { m_says(why, ends); }
    private:
        std::function<void(const std::string&, bool)> m_says;
    };
    std::vector<std::string> engines;    // its name for EnginesAway, and those of the engines it runs itself: a call that stands in one has it too
    std::function<double()> mostMs;      // how long a call may take now; asked before each, on the caller's thread
    std::function<void(double)> tookMs;  // what one took that came back
    Left left;                           // one did not come back: from here on none is asked, and what the engine was lent stays lent
    std::function<void()> back;          // ... and now it did, and the engine is gone. On the engine's thread, whatever has become of the host
    std::shared_ptr<void> lent;          // what of the host's the engine uses: kept as long as the engine is
    bool endTold = true;                 // false: an end that is left is nobody's business (left is not said, the engine may be opened again): it waits for something sound, or an open will find out
};

// Kept: what the calls answer into; the caller reads it only while none runs, so never once one was left
template <class Engine, class Kept> class BoundedCalls {
public:
    using Call = std::function<void(Engine&, Kept&)>;
    // late: the last word to an engine whose call was left and came back, before it ends
    BoundedCalls(std::unique_ptr<Engine> engine, BoundedHost host, Kept first = {}, Call late = {}) : m_host(std::move(host)), m_work(std::make_shared<Work>())
    {
        m_work->engine = std::move(engine); m_work->kept = std::move(first); m_work->late = std::move(late); m_work->names = m_host.engines; m_work->lent = m_host.lent; m_work->came = m_host.back;
        if (EnginesAway::Any()) ProgramEnd::Ask(EnginesAway::Names);   // another's call stands: the libraries this engine brought have their ends behind the one that was asked for then
        m_thread = std::thread(Run, m_work);
    }
    BoundedCalls(const BoundedCalls&) = delete; BoundedCalls& operator=(const BoundedCalls&) = delete;
    ~BoundedCalls()
    {
        Close();
        if (m_away) { m_thread.detach(); return; }
        { const std::lock_guard<std::mutex> lk(m_work->lock); m_work->ends = true; }
        m_work->goes.notify_one(); m_thread.join();
    }
    // its end is a call too, with a time of its own; before: a last word. An engine that throws at its end is gone all the same
    void Close(Call before = {})
    {
        if (m_away || std::exchange(m_closed, true)) return;
        if (!m_host.endTold) m_work->names.clear();   // its thread sleeps
        try { (void)Wait("close", [before = std::move(before)](Work& w) { const std::unique_ptr<Engine> e = std::move(w.engine); if (before) before(*e, w.kept); }, 0, {}); } catch (...) {}
    }
    // false: it has not come back, now or before (Why). asked: so long the call itself is told to wait, ms; its: what of the host's this call alone uses, held until it is back. What the call
    // throws comes out here
    bool Do(const char* what, Call call, uint32_t asked = 0, std::shared_ptr<void> its = {})
    {
        return !m_closed && Wait(what, [call = std::move(call)](Work& w) { call(*w.engine, w.kept); }, asked, std::move(its));
    }
    bool Away() const { return m_away; }
    double AwayMs() const { return m_away ? MonoMs() - m_awayFrom : 0; }   // since it was left
    const std::string& Why() const { return m_why; }
    Kept& Has() { return m_work->kept; }
    const Kept& Has() const { return m_work->kept; }

private:
    // what both threads hold; the one that is left last frees it
    struct Work {
        std::mutex lock; std::condition_variable goes, back;
        std::function<void(Work&)> call; bool runs = false, left = false, ends = false;
        std::vector<std::string> names; std::shared_ptr<void> lent, its; std::function<void()> came; Call late; Kept kept{}; std::unique_ptr<Engine> engine;   // the engine goes first
        std::exception_ptr threw;
    };
    static void Run(const std::shared_ptr<Work> w)
    {
        for (std::unique_lock<std::mutex> lk(w->lock);;) {
            w->goes.wait(lk, [&] { return w->runs || w->ends; });
            if (!w->runs) return;
            const auto call = std::exchange(w->call, nullptr);
            lk.unlock();
            std::exception_ptr threw;
            try { call(*w); } catch (...) { threw = std::current_exception(); }
            lk.lock();
            w->threw = threw; w->runs = false;
            if (!w->left) { w->back.notify_one(); continue; }
            lk.unlock();   // nobody waits any more
            try { if (w->engine && w->late) w->late(*w->engine, w->kept); w->engine.reset(); } catch (...) {}
            w->its.reset();
            if (w->came) w->came();
            for (const std::string& name : w->names) EnginesAway::Back(name);   // last: whoever opens it now finds its pictures free
            return;
        }
    }
    bool Wait(const char* what, std::function<void(Work&)> call, uint32_t asked, std::shared_ptr<void> its)
    {
        constexpr double kLookMs = 50, kSleptTimes = 4;   // a look that took far longer than it was asked for is no time the engine had: the PC slept, or stood itself
        if (m_away) return false;
        const double most = m_host.mostMs() + asked, from = MonoMs(); double waited = 0;
        std::unique_lock<std::mutex> lk(m_work->lock);
        m_work->call = std::move(call); m_work->its = std::move(its); m_work->runs = true; m_work->goes.notify_one();
        while (m_work->runs) {
            const double at = MonoMs();
            m_work->back.wait_for(lk, std::chrono::milliseconds(int(kLookMs)));
            waited += std::min(MonoMs() - at, kLookMs * kSleptTimes);
            if (!m_work->runs || waited <= most) continue;
            m_work->left = m_away = true; m_awayFrom = MonoMs(); for (const std::string& name : m_work->names) EnginesAway::Goes(name);
            m_why = std::string(what) + " has not come back for " + std::to_string(int(MonoMs() - from)) + " ms";
            if (!m_closed || m_host.endTold) m_host.left(m_why, m_closed);
            return false;
        }
        m_work->its.reset();
        if (m_host.tookMs) m_host.tookMs(std::max(0.0, MonoMs() - from - asked));
        if (m_work->threw) std::rethrow_exception(std::exchange(m_work->threw, nullptr));
        return true;
    }
    const BoundedHost m_host; bool m_away = false, m_closed = false; double m_awayFrom = 0; std::string m_why;
    const std::shared_ptr<Work> m_work; std::thread m_thread;
};

}  // namespace pm
