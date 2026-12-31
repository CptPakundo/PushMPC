// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glpace: whether a step of PushMPC's own in the OpenGL output forks (pm_glscale's enlarging) runs for this picture. Not while the window's size changes: a new size has the step's pictures made
// anew, and the drawing holds the OpenGL context a window waits for. And not where it is too slow for the film: that is judged by the one rule of the hosts without admission windows
// (logic/auto/step/film.h LateFilm), with the middle time of three pictures of this size, taken again a few seconds later before anything is left out (the first ones come when the window has just come to rest, the busiest moment there is); a size, or a film, that changes is judged anew. What the user switched on by hand stays, and the log says what it takes.
#ifndef PM_GLPACE_H
#define PM_GLPACE_H

#include <vlc_common.h>
#include <vlc_es.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* a size, and since when. It stands still after a quarter of a second: longer than from one step of a moving window to the next, and than between two pictures of a film */
#define PM_GL_STILL (CLOCK_FREQ / 4)
typedef struct pm_glstill { int w, h; mtime_t since; } pm_glstill;
static inline bool PM_GlStill(pm_glstill *s, int w, int h)   /* the first size of all does at once: none was before it */
{
    const mtime_t now = mdate();
    if (w != s->w || h != s->h) {
        s->since = s->w ? now : 0;
        s->w = w;
        s->h = h;
    }
    return now - s->since >= PM_GL_STILL;
}

typedef struct pm_glpace pm_glpace;
pm_glpace *PM_GlPace(vlc_object_t *, const video_format_t *film, const char *what);   /* film: as VLC opened the output with it; what: who says it in the log */
void PM_GlPaceEnd(pm_glpace *);
void PM_GlPaceFilm(pm_glpace *, mtime_t date, bool by_hand);   /* before each picture is prepared. A still has one date and is never too slow */
void PM_GlPaceMoves(pm_glpace *, bool moves);                  /* the window moves, though the drawing's size stays: a film in HDR keeps the old one meanwhile, and a window may take a while to its first other one. NULL: there is no such step */
bool PM_GlPaceRuns(pm_glpace *, int w, int h);                 /* at each drawing, with the size it has on the screen */
bool PM_GlPaceTimes(const pm_glpace *);                        /* it runs, and this drawing has to be timed, from an OpenGL with nothing left to do to one again */
void PM_GlPaceDrew(pm_glpace *, mtime_t begun, mtime_t took);  /* took: 0 where it was not timed */

#ifdef __cplusplus
}
#endif
#endif
