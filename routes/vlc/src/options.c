/*
 * options.c: the filter's options. When the plugin was loaded through VLC's plugin bank they are registered config
 * items; when it was brought in by the Snap bootstrap (pm_snap_boot.c) they are not, and the values come from
 * pushmpc.conf (or the defaults).
 *
 * Licence: GPL-3.0-or-later.
 */
#include <stdatomic.h>   /* HudLockMode's once flag (adapter.h has it on Windows only) */
#include "adapter.h"

const char *pm_snap_conf(const char *key);   /* pm_snap_boot.c; NULL when not in snap mode or unset */
int64_t OptInt(vlc_object_t *o, const char *name, int64_t def)
{
    if (config_GetType(name)) return var_InheritInteger(o, name);
    const char *v = pm_snap_conf(name + sizeof(CFG) - 1);
    return v ? strtoll(v, NULL, 10) : def;
}
double OptFloat(vlc_object_t *o, const char *name, double def)
{
    if (config_GetType(name)) return var_InheritFloat(o, name);
    const char *v = pm_snap_conf(name + sizeof(CFG) - 1);
    return v ? strtod(v, NULL) : def;
}
/* HUD Lock (pushmpc-hud-lock): the HudLock row's words through the wire (pm_hud_lock_word: auto / on / off, 0 / 1, any case);
 * an unknown word runs Auto and is named once as a warning (ruling D-R1) */
int HudLockMode(vlc_object_t *o)
{
    char b[16] = "", note[96];
    static atomic_bool told;
    if (config_GetType(CFG "hud-lock")) {
        char *s = var_InheritString(o, CFG "hud-lock");
        if (s) { snprintf(b, sizeof(b), "%s", s); free(s); }
    } else {
        const char *v = pm_snap_conf("hud-lock");
        if (v) snprintf(b, sizeof(b), "%s", v);
    }
    const int m = pm_hud_lock_word(b, note, sizeof(note));
    if (note[0] && !atomic_exchange(&told, true)) msg_Warn(o, "PushMPC: %s", note);
    return m;
}
