/*
 * pm_lent.h: what an engine has of the player's while one of its calls has not come back (pmeng.h PMENG_STUCK): references of our own, freed by whoever comes second, the filter that keeps
 * them or the engine's thread that says the call is back. So neither has to outlive the other. C, FFmpeg's libavutil alone.
 */
#ifndef PM_LENT_H
#define PM_LENT_H
#include <stdatomic.h>
#include "libavutil/buffer.h"
#include "libavutil/frame.h"
#include "libavutil/log.h"
#include "libavutil/mem.h"

enum { LENT_NOTHING, LENT_KEPT, LENT_BACK, LENT_MOST = 6 };   /* the picture of the call, the buffer it is read from, and the decoder's own the filter still has whole (PM_SURFACES) */
typedef struct Lent {
    atomic_int is;
    int n;
    AVFrame *f[LENT_MOST];
    AVBufferRef *pool;            /* the output's, which holds the device */
} Lent;

static Lent *lent_new(void)
{
    Lent *l = av_mallocz(sizeof(*l));
    if (l)
        atomic_init(&l->is, LENT_NOTHING);
    return l;
}
static void lent_free(Lent *l)
{
    while (l->n > 0)
        av_frame_free(&l->f[--l->n]);
    av_buffer_unref(&l->pool);
    av_free(l);
}
static void lent_keep(Lent *l, const AVFrame *f)
{
    if (f && f->buf[0] && l->n < LENT_MOST && (l->f[l->n] = av_frame_clone(f)))
        l->n++;
}

/* all is in it: from here on it is the engine's thread that frees it, or nobody if the call never comes back; at once if it was first */
static void lent_kept(Lent *l)
{
    if (atomic_exchange(&l->is, LENT_KEPT) == LENT_BACK)
        lent_free(l);
}
/* pmeng_api.lent's back: the call has come back and its engine is gone. On the engine's thread, the filter may be long gone */
static void lent_back(void *its)
{
    Lent *l = its;
    if (atomic_exchange(&l->is, LENT_BACK) != LENT_KEPT)
        return;
    av_log(NULL, AV_LOG_VERBOSE, "pushmpc: a call of the engine came back: %d pictures it had are free again\n", l->n);
    lent_free(l);
}
#endif
