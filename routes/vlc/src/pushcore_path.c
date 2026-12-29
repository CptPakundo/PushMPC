/*
 * pushcore_path.c: PushMPC's core through pm_pushcore.dll (Windows): opening it, its jobs, the measured class to its Auto,
 * and its lag mode.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "../../../base/env.h"   /* the one environment reader */
#include "adapter.h"
#ifdef _WIN32
#include "../pushcore_bridge/pm_enlarged.h"   /* did a picture come enlarged too? */
#endif

#define PC_ABI_UPDATE 3          /* the bridge's ABI with pm_pc_update and the measured class */
#define PC_POLL_MS 5             /* one wait for pushcore */
#define PC_WAIT_MIN 40000        /* us: the wait for the oldest picture of the lag mode, 2.5 source frames within these */
#define PC_WAIT_MAX 250000
#define PC_WAIT_HALVES 5          /* half source frames */
#define PC_STILL_QUARTERS 7       /* quarters of a source frame: one source frame and the picture made in the middle behind it */
/* H.273 code points */
#define CP_BT2020 9
#define CP_BT601 6
#define CP_HLG 18
#define SD_HEIGHT 600            /* below 1024 x this an untagged picture counts as BT.601 */

bool PcOn(const struct filter_sys_t *sys) { return sys->pc.pc != NULL; }
bool PcZeroCopy(const struct filter_sys_t *sys) { return sys->pc.zc; }
bool PcMeasures(const struct filter_sys_t *sys) { return sys->pc.zc && sys->pc.cfg.measure && pmx_abi() >= PC_ABI_UPDATE; }
bool PcLagging(const struct filter_sys_t *sys) { return sys->pc.lag; }
void PcFlush(struct filter_sys_t *sys) { if (sys->pc.pc) pmx_flush(sys->pc.pc); }
void PcLook(struct filter_sys_t *sys, double ms) { if (sys->pc.pc) pmx_work(sys->pc.pc, PM_PC_WORK_LOOK, ms); }

/* pushcore hands out generated frames by pts: route each into the job's picture with that time, in display order */
typedef struct { struct filter_sys_t *sys; pm_job *j; bool filled[16]; pm_pc_out dst; pm_pc_tex tex; } pc_route;
static int RouteIndex(pc_route *r, int64_t pts100ns)
{
    pm_job *j = r->j;
    for (int i = 0; i < j->n; i++) {
        const int64_t want = (int64_t)j->outs[i]->date * 10;
        const int64_t tol = j->n > 0 ? ((int64_t)(j->outs[0]->date - j->real->date) * 10) / 2 : 0;
        if (!r->filled[i] && (want - pts100ns <= tol && pts100ns - want <= tol)) return i;
    }
    return -1;
}
static const pm_pc_out *RouteDest(void *user, int64_t pts100ns)
{
    pc_route *r = user;
    const int i = RouteIndex(r, pts100ns);
    if (i < 0) {
        if (!r->sys->pc.unrouted++) { r->sys->pc.miss_pts = pts100ns; r->sys->pc.miss_want = r->j->n ? (int64_t)r->j->outs[0]->date * 10 : 0; }
        return NULL;
    }
    r->sys->pc.routed++;
    pm_yuv_out o;
    PlanesOut(JobDst(r->j, i), WorkFormat(r->sys), WorkBps(r->sys), &o);
    for (int p = 0; p < PM_PLANES; p++) { r->dst.data[p] = o.data[p]; r->dst.stride[p] = o.stride[p]; }
    return &r->dst;
}
static void RouteDone(void *user, int64_t pts100ns)
{
    pc_route *r = user;
    const int i = RouteIndex(r, pts100ns);
    if (i < 0) return;
    r->filled[i] = true;
    JobUpload(r->sys, r->j, i);
    int run = 0;
    while (run < r->j->n && r->filled[run]) run++;
    JobDone(r->j, run);
}

/* the job's wait is over: which of its pictures came by the last one's date, for the late film (pm_pc_came). A job cut short (a seek) says nothing */
static void RouteTell(const pc_route *r, mtime_t pushed)
{
    if (!r->sys->watched || JobStopped(r->j, false)) return;
    const double waited = (double)(mdate() - pushed) / 1000.0;
    for (int i = 0; i < r->j->n; i++) pmx_came(r->sys->pc.pc, (int64_t)r->j->outs[i]->date * 10, r->filled[i], waited);
}

#ifdef _WIN32
/* zero copy: generated frames go straight into the job's pictures (textures of VLC's D3D11 pool) */
static const pm_pc_tex *RouteDestTex(void *user, int64_t pts100ns)
{
    pc_route *r = user;
    const int i = RouteIndex(r, pts100ns);
    if (i < 0) {
        if (!r->sys->pc.unrouted++) { r->sys->pc.miss_pts = pts100ns; r->sys->pc.miss_want = r->j->n ? (int64_t)r->j->outs[0]->date * 10 : 0; }
        return NULL;
    }
    pm_d3d11_picsys *ps = PicSys(r->j->outs[i]);
    if (!ps || !ps->texture[0]) return NULL;
    r->sys->pc.routed++;
    r->tex.texture = ps->texture[0];
    r->tex.slice = ps->slice_index;
    return &r->tex;
}

#endif

