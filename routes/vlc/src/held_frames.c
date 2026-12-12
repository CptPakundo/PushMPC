/*
 * held_frames.c: held frames (animation drawn on twos, threes, fours) and the repair of parts held while the rest moves.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#define AT_PREFIX "at:"

void HeldSet(struct filter_sys_t *sys, bool on) { sys->held.dedup = on; }
bool HeldOn(const struct filter_sys_t *sys) { return sys->held.dedup; }
bool HeldReset(struct filter_sys_t *sys)
{
    const bool still = sys->held.still;
    sys->held.held = 0; sys->held.still = false;
    return still;
}
void HeldRestart(struct filter_sys_t *sys, mtime_t date) { HeldReset(sys); sys->held.held_last = date; }
int HeldWaiting(const struct filter_sys_t *sys) { return sys->held.lagn; }
bool HeldLagging(const struct filter_sys_t *sys) { return sys->held.lag != 0; }

/* ---- held frames (animation drawn on twos, threes, fours; portable engines). A frame that repeats the last distinct
 * one (the engine's duplicate test) is dropped: it shows the same picture, so nothing changes on screen. Up to PM_HOLD
 * of them wait for the next distinct frame, whose pair then makes the whole held span: the last distinct frame, then
 * k x span - 1 generated pictures dated evenly up to the new frame (t = j / (k x span)). One more repeat makes a still:
 * the last distinct frame goes out at once, and from then on at the output rate (StillFill: k clones per source frame,
 * as a moving picture would have, so the frame rate stays constant and a still at the end of a file is shown for its
 * whole length); when the still ends only its last interval moves (the base becomes a clone dated at the last repeat). */
/* n clones of src dated evenly over [from, to) (the first at from), as one list; *count += n made */
static picture_t *StillFill(picture_t *src, mtime_t from, mtime_t to, int n, uint64_t *count)
{
    picture_t *head = NULL, *tail = NULL;
    if (!src || n < 1 || to <= from) n = src ? 1 : 0;
    for (int i = 0; i < n; i++) {
        picture_t *c = picture_Clone(src);
        if (!c) break;
        picture_CopyProperties(c, src);
        c->date = from + (to > from ? (to - from) * i / n : 0);
        c->b_force = false;
        c->p_next = NULL;
        if (tail) tail->p_next = c; else head = c;
        tail = c;
        (*count)++;
    }
    return head;
}
/* true: cur was a repeat and is consumed (*out: what to return, NULL or the still's picture). Else *span: the source
 * intervals from the waiting frame to cur, *contig: cur follows the last frame received (-1: dedup off, the caller decides) */
bool HeldStep(struct filter_sys_t *sys, picture_t *cur, picture_t *work, int *span, int *contig, picture_t **out)
{
    *span = 1; *contig = -1; *out = NULL;
    if (!sys->held.dedup || !Eng(sys)) return false;
    if (!sys->held.dedup_set) { pm_engine_set_dedup(Eng(sys), 1); sys->held.dedup_set = true; }
    picture_t *prev = PrevWaiting(sys);
    const mtime_t last = sys->held.held_last, dt = prev ? cur->date - last : 0;
    const bool contiguous = prev && PaceFollows(sys, dt);
    const int dup = EngineCheck(sys, work, contiguous);
    sys->held.held_last = cur->date;
    *contig = contiguous;
    if (dup && contiguous) {
        sys->held.repeats++;
        if (!sys->held.still && ++sys->held.held > PM_HOLD) {   /* a still: the last distinct frame goes out now, for the held span */
            sys->held.still = true;
            sys->held.stills++;
            *out = StillFill(prev, prev->date, cur->date, PaceK(sys) * sys->held.held, &sys->held.still_out);
        } else if (sys->held.still)                        /* then for each repeat's interval before this one */
            *out = StillFill(prev, last, cur->date, PaceK(sys), &sys->held.still_out);
        if (work != cur) picture_Release(work);
        picture_Release(cur);
        return true;
    }
    if (contiguous && sys->held.still) {   /* only the still's last interval moves: the base is its last repeat */
        picture_t *c = picture_Clone(prev);
        if (c) { picture_CopyProperties(c, prev); c->date = last; c->p_next = NULL; picture_Release(PrevSwap(sys, c)); }
    }
    *span = contiguous && !sys->held.still ? sys->held.held + 1 : 1;
    sys->held.held = 0;
    sys->held.still = false;
    return false;
}

