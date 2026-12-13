/*
 * frames.c: the way of one picture through the filter, the frame that waits for its successor, and the counters.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#define FULLSCREEN_EVERY 30      /* input pictures between two looks at the player's full-screen state */

picture_t *PrevWaiting(const struct filter_sys_t *sys) { return sys->frames.prev; }
picture_t *PrevSwap(struct filter_sys_t *sys, picture_t *cur) { picture_t *p = sys->frames.prev; sys->frames.prev = cur; return p; }
picture_t *PrevTake(struct filter_sys_t *sys) { return PrevSwap(sys, NULL); }
void FramesIn(struct filter_sys_t *sys) { sys->frames.in++; }
void FramesOut(struct filter_sys_t *sys, int n) { sys->frames.out += (uint64_t)n; }
void FramesGenerated(struct filter_sys_t *sys) { sys->frames.generated++; }
void FramesRestart(struct filter_sys_t *sys) { sys->frames.restarts++; }
pm_frames FramesCounts(const struct filter_sys_t *sys) { return sys->frames; }

picture_t *Filter(filter_t *f, picture_t *cur)
{
    struct filter_sys_t *sys = (struct filter_sys_t *)f->p_sys;
    if (IlActive(sys)) return IlDeint(f, sys, cur);
    return FilterPic(f, cur);
}