/* a picture to pushcore. Where it is busy, what it has finished is fetched with the caller's own poll until the picture's time is over (pm_pc_push_on) */
typedef int (*pc_poll_fn)(void *user, uint32_t ms, char *err, size_t n);
typedef struct { struct filter_sys_t *sys; pm_pc_planes planes; void *texture; unsigned slice; int64_t pts100ns; int disc; mtime_t until; pc_poll_fn fetch; void *user; char err[200]; } pc_turn;
static int TurnPush(void *user)
{
    pc_turn *t = user;
#ifdef _WIN32
    if (t->sys->pc.zc) return pmx_push_d3d11(t->sys->pc.pc, t->texture, t->slice, t->pts100ns, t->disc, t->err, sizeof(t->err));
#endif
    return pmx_push(t->sys->pc.pc, &t->planes, t->pts100ns, t->disc, t->err, sizeof(t->err));
}
static int TurnFetch(void *user)
{
    pc_turn *t = user;
    return t->fetch(t->user, PC_POLL_MS, t->err, sizeof(t->err)) < 0 || mdate() > t->until ? -1 : 0;
}
static bool PcPush(struct filter_sys_t *sys, picture_t *pic, mtime_t date, bool contiguous, mtime_t until, pc_poll_fn fetch, void *user)
{
    pc_turn t = { .sys = sys, .pts100ns = (int64_t)date * 10, .disc = !contiguous, .until = until, .fetch = fetch, .user = user, .err = "a picture without a D3D11 texture" };
    bool has = true;
#ifdef _WIN32
    if (sys->pc.zc) {
        const pm_d3d11_picsys *in = PicSys(pic);
        has = in && in->texture[0];
        if (has) { t.texture = in->texture[0]; t.slice = in->slice_index; }
    } else
#endif
    {
        pm_yuv src;
        PlanesIn(pic, WorkFormat(sys), WorkBps(sys), &src);
        for (int p = 0; p < PM_PLANES; p++) { t.planes.data[p] = src.data[p]; t.planes.stride[p] = src.stride[p]; }
    }
    const int r = has ? pm_pc_push_on(TurnPush, TurnFetch, &t) : -1;
    if (r == PM_PC_BUSY) sys->pc.busy++;
    else if (r != 0 && !sys->pc.errors++) snprintf(sys->pc.err, sizeof(sys->pc.err), "push: %s", t.err);
    return r == 0;
}

static int RoutePoll(void *user, uint32_t ms, char *err, size_t n)
{
    pc_route *r = user;
    if (ms && JobStopped(r->j, false)) return -1;   /* a seek: nobody waits any more */
#ifdef _WIN32
    if (r->sys->pc.zc) return pmx_poll_d3d11(r->sys->pc.pc, ms, RouteDestTex, RouteDone, r, err, n);
#endif
    return pmx_poll(r->sys->pc.pc, ms, RouteDest, RouteDone, r, err, n);
}
/* a made picture that did not come is the film's own one before it, never what its memory held: copied there on the device (the picture goes out as it is); in memory, or where no
 * copy comes of it, it is said of it and nobody hands it out (JobFail) */
static void RouteStandIn(struct filter_sys_t *sys, pm_job *j, int i)
{
#ifdef _WIN32
    if (sys->pc.zc) {
        const pm_d3d11_picsys *real = j->real ? PicSys(j->real) : NULL, *o = PicSys(j->outs[i]);
        sys->pc.zc_fallback++;
        if (real && real->texture[0] && o && o->texture[0] && pmx_copy_d3d11(sys->pc.pc, real->texture[0], real->slice_index, o->texture[0], o->slice_index) == 0) return;
    }
#endif
    JobFail(j, i);
}
void PcRunJob(struct filter_sys_t *sys, pm_job *j)
{
    char err[200];
    pc_route r = { .sys = sys, .j = j };
    /* until every picture is in or the last one's display time has passed (inline they go out when this returns), then whatever else pushcore has
     * finished: its real frames above all, they hold its queue until they are returned */
    const mtime_t pushed = mdate(), deadline = j->n > 0 ? j->outs[j->n - 1]->date : 0;
    if (PcPush(sys, j->src, j->src->date, j->contiguous, deadline, RoutePoll, &r)) {
        const bool alone = pmx_alone(sys->pc.pc);
        while (j->n > 0 && !alone) {
            if (JobStopped(j, true) || mdate() > deadline) break;
            if (RoutePoll(&r, PC_POLL_MS, err, sizeof(err)) < 0) {
                if (!sys->pc.errors++) snprintf(sys->pc.err, sizeof(sys->pc.err), "poll: %s", err);
                break;
            }
        }
        for (int guard = 0; guard < 64; guard++) if (RoutePoll(&r, 0, err, sizeof(err)) <= 0) break;
        if (!alone) RouteTell(&r, pushed);
    }
    for (int i = 0; i < j->n; i++) if (!r.filled[i]) RouteStandIn(sys, j, i);
    if (sys->pc.zc) JobDone(j, j->n);
}

/* the measured class on the pushcore route (see the header): Auto decides again with it (pm_pc_update), at most once per 10 s, with no job in
 * flight; the new graph takes over between two pictures, none is dropped (PcPair says when) */
