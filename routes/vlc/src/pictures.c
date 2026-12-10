/*
 * pictures.c: the planes of a picture, where output pictures come from, and VLC's converter in front of the engine.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#define BITS12 12
bool Supported(vlc_fourcc_t c, int *bits)
{
    switch (c) {
    case VLC_CODEC_I420: case VLC_CODEC_J420: case VLC_CODEC_YV12:
        *bits = 8; return true;
    case VLC_CODEC_I420_10L:
        *bits = 10; return true;
    case VLC_CODEC_I420_12L:
        *bits = BITS12; return true;
    case VLC_CODEC_I420_16L:
        *bits = 16; return true;
    default:
        return false;
    }
}

void PlanesIn(const picture_t *p, const video_format_t *f, int bps, pm_yuv *y)
{
    for (int i = 0; i < PM_PLANES; i++) {
        const int sx = i ? f->i_x_offset / 2 : f->i_x_offset, sy = i ? f->i_y_offset / 2 : f->i_y_offset;
        y->data[i] = p->p[i].p_pixels + (ptrdiff_t)sy * p->p[i].i_pitch + (ptrdiff_t)sx * bps;
        y->stride[i] = p->p[i].i_pitch;
    }
}

void PlanesOut(picture_t *p, const video_format_t *f, int bps, pm_yuv_out *y)
{
    for (int i = 0; i < PM_PLANES; i++) {
        const int sx = i ? f->i_x_offset / 2 : f->i_x_offset, sy = i ? f->i_y_offset / 2 : f->i_y_offset;
        y->data[i] = p->p[i].p_pixels + (ptrdiff_t)sy * p->p[i].i_pitch + (ptrdiff_t)sx * bps;
        y->stride[i] = p->p[i].i_pitch;
    }
}

void PicsOpen(struct filter_sys_t *sys, int alloc) { sys->pics.alloc = alloc; }
picture_t *NewOut(filter_t *f, struct filter_sys_t *sys)
{
    /* hardware formats: a surface of PushMPC's own pool on the decoder's device */
    if (Hw(sys)) {
        picture_t *p = pm_hw_new_picture(Hw(sys));
        if (!p) { sys->pics.no_surface++; sys->pics.alloc_fail++; }
        return p;
    }
#ifdef _WIN32
    if (sys->pics.ring) {            /* zero copy: our own D3D11 pictures first, VLC's pool when the ring is all in use */
        picture_t *r = RingGet(sys->pics.ring, &f->fmt_out.video);
        if (r) { sys->pics.ring_out++; return r; }
    }
#endif
    /* filter_NewPicture: the vout's private pool, or the heap once an interactive filter (pushmpc_out) follows */
    picture_t *p = sys->pics.alloc == 2 ? picture_NewFromFormat(&f->fmt_out.video) : filter_NewPicture(f);
    if (!p) { sys->pics.alloc_fail++; return NULL; }
    if (sys->pics.alloc == 2) sys->pics.heap_out++; else sys->pics.pool_out++;
    return p;
}
void PicsMissed(struct filter_sys_t *sys) { sys->pics.alloc_fail++; }
pm_pic_counts PicsCounts(const struct filter_sys_t *sys)
{
    const pm_pics *p = &sys->pics;
    return (pm_pic_counts){ .pool = p->pool_out, .heap = p->heap_out, .failed = p->alloc_fail, .ring = p->ring_out, .no_surface = p->no_surface };
}
#ifdef _WIN32
void PicsSetRing(struct filter_sys_t *sys, pm_ring *ring) { sys->pics.ring = ring; }
void PicsDropRing(struct filter_sys_t *sys)
{
    if (sys->pics.ring) RingRelease(sys->pics.ring);   /* pictures still on their way keep it alive */
    sys->pics.ring = NULL;
}
#endif
/* pushmpc_out in the interactive chain: the static filter then gets heap pictures (VoutVideoFilterStaticNewPicture) */
static bool OutFilterInChain(filter_t *f)
{
    char *chain = var_InheritString(f, "video-filter");
    const bool in = chain && strstr(chain, "pushmpc_out") != NULL;
    free(chain);
    return in;
}
/* the zero-copy ring, or heap pictures with pushmpc_out */
bool PicsCanWait(filter_t *f, const struct filter_sys_t *sys, bool zc)
{
#ifdef _WIN32
    const bool ring = sys->pics.ring != NULL;
#else
    const bool ring = false;
#endif
    return zc ? ring : sys->pics.alloc == 2 || OutFilterInChain(f);
}
void PicsGrow(struct filter_sys_t *sys, int size)
{
#ifdef _WIN32
    if (sys->pics.ring) RingGrow(sys->pics.ring, size);
#else
    (void)sys; (void)size;
#endif
}

static picture_t *DownloadBufferNew(filter_t *inner)
{
    filter_t *f = (filter_t *)inner->owner.sys;
    return picture_NewFromFormat(&f->fmt_out.video);
}

/* Hardware decoder output (D3D11 'DX11'/'DX10', VideoToolbox 'CVPN'/'CVPP', D3D9, ...): if VLC refused us, it would
 * put its own converter in front of us inside a "chain" filter, and that wrapper returns one picture per input, so
 * every generated frame would be dropped ("dropping pictures"). Instead we run VLC's converter ourselves and output
 * I420 / I0AL; VLC then converts our output back for the display after the static chain (CPU upload). */
bool SetupDownload(filter_t *f, struct filter_sys_t *sys, int *bits)
{
    const vlc_fourcc_t c = f->fmt_in.video.i_chroma;
    const vlc_chroma_description_t *d = vlc_fourcc_GetChromaDescription(c);
    const bool ten = (d && d->pixel_bits > 8) || c == VLC_CODEC_D3D11_OPAQUE_10B || c == VLC_CODEC_D3D9_OPAQUE_10B ||
                     c == VLC_CODEC_CVPX_P010 || c == VLC_CODEC_VAAPI_420_10BPP;
    const vlc_fourcc_t target = ten ? VLC_CODEC_I420_10L : VLC_CODEC_I420;
    es_format_t out;
    es_format_Copy(&out, &f->fmt_in);
    out.i_codec = out.video.i_chroma = target;
    filter_owner_t owner = { .sys = f, .video = { .buffer_new = DownloadBufferNew } };
    f->fmt_out.i_codec = f->fmt_out.video.i_chroma = target;   /* DownloadBufferNew allocates in this format */
    sys->pics.download = filter_chain_NewVideo(f, false, &owner);
    if (!sys->pics.download) { es_format_Clean(&out); return false; }
    filter_chain_Reset(sys->pics.download, &f->fmt_in, &out);
    const int r = filter_chain_AppendConverter(sys->pics.download, &f->fmt_in, &out);
    es_format_Clean(&out);
    if (r != 0) {
        filter_chain_Delete(sys->pics.download);
        sys->pics.download = NULL;
        return false;
    }
    *bits = ten ? 10 : 8;
    return true;
}
bool DownloadOn(const struct filter_sys_t *sys) { return sys->pics.download != NULL; }
picture_t *Download(struct filter_sys_t *sys, picture_t *cur) { return filter_chain_VideoFilter(sys->pics.download, cur); }
void DownloadFlush(struct filter_sys_t *sys) { if (sys->pics.download) filter_chain_VideoFlush(sys->pics.download); }
void DownloadClose(struct filter_sys_t *sys)
{
    if (sys->pics.download) filter_chain_Delete(sys->pics.download);
    sys->pics.download = NULL;
}
