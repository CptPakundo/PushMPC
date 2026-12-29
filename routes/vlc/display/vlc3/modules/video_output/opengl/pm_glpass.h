// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glpass: what PushMPC's own steps over a finished picture share in the OpenGL output forks (pm_glscale: enlarging, pm_glhdr: SDR to HDR): framebuffer
// objects, a program of a fragment shader over the whole viewport, a picture to draw into.
#ifndef PM_GLPASS_H
#define PM_GLPASS_H

#include <vlc_common.h>
#include <vlc_opengl.h>
#include "converter.h"

#ifndef GL_FRAMEBUFFER
# define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_FRAMEBUFFER_BINDING
# define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_COLOR_ATTACHMENT0
# define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
# define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_CURRENT_PROGRAM
# define GL_CURRENT_PROGRAM 0x8B8D
#endif
#ifndef GL_RED_BITS
# define GL_RED_BITS 0x0D52
#endif
#ifndef GL_RGB10_A2
# define GL_RGB10_A2 0x8059
#endif
#ifndef GL_RGBA16
# define GL_RGBA16 0x805B
#endif
#ifndef GL_RGBA16F
# define GL_RGBA16F 0x881A
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum { PM_GL_HEAD = 256 };
typedef struct pm_glpass {
    vlc_object_t *obj;
    const opengl_vtable_t *vt;
    const char *what;            /* who says it in the log */
    void (APIENTRY *GenFramebuffers)(GLsizei, GLuint *);
    void (APIENTRY *DeleteFramebuffers)(GLsizei, const GLuint *);
    void (APIENTRY *BindFramebuffer)(GLenum, GLuint);
    void (APIENTRY *FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum (APIENTRY *CheckFramebufferStatus)(GLenum);
    char head[PM_GL_HEAD];              /* the shaders' version and precision */
    GLuint vbo;                  /* one triangle that covers the viewport */
} pm_glpass;

/* false: this OpenGL has no framebuffer objects */
bool PM_GlPassInit(pm_glpass *, vlc_object_t *, vlc_gl_t *, const opengl_vtable_t *, unsigned glsl_version, const char *precision_header, const char *what);
void PM_GlPassEnd(pm_glpass *);

/* the fragment shader (its text in two parts, the first may be "") as a program; 0: it does not compile, the log says why */
GLuint PM_GlProgram(pm_glpass *, const char *functions, const char *body);
/* the triangle through the program in use, texture `from` on unit 0 */
void PM_GlDraw(pm_glpass *, GLuint program, GLuint from);

typedef struct pm_gltarget { GLuint fbo, tex; unsigned w, h; } pm_gltarget;
/* t as a picture of w x h of that format (GL_RGBA16, GL_RGBA16F, GL_RGBA), as it is when it is one already; false: this OpenGL cannot draw into one. Leaves its framebuffer bound */
bool PM_GlTarget(pm_glpass *, pm_gltarget *t, unsigned w, unsigned h, GLint format);
void PM_GlTargetEnd(pm_glpass *, pm_gltarget *t);

/* A picture of the film as it is drawn: what it shows, which part of that (left, top, width, height), at which viewport, and whether we enlarge it (pm_glscale) or VLC does. VLC draws the same one again
 * every 80 ms when no new one comes, above all in a pause; a step that has drawn it so already shows what it made */
typedef struct pm_gldrawn { uint64_t what; unsigned part[4]; GLint at[4]; bool ours; } pm_gldrawn;
bool PM_GlSame(const pm_gldrawn *, const pm_gldrawn *);
/* what: the pixels, their colours and the settings (set: another number for others), as one number: the date alone does not tell, a filter that is moved in a pause gives other pixels under the same one.
 * It is asked of a picture with the date of the one before alone, so a film that runs pays nothing. 0: nobody knows: it lies on the graphics card */
uint64_t PM_GlWhat(const picture_t *, unsigned set);

#ifdef __cplusplus
}
#endif
#endif
