// The status text's worker: whoever shows the box asks for it at every picture (Get: a look under a short lock, never a painting) and has the
// newest one; one thread of its own paints, only while somebody asks and only what changed. Off, or before anybody asked: no thread, no letters,
// no memory for the graphs. Stop ends the thread. The rules are logic/status/status_box.h.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include "../../base/clock.h"
#include "../../logic/status/status_box.h"
#include "osd_letters_pc.h"

namespace pm {

class StatusBox {
public:
    using Picture = std::shared_ptr<const StatusPicture>;
    ~StatusBox() { Stop(); }
    // ---- the route's
    void Look(const Settings& s)   // the settings in play; as often as the route likes
    {
        const std::lock_guard<std::mutex> l(m_lock);
        if (const OsdLook look = OsdLookOf(s); look != m_look || s.osdDetail != m_detail) { m_look = look; m_detail = s.osdDetail; } else return;
        if (m_look.stats && !m_live) { m_live = std::make_unique<OsdGraphLive<>>(); m_feed.store(m_live.get(), std::memory_order_release); }
        m_stats.store(m_look.stats, std::memory_order_relaxed);
        if (!m_look.on) m_now.reset();
        Wake();
    }
    void Paces(const StatusPace& p) { const std::lock_guard<std::mutex> l(m_lock); m_pace = p; }   // before the first Get
    void Cost(std::function<void(double ms)> told) { const std::lock_guard<std::mutex> l(m_lock); m_cost = std::move(told); }   // hears what each painting took on the processor, on the worker's thread
    void Given(std::function<bool(const Picture&)> to) { const std::lock_guard<std::mutex> l(m_lock); m_to = std::move(to); }   // every new box handed over as well (null = gone), on the worker's thread; false = could not be taken: it comes again a little later
    // a picture came out (the deliverer's one thread): when, 100 ns of Mono100ns, the time aimed for between two, a made one or the film's: the graphs
    void Fed(int64_t at, double targetMs, bool made)
    {
        OsdGraphLive<>* const g = m_feed.load(std::memory_order_acquire);
        if (!g) return;
        OsdFrameSample s; s.qpc = s.presentQpc = at; s.targetUs = uint32_t(std::max(0.0, targetMs) * 1000 + 0.5); s.kind = made ? kOsdFrGen : kOsdFrReal;
        g->Feed(s, 1e7, m_stats.load(std::memory_order_relaxed));
    }
    void Seek() { if (OsdGraphLive<>* const g = m_feed.load(std::memory_order_acquire)) g->Reset(); }   // on Fed's thread: the graphs begin again
    // the box for an output of w x h in that ink; null = nothing to show (yet). The same pointer, or a part's same serial = as before
    Picture Get(unsigned w, unsigned h, OsdInk ink)
    {
        const std::lock_guard<std::mutex> l(m_lock);
        if (!m_look.on || !w || !h) return {};
        const double ms = MonoMs(); const bool slept = ms - m_asked > kAskedMs;
        m_asked = ms;
        if (const StatusAsk ask{ w, h, ink }; ask != m_ask) { m_ask = ask; m_now.reset(); Wake(); } else if (slept) Wake();
        if (!m_worker.joinable() && m_say.Any()) m_worker = std::thread([this, run = m_run] { Run(run); });
        return m_now;
    }
    void Brief() { const std::lock_guard<std::mutex> l(m_lock); m_news = 0; Wake(); }   // the box shows as if there were news
    bool On() { const std::lock_guard<std::mutex> l(m_lock); return m_look.on; }
    // ---- live::Showing's
    void New() { const std::lock_guard<std::mutex> l(m_lock); m_news = 0; m_say.New(); m_now.reset(); Wake(); }
    void Told(const live::StatusNow& now, bool news) { const std::lock_guard<std::mutex> l(m_lock); m_say = now; if (news) m_news = 0; if (m_look.on) Wake(); }   // news: Brief starts over
    void Stop()
    {
        std::thread w;
        { const std::lock_guard<std::mutex> l(m_lock); ++m_run; w.swap(m_worker); m_now.reset(); m_shown.reset(); m_owed = false; m_cv.notify_all(); }
        if (w.joinable()) w.join();
    }

private:
    static constexpr double kAskedMs = 2000;   // nobody asked for so long (a pause, a hidden window): the graphs wait
    void Wake() { m_woken = true; m_cv.notify_all(); }
    void Run(const unsigned run)
    {
        std::unique_lock<std::mutex> l(m_lock);
        const auto over = [this, run] { return m_run != run; };
        for (StatusPainter painter(m_pace); !over();) {
            m_woken = false;
            const double ms = MonoMs(); const bool asked = ms - m_asked <= kAskedMs;
            const bool first = !m_news && asked && m_say.Any();
            if (first) m_news = ms;
            const StatusWhen when = m_news ? StatusWhenOf(m_look, m_news, ms) : StatusWhen{};
            double next = when.next; const auto sooner = [&next](double t) { if (t > 0 && (next <= 0 || t < next)) next = t; };
            Picture made;
            if (when.show) {
                const live::StatusNow say = m_say; const StatusAsk ask = m_ask; const OsdLook look = m_look; const OsdDetail detail = m_detail;
                const OsdGraphLive<>* const g = look.stats ? m_live.get() : nullptr; const auto cost = m_cost; const Picture was = m_shown;
                l.unlock();
                const StatusPicture p = painter.Paint(say.Lines(detail, ms), look, ask, OsdLettersHere(), g, int64_t(ms * 1e4), when.light);
                const bool same = was && was->text == p.text && was->graphs == p.graphs;
                if (!same && cost) cost(MonoMs() - ms);
                made = same ? was : p.text ? std::make_shared<const StatusPicture>(p) : nullptr;
                l.lock();
                if (over()) { if (first) m_news = 0; break; }   // painted for nobody: Brief has not begun
                if (ask != m_ask || !m_look.on) { if (first) m_news = 0; continue; }   // asked for another size meanwhile: this one is nobody's
                sooner(say.Next(ms));
                if (g && asked) sooner(ms + m_pace.graphMs);
            }
            m_now = made;
            if (made != m_shown || m_owed) {
                m_shown = made; m_owed = false;
                if (const auto to = m_to) { l.unlock(); const bool took = to(made); l.lock(); m_owed = !took; }
            }
            if (first && m_news) m_news = m_owed ? 0 : MonoMs();   // Brief counts from here: neither a slow painting nor a box not taken takes anything of it
            if (first || (m_owed && (asked || !made))) m_woken = true;   // not taken: again after the pause below, a box as long as somebody asks, its end in any case
            m_cv.wait_for(l, std::chrono::duration<double, std::milli>(kOsdStackThrottleMs), over);   // the shortest a picture of the box stands
            const auto woken = [&] { return m_woken || over(); };
            if (next > 0) m_cv.wait_for(l, std::chrono::duration<double, std::milli>(std::max(0.0, next - MonoMs())), woken); else m_cv.wait(l, woken);
        }
    }
    std::mutex m_lock; std::condition_variable m_cv; std::thread m_worker; unsigned m_run = 0; bool m_woken = false;   // m_run: counted up by Stop, the thread of an older one ends
    StatusPace m_pace; OsdLook m_look; OsdDetail m_detail = OsdDetail::Basic;
    live::StatusNow m_say; double m_news = 0, m_asked = 0; StatusAsk m_ask;   // m_news: since when the box has its news, 0 = not shown yet
    Picture m_now, m_shown; bool m_owed = false;   // what Get answers; what was made last, and whether it is still to be taken
    std::unique_ptr<OsdGraphLive<>> m_live; std::atomic<OsdGraphLive<>*> m_feed{ nullptr }; std::atomic<bool> m_stats{ false };   // made at the first Stats, never taken back while a deliverer may write
    std::function<void(double)> m_cost; std::function<bool(const Picture&)> m_to;
};

}  // namespace pm