/* the held-drawing repair on the portable engines follows the measured class, as pushcore's held frames do (PcContent):
 * the lag (three source frames), a copy and a cell grid per frame are only for pictures measured as drawn (zero-copy VA-API
 * pictures through the GPU tap, ContentTap; pictures that are not measured stay without it). PUSHMPC_VLC_DRAWN: unset
 * follows the class, 0 never, at:N from input frame N (tests), else from the start. Once on, it stays on
 * for the stream (the pictures waiting in the lag would have to be handed back to switch it off). */
static bool PortableRepairWanted(filter_t *f, const struct filter_sys_t *sys)
{
    if (PcOn(sys) || !Eng(sys) || !sys->held.dedup || sys->held.lag || sys->held.rep_tried || !OptInt(VLC_OBJECT(f), CFG "hold-repair", 1)) return false;
    const char *ov = getenv("PUSHMPC_VLC_DRAWN");
    if (ov && !strncmp(ov, AT_PREFIX, sizeof(AT_PREFIX) - 1)) return FramesCounts(sys).in >= (uint64_t)atoi(ov + sizeof(AT_PREFIX) - 1);   /* tests: on from that input frame (a switch mid-stream) */
    if (ov && *ov) return ov[0] != '0';
    int cls, cg;
    ContentClass(sys, &cls, &cg);
    return cls == PMC_CLASS_DRAWN;
}
static void PortableRepairOn(filter_t *f, struct filter_sys_t *sys)
{
    sys->held.rep_tried = true;
    if (!sys->held.dedup_set) { pm_engine_set_dedup(Eng(sys), 1); sys->held.dedup_set = true; }
    char rwhy[200] = "";
    sys->held.lag = pm_engine_set_repair(Eng(sys), 1, rwhy, sizeof(rwhy)) ? pm_engine_repair_lag(Eng(sys)) : 0;
    msg_Info(f, "PushMPC: held-drawing repair %s", rwhy);
}
void HeldOpen(filter_t *f, struct filter_sys_t *sys)
{
    if (!Eng(sys) || !sys->held.dedup) return;
    pm_engine_set_dedup(Eng(sys), 1); sys->held.dedup_set = true;
    if (PortableRepairWanted(f, sys)) PortableRepairOn(f, sys);
    else if (OptInt(VLC_OBJECT(f), CFG "hold-repair", 1))
        msg_Info(f, "PushMPC: held-drawing repair waits for the picture to be measured as drawn (until then the pairs follow the frames)");
}
bool HeldFollowClass(filter_t *f, struct filter_sys_t *sys)
{
    if (!PortableRepairWanted(f, sys)) return false;
    WorkerIdle(sys, false);
    PortableRepairOn(f, sys);
    if (sys->held.still_pic) { picture_Release(sys->held.still_pic); sys->held.still_pic = NULL; }
    return HeldReset(sys);
}

/* held-drawing repair: the waiting pictures dropped (flush, close; the engine side goes with pm_engine_forget) */
void LagDrop(struct filter_sys_t *sys)
{
    for (int i = 0; i < sys->held.lagn; i++) picture_Release(sys->held.lagq[i].pic);
    sys->held.lagn = 0;
    if (sys->held.lag_a) { picture_Release(sys->held.lag_a); sys->held.lag_a = NULL; }
    if (sys->held.still_pic) { picture_Release(sys->held.still_pic); sys->held.still_pic = NULL; }
    sys->held.lag_seen = false;
}
/* the pair's picture as repaired (a new output picture), or a itself when the engine did not change it */
static picture_t *LagReal(filter_t *f, struct filter_sys_t *sys, picture_t *a, int which)
{
    picture_t *o = NewOut(f, sys);
    if (!o) return a;
    int r = -1;
    if (HwZeroCopy(sys)) {
        pm_dmabuf d; char err[200];
        if (pm_hw_export(Hw(sys), o, &d) == 0) { r = pm_engine_repair_real_dmabuf(Eng(sys), which, &d, err, sizeof(err)); pm_hw_dmabuf_close(&d); }
    }
    if (r != 0) {
        picture_t *dst = Hw(sys) ? pm_hw_cpu_picture(Hw(sys)) : o;
        if (!dst) { picture_Release(o); return a; }
        pm_yuv_out y; PlanesOut(dst, WorkFormat(sys), WorkBps(sys), &y);
        r = pm_engine_repair_real(Eng(sys), which, &y);
        if (r == 0 && dst != o) r = pm_hw_upload(Hw(sys), dst, o) == 0 ? 0 : -1;
        if (dst != o) picture_Release(dst);
    }
    if (r != 0) { picture_Release(o); return a; }
    picture_CopyProperties(o, a); o->date = a->date; o->b_force = a->b_force; o->p_next = NULL;
    picture_Release(a); sys->held.lag_repaired++;
    return o;
}
bool LagAdvance(struct filter_sys_t *sys, const pm_job *j, char *err, size_t n)
{
    pm_engine_run_deferred(Eng(sys));
    if (!j->advance || pm_engine_next_pair(Eng(sys), err, n) == 1) return true;
    sys->held.lag_errors++;
    return false;
}
/* the portable engines with the held-drawing repair: pairs lag pm_engine_repair_lag() source frames (a held part is laid
 * in once its next drawing has been seen), so the pictures wait here and each ready pair is shown and generated */
