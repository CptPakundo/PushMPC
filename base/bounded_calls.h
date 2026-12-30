// base/bounded_calls.h - an engine whose calls come back, for every host that owns one: each runs on a thread of the engine's own, and who calls waits as long as the film can (the host says
// how long: logic/auto/step/patience.h). A call that is not back by then (a driver that stands) is left to itself, and the engine with it: the caller hears so, at once from then on, and the
// film goes on without it. What that call was lent, and the engine, are let go when it comes back, on its own thread; then the host is told that nothing uses what is its own any more, and
// until then nobody should open this engine again, which would wait for the same thing (EnginesAway). An open is no part of this. Whatever call is left, the end as well, is under way until
// it is back, so the library its thread runs in stays loaded (EnginesAway::Goes).
// A call that raises a driver's fault is one that never comes back: the host hears where it was raised, the engine stays as it stands, undone, and nothing of its name is called again in this
// process, neither another film's nor a new one: what it had locked is locked for good.
// The end of the program with such a call: program_end.h. The engine's thread runs at the priority of whoever waits for it (platform/os/runs_as.h).
// Test: tests/e2e/mpv_engine_test_module.h "bounded", and a row in each host's own suite
#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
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
    // what is out, and what that means for whoever opens the engine next. Whichever it is, it is under way until it is back
    enum class Out {
        Call,      // refused: it would wait for the same thing
        End,       // its end: waited for, as long as that is worth it (OnlyEnds), then refused
        TurnEnd,   // its end, and opened at once: that engine's own open waits for its turn
    };
    static bool Is(const std::string& engine) { return Of(engine, [](const What& w) { return w.n[int(Out::Call)] + w.n[int(Out::End)] > 0; }); }   // not to be opened
    // nothing but its end keeps it from being opened, and for less than that
    static bool OnlyEnds(const std::string& engine, double mostMs) { return Of(engine, [&](const What& w) { return !w.n[int(Out::Call)] && w.n[int(Out::End)] && MonoMs() - w.from < mostMs; }); }
    static bool Any() { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); return !a.of.empty(); }   // for a module that has one engine
    static std::string Names() { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); std::string s; for (const auto& [name, w] : a.of) s += (s.empty() ? "" : ", ") + name; return s; }
    static void Goes(const std::string& engine, Out what = Out::Call)
    {
        ProgramEnd::Ask(Names); UnderWay(1);
        All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); What& w = a.of[engine]; ++w.n[int(what)]; if (what == Out::End) w.from = MonoMs();
    }
    static void Back(const std::string& engine, Out what = Out::Call)
    {
        UnderWay(-1); All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); What& w = a.of[engine]; --w.n[int(what)];
        if (std::all_of(std::begin(w.n), std::end(w.n), [](int n) { return n <= 0; })) a.of.erase(engine);
    }
    // it raised a fault: away for good, but for an end whose engine opens at once all the same
    static void Falls(const std::string& engine, Out what)
    {
        Goes(engine, what == Out::TurnEnd ? what : Out::Call); if (what == Out::TurnEnd) return;
        All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); a.fallen.insert(engine);
    }
    static bool Fell(const std::string& engine) { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); return a.fallen.count(engine) != 0; }
private:
    struct What { int n[3] = {}; double from = 0; };   // how many of each Out; from: the last End was left
    struct All { std::mutex lock; std::map<std::string, What> of; std::set<std::string> fallen; };
    static All& Now() { static All* a = new All(); return *a; }   // never destroyed: a call may come back after the statics
    template <class Asks> static bool Of(const std::string& engine, Asks&& asks) { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); const auto w = a.of.find(engine); return w != a.of.end() && asks(w->second); }
};

