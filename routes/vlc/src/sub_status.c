/*
 * sub_status.c: pushmpc_status, the status text over the film: a sub source of VLC's with one lasting subpicture. VLC asks its updater for every
 * picture it shows, at the size the picture has on the screen when the output lays subtitles itself (Direct3D 11, OpenGL), else at the film's.
 * The box is asked for at exactly that size, so nothing scales it. A part VLC has is neither copied nor made again; nothing to show (Off) is a
 * subpicture without regions, which VLC leaves out altogether.
 *
 * Licence: GPL-3.0-or-later.
 */
#include <stdatomic.h>
#include "adapter.h"
#include <vlc_subpicture.h>

/* ---- what the filters know of the pictures on their way, for the box's graphs (one VLC shows one film) */
static atomic_int s_next = PM_STATUS_AGAIN;     /* the picture pushmpc_out handed on and no updater has seen */
static atomic_int s_rate;                       /* pictures per 1000 s that are to come out */
static atomic_int s_hdr;                        /* PushMPC's video output shows an ordinary video in HDR (PM_STATUS_HDR) */
static atomic_int s_scaler;                     /* ... and enlarges it with this (PM_STATUS_SCALER) */
static atomic_int s_output;                     /* whose output that is (PM_STATUS_OUTPUT_*) */
void StatusRate(double fps) { atomic_store(&s_rate, fps > 0 ? (int)(fps * 1000 + 0.5) : 0); }
void StatusNext(bool made) { atomic_store(&s_next, made ? PM_STATUS_MADE : PM_STATUS_FILM); }

/* ---- the subpicture */
typedef struct { atomic_int refs; atomic_bool stands; } pm_stand;   /* the filter's and the updater's: either may go first */
static void StandDrop(pm_stand *s) { if (atomic_fetch_sub(&s->refs, 1) == 1) free(s); }

struct subpicture_updater_sys_t {
    pm_stand *stand;
    pm_status_fn who;                           /* who is asked now */
    bool moved;                                 /* a part is another one than the regions show */
    int n;
    pm_status_part part[PM_STATUS_PARTS];
    pm_status_fn of[PM_STATUS_PARTS];           /* whose serial that is */
    picture_t *pic[PM_STATUS_PARTS];            /* VLC's memory, filled once */
};
static void Forget(subpicture_updater_sys_t *u)
{
    for (int i = 0; i < PM_STATUS_PARTS; i++) {
        if (u->pic[i]) picture_Release(u->pic[i]);
        u->pic[i] = NULL;
    }
}
static void PartFormat(video_format_t *fmt, const pm_status_part *p)
{
    video_format_Init(fmt, VLC_CODEC_RGBA);
    fmt->i_width = fmt->i_visible_width = (unsigned)p->w;
    fmt->i_height = fmt->i_visible_height = (unsigned)p->h;   /* no pixel shape: VLC takes the output's, so a pixel stays a pixel */
}
static uint8_t *Put(void *user, int i, const pm_status_part *part, ptrdiff_t *stride)
{
    subpicture_updater_sys_t *u = user;
    if (u->pic[i] && u->of[i] == u->who && u->part[i].serial == part->serial) return NULL;
    if (u->pic[i]) picture_Release(u->pic[i]);   /* the regions that still show it have their own hold */
    video_format_t fmt;
    PartFormat(&fmt, part);
    u->pic[i] = picture_NewFromFormat(&fmt);
    u->part[i] = *part;
    u->of[i] = u->who;
    u->moved = true;
    if (!u->pic[i]) return NULL;
    *stride = u->pic[i]->p[0].i_pitch;
    return u->pic[i]->p[0].p_pixels;
}
static const pm_status_fn kWho[] = { pmx_status, pm_shown_status };   /* pushcore's bridge, the module's own engines */
static int Validate(subpicture_t *s, bool src_moved, const video_format_t *src, bool dst_moved, const video_format_t *dst, mtime_t date)
{
    VLC_UNUSED(src_moved); VLC_UNUSED(src); VLC_UNUSED(date);
    subpicture_updater_sys_t *u = s->updater.p_sys;
    const pm_status_ask ask = { .struct_size = sizeof(ask), .width = (int32_t)dst->i_visible_width, .height = (int32_t)dst->i_visible_height,
                                .picture = atomic_exchange(&s_next, PM_STATUS_AGAIN), .rate = atomic_load(&s_rate) / 1000.0,
                                .hdr = atomic_load(&s_hdr), .scaler = atomic_load(&s_scaler), .output = atomic_load(&s_output) };
    int n = -1;
    u->moved = dst_moved;
    for (size_t i = 0; n < 0 && i < sizeof(kWho) / sizeof(kWho[0]); i++) { u->who = kWho[i]; n = kWho[i](&ask, Put, u); }
    if (n >= 0 && u->who == pmx_status) pm_shown_over();
    if (n <= 0) { n = 0; Forget(u); }
    if (n == u->n && !u->moved) return VLC_SUCCESS;   /* the regions stand */
    u->n = n;
    return VLC_EGENERIC;
}
static void Update(subpicture_t *s, const video_format_t *src, const video_format_t *dst, mtime_t date)
{
    VLC_UNUSED(src); VLC_UNUSED(date);
    const subpicture_updater_sys_t *u = s->updater.p_sys;
    s->i_original_picture_width = (int)dst->i_visible_width;
    s->i_original_picture_height = (int)dst->i_visible_height;
    subpicture_region_t **last = &s->p_region;
    for (int i = 0; i < u->n; i++) {
        if (!u->pic[i]) continue;
        video_format_t fmt;
        video_format_Init(&fmt, VLC_CODEC_TEXT);   /* a region VLC makes no picture for: it shows ours */
        subpicture_region_t *r = subpicture_region_New(&fmt);
        if (!r) return;
        PartFormat(&r->fmt, &u->part[i]);
        r->p_picture = picture_Hold(u->pic[i]);
        r->i_align = SUBPICTURE_ALIGN_LEFT | SUBPICTURE_ALIGN_TOP;
        r->i_x = u->part[i].x;
        r->i_y = u->part[i].y;
        *last = r;
        last = &r->p_next;
    }
}
static void Destroy(subpicture_t *s)
{
    subpicture_updater_sys_t *u = s->updater.p_sys;
    Forget(u);
    atomic_store(&u->stand->stands, false);
    StandDrop(u->stand);
    free(u);
}

