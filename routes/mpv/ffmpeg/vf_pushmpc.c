/*
 * PushMPC video enhancement filter (frame generation, upscaling) for libavfilter.
 * Copyright (c) 2026 PushMPC contributors
 *
 * This file is part of FFmpeg as patched by PushMPC. It is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free Software Foundation, version 3 or later
 * (the engines it loads are GPL-3). See the PushMPC repository for the full licence text.
 *
 * vf_pushmpc: a thin libavfilter front end over the PushMPC engine module (pmeng.h), loaded at run time.
 *   - hardware frames in and out: D3D11 (zero copy into pushcore's D3D11 ingress; the output is a GPU texture of the
 *     same device), Vulkan (handed to the module when it takes Vulkan images; otherwise the copy fallback), CUDA
 *     (Linux, hwdec=nvdec: NVIDIA's engine copies device to device in and out; otherwise the copy fallback);
 *   - the copy fallback: when the module cannot take the input memory (no pushcore, no Vulkan engine) the filter
 *     downloads the frame, runs an engine of the module that takes those and uploads the result into a pool of the input's
 *     kind, so the graph's formats never change (10 bits deep for a film of 8 that leaves in HDR);
 *   - output rate x multiplier: out time base = in time base / multiplier, generated pts on the pair's real interval
 *     (exact for VFR), out frame_rate = in x multiplier (mpv reads it through buffersink as the nominal fps);
 *   - size change (upscaling), with the display aspect kept;
 *   - HDR: static and dynamic metadata pass through when the engine keeps the signal; pushcore's RGB output gets its
 *     own colour tags (HDR10 or sRGB);
 *   - cut guard: a timestamp discontinuity (seek, a backward or a long jump) never makes a pair; the engines add their
 *     own content-based scene-cut guard;
 *   - when the module is missing or fails to open: pass-through (the video keeps playing), with the reason logged;
 *   - when the engine fails in the film: the film's own pictures from there on, at their own dates (go_on_without).
 * Builds against libavfilter 8 (FFmpeg 5.0) up to 12 (FFmpeg 9.1).
 */

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1   /* dladdr */
#endif
#include "../../../base/decimal.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavutil/avassert.h"
#include "libavutil/avstring.h"
#include "libavutil/dovi_meta.h"
#include "libavutil/frame.h"
#include "libavutil/hwcontext.h"
#include "libavutil/imgutils.h"
#include "libavutil/internal.h"
#include "libavutil/mastering_display_metadata.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "libavutil/pixdesc.h"
#include "libavutil/time.h"

#include "config.h"
#include "version.h"   /* LIBAVFILTER_VERSION_INT (avfilter.h only has version_major.h) */
#include "avfilter.h"
#include "filters.h"
#include "formats.h"
#include "video.h"

#if LIBAVFILTER_VERSION_INT < AV_VERSION_INT(10, 4, 100)
#include "internal.h"
#endif

#if CONFIG_D3D11VA
#include "libavutil/hwcontext_d3d11va.h"
#endif
/* PM_HOOK_VULKAN: the runtime hook's private libavfilter (configured with --disable-everything, no --enable-vulkan, so it
 * links no Vulkan code of its own) still takes FFmpeg's Vulkan frames: only the public hwcontext_vulkan.h types are used,
 * against the pinned Vulkan-Headers (build-hook.sh, FFmpeg 7.1 and newer) */
#if CONFIG_VULKAN || defined(PM_HOOK_VULKAN)
#define PM_HAVE_VULKAN 1
#include "libavutil/hwcontext_vulkan.h"
/* zero copy into the engine's Vulkan engine: needs AVVulkanDeviceContext.qf (lavu 59.34, FFmpeg 7.1) */
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 34, 100)
#define PM_VK_ZERO_COPY 1
#else
#define PM_VK_ZERO_COPY 0
#endif
#else
#define PM_HAVE_VULKAN 0
#define PM_VK_ZERO_COPY 0
#endif

/* CUDA frames (AV_PIX_FMT_CUDA, NVDEC) on Linux: only AVCUDADeviceContext's public fields are read (cuda_ctx, stream),
 * so neither the CUDA SDK nor ffnvcodec is needed; the hook's private libavfilter gets it too. PM_NO_CUDA turns it off. */
#if defined(__linux__) && !defined(PM_NO_CUDA)
#define PM_HAVE_CUDA 1
#ifndef CUDA_VERSION
typedef struct CUctx_st *CUcontext;
typedef struct CUstream_st *CUstream;
/* FFmpeg 9.1's hwcontext_cuda.h also names CUDA arrays (frames context members only; never touched here): the same
 * definitions as ffnvcodec's dynlink_cuda.h so the structs' layout matches; unused by older FFmpeg */
typedef struct CUarray_st *CUarray;
typedef enum CUarray_format_enum {
    CU_AD_FORMAT_UNSIGNED_INT8 = 0x01, CU_AD_FORMAT_UNSIGNED_INT16 = 0x02, CU_AD_FORMAT_UNSIGNED_INT32 = 0x03, CU_AD_FORMAT_SIGNED_INT8 = 0x08,
    CU_AD_FORMAT_SIGNED_INT16 = 0x09, CU_AD_FORMAT_SIGNED_INT32 = 0x0a, CU_AD_FORMAT_HALF = 0x10, CU_AD_FORMAT_FLOAT = 0x20
} CUarray_format;
typedef struct CUDA_ARRAY3D_DESCRIPTOR_st {
    size_t Width;
    size_t Height;
    size_t Depth;
    CUarray_format Format;
    unsigned int NumChannels;
    unsigned int Flags;
} CUDA_ARRAY3D_DESCRIPTOR;
#define CUDA_VERSION 7050
#define PM_CUDA_OWN_TYPES 1
#endif
#include "libavutil/hwcontext_cuda.h"
#else
#define PM_HAVE_CUDA 0
#endif

#include "pmeng.h"
#include "pm_engine_module.h"   /* finds and loads the engine module */
#include "pm_lent.h"            /* what an engine has while a call of it is away */
#include "pm_formats.h"

/* libavfilter 10.4 (FFmpeg 7.1) moved frame_rate and hw_frames_ctx from AVFilterLink to FilterLink */
#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(10, 4, 100)
#define PM_FRAME_RATE(l) (ff_filter_link(l)->frame_rate)
#define PM_HW_FRAMES(l)  (ff_filter_link(l)->hw_frames_ctx)
#else
#define PM_FRAME_RATE(l) ((l)->frame_rate)
#define PM_HW_FRAMES(l)  ((l)->hw_frames_ctx)
#endif

/* a picture's time on the screen, in the link's time base (AVFrame.duration: FFmpeg 6.0) */
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 30, 100)
#define PM_DURATION(f) ((f)->duration)
#else
#define PM_DURATION(f) ((f)->pkt_duration)
#endif

#define PM_RING 32
#define PM_SURFACES 4   /* source pictures kept whole in the decoder's own memory: its pool is finite (mpv adds 6 for what comes after it) */

typedef struct PushMPCContext {
    const AVClass *class;

    /* options (the words of PushMPC's settings; empty = the saved setting / Auto) */
    char *smoother, *sharper, *backend, *engine_path, *core_dir, *adapter, *extra;
    double display_fps;
    int display_hdr;
    int passthrough_on_error;
    int wait_ms;

    const pmeng_api *api;
    void *eng;
    pmeng_output out;
    pmeng_device dev; pmeng_stream st; char opts[4096]; int tries;   /* what the engine was opened with, for open_again, and how often that was */
    AVRational out_sar, out_rate;
    int passthrough;              /* the source pictures go on as they are: no engine opened, or it failed in the film */
    char why[512]; int ours;      /* ... why (failed), and that the engine had no part in it (lost) */
    int stuck;                    /* one of its calls has not come back: it keeps what it was lent (heard) */
    Lent *lent;                   /* ... in this, which is no longer ours then */
    int off, off_seen;            /* ... because PushMPC is switched off; the pictures passed since it was asked last */
    int fallback;                 /* 1: download / CPU engine / upload */
    int colour_own;               /* CPU output with the engine's own colour (Linux NVIDIA engine: BT.709 / HDR10) */
    int act_logged;               /* activate() calls described in the verbose log (the first few of a stream) */
    int source_depth;             /* option: -1: the player converts every stream to 10 bits, so nobody knows what the film had */
    int K;                        /* output multiplier (time base divisor) */
    enum AVPixelFormat in_fmt, sw_fmt;
    AVBufferRef *out_frames;      /* the output pool (hardware output) */
    AVFrame *cpu_in;              /* fallback: the downloaded input */
    int in_w, in_h;
    AVRational in_sar;

    /* source bookkeeping, by submit sequence */
    uint64_t seq;                 /* next sequence number */
    int64_t pts[PM_RING];
    AVFrame *src[PM_RING];        /* the source pictures: whole from number `whole` on, of those before only their props */
    uint64_t whole, dropped, told;   /* ... what goes on by itself when the engine fails; so many are missing in the output then; missing(): 1 a picture is asked for, 2 the error is out; 3 the end is */
    uint64_t came;                /* so many source pictures have come out of the engine */
    int64_t last_pts, delta;      /* last source pts (in time base) and the typical interval */
    int have_last;
    int64_t last_out_pts, last_out_dur;
    uint64_t frames_in, frames_out, generated, discontinuities;

    /* interlaced input: measured in the picture until a verdict; aside: the generated outputs are
       dropped, so the source frames go on at the source rate */
    void *comb;
    int il_seen, il_flagged, il_done, aside;
    uint64_t aside_dropped;
    AVFrame *il_cpu;               /* hardware frames: the downloaded copy the meter reads (only while measuring) */
} PushMPCContext;

