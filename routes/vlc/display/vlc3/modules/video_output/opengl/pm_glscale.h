// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glscale: the upscaler of PushMPC's OpenGL output fork (pushmpc_gl). AMD FidelityFX Super Resolution 1 (EASU, edge
// adaptive upscaling, then RCAS, contrast adaptive sharpening) as GLSL 1.20 / ES 1.00 fragment shaders, so it runs on
// any GPU with OpenGL 2.1 + framebuffer objects. VLC's own shaders first draw the picture (any chroma, any glconv) into
// a source-size RGBA texture; EASU scales that to the placement size and RCAS sharpens it into the window.
#ifndef PM_GLSCALE_H
#define PM_GLSCALE_H

#include <vlc_common.h>
#include <vlc_opengl.h>
#include "converter.h"
#include "pm_glpace.h"
#include "pm_glpass.h"

typedef struct pm_glscale pm_glscale;

/* mode: 0 = off (VLC's bilinear), 1 = FSR 1; sharpness 0..1 (1 = strongest); NULL when the GL lacks what it needs */
pm_glscale *PM_GlScaleCreate(vlc_object_t *, vlc_gl_t *, const opengl_vtable_t *, unsigned glsl_version,
                             const char *precision_header, float sharpness, const video_format_t *film);
pm_glpace *PM_GlScalePace(pm_glscale *);      /* to be told of each picture */
void PM_GlScaleDestroy(pm_glscale *);

/* Begin: now->ours: this frame is upscaled (the picture's part smaller than its viewport, which is the current one, usable, and pm_glpace.h lets it run). true: it has to be made: VLC's draw that
 * follows goes into the source-size texture. false with now->ours: it was made before, and stands in the framebuffer again. End: EASU + RCAS into the framebuffer and viewport that were bound. */
bool PM_GlScaleBegin(pm_glscale *, pm_gldrawn *now);
void PM_GlScaleEnd(pm_glscale *);

#endif
