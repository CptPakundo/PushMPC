// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glhdr: what becomes of the film's finished picture in PushMPC's OpenGL output forks, apart from what VLC lays over it: an ordinary film shown in HDR, for an output that hands its screen float
// pictures (macOS: ../pm_layer_macosx.h), and Colour vision assist (pm_glvision.h) in every output, as its last step.
// VLC draws, and pm_glscale enlarges, into an ordinary picture of the window's size; PushMPC's curve (the one text engine/shaders/sdr_curve.hlsli, as GLSL
// 1.20: cmake/shared_glsl.cmake) makes of it a picture of half floats: R'G'B' in PQ, BT.2020, the whole range. What VLC lays over the film goes into a picture
// of its own, and the curve's pass mixes it with the film as the ordinary picture does. The result is not dithered: what rounds it to the
// screen's codes is the system. The bright-scene limiter goes by a small picture's average, read back three pictures later without waiting.
// All that is known and decided of it stands in here: the user's settings, the screen, the film's colours, whether it runs, what the app hears.
#ifndef PM_GLHDR_H
#define PM_GLHDR_H

#include <vlc_common.h>
#include <vlc_opengl.h>
#include "converter.h"
#include "pm_glpass.h"
#include "pm_gluser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pm_glhdr pm_glhdr;
/* the output it works in, for as long as it does */
typedef struct pm_glhdr_host {
    vlc_gl_t *gl;
    const opengl_vtable_t *vt;
    unsigned glsl_version;
    const char *precision_header;
    const video_format_t *film;          /* as VLC opened the output with it */
    const pm_gluser *user;
} pm_glhdr_host;

/* A film opens, and it ends. Nothing is made, and nobody is asked of HDR, until an output names its screen. While it is open the app knows that this output shows the film (pm_status.h) */
pm_glhdr *PM_GlHdrOpen(const pm_glhdr_host *);
void PM_GlHdrClose(pm_glhdr *);

/* For the output that can show it. Screen: before each picture is prepared and drawn: what is known of the window's screen (PM_SCREEN_*) and the window's size; true: the user's
 * settings may ask for HDR, so the screen is worth a look. Picture: since the last drawing, and until the next but one: the finished picture of that size, a texture of this
 * context's; 0: it was drawn into the window as ever */
bool PM_GlHdrScreen(pm_glhdr *, int screen, unsigned width, unsigned height);
/* The window that the viewport is for, named with each viewport that is set: a window that grows is drawn anew before the output hears of its size (Screen), and the film must not end where the window ended
 * before. An output that does not know it names none */
void PM_GlHdrWindow(pm_glhdr *, unsigned width, unsigned height);
bool PM_GlHdrAtOnce(const pm_glhdr *);           /* a screen with HDR would show the film in it: worth waiting for a look at the screen before the first picture */
GLuint PM_GlHdrPicture(const pm_glhdr *);

/* A picture is prepared (news: a setting changed; date: the film picture's, the same one again is not measured again), and drawn: Begin: true: it is shown in HDR or with the assist, and what is drawn
 * from now on goes into an ordinary picture, at the viewport that is set then. Over: the film is drawn, and there are overlays, which come next, blended (it sets how). Done: all is, the film as it says; the curve is
 * drawn, unless the last picture was the same one and nothing lies or lay over it, and the framebuffer that was bound comes back. Without HDR the film goes into that one, with the assist, as soon as it is
 * drawn, and what lies over it is blended there as ever */
void PM_GlHdrPrepare(pm_glhdr *, bool news, mtime_t date);
bool PM_GlHdrBegin(pm_glhdr *);
void PM_GlHdrOver(pm_glhdr *);
void PM_GlHdrDone(pm_glhdr *, const pm_gldrawn *film);

#ifdef __cplusplus
}
#endif
#endif
