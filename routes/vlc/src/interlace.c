/*
 * interlace.c: interlaced and telecine input: measured in the picture, then deinterlaced or put back to the film frames
 * here, or passed through.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#define LOG_FLAGS 3              /* pictures whose flag is logged */
#define CYCLE 5                  /* the 2:3 pulldown: five pictures of the signal hold four of the film */
#define FILM_SHARE 0.8           /* ... so the film has this share of the rate */
#define COST_KEEP 0.9            /* the cost's running average: the part that stays, the part that is new */
#define COST_NEW 0.1
#define COST_FRAMES 30           /* pictures before the cost is judged */

/* ---- interlaced input. Measured in the picture as every PushMPC route measures it (pm_comb.h: content_detect.h's
 * CombMeter on the native luma, 24 moving frames, half or more combed = interlaced; PM_COMB_GIVE_UP pictures without
 * enough motion count as progressive); the decoder's b_progressive is only logged (encoders flag progressive pictures
 * as interlaced too, and VLC's default is false = interlaced: its avcodec decoder sets it from the frame's flag, other
 * decoder modules were not checked), so the
 * meter gets no flag (-1: line-doubled frames with no field order stay unjudged: doubled-ambiguous). VLC's own deinterlacer runs after this filter in the static chain (the deinterlace probe,
 * run 46133199291: the module measured every woven clip as interlaced with --deinterlace 0, 1 bwdif, 1 yadif2x and -1),
 * so it cannot deinterlace for us; a deinterlacer of our own in front of the engine is the way to generate here (VLC 3
 * gives modules no libavfilter). Read from: the CPU picture
 * the engine reads; VA-API zero copy: a download of the surface; Direct3D 11 zero copy: a staging copy of the luma's
 * centre crop (what the meter reads); CVPX: the buffer locked for reading. Only while measuring. Interlaced: the
 * filter steps aside, the pictures pass through at the source rate (IlAside). */
