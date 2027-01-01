// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glpass: programs, framebuffers and the triangle of PushMPC's own OpenGL steps; see pm_glpass.h.
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif
#include <stdio.h>
#include <string.h>
#include "pm_glpass.h"

enum { CORNERS = 3, LOG_CHARS = 1024 };   /* of a compiler's complaint */
static const char vs_src[] =
    "attribute vec2 pm_pos;\n"
    "void main() { gl_Position = vec4(pm_pos, 0.0, 1.0); }\n";

bool PM_GlPassInit(pm_glpass *p, vlc_object_t *obj, vlc_gl_t *gl, const opengl_vtable_t *vt, unsigned glsl_version, const char *precision_header, const char *what)
{
    p->obj = obj;
    p->vt = vt;
    p->what = what;
    p->GenFramebuffers = vlc_gl_GetProcAddress(gl, "glGenFramebuffers");
    p->DeleteFramebuffers = vlc_gl_GetProcAddress(gl, "glDeleteFramebuffers");
    p->BindFramebuffer = vlc_gl_GetProcAddress(gl, "glBindFramebuffer");
    p->FramebufferTexture2D = vlc_gl_GetProcAddress(gl, "glFramebufferTexture2D");
    p->CheckFramebufferStatus = vlc_gl_GetProcAddress(gl, "glCheckFramebufferStatus");
    if (!p->GenFramebuffers || !p->DeleteFramebuffers || !p->BindFramebuffer || !p->FramebufferTexture2D || !p->CheckFramebufferStatus) {
        msg_Warn(obj, "%s: no framebuffer objects in this OpenGL", what);
        return false;
    }
    snprintf(p->head, sizeof(p->head), "#version %u\n%s\n", glsl_version, precision_header ? precision_header : "");
    static const GLfloat tri[] = { -1.f, -1.f, 3.f, -1.f, -1.f, 3.f };
    vt->GenBuffers(1, &p->vbo);
    vt->BindBuffer(GL_ARRAY_BUFFER, p->vbo);
    vt->BufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
    vt->BindBuffer(GL_ARRAY_BUFFER, 0);
    return true;
}

void PM_GlPassEnd(pm_glpass *p)
{
    if (p->vbo) p->vt->DeleteBuffers(1, &p->vbo);
    p->vbo = 0;
}

static GLuint Compile(pm_glpass *p, GLenum type, const char *functions, const char *body)
{
    const opengl_vtable_t *vt = p->vt;
    GLuint sh = vt->CreateShader(type);
    const char *src[3] = { p->head, functions, body };
    vt->ShaderSource(sh, sizeof(src) / sizeof(src[0]), src, NULL);
    vt->CompileShader(sh);
    GLint ok = 0;
    vt->GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[LOG_CHARS] = "";
        vt->GetShaderInfoLog(sh, sizeof(log), NULL, log);
        msg_Warn(p->obj, "%s: shader compile failed: %s", p->what, log);
        vt->DeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint PM_GlProgram(pm_glpass *p, const char *functions, const char *body)
{
    const opengl_vtable_t *vt = p->vt;
    GLuint v = Compile(p, GL_VERTEX_SHADER, "", vs_src), f = Compile(p, GL_FRAGMENT_SHADER, functions, body);
    if (!v || !f) {
        if (v) vt->DeleteShader(v);
        if (f) vt->DeleteShader(f);
        return 0;
    }
    GLuint id = vt->CreateProgram();
    vt->AttachShader(id, v);
    vt->AttachShader(id, f);
    vt->LinkProgram(id);
    vt->DeleteShader(v);
    vt->DeleteShader(f);
    GLint ok = 0;
    vt->GetProgramiv(id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[LOG_CHARS] = "";
        vt->GetProgramInfoLog(id, sizeof(log), NULL, log);
        msg_Warn(p->obj, "%s: program link failed: %s", p->what, log);
        vt->DeleteProgram(id);
        return 0;
    }
    return id;
}

void PM_GlDraw(pm_glpass *p, GLuint program, GLuint from)
{
    const opengl_vtable_t *vt = p->vt;
    const GLint pos = vt->GetAttribLocation(program, "pm_pos");
    vt->ActiveTexture(GL_TEXTURE0);
    vt->BindTexture(GL_TEXTURE_2D, from);
    vt->BindBuffer(GL_ARRAY_BUFFER, p->vbo);
    vt->EnableVertexAttribArray(pos);
    vt->VertexAttribPointer(pos, 2, GL_FLOAT, GL_FALSE, 0, 0);
    vt->DrawArrays(GL_TRIANGLES, 0, CORNERS);
    vt->BindBuffer(GL_ARRAY_BUFFER, 0);
}

bool PM_GlTarget(pm_glpass *p, pm_gltarget *t, unsigned w, unsigned h, GLint format)
{
    const opengl_vtable_t *vt = p->vt;
    if (!t->tex) {
        vt->GenTextures(1, &t->tex);
        p->GenFramebuffers(1, &t->fbo);
    }
    p->BindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    if (t->w == w && t->h == h)
        return true;
    vt->ActiveTexture(GL_TEXTURE0);
    vt->BindTexture(GL_TEXTURE_2D, t->tex);
    vt->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    vt->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    vt->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    vt->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    vt->TexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, GL_RGBA, format == GL_RGBA16 ? GL_UNSIGNED_SHORT : format == GL_RGBA16F ? GL_FLOAT : GL_UNSIGNED_BYTE, NULL);
    p->FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    const bool ok = p->CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    t->w = ok ? w : 0;
    t->h = ok ? h : 0;
    return ok;
}

void PM_GlTargetEnd(pm_glpass *p, pm_gltarget *t)
{
    if (t->fbo) p->DeleteFramebuffers(1, &t->fbo);
    if (t->tex) p->vt->DeleteTextures(1, &t->tex);
    *t = (pm_gltarget){ 0, 0, 0, 0 };
}

bool PM_GlSame(const pm_gldrawn *a, const pm_gldrawn *b)
{
    return a->what != 0 && a->what == b->what && a->ours == b->ours && !memcmp(a->part, b->part, sizeof(a->part)) && !memcmp(a->at, b->at, sizeof(a->at));
}

static uint64_t Mix(uint64_t h, uint64_t eight)
{
    h = (h ^ eight) * UINT64_C(0x9E3779B97F4A7C15);   /* odd, so no difference is lost: 2^64 by the golden ratio */
    return h ^ h >> 32;
}

uint64_t PM_GlWhat(const picture_t *p, unsigned set)
{
    if (p->i_planes == 0)
        return 0;
    const video_format_t *f = &p->format;
    uint64_t h = Mix(Mix(Mix(Mix(Mix(1, set), f->primaries), f->transfer), f->space), f->b_color_range_full);
    for (int i = 0; i < p->i_planes; i++)
        for (int y = 0; y < p->p[i].i_visible_lines; y++) {
            const uint8_t *row = p->p[i].p_pixels + (ptrdiff_t)y * p->p[i].i_pitch;
            for (int left = p->p[i].i_visible_pitch; left > 0; left -= (int)sizeof(h), row += sizeof(h)) {
                uint64_t eight = 0;
                memcpy(&eight, row, left < (int)sizeof(eight) ? (size_t)left : sizeof(eight));
                h = Mix(h, eight);
            }
        }
    return h ? h : 1;
}
