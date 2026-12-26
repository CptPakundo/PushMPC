/*
 * options.c: the filter's options. When the plugin was loaded through VLC's plugin bank they are registered config
 * items; when it was brought in by the Snap bootstrap (pm_snap_boot.c) they are not, and the values come from
 * pushmpc.conf (or the defaults).
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"
#include <vlc_charset.h>   /* us_strtod: a number with a point in every language */

double pm_display_hz(const char **of);   /* platform/display/display_hz.cpp */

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
    return v ? us_strtod(v, NULL) : def;
}
double DisplayHz(vlc_object_t *o)
{
    const char *of = "your setting";
    double hz = OptFloat(o, CFG "display-hz", 0.0);
    if (hz <= 0) hz = pm_display_hz(&of);
    msg_Dbg(o, "PushMPC: screen: %.3f Hz (%s)", hz, of);
    return hz;
}
/* the video thread the filter works for: the one that takes the command "video-filter", at which it makes its filters again; NULL: there is none here */
vlc_object_t *VideoThread(filter_t *f)
{
    vlc_object_t *o = f->obj.parent;
    while (o && !(var_Type(o, "video-filter") & VLC_VAR_ISCOMMAND)) o = o->obj.parent;
    return o;
}
/* The user changed a setting in PushMPC's window while the film plays: VLC makes its filters again, as its own effects window has it done (the vout's
 * "video-filter" command): this filter plays out, closes and opens with the new setting before a later picture. VLC's own options (vlcrc) are read by
 * VLC at its start only. pushcore's bridge takes the changes itself */
void UserSetLook(filter_t *f, pm_store_watch *w)
{
    if (!pm_store_watch_changed(w)) return;
    vlc_object_t *vout = VideoThread(f);
    msg_Info(f, "PushMPC: a setting changed while the film plays: %s", vout ? "the filters are made again now" : "this VLC cannot make its filters again: from the next video on");
    if (vout) var_TriggerCallback(vout, "video-filter");
}
/* HUD Lock (pushmpc-hud-lock): the HudLock row's words through the wire (pm_hud_lock_word: auto / on / off, 0 / 1, yes / true / no / false, any case);
 * an unknown word runs Auto and is named once as a warning (ruling D-R1; the once is the wire's TellOnce, in pm_hud_lock_word) */
int HudLockMode(vlc_object_t *o)
{
    char b[16] = "", note[96];
    if (config_GetType(CFG "hud-lock")) {
        char *s = VlcText(o, CFG "hud-lock");
        if (s) { snprintf(b, sizeof(b), "%s", s); free(s); }
    } else {
        const char *v = pm_snap_conf("hud-lock");
        if (v) snprintf(b, sizeof(b), "%s", v);
    }
    const int m = pm_hud_lock_word(b, note, sizeof(note));
    if (note[0]) msg_Warn(o, "PushMPC: %s", note);
    return m;
}