/* a picture to measure: counts it (the flag as a prior); false when measuring is over or impossible */
static bool IlBegin(filter_t *f, struct filter_sys_t *sys, const picture_t *cur)
{
    if (sys->il.done) return false;
    if (!sys->il.comb && !(sys->il.comb = pm_comb_new())) { sys->il.done = true; return false; }
    if (sys->il.seen < LOG_FLAGS)
        msg_Dbg(f, "PushMPC: picture %d: flagged %s (a prior; the picture decides)", sys->il.seen, cur->b_progressive ? "progressive" : "interlaced");
    sys->il.seen++;
    if (!cur->b_progressive) sys->il.flagged++;
    return true;
}
/* v: the meter's verdict so far (-1: this picture could not be read) */
void IlDecide(filter_t *f, struct filter_sys_t *sys, int v)
{
    if (v < 0) {
        if (!sys->il.fail++) msg_Warn(f, "PushMPC: interlacing: a picture could not be read for the measurement");
        v = PM_COMB_MEASURING;
    }
    /* telecine first (cadence_detect.h, on the same pictures): its 2 of 5 combed frames are no interlaced video */
    int cm = 0, cc = 0, ph = 0, tff = 1, fr = 0;
    const int cad = pm_comb_cadence(sys->il.comb, &cm, &cc, &ph, &tff, &fr);
    if ((v == PM_COMB_MEASURING || cad == PM_CADENCE_MEASURING) && sys->il.seen < PM_COMB_GIVE_UP) return;
    /* after a seek (Flush): a measurement with no evidence against the earlier telecine verdict keeps it and starts again */
    if (pm_il_keep_prior(sys->il.tc_prior, sys->il.tc_rearms, v, cad, cm)) {
        if (!sys->il.tc_noted)
            msg_Info(f, "PushMPC: telecine: no evidence after the seek (%d cadence moving frames%s): the earlier telecine verdict stands, its cycle looked for again",
                     cm, v == PM_COMB_MEASURING ? "; a still, or doubled-ambiguous frames" : "");
        sys->il.tc_noted = true;
        sys->il.tc_rearms++;
        pm_comb_free(sys->il.comb); sys->il.comb = NULL;   /* IlBegin starts a new meter with the next picture */
        sys->il.seen = sys->il.flagged = 0;
        return;
    }
    if (pm_il_keep_prior(sys->il.tc_prior, 0, v, cad, cm))
        msg_Info(f, "PushMPC: telecine: still no evidence after %d measurements since the seek: the give-up's verdict is taken", sys->il.tc_rearms + 1);
    sys->il.tc_prior = false; sys->il.tc_noted = false;
    if (cad == PM_CADENCE_TELECINE) {
        msg_Info(f, "PushMPC: telecine: 2:3 pulldown measured (%d of %d moving frames combed, on positions %d-%d of the cycle of five, %s)", cc, cm, ph, (ph + 1) % CYCLE,
                 tff ? "top field first" : "bottom field first");
        sys->il.telecine = true; sys->il.phase = ph; sys->il.tff = tff;
        sys->il.cad_frames = fr;   /* the current picture is the meter's frame fr - 1 (a picture that could not be read is not counted) */
        pm_comb_free(sys->il.comb); sys->il.comb = NULL;
        sys->il.done = true;
#ifdef _WIN32
        if (sys->il.stage) { ID3D11Texture2D_Release(sys->il.stage); sys->il.stage = NULL; }
#endif
        return;
    }
    int measured = 0, combed = 0, judged = 0, top = 0, bottom = 0;
    pm_comb_counts(sys->il.comb, &measured, &combed);
    pm_comb_order(sys->il.comb, &judged, &top, &bottom);
    const bool ambiguous = pm_comb_skipped(sys->il.comb) >= PM_COMB_NEED;
    pm_comb_free(sys->il.comb);
    sys->il.comb = NULL;
    sys->il.done = true;
#ifdef _WIN32
    if (sys->il.stage) { ID3D11Texture2D_Release(sys->il.stage); sys->il.stage = NULL; }
#endif
    if (v == PM_COMB_INTERLACED) {
        msg_Info(f, "PushMPC: interlaced: interlaced input (field combing measured on %d of %d moving frames; field order: top first on %d, bottom first on %d of %d judged frames): the pictures pass through at the source rate",
                 combed, measured, top, bottom, judged);
        sys->il.aside = true;
        return;
    }
    msg_Info(f, "PushMPC: progressive (measured): %d of %d moving frames combed (field order: top first on %d, bottom first on %d of %d judged frames)%s; flags said %d of %d pictures interlaced",
             combed, measured, top, bottom, judged,
             v != PM_COMB_MEASURING ? ""
             : ambiguous ? " (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
                         : " (too little motion to tell: treated as progressive)", sys->il.flagged, sys->il.seen);
}
/* a CPU picture of format fmt (planar, LSB-aligned samples of WorkBits(sys)) */
static int IlPushPlanar(struct filter_sys_t *sys, const picture_t *p, const video_format_t *fmt)
{
    if (!p || !fmt) return -1;
    pm_yuv y;
    const int bps = WorkBits(sys) > 8 ? 2 : 1;
    PlanesIn(p, fmt, bps, &y);
    return pm_comb_push(sys->il.comb, y.data[0], y.stride[0], (int)fmt->i_visible_width, (int)fmt->i_visible_height, bps, WorkBits(sys) > 8 ? WorkBits(sys) - 8 : 0);
}
#ifdef _WIN32
/* VLC's Direct3D 11 picture ('DX11' NV12 / 'DX10' P010): the centre crop the meter reads (at most 1280 x 720, starting on
 * an even line so the fields keep their parity) through a staging texture, under VLC's context lock */
