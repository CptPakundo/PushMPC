/*
 * options.c: the filter's options. When the plugin was loaded through VLC's plugin bank they are registered config
 * items; when it was brought in by the Snap bootstrap (pm_snap_boot.c) they are not, and the values come from
 * pushmpc.conf (or the defaults).
 *
 * Licence: GPL-3.0-or-later.
 */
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
/* HUD Lock (pushmpc-hud-lock: auto / on / off, also 2 / 1 / 0, yes / no): PM_HUD_LOCK_AUTO / _ON / _OFF (pm_engine.h) */
int HudLockMode(vlc_object_t *o)
{
    char b[16] = "";
    if (config_GetType(CFG "hud-lock")) {
        char *s = var_InheritString(o, CFG "hud-lock");
        if (s) { snprintf(b, sizeof(b), "%s", s); free(s); }
    } else {
        const char *v = pm_snap_conf("hud-lock");
        if (v) snprintf(b, sizeof(b), "%s", v);
    }
    for (char *p = b; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
    if (!strcmp(b, "off") || !strcmp(b, "0") || !strcmp(b, "no") || !strcmp(b, "false")) return PM_HUD_LOCK_OFF;
    if (!strcmp(b, "on") || !strcmp(b, "1") || !strcmp(b, "yes") || !strcmp(b, "true")) return PM_HUD_LOCK_ON;
    return PM_HUD_LOCK_AUTO;
}
