/*
 * engine_io.c: the portable engine's input and output: CPU planes, or VA-API / VDPAU surfaces (copied, or zero copy as
 * dmabufs).
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

void IoFormat(struct filter_sys_t *sys, int bits, const video_format_t *fmt)
{
    sys->io.bits = bits;
    sys->io.bps = bits > 8 ? 2 : 1;
    sys->io.wfmt = *fmt;
}
void IoSetHw(struct filter_sys_t *sys, pm_hw *hw) { sys->io.hw = hw; }
void IoSetEngine(struct filter_sys_t *sys, pm_engine *eng) { sys->io.eng = eng; }
pm_engine *Eng(const struct filter_sys_t *sys) { return sys->io.eng; }
pm_hw *Hw(const struct filter_sys_t *sys) { return sys->io.hw; }
bool HwFailed(const struct filter_sys_t *sys) { return sys->io.hw_failed; }
bool HwZeroCopy(const struct filter_sys_t *sys) { return sys->io.zc_hw; }
int WorkBits(const struct filter_sys_t *sys) { return sys->io.bits; }
int WorkBps(const struct filter_sys_t *sys) { return sys->io.bps; }
const video_format_t *WorkFormat(const struct filter_sys_t *sys) { return &sys->io.wfmt; }
void HwUploadFailed(struct filter_sys_t *sys) { sys->io.hw_up_fail++; }

void JobUpload(struct filter_sys_t *sys, pm_job *j, int i)
{
    if (!j->stage[i] || pm_hw_upload(sys->io.hw, j->stage[i], j->outs[i]) == 0) return;
    sys->io.hw_up_fail++;
    JobFail(j, i);
}
/* a call of the engine's that was left (r) may still read or write what it was lent: that is the engine's until the call is back */
static void LetGo(void *pic) { picture_Release((picture_t *)pic); }
static void LetClose(void *surface) { pm_hw_dmabuf_close((pm_dmabuf *)surface); free(surface); }
int EngineLent(struct filter_sys_t *sys, int r, picture_t *pic)
{
    if (r == PM_ENGINE_STUCK) pm_engine_keep(sys->io.eng, LetGo, picture_Hold(pic));
    return r;
}
void EngineSurfaceDone(struct filter_sys_t *sys, int r, picture_t *pic, pm_dmabuf *d)
{
    pm_dmabuf *its = NULL;
    if (EngineLent(sys, r, pic) != PM_ENGINE_STUCK) { pm_hw_dmabuf_close(d); return; }
    if (!(its = malloc(sizeof(*its)))) return;   /* it stays open */
    *its = *d; pm_engine_keep(sys->io.eng, LetClose, its);
}
/* the engine's input: the surface as a dmabuf (VA-API zero copy), else its CPU planes; a surface that does not export
 * goes through the copy path for that frame. dma, planes: the engine's call (its push, its test, its next picture); under 0: failed, UNREAD: it never got the picture */