static int IlPushD3D11(filter_t *f, struct filter_sys_t *sys, picture_t *pic)
{
    pm_d3d11_picsys *ps = PicSys(pic);
    if (!ps || !ps->texture[0] || !ps->context) return -1;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(ps->texture[0], &td);
    if (td.Format != DXGI_FORMAT_NV12 && td.Format != DXGI_FORMAT_P010) return -1;
    const video_format_t *v = &f->fmt_in.video;
    const int w = (int)v->i_visible_width, h = (int)v->i_visible_height;
    const int cw = (w < 1280 ? w : 1280) & ~1, ch = (h < 720 ? h : 720) & ~1;
    const int x0 = ((int)v->i_x_offset + (w - cw) / 2) & ~1, y0 = ((int)v->i_y_offset + (h - ch) / 2) & ~1;
    if (cw < 64 || ch < 64 || x0 + cw > (int)td.Width || y0 + ch > (int)td.Height) return -1;
    if (!sys->il.stage) {
        D3D11_TEXTURE2D_DESC sd;
        memset(&sd, 0, sizeof(sd));
        sd.Width = (UINT)cw; sd.Height = (UINT)ch; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = td.Format;
        sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Device *dev = NULL;
        ID3D11DeviceContext_GetDevice(ps->context, &dev);
        if (!dev) return -1;
        const HRESULT hr = ID3D11Device_CreateTexture2D(dev, &sd, NULL, &sys->il.stage);
        ID3D11Device_Release(dev);
        if (FAILED(hr)) { sys->il.stage = NULL; return -1; }
    }
    HANDLE mutex = NULL;
    UINT size = sizeof(mutex);
    if (FAILED(ID3D11DeviceContext_GetPrivateData(ps->context, &PM_GUID_CONTEXT_MUTEX, &size, &mutex)) || size != sizeof(mutex)) mutex = NULL;
    if (mutex) WaitForSingleObjectEx(mutex, INFINITE, FALSE);
    D3D11_BOX box = { (UINT)x0, (UINT)y0, 0, (UINT)(x0 + cw), (UINT)(y0 + ch), 1 };
    ID3D11DeviceContext_CopySubresourceRegion(ps->context, (ID3D11Resource *)sys->il.stage, 0, 0, 0, 0, (ID3D11Resource *)ps->texture[0],
                                              ps->slice_index * (td.MipLevels ? td.MipLevels : 1), &box);
    D3D11_MAPPED_SUBRESOURCE m;
    int r = -1;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ps->context, (ID3D11Resource *)sys->il.stage, 0, D3D11_MAP_READ, 0, &m))) {
        const int p010 = td.Format == DXGI_FORMAT_P010;
        r = pm_comb_push(sys->il.comb, m.pData, (ptrdiff_t)m.RowPitch, cw, ch, p010 ? 2 : 1, p010 ? 8 : 0);
        ID3D11DeviceContext_Unmap(ps->context, (ID3D11Resource *)sys->il.stage, 0);
    }
    if (mutex) ReleaseMutex(mutex);
    return r;
}
#endif
void *IlMeter(filter_t *f, struct filter_sys_t *sys, const picture_t *cur) { return IlBegin(f, sys, cur) ? sys->il.comb : NULL; }
/* the main path's picture: cur as decoded, work what the engine reads (cur, or its CPU copy) */
void IlMeasure(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work)
{
    if (!IlBegin(f, sys, cur)) return;
    int v;
#ifdef _WIN32
    if (PcZeroCopy(sys)) { IlDecide(f, sys, IlPushD3D11(f, sys, cur)); return; }
#endif
    if (HwZeroCopy(sys) && Hw(sys)) {   /* VA-API zero copy: the surface downloaded for the measurement only */
        picture_t *c = pm_hw_cpu_picture(Hw(sys));
        v = c && pm_hw_download(Hw(sys), cur, c) == 0 ? IlPushPlanar(sys, c, pm_hw_work_format(Hw(sys))) : -1;
        if (c) picture_Release(c);
    } else v = IlPushPlanar(sys, work, WorkFormat(sys));
    IlDecide(f, sys, v);
}
/* what waits is dropped (it is older) or, the frame waiting for the next pair and the one waiting for its grain to go, handed to the caller as one
 * list; the pairs start over */
