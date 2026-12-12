/*
 * job.c: one source frame's generated pictures on their way from the worker to pushmpc_out. The only file that writes a
 * job's fields (the pictures of a job are filled by the engine, the job's books here).
 *
 * With pushmpc_out in the interactive chain, the static filter returns the real frame plus k - 1 still-empty
 * pictures at once; a worker thread fills them in display order, and pushmpc_out, which runs for each picture just
 * before it is shown, waits until that picture is filled (at most until its display time; if it is not ready by
 * then, the real frame is shown in its place). So generated frame j has j/k of the frame interval to be made, instead
 * of everything having to be ready before VLC's video thread may go on.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

static pm_job *JobAlloc(void)
{
    pm_job *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    vlc_mutex_init(&j->lock);
    vlc_cond_init(&j->cond);
    j->refs = 1;
    return j;
}
pm_job *JobNew(picture_t *src, bool contiguous)
{
    pm_job *j = JobAlloc();
    if (j) { j->src = src; j->contiguous = contiguous; }
    return j;
}
pm_job *JobNewLag(bool advance, bool contiguous)
{
    pm_job *j = JobAlloc();
    if (j) { j->lag = true; j->advance = advance; j->contiguous = contiguous; }
    return j;
}
void JobHold(pm_job *j) { vlc_mutex_lock(&j->lock); j->refs++; vlc_mutex_unlock(&j->lock); }
void JobRelease(pm_job *j)
{
    vlc_mutex_lock(&j->lock);
    const int left = --j->refs;
    vlc_mutex_unlock(&j->lock);
    if (left) return;
    for (int i = 0; i < j->n; i++) {
        if (j->outs[i]) picture_Release(j->outs[i]);
        if (j->stage[i]) picture_Release(j->stage[i]);
    }
    if (j->src) picture_Release(j->src);
    if (j->real) picture_Release(j->real);
    vlc_cond_destroy(&j->cond);
    vlc_mutex_destroy(&j->lock);
    free(j);
}
void JobReal(pm_job *j, picture_t *real) { j->real = picture_Hold(real); }
void JobAdd(pm_job *j, picture_t *out, picture_t *stage, float t)
{
    j->outs[j->n] = picture_Hold(out);       /* the worker writes into it */
    j->stage[j->n] = stage;
    j->t[j->n] = t;
    j->n++;
}
void JobDone(pm_job *j, int n)
{
    vlc_mutex_lock(&j->lock);
    j->done = n;
    vlc_cond_broadcast(&j->cond);
    vlc_mutex_unlock(&j->lock);
}
void JobFail(pm_job *j, int i)
{
    vlc_mutex_lock(&j->lock);
    j->failed[i] = true;
    vlc_mutex_unlock(&j->lock);
}
void JobFinish(pm_job *j)
{
    vlc_mutex_lock(&j->lock);
    j->finished = true;
    vlc_cond_broadcast(&j->cond);
    vlc_mutex_unlock(&j->lock);
}
bool JobStopped(pm_job *j, bool all_done)
{
    vlc_mutex_lock(&j->lock);
    const bool stop = j->cancel || (all_done && j->done >= j->n);
    vlc_mutex_unlock(&j->lock);
    return stop;
}
bool JobCancelWait(pm_job *j, bool cancel)
{
    vlc_mutex_lock(&j->lock);
    const bool cut = cancel && !j->finished;
    if (cut) j->cancel = true;
    while (!j->finished)
        vlc_cond_wait(&j->cond, &j->lock);
    vlc_mutex_unlock(&j->lock);
    return cut;
}
bool JobWait(pm_job *job, int idx, mtime_t deadline, bool *waited)
{
    vlc_mutex_lock(&job->lock);
    *waited = job->done < idx;
    while (job->done < idx && !job->finished)
        if (vlc_cond_timedwait(&job->cond, &job->lock, deadline)) break;
    const bool ready = job->done >= idx && !job->failed[idx - 1];
    vlc_mutex_unlock(&job->lock);
    return ready;
}

/* generated pictures on their way to pushmpc_out (a ring; a stale entry only costs one needless copy) */
typedef struct { picture_t *pic; pm_job *job; int idx; } reg_entry;
static vlc_mutex_t reg_lock = VLC_STATIC_MUTEX;
static reg_entry reg[512];
static unsigned reg_next;
static int out_stages;          /* pushmpc_out instances alive: the worker mode needs one */
void RegAdd(picture_t *p, pm_job *job, int idx)
{
    vlc_mutex_lock(&reg_lock);
    reg_entry *e = &reg[reg_next++ % (sizeof(reg) / sizeof(reg[0]))];
    pm_job *old = e->job;
    e->pic = p; e->job = job; e->idx = idx;
    vlc_mutex_unlock(&reg_lock);
    if (old) JobRelease(old);   /* an entry pushmpc_out never took (a seek dropped the picture) */
}
bool RegTake(picture_t *p, pm_job **job, int *idx)
{
    bool hit = false;
    *job = NULL;
    vlc_mutex_lock(&reg_lock);
    for (size_t i = 0; i < sizeof(reg) / sizeof(reg[0]); i++)
        if (reg[i].pic == p) { *job = reg[i].job; *idx = reg[i].idx; reg[i].pic = NULL; reg[i].job = NULL; hit = true; break; }
    vlc_mutex_unlock(&reg_lock);
    return hit;
}
int OutStages(void) { vlc_mutex_lock(&reg_lock); int n = out_stages; vlc_mutex_unlock(&reg_lock); return n; }
void OutStageAdd(int n) { vlc_mutex_lock(&reg_lock); out_stages += n; vlc_mutex_unlock(&reg_lock); }
