// shown.h: the engine VLC shows, and its status text. The lock stands between VLC's picture thread, which asks, and the filter's, which closes.
#include "shown.h"
#include "../pushcore_bridge/status_give.h"

static std::mutex s_lock;
static pm::Shown* s_now = nullptr;

namespace pm {
Shown::~Shown() { const std::lock_guard<std::mutex> l(s_lock); if (s_now == this) s_now = nullptr; }
void Shown::Say(const char* engine, int w, int h, double fps, int k)
{
    live.Say(facts = live::EngineFacts(engine, unsigned(w), unsigned(h), unsigned(w), unsigned(h), fps, k));
    const std::lock_guard<std::mutex> l(s_lock); s_now = this;
}
void Shown::Stopped(const std::string& why) { facts.off = L"the engine stopped (" + stored::Wide(why) + L")"; live.Say(facts); }
}

struct pm_shown { pm::Shown s; };
extern "C" pm_shown* pm_shown_open(const char* engine, int w, int h, double fps, int k)
{
    auto* const s = new pm_shown; s->s.Say(engine, w, h, fps, k); return s;
}
extern "C" void pm_shown_close(pm_shown* s) { delete s; }
extern "C" void pm_shown_look(const pm_store_watch* w)
{
    const std::lock_guard<std::mutex> l(s_lock);
    if (s_now && w) s_now->live.box.Look(pm_store_watch_last(w));
}
extern "C" int pm_shown_status(const pm_status_ask* ask, pm_status_put_fn put, void* user)
{
    const std::lock_guard<std::mutex> l(s_lock);
    return s_now ? pm::GiveStatus(s_now->live.box, *ask, put, user) : -1;
}