static const char *ClassName(int cls)
{
    static const char *const n[] = { "measuring", "drawn animation", "3D CG animation", "not drawn", "game footage" };
    return n[cls >= 0 && cls <= 4 ? cls : 0];
}
static picture_t *LagCopy(filter_t *f, struct filter_sys_t *sys, picture_t *src);
/* the real pictures are pushcore's (its own answer: held frames, Neural Rendering) */
static bool AllOut(pm_pc *pc)
{
    pm_pc_info i = { .struct_size = sizeof(i) };
    return pc && pmx_output(pc, &i) == 0 && i.real_out;
}
/* our own pictures on their way at once, for at most k per source picture */
static int PicturesFor(const struct filter_sys_t *sys, int k) { return sys->pc.lag ? (PM_PC_LATE_MOST + 2) * (k + 1) + 8 : PM_POOL_FRAMES * k + 4; }
/* a file whose cadence changes (24p and 30p in one file): its pictures come at one on-screen rate, the count per pair is the bridge's (pm_pc_pair) */
void PcPair(filter_t *f, struct filter_sys_t *sys, const picture_t *cur)
{
    char err[200] = "";
    int k = 0, most = 0;
    const bool first = sys->pc.lag ? !sys->pc.have_prev : !PrevWaiting(sys);   /* after the open or a seek */
    const int r = pmx_pair(sys->pc.pc, (int64_t)cur->date * 10, first, var_InheritFloat(f, "rate"), &k, &most, err, sizeof(err));
    if (k < 1) return;   /* an older bridge: one fixed count */
    PacePair(sys, k > 16 ? 16 : k);
    if (r < 0 && !sys->pc.errors++) snprintf(sys->pc.err, sizeof(sys->pc.err), "pair: %s", err);
    if (r <= 0) return;
    pm_pc_info i = { .struct_size = sizeof(i) };
    PcLagStart(f, sys);
    if (sys->pc.lag && pmx_output(sys->pc.pc, &i) == 0) { sys->pc.held = i.held_frames > 0; sys->pc.late = pm_pc_late(&i); }
    PicsGrow(sys, PicturesFor(sys, most));
    msg_Info(f, "PushMPC: pushcore runs from here, up to x%d: %s", most, pmx_describe(sys->pc.pc));
}
/* a picture that is expected from pushcore: its place in the queue, in display order. A source frame's own (real) one has it from its push on, with age -1 until its interval is known: pushcore may hand it out at once */
static void LagExpect(struct filter_sys_t *sys, mtime_t date, picture_t *fb, bool real, int age, mtime_t asked)
{
    if (sys->pc.pcn >= PM_PCQ) return;
    const int i = sys->pc.pcn++;
    sys->pc.pcq[i].date = date; sys->pc.pcq[i].asked = asked;
    sys->pc.pcq[i].pic = sys->pc.pcq[i].routing = NULL;
    sys->pc.pcq[i].fb = fb ? picture_Hold(fb) : NULL;
    sys->pc.pcq[i].age = age; sys->pc.pcq[i].real = real;
}
/* lag mode from the next picture on, where they are */
void PcLagStart(filter_t *f, struct filter_sys_t *sys)
{
    if (sys->pc.lag || !AllOut(sys->pc.pc)) return;
    sys->pc.lag = true;
    WorkerIdle(sys, false);
    pm_pc_cfg c = sys->pc.cfg;   /* from here on every picture is expected from pushcore, whatever the user switches off meanwhile */
    c.real_out = 1;
    char err[200];
    if (pmx_update(sys->pc.pc, &c, err, sizeof(err)) >= 0) sys->pc.cfg = c;
    pm_pc_info i = { .struct_size = sizeof(i) };
    const bool told = pmx_output(sys->pc.pc, &i) == 0;
    if (told) sys->pc.late = pm_pc_late(&i);
    PicsGrow(sys, PicturesFor(sys, told ? i.k : PaceK(sys)));
    picture_t *waiting = PrevTake(sys);
    if (waiting) {   /* the frame still waiting: lag mode's first stand-in */
        sys->pc.fb = LagCopy(f, sys, waiting);
        sys->pc.prev_date = waiting->date;
        sys->pc.have_prev = sys->pc.fb != NULL;
        if (sys->pc.have_prev) {   /* it was pushed before: pushcore does not hand it out any more */
            LagExpect(sys, waiting->date, sys->pc.fb, true, -1, mdate());
            sys->pc.pcq[sys->pc.pcn - 1].pic = LagCopy(f, sys, waiting);
        }
        picture_Release(waiting);
    }
}
void PcContent(filter_t *f, struct filter_sys_t *sys)
{
    if (!sys->pc.pc || pmx_abi() < PC_ABI_UPDATE) return;
    int cls, cg;
    ContentClass(sys, &cls, &cg);
    const int cls0 = cls, cg0 = cg;
    if (sys->pc.zc) {
        pm_pc_info i;
        memset(&i, 0, sizeof(i));
        i.struct_size = sizeof(i);
        if (pmx_output(sys->pc.pc, &i) != 0) return;
        cls = i.measured_class; cg = i.measured_cg;
        if (cls && (cls != cls0 || (cg != 0) != (cg0 != 0))) {   /* the log, as ContentMeasure */
            msg_Info(f, "PushMPC: content %s%s, measured on the GPU", ClassName(cls), cls == 1 ? (cg ? ", rendered 3D CG" : ", hand-drawn") : "");
            ContentSet(sys, cls, cg);
        }
    }
    /* PUSHMPC_VLC_DRAWN: unset follows the measured class, 0 off, anything else on (tests; also before anything is
     * measured, e.g. without the content library, which the test runner does not install next to the module) */
    const char *ov = pm_env("PUSHMPC_VLC_DRAWN");
    const bool forced = ov && *ov && ov[0] != '0';
    if (cls == 0 && !forced) return;
    const mtime_t now = mdate();
    /* held frames follow the measured class (DrawnPolicy holdRepair: drawn, hand-drawn or CG), at most once per 30 s,
     * where the output pictures can wait (the zero-copy ring, or heap pictures with pushmpc_out) */
    const bool can_lag = OptInt(VLC_OBJECT(f), CFG "hold-repair", 1) != 0 && PicsCanWait(f, sys, sys->pc.zc);
    const bool want = can_lag && (ov && *ov ? forced : cls == 1);
    const bool held_change = want != sys->pc.held && (!sys->pc.held_at || now - sys->pc.held_at >= 30 * CLOCK_FREQ);
    if (!held_change) {
        if (cls == sys->pc.cls && cg == sys->pc.cg) return;
        if (sys->pc.class_at && now - sys->pc.class_at < 10 * CLOCK_FREQ) return;
    }
    const bool held = held_change ? want : sys->pc.held;
    sys->pc.class_at = now;
    sys->pc.cls = cls; sys->pc.cg = cg;
    pm_pc_cfg c = sys->pc.cfg;
    c.content_class = cls; c.content_cg = cg;
    c.real_out = sys->pc.lag || held ? 1 : PicsCanWait(f, sys, sys->pc.zc) ? PM_PC_AUTO : 0;
    c.waits = c.real_out ? 1 : 0;
    c.held_frames = held ? PM_PC_AUTO : 0; c.held_wait = held ? 1 : 0; c.deband = held ? PM_PC_AUTO : 0;
    char err[200] = "";
    const int r = pmx_update(sys->pc.pc, &c, err, sizeof(err));
    if (held_change) sys->pc.held_at = now;
    if (r >= 0) {
        pm_pc_info i;
        memset(&i, 0, sizeof(i));
        i.struct_size = sizeof(i);
        sys->pc.cfg = c;
        PcLagStart(f, sys);
        const bool was = sys->pc.held;
        const bool told = pmx_output(sys->pc.pc, &i) == 0;
        sys->pc.held = held && told && i.held_frames > 0;
        if (told) sys->pc.late = pm_pc_late(&i);
        if (was != sys->pc.held) {
            sys->pc.held_switches++;
            msg_Info(f, "PushMPC: content %s: pushcore %s", ClassName(cls),
                     sys->pc.held ? "re-times held frames from here (every picture is pushcore's, up to 14 source frames later)" : "no longer re-times held frames");
        }
    }
    if (r == 0) {
        sys->pc.updates++;
        msg_Info(f, "PushMPC: content %s%s: pushcore's Auto decided again", ClassName(cls), cg ? " (rendered 3D CG)" : "");
    }
    else if (r == 1) msg_Dbg(f, "PushMPC: content %s%s: pushcore's settings stay", ClassName(cls), cg ? " (rendered 3D CG)" : "");
    else msg_Warn(f, "PushMPC: content %s: pushcore's settings not changed (%s)", ClassName(cls), err);
}