/* ------------------------------------------------------------------------------------------- setup */

#if CONFIG_D3D11VA
static void d3d11_lock(void *c)   { AVD3D11VADeviceContext *d = c; if (d->lock) d->lock(d->lock_ctx); }
static void d3d11_unlock(void *c) { AVD3D11VADeviceContext *d = c; if (d->unlock) d->unlock(d->lock_ctx); }
#endif

#if PM_VK_ZERO_COPY
#if !defined(FF_API_VULKAN_SYNC_QUEUES) || FF_API_VULKAN_SYNC_QUEUES
static void vk_lock_queue(void *c, uint32_t family, uint32_t index)
{
    AVHWDeviceContext *dc = c;
    AVVulkanDeviceContext *h = dc->hwctx;
FF_DISABLE_DEPRECATION_WARNINGS
    if (h->lock_queue)
        h->lock_queue(dc, family, index);
FF_ENABLE_DEPRECATION_WARNINGS
}
static void vk_unlock_queue(void *c, uint32_t family, uint32_t index)
{
    AVHWDeviceContext *dc = c;
    AVVulkanDeviceContext *h = dc->hwctx;
FF_DISABLE_DEPRECATION_WARNINGS
    if (h->unlock_queue)
        h->unlock_queue(dc, family, index);
FF_ENABLE_DEPRECATION_WARNINGS
}
#define PM_VK_HAVE_QUEUE_LOCK 1
#else
#define PM_VK_HAVE_QUEUE_LOCK 0
#endif

/* the engine's view of an FFmpeg Vulkan frame: one entry per plane (image, aspect, layout, timeline semaphore) */
static void vk_fill(pmeng_image *im, AVFrame *f)
{
    AVHWFramesContext *hwfc = (AVHWFramesContext *)f->hw_frames_ctx->data;
    AVVkFrame *vkf = (AVVkFrame *)f->data[0];
    const int planes = av_pix_fmt_count_planes(hwfc->sw_format);
    int nb_images = 0, p;
    while (nb_images < AV_NUM_DATA_POINTERS && vkf->img[nb_images])
        nb_images++;
    im->vk_planes = planes > 3 ? 3 : planes;
    for (p = 0; p < (int)im->vk_planes; p++) {
        const int img = nb_images == 1 ? 0 : p;
        im->vk[p].image = (void *)vkf->img[img];
        im->vk[p].aspect = nb_images == 1 && planes > 1 ? (VK_IMAGE_ASPECT_PLANE_0_BIT << p) : VK_IMAGE_ASPECT_COLOR_BIT;
        im->vk[p].layout = vkf->layout[img];
        im->vk[p].semaphore = (void *)vkf->sem[img];
        im->vk[p].value = vkf->sem_value[img];
    }
}
/* after the engine waited for value and signalled value + 1, leaving the images in GENERAL */
static void vk_after(AVFrame *f, int wrote)
{
    AVVkFrame *vkf = (AVVkFrame *)f->data[0];
    int i;
    for (i = 0; i < AV_NUM_DATA_POINTERS && vkf->img[i]; i++) {
        vkf->sem_value[i]++;
        vkf->layout[i] = VK_IMAGE_LAYOUT_GENERAL;
        vkf->access[i] = wrote ? VK_ACCESS_2_SHADER_WRITE_BIT : VK_ACCESS_2_SHADER_READ_BIT;
        vkf->queue_family[i] = VK_QUEUE_FAMILY_IGNORED;
    }
}
/* its lock: whoever uses the frame moves its semaphores on (FFmpeg's own copy of it too, as il_measure's), so what the engine is to wait for is read here alone, once nobody else can. im: NULL gives it back */
static void vk_hold(AVFrame *f, pmeng_image *im)
{
    AVHWFramesContext *hwfc = (AVHWFramesContext *)f->hw_frames_ctx->data;
    AVVulkanFramesContext *vfc = hwfc->hwctx;
    if (im && vfc->lock_frame)
        vfc->lock_frame(hwfc, (AVVkFrame *)f->data[0]);
    if (im)
        vk_fill(im, f);
    else if (vfc->unlock_frame)
        vfc->unlock_frame(hwfc, (AVVkFrame *)f->data[0]);
}
#endif

static void add_opt(char *buf, size_t size, const char *key, const char *val)
{
    if (!val || !*val)
        return;
    av_strlcatf(buf, size, "%s=%s\n", key, val);
}

static void add_words(char *buf, size_t size, const char *words)   /* "key=value|key=value" */
{
    char *p = buf + strlen(buf);
    if (words && *words)
        av_strlcatf(buf, size, "%s\n", words);
    for (; *p; p++)
        if (*p == '|')
            *p = '\n';
}

/* the formats that come and leave. As a rule the same one; a film of 8 bits in host memory that will be shown in HDR leaves with 10. The engine module says whether, by the user's settings and
 * the player's screen, before the graph's formats stand: they never change after. Only where a player takes the pictures itself: another filter would have to take the film's own too */
static int leaves_ten(const AVFilterContext *ctx, enum AVPixelFormat in)
{
    PushMPCContext *s = ctx->priv;
    char opts[4096] = "ask=hdr10\ntakes_hdr10=1\n", err[512] = "", num[16];
    pmeng_device dev = { sizeof(dev) };
    pmeng_stream st = { sizeof(st) };
    pmeng_output out = { sizeof(out) };
    void *eng;
    if (ten_of(in) == AV_PIX_FMT_NONE || strcmp(ctx->outputs[0]->dst->filter->name, "buffersink") || !(s->api = load_module((void *)ctx, s->engine_path)))
        return 0;
    dev.mem = PMENG_MEM_CPU;
    st.width = st.height = 2;   /* not known yet, and it does not matter */
    st.fmt = pmeng_fmt_of(in);
    add_opt(opts, sizeof(opts), "backend", s->backend);
    snprintf(num, sizeof(num), "%d", s->display_hdr);
    add_opt(opts, sizeof(opts), "display_hdr", s->display_hdr >= 0 ? num : NULL);
    add_words(opts, sizeof(opts), s->extra);
    if ((eng = s->api->open(&dev, &st, opts, &out, err, sizeof(err))))   /* a module from before this question */
        s->api->close(eng);
    return !eng && strstr(err, "leaves as HDR10");
}
#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(10, 4, 100)
#define PM_QUERY FILTER_QUERY_FUNC2(query_formats)
static int query_formats(const AVFilterContext *ctx, AVFilterFormatsConfig **cfg_in, AVFilterFormatsConfig **cfg_out)
#define PM_SAME_FORMATS() ff_set_common_formats_from_list2(ctx, cfg_in, cfg_out, (const int *)pix_fmts)
#else
#define PM_QUERY FILTER_QUERY_FUNC(query_formats)
static int query_formats(AVFilterContext *ctx)
#define PM_SAME_FORMATS() ff_set_common_formats_from_list(ctx, (const int *)pix_fmts)
#endif
{
    const AVFilterFormats *in = ctx->inputs[0]->incfg.formats;
    int ret;
    if (!in || !in->nb_formats)
        return AVERROR(EAGAIN);
    if (in->nb_formats > 1 || !leaves_ten(ctx, in->formats[0]))
        return PM_SAME_FORMATS();
    if ((ret = ff_formats_ref(ff_make_format_list((const int[]){ in->formats[0], AV_PIX_FMT_NONE }), &ctx->inputs[0]->outcfg.formats)) < 0)
        return ret;
    return ff_formats_ref(ff_make_format_list((const int[]){ ten_of(in->formats[0]), AV_PIX_FMT_NONE }), &ctx->outputs[0]->incfg.formats);
}

/* pushmpc-native.lua reads this line and adds the filter again (mpv hands it only warnings) */
static void ask_reopen(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    if (s->out.reopen)   /* once */
        return;
    s->out.reopen = 1;
    av_log(ctx, AV_LOG_WARNING, "a setting changed that needs a new start: add the filter again\n");
}

/* the filter opened while PushMPC was switched off: the user may switch it on while the film plays */
static void off_watch(AVFilterContext *ctx)
{
    enum { every = 48 };   /* pictures: two seconds of a film */
    PushMPCContext *s = ctx->priv;
    char opts[4096] = "", err[512] = "";
    pmeng_device dev = { sizeof(dev) };
    pmeng_stream st = { sizeof(st) };
    pmeng_output out;
    void *eng;
    if (!s->off || ++s->off_seen < every)
        return;
    s->off_seen = 0;
    st.width = s->in_w;
    st.height = s->in_h;
    memset(&out, 0, sizeof(out));
    out.structSize = sizeof(out);
    add_opt(opts, sizeof(opts), "ask", "enabled");   /* answered in err, nothing is opened */
    add_words(opts, sizeof(opts), s->extra);
    if ((eng = s->api->open(&dev, &st, opts, &out, err, sizeof(err))))
        s->api->close(eng);
    if (!eng && !strstr(err, "PushMPC is on"))
        return;
    s->off = 0;
    ask_reopen(ctx);
}

static int start_passthrough(AVFilterContext *ctx, const char *why)
{
    PushMPCContext *s = ctx->priv;
    if (!s->passthrough_on_error) {
        av_log(ctx, AV_LOG_ERROR, "%s\n", why);
        return AVERROR(EINVAL);
    }
    av_log(ctx, AV_LOG_WARNING, "%s: the video passes through unchanged\n", why);
    s->passthrough = 1;
    snprintf(s->why, sizeof(s->why), "%s", why);
    return 0;
}