static picture_t *IlHandOut(struct filter_sys_t *sys)
{
    WorkerIdle(sys, false);
    PcLagDrop(sys);
    picture_t *p = PrevTake(sys);
    if (HeldReset(sys) && p) { picture_Release(p); p = NULL; }   /* a still showed it already */
    picture_t *w = GrainTake(sys);
    if (Eng(sys)) pm_engine_forget(Eng(sys));
    if (p) p->p_next = w; else p = w;
    for (const picture_t *o = p; o; o = o->p_next) FramesOut(sys, 1);
    return p;
}
static void IlAppend(picture_t **head, picture_t **tail, picture_t *r)
{
    while (r) {
        picture_t *next = r->p_next;
        r->p_next = NULL;
        if (*tail) (*tail)->p_next = r; else *head = r;
        *tail = r;
        r = next;
    }
}
bool IlSteppedAside(const struct filter_sys_t *sys) { return sys->il.aside; }
bool IlActive(const struct filter_sys_t *sys) { return sys->il.deint_on || sys->il.ivtc_on; }
bool IlFeeding(const struct filter_sys_t *sys) { return sys->il.deint_feed; }
picture_t *IlTakeWork(struct filter_sys_t *sys) { picture_t *w = sys->il.feed_work; sys->il.feed_work = NULL; return w; }
/* the pictures pass through at the source rate; at the switch, the picture held for the next pair goes out first (the
 * pictures waiting in a lag queue are dropped once: they are older than it) */
picture_t *IlAside(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work)
{
    if (work && work != cur) picture_Release(work);
    cur->p_next = NULL;
    if (!sys->il.switched) {
        sys->il.switched = true;
        const int waiting = PcWaiting(sys);
        picture_t *head = NULL, *tail = NULL;
        IlAppend(&head, &tail, IlHandOut(sys));
        msg_Info(f, "PushMPC: interlaced input: no frame generation from here (%" PRIu64 " pictures in, %" PRIu64 " out so far%s)", FramesCounts(sys).in, FramesCounts(sys).out,
                 waiting ? ", the pictures waiting in the lag queue dropped" : "");
        if (head) { IlAppend(&head, &tail, cur); FramesOut(sys, 1); return head; }
    }
    FramesOut(sys, 1);
    return cur;
}

/* ---- interlaced input, deinterlaced here (VLC's own deinterlacer runs after this filter): on the CPU path (the
 * portable engines on the CPU planes; the module's converter in front of them for hardware pictures) our YADIF
 * (pm_deint.h) turns each woven picture into two progressive ones, one per field, and frame generation runs on those
 * (FilterPic), at the multiplier Auto decides for the doubled rate. Its cost is measured live: when it takes more than
 * half of the source interval on average (after 30 pictures), the module steps aside (IlAside) as before. VA-API / VDPAU
 * without zero copy: the surface the engine reads anyway is deinterlaced on the CPU and uploaded back (IlHand),
 * behind the option deinterlace-hw, off by default until it has run on a real VA-API GPU (it steps aside meanwhile).
 * The zero-copy paths step aside (their pictures never reach the CPU); a GPU deinterlace there is open work:
 *  - VA-API (zc_hw): the video processing pipeline (VAEntrypointVideoProc, VAProcFilterDeinterlacing with
 *    VAProcDeinterlacingMotionAdaptive / Bob, forward and backward references) is reachable on the decoder's VADisplay;
 *    not built: no runner can exercise it (the CI's null driver pmnull_drv_video.c offers VAEntrypointVLD only).
 *  - Direct3D 11 / pushcore (zc): the bridge's video processor (PushCoreD3D11Bridge.cpp) is set to
 *    D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE; an interlaced frame format with past surfaces and one OutputIndex per field
 *    (a rate-conversion caps index with a deinterlace mode) would do it, behind a bridge ABI change; the hosted runners
 *    have no GPU (WARP only) to verify a driver's deinterlace modes on.
 *  - CVPX: VideoToolbox deinterlaces in the decompression session (kVTDecompressionPropertyKey_FieldMode,
 *    DeinterlaceFields), which VLC's decoder owns; a video filter only receives the decoded CVPixelBuffers. */
/* the paths where the picture reaches the CPU: the portable engines on CPU planes (VLC's converter in front of them for
 * DX11 / CVPX pictures) and VA-API / VDPAU without zero copy (the surface is read for the engine anyway); the engine
 * must be the module's own (pushcore runs on textures) and make pictures (open for grain removal alone, the pictures pass as they are) */