/* ---- pushcore's lag mode (see the header): every picture from pushcore, routed by its time into an output picture,
 * given out in order once it is in, or as the stand-in copy once pushcore cannot deliver it any more */
typedef struct { filter_t *f; struct filter_sys_t *sys; pm_pc_out dst; pm_pc_tex tex; int idx; } pc_lag_route;
static int LagIndex(struct filter_sys_t *sys, int64_t pts100ns)
{
    const int64_t tol = PaceTolerance(sys);
    int best = -1; int64_t bd = INT64_MAX;
    for (int i = 0; i < sys->pc.pcn; i++) {
        if (sys->pc.pcq[i].pic || sys->pc.pcq[i].routing) continue;
        const int64_t d = llabs((int64_t)sys->pc.pcq[i].date * 10 - pts100ns);
        if (d <= tol && d < bd) { best = i; bd = d; }
    }
    return best;
}
static picture_t *LagRouteNew(pc_lag_route *r, int64_t pts100ns)
{
    const int i = LagIndex(r->sys, pts100ns);
    if (i < 0) { r->sys->pc.unrouted++; return NULL; }
    picture_t *o = NewOut(r->f, r->sys);
    if (!o) return NULL;
    r->sys->pc.pcq[i].routing = o;
    r->idx = i;
    r->sys->pc.routed++;
    return o;
}
static const pm_pc_out *LagDest(void *user, int64_t pts100ns)
{
    pc_lag_route *r = user;
    picture_t *o = LagRouteNew(r, pts100ns);
    if (!o) return NULL;
    pm_yuv_out y;
    PlanesOut(o, WorkFormat(r->sys), WorkBps(r->sys), &y);
    for (int p = 0; p < PM_PLANES; p++) { r->dst.data[p] = y.data[p]; r->dst.stride[p] = y.stride[p]; }
    return &r->dst;
}
#ifdef _WIN32
static const pm_pc_tex *LagDestTex(void *user, int64_t pts100ns)
{
    pc_lag_route *r = user;
    picture_t *o = LagRouteNew(r, pts100ns);
    if (!o) return NULL;
    pm_d3d11_picsys *ps = PicSys(o);
    if (!ps || !ps->texture[0]) { r->sys->pc.pcq[r->idx].routing = NULL; picture_Release(o); return NULL; }
    r->tex.texture = ps->texture[0];
    r->tex.slice = ps->slice_index;
    return &r->tex;
}
#endif
static void LagDone(void *user, int64_t pts100ns)
{
    pc_lag_route *r = user;
    struct filter_sys_t *sys = r->sys;
    for (int i = 0; i < sys->pc.pcn; i++)
        if (sys->pc.pcq[i].routing) {
            const int64_t d = llabs((int64_t)sys->pc.pcq[i].date * 10 - pts100ns);
            if (d <= PaceTolerance(sys)) { sys->pc.pcq[i].pic = sys->pc.pcq[i].routing; sys->pc.pcq[i].routing = NULL; return; }
        }
}
/* a copy of src into an output picture (the stand-in); NULL when there is no picture or no copy */
static picture_t *LagCopy(filter_t *f, struct filter_sys_t *sys, picture_t *src)
{
    if (!src) return NULL;
    picture_t *o = NewOut(f, sys);
    if (!o) return NULL;
#ifdef _WIN32
    if (sys->pc.zc) {
        pm_d3d11_picsys *a = PicSys(src), *b = PicSys(o);
        if (!a || !b || !a->texture[0] || !b->texture[0] ||
            pmx_copy_d3d11(sys->pc.pc, a->texture[0], a->slice_index, b->texture[0], b->slice_index) != 0) { picture_Release(o); return NULL; }
    } else
#endif
    picture_Copy(o, src);
    picture_CopyProperties(o, src);
    o->date = src->date;
    o->p_next = NULL;
    return o;
}
void PcLagDrop(struct filter_sys_t *sys)
{
    for (int i = 0; i < sys->pc.pcn; i++) {
        if (sys->pc.pcq[i].pic) picture_Release(sys->pc.pcq[i].pic);
        if (sys->pc.pcq[i].routing) picture_Release(sys->pc.pcq[i].routing);
        if (sys->pc.pcq[i].fb) picture_Release(sys->pc.pcq[i].fb);
    }
    sys->pc.pcn = 0;
    if (sys->pc.fb) { picture_Release(sys->pc.fb); sys->pc.fb = NULL; }
    sys->pc.have_prev = false;
    sys->pc.big_at = 0;
}
picture_t *PcLagTake(struct filter_sys_t *sys)
{
    picture_t *head = NULL, **tail = &head;
    for (int i = 0; i < sys->pc.pcn; i++) {
        picture_t *pic = sys->pc.pcq[i].pic, *fb = sys->pc.pcq[i].fb;
        if (!sys->pc.pcq[i].real || (!pic && !fb)) continue;
        if (pic && fb) picture_CopyProperties(pic, fb);
        if (pic) sys->pc.pcq[i].pic = NULL; else sys->pc.pcq[i].fb = NULL;   /* as it came back from pushcore, else as it came in */
        *tail = pic ? pic : fb;
        (*tail)->date = sys->pc.pcq[i].date;
        (*tail)->p_next = NULL;
        tail = &(*tail)->p_next;
    }
    PcLagDrop(sys);
    return head;
}
/* a picture is missing that has to be in by now: its pair is lag source frames old */
static bool LagDue(const struct filter_sys_t *sys, int lag)
{
    for (int i = 0; i < sys->pc.pcn && sys->pc.pcq[i].age >= lag; i++) if (!sys->pc.pcq[i].pic) return true;
    return false;
}
#ifdef _WIN32
static bool Enlarged(const struct filter_sys_t *sys, picture_t *o)
{
    const pm_d3d11_picsys *ps = sys->pc.zc ? PicSys(o) : NULL;
    return ps && ps->texture[0] && pm_enlarged_there(ps->texture[0]);
}
#else
static bool Enlarged(const struct filter_sys_t *sys, picture_t *o) { (void)sys; (void)o; return false; }
#endif
/* the film's pictures come enlarged and this one does not come at all: a stand-in would be drawn by the plain scaler, another look for one picture. The one before stays on
 * for its time instead, as the stand-in would show it; for no longer than a source picture and what is made behind it: a film that stands still is worse */
