// engines/bounded_engine.h: an engine of ours in a host whose film goes on without it, for every host that owns one: Kodi, VLC, VapourSynth. Its calls come back (base/bounded_calls.h): who calls
// waits as long as the film can (logic/auto/step/patience.h), and from a call that was left on every one answers "no" at once, with the reason. The engine's own open is such a call too, with a
// time of its own (kOpenMs, or what the engine names), so what it opens is made on its thread: the object that is handed over here has opened nothing yet, or is one that a host has opened before.
//   What stays with a call that was left: its (Do), what is given to it afterwards (Keep), and the engine; let go when it is back, on the engine's thread. The library stays loaded from then on.
//   What such a call must not reach any more is the player, which has gone on or is closed: its log, its frames, its interface. A host's engine speaks to it through a Door, which the host
// shuts when a call was left and at the film's end. One that raised a driver's fault leaves it open to whoever comes to shut it.
//   A host keeps its own interface over this one; what the engine says of itself is Kept, as the last call left it, and is not read once one was left.
// Test: tests/contract/calls.cpp "an engine of ours", and a row in each host's own suite, where a call stands as in a driver (testStands)
#pragma once
#include "../base/bounded_calls.h"
#include "../logic/auto/step/patience.h"
#include "../logic/components/stuck.h"
#include "../platform/os/caught.h"
#include "../platform/os/exit_first.h"
#include "../platform/os/runs_as.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pm {

// the engines by name, as everywhere (EnginesAway, pmeng_output.engine, the app's record)
inline constexpr const char *kNvidiaName = "nvidia", *kVulkanName = "portable-vulkan", *kCpuName = "portable-cpu", *kAppleName = "apple", *kMlName = "ml";

// the way from the engine's thread to the player. Shut waits for whoever is in it; the same thread may come through it again
class Door {
public:
    template <class Does> bool Through(Does&& does) { const In in(*this); if (m_shut) return false; does(); return true; }
    void Shut() { const std::lock_guard<std::recursive_mutex> lk(m_lock); m_shut = true; }
    bool IsShut() { const std::lock_guard<std::recursive_mutex> lk(m_lock); return m_shut; }
private:
    struct In {   // a fault runs no destructor: this thread's way out then
        Door& d; const OnFault before;
        explicit In(Door& of) : d(of), before(OnFault::Here()) { d.m_lock.lock(); ++d.m_deep; OnFault::Here() = { [](void* p) { Door& all = *static_cast<Door*>(p); while (all.m_deep) all.Out(); }, &d }; }
        ~In() { OnFault::Here() = before; d.Out(); }
    };
    void Out() { --m_deep; m_lock.unlock(); }
    std::recursive_mutex m_lock; int m_deep = 0; bool m_shut = false;
};

// a test's word: at runs on the engine's thread ahead of each call, with the engine's name and the call's, and may stand there as a driver does; openMs: how long that engine's open may take (0: as always), for a test whose open stands: a sound one keeps its time. Only a test's own
// program or library sets it: what people get has nobody who does, and reads nothing from outside for it
struct TestStands { void (*at)(const char* engine, const char* call) = nullptr; double (*openMs)(const char* engine) = nullptr; };
inline std::atomic<const TestStands*> testStands{ nullptr };

// how long an engine's open may take, on top of a call's time; each engine's host names its own. As for every part (stuck.h: 0.4 to 4 s measured); and one that reads networks off a disk and compiles them:
// three times that, chosen and not measured (a whole graph with such sessions has taken up to 16 s here, patience.h, from a fast disk). NVIDIA's self-test on an RTX 30, up to 120 s, is no part of
// an open: it runs with the probe before it and has its own end (nvl_host.h ProbeGated)
inline constexpr double kOpenMs = double(components::kStuckMs), kModelsOpenMs = 3 * kOpenMs;