/* what a call of the engine answered. One that has not come back (PMENG_STUCK, whichever call it was) keeps what it was lent as it is, before anything of it goes on or is freed: the picture
 * of this call (its, else NULL), the buffer it is read from, pictures in the decoder's own memory (PM_SURFACES at most; one in host memory is read inside its submit alone) and the
 * output's pool. Until the call is back, once for a call that hangs; no memory for a reference: the program is at its end anyway */
static int heard(PushMPCContext *s, int r, const AVFrame *its)
{
    Lent *l = s->lent;
    uint64_t i;
    if (r != PMENG_STUCK || s->stuck)
        return r;
    s->stuck = 1;
    lent_keep(l, its);
    lent_keep(l, s->cpu_in);
    for (i = s->whole; i < s->seq && !s->fallback; i++)
        if (s->src[i % PM_RING] && s->src[i % PM_RING]->hw_frames_ctx)
            lent_keep(l, s->src[i % PM_RING]);
    l->pool = s->out_frames ? av_buffer_ref(s->out_frames) : NULL;
    s->lent = NULL;
    lent_kept(l);
    return r;
}

/* the engine is open: it hears who is told when a call of it that was left has come back */
static int lends(PushMPCContext *s)
{
    if (!s->eng)
        return 0;
    if (!(s->lent = lent_new()))
        return AVERROR(ENOMEM);
    if (s->api->lent)   /* a module without it never says that a call is back: what that one had stays kept */
        s->api->lent(s->eng, lent_back, s->lent);
    return 0;
}

static void engine_close(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    char st[512] = "";
    if (!s->eng)
        return;
    heard(s, s->api->stats(s->eng, st, sizeof(st)), NULL);
    av_log(ctx, AV_LOG_VERBOSE, "%" PRIu64 " frames in, %" PRIu64 " out (%" PRIu64 " generated; %" PRIu64 " generated dropped: interlaced input), %" PRIu64
           " timestamp cuts; %s\n", s->frames_in, s->frames_out, s->generated, s->aside_dropped, s->discontinuities, st);
    if (s->api->end)
        heard(s, s->api->end(s->eng), NULL);
    else
        s->api->close(s->eng);
    s->eng = NULL;
    av_freep(&s->lent);   /* every call came back: nobody else has it */
    s->stuck = 0;   /* the next one is lent pictures of its own */
}

static int alloc_hw_pool(AVFilterContext *ctx, AVBufferRef *device_ref, enum AVPixelFormat hw, enum AVPixelFormat sw, int w, int h, int render_target)
{
    PushMPCContext *s = ctx->priv;
    AVHWFramesContext *fc;
    int ret;
    av_buffer_unref(&s->out_frames);
    s->out_frames = av_hwframe_ctx_alloc(device_ref);
    if (!s->out_frames)
        return AVERROR(ENOMEM);
    fc = (AVHWFramesContext *)s->out_frames->data;
    fc->format = hw;
    fc->sw_format = sw;
    fc->width = w;
    fc->height = h;
    fc->initial_pool_size = 0;    /* single textures, grown on demand (mpv holds a varying number of frames) */
#if CONFIG_D3D11VA
    if (hw == AV_PIX_FMT_D3D11) {
        AVD3D11VAFramesContext *dh = fc->hwctx;
        dh->BindFlags = D3D11_BIND_SHADER_RESOURCE | (render_target ? D3D11_BIND_RENDER_TARGET : 0);
    }
#endif
#if PM_VK_ZERO_COPY
    if (hw == AV_PIX_FMT_VULKAN && render_target) {   /* the engine writes it: one image per plane, storage usage */
        AVVulkanFramesContext *vh = fc->hwctx;
        vh->flags |= AV_VK_FRAME_FLAG_DISABLE_MULTIPLANE;
        vh->usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        vh->tiling = VK_IMAGE_TILING_OPTIMAL;
    }
#endif
    ret = av_hwframe_ctx_init(s->out_frames);
    if (ret < 0) {
        av_log(ctx, AV_LOG_ERROR, "cannot create the output pool (%s, %dx%d): %s\n", av_get_pix_fmt_name(sw), w, h, av_err2str(ret));
        av_buffer_unref(&s->out_frames);
    }
    return ret;
}

/* ------------------------------------------------------------------------------------------- interlaced input */
/* Measured in the picture as every PushMPC route measures it (the engine module's comb_*: content_detect.h CombMeter,
 * field combing on moving areas of the native luma, 24 moving frames, half or more combed = interlaced); the frames'
 * interlace flag is a prior (encoders flag progressive pictures too): logged, and handed to the meter (comb_flag)
 * only to break the tie on line-doubled frames: +1 when the frame says interlaced, -1 otherwise (a missing
 * flag is the decoder's default, and an AVFrame carries no stated field order). Hardware frames are downloaded for it
 * only while measuring. Interlaced: the filter steps aside, the generated outputs are dropped and the source frames go
 * on at the source rate (the graph's formats stay what they were negotiated as, so the real frame is the engine's real
 * output: no frame is generated from combed pictures). The verdict is kept for the stream (size, format, rate) in the
 * process: mpv rebuilds the graph on every seek, and the next instance starts aside; every instance measures again,
 * so a progressive stream of the same size and rate gets its frame generation back. After PM_IL_GIVE_UP frames without
 * a verdict (a still: no combing whatever its fields; or line-doubled frames left unjudged for want of a flag:
 * doubled-ambiguous) the stream counts as progressive (CombMeter::kGiveUp). */
#define PM_IL_GIVE_UP 240
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
#define PM_FRAME_INTERLACED(f) (((f)->flags & AV_FRAME_FLAG_INTERLACED) != 0)
#else
#define PM_FRAME_INTERLACED(f) ((f)->interlaced_frame != 0)
#endif
static struct { int w, h, fmt; AVRational fr; int il, measured, combed; } g_il_memo;

static int il_memo_is(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    const AVRational fr = PM_FRAME_RATE(ctx->inputs[0]);
    return g_il_memo.w == s->in_w && g_il_memo.h == s->in_h && g_il_memo.fmt == (int)s->sw_fmt &&
           g_il_memo.fr.num == fr.num && g_il_memo.fr.den == fr.den;
}

/* at config, once the engine is open */
static void il_start(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    s->il_seen = s->il_flagged = s->aside = 0;
    s->il_done = 1;
    if (s->comb && s->api)
        s->api->comb_free(s->comb);
    s->comb = NULL;
    if (!s->api->comb_new) {   /* all of comb_* or none */
        av_log(ctx, AV_LOG_INFO, "interlaced input is not measured: this engine module has no meter for it\n");
        return;
    }
    if (!(s->comb = s->api->comb_new()))
        return;
    s->il_done = 0;
    if (il_memo_is(ctx) && g_il_memo.il == 2) {
        s->aside = 1;
        av_log(ctx, AV_LOG_INFO, "interlaced: interlaced input (field combing measured on %d of %d moving frames), on this stream before: "
               "the source frames at the source rate (measured again)\n", g_il_memo.combed, g_il_memo.measured);
    }
}