enum { UNREAD = -2 };
typedef int (*in_dmabuf)(pm_engine *e, const pm_dmabuf *src, int contiguous, char *err, size_t n);
typedef int (*in_planes)(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t n);
static int EngineIn(struct filter_sys_t *sys, picture_t *src, bool contiguous, in_dmabuf dma, in_planes planes, char *err, size_t n)
{
    const bool counted = dma == pm_engine_push_dmabuf;   /* each picture once */
    pm_yuv y;
    if (sys->io.zc_hw) {
        pm_dmabuf d;
        if (pm_hw_export(sys->io.hw, src, &d) == 0) {
            const int r = dma(sys->io.eng, &d, contiguous, err, n);
            EngineSurfaceDone(sys, r, src, &d);
            if (r >= 0) { sys->io.zc_in += counted; return r; }
            if (r == PM_ENGINE_STUCK) return r;
        }
        sys->io.zc_fail += counted;
        picture_t *c = pm_hw_cpu_picture(sys->io.hw);
        if (!c || pm_hw_download(sys->io.hw, src, c) != 0) { if (c) picture_Release(c); snprintf(err, n, "surface unreadable"); return UNREAD; }
        PlanesIn(c, &sys->io.wfmt, sys->io.bps, &y);
        const int r = EngineLent(sys, planes(sys->io.eng, &y, contiguous, err, n), c);
        picture_Release(c);
        return r;
    }
    PlanesIn(src, &sys->io.wfmt, sys->io.bps, &y);
    return EngineLent(sys, planes(sys->io.eng, &y, contiguous, err, n), src);
}
bool EnginePush(struct filter_sys_t *sys, picture_t *src, bool contiguous, bool makes)
{
    char err[200] = "";
    if (pm_engine_rests(sys->io.eng)) { pm_engine_ahead_drop(sys->io.eng, 0); return false; }   /* it failed in the film */
    const int r = EngineIn(sys, src, contiguous && makes, pm_engine_push_dmabuf, pm_engine_push, err, sizeof(err));   /* no pair, so no motion is searched, where nothing is made between two pictures */
    if (r == UNREAD) { sys->io.hw_down_fail++; pm_engine_ahead_drop(sys->io.eng, 0); pm_engine_forget(sys->io.eng); }   /* no doing of the engine's */
    else if (r < 0) pm_engine_failed(sys->io.eng, err);
    return r >= 0;
}
int EngineAhead(struct filter_sys_t *sys, picture_t *src, bool follows, char *err, size_t n) { return EngineIn(sys, src, follows, pm_engine_ahead_dmabuf, pm_engine_ahead, err, n); }
/* the duplicate test of the frame the engine reads next; 1 = a repeat. Failed: a new picture */
int EngineCheck(struct filter_sys_t *sys, picture_t *src, bool contiguous)
{
    char err[200];
    return EngineIn(sys, src, contiguous, pm_engine_check_dup_dmabuf, pm_engine_check_dup, err, sizeof(err)) > 0;
}
/* a frame straight into an output surface (zero copy), else into a CPU picture and uploaded. t: the generated one there; NULL: the real one whose turn is now */
static int EngineOutHw(struct filter_sys_t *sys, const float *t, picture_t *out, char *err, size_t n)
{
    pm_dmabuf d;
    if (sys->io.zc_hw) {
        if (pm_hw_export(sys->io.hw, out, &d) == 0) {
            const int r = t ? pm_engine_generate_dmabuf(sys->io.eng, *t, &d, err, n) : pm_engine_real_dmabuf(sys->io.eng, &d, err, n);
            EngineSurfaceDone(sys, r, out, &d);
            if (r == 0) { sys->io.zc_out++; return 0; }
            if (r == PM_ENGINE_STUCK) return r;
        }
        sys->io.zc_fail++;
    }
    picture_t *c = pm_hw_cpu_picture(sys->io.hw);
    if (!c) return -1;
    pm_yuv_out o;
    int r = 0;
    PlanesOut(c, &sys->io.wfmt, sys->io.bps, &o);
    r = EngineLent(sys, t ? pm_engine_generate(sys->io.eng, *t, &o) : pm_engine_real(sys->io.eng, &o, err, n), c);
    if (r == 0) r = pm_hw_upload(sys->io.hw, c, out);
    picture_Release(c);
    return r;
}
int EngineGenerateHw(struct filter_sys_t *sys, float t, picture_t *out) { char err[200]; return EngineOutHw(sys, &t, out, err, sizeof(err)); }
int EngineGenerate(struct filter_sys_t *sys, float t, picture_t *out)
{
    pm_yuv_out o;
    PlanesOut(out, &sys->io.wfmt, sys->io.bps, &o);
    return EngineLent(sys, pm_engine_generate(sys->io.eng, t, &o), out);
}
int EngineReal(struct filter_sys_t *sys, picture_t *out, char *err, size_t n)
{
    if (sys->io.hw) return EngineOutHw(sys, NULL, out, err, n);
    pm_yuv_out o;
    PlanesOut(out, &sys->io.wfmt, sys->io.bps, &o);
    return EngineLent(sys, pm_engine_real(sys->io.eng, &o, err, n), out);
}
/* zero copy is used only after a round trip through it: a pattern into a pool surface (the proven copy path), twice
 * into the engine as a dmabuf, the frame half-way (= the pattern) out into a second surface, read back, compared */