static bool LagStill(const struct filter_sys_t *sys, mtime_t date)
{
    return sys->pc.big_at && (date - sys->pc.big_at) * 4 < PaceInterval(sys) * PC_STILL_QUARTERS;
}
/* the longest wait for a picture that is due: 2.5 source frames, within bounds */
static mtime_t LagWait(const struct filter_sys_t *sys)
{
    const mtime_t full = PaceInterval(sys) * PC_WAIT_HALVES / 2;
    return full < PC_WAIT_MIN ? PC_WAIT_MIN : full > PC_WAIT_MAX ? PC_WAIT_MAX : full;
}
static int LagPoll(void *user, uint32_t ms, char *err, size_t n)
{
    pc_lag_route *r = user;
#ifdef _WIN32
    if (r->sys->pc.zc) return pmx_poll_d3d11(r->sys->pc.pc, ms, LagDestTex, LagDone, r, err, n);
#endif
    return pmx_poll(r->sys->pc.pc, ms, LagDest, LagDone, r, err, n);
}
picture_t *PcLagFilter(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work)
{
    char err[200] = "";
    const mtime_t cur_date = cur->date, dt = sys->pc.have_prev ? cur_date - sys->pc.prev_date : 0;
    const bool contiguous = sys->pc.have_prev && PaceFollows(sys, dt);
    picture_t *fb = LagCopy(f, sys, work);     /* before the push: what this frame's interval shows where pushcore misses */
    if (fb) { picture_CopyProperties(fb, cur); fb->date = cur->date; }
    const mtime_t asked = mdate();
    pc_lag_route r = { .f = f, .sys = sys };
    (void)PcPush(sys, sys->pc.zc ? cur : work, cur_date, contiguous, asked + LagWait(sys), LagPoll, &r);
    if (work != cur) picture_Release(work);
    picture_Release(cur);                       /* the bridge copied it: no decoder surface is kept */
    if (sys->pc.have_prev) {                    /* the interval that ended: its real picture, whose place is the queue's last one, and k - 1 generated ones */
        if (!contiguous) FramesRestart(sys);
        const int n = contiguous ? PaceK(sys) : 1;
        if (sys->pc.pcn) sys->pc.pcq[sys->pc.pcn - 1].asked = asked;
        for (int j = 1; j < n; j++) LagExpect(sys, sys->pc.prev_date + dt * j / PaceK(sys), sys->pc.fb, false, 0, asked);
    }
    if (sys->pc.fb) picture_Release(sys->pc.fb);
    sys->pc.fb = fb;
    LagExpect(sys, cur_date, fb, true, -1, asked);
    sys->pc.prev_date = cur_date;
    sys->pc.have_prev = true;
    /* route what pushcore has finished; wait (2.5 source frames at most) only for the pictures that are due. A pair just pushed is not waited for: it has until the next */
    const int lag = sys->pc.late > 1 ? sys->pc.late : 1;
    bool wait = LagDue(sys, lag);
    const mtime_t deadline = mdate() + LagWait(sys);
    for (int guard = 0; guard < 256; guard++) {
        const int got = LagPoll(&r, wait ? PC_POLL_MS : 0, err, sizeof(err));
        if (got < 0) { if (!sys->pc.errors++) snprintf(sys->pc.err, sizeof(sys->pc.err), "poll: %s", err); break; }
        if (wait && (!LagDue(sys, lag) || mdate() > deadline)) wait = false;
        if (!wait && got == 0) break;
    }
    for (int i = 0; i < sys->pc.pcn; i++)          /* routed but never completed: not delivered */
        if (sys->pc.pcq[i].routing) { picture_Release(sys->pc.pcq[i].routing); sys->pc.pcq[i].routing = NULL; }
    for (int i = 0; i < sys->pc.pcn; i++) sys->pc.pcq[i].age++;
    /* give out in order: what is in; a missing one once it is too old or a later one is in (pushcore keeps order) */
    picture_t *head = NULL, *tail = NULL;
    while (sys->pc.pcn > 1) {                   /* this frame's own picture waits for its interval's end */
        bool later = false;
        for (int i = 1; i < sys->pc.pcn && !later; i++) later = sys->pc.pcq[i].pic != NULL;
        if (!sys->pc.pcq[0].pic && sys->pc.pcq[0].age <= lag && !later) break;
        picture_t *o = sys->pc.pcq[0].pic;
        if (sys->watched) pmx_came(sys->pc.pc, (int64_t)sys->pc.pcq[0].date * 10, o != NULL, (double)(mdate() - sys->pc.pcq[0].asked) / 1000.0);
        if (o) { if (sys->pc.pcq[0].fb) picture_CopyProperties(o, sys->pc.pcq[0].fb); if (!sys->pc.pcq[0].real) FramesGenerated(sys); }
        else {
            sys->pc.lag_missed++;
            if (LagStill(sys, sys->pc.pcq[0].date)) sys->pc.lag_still++; else o = LagCopy(f, sys, sys->pc.pcq[0].fb);
        }
        if (o) {
            sys->pc.big_at = Enlarged(sys, o) ? sys->pc.pcq[0].date : 0;
            o->date = sys->pc.pcq[0].date;
            o->b_force = false;
            o->p_next = NULL;
            if (tail) tail->p_next = o; else head = o;
            tail = o;
            FramesOut(sys, 1); sys->pc.lag_out++;
        }
        if (sys->pc.pcq[0].fb) picture_Release(sys->pc.pcq[0].fb);
        memmove(&sys->pc.pcq[0], &sys->pc.pcq[1], (size_t)(--sys->pc.pcn) * sizeof(sys->pc.pcq[0]));
    }
    return head;
}

