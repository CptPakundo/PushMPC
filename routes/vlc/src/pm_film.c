/*
 * pm_film.c: the film that plays now, asked of VLC's own decoder: for the filter and for PushMPC's video output, which VLC both keeps for the next film of the
 * same size and tells nothing of it.
 *
 * Licence: GPL-3.0-or-later.
 */
#include <string.h>
#include <vlc_common.h>
#include <vlc_codec.h>
#include <vlc_input.h>
#include "pm_film.h"

static bool Is(const vlc_object_t *o, const char *type) { return !strcmp(o->obj.object_type, type); }
static vlc_object_t *At(const vlc_list_t *l, int i) { return (vlc_object_t *)l->p_values[i].p_address; }

typedef struct { int all, fit; } pm_found;
static void Decoders(vlc_object_t *in, const video_format_t *source, video_format_t *film, const void **id, pm_found *n)
{
    vlc_list_t *l = vlc_list_children(in);
    if (!l) return;
    for (int i = 0; i < l->i_count; ++i) {
        if (!Is(At(l, i), "decoder")) continue;
        const es_format_t *f = &((const decoder_t *)At(l, i))->fmt_out;
        if (f->i_cat != VIDEO_ES || !f->video.i_visible_width) continue;
        const bool fits = f->video.i_visible_width == source->i_visible_width && f->video.i_visible_height == source->i_visible_height;   /* several: ours shows this size */
        if (!n->all++ || (fits && !n->fit)) { *film = f->video; *id = input_GetItem((input_thread_t *)in); }   /* the input's own */
        n->fit += fits;
    }
    vlc_list_release(l);
}
/* VLC 3's tree: an output or a filter belongs to a video thread, that one to who plays (the playlist, or a program's player), and beside it lies the input with its decoders */
bool PM_FilmOf(vlc_object_t *o, const video_format_t *source, video_format_t *film, const void **id)
{
    pm_found n = { 0, 0 };
    for (; o && !n.all; o = o->obj.parent) {
        vlc_list_t *l = vlc_list_children(o);
        if (!l) continue;
        for (int i = 0; i < l->i_count; ++i) if (Is(At(l, i), "input")) Decoders(At(l, i), source, film, id, &n);
        vlc_list_release(l);
    }
    if (n.all != 1 && n.fit != 1) return false;
    film->p_palette = NULL;   /* the decoder's */
    if (!film->i_chroma) film->i_chroma = source->i_chroma;
    video_format_AdjustColorSpace(film);
    return true;
}
bool PM_SameColours(const video_format_t *a, const video_format_t *b)
{
    return a->space == b->space && a->b_color_range_full == b->b_color_range_full && a->primaries == b->primaries && a->transfer == b->transfer;
}
bool PM_SameRate(const video_format_t *a, const video_format_t *b)
{
    return (uint64_t)a->i_frame_rate * b->i_frame_rate_base == (uint64_t)b->i_frame_rate * a->i_frame_rate_base;
}
void PM_TakeFilm(video_format_t *source, const video_format_t *was, const video_format_t *film)
{
    source->space = film->space; source->b_color_range_full = film->b_color_range_full; source->primaries = film->primaries; source->transfer = film->transfer;
    source->chroma_location = film->chroma_location; source->mastering = film->mastering; source->lighting = film->lighting;
    if (PM_SameRate(source, was)) { source->i_frame_rate = film->i_frame_rate; source->i_frame_rate_base = film->i_frame_rate_base; }   /* else a filter's own */
}
