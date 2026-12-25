// bounded_backend.h - an engine whose calls come back: each runs on a thread of the engine's own, and who calls waits as long as the film can (logic/auto/step/patience.h). A call that
// is not back by then (a driver that stands) is left to itself, and the engine with it: the caller hears PMENG_STUCK, at once from then on, and the film goes on without it. What that call
// holds is freed when it comes back, on its own thread, and the host is told that nothing uses what it lent any more; until then no other open takes this engine, which would wait for the same thing (EnginesAway). An open is no part of this.
// What it cannot give back is what the standing call holds of the player's own: pushcore works on the decoder's D3D11 device under that device's lock (d3d11_backend.cpp Lock), and a
// decoder that needs the lock waits with it, as it did before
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
#include <utility>
#include "../../../base/clock.h"
#include "engine.h"

namespace pme {

// the engines of this process, by name, with a call that has not come back
class EnginesAway {
public:
    static bool Is(const std::string& engine) { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); return a.of.count(engine) != 0; }
    static void Goes(const std::string& engine) { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); ++a.of[engine]; }
    static void Back(const std::string& engine) { All& a = Now(); const std::lock_guard<std::mutex> lk(a.lock); if (--a.of[engine] <= 0) a.of.erase(engine); }
private:
    struct All { std::mutex lock; std::map<std::string, int> of; };
    static All& Now() { static All* a = new All(); return *a; }   // never destroyed: a call may come back after the statics
};