static void ZcProbe(filter_t *f, struct filter_sys_t *sys)
{
    const char *why = "";
    if (!sys->io.eng || !OptInt(VLC_OBJECT(f), CFG "zerocopy", 1)) return;
    if (!pm_engine_dmabuf_ok(sys->io.eng, &why)) { msg_Info(f, "PushMPC: zero copy unavailable (%s): the hardware path copies", why); return; }
    pm_engine_plain(sys->io.eng, 1);   /* the round trip pushes one picture twice: no held-frame test */
    picture_t *a = pm_hw_new_picture(sys->io.hw), *b = pm_hw_new_picture(sys->io.hw);
    picture_t *ca = pm_hw_cpu_picture(sys->io.hw), *cb = pm_hw_cpu_picture(sys->io.hw);
    char err[200] = "";
    bool ok = false;
    picture_t *cr = NULL;
    if (a && b && ca && cb) {
        const int w = (int)sys->io.wfmt.i_visible_width, h = (int)sys->io.wfmt.i_visible_height;
        for (int p = 0; p < PM_PLANES; p++)
            for (int y = 0; y < (p ? (h + 1) / 2 : h); y++) {
                uint8_t *row = ca->p[p].p_pixels + (size_t)y * ca->p[p].i_pitch;
                for (int x = 0; x < (p ? (w + 1) / 2 : w); x++) {
                    const unsigned v = 16u + (unsigned)((x * 3 + y * 5 + p * 40) % 200);
                    if (sys->io.bps == 1) row[x] = (uint8_t)v; else ((uint16_t *)row)[x] = (uint16_t)v;
                }
            }
        /* the reference: the same frames through the copy path (the engine's own rounding is not the transport's) */
        cr = pm_hw_cpu_picture(sys->io.hw);
        if (cr) {
            pm_yuv ya; pm_yuv_out yr;
            PlanesIn(ca, &sys->io.wfmt, sys->io.bps, &ya);
            PlanesOut(cr, &sys->io.wfmt, sys->io.bps, &yr);
            if (pm_engine_push(sys->io.eng, &ya, 0, err, sizeof(err)) == 0 && pm_engine_push(sys->io.eng, &ya, 1, err, sizeof(err)) == 0)
                pm_engine_generate(sys->io.eng, 0.5f, &yr);
            pm_engine_forget(sys->io.eng);
            err[0] = 0;
        }
        pm_dmabuf da, db;
        if (pm_hw_upload(sys->io.hw, ca, a) != 0) snprintf(err, sizeof(err), "pattern upload failed");
        else if (pm_hw_export(sys->io.hw, a, &da) != 0) snprintf(err, sizeof(err), "the driver does not export surfaces (vaExportSurfaceHandle)");
        else {
            if (pm_hw_export(sys->io.hw, b, &db) != 0) snprintf(err, sizeof(err), "the driver does not export surfaces (vaExportSurfaceHandle)");
            else {
                if (pm_engine_push_dmabuf(sys->io.eng, &da, 0, err, sizeof(err)) == 0 && pm_engine_push_dmabuf(sys->io.eng, &da, 1, err, sizeof(err)) == 0 &&
                    pm_engine_generate_dmabuf(sys->io.eng, 0.5f, &db, err, sizeof(err)) == 0) {
                    if (!cr || pm_hw_download(sys->io.hw, b, cb) != 0) snprintf(err, sizeof(err), "read back failed");
                    else {
                        int maxd = 0;
                        for (int p = 0; p < PM_PLANES; p++)
                            for (int y = 0; y < (p ? (h + 1) / 2 : h); y++)
                                for (int x = 0; x < (p ? (w + 1) / 2 : w); x++) {
                                    const uint8_t *ra = cr->p[p].p_pixels + (size_t)y * cr->p[p].i_pitch, *rb = cb->p[p].p_pixels + (size_t)y * cb->p[p].i_pitch;
                                    const int va = sys->io.bps == 1 ? ra[x] : ((const uint16_t *)ra)[x], vb = sys->io.bps == 1 ? rb[x] : ((const uint16_t *)rb)[x];
                                    if (abs(va - vb) > maxd) maxd = abs(va - vb);
                                }
                        ok = maxd <= 1;
                        if (!ok) snprintf(err, sizeof(err), "the round trip differs by up to %d", maxd);
                    }
                }
                EngineSurfaceDone(sys, pm_engine_rests(sys->io.eng) ? PM_ENGINE_STUCK : 0, b, &db);
            }
            EngineSurfaceDone(sys, pm_engine_rests(sys->io.eng) ? PM_ENGINE_STUCK : 0, a, &da);
        }
    } else snprintf(err, sizeof(err), "no surface for the round trip");
    picture_t *const lent[] = { ca, cb, cr };   /* whichever of them the call had that was left; a and b: with their surfaces */
    for (int i = 0; i < 3; i++) if (lent[i] && pm_engine_rests(sys->io.eng)) (void)EngineLent(sys, PM_ENGINE_STUCK, lent[i]);
    if (cr) picture_Release(cr);
    if (a) picture_Release(a);
    if (b) picture_Release(b);
    if (ca) picture_Release(ca);
    if (cb) picture_Release(cb);
    pm_engine_plain(sys->io.eng, 0);   /* forgets the probe's frames */
    sys->io.zc_hw = ok;
    if (ok) msg_Info(f, "PushMPC: zero copy on (VA-API surfaces as dmabufs into the GPU engine and back)");
    else msg_Info(f, "PushMPC: zero copy not used (%s): the hardware path copies", err);
}

