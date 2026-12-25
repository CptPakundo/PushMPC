// SPDX-License-Identifier: GPL-3.0-or-later
// pm_film_d3d11: which film plays in this output now
#ifndef PM_FILM_D3D11_H
#define PM_FILM_D3D11_H

#include <stdbool.h>
#include <vlc_common.h>
#include <vlc_es.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The film that plays now. VLC keeps an output for the next film of the same size and chroma and tells it none of that film's colours (video_format_IsSimilar compares
 * none), so they are asked of the decoder at work: *film is its format, as VLC hands it to a new output (without a palette). false: there is none, or no telling which. *who: the decoder, only to tell it from another one */
bool PM_FilmOf(vlc_object_t *output, const video_format_t *source, video_format_t *film, const void **who);
/* the same matrix, range, primaries and transfer */
bool PM_SameColours(const video_format_t *, const video_format_t *);
/* what the output took of the film before (was) becomes the new one's: its colours, its light and its rate */
void PM_TakeFilm(video_format_t *source, const video_format_t *was, const video_format_t *film);

#ifdef __cplusplus
}
#endif
#endif