static void FillPcc(pm_pc_cfg *pcc, const video_format_t *v, int bits, int smoother, double hz, int warp)
{
    const int w = (int)v->i_visible_width, h = (int)v->i_visible_height;
    memset(pcc, 0, sizeof(*pcc));
    pcc->abi = PM_PC_ABI;
    pcc->width = (uint32_t)w; pcc->height = (uint32_t)h; pcc->bits = bits;
    pcc->fps_num = (int)v->i_frame_rate; pcc->fps_den = (int)v->i_frame_rate_base;
    const bool uhd = w >= 3200 || h >= 1800;
    pcc->matrix = v->space == COLOR_SPACE_BT2020 ? CP_BT2020 : v->space == COLOR_SPACE_BT601 ? CP_BT601 :
                  v->space == COLOR_SPACE_BT709 ? 1 : (w >= 1024 || h >= SD_HEIGHT ? (uhd && bits > 8 ? CP_BT2020 : 1) : CP_BT601);
    pcc->transfer = v->transfer == TRANSFER_FUNC_SMPTE_ST2084 ? 16 : v->transfer == TRANSFER_FUNC_HLG ? CP_HLG : 1;
    pcc->primaries = v->primaries == COLOR_PRIMARIES_BT2020 ? CP_BT2020 : pcc->matrix == CP_BT2020 ? CP_BT2020 : 1;
    pcc->range = v->b_color_range_full ? 2 : 1;
    PM_PC_CFG_STATIC_META(pcc, v);   /* HDR10 static metadata (0 = absent) */
    pcc->smoother = smoother;
    pcc->display_hz = hz;
    pcc->warp = warp;
    /* ABI 3: the source size, VLC's own real frames (the module's header says why), Auto told the measured class later */
    pcc->struct_size = sizeof(*pcc);
    pcc->sr = 0;
    pcc->anime_model = PM_PC_ANIME_NONE;
    pcc->held_frames = 0;
    pcc->deband = 0;
    pcc->real_out = 0;
    pcc->held_wait = 0;
}