picture_t *LagFilter(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work, bool async)
{
    char err[200] = "";
    /* async (the worker, with pushmpc_out): the check below only keeps the books; the repair, the pair's advance and
     * its pictures are the worker's (pushmpc_out waits for each); the caller made the worker idle */
    pm_engine_defer_repair(Eng(sys), async ? 1 : 0);
    if (!async) pm_engine_run_deferred(Eng(sys));
    const mtime_t dt0 = sys->held.lag_seen ? cur->date - sys->held.held_last : 0;
    const bool contiguous = sys->held.lag_seen && PaceFollows(sys, dt0);
    sys->held.lag_seen = true; sys->held.held_last = cur->date;
    const mtime_t base0 = sys->held.held_base;   /* a still's last repeat before this picture */
    picture_t *head = NULL, *tail = NULL;
#define LAG_EMIT(p) do { (p)->p_next = NULL; if (tail) tail->p_next = (p); else head = (p); tail = (p); FramesOut(sys, 1); } while (0)
    if (EngineCheck(sys, work, contiguous) && contiguous) {   /* a repeat: consumed, the engine counts it */
        sys->held.repeats++;
        if (work != cur) picture_Release(work);
        picture_Release(cur);
        sys->held.held++;
        if (sys->held.still && sys->held.still_pic) {                     /* a still runs: the last repeat's interval at the output rate */
            for (picture_t *p = StillFill(sys->held.still_pic, base0, sys->held.held_last, PaceK(sys), &sys->held.still_out), *nx; p; p = nx) {
                nx = p->p_next; LAG_EMIT(p);
            }
        }
    } else {
        if (EnginePush(sys, work, contiguous, err, sizeof(err)) != 0) msg_Warn(f, "engine: %s", err);
        if (work != cur) picture_Release(work);
        if (sys->held.lagn == PM_LAGQ) { picture_Release(cur); return NULL; }   /* cannot happen with lag 3 */
        sys->held.lagq[sys->held.lagn].pic = cur;
        sys->held.lagq[sys->held.lagn].span = contiguous && !sys->held.still ? sys->held.held + 1 : 1;
        sys->held.lagq[sys->held.lagn].contig = contiguous;
        sys->held.lagq[sys->held.lagn].base = contiguous && sys->held.still ? sys->held.held_base : 0;   /* after a still: only its last interval moves */
        sys->held.lagn++;
        sys->held.held = 0; sys->held.still = false;
        if (sys->held.still_pic) { picture_Release(sys->held.still_pic); sys->held.still_pic = NULL; }
    }
    const int ready = pm_engine_pairs_ready(Eng(sys));
    if (async && (ready == 0 || (ready == 1 && sys->held.lag_a && sys->held.lagn > 0 && PaceK(sys) * sys->held.lagq[0].span - 1 <= PM_JOB_MAX))) {
        /* the usual step: at most one pair ready. Its real picture (repaired when its turn came) goes out now, its
         * generated pictures go out empty and the worker fills them in order; the frame's deferred repair runs first */
        pm_job *j = JobNewLag(ready == 1, ready == 1 && sys->held.lagq[0].contig);
        if (j) {
            if (ready == 1) {
                const int span = sys->held.lagq[0].span; const bool contig = sys->held.lagq[0].contig; const mtime_t base = sys->held.lagq[0].base;
                picture_t *b = sys->held.lagq[0].pic;
                memmove(&sys->held.lagq[0], &sys->held.lagq[1], (size_t)(--sys->held.lagn) * sizeof(sys->held.lagq[0]));
                picture_t *a = sys->held.lag_a;
                sys->held.lag_a = b;
                if (base) { picture_t *c = picture_Clone(a); if (c) { picture_CopyProperties(c, a); c->date = base; picture_Release(a); a = c; } }
                a = LagReal(f, sys, a, 1);   /* before the advance: the pair's B is a */
                LAG_EMIT(a);
                if (!contig) FramesRestart(sys);
                else {
                    JobReal(j, a);
                    tail = JobFillPair(f, sys, j, a, b->date - a->date, span, true, a);
                    for (const picture_t *p = a->p_next; p; p = p->p_next) FramesOut(sys, 1);
                }
                sys->held.lag_jobs++;
            }
            Submit(sys, j);
        } else pm_engine_run_deferred(Eng(sys));
    } else {
        if (async) pm_engine_run_deferred(Eng(sys));   /* several pairs at once (after a gap): here, in order */
        while (pm_engine_pairs_ready(Eng(sys)) > 0) {
            if (pm_engine_next_pair(Eng(sys), err, sizeof(err)) != 1) { msg_Warn(f, "engine: %s", err); break; }
            const int span = sys->held.lagq[0].span; const bool contig = sys->held.lagq[0].contig; const mtime_t base = sys->held.lagq[0].base;
            picture_t *b = sys->held.lagq[0].pic;
            memmove(&sys->held.lagq[0], &sys->held.lagq[1], (size_t)(--sys->held.lagn) * sizeof(sys->held.lagq[0]));
            picture_t *a = sys->held.lag_a;
            sys->held.lag_a = b;
            if (!a) continue;                                         /* the first picture shows with the next pair */
            if (base) { picture_t *c = picture_Clone(a); if (c) { picture_CopyProperties(c, a); c->date = base; picture_Release(a); a = c; } }
            a = LagReal(f, sys, a, 0);
            LAG_EMIT(a);
            if (!contig || !pm_engine_have_pair(Eng(sys))) { FramesRestart(sys); continue; }
            tail = GeneratePair(f, sys, a, sys->held.lag_a->date - a->date, span, a);   /* as the synchronous path, with (a, lag_a) for (prev, cur) */
        }
    }
    /* a still (more repeats than PM_HOLD): the last picture now, as repaired, when nothing older still waits */
    if (sys->held.held > PM_HOLD && !sys->held.still && sys->held.lagn == 0 && sys->held.lag_a) {
        WorkerIdle(sys, false);   /* its advance may be the worker's job just submitted */
        sys->held.still = true; sys->held.stills++; sys->held.held_base = sys->held.held_last;
        picture_t *c = LagReal(f, sys, picture_Hold(sys->held.lag_a), 1);
        if (c == sys->held.lag_a) { picture_Release(c); c = picture_Clone(sys->held.lag_a); if (c) picture_CopyProperties(c, sys->held.lag_a); }
        if (c) {   /* the held span so far (from the last drawing to this repeat) at the output rate; kept for the next repeats */
            if (sys->held.still_pic) picture_Release(sys->held.still_pic);
            sys->held.still_pic = c;
            for (picture_t *p = StillFill(c, c->date, sys->held.held_last, PaceK(sys) * sys->held.held, &sys->held.still_out), *nx; p; p = nx) {
                nx = p->p_next; LAG_EMIT(p);
            }
        }
    }
    if (sys->held.still) sys->held.held_base = sys->held.held_last;          /* the base moves to the newest repeat */
#undef LAG_EMIT
    return head;
}

void HeldCloseRepeats(filter_t *f, struct filter_sys_t *sys)
{
    if (Eng(sys) && sys->held.dedup_set)
        msg_Info(f, "PushMPC: held frames: %" PRIu64 " repeats waited for the next drawing, %" PRIu64 " stills (%" PRIu64 " pictures at the output rate)", sys->held.repeats, sys->held.stills, sys->held.still_out);
}
void HeldCloseRepair(filter_t *f, struct filter_sys_t *sys)
{
    if (!Eng(sys) || !sys->held.lag) return;
    pm_repair_stats rs; pm_engine_repair_stats_get(Eng(sys), &rs);
    msg_Info(f, "PushMPC: held-drawing repair: %" PRIu64 " frames, %" PRIu64 " parts, %" PRIu64 " spans gated, %" PRIu64 " over budget (%s); pairs on the worker %" PRIu64 ", failed there %" PRIu64,
             rs.frames, rs.parts, rs.gated, rs.over_budget, rs.gpu ? "GPU" : "CPU", sys->held.lag_jobs, sys->held.lag_errors);
}
