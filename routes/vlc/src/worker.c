/*
 * worker.c: generation. A job runs on the worker thread (one at a time, in order: the engine keeps the pair state) or
 * in line; the pictures between two source frames are made here for both.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

/* where generated picture i is written (hardware formats: a CPU picture, then uploaded into the job's surface) */
picture_t *JobDst(pm_job *j, int i) { return j->stage[i] ? j->stage[i] : j->outs[i]; }
/* one job: push the newest source frame, then make the job's pictures in display order */
void RunJob(struct filter_sys_t *sys, pm_job *j)
{
    char err[200];
    if (PcOn(sys)) PcRunJob(sys, j);
    else {
        bool advanced = true;
        if (j->lag) advanced = LagAdvance(sys, j, err, sizeof(err));   /* lagged (LagFilter): the checked frame's repair, then its pair advances */
        else if (EnginePush(sys, j->src, j->contiguous, err, sizeof(err)) != 0)
            pm_engine_forget(Eng(sys));
        /* a failed advance leaves the previous pair: nothing from it (the real frame stands in) */
        const bool pair = advanced && (!j->lag || j->contiguous) && pm_engine_have_pair(Eng(sys));
        for (int i = 0; i < j->n; i++) {
            if (JobStopped(j, false) || !pair) break;
            if (HwZeroCopy(sys)) {           /* straight into the output surface */
                if (EngineGenerateHw(sys, j->t[i], j->outs[i]) != 0) JobFail(j, i);
            } else {
                pm_yuv_out dst;
                PlanesOut(JobDst(j, i), WorkFormat(sys), WorkBps(sys), &dst);
                pm_engine_generate(Eng(sys), j->t[i], &dst);
                JobUpload(sys, j, i);
            }
            JobDone(j, i + 1);
        }
    }
    JobFinish(j);
}

static void *Worker(void *data)
{
    struct filter_sys_t *sys = data;
    for (;;) {
        vlc_mutex_lock(&sys->worker.lock);
        while (!sys->worker.queued && !sys->worker.exit)
            vlc_cond_wait(&sys->worker.cond, &sys->worker.lock);
        if (sys->worker.exit && !sys->worker.queued) { vlc_mutex_unlock(&sys->worker.lock); break; }
        pm_job *j = sys->worker.queued;
        sys->worker.queued = NULL;
        vlc_mutex_unlock(&sys->worker.lock);
        RunJob(sys, j);
        JobRelease(j);          /* the worker's reference */
    }
    return NULL;
}

void WorkerStart(struct filter_sys_t *sys)
{
    vlc_mutex_init(&sys->worker.lock);
    vlc_cond_init(&sys->worker.cond);
    if (vlc_clone(&sys->worker.thread, Worker, sys, VLC_THREAD_PRIORITY_VIDEO) == 0) sys->worker.on = true;
    else { vlc_cond_destroy(&sys->worker.cond); vlc_mutex_destroy(&sys->worker.lock); }
}
void WorkerStop(struct filter_sys_t *sys)
{
    if (!sys->worker.on) return;
    vlc_mutex_lock(&sys->worker.lock);
    sys->worker.exit = true;
    vlc_cond_signal(&sys->worker.cond);
    vlc_mutex_unlock(&sys->worker.lock);
    vlc_join(sys->worker.thread, NULL);
    vlc_cond_destroy(&sys->worker.cond);
    vlc_mutex_destroy(&sys->worker.lock);
}
bool WorkerOn(const struct filter_sys_t *sys) { return sys->worker.on; }
void WorkerCounts(const struct filter_sys_t *sys, uint64_t *jobs, uint64_t *cancelled)
{
    *jobs = sys->worker.async_jobs;
    *cancelled = sys->worker.cancelled;
}

/* wait until the worker is idle (cancelling what is left of the last job when cancel is set) */
void WorkerIdle(struct filter_sys_t *sys, bool cancel)
{
    if (!sys->worker.on) return;
    vlc_mutex_lock(&sys->worker.lock);
    pm_job *q = sys->worker.queued;
    sys->worker.queued = NULL;
    vlc_mutex_unlock(&sys->worker.lock);
    if (q) {                    /* never started: finish it as empty, but a lag job here (its pair already left the queue) */
        if (q->lag && !cancel) RunJob(sys, q);
        JobFinish(q);
        JobRelease(q);
    }
    pm_job *a = sys->worker.active;
    if (!a) return;
    if (JobCancelWait(a, cancel)) sys->worker.cancelled++;
    JobRelease(a);
    sys->worker.active = NULL;
}

void Submit(struct filter_sys_t *sys, pm_job *j)
{
    JobHold(j);                 /* the worker's reference */
    sys->worker.active = j;            /* the filter's reference (from JobNew) */
    vlc_mutex_lock(&sys->worker.lock);
    sys->worker.queued = j;
    vlc_cond_signal(&sys->worker.cond);
    vlc_mutex_unlock(&sys->worker.lock);
    sys->worker.async_jobs++;
}

picture_t *JobFillPair(filter_t *f, struct filter_sys_t *sys, pm_job *j, picture_t *a, mtime_t dt, int span, bool async, picture_t *tail)
{
    const int k = PaceK(sys);
    for (int i = 0; i < k * span - 1 && i < PM_JOB_MAX; i++) {
        picture_t *o = NewOut(f, sys);
        if (!o) break;
        picture_t *st = NULL;
        if (Hw(sys) && !HwZeroCopy(sys) && !(st = pm_hw_cpu_picture(Hw(sys)))) { picture_Release(o); break; }
        picture_CopyProperties(o, a);
        o->date = a->date + dt * (i + 1) / (k * span);
        o->b_force = false;
        o->p_next = NULL;
        JobAdd(j, o, st, (float)(i + 1) / (float)(k * span));
        if (async) {                        /* pushmpc_out waits for j->done >= i + 1 */
            JobHold(j);
            RegAdd(o, j, i + 1);
        }                                   /* inline: nobody takes the entry, so none (it would hold the pool) */
        tail->p_next = o;
        tail = o;
        FramesGenerated(sys);
    }
    return tail;
}
picture_t *GeneratePair(filter_t *f, struct filter_sys_t *sys, picture_t *a, mtime_t dt, int span, picture_t *tail)
{
    const int k = PaceK(sys);
    for (int j = 1; j < k * span; j++) {
        picture_t *o = NewOut(f, sys);
        if (!o) break;
        picture_t *dstpic = o;
        picture_CopyProperties(o, a);
        const float t = (float)j / (float)(k * span);
        if (HwZeroCopy(sys)) {           /* straight into the output surface */
            if (EngineGenerateHw(sys, t, o) != 0) { HwUploadFailed(sys); picture_Release(o); continue; }
        } else {
            if (Hw(sys) && !(dstpic = pm_hw_cpu_picture(Hw(sys)))) { picture_Release(o); break; }
            pm_yuv_out dst;
            PlanesOut(dstpic, WorkFormat(sys), WorkBps(sys), &dst);
            pm_engine_generate(Eng(sys), t, &dst);
        }
        if (dstpic != o) {
            const int up = pm_hw_upload(Hw(sys), dstpic, o);
            picture_Release(dstpic);
            if (up != 0) { HwUploadFailed(sys); picture_Release(o); continue; }
        }
        o->date = a->date + dt * j / (k * span);
        o->b_force = false;
        o->p_next = NULL;
        RegAdd(o, NULL, 0);
        tail->p_next = o;
        tail = o;
        FramesOut(sys, 1);
        FramesGenerated(sys);
    }
    return tail;
}
