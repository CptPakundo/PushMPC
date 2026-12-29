/*
 * pm_film.h: which film plays now, for the filter and PushMPC's video output
 *
 * Licence: GPL-3.0-or-later.
 */
#ifndef PM_FILM_H
#define PM_FILM_H

#include <stdbool.h>
#include <vlc_common.h>
#include <vlc_es.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The film that plays now, for an output or a filter. For the next film of the same size and chroma VLC keeps the output, makes the filters anew with the format of the film its
 * video thread began with, and tells neither that the colours or the rate are others (video_format_IsSimilar does not look at them). So it is asked of the decoder at work: *film is its format, as VLC hands it to a new output (without a palette). false: there is none, or
 * no telling which. *id: VLC's item of the film, never looked into: the same one after a seek, with another track or a decoder made anew */
bool PM_FilmOf(vlc_object_t *, const video_format_t *source, video_format_t *film, const void **id);
/* the same matrix, range, primaries and transfer; the same rate */
bool PM_SameColours(const video_format_t *, const video_format_t *);
bool PM_SameRate(const video_format_t *, const video_format_t *);
/* what was taken of the film before (was) becomes the new one's: its colours, its light and its rate */
void PM_TakeFilm(video_format_t *source, const video_format_t *was, const video_format_t *film);

#ifdef __cplusplus
}
#endif
#endif
