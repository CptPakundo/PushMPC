// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glscale: FSR 1 (EASU + RCAS) for PushMPC's OpenGL output fork; see pm_glscale.h.
// The two shaders follow AMD's FidelityFX Super Resolution 1.0 reference (ffx_fsr1.h, MIT licence, (c) Advanced Micro
// Devices): the same 12-tap EASU kernel (direction and anisotropy from the 4 nearest bilinear quads, a Lanczos-2-like
// window stretched along the edge, ringing clamped to the 2x2 neighbourhood) and the same RCAS lobe limit, written out
// for fragment shaders without gather, integer ops or half floats so that GLSL 1.20 and ES 1.00 compile them.
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif
#include <stdlib.h>
#include <math.h>

#include "pm_glscale.h"

struct pm_glscale {
    pm_glpass pass;
    pm_glpace *pace;
    bool timed;                  /* the frame being drawn is */
    mtime_t begun;
    bool desktop;
    GLuint easu, rcas, copy;
    GLint easu_src, easu_in, easu_out;
    GLint rcas_src, rcas_size, rcas_origin, rcas_sharp;
    GLint copy_src, copy_size, copy_origin;
    float sharp;                 /* RCAS con.x = exp2(-stops) */
    pm_gltarget to[3];           /* 0: the source-size picture, 1: EASU's output at the placement size, 2: a picture that is drawn again and again, finished */
    GLint kept_format;           /* of to[2]: as fine as what it is shown in, so that nothing is rounded twice */
    pm_gldrawn kept, now;        /* the one in to[2]; the frame being drawn */
    bool failed;                 /* textures/FBO not usable: stay with VLC's path */
    /* the frame being drawn */
    GLint prev_fbo;
    bool logged;
};