void HwOpen(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    if (sys->io.hw_ready || sys->io.hw_failed) return;
    char why[300] = "";
    if (pm_hw_bind(sys->io.hw, cur, why, sizeof(why)) != 0) {
        msg_Warn(f, "PushMPC: hardware path unavailable (%s): pass-through x1", why);
        sys->io.hw_failed = true;
        return;
    }
    sys->io.wfmt = *pm_hw_work_format(sys->io.hw);
    sys->io.hw_ready = true;
    msg_Info(f, "PushMPC: hw path ok, x%d (%s)", PaceK(sys), pm_hw_describe(sys->io.hw));
    ZcProbe(f, sys);
    if (!sys->io.zc_hw) GrainOffCard(f, sys);
    if (sys->io.eng && !PaceMakes(sys) && !GrainOn(sys)) { pm_engine *e = sys->io.eng; sys->io.eng = NULL; GrainLeft(f, sys, e); }   /* it was kept open for that answer alone */
}
/* hardware formats: the CPU copy of cur the engine reads (NULL: none; hw_failed says whether for good) */
picture_t *HwIn(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    if (sys->io.hw_failed) return NULL;
    pm_hw_anchor(sys->io.hw, cur);
    if (sys->io.zc_hw) return cur;      /* zero copy: the engine imports the surface itself */
    picture_t *c = pm_hw_cpu_picture(sys->io.hw);
    if (!c || pm_hw_download(sys->io.hw, cur, c) != 0) {
        if (c) picture_Release(c);
        if (!sys->io.hw_down_fail++) msg_Warn(f, "PushMPC: a hardware surface could not be read");
        return NULL;
    }
    picture_CopyProperties(c, cur);
    return c;
}

void HwClose(filter_t *f, struct filter_sys_t *sys)
{
    if (!sys->io.hw) return;
    msg_Info(f, "PushMPC: hardware path %s: %s; surface read failures %" PRIu64 ", upload failures %" PRIu64
             ", no free surface %" PRIu64 "; zero copy %s (in %" PRIu64 ", out %" PRIu64 ", fell back %" PRIu64 ")",
             sys->io.hw_ready ? "used" : sys->io.hw_failed ? "unavailable" : "not started", pm_hw_describe(sys->io.hw),
             sys->io.hw_down_fail, sys->io.hw_up_fail, PicsCounts(sys).no_surface, sys->io.zc_hw ? "on" : "off", sys->io.zc_in, sys->io.zc_out, sys->io.zc_fail);
    pm_hw_release(sys->io.hw);
}