/* ---- the filter: what the output does, the subpicture once, and again when VLC threw it away (a seek empties every channel) */
static subpicture_t *Source(filter_t *f, mtime_t date)
{
    pm_stand *stand = (pm_stand *)f->p_sys;
    atomic_store(&s_hdr, (int)var_GetInteger(f->obj.libvlc, PM_STATUS_HDR));   /* VLC asks for every picture */
    atomic_store(&s_scaler, (int)var_GetInteger(f->obj.libvlc, PM_STATUS_SCALER));
    atomic_store(&s_output, !var_Type(f->obj.libvlc, PM_STATUS_HDR) ? PM_STATUS_OUTPUT_ANOTHER : var_GetInteger(f->obj.libvlc, PM_STATUS_VISION) ? PM_STATUS_OUTPUT_BLIND : PM_STATUS_OUTPUT_OURS);
    if (atomic_load(&stand->stands)) return NULL;
    subpicture_t *probe = filter_NewSubpicture(f);   /* VLC tells a source its channel only with a subpicture */
    if (!probe) return NULL;
    const int channel = probe->i_channel;
    subpicture_Delete(probe);
    subpicture_updater_sys_t *u = calloc(1, sizeof(*u));
    if (!u) return NULL;
    const subpicture_updater_t updater = { .pf_validate = Validate, .pf_update = Update, .pf_destroy = Destroy, .p_sys = u };
    subpicture_t *s = subpicture_New(&updater);
    if (!s) { free(u); return NULL; }
    u->stand = stand;
    atomic_fetch_add(&stand->refs, 1);
    atomic_store(&stand->stands, true);
    s->i_channel = channel;
    s->i_start = date;
    s->b_ephemer = true;                        /* no end */
    s->b_absolute = true;
    return s;
}
int OpenStatus(vlc_object_t *obj)
{
    filter_t *f = (filter_t *)obj;
    pm_stand *stand = calloc(1, sizeof(*stand));
    if (!stand) return VLC_ENOMEM;
    atomic_init(&stand->refs, 1);
    f->p_sys = (void *)stand;
    f->pf_sub_source = Source;
    return VLC_SUCCESS;
}
void CloseStatus(vlc_object_t *obj)
{
    atomic_store(&s_hdr, 0);                    /* the subpicture is asked a little longer */
    pm_shown_over();
    StandDrop((pm_stand *)((filter_t *)obj)->p_sys);
}
