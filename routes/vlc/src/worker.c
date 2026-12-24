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
    if (PcOn(sys)) PcRunJob(sys, j);
    else {
        const mtime_t begun = mdate();
        int64_t due[PM_JOB_MAX], there[PM_JOB_MAX];
        for (int i = 0; i < j->n; i++) due[i] = j->outs[i]->date;   /* before one is in: from then on it is the output stage's too */
        const mtime_t span = j->n > 0 && j->real ? (due[j->n - 1] - j->real->date) * (j->n + 1) / j->n : 0;   /* the pair's own, from its real picture to the next */
        int in = 0;
        const bool pushed_ok = EnginePush(sys, j->src, j->contiguous && j->n > 0);   /* no pair, so no motion is searched, where nothing is made between two pictures */
        const mtime_t pushed = mdate();
        const bool pair = pm_engine_have_pair(Eng(sys));
        const mtime_t deadline = j->n > 0 ? j->outs[j->n - 1]->date : 0;   /* past it none of them is shown any more, so none is made (as on the core, pushcore_path.c) */
        for (int i = 0; i < j->n; i++) {
            if (JobStopped(j, false) || !pair || mdate() > deadline) break;
            if (HwZeroCopy(sys)) {           /* straight into the output surface */
                if (EngineGenerateHw(sys, j->t[i], j->outs[i]) != 0) JobFail(j, i);
            } else {
                pm_yuv_out dst;
                PlanesOut(JobDst(j, i), WorkFormat(sys), WorkBps(sys), &dst);
                if (pm_engine_generate(Eng(sys), j->t[i], &dst) != 0) JobFail(j, i);
                else JobUpload(sys, j, i);
            }
            there[in++] = mdate();
            JobDone(j, i + 1);
        }
        const mtime_t done = mdate();
        /* the work of the whole pair, also where only so many were made in its time: a job cut short would always fit. None made, since the worker came to it too late: nobody
         * knows it (-1), but for a motion that took all of the pair's time by itself */
        const mtime_t motion = pushed - begun;
        const double work = in ? (double)motion + (double)(done - pushed) * j->n / in : j->n > 0 && motion <= span ? -1 : (double)motion;
        if ((pair || (pushed_ok && j->contiguous && !j->n)) && !JobStopped(j, false)) {   /* a seek says nothing; what was not made any more is late too */
            for (; in < j->n; in++) there[in] = done > due[in] ? done : due[in] + 1;
            if (!in && j->real) { there[0] = done; due[0] = done > j->real->date ? done : j->real->date; in = 1; }   /* no added pictures: the real one went out as it was */
            pm_engine_came(Eng(sys), due, there, in, work / 1000.0);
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

/* wait until the worker has done what it was given. cancel (a seek): a job it has not begun falls away, and so does what is left of the one it is at. Without it
 * nothing does, however late the worker comes to it: the engine would miss that picture, and the pairs on both sides of it with it */
void WorkerIdle(struct filter_sys_t *sys, bool cancel)
{
    if (!sys->worker.on) return;
    if (cancel) {
        vlc_mutex_lock(&sys->worker.lock);
        pm_job *q = sys->worker.queued;
        sys->worker.queued = NULL;
        vlc_mutex_unlock(&sys->worker.lock);
        if (q) {                    /* never started: finish it as empty */
            JobFinish(q);
            JobRelease(q);
        }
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
            RegAdd(sys, o, j, i + 1);
        }                                   /* inline: nobody takes the entry, so none (it would hold the pool) */
        tail->p_next = o;
        tail = o;
        FramesGenerated(sys);
    }
    return tail;
}
picture_t *GeneratePair(filter_t *f, struct filter_sys_t *sys, picture_t *a, mtime_t dt, int span, picture_t *tail, mtime_t begun)
{
    const int k = PaceK(sys);
    int64_t due[PM_JOB_MAX], there[PM_JOB_MAX];
    int in = 0;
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
            if (pm_engine_generate(Eng(sys), t, &dst) != 0) { if (dstpic != o) picture_Release(dstpic); picture_Release(o); continue; }
        }
        if (dstpic != o) {
            const int up = pm_hw_upload(Hw(sys), dstpic, o);
            picture_Release(dstpic);
            if (up != 0) { HwUploadFailed(sys); picture_Release(o); continue; }
        }
        o->date = a->date + dt * j / (k * span);
        o->b_force = false;
        o->p_next = NULL;
        RegAdd(sys, o, NULL, 0);
        tail->p_next = o;
        tail = o;
        FramesOut(sys, 1);
        FramesGenerated(sys);
        if (in < PM_JOB_MAX) { due[in] = o->date; there[in++] = mdate(); }
    }
    if (!in) { there[0] = mdate(); due[0] = there[0] > a->date ? there[0] : a->date; in = 1; }   /* no added pictures: the real one goes out as it was */
    pm_engine_came(Eng(sys), due, there, in, (double)(there[in - 1] - begun) / 1000.0);
    return tail;
}