/* one source frame (src: its host-memory copy when the copy fallback made one) */
static void il_measure(AVFilterContext *ctx, AVFrame *in, const AVFrame *src)
{
    PushMPCContext *s = ctx->priv;
    const AVFrame *c = src;
    uint32_t bps, shift;
    int v, cv, measured = 0, combed = 0, ambiguous;
    const char *why;
    if (s->il_done || !s->comb)
        return;
    if (s->il_seen < 3)
        av_log(ctx, AV_LOG_VERBOSE, "frame %d: flagged %s (a prior; the picture decides)\n", s->il_seen,
               PM_FRAME_INTERLACED(in) ? "interlaced" : "progressive");
    s->il_seen++;
    if (PM_FRAME_INTERLACED(in))
        s->il_flagged++;
    if (c->hw_frames_ctx) {
        int ret;
        if (!s->il_cpu && !(s->il_cpu = av_frame_alloc()))
            return;
        av_frame_unref(s->il_cpu);
        s->il_cpu->format = s->sw_fmt;
        if ((ret = av_hwframe_transfer_data(s->il_cpu, c, 0)) < 0) {
            av_log(ctx, AV_LOG_WARNING, "interlaced input is not measured: the frame could not be read (%s)\n", av_err2str(ret));
            s->il_done = 1;
            return;
        }
        c = s->il_cpu;
    }
    switch (c->format) {
    case AV_PIX_FMT_YUV420P: case AV_PIX_FMT_NV12: bps = 1; shift = 0; break;
    case AV_PIX_FMT_YUV420P10: bps = 2; shift = 2; break;
    case AV_PIX_FMT_P010: bps = 2; shift = 8; break;
    default:
        av_log(ctx, AV_LOG_INFO, "interlaced input is not measured on %s frames\n", av_get_pix_fmt_name(c->format));
        s->il_done = 1;
        return;
    }
    s->api->comb_flag(s->comb, PM_FRAME_INTERLACED(in) ? 1 : -1);
    v = s->api->comb_push(s->comb, c->data[0], c->linesize[0], (uint32_t)c->width, (uint32_t)c->height, bps, shift);
    /* telecine: measured on the same frames, and decided before the combing verdict counts (telecined
       film combs 2 of 5 frames: it must not be taken for interlaced video) */
    {
        int cm = 0, cc = 0, ph = 0, tff = 1;
        cv = s->api->comb_cadence(s->comb, &cm, &cc, &ph, &tff);
        if (cv == 0 && s->il_seen < PM_IL_GIVE_UP)
            return;
        if (cv == 2) {
            s->il_done = 1;
            av_frame_free(&s->il_cpu);
            av_log(ctx, AV_LOG_WARNING, "telecine: 2:3 pulldown measured (%d of %d moving frames combed, on phases %d-%d of the cycle of five, %s): "
                   "field matching and decimation in front of the filter give the film frames back\n", cc, cm, ph, (ph + 1) % 5,
                   tff ? "top field first" : "bottom field first");
            s->aside = 0;
            return;
        }
    }
    if (v == 0 && s->il_seen < PM_IL_GIVE_UP)
        return;
    s->il_done = 1;
    av_frame_free(&s->il_cpu);
    s->api->comb_counts(s->comb, &measured, &combed);
    /* the give-up without a combing verdict: line-doubled frames left unjudged for want of a flag, or a still stretch */
    ambiguous = v == 0 && s->api->comb_skipped(s->comb) >= 24;   /* CombMeter::kNeed */
    why = ambiguous ?" (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
                                : " (too little motion to tell: treated as progressive)";
    if (v == 0 && s->aside) {   /* a still stretch (a seek into one) or doubled-ambiguous frames: no evidence, the earlier verdict stands */
        av_log(ctx, AV_LOG_INFO, "interlacing: %s in %d frames; the source frames go on at the source rate\n",
               ambiguous ? "doubled-ambiguous frames (no field order, no interlaced flag)" : "too little motion to tell", s->il_seen);
        return;
    }
    {
        int judged = 0, top = 0, bottom = 0;
        s->api->comb_order(s->comb, &judged, &top, &bottom);
        av_log(ctx, AV_LOG_INFO, "interlacing: field order: top first on %d, bottom first on %d of %d judged frames\n", top, bottom, judged);
    }
    g_il_memo.w = s->in_w; g_il_memo.h = s->in_h; g_il_memo.fmt = (int)s->sw_fmt; g_il_memo.fr = PM_FRAME_RATE(ctx->inputs[0]);
    g_il_memo.il = v == 2 ? 2 : 1; g_il_memo.measured = measured; g_il_memo.combed = combed;
    if (v == 2) {
        av_log(ctx, AV_LOG_WARNING, "interlaced: interlaced input (field combing measured on %d of %d moving frames): "
               "the source frames at the source rate from here (no frame generation)\n", combed, measured);
        s->aside = 1;
        return;
    }
    av_log(ctx, AV_LOG_INFO, "progressive (measured): %d of %d moving frames combed%s; flags said %d of %d frames interlaced%s\n",
           combed, measured, v == 0 ? why : "", s->il_flagged, s->il_seen,
           s->aside ? "; frame generation again (the earlier verdict was another stream's)" : "");
    s->aside = 0;
}

static int config_output(AVFilterLink *outlink)
{
    AVFilterContext *ctx = outlink->src;
    PushMPCContext *s = ctx->priv;
    AVFilterLink *inlink = ctx->inputs[0];
    AVBufferRef *in_frames = PM_HW_FRAMES(inlink);
    AVHWFramesContext *ifc = in_frames ? (AVHWFramesContext *)in_frames->data : NULL;
    pmeng_device dev = { sizeof(dev) };
    pmeng_stream st = { sizeof(st) };
    char opts[4096] = "", err[512] = "", num[64];
    int ret;

    s->in_fmt = inlink->format;
    s->sw_fmt = ifc ? ifc->sw_format : inlink->format;
    s->in_w = inlink->w;
    s->in_h = inlink->h;
    s->in_sar = inlink->sample_aspect_ratio;
    s->K = 1;
    s->passthrough = s->off = s->off_seen = s->fallback = s->aside = 0;
    s->il_done = 1;   /* measured once an engine runs (il_start) */

    /* pass-through defaults (kept unless an engine opens) */
    outlink->w = inlink->w;
    outlink->h = inlink->h;
    outlink->time_base = inlink->time_base;
    outlink->sample_aspect_ratio = inlink->sample_aspect_ratio;
    PM_FRAME_RATE(outlink) = PM_FRAME_RATE(inlink);

    if (s->in_fmt == AV_PIX_FMT_D3D11)
        dev.mem = PMENG_MEM_D3D11;
    else if (s->in_fmt == AV_PIX_FMT_VULKAN)
        dev.mem = PMENG_MEM_VULKAN;
#if PM_HAVE_CUDA
    else if (s->in_fmt == AV_PIX_FMT_CUDA)
        dev.mem = PMENG_MEM_CUDA;
#endif
    else
        dev.mem = PMENG_MEM_CPU;
    if (dev.mem != PMENG_MEM_CPU && !ifc)
        return AVERROR(EINVAL);
#if CONFIG_D3D11VA
    if (dev.mem == PMENG_MEM_D3D11) {
        AVD3D11VADeviceContext *d = ifc->device_ctx->hwctx;
        dev.d3d11_device = d->device;
        dev.lock = d3d11_lock;
        dev.unlock = d3d11_unlock;
        dev.lock_ctx = d;
    }
#endif
#if PM_VK_ZERO_COPY
    if (dev.mem == PMENG_MEM_VULKAN) {
        AVHWDeviceContext *dc = ifc->device_ctx;
        AVVulkanDeviceContext *vk = dc->hwctx;
        int i;
        dev.vk_instance = (void *)vk->inst;
        dev.vk_physical_device = (void *)vk->phys_dev;
        dev.vk_device = (void *)vk->act_dev;
        dev.vk_get_instance_proc_addr = (void *)vk->get_proc_addr;
        for (i = 0; i < vk->nb_qf; i++)
            if (vk->qf[i].flags & VK_QUEUE_COMPUTE_BIT) {
                dev.vk_queue_family = vk->qf[i].idx;
                dev.vk_queue_index = 0;
                break;
            }
        if (i == vk->nb_qf)
            dev.vk_device = NULL;   /* no compute queue: the module refuses, the copy fallback runs */
#if PM_VK_HAVE_QUEUE_LOCK
        dev.vk_lock_queue = vk_lock_queue;
        dev.vk_unlock_queue = vk_unlock_queue;
        dev.vk_lock_ctx = dc;
#endif
    }
#endif

#if PM_HAVE_CUDA
    if (dev.mem == PMENG_MEM_CUDA) {
        AVCUDADeviceContext *cu = ifc->device_ctx->hwctx;
        dev.cuda_ctx = (void *)cu->cuda_ctx;
        dev.cuda_stream = (void *)cu->stream;
    }
#endif

    st.width = inlink->w;
    st.height = inlink->h;
    st.fmt = pmeng_fmt_of(s->sw_fmt);
    st.fps_num = PM_FRAME_RATE(inlink).num;
    st.fps_den = PM_FRAME_RATE(inlink).den;
    st.range = AVCOL_RANGE_UNSPECIFIED;
    st.matrix = AVCOL_SPC_UNSPECIFIED;
    st.primaries = AVCOL_PRI_UNSPECIFIED;
    st.transfer = AVCOL_TRC_UNSPECIFIED;
#if LIBAVFILTER_VERSION_INT >= AV_VERSION_INT(9, 15, 100)
    st.range = inlink->color_range;
    st.matrix = inlink->colorspace;
#endif
    if (st.fmt == PMENG_FMT_NONE)
        return start_passthrough(ctx, "unsupported input format");
    if (dev.mem == PMENG_MEM_D3D11 && s->sw_fmt == AV_PIX_FMT_P016)   /* Direct3D 11 copies it into no P010 texture */
        return start_passthrough(ctx, "a film of more than 10 bits decoded on the card");

    s->api = load_module(ctx, s->engine_path);
    if (!s->api)
        return start_passthrough(ctx, "the PushMPC engine module (" PM_ENGINE_FILE ") was not found");

    add_opt(opts, sizeof(opts), "smoother", s->smoother);
    add_opt(opts, sizeof(opts), "sharper", s->sharper);
    add_opt(opts, sizeof(opts), "backend", s->backend);
    add_opt(opts, sizeof(opts), "core_dir", s->core_dir);
    add_opt(opts, sizeof(opts), "adapter", s->adapter);
    if (s->display_fps > 0) {
        pm_decimal_text(num, sizeof(num), 6, s->display_fps);
        add_opt(opts, sizeof(opts), "display_fps", num);
    }
    if (s->display_hdr >= 0) {
        snprintf(num, sizeof(num), "%d", s->display_hdr);
        add_opt(opts, sizeof(opts), "display_hdr", num);
    }
    if (s->source_depth != 0) {
        snprintf(num, sizeof(num), "%d", s->source_depth);
        add_opt(opts, sizeof(opts), "source_bits", num);
    }
    snprintf(num, sizeof(num), "%d", s->wait_ms);   /* no call may take longer, and this filter knows what to do then (pmeng.h PMENG_STUCK) */
    add_opt(opts, sizeof(opts), "wait_ms", num);
    add_opt(opts, sizeof(opts), "takes_hdr10", "1");   /* pictures made HDR10 are told so downstream */
    add_opt(opts, sizeof(opts), "out_depth", outlink->format != inlink->format ? "10" : NULL);
    add_words(opts, sizeof(opts), s->extra);

    memset(&s->out, 0, sizeof(s->out));
    s->out.structSize = sizeof(s->out);
    s->eng = s->api->open(&dev, &st, opts, &s->out, err, sizeof(err));
    if (!s->eng && dev.mem != PMENG_MEM_CPU) {
        /* the module cannot take this memory at all: try its CPU engine behind the copy fallback */
        av_log(ctx, AV_LOG_INFO, "engine on %s frames: %s; trying the copy fallback\n", av_get_pix_fmt_name(s->in_fmt), err);
        dev.mem = PMENG_MEM_CPU;
        add_opt(opts, sizeof(opts), "lacks", s->out.lacks);   /* why this film has another engine: for the app */
        add_opt(opts, sizeof(opts), "out_depth", leaves_ten(ctx, s->sw_fmt) ? "10" : NULL);   /* the output's pool is not made yet */
        memset(&s->out, 0, sizeof(s->out));
        s->out.structSize = sizeof(s->out);
        s->eng = s->api->open(&dev, &st, opts, &s->out, err, sizeof(err));
    }
    if (!s->eng) {
        char why[640];
        s->off = strstr(err, "PushMPC is off") != NULL;
        snprintf(why, sizeof(why), "the engine did not open: %s", err);
        return start_passthrough(ctx, why);
    }
    if (lends(s) < 0)
        return AVERROR(ENOMEM);
    s->fallback = dev.mem != PMENG_MEM_CPU ? s->out.mem == PMENG_MEM_CPU : 0;
    if (dev.mem == PMENG_MEM_CPU && s->in_fmt != s->sw_fmt)
        s->fallback = 1;
    s->K = s->out.multiplier >= 1 && s->out.multiplier <= 16 ? (int)s->out.multiplier : 1;
    s->dev = dev; s->st = st; s->tries = 0;
    av_strlcpy(s->opts, opts, sizeof(s->opts));
    /* an engine writing YUV frames may convert the colour (non-zero fields that differ, or HDR10) */
    s->colour_own = (s->out.mem == PMENG_MEM_CPU || s->out.mem == PMENG_MEM_CUDA || s->out.mem == PMENG_MEM_VULKAN) &&
        (s->out.hdr_output || (s->out.range && s->out.range != st.range) || (s->out.matrix && s->out.matrix != st.matrix) ||
         (s->out.primaries && s->out.primaries != st.primaries) || (s->out.transfer && s->out.transfer != st.transfer));

    outlink->w = s->out.width ? (int)s->out.width : inlink->w;
    outlink->h = s->out.height ? (int)s->out.height : inlink->h;
    if (outlink->w != inlink->w || outlink->h != inlink->h) {
        AVRational sar = inlink->sample_aspect_ratio.num > 0 ? inlink->sample_aspect_ratio : (AVRational){ 1, 1 };
        outlink->sample_aspect_ratio = av_mul_q(sar, (AVRational){ inlink->w * outlink->h, outlink->w * inlink->h });
    }
    outlink->time_base = av_mul_q(inlink->time_base, (AVRational){ 1, s->K });
    if (PM_FRAME_RATE(inlink).num > 0 && PM_FRAME_RATE(inlink).den > 0)
        PM_FRAME_RATE(outlink) = av_mul_q(PM_FRAME_RATE(inlink), (AVRational){ s->K, 1 });

    s->out_sar = outlink->sample_aspect_ratio;
    s->out_rate = PM_FRAME_RATE(outlink);

    /* output memory */
    if (s->in_fmt == AV_PIX_FMT_D3D11 || s->in_fmt == AV_PIX_FMT_VULKAN || s->in_fmt == AV_PIX_FMT_CUDA) {
        const enum AVPixelFormat sw = av_fmt_of(s->out.fmt);
        if (sw == AV_PIX_FMT_NONE)
            return start_passthrough(ctx, "the engine reported an unknown output format");
        ret = alloc_hw_pool(ctx, ifc->device_ref, s->in_fmt, sw, outlink->w, outlink->h, !s->fallback);
        if (ret < 0)
            return ret;
        av_buffer_unref(&PM_HW_FRAMES(outlink));
        PM_HW_FRAMES(outlink) = av_buffer_ref(s->out_frames);
        if (!PM_HW_FRAMES(outlink))
            return AVERROR(ENOMEM);
    } else if (av_fmt_of(s->out.fmt) != outlink->format) {
        return start_passthrough(ctx, "the engine changed the CPU format, which this filter does not negotiate");
    }

    av_log(ctx, AV_LOG_INFO, "%s (%s) on %s frames%s: %dx%d -> %dx%d, x%d; %s\n", s->out.engine, g_api_from,
           av_get_pix_fmt_name(s->in_fmt), s->fallback ? " through the copy fallback" : (s->in_fmt == AV_PIX_FMT_D3D11 || s->in_fmt == AV_PIX_FMT_VULKAN || s->in_fmt == AV_PIX_FMT_CUDA) ? " (zero copy)" : "",
           inlink->w, inlink->h, outlink->w, outlink->h, s->K, s->out.description);
    il_start(ctx);
    return 0;
}

