// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glhdr: an ordinary film shown in HDR by PushMPC's OpenGL output forks, for an output that hands its screen float pictures (macOS: ../pm_layer_macosx.h).
// VLC draws, and pm_glscale enlarges, into an ordinary picture of the window's size; PushMPC's curve (the one text engine/shaders/sdr_curve.hlsli, as GLSL
// 1.20: display/curve_glsl.cmake) makes of it a picture of half floats: R'G'B' in PQ, BT.2020, the whole range. It is not dithered: what rounds it to the
// screen's codes is the system. The bright-scene limiter goes by a small picture's average, read back three pictures later without waiting.
// All that is known and decided of it stands in here: the user's settings, the screen, the film's colours, whether it runs, what the app hears.
#ifndef PM_GLHDR_H
#define PM_GLHDR_H

#include <vlc_common.h>
#include <vlc_opengl.h>
#include "converter.h"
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
    /* the program for what VLC lays over the film (subtitles), with PM_GlHdrOverlay in it: on: made, in place of one that is there; else gone. false: it does not compile */
    bool (*overlay)(void *output, bool on);
    void *output;
} pm_glhdr_host;

/* A film opens, and it ends. Nothing is made and nobody is asked until an output names its screen */
pm_glhdr *PM_GlHdrOpen(const pm_glhdr_host *);
void PM_GlHdrClose(pm_glhdr *);

/* For the output that can show it. Screen: before each picture is prepared and drawn: what is known of the window's screen (PM_SCREEN_*) and the window's size; true: the user's
 * settings may ask for HDR, so the screen is worth a look. Picture: since the last drawing, and until the next but one: the finished picture of that size, a texture of this
 * context's; 0: it was drawn into the window as ever */
bool PM_GlHdrScreen(pm_glhdr *, int screen, unsigned width, unsigned height);
GLuint PM_GlHdrPicture(const pm_glhdr *);

/* A picture is prepared (news: a setting changed; date: the film picture's, the same one again is not measured again), and drawn: Begin: true: it is shown in HDR, and what is drawn
 * from now on goes into an ordinary picture, at the viewport that is set. Curve: the film is drawn, the overlays come next. Done: all is, and the framebuffer that was bound comes back */
void PM_GlHdrPrepare(pm_glhdr *, bool news, mtime_t date);
bool PM_GlHdrBegin(pm_glhdr *);
void PM_GlHdrCurve(pm_glhdr *);
void PM_GlHdrDone(pm_glhdr *);

/* GLSL for the overlays' fragment shader: vec4 PmCurved(vec4 c), the colour as the curve shows it without its extra light: white is paper white, the opacity stays */
const char *PM_GlHdrOverlay(const pm_glhdr *);

#ifdef __cplusplus
}
#endif
#endif
