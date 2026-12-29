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

#ifdef __cplusplus
}
#endif
#endif
