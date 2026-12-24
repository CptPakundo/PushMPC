/*
 * output_stage.c: pushmpc_out, the filter of the interactive chain that hands the generated pictures on.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"
#include "../../../logic/measure/pacing.h"   /* the one pacing record of every route */

typedef struct { uint64_t copied, passed, failed, late; pm_pacing_run pacing; bool opaque; mtime_t last; } out_sys_t;

/* the picture to show for p; gen: a generated one; made: when it was made (one that came in time) */
static picture_t *HandOut(filter_t *f, out_sys_t *s, picture_t *p, bool *gen, mtime_t *made)
{
    pm_job *job; int idx = 0;
    if (!RegTake(p, &job, &idx)) { s->passed++; return p; }
    const picture_t *from = p;
    *gen = true;
    if (job) {                            /* worker mode: wait for this picture, at most until its display time */
        const mtime_t t0 = mdate();
        const mtime_t deadline = p->date > t0 ? p->date : t0;
        if (!JobWait(job, idx, deadline, made)) { from = job->real; s->late++; *gen = false; }  /* not made in time (or not uploaded): the real frame instead */
    }
    if (s->opaque) {                      /* hardware surfaces (our own pool): no copy; a stand-in shares the real frame's */
        picture_t *o = p;
        if (from != p && (o = picture_Clone(job->real)) != NULL) { picture_CopyProperties(o, p); picture_Release(p); }
        else if (!o) o = p;
        if (job) JobRelease(job);
        s->copied++;
        return o;
    }
    picture_t *o = filter_NewPicture(f);  /* the last interactive filter allocates from the vout's private pool */
    if (!o) { s->failed++; if (job) JobRelease(job); return p; }
    picture_Copy(o, from);                /* pixels and properties */
    o->date = p->date;
    picture_Release(p);
    if (job) JobRelease(job);
    s->copied++;
    return o;
}

static picture_t *FilterOut(filter_t *f, picture_t *p)
{
    out_sys_t *s = (out_sys_t *)f->p_sys;
    const mtime_t due = p->date, asked = mdate();   /* us; a picture's date is on mdate's clock */
    mtime_t made = 0;
    bool gen = false;
    picture_t *o = HandOut(f, s, p, &gen, &made);
    if (due != s->last) StatusNext(gen);             /* the same one again (a pause): no new picture */
    s->last = due;
    pm_pacing_note(&s->pacing, (pm_pacing){ .due = due * 10, .asked = asked * 10, .ready = made * 10, .handoff = mdate() * 10 });
    return o;
}

int OpenOut(vlc_object_t *obj)
{
    filter_t *f = (filter_t *)obj;
    const vlc_chroma_description_t *d = vlc_fourcc_GetChromaDescription(f->fmt_in.video.i_chroma);
    int hwbits;
    bool opaque = pm_hw_chroma(f->fmt_in.video.i_chroma, &hwbits);   /* VA-API / VDPAU: passed on, not copied */
#ifdef __APPLE__
    /* CVPX pictures (the zero-copy VideoToolbox path hands them on as they are): passed on too. Refusing them would make
     * VLC's "chain" fallback put a CVPX -> software converter in front of this stage and the vout */
    if (pm_cvpx_bits(f->fmt_in.video.i_chroma)) opaque = true;
#endif
    /* D3D11 pictures (the zero-copy path, and the static filter passing them through at x1): passed on as they are; a
     * refusal could make VLC convert them to the CPU around this stage */
    if (f->fmt_in.video.i_chroma == VLC_CODEC_D3D11_OPAQUE || f->fmt_in.video.i_chroma == VLC_CODEC_D3D11_OPAQUE_10B) opaque = true;
    if ((!opaque && (!d || d->plane_count == 0)) || f->fmt_in.video.i_chroma != f->fmt_out.video.i_chroma)
        return VLC_EGENERIC;
    out_sys_t *s = calloc(1, sizeof(*s));
    if (!s) return VLC_ENOMEM;
    f->p_sys = (void *)s;
    s->opaque = opaque;
    f->pf_video_filter = FilterOut;
    OutStageAdd(1);
    msg_Dbg(f, "PushMPC output stage on %4.4s", (const char *)&f->fmt_in.video.i_chroma);
    return VLC_SUCCESS;
}

void CloseOut(vlc_object_t *obj)
{
    filter_t *f = (filter_t *)obj;
    out_sys_t *s = (out_sys_t *)f->p_sys;
    OutStageAdd(-1);
    char pacing[320];
    pm_pacing_text(&s->pacing, pacing, sizeof(pacing));
    msg_Info(f, "PushMPC output stage: copied=%" PRIu64 " passed=%" PRIu64 " failed=%" PRIu64 " not ready=%" PRIu64 "; %s", s->copied, s->passed, s->failed, s->late, pacing);
    free(s);
}