template <class Engine, class Kept> class BoundedEngine {
public:
    using Call = typename BoundedCalls<Engine, Kept>::Call;
    // names: its own, then those of the engines it runs. left: a call has not come back (why, in words; ends: it was the engine's own end), on its caller's thread, once
    BoundedEngine(std::vector<std::string> names, double srcFps, BoundedHost::Left left, std::unique_ptr<Engine> engine, Kept first = {}, double mostMs = step::CallTime::kMostMs, Call late = {})
        : m_name(names[0]), m_time(std::make_shared<step::CallTime>(srcFps, mostMs)), m_calls(std::move(engine), Host(std::move(names), m_time, m_opens, std::move(left), m_lent), std::move(first), std::move(late)) {}
    ~BoundedEngine() { m_calls.Close([name = m_name](Engine&, Kept&) { Test(name, "close"); }); }
    // one whose call has not come back is not opened again: it would wait for the same thing; and one that raised a fault never. An END is no picture's call: a sound one takes as long as an open does
    // (measured: 0.2 s and 0.1 on a free PC; 4 to 15 s and 4 to 9 on two cores with twelve busy threads, where a picture took 0.5). It has a picture's time all the same, for nobody needs to wait for
    // it but whoever opens that engine next: here, as long as anybody waits for a call that was left
    static bool Away(const std::string& name, std::string& why)
    {
        constexpr auto kLook = std::chrono::milliseconds(20);
        while (EnginesAway::OnlyEnds(name, step::kGoneMs)) std::this_thread::sleep_for(kLook);
        if (!EnginesAway::Is(name)) return false;
        why = EnginesAway::Fell(name) ? "it raised a fault in this process" : "a call of it has not come back yet"; return true;
    }

    // false: it stands, now or before (err). asked: so long the call itself is told to wait, ms; its: what this call alone reads or writes of the host's
    bool Do(const char* what, std::string& err, Call call, double asked = 0, std::shared_ptr<void> its = {})
    {
        if (testStands.load()) call = [name = m_name, what, call = std::move(call)](Engine& e, Kept& k) { Test(name, what); call(e, k); };
        if (m_calls.Do(what, std::move(call), uint32_t(asked), std::move(its))) return true;
        err = Why(); return false;
    }
    // ms: as long as this one may take, whatever a call may
    bool Open(std::string& err, Call call, double ms = kOpenMs)
    {
        const TestStands* const t = testStands; const double its = t && t->openMs ? t->openMs(m_name.c_str()) : 0; *m_opens = its > 0 ? its : ms;
        const std::shared_ptr<double> over(m_opens.get(), [](double* d) { *d = 0; });
        return Do("open", err, std::move(call));
    }
    void Gave(bool made) { m_time->Gave(made); }   // a picture came of it (patience.h)
    void Keep(std::shared_ptr<void> its) { m_lent->Add(std::move(its)); }   // the call that was left just now has it too
    bool Stands() const { return m_calls.Away(); }
    std::string Why() const { return "it stands (" + m_calls.Why() + ")"; }
    const Kept& Has() const { return m_calls.Has(); }
    Kept& Has() { return m_calls.Has(); }

private:
    struct Lent {
        std::mutex lock; bool back = false; std::vector<std::shared_ptr<void>> its;
        void Add(std::shared_ptr<void> one) { const std::lock_guard<std::mutex> lk(lock); if (!back) its.push_back(std::move(one)); }   // back already: let go here
        void LetGo() { std::vector<std::shared_ptr<void>> gone; const std::lock_guard<std::mutex> lk(lock); back = true; gone.swap(its); }
    };
    static void Test(const std::string& engine, const char* call) { if (const TestStands* const t = testStands; t && t->at) t->at(engine.c_str(), call); }
    static BoundedHost Host(std::vector<std::string> names, const std::shared_ptr<step::CallTime>& time, const std::shared_ptr<double>& opens, BoundedHost::Left left, const std::shared_ptr<Lent>& lent)
    {
        BoundedHost h = step::BoundBy(std::move(names), time, [left = std::move(left)](const std::string& why, bool ends) { StayLoaded("the engine's thread is in this library"); left(why, ends); });
        h.mostMs = [time, opens] { return *opens > 0 ? *opens : time->Most(); };
        h.back = [lent] { lent->LetGo(); };
        return h;
    }
    static const char* Literal(const std::string& name);
    const std::string m_name; const std::shared_ptr<step::CallTime> m_time; const std::shared_ptr<double> m_opens = std::make_shared<double>(0); const std::shared_ptr<Lent> m_lent = std::make_shared<Lent>(); BoundedCalls<Engine, Kept> m_calls;
};

}  // namespace pm