static bool IlCpuPath(filter_t *f, struct filter_sys_t *sys)
{
    if (!(!PcZeroCopy(sys) && !HwZeroCopy(sys) && !CvpxOn(sys) && !PcOn(sys) && Eng(sys) && PaceK(sys) > 1 && OptInt(VLC_OBJECT(f), CFG "deinterlace", 1) != 0)) return false;
    /* VA-API / VDPAU copy path: off by default until it has run on a real VA-API GPU (no runner exercises it) */
    if (Hw(sys) && OptInt(VLC_OBJECT(f), CFG "deinterlace-hw", 0) == 0) {
        if (!sys->il.hw_noted) msg_Info(f, "PushMPC: interlaced on a hardware path: stepping aside (the hardware deinterlace path is not verified yet)");
        sys->il.hw_noted = true;
        return false;
    }
    return true;
}
static bool IlDeintStart(filter_t *f, struct filter_sys_t *sys)
{
    if (!IlCpuPath(f, sys)) return false;
    const video_format_t *wf = WorkFormat(sys);
    sys->il.deint = pm_deint_new((int)wf->i_visible_width, (int)wf->i_visible_height, WorkBits(sys));
    if (!sys->il.deint) return false;
    char why[256] = "";
    const double fps = sys->il.src_fps > 0 ? sys->il.src_fps : PaceFps(sys) > 0 ? PaceFps(sys) : 25.0;
    sys->il.src_fps = fps;
    /* a fixed multiplier is the output rate the user asked for over the source: kept by halving it on the doubled rate
     * (x4 of 30i = x2 of 60p, at least x2); Auto decides for the doubled rate */
    const int kSrc = sys->il.src_k ? sys->il.src_k : PaceK(sys);
    sys->il.src_k = kSrc;
    int k = PaceFixed(sys) ? (kSrc + 1) / 2 : PaceDecide(sys, 2 * fps, why, sizeof(why));
    if (PaceFixed(sys)) snprintf(why, sizeof(why), "x%d of the source as set: x%d of its fields", kSrc, k < 2 ? 2 : k);
    k = PaceClamp(sys, k);
    msg_Info(f, "PushMPC: interlaced input: deinterlaced here (YADIF, one picture per field: %.3f fps%s), then x%d (%s)", 2 * fps,
             Hw(sys) ? ", from the surface the engine reads, uploaded back" : "", k, why);
    PaceSet(sys, k, 2 * fps);
    sys->il.deint_on = true;
    sys->il.aside = false;
    return true;
}
/* the CPU planes of an input picture: the picture itself, or (hardware path) its surface read into a CPU picture */
static picture_t *IlCpuIn(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    return Hw(sys) ? HwIn(f, sys, cur) : cur;
}
/* a picture of our own to fill: a CPU picture in the work format (NULL: none free) */
static picture_t *IlNewCpu(filter_t *f, struct filter_sys_t *sys)
{
    return Hw(sys) ? pm_hw_cpu_picture(Hw(sys)) : NewOut(f, sys);
}
/* our filled picture into frame generation (FilterPic): the CPU path hands it on; the hardware path uploads it into a
 * surface of the module's pool, which goes on as the real frame with the CPU picture as what the engine reads */