static const char easu_src[] =
    "uniform sampler2D pm_src;\n"
    "uniform vec2 pm_in;\n"
    "uniform vec2 pm_out;\n"
    "vec3 T(vec2 fp, float x, float y) { return texture2D(pm_src, (fp + vec2(x, y) + 0.5) / pm_in).rgb; }\n"
    "float L(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }\n"
    /* one bilinear quad's contribution to the edge direction and length; A above, B left, C centre, D right, E below */
    "void S(inout vec2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {\n"
    "    float dc = lD - lC, cb = lC - lB;\n"
    "    float lenX = max(abs(dc), abs(cb)); lenX = lenX > 0.0 ? 1.0 / lenX : 0.0;\n"
    "    float dirX = lD - lB;\n"
    "    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0); lenX *= lenX;\n"
    "    float ec = lE - lC, ca = lC - lA;\n"
    "    float lenY = max(abs(ec), abs(ca)); lenY = lenY > 0.0 ? 1.0 / lenY : 0.0;\n"
    "    float dirY = lE - lA;\n"
    "    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0); lenY *= lenY;\n"
    "    dir += vec2(dirX, dirY) * w;\n"
    "    len += (lenX + lenY) * w;\n"
    "}\n"
    "void A(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len2, float lob, float clp, vec3 c) {\n"
    "    vec2 v = vec2(off.x * dir.x + off.y * dir.y, off.x * -dir.y + off.y * dir.x) * len2;\n"
    "    float d2 = min(v.x * v.x + v.y * v.y, clp);\n"
    "    float wB = 0.4 * d2 - 1.0, wA = lob * d2 - 1.0;\n"
    "    wB *= wB; wA *= wA;\n"
    "    wB = 1.5625 * wB - 0.5625;\n"
    "    float w = wB * wA;\n"
    "    aC += c * w; aW += w;\n"
    "}\n"
    "void main() {\n"
    "    vec2 pp = gl_FragCoord.xy * (pm_in / pm_out) - 0.5;\n"
    "    vec2 fp = floor(pp); pp -= fp;\n"
    /*      b c
     *    e f g h
     *    i j k l
     *      n o      (f = fp) */
    "    vec3 b = T(fp, 0.0, -1.0), c = T(fp, 1.0, -1.0);\n"
    "    vec3 e = T(fp, -1.0, 0.0), f = T(fp, 0.0, 0.0), g = T(fp, 1.0, 0.0), h = T(fp, 2.0, 0.0);\n"
    "    vec3 i = T(fp, -1.0, 1.0), j = T(fp, 0.0, 1.0), k = T(fp, 1.0, 1.0), l = T(fp, 2.0, 1.0);\n"
    "    vec3 n = T(fp, 0.0, 2.0), o = T(fp, 1.0, 2.0);\n"
    "    float bL = L(b), cL = L(c), eL = L(e), fL = L(f), gL = L(g), hL = L(h);\n"
    "    float iL = L(i), jL = L(j), kL = L(k), lL = L(l), nL = L(n), oL = L(o);\n"
    "    vec2 dir = vec2(0.0); float len = 0.0;\n"
    "    S(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);\n"
    "    S(dir, len, pp.x * (1.0 - pp.y),         cL, fL, gL, hL, kL);\n"
    "    S(dir, len, (1.0 - pp.x) * pp.y,         fL, iL, jL, kL, nL);\n"
    "    S(dir, len, pp.x * pp.y,                 gL, jL, kL, lL, oL);\n"
    "    vec2 dir2 = dir * dir;\n"
    "    float dirR = dir2.x + dir2.y;\n"
    "    bool zro = dirR < (1.0 / 32768.0);\n"
    "    dirR = zro ? 1.0 : inversesqrt(dirR);\n"
    "    dir.x = zro ? 1.0 : dir.x;\n"
    "    dir *= dirR;\n"
    "    len = len * 0.5; len *= len;\n"
    "    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));\n"
    "    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n"
    "    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;\n"
    "    float clp = 1.0 / lob;\n"
    "    vec3 aC = vec3(0.0); float aW = 0.0;\n"
    "    A(aC, aW, vec2( 0.0, -1.0) - pp, dir, len2, lob, clp, b);\n"
    "    A(aC, aW, vec2( 1.0, -1.0) - pp, dir, len2, lob, clp, c);\n"
    "    A(aC, aW, vec2(-1.0,  1.0) - pp, dir, len2, lob, clp, i);\n"
    "    A(aC, aW, vec2( 0.0,  1.0) - pp, dir, len2, lob, clp, j);\n"
    "    A(aC, aW, vec2( 0.0,  0.0) - pp, dir, len2, lob, clp, f);\n"
    "    A(aC, aW, vec2(-1.0,  0.0) - pp, dir, len2, lob, clp, e);\n"
    "    A(aC, aW, vec2( 1.0,  1.0) - pp, dir, len2, lob, clp, k);\n"
    "    A(aC, aW, vec2( 2.0,  1.0) - pp, dir, len2, lob, clp, l);\n"
    "    A(aC, aW, vec2( 2.0,  0.0) - pp, dir, len2, lob, clp, h);\n"
    "    A(aC, aW, vec2( 1.0,  0.0) - pp, dir, len2, lob, clp, g);\n"
    "    A(aC, aW, vec2( 1.0,  2.0) - pp, dir, len2, lob, clp, o);\n"
    "    A(aC, aW, vec2( 0.0,  2.0) - pp, dir, len2, lob, clp, n);\n"
    "    vec3 mn = min(min(f, g), min(j, k)), mx = max(max(f, g), max(j, k));\n"
    "    gl_FragColor = vec4(clamp(aC / aW, mn, mx), 1.0);\n"
    "}\n";

static const char rcas_src[] =
    "uniform sampler2D pm_src;\n"
    "uniform vec2 pm_size;\n"
    "uniform vec2 pm_origin;\n"
    "uniform float pm_sharp;\n"
    "vec3 T(vec2 p, float x, float y) { return texture2D(pm_src, (p + vec2(x, y)) / pm_size).rgb; }\n"
    "void main() {\n"
    "    vec2 p = floor(gl_FragCoord.xy - pm_origin) + 0.5;\n"
    /*      b
     *    d e f
     *      h */
    "    vec3 b = T(p, 0.0, -1.0), d = T(p, -1.0, 0.0), e = T(p, 0.0, 0.0), f = T(p, 1.0, 0.0), h = T(p, 0.0, 1.0);\n"
    "    vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));\n"
    "    vec3 hitMin = mn4 / (4.0 * mx4 + 1.0e-5);\n"
    "    vec3 hitMax = (1.0 - mx4) / (4.0 * mn4 - 4.0 - 1.0e-5);\n"
    "    vec3 lobeRGB = max(-hitMin, hitMax);\n"
    "    float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * pm_sharp;\n"
    "    vec3 c = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);\n"
    "    gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";

static const char copy_src[] =
    "uniform sampler2D pm_src;\n"
    "uniform vec2 pm_size;\n"
    "uniform vec2 pm_origin;\n"
    "void main() { gl_FragColor = vec4(texture2D(pm_src, (gl_FragCoord.xy - pm_origin) / pm_size).rgb, 1.0); }\n";

