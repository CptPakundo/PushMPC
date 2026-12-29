/*
 * cvpx_path.c: VideoToolbox pictures through the apple engine with no copy (macOS).
 *
 * Licence: GPL-3.0-or-later.
 */
#include "../../../base/env.h"   /* the one environment reader */
#include "adapter.h"

#ifdef __APPLE__
bool CvpxOn(const struct filter_sys_t *sys) { return sys->cvpx.eng != NULL; }
void CvpxFlush(struct filter_sys_t *sys) { if (sys->cvpx.eng) pm_cvpx_eng_forget(sys->cvpx.eng); }
/* VideoToolbox pictures through the apple engine with no copy: the real frame is VLC's own picture, the generated ones
 * are CVPX pictures that own the engine's CVPixelBuffers. A picture that fails the checks turns this off for good:
 * the frames then pass through unchanged (playback never breaks). */
picture_t *FilterCvpx(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    void *pb = NULL;
    if (!sys->cvpx.off) {
        const char *why = "";
        pb = pm_cvpx_in(cur, &f->fmt_in.video, &why);
        if (!pb) { sys->cvpx.off = true; msg_Warn(f, "PushMPC: CVPX zero copy stopped (%s): pass-through", why); }
    }
    if (sys->cvpx.off) {
        picture_t *p = PrevTake(sys);
        cur->p_next = NULL;
        if (p) { p->p_next = cur; FramesOut(sys, 2); return p; }
        FramesOut(sys, 1);
        return cur;
    }
    void *comb = IlMeter(f, sys, cur);
    if (comb) IlDecide(f, sys, pm_cvpx_comb_push(pb, comb));   /* interlaced input: the buffer's luma */
    if (IlSteppedAside(sys)) return IlAside(f, sys, cur, NULL);
    picture_t *prev = PrevSwap(sys, cur);
    const mtime_t dt = prev ? cur->date - prev->date : 0;
    const bool contiguous = prev && PaceFollows(sys, dt);
    void *gen[PM_K_MAX];   /* up to x16: 15 generated pictures per pair */
    int ngen = 0;
    bool pair = false;
    char err[200] = "";
    if (sys->watched) pm_cvpx_eng_film(sys->cvpx.eng, var_InheritFloat(f, "rate"), (int64_t)mdate() * 10, LogLine, f);
    if (pm_cvpx_eng_process(sys->cvpx.eng, pb, (int64_t)cur->date * 10, contiguous, gen, PM_K_MAX - 1, &ngen, &pair, err, sizeof(err)) != 0) {
        sys->cvpx.err++;
        msg_Warn(f, "PushMPC: apple engine: %s", err);   /* twice in a film at the most: then it rests */
        pm_cvpx_eng_forget(sys->cvpx.eng);
        ngen = 0;
    }
    if (!prev) { for (int i = 0; i < ngen; i++) pm_cvpx_release(gen[i]); return NULL; }
    picture_t *head = prev, *tail = prev;
    prev->p_next = NULL;
    FramesOut(sys, 1);
    if (!contiguous) FramesRestart(sys);
    for (int i = 0; i < ngen; i++) {
        if (!contiguous || !pair) { pm_cvpx_release(gen[i]); continue; }
        picture_t *o = pm_cvpx_out(&f->fmt_out.video, gen[i]);   /* owns gen[i] from here */
        if (!o) { PicsMissed(sys); continue; }
        picture_CopyProperties(o, prev);
        o->date = prev->date + dt * (i + 1) / PaceK(sys);
        o->b_force = false;
        o->p_next = NULL;
        tail->p_next = o;
        tail = o;
        FramesOut(sys, 1);
        FramesGenerated(sys);
        sys->cvpx.gen++;
    }
    return head;
}

/* VideoToolbox pictures with Apple's interpolation: zero copy when this VLC's CVPX layout is the tested one and
 * the apple engine runs here; else VLC's converter in front of the engine (one copy): also where film grain removal runs, whose pictures wait and are changed in memory (grain.c). Where it cannot,
 * nothing is given up for it, and the log and the app hear why */
int CvpxOpen(filter_t *f, struct filter_sys_t *sys, int *bits, char *swhy, size_t nwhy)
{
    const video_format_t *v = &f->fmt_in.video;
    int k = 0;
    const int cbits = pm_cvpx_bits(v->i_chroma);
    const int engine = (int)OptInt(VLC_OBJECT(f), CFG "engine", 0), smoother = (int)OptInt(VLC_OBJECT(f), CFG "smoother", PM_SMOOTHER_AUTO);
    const double zfps = (v->i_frame_rate && v->i_frame_rate_base) ? (double)v->i_frame_rate / v->i_frame_rate_base : 0.0;
    const pm_engine_cfg one = { .width = (int)v->i_visible_width, .height = (int)v->i_visible_height, .bits = cbits, .threads = (int)OptInt(VLC_OBJECT(f), CFG "threads", 0),
                                .engine = engine == 1 ? PM_ENGINE_CPU : PM_ENGINE_AUTO, .fps = zfps, .few_pictures = GrainFew(f, sys) };   /* the one-copy path's */
    char lack[PM_LACK_LINE] = "", no[300] = "";
    if (cbits && pm_engine_grain_runs(&one, lack, sizeof(lack), no, sizeof(no))) msg_Info(f, "PushMPC: CVPX zero copy not used (grain removal runs): the one-copy path");
    else if (cbits && engine == 0 && smoother != PM_SMOOTHER_OFF && OptInt(VLC_OBJECT(f), CFG "zerocopy", 1) && !pm_env("PUSHMPC_VLC_NO_APPLE")) {
        char why[300] = "";
        if (pm_cvpx_vlc_ok(why, sizeof(why))) {
            const double zhz = DisplayHz(VLC_OBJECT(f));
            int pk = 1;
            sys->cvpx.eng = pm_cvpx_eng_open(v, cbits, smoother, zfps, zhz, &pk, why, sizeof(why));
            if (sys->cvpx.eng && pk > 1) {
                k = pk > 16 ? 16 : pk;   /* the apple engine's ceiling (apple_convert.h kAppleMaxK) */
                *bits = cbits;
                sys->cvpx.shown = pm_shown_open("apple", (int)v->i_visible_width, (int)v->i_visible_height, zfps, k, lack);
                if (no[0]) msg_Info(f, "PushMPC: %s", no);
                snprintf(swhy, nwhy, "apple engine (VideoToolbox), zero copy on CVPX: %s", pm_cvpx_eng_describe(sys->cvpx.eng));
            } else if (sys->cvpx.eng) {
                pm_cvpx_eng_close(sys->cvpx.eng); sys->cvpx.eng = NULL; snprintf(why, sizeof(why), "x1 here");
            }
        }
        if (!sys->cvpx.eng) msg_Info(f, "PushMPC: CVPX zero copy not used (%s): the one-copy path", why);
    }
    return k;
}
void CvpxClose(filter_t *f, struct filter_sys_t *sys)
{
    if (sys->cvpx.eng) {
        msg_Info(f, "PushMPC: CVPX zero copy %s: %" PRIu64 " generated CVPX pictures, %" PRIu64 " engine errors",
                 sys->cvpx.off ? "stopped (pass-through)" : "used", sys->cvpx.gen, sys->cvpx.err);
        pm_shown_close(sys->cvpx.shown);
        pm_cvpx_eng_close(sys->cvpx.eng);
    }
}
#endif
