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

pm_job *JobNew(picture_t *src, bool contiguous)
{
    pm_job *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    vlc_mutex_init(&j->lock);
    vlc_cond_init(&j->cond);
    j->refs = 1;
    j->src = src; j->contiguous = contiguous;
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
    for (int i = j->done; i < n; i++) j->in[i] = mdate();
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
bool JobWait(pm_job *job, int idx, mtime_t deadline, mtime_t *in)
{
    vlc_mutex_lock(&job->lock);
    while (job->done < idx && !job->finished)
        if (vlc_cond_timedwait(&job->cond, &job->lock, deadline)) break;
    const bool ready = job->done >= idx && !job->failed[idx - 1];
    if (ready) *in = job->in[idx - 1];
    vlc_mutex_unlock(&job->lock);
    return ready;
}

/* Generated pictures on their way to pushmpc_out, by their address: a ring with one entry for each address, the newest. An address comes again as soon as its
 * picture is given back, and the entry of another picture there would have the stage show one that is not made yet. While no stage is there nothing is entered,
 * and nothing stays when the last one goes, or of a film when it is flushed (a seek; VLC has let go of all its pictures by then): an entry holds its job, and that
 * its pictures, a decoder's own surfaces among them. */
typedef struct { picture_t *pic; pm_job *job; int idx; const void *film; } reg_entry;
enum { REG = 512 };
static vlc_mutex_t reg_lock = VLC_STATIC_MUTEX;
static reg_entry reg[REG];
static unsigned reg_next;
static int out_stages;          /* pushmpc_out instances alive: the worker mode needs one */
static pm_job *RegDrop(reg_entry *e) { pm_job *j = e->job; *e = (reg_entry){ 0 }; return j; }   /* reg_lock held; the job is the caller's to release, without it */
static reg_entry *RegOf(const picture_t *p) { for (int i = 0; i < REG; i++) if (reg[i].pic == p) return &reg[i]; return NULL; }
void RegAdd(const void *film, picture_t *p, pm_job *job, int idx)
{
    pm_job *old[2] = { job, NULL };
    vlc_mutex_lock(&reg_lock);
    if (out_stages > 0) {
        reg_entry *same = RegOf(p), *e = &reg[reg_next++ % REG];
        old[0] = same ? RegDrop(same) : NULL;
        old[1] = RegDrop(e);        /* the oldest: pushmpc_out never took it (a seek dropped the picture) */
        *e = (reg_entry){ p, job, idx, film };
    }
    vlc_mutex_unlock(&reg_lock);
    for (int i = 0; i < 2; i++) if (old[i]) JobRelease(old[i]);
}
bool RegTake(picture_t *p, pm_job **job, int *idx)
{
    *job = NULL;
    vlc_mutex_lock(&reg_lock);
    reg_entry *e = RegOf(p);
    if (e) { *idx = e->idx; *job = RegDrop(e); }
    vlc_mutex_unlock(&reg_lock);
    return e != NULL;
}
/* a flush of film: its entries go; stages: so many come or go, and with the last one everybody's go */
static void RegGive(const void *film, int stages)
{
    pm_job *left[REG];
    int held = 0;
    vlc_mutex_lock(&reg_lock);
    out_stages += stages;
    for (int i = 0; i < REG; i++) if ((out_stages <= 0 || (film && reg[i].film == film)) && (left[held] = RegDrop(&reg[i])) != NULL) held++;
    vlc_mutex_unlock(&reg_lock);
    while (held) JobRelease(left[--held]);
}
void RegForget(const void *film) { RegGive(film, 0); }
void OutStageAdd(int n) { RegGive(NULL, n); }
int OutStages(void) { vlc_mutex_lock(&reg_lock); int n = out_stages; vlc_mutex_unlock(&reg_lock); return n; }

