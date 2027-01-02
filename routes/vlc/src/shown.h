/* shown.h: what plays in this VLC when the module's own engines make the pictures (Vulkan, processor, Apple): told to PushMPC's window and
 * shown as the status text. One per engine; the newest that said something is the one VLC shows. pushcore has its own (pm_pushcore.dll). Where
 * no engine plays (x1) and PushMPC's video output shows the film in HDR, that alone is said. */
#ifndef PUSHMPC_VLC_SHOWN_H
#define PUSHMPC_VLC_SHOWN_H
#include "../../../platform/store/stored_c.h"
#include "../pushcore_bridge/pm_status.h"
#ifdef __cplusplus
#include "../../../platform/os/live_show.h"
namespace pm {
class Shown {
public:
    ~Shown();   // off VLC's picture before it goes
    void Say(const char* engine, int w, int h, double fps, int k);   // the engine at the film's own size, k pictures per picture of the film
    void Stopped(const std::string& why);   // ... and it failed: the film's own pictures go on
    void Left();                            // ... or does not answer
    live::Showing live;
    live::Facts facts;
};
}
extern "C" {
#endif
/* an engine that is not pm_engine (pm_engine has one of its own), or "": none, the film as it is: told once at its open, gone at its close. lack: what the user switched on and does not run
 * (pm_engine_lack's line), "": nothing */
typedef struct pm_shown pm_shown;
pm_shown *pm_shown_open(const char *engine, int w, int h, double fps, int k, const char *lack);
void pm_shown_lacks(pm_shown *s, const char *lack);   /* one more */
void pm_shown_close(pm_shown *s);
/* the user's settings of the status text, as the store's watch has them; with every picture of the film */
void pm_shown_look(const pm_store_watch *w);
/* pm_status.h pm_status_fn */
int pm_shown_status(const pm_status_ask *ask, pm_status_put_fn put, void *user);
void pm_shown_over(void);   /* pushcore says it now, or the film ended: what is said without an engine goes */
#ifdef __cplusplus
}
#endif
#endif