/* pass-through needs the output pool of the input (set before formats are final, so do it here as well) */
static int config_output_wrap(AVFilterLink *outlink)
{
    AVFilterContext *ctx = outlink->src;
    PushMPCContext *s = ctx->priv;
    int ret = config_output(outlink);
    if (ret < 0)
        return ret;
    if (s->passthrough) {
        AVBufferRef *in_frames = PM_HW_FRAMES(ctx->inputs[0]);
        if (in_frames) {
            av_buffer_unref(&PM_HW_FRAMES(outlink));
            PM_HW_FRAMES(outlink) = av_buffer_ref(in_frames);
            if (!PM_HW_FRAMES(outlink))
                return AVERROR(ENOMEM);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------- frames */

static void fill_image(pmeng_image *im, AVFrame *f, uint32_t mem, uint32_t fmt)
{
    int i;
    memset(im, 0, sizeof(*im));
    im->structSize = sizeof(*im);
    im->mem = mem;
    im->fmt = fmt;
    im->width = f->width;
    im->height = f->height;
    if (mem == PMENG_MEM_CPU) {
        for (i = 0; i < 4; i++) {
            im->data[i] = f->data[i];
            im->linesize[i] = f->linesize[i];
        }
    } else if (mem == PMENG_MEM_D3D11) {
        im->d3d11_texture = f->data[0];
        im->d3d11_slice = (uint32_t)(intptr_t)f->data[1];
    }
#if PM_HAVE_CUDA
    else if (mem == PMENG_MEM_CUDA) {   /* device pointers of the planes in the decoder's context */
        const AVHWFramesContext *fc = f->hw_frames_ctx ? (const AVHWFramesContext *)f->hw_frames_ctx->data : NULL;
        const int planes = fc ? av_pix_fmt_count_planes(fc->sw_format) : 2;
        for (i = 0; i < 3 && i < planes; i++) {
            im->cuda_ptr[i] = (uint64_t)(uintptr_t)f->data[i];
            im->cuda_pitch[i] = f->linesize[i];
        }
        im->cuda_planes = planes > 3 ? 3 : (uint32_t)planes;
    }
#endif
}

static void strip_side_data(AVFrame *f, const enum AVFrameSideDataType *types, int n)
{
    int i;
    for (i = 0; i < n; i++)
        av_frame_remove_side_data(f, types[i]);
}

/* the source pictures before number `upto` have come out: only what describes them stays, the made pictures between two take it */
static void let_go(PushMPCContext *s, uint64_t upto)
{
    for (; s->whole < upto; s->whole++) {
        AVFrame *f = s->src[s->whole % PM_RING];
        int i;
        for (i = 0; f && i < AV_NUM_DATA_POINTERS; i++) {
            av_buffer_unref(&f->buf[i]);
            f->data[i] = NULL;
        }
        if (f)
            av_buffer_unref(&f->hw_frames_ctx);
    }
}

/* the engine cannot go on (its words, or ours): what activate() then says and does is go_on_without */
static int failed(PushMPCContext *s, const char *what, const char *why)
{
    snprintf(s->why, sizeof(s->why), "%s: %s", what, why && *why ? why : "no reason given");
    return AVERROR_EXTERNAL;
}
/* ... or a picture did not get as far as the engine, or on from it: no doing of the engine's, and the module holds nothing against it either (pmeng.h without) */
static int lost(PushMPCContext *s, const char *what, int ret)
{
    snprintf(s->why, sizeof(s->why), "%s: %s", what, av_err2str(ret));
    s->ours = 1;
    return ret;
}

/* a source picture as the player handed it over, its times in the output's time base */
static int hand_on(AVFilterContext *ctx, AVFrame *in)
{
    PushMPCContext *s = ctx->priv;
    AVFilterLink *outlink = ctx->outputs[0];
    /* once an engine ran, the output may be of another size, format or pool than the film. The sink of a graph takes any picture (ff_filter_frame, every
       libavfilter we build for) and a player reads each one's own parameters; another filter behind this one only takes what it was set up for */
    if ((s->seq || s->K > 1) && strcmp(outlink->dst->filter->name, "buffersink") &&
        (in->format != outlink->format || in->width != outlink->w || in->height != outlink->h ||
         (in->hw_frames_ctx && (!PM_HW_FRAMES(outlink) || in->hw_frames_ctx->data != PM_HW_FRAMES(outlink)->data)))) {
        av_frame_free(&in);
        if (!s->dropped++)
            av_log(ctx, AV_LOG_WARNING, "the filter behind this one (%s) cannot take the film's own pictures\n", outlink->dst->filter->name);
        ask_reopen(ctx);
        return 0;
    }
    if (in->pts != AV_NOPTS_VALUE)
        in->pts *= s->K;
    PM_DURATION(in) *= s->K;
    s->last_out_pts = in->pts;
    s->last_out_dur = PM_DURATION(in) > 0 ? PM_DURATION(in) : s->delta * s->K;
    s->frames_out++;
    return ff_filter_frame(outlink, in);
}

/* the engine failed in the film: the pictures that were on their way and every later one go on as the player handed them over, at their own dates, until the
 * filter is opened again (a seek, another file, the user's change). Nothing here opens an engine: that takes up to seconds, on the thread that shows the film */
static int go_on_without(AVFilterContext *ctx, int ret)
{
    PushMPCContext *s = ctx->priv;
    AVFilterLink *outlink = ctx->outputs[0];
    uint64_t i;
    if (!*s->why)
        lost(s, "a picture could not be passed on", ret);
    av_log(ctx, AV_LOG_ERROR, "%s in the film%s: %s\n", s->ours ? "the engine was given up" : "the engine failed",
           s->passthrough_on_error ? ", which goes on without added pictures until the next seek or file" : "", s->why);
    if (!s->passthrough_on_error)
        return ret;
    if ((s->dropped = s->whole > s->came ? s->whole - s->came : 0) > 0)   /* it held more than this filter keeps of a decoder's surfaces (PM_SURFACES) */
        av_log(ctx, AV_LOG_WARNING, "%" PRIu64 " of the film's pictures were lost with it\n", s->dropped);
    s->passthrough = 1;
    if (s->api->without)
        heard(s, s->api->without(s->eng, s->why), NULL);   /* its end, and it may hang there: before its pictures go on */
    else
        engine_close(ctx);
    outlink->sample_aspect_ratio = s->in_sar;
    PM_FRAME_RATE(outlink) = PM_FRAME_RATE(ctx->inputs[0]);
    ret = 0;
    for (i = s->whole; i < s->seq && ret >= 0; i++) {
        AVFrame *f = s->src[i % PM_RING];
        s->src[i % PM_RING] = NULL;
        if (f)
            ret = hand_on(ctx, f);
    }
    s->whole = s->seq;
    return ret;
}

/* a film that is written to a file has no seek at which the filter is opened again: once, and where the engine makes the same output as before, it runs on here */
static void open_again(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    pmeng_output out;
    char err[512] = "";
    int i;
    if (s->tries++)
        return;
    memset(&out, 0, sizeof(out));
    out.structSize = sizeof(out);
    engine_close(ctx);
    s->eng = s->api->open(&s->dev, &s->st, s->opts, &out, err, sizeof(err));
    if (lends(s) < 0 || !s->eng || !pmeng_same_pictures(&out, &s->out)) {
        av_log(ctx, AV_LOG_WARNING, "no engine again in the film: %s\n", s->eng ? "it would make other pictures than the ones before" : err);
        engine_close(ctx);
        return;
    }
    av_log(ctx, AV_LOG_WARNING, "an engine runs again in the film: %s\n", out.engine);
    s->out = out;
    s->passthrough = s->have_last = s->ours = s->why[0] = 0;
    s->seq = s->whole = s->came = 0;
    for (i = 0; i < PM_RING; i++)
        av_frame_free(&s->src[i]);
    ctx->outputs[0]->sample_aspect_ratio = s->out_sar;
    PM_FRAME_RATE(ctx->outputs[0]) = s->out_rate;
}

static int emit_one(AVFilterContext *ctx, const pmeng_out_info *oi)
{
    pmeng_output now;
    int described;
    PushMPCContext *s = ctx->priv;
    AVFilterLink *outlink = ctx->outputs[0];
    const uint64_t src = oi->source;
    const int gen = oi->subframe > 0;
    const int m = oi->multiplier ? (int)oi->multiplier : s->K;
    const int64_t p1 = s->pts[src % PM_RING];
    const int64_t p0 = src > 0 ? s->pts[(src - 1) % PM_RING] : p1 - s->delta;
    const int64_t d = p1 > p0 ? p1 - p0 : s->delta;
    AVFrame *props = s->src[(gen && (int)oi->subframe * 2 < m && src > 0 ? src - 1 : src) % PM_RING];
    AVFrame *out = NULL, *cpu = NULL;
    pmeng_image im;
    int ret;

    if (s->fallback || s->in_fmt == AV_PIX_FMT_YUV420P || s->in_fmt == AV_PIX_FMT_YUV420P10 ||
        s->in_fmt == AV_PIX_FMT_NV12 || s->in_fmt == AV_PIX_FMT_P010) {
        if (s->out_frames) {      /* fallback into a hardware pool: write a CPU frame, then upload */
            cpu = av_frame_alloc();
            if (!cpu)
                return AVERROR(ENOMEM);
            cpu->format = ((AVHWFramesContext *)s->out_frames->data)->sw_format;
            cpu->width = outlink->w; cpu->height = outlink->h;
            if ((ret = av_frame_get_buffer(cpu, 0)) < 0)
                goto fail;
            fill_image(&im, cpu, PMENG_MEM_CPU, s->out.fmt);
        } else {
            out = ff_get_video_buffer(outlink, outlink->w, outlink->h);
            if (!out)
                return AVERROR(ENOMEM);
            fill_image(&im, out, PMENG_MEM_CPU, pmeng_fmt_of(outlink->format));
        }
    } else {
        out = av_frame_alloc();
        if (!out)
            return AVERROR(ENOMEM);
        if ((ret = av_hwframe_get_buffer(s->out_frames, out, 0)) < 0 && lost(s, "no picture for the output", ret))
            goto fail;
        out->width = outlink->w;
        out->height = outlink->h;
        fill_image(&im, out, s->out.mem, s->out.fmt);
    }

    {
#if PM_VK_ZERO_COPY
        const int vkw = !cpu && out && s->out.mem == PMENG_MEM_VULKAN;
        if (vkw)
            vk_hold(out, &im);
#endif
        ret = heard(s, s->api->write(s->eng, &im), cpu ? cpu : out);
#if PM_VK_ZERO_COPY
        if (vkw) {
            if (ret >= 0)
                vk_after(out, 1);
            vk_hold(out, NULL);
        }
#endif
    }
    if (ret < 0) {
        ret = failed(s, "write", s->api->last_error(s->eng));
        goto fail;
    }
    if (cpu) {
        out = av_frame_alloc();
        if (!out) {
            ret = AVERROR(ENOMEM);
            goto fail;
        }
        if (((ret = av_hwframe_get_buffer(s->out_frames, out, 0)) < 0 || (ret = av_hwframe_transfer_data(out, cpu, 0)) < 0) && lost(s, "upload", ret))
            goto fail;
        av_frame_free(&cpu);
    }

    if (props && (ret = av_frame_copy_props(out, props)) < 0)
        goto fail;
    out->width = outlink->w;
    out->height = outlink->h;
    out->sample_aspect_ratio = outlink->sample_aspect_ratio;
    out->pts = gen ? p0 * s->K + av_rescale(d * s->K, oi->subframe, m) : p1 * s->K;
    s->last_out_dur = av_rescale(d * s->K, 1, m);
    if (s->aside)   /* interlaced input: the real frame holds its whole interval */
        s->last_out_dur = d * s->K;
    PM_DURATION(out) = s->last_out_dur;
    if (gen) {
        static const enum AVFrameSideDataType per_frame[] = { AV_FRAME_DATA_A53_CC, AV_FRAME_DATA_SEI_UNREGISTERED, AV_FRAME_DATA_AFD };
        strip_side_data(out, per_frame, FF_ARRAY_ELEMS(per_frame));
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
        out->flags &= ~AV_FRAME_FLAG_KEY;
#endif
        out->pict_type = AV_PICTURE_TYPE_NONE;
    }
    memset(&now, 0, sizeof(now));
    now.structSize = sizeof(now);
    described = s->api->describe && heard(s, s->api->describe(s->eng, &now), NULL) == 1;
    if (described && now.reopen)
        ask_reopen(ctx);
    else if (described)
        s->out.reopen = 0;
    s->colour_own |= described && now.hdr_output && s->out.mem != PMENG_MEM_D3D11;   /* a film known only now for an ordinary one may be made HDR10 */
    if ((!s->fallback && s->out.mem != PMENG_MEM_CPU && s->out.fmt != pmeng_fmt_of(s->sw_fmt)) || s->colour_own) {
        /* the engine's own colour (pushcore: RGB, HDR10 or sRGB) */
        static const enum AVFrameSideDataType dynamic[] = { AV_FRAME_DATA_DOVI_RPU_BUFFER, AV_FRAME_DATA_DOVI_METADATA,
                                                            AV_FRAME_DATA_DYNAMIC_HDR_PLUS,
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100)
                                                            AV_FRAME_DATA_DYNAMIC_HDR_VIVID,
#endif
                                                          };
        static const enum AVFrameSideDataType stat[] = { AV_FRAME_DATA_MASTERING_DISPLAY_METADATA, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL };
        /* the engine's colour as it stands now: what the film is may be known at its first picture only */
        if (described) {
            s->out.range = now.range, s->out.matrix = now.matrix, s->out.primaries = now.primaries;
            s->out.transfer = now.transfer, s->out.hdr_output = now.hdr_output;
        }
        /* colour_own: only what the engine names (0 keeps the frame's own) */
        if (s->out.range || !s->colour_own) out->color_range = s->out.range;
        if (s->out.matrix || !s->colour_own) out->colorspace = s->out.matrix;
        if (s->out.primaries || !s->colour_own) out->color_primaries = s->out.primaries;
        if (s->out.transfer || !s->colour_own) out->color_trc = s->out.transfer;
        /* the engine's HDR fields as they stand now (a live HDR curve change rewrites them) */
        if (described) {
            s->out.keep_dynamic_hdr = now.keep_dynamic_hdr;
            s->out.replace_static_hdr = now.replace_static_hdr;
            s->out.mastering_peak_nits = now.mastering_peak_nits;
            s->out.mastering_min_nits = now.mastering_min_nits;
            s->out.max_cll_nits = now.max_cll_nits;
            s->out.max_fall_nits = now.max_fall_nits;
        }
        if (!s->out.keep_dynamic_hdr)
            strip_side_data(out, dynamic, FF_ARRAY_ELEMS(dynamic));
        if (!s->out.hdr_output || s->out.replace_static_hdr)   /* replaced: the engine's whole static block (OutputSideRule) */
            strip_side_data(out, stat, FF_ARRAY_ELEMS(stat));
        if (s->out.hdr_output && s->out.replace_static_hdr) {
            AVContentLightMetadata *cl = av_content_light_metadata_create_side_data(out);
            if (cl) {
                cl->MaxCLL = (unsigned)s->out.max_cll_nits;
                cl->MaxFALL = (unsigned)s->out.max_fall_nits;
            }
        }
        if (s->out.hdr_output && s->out.mastering_peak_nits > 0 && !av_frame_get_side_data(out, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA)) {
            AVMasteringDisplayMetadata *md = av_mastering_display_metadata_create_side_data(out);
            if (md) {     /* BT.2020 primaries, D65 */
                static const int prim[3][2] = { { 34000, 16000 }, { 13250, 34500 }, { 7500, 3000 } };
                int i;
                for (i = 0; i < 3; i++) {
                    md->display_primaries[i][0] = av_make_q(prim[i][0], 50000);
                    md->display_primaries[i][1] = av_make_q(prim[i][1], 50000);
                }
                md->white_point[0] = av_make_q(15635, 50000);
                md->white_point[1] = av_make_q(16450, 50000);
                md->max_luminance = av_d2q(s->out.mastering_peak_nits, 1000000);
                md->min_luminance = av_d2q(s->out.mastering_min_nits, 1000000);
                md->has_primaries = md->has_luminance = 1;
            }
        }
    }

    s->last_out_pts = out->pts;
    s->frames_out++;
    if (gen)
        s->generated++;
    else
        let_go(s, s->came = src + 1);
    return ff_filter_frame(outlink, out);

fail:
    av_frame_free(&cpu);
    av_frame_free(&out);
    heard(s, s->api->skip(s->eng), NULL);
    return ret;
}

/* how long, ms, the engine may be busy and give nothing: its own word (pmeng.h patience), never longer than wait_ms; 0: it is starting, or it cannot say */
static uint32_t patience(PushMPCContext *s)
{
    const uint32_t ms = s->api->patience ? s->api->patience(s->eng) : 0;
    return FFMIN(ms, (uint32_t)s->wait_ms);
}

/* takes the ready outputs; timeout_ms for the first one; until = keep waiting while outputs are pending */
static int drain(AVFilterContext *ctx, uint32_t timeout_ms, int until_empty)
{
    PushMPCContext *s = ctx->priv;
    pmeng_out_info oi = { sizeof(oi) };
    int ret, n = 0;
    for (;;) {
        ret = heard(s, s->api->peek(s->eng, &oi, n == 0 || until_empty ? timeout_ms : 0), NULL);
        if (ret < 0)
            return failed(s, "engine", s->api->last_error(s->eng));
        if (ret == 0) {
            if (until_empty && s->api->pending(s->eng) > 0 && timeout_ms > 0)
                return failed(s, "the end", "the last pictures did not arrive in time");
            return n;
        }
        if (oi.source >= s->seq) {   /* nothing of ours (cannot happen with a well-behaved module) */
            heard(s, s->api->skip(s->eng), NULL);
            continue;
        }
        if (s->aside && oi.subframe > 0) {   /* interlaced input: no generated frames, the source frames at the source rate */
            heard(s, s->api->skip(s->eng), NULL);
            s->aside_dropped++;
            continue;
        }
        if ((ret = emit_one(ctx, &oi)) < 0)
            return ret;
        n++;
    }
}

/* in: this filter's from here on (src[]) */
static int process(AVFilterContext *ctx, AVFrame *in)
{
    PushMPCContext *s = ctx->priv;
    uint32_t flags = 0;
    pmeng_image im;
    AVFrame *src = in;
    int64_t pts = in->pts, now, last = 0, step, busy = 0, still = 0;   /* of a busy engine, us: so long it is waited for, and so long it has given nothing though it was not starting */
    uint32_t ms;
    int ret;

    s->frames_in++;
    if (pts == AV_NOPTS_VALUE)
        pts = s->have_last ? s->last_pts + (s->delta > 0 ? s->delta : 1) : 0;
    /* timestamp cut guard: first frame, backwards, or a gap of more than 4 typical intervals */
    if (!s->have_last || pts <= s->last_pts || (s->delta > 0 && pts - s->last_pts > 4 * s->delta)) {
        flags |= PMENG_SUBMIT_DISCONTINUITY;
        if (s->have_last)
            s->discontinuities++;
    } else {
        const int64_t d = pts - s->last_pts;
        s->delta = s->delta > 0 ? (s->delta * 7 + d + 4) / 8 : d;
    }
    if (!s->have_last && s->delta <= 0 && PM_FRAME_RATE(ctx->inputs[0]).num > 0)
        s->delta = av_rescale_q(1, av_inv_q(PM_FRAME_RATE(ctx->inputs[0])), ctx->inputs[0]->time_base);
    if (s->delta <= 0)
        s->delta = 1;

    /* bookkeeping before submit: outputs of this frame may be ready right away */
    let_go(s, s->seq + 1 > (in->hw_frames_ctx ? PM_SURFACES : PM_RING) ? s->seq + 1 - (in->hw_frames_ctx ? PM_SURFACES : PM_RING) : 0);
    in->pts = pts;
    av_frame_free(&s->src[s->seq % PM_RING]);
    s->src[s->seq % PM_RING] = in;
    s->pts[s->seq % PM_RING] = pts;
    s->seq++;
    s->last_pts = pts;
    s->have_last = 1;

    if (s->fallback && in->hw_frames_ctx) {
        if (!s->cpu_in && !(s->cpu_in = av_frame_alloc()))
            return AVERROR(ENOMEM);
        av_frame_unref(s->cpu_in);
        s->cpu_in->format = s->sw_fmt;
        if ((ret = av_hwframe_transfer_data(s->cpu_in, in, 0)) < 0)
            return lost(s, "download", ret);
        src = s->cpu_in;
        fill_image(&im, src, PMENG_MEM_CPU, pmeng_fmt_of(s->sw_fmt));
        im.width = s->in_w;
        im.height = s->in_h;
    } else if (s->in_fmt == AV_PIX_FMT_D3D11) {
        fill_image(&im, in, PMENG_MEM_D3D11, pmeng_fmt_of(s->sw_fmt));
    } else if (s->in_fmt == AV_PIX_FMT_VULKAN) {
        fill_image(&im, in, PMENG_MEM_VULKAN, pmeng_fmt_of(s->sw_fmt));
    } else if (s->in_fmt == AV_PIX_FMT_CUDA) {
        fill_image(&im, in, PMENG_MEM_CUDA, pmeng_fmt_of(s->sw_fmt));
    } else {
        fill_image(&im, in, PMENG_MEM_CPU, pmeng_fmt_of(s->in_fmt));
    }
    il_measure(ctx, in, src);   /* interlaced input: before the frame goes to the engine */
    im.range = in->color_range;
    im.matrix = in->colorspace;
    im.primaries = in->color_primaries;
    im.transfer = in->color_trc;
    pmeng_image_hdr_meta(&im, in);   /* the frame's HDR10 static metadata (0 = none), its Dolby Vision RPU header */

    for (;;) {
#if PM_VK_ZERO_COPY
        const int vkin = !s->fallback && s->in_fmt == AV_PIX_FMT_VULKAN;
        if (vkin)
            vk_hold(in, &im);
#endif
        ret = heard(s, s->api->submit(s->eng, &im, av_rescale_q(pts, ctx->inputs[0]->time_base, AV_TIME_BASE_Q), flags), src);
#if PM_VK_ZERO_COPY
        if (vkin) {
            if (ret == PMENG_OK)
                vk_after(in, 0);
            vk_hold(in, NULL);
        }
#endif
        if (ret != PMENG_BUSY)
            break;
        now = av_gettime_relative();
        step = last ? FFMIN(FFMAX(now - last, 0), 1000000) : 0;   /* a look every 20 ms: what took more than a second was no time of the engine's, the PC slept or its clock was set */
        last = now;
        busy += step;
        still = (ms = patience(s)) ? still + step : 0;
        if (busy > s->wait_ms * INT64_C(1000) || still > ms * INT64_C(1000)) {
            snprintf(s->why, sizeof(s->why), "submit: the engine stayed busy and gave no picture for %d ms%s", (int)(busy / 1000), ms ? "" : ", since its start");
            return AVERROR_EXTERNAL;
        }
        if ((ret = drain(ctx, 20, 0)) < 0)
            return ret;
        if (ret)
            last = busy = still = 0;
    }
    if (ret < 0)
        return failed(s, "submit", s->api->last_error(s->eng));
    return drain(ctx, 0, 0);
}

/* Pictures are missing in the output: an error, once, so that no short file ends as if it were whole. Who writes one stops there. A player ignores it and goes on
 * feeding, but only while the source has a request open (mpv f_lavfi.c), so that comes first and the error after it (ready: below a request's 100). Behind the end
 * (ended) a player never asks again, and an error in place of the end would hold it for ever: the end goes out first and the error in a run of its own, which only
 * who pushes the graph until nothing is left to do gives (ffmpeg, AV_BUFFERSRC_FLAG_PUSH) */
static int missing(AVFilterContext *ctx, AVFilterLink *inlink)
{
    PushMPCContext *s = ctx->priv;
    if (s->told++) {
        av_log(ctx, AV_LOG_ERROR, "pictures of the film are missing here, %" PRIu64 " so far (%s)\n", s->dropped, s->why);
        return AVERROR_EXTERNAL;
    }
    ff_inlink_request_frame(inlink);
    ff_filter_set_ready(ctx, 1);
    return 0;
}

static int activate(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    AVFilterLink *inlink = ctx->inputs[0];
    AVFilterLink *outlink = ctx->outputs[0];
    AVFrame *in = NULL;
    int64_t pts;
    uint32_t ms;
    int ret, status;

    if (s->told == 3) {
        s->told++;
        return AVERROR_EXTERNAL;
    }
    FF_FILTER_FORWARD_STATUS_BACK(outlink, inlink);

    ret = ff_inlink_consume_frame(inlink, &in);
    if (ret < 0)
        return ret;
    if (ret > 0) {
        if (s->passthrough) {
            const int again = s->eng && s->api->without ? heard(s, s->api->without(s->eng, s->why), NULL) : 0;   /* the status text goes on with the film */
            off_watch(ctx);
            if (again == 1)
                ask_reopen(ctx);
            else if (again == 2)
                open_again(ctx);
        }
        if (s->passthrough)
            ret = hand_on(ctx, in);
        else if ((ret = process(ctx, in)) < 0)
            ret = go_on_without(ctx, ret);
        if (ret < 0)
            return ret;
        if (ff_inlink_queued_frames(inlink) > 0) {
            ff_filter_set_ready(ctx, 100);
            return 0;
        }
        /* the frame gave no output yet (an engine holding outputs back: Dedup's lookahead, a GPU pair): pass the
           request on, or nothing asks the source again. mpv's lavfi wrapper feeds a frame only when the buffersrc saw
           a failed request, and the buffersink does not ask again while its own request stands: Plex for Mac with the
           Vulkan host engine stopped after frame 0 (mpv-native run 45948718958: 1 source, 0 outputs, 120 s) */
        if (s->act_logged < 24 && !s->passthrough) {   /* where a host that feeds on request stops (Plex for Mac, macOS 15) */
            s->act_logged++;
            av_log(ctx, AV_LOG_VERBOSE, "activate: frame %" PRIu64 " in, %" PRIu64 " out; output wanted %d (then asked upstream), engine holds %u\n",
                   s->frames_in, s->frames_out, ff_outlink_frame_wanted(outlink), s->api->pending(s->eng));
        }
        if (s->dropped && s->told < 2 && ff_outlink_frame_wanted(outlink))
            return missing(ctx, inlink);
        FF_FILTER_FORWARD_WANTED(outlink, inlink);
        return 0;
    }

    if (ff_inlink_acknowledge_status(inlink, &status, &pts)) {
        if (!s->passthrough) {
            if (s->api->finish)
                heard(s, s->api->finish(s->eng), NULL);   /* Dedup's held-back outputs */
            if ((ret = drain(ctx, (ms = patience(s)) ? ms : (uint32_t)s->wait_ms, 1)) < 0 && (ret = go_on_without(ctx, ret)) < 0)
                status = ret;   /* the end comes all the same: a player waits for it */
        }
        if (s->seq || s->K > 1)   /* an engine ran: the output has dates of its own */
            pts = s->frames_out ? s->last_out_pts + s->last_out_dur : av_rescale(pts, s->K, 1);
        ff_outlink_set_status(outlink, status, pts);
        if (s->dropped) {
            av_log(ctx, AV_LOG_ERROR, "%" PRIu64 " of the film's pictures are missing here\n", s->dropped);
            s->told = 3;
            ff_filter_set_ready(ctx, 1);
        }
        return 0;
    }

    if (s->act_logged < 24 && !s->passthrough) {
        s->act_logged++;
        av_log(ctx, AV_LOG_VERBOSE, "activate: no frame queued (%" PRIu64 " in, %" PRIu64 " out); output wanted %d\n",
               s->frames_in, s->frames_out, ff_outlink_frame_wanted(outlink));
    }
    if (s->dropped && s->told < 2 && ff_outlink_frame_wanted(outlink))
        return missing(ctx, inlink);
    FF_FILTER_FORWARD_WANTED(outlink, inlink);
    return FFERROR_NOT_READY;
}

/* "set": engine options changed while the film runs, key=value|key=value (pmeng.h set). Refused where the engine cannot
   take them: the host then adds the filter again */
static int process_command(AVFilterContext *ctx, const char *cmd, const char *arg, char *res, int res_len, int flags)
{
    PushMPCContext *s = ctx->priv;
    char opts[1024] = "";
    if (strcmp(cmd, "set") || s->passthrough || !s->api->set)
        return AVERROR(ENOSYS);
    add_words(opts, sizeof(opts), arg);
    return heard(s, s->api->set(s->eng, opts), NULL) == 1 ? 0 : AVERROR(ENOSYS);
}

static av_cold int init(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    s->K = 1;
    return 0;
}

static av_cold void uninit(AVFilterContext *ctx)
{
    PushMPCContext *s = ctx->priv;
    int i;
    engine_close(ctx);
    for (i = 0; i < PM_RING; i++)
        av_frame_free(&s->src[i]);
    av_frame_free(&s->cpu_in);
    av_buffer_unref(&s->out_frames);
    av_frame_free(&s->il_cpu);
    if (s->comb && s->api)
        s->api->comb_free(s->comb);
    s->comb = NULL;
}

#define OFFSET(x) offsetof(PushMPCContext, x)
#define FLAGS (AV_OPT_FLAG_FILTERING_PARAM | AV_OPT_FLAG_VIDEO_PARAM)
static const AVOption pushmpc_options[] = {
    { "smoother", "frame generation: auto, off, 2..16 (multiplier)", OFFSET(smoother), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "sharper", "upscaling / clean-up: auto, off, 1..4", OFFSET(sharper), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "backend", "engine: auto, nvidia (pushcore), portable", OFFSET(backend), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "engine", "path of the engine module", OFFSET(engine_path), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "core_dir", "pushcore folder (Windows)", OFFSET(core_dir), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "adapter", "GPU for the engine (warp: the software adapter, for tests)", OFFSET(adapter), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "extra", "more engine settings, key=value|key=value", OFFSET(extra), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "display_fps", "display refresh rate (0: the engine finds out, or x2)", OFFSET(display_fps), AV_OPT_TYPE_DOUBLE, { .dbl = 0 }, 0, 1000, FLAGS },
    { "display_hdr", "the player presents HDR10 (-1: the engine finds out)", OFFSET(display_hdr), AV_OPT_TYPE_INT, { .i64 = -1 }, -1, 1, FLAGS },
    { "passthrough", "pass the video through when the engine is missing, does not open or fails in the film", OFFSET(passthrough_on_error), AV_OPT_TYPE_BOOL, { .i64 = 1 }, 0, 1, FLAGS },
    { "wait_ms", "longest wait for the engine, ms (one that has begun to give pictures says itself how long it may take)", OFFSET(wait_ms), AV_OPT_TYPE_INT, { .i64 = 10000 }, 100, 120000, FLAGS },
    { "source_depth", "bits of the source before the player converted it (0: as it arrives; -1: every stream converted, unknown)", OFFSET(source_depth), AV_OPT_TYPE_INT, { .i64 = 0 }, -1, 0, FLAGS },
    { NULL }
};

AVFILTER_DEFINE_CLASS(pushmpc);

static const AVFilterPad pushmpc_inputs[] = {
    {
        .name = "default", .type = AVMEDIA_TYPE_VIDEO,
    },
};

static const AVFilterPad pushmpc_outputs[] = {
    {
        .name         = "default", .type = AVMEDIA_TYPE_VIDEO,
        .config_props = config_output_wrap,
    },
};

#if LIBAVFILTER_VERSION_MAJOR >= 11
const FFFilter ff_vf_pushmpc = {
    .p.name         = "pushmpc",
    .p.description  = NULL_IF_CONFIG_SMALL("PushMPC frame generation and upscaling (pushcore, portable engines)."),
    .p.priv_class   = &pushmpc_class,
    .p.flags        = AVFILTER_FLAG_HWDEVICE,
    .priv_size      = sizeof(PushMPCContext),
    .init           = init,
    .uninit         = uninit,
    .activate       = activate,
    .process_command = process_command,
    FILTER_INPUTS(pushmpc_inputs),
    FILTER_OUTPUTS(pushmpc_outputs),
    PM_QUERY,
    .flags_internal = FF_FILTER_FLAG_HWFRAME_AWARE,
};
#else
const AVFilter ff_vf_pushmpc = {
    .name           = "pushmpc",
    .description    = NULL_IF_CONFIG_SMALL("PushMPC frame generation and upscaling (pushcore, portable engines)."),
    .priv_class     = &pushmpc_class,
#ifdef AVFILTER_FLAG_HWDEVICE
    .flags          = AVFILTER_FLAG_HWDEVICE,
#endif
    .priv_size      = sizeof(PushMPCContext),
    .init           = init,
    .uninit         = uninit,
    .activate       = activate,
    .process_command = process_command,
    FILTER_INPUTS(pushmpc_inputs),
    FILTER_OUTPUTS(pushmpc_outputs),
    PM_QUERY,
    .flags_internal = FF_FILTER_FLAG_HWFRAME_AWARE,
};
#endif
