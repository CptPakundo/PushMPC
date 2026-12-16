/* The stored settings for hosts written in C (VLC's filter): the one C seam onto this system's store (system_store.h).
 * pm_store_enabled: the stored Enable of the player route with that schema id (settings.json routes[].id), read once per call:
 * 1 = on, 0 = PushMPC is off (the host then opens nothing of ours and passes the video through). */
#ifndef PM_STORED_C_H
#define PM_STORED_C_H
#ifdef __cplusplus
extern "C" {
#endif
int pm_store_enabled(const char *route);
#ifdef __cplusplus
}
#endif
#endif
