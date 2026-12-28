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
    if (sys->set) { UserSetLook(f, sys->set); pm_shown_look(sys->set); }
    StatusRate(PaceFps(sys) * PaceK(sys));
    sys->frames.asked = mdate();
    picture_t *out = IlActive(sys) ? IlDeint(f, sys, cur) : FilterPic(f, cur);
    sys->frames.left = mdate();
    return out;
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
    if (Hw(sys)) HwOpen(f, sys, cur);
    /* pushcore also at x1: only its pushes look at what the user changed, and a file may go back to more pictures */
    if (!PcOn(sys) && ((!PaceMakes(sys) && !GrainOn(sys)) || !Eng(sys))) { sys->frames.out++; return cur; }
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
            /* this surface could not be read: show the real frames held so far, then start the pair over */
            picture_t *p = sys->frames.prev, *w = GrainTake(sys);
            sys->frames.prev = cur;
            HeldRestart(sys, cur->date);   /* held frames start over too */
            if (Eng(sys)) pm_engine_forget(Eng(sys));
            sys->frames.restarts++;
            if (w) sys->frames.out++;
            if (p) { p->p_next = w; sys->frames.out++; }
            return p ? p : w;
        }
    }

    IlMeasure(f, sys, cur, work);        /* interlaced input: measured in the picture, the first frames */
    picture_t *taken;
    if (IlTakeOver(f, sys, cur, work, &taken)) return taken;
    if (IlSteppedAside(sys)) return IlAside(f, sys, cur, work);
    if (GrainOn(sys)) GrainAhead(f, sys, cur, work);
    if (PcOn(sys) || PaceMakes(sys)) ContentMeasure(f, sys, cur, work);   /* before the held-frame step: repeats are part of what is measured */
    if (GrainOn(sys)) {                  /* from here on it is the picture before, without its grain */
        if (!GrainNext(f, sys, &cur, &work)) return NULL;
        if (!PaceMakes(sys)) return GrainAlone(sys, cur, work);
    }

    const bool async = WorkerOn(sys) && OutStages() > 0 && !PcZeroCopy(sys);
    if (async || PcOn(sys)) {     /* pushcore always runs through jobs (inline when there is no worker) */
        /* worker mode: the previous job has had most of a frame interval; its last picture may still be on its way
         * (VLC asks for the next source frame while that picture is queued as "next"), so wait for it to finish */
        WorkerIdle(sys, false);
        PcContent(f, sys);   /* the measured class to pushcore's Auto (no job in flight now) */
        PcPair(f, sys, cur);
        PaceNext(f, sys, cur);
        if (PcLagging(sys)) return PcLagFilter(f, sys, cur, work);
        int span, hc;                               /* held frames: a repeat waits (HeldStep) */
        picture_t *still;
        if (HeldStep(sys, cur, work, &span, &hc, &still)) { for (picture_t *p = still; p; p = p->p_next) sys->frames.out++; return still; }
        picture_t *prev = sys->frames.prev;
        sys->frames.prev = cur;
        const mtime_t dt = prev ? cur->date - prev->date : 0;
        const bool contiguous = hc >= 0 ? hc != 0 : prev && PaceFollows(sys, dt);
        picture_t *src = work == cur ? picture_Hold(cur) : work;
        pm_job *j = JobNew(src, contiguous);
        if (!j) {
            picture_Release(src);
            if (prev) { sys->frames.out++; prev->p_next = NULL; }
            return prev;
        }
        const mtime_t since = sys->frames.left > sys->worker.last ? sys->frames.left : sys->worker.last;
        j->idle = sys->frames.asked > since ? sys->frames.asked - since : 0;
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
            /* inline: a picture that is not in (its upload failed, or pushcore did not deliver it) is taken out of the list */
            for (int i = 0; i < j->n; i++) {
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
    PaceNext(f, sys, cur);

    int span, hc;                                 /* held frames: a repeat waits (HeldStep) */
    picture_t *still;
    if (HeldStep(sys, cur, work, &span, &hc, &still)) { for (picture_t *p = still; p; p = p->p_next) sys->frames.out++; return still; }
    picture_t *prev = sys->frames.prev;
    sys->frames.prev = cur;
    mtime_t dt = prev ? cur->date - prev->date : 0;
    const bool contiguous = hc >= 0 ? hc != 0 : prev && PaceFollows(sys, dt);
    const mtime_t begun = mdate();
    const bool makes = PaceK(sys) > 1;
    const bool pushed = EnginePush(sys, work, contiguous, makes);
    if (work != cur) picture_Release(work);        /* the engine keeps its own copy */
    if (!prev) return NULL;                       /* the first frame waits for its successor */
    if (!contiguous) {                            /* a gap or a step back: the real frame alone, the pair restarts */
        sys->frames.restarts++;
        sys->frames.out++;
        return prev;
    }

    /* the real frame first, untouched */
    prev->p_next = NULL;
    sys->frames.out++;
    if (makes ? pm_engine_have_pair(Eng(sys)) != 0 : pushed) GeneratePair(f, sys, prev, dt, span, prev, begun);
    return prev;
}

void Flush(filter_t *f)
{
    struct filter_sys_t *sys = (struct filter_sys_t *)f->p_sys;
    WorkerIdle(sys, true);
    RegForget(sys);
    if (sys->frames.prev) { picture_Release(sys->frames.prev); sys->frames.prev = NULL; }
    GrainFlush(sys);
    HeldReset(sys);   /* held frames: the repeats waiting are dropped */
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
