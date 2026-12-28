/*
 * grain.c: film grain removal: a picture waits here for the one after it, and goes on without its grain.
 *
 * The engine takes a picture's grain out with the pictures before and after it, so the filter hands each picture over ahead (pm_engine_ahead) and
 * goes on with the one before it: everything behind this file sees the same stream, one picture later. A picture the engine left as it was goes on
 * itself, untouched; a cleaned one is a picture of our own with the same date. A seek drops the picture that waits. VLC does not tell a filter
 * that a file ends, so the pictures that wait then (one, and with this two) are not shown.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

static void GrainLog(void *user, const char *line) { msg_Info((filter_t *)user, "PushMPC: %s", line); }

bool GrainFew(filter_t *f, const struct filter_sys_t *sys) { return !Hw(sys) && !PicsCanWait(f, sys, false); }
pm_engine *GrainEngine(filter_t *f, bool wanted, const pm_engine_cfg *c, char *err, size_t n)
{
    return wanted ? pm_engine_open_grain(c, GrainLog, f, err, n) : pm_engine_open(c, err, n);
}
/* the engine goes: nothing is added to the film and no grain taken out. Where that was asked for, the app hears why as long as the film plays */
void GrainLeft(filter_t *f, struct filter_sys_t *sys, pm_engine *e)
{
    const video_format_t *v = &f->fmt_in.video;
    char lack[PM_LACK_LINE];
    const bool some = pm_engine_lack(e, lack, sizeof(lack));
    pm_engine_close(e);
    if (some) sys->grain.shown = pm_shown_open("", (int)v->i_visible_width, (int)v->i_visible_height, v->i_frame_rate && v->i_frame_rate_base ? (double)v->i_frame_rate / v->i_frame_rate_base : 0.0, 1, lack);
}
void GrainOpen(struct filter_sys_t *sys) { sys->grain.on = Eng(sys) && pm_engine_later(Eng(sys)); }
bool GrainOn(const struct filter_sys_t *sys) { return sys->grain.on; }
void GrainOffCard(filter_t *f, struct filter_sys_t *sys)
{
    if (!Eng(sys) || !pm_engine_off_card(Eng(sys))) return;
    GrainOpen(sys);
    PaceAgain(f, sys, "with grain removal on the processor");
}

/* a picture comes in: with it the engine takes the grain out of the one before. The engine knows the pictures handed over by their order alone, so once one was not
 * (whichever step failed) no later one is until the queue starts anew (GrainTake): each is pushed as it came */
void GrainAhead(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work)
{
    char err[200] = "";
    const picture_t *before = sys->grain.cur;
    if (sys->grain.broken) return;
    WorkerIdle(sys, false);   /* the engine is not shared with the worker */
    pm_engine_ahead_date(Eng(sys), cur->date);
    sys->grain.broken = EngineAhead(sys, work, before && PaceFollows(sys, cur->date - before->date), err, sizeof(err)) != 0;
    if (sys->grain.broken && !sys->grain.failed++) msg_Warn(f, "PushMPC: grain removal: a picture was not taken (%s): the grain stays until the next seek", err);
}
/* the picture that waited takes the place of the one that came in; false: none waited */
bool GrainNext(filter_t *f, struct filter_sys_t *sys, picture_t **cur, picture_t **work)
{
    picture_t *c = sys->grain.cur, *w = sys->grain.work;
    sys->grain.cur = *cur; sys->grain.work = *work;
    if (!c) return false;
    if (pm_engine_cleaned(Eng(sys))) {
        picture_t *o = NewOut(f, sys);
        char err[200] = "no free picture";
        if (o && EngineReal(sys, o, err, sizeof(err)) == 0) {
            picture_CopyProperties(o, c);
            o->p_next = NULL;
            if (w == c) w = o;
            picture_Release(c);
            c = o;
            sys->grain.cleaned++;
        } else {
            if (o) picture_Release(o);
            if (!sys->grain.failed++) msg_Warn(f, "PushMPC: grain removal: a cleaned picture could not be shown (%s)", err);
        }
    }
    *cur = c; *work = w;
    return true;
}
/* nothing is made between two pictures (x1): it goes out alone */
picture_t *GrainAlone(struct filter_sys_t *sys, picture_t *cur, picture_t *work)
{
    pm_engine_ahead_drop(Eng(sys), 0);
    if (work != cur) picture_Release(work);
    cur->p_next = NULL;
    FramesOut(sys, 1);
    return cur;
}
/* the picture that waits, as it came, and the caller's from here (NULL: none) */
picture_t *GrainTake(struct filter_sys_t *sys)
{
    if (!GrainOn(sys)) return NULL;
    picture_t *c = sys->grain.cur, *w = sys->grain.work;
    sys->grain.cur = sys->grain.work = NULL;
    pm_engine_ahead_drop(Eng(sys), 1);
    sys->grain.broken = false;
    if (!c) return NULL;
    if (w != c) picture_Release(w);
    c->p_next = NULL;
    return c;
}
void GrainFlush(struct filter_sys_t *sys)
{
    picture_t *c = GrainTake(sys);
    if (c) picture_Release(c);
}
void GrainClose(filter_t *f, struct filter_sys_t *sys)
{
    pm_shown_close(sys->grain.shown); sys->grain.shown = NULL;
    if (GrainOn(sys)) msg_Info(f, "PushMPC: grain removal: %" PRIu64 " pictures without their grain, %" PRIu64 " failed", sys->grain.cleaned, sys->grain.failed);
}