// Whoever waits for a call has a word at each look while it runs, on the waiting thread: ms, so long it has waited -> false: no longer, whatever the bound says (the player is being closed). It asks
// nothing of the engine. For the thread that makes one, while it lives
class WhileWaiting {
public:
    explicit WhileWaiting(std::function<bool(double)> word) : m_word(std::move(word)), m_before(std::exchange(Now(), this)) {}
    ~WhileWaiting() { Now() = m_before; }
    WhileWaiting(const WhileWaiting&) = delete; WhileWaiting& operator=(const WhileWaiting&) = delete;
    static bool GoesOn(double ms) { return !Now() || Now()->m_word(ms); }
private:
    static WhileWaiting*& Now() { thread_local WhileWaiting* now = nullptr; return now; }
    const std::function<bool(double)> m_word; WhileWaiting* const m_before;
};
template <class Thread> void RunsAs(Thread& worker);         // platform/os/runs_as.h: who owns an engine includes it, or does not link
template <class Call> std::string Caught(Call&& call);      // platform/os/caught.h, the same: "" or the fault it raised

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
    bool endTold = true;                 // false: an end that is left is nobody's business (left is not said, the engine may be opened again): whoever opens it waits for that end in the engine itself. A fault is said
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
        if (m_away || std::exchange(m_closed, true) || OthersFell("close")) return;
        m_work->what = m_host.endTold ? EnginesAway::Out::End : EnginesAway::Out::TurnEnd;   // its thread sleeps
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
        std::function<void(Work&)> call; bool runs = false, left = false, ends = false; EnginesAway::Out what = EnginesAway::Out::Call;   // what: this call, for whoever opens the engine while it is out
        std::vector<std::string> names; std::shared_ptr<void> lent, its; std::function<void()> came; Call late; Kept kept{}; std::unique_ptr<Engine> engine;   // the engine goes first
        std::exception_ptr threw; std::string fell;
    };
    static void Run(const std::shared_ptr<Work> w)
    {
        for (std::unique_lock<std::mutex> lk(w->lock);;) {
            w->goes.wait(lk, [&] { return w->runs || w->ends; });
            if (!w->runs) return;
            const auto call = std::exchange(w->call, nullptr);
            lk.unlock();
            std::exception_ptr threw;
            const std::string fell = Caught([&] { try { call(*w); } catch (...) { threw = std::current_exception(); } });
            lk.lock();
            w->threw = threw; w->runs = false;
            if (!fell.empty()) {
                new std::shared_ptr<Work>(w);   // never let go: the engine and what it was lent
                w->fell = fell; for (const std::string& name : w->names) EnginesAway::Falls(name, w->what);
                w->back.notify_one(); return;
            }
            if (!w->left) { w->back.notify_one(); continue; }
            lk.unlock();   // nobody waits any more
            if (!Caught([&] { try { if (w->engine && w->late) w->late(*w->engine, w->kept); w->engine.reset(); } catch (...) {} }).empty()) {
                new std::shared_ptr<Work>(w); for (const std::string& name : w->names) EnginesAway::Falls(name, w->what);
                return;
            }
            w->its.reset();
            if (w->came) w->came();
            for (const std::string& name : w->names) EnginesAway::Back(name, w->what);   // last: whoever opens it now finds its pictures free
            return;
        }
    }
    bool Leaves(std::string why) { m_away = true; m_awayFrom = MonoMs(); m_why = std::move(why); if (!m_closed || m_host.endTold || !m_work->fell.empty()) m_host.left(m_why, m_closed); return false; }
    // another film's engine of a name of ours raised a fault: this one is asked nothing more either, not even to end
    bool OthersFell(const char* what)
    {
        for (const std::string& name : m_host.engines) if (EnginesAway::Fell(name)) return !Leaves(std::string(what) + " is not asked: " + name + " raised a fault in this process");
        return false;
    }
    bool Wait(const char* what, std::function<void(Work&)> call, uint32_t asked, std::shared_ptr<void> its)
    {
        constexpr double kLookMs = 50, kSleptTimes = 4;   // a look that took far longer than it was asked for is no time the engine had: the PC slept, or stood itself
        if (m_away || OthersFell(what)) return false;
        const double most = m_host.mostMs() + asked, from = MonoMs(); double waited = 0;
        RunsAs(m_thread);
        std::unique_lock<std::mutex> lk(m_work->lock);
        m_work->call = std::move(call); m_work->its = std::move(its); m_work->runs = true; m_work->goes.notify_one();
        while (m_work->runs) {
            const double at = MonoMs();
            m_work->back.wait_for(lk, std::chrono::milliseconds(int(kLookMs)));
            waited += std::min(MonoMs() - at, kLookMs * kSleptTimes);
            if (!m_work->runs) continue;
            lk.unlock(); const bool goesOn = WhileWaiting::GoesOn(waited); lk.lock();   // the call may come back meanwhile
            if (!m_work->runs || (goesOn && waited <= most)) continue;
            m_work->left = true; for (const std::string& name : m_work->names) EnginesAway::Goes(name, m_work->what);
            return Leaves(std::string(what) + " has not come back for " + std::to_string(int(MonoMs() - from)) + " ms");
        }
        if (!m_work->fell.empty()) return Leaves(std::string(what) + " raised " + m_work->fell);
        m_work->its.reset();
        if (m_host.tookMs) m_host.tookMs(std::max(0.0, MonoMs() - from - asked));
        if (m_work->threw) std::rethrow_exception(std::exchange(m_work->threw, nullptr));
        return true;
    }
    const BoundedHost m_host; bool m_away = false, m_closed = false; double m_awayFrom = 0; std::string m_why;
    const std::shared_ptr<Work> m_work; std::thread m_thread;
};

}  // namespace pm