pm_glscale *PM_GlScaleCreate(vlc_object_t *obj, vlc_gl_t *gl, const opengl_vtable_t *vt, unsigned glsl_version,
                             const char *precision_header, float sharpness, const video_format_t *film)
{
    pm_glscale *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    if (!PM_GlPassInit(&s->pass, obj, gl, vt, glsl_version, precision_header, "PushMPC FSR")) {
        free(s);
        return NULL;
    }
    s->pace = PM_GlPace(obj, film, s->pass.what);
    s->desktop = glsl_version >= 110 && glsl_version != 100 && glsl_version != 300;
    s->easu = PM_GlProgram(&s->pass, "", easu_src);
    s->rcas = s->easu ? PM_GlProgram(&s->pass, "", rcas_src) : 0;
    if (!s->easu || !s->rcas) {
        PM_GlScaleDestroy(s);
        return NULL;
    }
    s->easu_src = vt->GetUniformLocation(s->easu, "pm_src");
    s->easu_in = vt->GetUniformLocation(s->easu, "pm_in");
    s->easu_out = vt->GetUniformLocation(s->easu, "pm_out");
    s->rcas_src = vt->GetUniformLocation(s->rcas, "pm_src");
    s->rcas_size = vt->GetUniformLocation(s->rcas, "pm_size");
    s->rcas_origin = vt->GetUniformLocation(s->rcas, "pm_origin");
    s->rcas_sharp = vt->GetUniformLocation(s->rcas, "pm_sharp");
    s->copy = PM_GlProgram(&s->pass, "", copy_src); /* 0: each picture is made anew */
    if (s->copy) {
        s->copy_src = vt->GetUniformLocation(s->copy, "pm_src");
        s->copy_size = vt->GetUniformLocation(s->copy, "pm_size");
        s->copy_origin = vt->GetUniformLocation(s->copy, "pm_origin");
    }
    /* sharpness 0..1 -> RCAS stops 2..0 (AMD: 0 = maximum) */
    if (sharpness < 0.f) sharpness = 0.f;
    if (sharpness > 1.f) sharpness = 1.f;
    s->sharp = exp2f(-2.f * (1.f - sharpness));
    msg_Dbg(obj, "PushMPC FSR upscaler ready (GLSL %u, sharpness %.2f)", glsl_version, sharpness);
    return s;
}

void PM_GlScaleDestroy(pm_glscale *s)
{
    if (!s)
        return;
    for (int t = 0; t < 3; t++)
        PM_GlTargetEnd(&s->pass, &s->to[t]);
    if (s->easu) s->pass.vt->DeleteProgram(s->easu);
    if (s->rcas) s->pass.vt->DeleteProgram(s->rcas);
    if (s->copy) s->pass.vt->DeleteProgram(s->copy);
    PM_GlPassEnd(&s->pass);
    PM_GlPaceEnd(s->pace);
    free(s);
}

pm_glpace *PM_GlScalePace(pm_glscale *s)
{
    return s->pace;
}

static bool Target(pm_glscale *s, int t, unsigned w, unsigned h)
{
    /* 16 bits per channel keeps 10-bit sources intact between the passes */
    if ((s->desktop && PM_GlTarget(&s->pass, &s->to[t], w, h, GL_RGBA16)) || PM_GlTarget(&s->pass, &s->to[t], w, h, GL_RGBA))
        return true;
    s->pass.BindFramebuffer(GL_FRAMEBUFFER, (GLuint)s->prev_fbo);
    msg_Warn(s->pass.obj, "PushMPC FSR: framebuffer incomplete: VLC's bilinear scaling");
    s->failed = true;
    return false;
}

/* the kept picture, at its place in the framebuffer that is bound */
static void ShowKept(pm_glscale *s)
{
    const opengl_vtable_t *vt = s->pass.vt;
    const GLint *at = s->kept.at;
    GLint prog = 0;
    vt->GetIntegerv(GL_CURRENT_PROGRAM, &prog);
    vt->UseProgram(s->copy);
    vt->Uniform1i(s->copy_src, 0);
    vt->Uniform2f(s->copy_size, (float)at[2], (float)at[3]);
    vt->Uniform2f(s->copy_origin, (float)at[0], (float)at[1]);
    PM_GlDraw(&s->pass, s->copy, s->to[2].tex);
    vt->UseProgram((GLuint)prog);
}

