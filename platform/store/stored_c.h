/* The stored settings for hosts written in C (VLC's filter): the one C seam onto this system's store (system_store.h).
 * pm_store_enabled: the stored Enable of the player route with that schema id (settings.json routes[].id), read once per call:
 * 1 = on, 0 = PushMPC is off (the host then opens nothing of ours and passes the video through).
 * pm_store_tell: the stored settings that route does not take, as one line for the host's log (no line: all taken), once per open.
 * pm_store_watch: asked with every picture, 1 once per change of a setting that route takes (settings_watch.h StoredWatch). */
#ifndef PM_STORED_C_H
#define PM_STORED_C_H
#ifdef __cplusplus
extern "C" {
#endif
int pm_store_enabled(const char *route);
void pm_store_tell(const char *route, void (*log)(void *ctx, const char *line), void *ctx);
typedef struct pm_store_watch pm_store_watch;
pm_store_watch *pm_store_watch_open(const char *route);
int pm_store_watch_changed(pm_store_watch *w);
void pm_store_watch_close(pm_store_watch *w);
#ifdef __cplusplus
}
namespace pm { struct Settings; }
const pm::Settings& pm_store_watch_last(const pm_store_watch *w);   /* as the last look found them */
#endif
#endif
