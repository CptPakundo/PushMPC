/*
 * content_measure.c: what the picture is.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#define TAP_SIDE 480             /* the tap's cells: at most this many a row */
#define CLIP_SIDE 224            /* the image model's thumbnail */
#define CLIP_HD_HEIGHT 720

/* ---- what the picture is: ContentDetect through PushMPC's content library (pm_content.h), on the frames the engine
 * reads (CPU planes; zero-copy GPU pictures are not read back for it), from the first such frame on (nothing is loaded
 * for a pass-through or a zero-copy stream). The class and Auto's drawn-animation policy
 * (pushmpc/content_detect.h PolicyFor) come from the picture only. In this module the held-frame step runs for every
 * class (as pushcore's re-timing does: held frames are re-timed whatever the picture is); the class goes to pushcore's
 * Auto on the pushcore route (PcContent) and is logged with the policy. */
static void ContentLog(void *user, const char *line) { msg_Info((filter_t *)user, "PushMPC: %s", line); }
static void ContentOpen(filter_t *f, struct filter_sys_t *sys)
{
    if (!OptInt(VLC_OBJECT(f), CFG "content", 1)) { msg_Info(f, "PushMPC: content not measured (pushmpc-content off)"); return; }
    char why[320], where[640];
    sys->content.lib = pm_content_open(ContentLog, f, 0, why, sizeof(why), where, sizeof(where));
    if (sys->content.lib) msg_Info(f, "PushMPC: content measured in the picture by %s", where);
    else msg_Info(f, "PushMPC: content not measured (%s); everything else runs as before", why);
}
static void ContentState(filter_t *f, struct filter_sys_t *sys);
/* VA-API zero copy: the GPU engine's tap reads the surface (only the cells come back, and about once a second the
 * image model's thumbnail) when the engine has it and the content library takes cells (pm_content_has_cells; an older
 * library leaves these pictures unmeasured, as before). true: measured this way */
static bool ContentTap(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    if (!HwZeroCopy(sys) || !Eng(sys) || sys->content.tap_off) return false;
    if (!sys->content.tap_ready) {
        sys->content.tap_ready = true;
        if (!pm_engine_tap_ok(Eng(sys))) { sys->content.tap_off = true; return false; }
        if (!sys->content.tried) { sys->content.tried = true; ContentOpen(f, sys); }
        if (!sys->content.lib || !pm_content_has_cells(sys->content.lib)) {
            if (sys->content.lib) msg_Info(f, "PushMPC: content not measured on zero-copy pictures: this content library has no GPU tap (pmc_push_cells)");
            sys->content.tap_off = true; return false;
        }
        const int w = (int)WorkFormat(sys)->i_visible_width, h = (int)WorkFormat(sys)->i_visible_height;
        sys->content.tap_cap = (size_t)TAP_SIDE * (size_t)(TAP_SIDE * h / (w > 0 ? w : 1) + 2) + CLIP_SIDE * CLIP_SIDE;
        sys->content.tap_words = malloc(sys->content.tap_cap * sizeof(uint32_t));
        if (!sys->content.tap_words) { sys->content.tap_off = true; return false; }
        msg_Info(f, "PushMPC: content measured on the GPU (zero copy: the engine's tap, only the cells are read back)");
    }
    WorkerIdle(sys, false);   /* the engine is not shared with the worker */
    pm_dmabuf d;
    if (pm_hw_export(Hw(sys), cur, &d) != 0) { sys->content.tap_fail++; return true; }
    pmc_state ms;
    const bool model = pm_content_state(sys->content.lib, &ms) == 0 && (ms.model == PMC_MODEL_RUNNING || ms.model == PMC_MODEL_STARTING);
    const double pts = (double)cur->date / CLOCK_FREQ;
    const bool clip = model && (sys->content.tap_clip_next <= 0 || pts >= sys->content.tap_clip_next || pts < sys->content.tap_clip_next - 5.0);
    int cw = 0, ch = 0;
    char err[200] = "";
    const int n = pm_engine_tap_dmabuf(Eng(sys), &d, clip ? 1 : 0, sys->content.tap_words, sys->content.tap_cap, &cw, &ch, err, sizeof(err));
    EngineSurfaceDone(sys, n, cur, &d);
    if (n < 0) {
        if (!sys->content.tap_fail++) msg_Warn(f, "PushMPC: the content tap failed (%s)", err);
        return true;
    }
    const video_format_t *wf = WorkFormat(sys);
    const int limited = !(wf->b_color_range_full || wf->i_chroma == VLC_CODEC_J420);
    const int disc = sys->content.disc || sys->content.last <= 0 || cur->date <= sys->content.last || cur->date - sys->content.last > CLOCK_FREQ;
    sys->content.disc = false;
    sys->content.last = cur->date;
    pm_content_push_cells(sys->content.lib, sys->content.tap_words, cw, cw, ch, limited, pts, disc);
    if (clip && n >= cw * ch + CLIP_SIDE * CLIP_SIDE) {
        sys->content.tap_clip_next = pts + 1.0;
        pm_content_offer_clip(sys->content.lib, sys->content.tap_words + (size_t)cw * (size_t)ch, CLIP_SIDE, (int)wf->i_visible_height >= CLIP_HD_HEIGHT ? 1 : 0, limited, pts);
    }
    sys->content.tap_frames++;
    ContentState(f, sys);
    return true;
}