static picture_t *IlHand(filter_t *f, struct filter_sys_t *sys, picture_t *cpu, const picture_t *props, mtime_t date)
{
    picture_t *p = cpu;
    if (Hw(sys)) {
        p = pm_hw_new_picture(Hw(sys));
        if (!p || pm_hw_upload(Hw(sys), cpu, p) != 0) {
            if (p) picture_Release(p);
            picture_Release(cpu);
            HwUploadFailed(sys);
            return NULL;
        }
    }
    picture_CopyProperties(p, (picture_t *)props);
    p->date = date;
    p->b_progressive = true;
    p->i_nb_fields = 2;
    if (p != cpu) { picture_CopyProperties(cpu, p); sys->il.feed_work = cpu; }
    sys->il.deint_feed = true;   /* already in the work format: FilterPic's converter (and its surface read) is skipped */
    const mtime_t t = mdate();
    picture_t *r = FilterPic(f, p);
    sys->il.fp += mdate() - t;
    sys->il.deint_feed = false;
    if (sys->il.feed_work) { picture_Release(sys->il.feed_work); sys->il.feed_work = NULL; }   /* FilterPic returned before it took it */
    return r;
}
static bool IlCostCheck(filter_t *f, struct filter_sys_t *sys, mtime_t t0, mtime_t dt, const char *what)
{
    const double ms = (double)(mdate() - t0 - sys->il.fp) / 1000.0;   /* download, deinterlace or field match, upload */
    sys->il.deint_ms = sys->il.deint_in++ ? sys->il.deint_ms * COST_KEEP + ms * COST_NEW : ms;
    const double budget = dt > 0 ? 0.5 * (double)dt / 1000.0 : 20.0;
    if (sys->il.deint_in < COST_FRAMES || sys->il.deint_ms <= budget) return true;
    msg_Warn(f, "PushMPC: %s takes %.1f ms per picture of a %.1f ms interval here: the pictures pass through from now on", what, sys->il.deint_ms, (double)dt / 1000.0);
    sys->il.deint_on = false;
    sys->il.ivtc_on = false;
    sys->il.aside = true;
    sys->il.switched = false;   /* IlAside's switch hands out what is held */
    if (sys->il.deint_src) { picture_Release(sys->il.deint_src); sys->il.deint_src = NULL; }
    return false;
}
/* cur: an input picture in VLC's format after the converter, if any */
static picture_t *IlDeintPush(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    const mtime_t t0 = mdate();
    sys->il.fp = 0;
    picture_t *src = sys->il.deint_src;
    if (src && (cur->date <= src->date || cur->date - src->date > CLOCK_FREQ / 4)) {   /* a seek or a gap: no pair across it */
        pm_deint_reset(sys->il.deint);
        picture_Release(src);
        src = sys->il.deint_src = NULL;
    }
    picture_t *in = IlCpuIn(f, sys, cur);
    if (!in) { if (src) { picture_Release(src); sys->il.deint_src = NULL; } picture_Release(cur); return NULL; }
    pm_yuv y;
    PlanesIn(in, WorkFormat(sys), WorkBits(sys) > 8 ? 2 : 1, &y);
    const int ready = pm_deint_push(sys->il.deint, y.data, y.stride, cur->b_top_field_first ? 1 : 0);
    if (in != cur) picture_Release(in);
    sys->il.deint_src = cur;
    if (!ready || !src) { if (src) picture_Release(src); return NULL; }
    const mtime_t dt = cur->date - src->date;
    picture_t *head = NULL, *tail = NULL;
    for (int i = 0; i < 2; i++) {
        picture_t *c = IlNewCpu(f, sys);
        if (!c) break;
        pm_yuv_out o;
        PlanesOut(c, WorkFormat(sys), WorkBits(sys) > 8 ? 2 : 1, &o);
        pm_deint_get(sys->il.deint, i, o.data, o.stride);
        IlAppend(&head, &tail, IlHand(f, sys, c, src, src->date + dt * i / 2));
    }
    picture_Release(src);
    IlCostCheck(f, sys, t0, dt, "interlaced input: the deinterlacer");
    return head;
}

/* ---- telecine (2:3 pulldown, measured by cadence_detect.h through pm_comb_cadence): the film frames are put back
 * (pm_ivtc.h: the held first combed frame of each cycle and the second woven back into the film frame they split), four
 * pictures out of five at 4/5 of the rate, dated evenly. A watchdog measures the field combing on what comes out (a
 * video section, an edit that breaks the cadence): when a window of it says interlaced, the module deinterlaces from
 * there instead (IlDeintStart), as mpv's fieldmatch + yadif chain does */
