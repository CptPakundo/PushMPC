// shown.h: the engine VLC shows, and its status text. The lock stands between VLC's picture thread, which asks, and the filter's, which closes.
#include <memory>
#include <optional>
#include "shown.h"
#include "../pushcore_bridge/status_give.h"
#include "../../../logic/picture/colour_vision.h"
#include "../../../platform/store/settings_watch.h"   // StoredWatch

static std::mutex s_lock;
static pm::Shown* s_now = nullptr;
static std::unique_ptr<pm::live::Showing> s_alone;   // no engine plays, the video output enlarges the film, shows it in HDR, or lacks what the user asked of it
static std::optional<pm::StoredWatch> s_output;      // what the user asks of PushMPC's video output, while the film is shown without Colour vision assist

namespace pm {
Shown::~Shown() { const std::lock_guard<std::mutex> l(s_lock); if (s_now == this) s_now = nullptr; }
void Shown::Say(const char* engine, int w, int h, double fps, int k)
{
    live.Say(facts = live::EngineFacts(engine, unsigned(w), unsigned(h), unsigned(w), unsigned(h), fps, k));
    const std::lock_guard<std::mutex> l(s_lock); s_now = this;
}
void Shown::Stopped(const std::string& why) { facts.off = L"the engine stopped (" + stored::Wide(why) + L")"; live.Say(facts); }
void Shown::Left() { facts.off = live::kLeft; live.Say(facts); }
}

struct pm_shown { pm::Shown s; };
extern "C" pm_shown* pm_shown_open(const char* engine, int w, int h, double fps, int k, const char* lack)
{
    auto* const s = new pm_shown; if (*lack) s->s.live.Lacks(pm::live::ReadLack(lack)); s->s.Say(engine, w, h, fps, k); return s;
}
extern "C" void pm_shown_lacks(pm_shown* s, const char* lack) { s->s.live.Lacks(pm::live::ReadLack(lack)); }
extern "C" void pm_shown_close(pm_shown* s) { delete s; }
extern "C" void pm_shown_look(const pm_store_watch* w)
{
    const std::lock_guard<std::mutex> l(s_lock);
    if (pm::live::Showing* const s = s_now ? &s_now->live : s_alone.get(); s && w) s->box.Look(pm_store_watch_last(w));
}
static bool EyesAsked(const pm_status_ask& ask)   // ... and it is asked for
{
    if (ask.output != PM_STATUS_OUTPUT_ANOTHER && ask.output != PM_STATUS_OUTPUT_BLIND) { s_output.reset(); return false; }
    if (!s_output) s_output.emplace(pm::kRouteVlcGl); else s_output->Changed();
    return pm::vision::Asked(s_output->Last()).On();
}
extern "C" int pm_shown_status(const pm_status_ask* ask, pm_status_put_fn put, void* user)
{
    const std::lock_guard<std::mutex> l(s_lock);
    const bool eyes = EyesAsked(*ask); const auto give = [&](pm::live::Showing& live) { const int n = pm::GiveStatus(live, *ask, put, user); live.Eyes(eyes); return n; };
    if (s_now) { s_alone.reset(); return give(s_now->live); }
    if (!ask->hdr && !ask->scaler && !eyes) { s_alone.reset(); return -1; }
    if (!s_alone) { s_alone = std::make_unique<pm::live::Showing>(); pm::TellOutput(*s_alone, *ask); s_alone->Eyes(eyes); s_alone->Say({}); }   // the output first: what it does is no news of a film that just began
    return give(*s_alone);
}
extern "C" void pm_shown_over(void) { const std::lock_guard<std::mutex> l(s_lock); s_alone.reset(); s_output.reset(); }
