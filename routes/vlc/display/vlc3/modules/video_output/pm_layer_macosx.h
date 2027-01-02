// SPDX-License-Identifier: GPL-3.0-or-later
// pm_layer_macosx: a film's HDR pictures on a Mac's screen, for PushMPC's macOS output fork (macosx.m). VLC's own view hands the screen 8 bits a colour, so while a film is
// shown in HDR a layer lies over it: a CAOpenGLLayer with float pictures in the colour space ITU-R BT.2100 PQ (macOS 11 on). It draws a finished texture of the
// view's OpenGL context (opengl/pm_glhdr.h), nothing else, and only when it is told to: never by itself at the screen's pace. The view beneath keeps VLC's drawing,
// its size and its mouse. A film without HDR has no such layer.
// How a layer stands in the view's place was learned from VLC's own modules/video_output/caopengllayer.m and from what IINA 1.5.2 ships; the code is ours.
#ifndef PM_LAYER_MACOSX_H
#define PM_LAYER_MACOSX_H

#import <Cocoa/Cocoa.h>
#include <OpenGL/OpenGL.h>
#include <stdbool.h>
#include <vlc_common.h>
#include <vlc_vout_display.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pm_layer pm_layer;
/* From the thread that draws, without the lock of `context`: the layer over `view`, whose textures it shares. NULL: this Mac's OpenGL has no float pictures beside that context; the log says what it
 * lacks. It comes up a moment later, on the main thread, with the picture shown last */
pm_layer *PM_LayerCreate(vlc_object_t *, NSView *view, CGLContextObj context);
/* The picture, of that film in that window, is on its way to the screen when this returns; the one that is there already is not drawn again. It must stand until the next Show or End is over */
void PM_LayerShow(pm_layer *, GLuint picture, const video_format_t *film, const vout_display_cfg_t *window);
void PM_LayerEnd(pm_layer *);                    /* the picture is let go at once, the layer goes on the main thread */

typedef struct pm_layer_seen { unsigned drawn; int width, height, bits; float across, up; bool floats, there; } pm_layer_seen;   /* across, up: the picture's size in shares of the layer's */
pm_layer_seen PM_LayerSeen(pm_layer *);          /* what OpenGL said at its last drawing (the log's first line, and the test) */

#ifdef __cplusplus
}
#endif
#endif