void ContentMeasure(filter_t *f, struct filter_sys_t *sys, picture_t *cur, const picture_t *work)
{
    if (ContentTap(f, sys, cur)) return;
    if (PcZeroCopy(sys) || HwZeroCopy(sys) || CvpxOn(sys)) {
        if (!sys->content.gpu++)
            msg_Info(f, PcMeasures(sys)
                     ? "PushMPC: content measured on the GPU by pushcore's bridge (VLC's textures; only the cells and the image model's thumbnail are read back)"
                     : "PushMPC: content not measured on zero-copy GPU pictures (no CPU copy is made for it)");
        return;
    }
    if (!sys->content.tried) { sys->content.tried = true; ContentOpen(f, sys); }   /* at the first frame it can read */
    if (!sys->content.lib) return;
    const video_format_t *wf = WorkFormat(sys);
    pm_yuv y;
    PlanesIn(work, wf, WorkBps(sys), &y);
    const bool yv12 = wf->i_chroma == VLC_CODEC_YV12;   /* V before U */
    const int limited = !(wf->b_color_range_full || wf->i_chroma == VLC_CODEC_J420);
    const int disc = sys->content.disc || sys->content.last <= 0 || cur->date <= sys->content.last || cur->date - sys->content.last > CLOCK_FREQ;
    sys->content.disc = false;
    sys->content.last = cur->date;
    pm_content_push(sys->content.lib, y.data[0], y.stride[0], y.data[yv12 ? 2 : 1], y.data[yv12 ? 1 : 2], y.stride[1],
                    (int)wf->i_visible_width, (int)wf->i_visible_height, WorkBits(sys), limited, (double)cur->date / CLOCK_FREQ, disc);
    ContentState(f, sys);
}
/* the content library's latest state: logged when the class changes */
static void ContentState(filter_t *f, struct filter_sys_t *sys)
{
    pmc_state st;
    if (pm_content_state(sys->content.lib, &st) != 0) return;
    PcLook(sys, st.caller_ms + st.detect_ms);   /* per picture, the library's own means: on this thread and on the detector's */
    if (st.serial == sys->content.serial) return;
    sys->content.serial = st.serial;
    if (st.cls != sys->content.state.cls || st.cg != sys->content.state.cg) {
        char pol[200];
        pm_content_policy_text(st.policy, pol, sizeof(pol));
        msg_Info(f, "PushMPC: content %s%s (%.0f %%, %s); Auto's drawn-animation policy: %s", pm_content_class_name(sys->content.lib, st.cls),
                 st.cls == PMC_CLASS_DRAWN ? (st.cg ? ", rendered 3D CG" : ", hand-drawn") : "", 100.0 * st.confidence,
                 st.image_evidence ? "with the image model" : "hand-built cues", pol);
    }
    sys->content.state = st;
}
void ContentClass(const struct filter_sys_t *sys, int *cls, int *cg) { *cls = sys->content.state.cls; *cg = sys->content.state.cg ? 1 : 0; }
void ContentSet(struct filter_sys_t *sys, int cls, int cg) { sys->content.state.cls = cls; sys->content.state.cg = cg; }
void ContentRestart(struct filter_sys_t *sys) { sys->content.disc = true; }
void ContentClose(filter_t *f, struct filter_sys_t *sys)
{
    if (sys->content.lib) {
        pmc_state st;
        if (pm_content_state(sys->content.lib, &st) == 0) {
            static const char *const model[] = { "not in this build", "off", "starting", "used", "not available" };
            msg_Info(f, "PushMPC: content %s%s; %" PRIu64 " frames measured (%" PRIu64 " dropped: the detector fell behind; %" PRIu64
                     " zero-copy frames not read), class changes %u; image model %s%s; per frame %.2f ms on VLC's video thread, "
                     "%.2f ms (max %.2f) on the detector's thread", pm_content_class_name(sys->content.lib, st.cls),
                     st.cls == PMC_CLASS_DRAWN ? (st.cg ? ", rendered 3D CG" : ", hand-drawn") : "", st.processed, st.dropped,
                     sys->content.gpu, st.changes, model[st.model >= 0 && st.model <= 4 ? st.model : 4],
                     st.model == PMC_MODEL_RUNNING ? "" : " (the hand-built cues decided)", st.caller_ms, st.detect_ms, st.detect_ms_max);
        }
        if (sys->content.tap_frames || sys->content.tap_fail)
            msg_Info(f, "PushMPC: content tap: %" PRIu64 " zero-copy frames measured on the GPU, %" PRIu64 " failed", sys->content.tap_frames, sys->content.tap_fail);
        pm_content_close(sys->content.lib);   /* its threads end here, with their last log line */
    }
    free(sys->content.tap_words);
    sys->content.tap_words = NULL;
}
