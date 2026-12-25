// SPDX-License-Identifier: GPL-3.0-or-later
#include <vlc_common.h>
#include <vlc_codec.h>
#include <cstring>
#include "pm_film_d3d11.h"

// each(child of that type), for the children VLC's tree has under o
template <class Each> static void Children(vlc_object_t *o, const char *type, Each &&each)
{
    vlc_list_t *l = vlc_list_children(o);
    if (!l) return;
    for (int i = 0; i < l->i_count; ++i) if (auto *c = static_cast<vlc_object_t *>(l->p_values[i].p_address); !std::strcmp(c->obj.object_type, type)) each(c);
    vlc_list_release(l);
}
// VLC 3's tree: the output belongs to a video thread, that one to who plays (the playlist, or a program's player), and beside it lies the input with its decoders
bool PM_FilmOf(vlc_object_t *output, const video_format_t *source, video_format_t *film, const void **who)
{
    int all = 0, fit = 0;
    for (vlc_object_t *o = output; o && !all; o = o->obj.parent)
        Children(o, "input", [&](vlc_object_t *in) { Children(in, "decoder", [&](vlc_object_t *d) {
            const es_format_t &f = reinterpret_cast<const decoder_t *>(d)->fmt_out;
            if (f.i_cat != VIDEO_ES || !f.video.i_visible_width) return;
            const bool fits = f.video.i_visible_width == source->i_visible_width && f.video.i_visible_height == source->i_visible_height;   // several: ours shows this size
            if (!all++ || (fits && !fit)) { *film = f.video; *who = d; }
            fit += fits;
        }); });
    if (all != 1 && fit != 1) return false;
    film->p_palette = nullptr;   // the decoder's
    if (!film->i_chroma) film->i_chroma = source->i_chroma;
    video_format_AdjustColorSpace(film);
    return true;
}
bool PM_SameColours(const video_format_t *a, const video_format_t *b)
{
    return a->space == b->space && a->b_color_range_full == b->b_color_range_full && a->primaries == b->primaries && a->transfer == b->transfer;
}
void PM_TakeFilm(video_format_t *source, const video_format_t *was, const video_format_t *film)
{
    source->space = film->space; source->b_color_range_full = film->b_color_range_full; source->primaries = film->primaries; source->transfer = film->transfer;
    source->chroma_location = film->chroma_location; source->mastering = film->mastering; source->lighting = film->lighting;
    if (source->i_frame_rate == was->i_frame_rate && source->i_frame_rate_base == was->i_frame_rate_base) { source->i_frame_rate = film->i_frame_rate; source->i_frame_rate_base = film->i_frame_rate_base; }   // else a filter's own
}