class BoundedBackend final : public Backend {
public:
    struct Host {
        std::string engine;                  // its name (pmeng_output.engine)
        std::function<double()> mostMs;      // how long a call may take now; asked before each, on the caller's thread
        std::function<void(double)> tookMs;  // what one took that came back
        std::function<void()> left;          // one did not come back: from here on none is asked, and what the engine was lent stays lent
        std::function<void()> back;          // ... and now it did, and the engine is gone. On the engine's thread, whatever has become of the host
        std::shared_ptr<void> lent;          // what of the host's the engine uses (content_tap.h): kept as long as the engine is
    };
    BoundedBackend(std::unique_ptr<Backend> engine, Host host) : m_host(std::move(host)), m_route(engine->Route()), m_grain(engine->TakesGrainOut()), m_work(std::make_shared<Work>())
    {
        m_work->starting = engine->Starting(); m_work->engine = std::move(engine); m_work->name = m_host.engine; m_work->lent = m_host.lent; m_work->came = m_host.back;
        m_thread = std::thread(Run, m_work);
    }
    ~BoundedBackend() override
    {
        try { Do("close", [gone = failed](Work& w) { w.engine->failed = gone; w.engine.reset(); return PMENG_OK; }); } catch (...) {}   // an engine that throws at its end is gone all the same
        if (m_away) { m_thread.detach(); return; }
        { const std::lock_guard<std::mutex> lk(m_work->lock); m_work->ends = true; }
        m_work->goes.notify_one(); m_thread.join();
    }
    void OnContent(int cls, bool cg, float conf) override { (void)Do("a word on the picture", [=](Work& w) { w.engine->OnContent(cls, cg, conf); return PMENG_OK; }); }
    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override { return Do("submit", [=](Work& w) { return w.engine->Submit(src, ptsUs, flags); }); }
    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override
    {
        // in short waits, one after the other: a call that hangs is seen after its time alone, not after that and the whole wait it was given
        constexpr uint32_t kOneMs = 100;
        for (uint32_t left = timeoutMs;;) {
            const uint32_t one = std::min(left, kOneMs); const double from = pm::MonoMs();
            const int r = Do("peek", [one, info](Work& w) { w.info = info; return w.engine->Peek(w.info, one); }, one);
            if (r == 0 && !m_away && (left -= one) > 0 && pm::MonoMs() - from >= one / 2.0) continue;   // it waited, and there is time left; one that does not wait has nothing to come
            if (!m_away) info = m_work->info;
            return r;
        }
    }
    int Write(const pmeng_image& dst) override { return Do("write", [=](Work& w) { return w.engine->Write(dst); }); }
    int Skip() override { return Do("skip", [](Work& w) { return w.engine->Skip(); }); }
    uint32_t Pending() override { return m_away ? 0 : m_work->pending; }   // as the last call left it: nothing else changes it
    int Flush() override { return Do("flush", [](Work& w) { return w.engine->Flush(); }); }
    int Finish() override { return Do("finish", [](Work& w) { return w.engine->Finish(); }); }
    std::string Stats() override { return Do("stats", [](Work& w) { w.text = w.engine->Stats(); return PMENG_OK; }) == PMENG_OK ? m_work->text : "no counts"; }
    int Describe(pmeng_output& out) override
    {
        const int r = Do("describe", [out](Work& w) { w.out = out; return w.engine->Describe(w.out); });
        if (!m_away) out = m_work->out;
        return r;
    }
    int Set(const Options& o) override { return Do("set", [o](Work& w) { return w.engine->Set(o); }) == 1; }
    bool Takes(int most) override { return Do("set", [most](Work& w) { return int(w.engine->Takes(most)); }) == 1; }
    void Speed(double times) override { (void)Do("set", [times](Work& w) { w.engine->Speed(times); return PMENG_OK; }); }
    int Route() const override { return m_route; }
    bool TakesGrainOut() const override { return m_grain; }
    bool Starting() override { return !m_away && m_work->starting; }   // as the last call left it
    Watched Film() override { return {}; }   // the module asked the engine itself, before this stood in front of it

private:
    // what both threads hold; the caller reads the answers only while no call runs. The one that is left last frees it
    struct Work {
        std::mutex lock; std::condition_variable goes, back;
        std::function<int(Work&)> call; bool runs = false, left = false, ends = false;
        std::string name; std::shared_ptr<void> lent; std::function<void()> came; std::unique_ptr<Backend> engine;   // the engine goes first
        int r = PMENG_OK; std::exception_ptr threw; std::string err, text; pmeng_out_info info{}; pmeng_output out{}; uint32_t pending = 0; bool starting = false;
    };
    static void Run(const std::shared_ptr<Work> w)
    {
        for (std::unique_lock<std::mutex> lk(w->lock);;) {
            w->goes.wait(lk, [&] { return w->runs || w->ends; });
            if (!w->runs) return;
            const auto call = std::exchange(w->call, nullptr);
            lk.unlock();
            int r = PMENG_ERROR; std::exception_ptr threw;
            try { r = call(*w); if (w->engine) { w->pending = w->engine->Pending(); w->starting = w->engine->Starting(); } } catch (...) { threw = std::current_exception(); }
            if (w->engine) w->err = w->engine->err;
            lk.lock();
            w->r = r; w->threw = threw; w->runs = false;
            if (!w->left) { w->back.notify_one(); continue; }
            lk.unlock();   // nobody waits any more
            try { if (w->engine) w->engine->failed = true; w->engine.reset(); } catch (...) {}
            if (w->came) w->came();
            EnginesAway::Back(w->name);   // last: whoever opens it now finds its pictures free
            return;
        }
    }
    int Do(const char* what, std::function<int(Work&)> call, uint32_t asked = 0)   // asked: so long the call itself is told to wait, ms
    {
        constexpr double kLookMs = 50, kSleptTimes = 4;   // a look that took far longer than it was asked for is no time the engine had: the PC slept, or stood itself
        if (m_away) return PMENG_STUCK;
        const double most = m_host.mostMs() + asked, from = pm::MonoMs(); double waited = 0;
        std::unique_lock<std::mutex> lk(m_work->lock);
        m_work->call = std::move(call); m_work->runs = true; m_work->goes.notify_one();
        while (m_work->runs) {
            const double at = pm::MonoMs();
            m_work->back.wait_for(lk, std::chrono::milliseconds(int(kLookMs)));
            waited += std::min(pm::MonoMs() - at, kLookMs * kSleptTimes);
            if (!m_work->runs || waited <= most) continue;
            m_work->left = m_away = true; EnginesAway::Goes(m_host.engine); if (m_host.left) m_host.left();
            err = std::string(what) + " has not come back for " + std::to_string(int(pm::MonoMs() - from)) + " ms";
            return PMENG_STUCK;
        }
        if (m_host.tookMs) m_host.tookMs(std::max(0.0, pm::MonoMs() - from - asked));
        if (!m_work->err.empty()) err = m_work->err;
        if (m_work->threw) std::rethrow_exception(std::exchange(m_work->threw, nullptr));
        return m_work->r;
    }
    const Host m_host; const int m_route; const bool m_grain; bool m_away = false;
    const std::shared_ptr<Work> m_work; std::thread m_thread;
};

} // namespace pme