picture_t *FilterPic(filter_t *f, picture_t *cur)
{
    struct filter_sys_t *sys = (struct filter_sys_t *)f->p_sys;
    sys->frames.in++;
#ifdef __APPLE__
    if (CvpxOn(sys)) return FilterCvpx(f, sys, cur);
#endif
    if (DownloadOn(sys) && !IlFeeding(sys)) {        /* our own converter in front, so our extra pictures reach the static chain intact */
        cur = Download(sys, cur);
        if (!cur) return NULL;
    }
    if (PaceK(sys) <= 1 || (!Eng(sys) && !PcOn(sys))) { sys->frames.out++; return cur; }
    if (IlSteppedAside(sys)) return IlAside(f, sys, cur, NULL);   /* interlaced input (IlMeasure): the pictures as they are */
    PaceMeasure(f, sys, cur->date);
    if (sys->frames.in % FULLSCREEN_EVERY == 0) PaceFullscreen(f, sys);

    /* what the engine reads: cur itself, or for hardware formats a CPU copy of its surface */
    picture_t *work = cur;
    if (Hw(sys)) {
        work = IlTakeWork(sys);   /* our own picture: its CPU copy is at hand (ours from here) */
        if (!work) work = HwIn(f, sys, cur);
        if (!work) {
            WorkerIdle(sys, false);
            if (HwFailed(sys)) {   /* for good: pass-through (decided on the first picture, so nothing is held) */
                sys->frames.out++;
                return cur;
            }
            /* this surface could not be read: show the real frame held so far, then start the pair over */
            picture_t *p = sys->frames.prev;
            sys->frames.prev = cur;
            HeldRestart(sys, cur->date);   /* held frames start over too */
            if (Eng(sys)) pm_engine_forget(Eng(sys));
            sys->frames.restarts++;
            if (p) { p->p_next = NULL; sys->frames.out++; }
            return p;
        }
    }

    IlMeasure(f, sys, cur, work);        /* interlaced input: measured in the picture, the first frames */
    picture_t *taken;
    if (IlTakeOver(f, sys, cur, work, &taken)) return taken;
    if (IlSteppedAside(sys)) return IlAside(f, sys, cur, work);
    ContentMeasure(f, sys, cur, work);   /* before the held-frame step: repeats are part of what is measured */

    if (HeldFollowClass(f, sys) && sys->frames.prev) picture_Release(PrevTake(sys));   /* measured as drawn: the pairs lag from this frame on; a still showed it already */
    const bool async = WorkerOn(sys) && OutStages() > 0 && !PcZeroCopy(sys) && !HeldLagging(sys);
    if (HeldLagging(sys) && !PcOn(sys)) {
        WorkerIdle(sys, false);
        picture_t *pre = sys->frames.prev;   /* the switch above: the frame still waiting goes out alone (its pair restarts) */
        sys->frames.prev = NULL;
        /* the worker too, where pushmpc_out can wait for its pictures (as above) */
        picture_t *r = LagFilter(f, sys, cur, work, WorkerOn(sys) && OutStages() > 0 && !PcZeroCopy(sys));
        if (pre) { pre->p_next = r; sys->frames.out++; sys->frames.restarts++; r = pre; }
        return r;
    }
    if (async || PcOn(sys)) {     /* pushcore always runs through jobs (inline when there is no worker) */
        /* worker mode: the previous job has had most of a frame interval; its last picture may still be on its way
         * (VLC asks for the next source frame while that picture is queued as "next"), so wait for it to finish */
        WorkerIdle(sys, false);
        const bool reloaded = PcContent(f, sys);   /* the measured class to pushcore's Auto (no job in flight now) */
        if (PcLagging(sys)) return PcLagFilter(f, sys, cur, work, reloaded);
        int span, hc;                               /* held frames: a repeat waits (HeldStep) */
        picture_t *still;
        if (HeldStep(sys, cur, work, &span, &hc, &still)) { for (picture_t *p = still; p; p = p->p_next) sys->frames.out++; return still; }
        picture_t *prev = sys->frames.prev;
        sys->frames.prev = cur;
        const mtime_t dt = prev ? cur->date - prev->date : 0;
        const bool contiguous = !reloaded && (hc >= 0 ? hc != 0 : prev && PaceFollows(sys, dt));
        picture_t *src = work == cur ? picture_Hold(cur) : work;
        pm_job *j = JobNew(src, contiguous);
        if (!j) {
            picture_Release(src);
            if (prev) { sys->frames.out++; prev->p_next = NULL; }
            return prev;
        }
        picture_t *head = prev;
        if (prev && contiguous) {
            prev->p_next = NULL;
            JobReal(j, prev);
            JobFillPair(f, sys, j, prev, dt, span, async, prev);
        } else if (prev) {
            sys->frames.restarts++;
            prev->p_next = NULL;
        }
        if (async) Submit(sys, j);
        else {
            RunJob(sys, j);
            /* inline: a hardware picture whose upload failed is taken out of the list */
            for (int i = 0; i < j->n && Hw(sys); i++) {
                if (!j->failed[i]) continue;
                for (picture_t *p = head; p && p->p_next; p = p->p_next)
                    if (p->p_next == j->outs[i]) {
                        p->p_next = j->outs[i]->p_next;
                        j->outs[i]->p_next = NULL;
                        picture_Release(j->outs[i]);   /* the list's reference; the job keeps its own */
                        break;
                    }
            }
            JobRelease(j);
        }
        if (!prev) return NULL;
        for (picture_t *p = head; p; p = p->p_next) sys->frames.out++;
        return head;
    }
    WorkerIdle(sys, false);     /* synchronous mode below; the engine must not be shared */

    int span, hc;                                 /* held frames: a repeat waits (HeldStep) */
    picture_t *still;
    if (HeldStep(sys, cur, work, &span, &hc, &still)) { for (picture_t *p = still; p; p = p->p_next) sys->frames.out++; return still; }
    picture_t *prev = sys->frames.prev;
    sys->frames.prev = cur;
    mtime_t dt = prev ? cur->date - prev->date : 0;
    const bool contiguous = hc >= 0 ? hc != 0 : prev && PaceFollows(sys, dt);
    char err[160] = "";
    const int pushed = EnginePush(sys, work, contiguous, err, sizeof(err));
    if (work != cur) picture_Release(work);        /* the engine keeps its own copy */
    if (pushed != 0) {
        msg_Warn(f, "engine: %s", err);
        pm_engine_forget(Eng(sys));
    }
    if (!prev) return NULL;                       /* the first frame waits for its successor */
    if (!contiguous) {                            /* a gap or a step back: the real frame alone, the pair restarts */
        sys->frames.restarts++;
        sys->frames.out++;
        return prev;
    }

    /* the real frame first, untouched */
    prev->p_next = NULL;
    sys->frames.out++;
    if (pm_engine_have_pair(Eng(sys))) GeneratePair(f, sys, prev, dt, span, prev);
    return prev;
}

void Flush(filter_t *f)
{
    struct filter_sys_t *sys = (struct filter_sys_t *)f->p_sys;
    WorkerIdle(sys, true);
    if (sys->frames.prev) { picture_Release(sys->frames.prev); sys->frames.prev = NULL; }
    HeldReset(sys);   /* held frames: the repeats waiting are dropped */
    LagDrop(sys);
    PcLagDrop(sys);
    ContentRestart(sys);            /* the detector's window starts over (its decision stays) */
    IlFlush(sys);
    if (Eng(sys)) pm_engine_forget(Eng(sys));
    PcFlush(sys);
    DownloadFlush(sys);
#ifdef __APPLE__
    CvpxFlush(sys);
#endif
}