#ifdef _WIN32
/* zero copy: pushcore on the D3D11 device of VLC's own pictures (a picture of the vout's pool tells which), with VLC's
 * context lock */
static pm_pc *ZcOpen(filter_t *f, const struct filter_sys_t *sys, const pm_pc_cfg *pcc, int *k, pm_ring **ring, char *err, size_t n)
{
    *ring = NULL;
    picture_t *p = filter_NewPicture(f);
    pm_d3d11_picsys *ps = p ? PicSys(p) : NULL;
    if (!ps || !ps->context || !ps->texture[0]) {
        snprintf(err, n, "no D3D11 picture from VLC's pool");
        if (p) picture_Release(p);
        return NULL;
    }
    const DXGI_FORMAT want = pcc->bits > 8 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(ps->texture[0], &td);
    if (td.Format != want) {
        snprintf(err, n, "VLC's pictures are DXGI format %d, not %s", (int)td.Format, pcc->bits > 8 ? "P010" : "NV12");
        picture_Release(p);
        return NULL;
    }
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext_GetDevice(ps->context, &dev);
    HANDLE mutex = NULL;
    UINT size = sizeof(mutex);
    if (FAILED(ID3D11DeviceContext_GetPrivateData(ps->context, &PM_GUID_CONTEXT_MUTEX, &size, &mutex)) || size != sizeof(mutex))
        mutex = NULL;
    if (!dev) { picture_Release(p); snprintf(err, n, "no D3D11 device"); return NULL; }
    pm_pc *pc = pmx_open_d3d11(pcc, dev, mutex, k, err, n);
    ID3D11Device_Release(dev);   /* pushcore holds its own reference */
    /* our own output pictures, so the multiplier is not capped by VLC's 4-picture pool (pushmpc-zerocopy-ring=0: the
     * pool only) */
    if (pc && (*k > 1 || AllOut(pc)) && OptInt(VLC_OBJECT(f), CFG "zerocopy-ring", 1))
        *ring = RingNew(ps->texture[0], ps->context, PicturesFor(sys, *k));
    picture_Release(p);
    return pc;
}
#endif

/* what the player says beside the format: the logos, full screen */
static void FillHost(filter_t *f, pm_pc_cfg *pcc)
{
    pcc->hud_lock = HudLockMode(VLC_OBJECT(f));   /* Steady logos: VLC's auto keeps the PushMPC setting */
    pcc->fullscreen = var_InheritBool(f, "fullscreen") ? 1 : 0;   /* Auto: the renderer's share per shown frame, G-SYNC fullscreen-only */
}
/* has pushcore work for this stream: pictures to make, or every picture its own (Neural Rendering). The bridge's answer, without an open (the
 * Direct3D 11 output's upscaler may hold it: one pushcore per player, and an open takes it over); an older bridge cannot say: open and see */