bool PM_GlScaleBegin(pm_glscale *s, pm_gldrawn *now)
{
    const unsigned src_w = now->part[2], src_h = now->part[3];
    const GLint w = now->at[2], h = now->at[3];
    now->ours = false;
    if (!s || s->failed || src_w == 0 || src_h == 0)
        return false;
    const opengl_vtable_t *vt = s->pass.vt;
    const bool runs = PM_GlPaceRuns(s->pace, w, h);
    /* upscaling only (downscaling and 1:1 keep VLC's path) */
    if (w <= 0 || h <= 0 || ((unsigned)w <= src_w && (unsigned)h <= src_h))
        return false;
    now->ours = true;
    if (PM_GlSame(&s->kept, now)) {
        ShowKept(s);
        return false;
    }
    now->ours = runs;
    if (!runs)
        return false;
    vt->GetIntegerv(GL_FRAMEBUFFER_BINDING, &s->prev_fbo);
    if (!Target(s, 0, src_w, src_h) || !Target(s, 1, (unsigned)w, (unsigned)h)) {
        now->ours = false;
        return false;
    }
    if (!s->logged) {
        msg_Dbg(s->pass.obj, "PushMPC FSR: %ux%u -> %dx%d", src_w, src_h, w, h);
        s->logged = true;
    }
    s->now = *now;
    s->timed = PM_GlPaceTimes(s->pace);
    if (s->timed) vt->Finish();
    s->begun = mdate();
    s->pass.BindFramebuffer(GL_FRAMEBUFFER, s->to[0].fbo);
    vt->Viewport(0, 0, src_w, src_h);
    return true;
}

/* true: the frame being drawn comes again, so its last pass goes into a picture of ours, which is bound now, and from there into the framebuffer that was bound: this time and each later one. Nothing is
 * read from a window: what another one covers is not its own */
static bool Keeps(pm_glscale *s)
{
    s->kept.what = 0;
    if (s->now.what == 0 || !s->copy)
        return false;
    GLint bits = 0;
    s->pass.BindFramebuffer(GL_FRAMEBUFFER, (GLuint)s->prev_fbo);
    s->pass.vt->GetIntegerv(GL_RED_BITS, &bits);
    const GLint format = !s->desktop || (bits > 0 && bits <= 8) ? GL_RGBA : bits == 10 ? GL_RGB10_A2 : GL_RGBA16;
    if (format != s->kept_format)
        PM_GlTargetEnd(&s->pass, &s->to[2]);
    s->kept_format = format;
    if (!PM_GlTarget(&s->pass, &s->to[2], (unsigned)s->now.at[2], (unsigned)s->now.at[3], format))
        return false;
    s->kept = s->now;
    return true;
}

void PM_GlScaleEnd(pm_glscale *s)
{
    const opengl_vtable_t *vt = s->pass.vt;
    const GLint *at = s->now.at;
    const float w = (float)at[2], h = (float)at[3];
    GLint prog = 0;
    vt->GetIntegerv(GL_CURRENT_PROGRAM, &prog);
    /* EASU: source-size picture -> placement-size texture */
    s->pass.BindFramebuffer(GL_FRAMEBUFFER, s->to[1].fbo);
    vt->Viewport(0, 0, at[2], at[3]);
    vt->UseProgram(s->easu);
    vt->Uniform1i(s->easu_src, 0);
    vt->Uniform2f(s->easu_in, (float)s->now.part[2], (float)s->now.part[3]);
    vt->Uniform2f(s->easu_out, w, h);
    PM_GlDraw(&s->pass, s->easu, s->to[0].tex);
    /* RCAS: into the window, at VLC's placement, or first into the picture that is kept */
    const bool keeps = Keeps(s);
    if (!keeps) {
        s->pass.BindFramebuffer(GL_FRAMEBUFFER, (GLuint)s->prev_fbo);
        vt->Viewport(at[0], at[1], at[2], at[3]);
    }
    vt->UseProgram(s->rcas);
    vt->Uniform1i(s->rcas_src, 0);
    vt->Uniform2f(s->rcas_size, w, h);
    vt->Uniform2f(s->rcas_origin, keeps ? 0.f : (float)at[0], keeps ? 0.f : (float)at[1]);
    vt->Uniform1f(s->rcas_sharp, s->sharp);
    PM_GlDraw(&s->pass, s->rcas, s->to[1].tex);
    if (keeps) {
        s->pass.BindFramebuffer(GL_FRAMEBUFFER, (GLuint)s->prev_fbo);
        vt->Viewport(at[0], at[1], at[2], at[3]);
        ShowKept(s);
    }
    if (s->timed) vt->Finish();
    PM_GlPaceDrew(s->pace, s->begun, s->timed ? mdate() - s->begun : 0);
    vt->UseProgram((GLuint)prog);
}