static bool IlIvtcStart(filter_t *f, struct filter_sys_t *sys)
{
    if (!IlCpuPath(f, sys)) return false;
    const video_format_t *wf = WorkFormat(sys);
    /* the current picture is the cadence meter's last one: position (frames - 1) % 5 */
    sys->il.ivtc = pm_ivtc_new((int)wf->i_visible_width, (int)wf->i_visible_height, WorkBits(sys), sys->il.phase, sys->il.cad_frames - 1, sys->il.tff);
    sys->il.ivtc_watch = pm_comb_new();
    if (!sys->il.ivtc || !sys->il.ivtc_watch) {
        if (sys->il.ivtc) { pm_ivtc_free(sys->il.ivtc); sys->il.ivtc = NULL; }
        if (sys->il.ivtc_watch) { pm_comb_free(sys->il.ivtc_watch); sys->il.ivtc_watch = NULL; }
        return false;
    }
    char why[256] = "";
    const double fps = PaceFps(sys) > 0 ? PaceFps(sys) : 29.97;
    sys->il.src_fps = fps; sys->il.src_k = PaceK(sys);
    /* a fixed multiplier keeps its output rate on the film frames (x4 of 30 = x5 of 24); Auto decides for 24p */
    int k = PaceFixed(sys) ? (PaceK(sys) * CYCLE + 2) / 4 : PaceDecide(sys, fps * FILM_SHARE, why, sizeof(why));
    if (PaceFixed(sys)) snprintf(why, sizeof(why), "x%d of the 30i signal as set: x%d of the film", PaceK(sys), k);
    k = PaceClamp(sys, k);
    msg_Info(f, "PushMPC: telecine: 2:3 pulldown removed here (the film frames back, %.3f fps), then x%d (%s)", fps * FILM_SHARE, k, why);
    PaceSet(sys, k, fps * FILM_SHARE);
    sys->il.ivtc_on = true;
    sys->il.ivtc_date = 0;
    return true;
}
static picture_t *IlIvtcPush(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    const mtime_t t0 = mdate();
    sys->il.fp = 0;
    const mtime_t dt = sys->il.ivtc_last > 0 && cur->date > sys->il.ivtc_last ? cur->date - sys->il.ivtc_last : (mtime_t)(CLOCK_FREQ / sys->il.src_fps);
    if (sys->il.ivtc_last > 0 && (cur->date <= sys->il.ivtc_last || cur->date - sys->il.ivtc_last > CLOCK_FREQ / 4)) sys->il.ivtc_date = 0;   /* a gap */
    sys->il.ivtc_last = cur->date;
    picture_t *in = IlCpuIn(f, sys, cur);
    if (!in) { picture_Release(cur); return NULL; }
    pm_yuv y;
    PlanesIn(in, WorkFormat(sys), WorkBits(sys) > 8 ? 2 : 1, &y);
    const int ready = pm_ivtc_push(sys->il.ivtc, y.data, y.stride);
    if (in != cur) picture_Release(in);
    picture_t *head = NULL, *tail = NULL;
    if (ready) {
        picture_t *c = IlNewCpu(f, sys);
        if (c) {
            pm_yuv_out o;
            PlanesOut(c, WorkFormat(sys), WorkBits(sys) > 8 ? 2 : 1, &o);
            pm_ivtc_get(sys->il.ivtc, o.data, o.stride);
            /* the watchdog: the combing of what comes out, a window at a time */
            const int v = pm_comb_push(sys->il.ivtc_watch, o.data[0], o.stride[0], (int)WorkFormat(sys)->i_visible_width, (int)WorkFormat(sys)->i_visible_height,
                                       WorkBits(sys) > 8 ? 2 : 1, WorkBits(sys) > 8 ? WorkBits(sys) - 8 : 0);
            /* the film frames evenly at 5/4 of the signal's interval */
            sys->il.ivtc_date = sys->il.ivtc_date > 0 ? sys->il.ivtc_date + dt * CYCLE / 4 : cur->date;
            IlAppend(&head, &tail, IlHand(f, sys, c, cur, sys->il.ivtc_date));
            if (v == PM_COMB_INTERLACED) {
                int m = 0, cb = 0;
                pm_comb_counts(sys->il.ivtc_watch, &m, &cb);
                msg_Info(f, "PushMPC: telecine: the cadence broke (%d of %d moving frames still combed after the pulldown removal): deinterlaced from here", cb, m);
                pm_ivtc_free(sys->il.ivtc); sys->il.ivtc = NULL;
                pm_comb_free(sys->il.ivtc_watch); sys->il.ivtc_watch = NULL;
                sys->il.ivtc_on = false;
                PaceSet(sys, sys->il.src_k, sys->il.src_fps);
                if (IlDeintStart(f, sys)) IlAppend(&head, &tail, IlHandOut(sys));   /* what waits goes out as it is */
                else { sys->il.aside = true; sys->il.switched = false; }
            } else if (v == PM_COMB_PROGRESSIVE) { pm_comb_free(sys->il.ivtc_watch); sys->il.ivtc_watch = pm_comb_new(); }   /* the next window */
        }
    }
    picture_Release(cur);
    if (sys->il.ivtc_on) IlCostCheck(f, sys, t0, dt, "telecine: the pulldown removal");
    return head;
}
picture_t *IlDeint(filter_t *f, struct filter_sys_t *sys, picture_t *cur)
{
    FramesIn(sys);
    if (DownloadOn(sys)) {        /* hardware pictures: VLC's converter in front, as FilterPic does */
        cur = Download(sys, cur);
        if (!cur) return NULL;
    }
    return sys->il.ivtc_on ? IlIvtcPush(f, sys, cur) : IlDeintPush(f, sys, cur);
}
bool IlTakeOver(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work, picture_t **out)
{
    bool film = false;
    if (sys->il.telecine && !sys->il.ivtc && !sys->il.ivtc_tried) {   /* the film frames put back from now on */
        sys->il.ivtc_tried = true;
        film = IlIvtcStart(f, sys);
    }
    if (!film && !(sys->il.aside && !sys->il.switched && !sys->il.deint_on && !sys->il.deint && IlDeintStart(f, sys))) return false;   /* else deinterlaced here from now on */
    if (work != cur) picture_Release(work);
    picture_t *head = NULL, *tail = NULL;
    IlAppend(&head, &tail, IlHandOut(sys));   /* what waits goes out as it is, the pairs start over on the new pictures */
    IlAppend(&head, &tail, film ? IlIvtcPush(f, sys, cur) : IlDeintPush(f, sys, cur));
    *out = head;
    return true;
}
void IlFlush(struct filter_sys_t *sys)
{
    if (sys->il.deint) pm_deint_reset(sys->il.deint);   /* the deinterlacer's neighbours start over */
    if (sys->il.ivtc || sys->il.tc_prior) {   /* the cycle's position is lost: the cadence is measured again (the pictures generate as they are meanwhile);
                                            * the telecine verdict stays a prior until the pictures give evidence against it (IlDecide) */
        if (sys->il.ivtc) { sys->il.tc_rearms = 0; sys->il.tc_noted = false; }   /* a new prior (a seek while one waits keeps its count) */
        sys->il.tc_prior = true;
        if (sys->il.ivtc) { pm_ivtc_free(sys->il.ivtc); sys->il.ivtc = NULL; }
        if (sys->il.ivtc_watch) { pm_comb_free(sys->il.ivtc_watch); sys->il.ivtc_watch = NULL; }
        if (sys->il.comb) { pm_comb_free(sys->il.comb); sys->il.comb = NULL; }   /* no measurement spans the seek */
        sys->il.ivtc_on = false; sys->il.telecine = false; sys->il.ivtc_tried = false;
        sys->il.done = false; sys->il.seen = sys->il.flagged = 0;
        if (sys->il.src_fps > 0) PaceSet(sys, sys->il.src_k, sys->il.src_fps);
        sys->il.ivtc_date = sys->il.ivtc_last = 0;
    }
    if (sys->il.deint_src) { picture_Release(sys->il.deint_src); sys->il.deint_src = NULL; }
}
void IlClose(filter_t *f, struct filter_sys_t *sys)
{
    if (sys->il.comb) { pm_comb_free(sys->il.comb); sys->il.comb = NULL; }   /* interlacing still measuring */
    if (sys->il.deint) { msg_Info(f, "PushMPC: interlaced input: %" PRIu64 " pictures deinterlaced here, %.1f ms each on average", sys->il.deint_in, sys->il.deint_ms); pm_deint_free(sys->il.deint); sys->il.deint = NULL; }
    if (sys->il.ivtc) { pm_ivtc_free(sys->il.ivtc); sys->il.ivtc = NULL; }
    if (sys->il.ivtc_watch) { pm_comb_free(sys->il.ivtc_watch); sys->il.ivtc_watch = NULL; }
#ifdef _WIN32
    if (sys->il.stage) { ID3D11Texture2D_Release(sys->il.stage); sys->il.stage = NULL; }
#endif
    if (sys->il.aside) msg_Info(f, "PushMPC: interlaced input: the pictures passed through at the source rate");
}