static bool HasWork(const pm_pc_cfg *c, char *err, size_t n) { int k = 1; return pmx_decide(c, &k, err, n) != 1 || k > 1; }
#ifdef _WIN32
/* hardware-decoded D3D11 pictures with pushcore: no copies at all (pushmpc-zerocopy=0 = the copy path) */
int PcOpenZeroCopy(filter_t *f, struct filter_sys_t *sys, int *bits, char *why, size_t nwhy)
{
    const video_format_t *v = &f->fmt_in.video;
    const int engine = (int)OptInt(VLC_OBJECT(f), CFG "engine", 0), smoother = (int)OptInt(VLC_OBJECT(f), CFG "smoother", PM_SMOOTHER_AUTO);
    if (!((v->i_chroma == VLC_CODEC_D3D11_OPAQUE || v->i_chroma == VLC_CODEC_D3D11_OPAQUE_10B) &&
        (engine == 0 || engine == 2) && OptInt(VLC_OBJECT(f), CFG "zerocopy", 1) && pmx_has_d3d11())) return 0;
    const double zhz = DisplayHz(VLC_OBJECT(f));
    pm_pc_cfg pcc;
    FillPcc(&pcc, v, v->i_chroma == VLC_CODEC_D3D11_OPAQUE_10B ? 10 : 8, smoother, zhz, OptInt(VLC_OBJECT(f), CFG "warp", 0) ? 1 : 0);
    FillHost(f, &pcc);
    if (OptInt(VLC_OBJECT(f), CFG "zerocopy-ring", 1)) { pcc.real_out = PM_PC_AUTO; pcc.waits = 1; }   /* our own pictures can wait for pushcore's */
    pcc.measure = OptInt(VLC_OBJECT(f), CFG "content", 1) ? 1 : 0;   /* ContentDetect on VLC's textures, on the GPU (in the bridge) */
    int pk = 1;
    pm_ring *ring = NULL;
    char err[300] = "";
    if (!HasWork(&pcc, err, sizeof(err)))
        snprintf(err, sizeof(err), "pushcore's Auto runs x1 here (decided without opening it)");
    else
        sys->pc.pc = ZcOpen(f, sys, &pcc, &pk, &ring, err, sizeof(err));
    if (sys->pc.pc && (AllOut(sys->pc.pc) ? ring != NULL : pk > 1)) {
        sys->pc.zc = true;
        sys->pc.cfg = pcc;
        PicsSetRing(sys, ring);
        *bits = pcc.bits;
        snprintf(why, nwhy, "pushcore: %s", pmx_describe(sys->pc.pc));
        return pk > 16 ? 16 : pk;
    } else {
        if (sys->pc.pc) { pmx_close(sys->pc.pc); sys->pc.pc = NULL; snprintf(err, sizeof(err), "pushcore runs x1 here"); }
        msg_Dbg(f, "PushMPC: zero copy not used (%s): the copy path", err);
    }
    return 0;
}
#endif
/* pushcore on CPU planes (Windows, PushMPC's core installed) */
int PcOpen(filter_t *f, struct filter_sys_t *sys, int engine, int smoother, int bits, double hz, char *why, size_t nwhy)
{
    const video_format_t *v = &f->fmt_in.video;
    int k = 0;
    pm_pc_cfg pcc;
    FillPcc(&pcc, v, bits, smoother, hz, OptInt(VLC_OBJECT(f), CFG "warp", 0) ? 1 : 0);
    FillHost(f, &pcc);
    if (PicsCanWait(f, sys, false)) { pcc.real_out = PM_PC_AUTO; pcc.waits = 1; }
    int pk = 1;
    char err[300] = "";
    const bool work = HasWork(&pcc, err, sizeof(err));
    if (!work) {
        k = 1;
        snprintf(why, nwhy, "pushcore: %s; x1, not opened", err);
    } else
        sys->pc.pc = pmx_open(&pcc, &pk, err, sizeof(err));
    if (work && !sys->pc.pc) pmx_lack(sys->pc.lack, sizeof(sys->pc.lack));
    if (sys->pc.pc) {
        sys->pc.cfg = pcc;
        k = pk < 1 ? 1 : pk > 16 ? 16 : pk;
        snprintf(why, nwhy, "pushcore: %s", pmx_describe(sys->pc.pc));
        if (k <= 1 && !AllOut(sys->pc.pc)) { pmx_close(sys->pc.pc); sys->pc.pc = NULL; }
    } else if (!work) {
        msg_Dbg(f, "PushMPC: %s", why);
    } else if (engine == 2) {
        msg_Warn(f, "PushMPC: pushcore unavailable (%s)", err);
    } else {
        msg_Dbg(f, "PushMPC: pushcore not used (%s): portable engine", err);
    }
    return k;
}

void PcCloseLag(filter_t *f, struct filter_sys_t *sys)
{
    if (sys->pc.lag)
        msg_Info(f, "PushMPC: pushcore's lag mode: %" PRIu64 " pictures, %" PRIu64 " not delivered (the decoded frame stood in; %" PRIu64 " times the enlarged one before it stayed on), held frames switched %" PRIu64 " times",
                 sys->pc.lag_out, sys->pc.lag_missed, sys->pc.lag_still, sys->pc.held_switches);
}
void PcClose(filter_t *f, struct filter_sys_t *sys)
{
    if (!sys->pc.pc) return;
    msg_Info(f, "PushMPC: pushcore routed %" PRIu64 " generated frames, %" PRIu64 " not matched (first at %" PRId64
             " for %" PRId64 "), %" PRIu64 " times refused as busy, %" PRIu64 " errors%s%s", sys->pc.routed, sys->pc.unrouted, sys->pc.miss_pts, sys->pc.miss_want,
             sys->pc.busy, sys->pc.errors, sys->pc.errors ? ", first: " : "", sys->pc.err);
    if (sys->pc.updates) msg_Info(f, "PushMPC: pushcore's Auto decided again %" PRIu64 " times with the measured content", sys->pc.updates);
    if (sys->pc.zc)
        msg_Info(f, "PushMPC: zero copy on VLC's D3D11 device; %" PRIu64 " generated pictures not delivered in time "
                 "(the real frame shown); %" PRIu64 " from our own texture ring", sys->pc.zc_fallback, PicsCounts(sys).ring);
    pmx_close(sys->pc.pc);
#ifdef _WIN32
    PicsDropRing(sys);
#endif
}
