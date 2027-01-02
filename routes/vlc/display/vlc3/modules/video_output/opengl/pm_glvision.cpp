// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glvision: Colour vision assist in PushMPC's OpenGL output forks; see pm_glvision.h.
#include <algorithm>
#include <iterator>
#include "pm_glvision.h"
#include "pm_seen_glsl.h"   // generated from engine/shaders/sdr_curve.hlsli, light.hlsli, colour_vision.hlsli

namespace pm::glvision {

namespace {
constexpr const char *kRows[vision::kC] = { "pm_seen0", "pm_seen1", "pm_seen2" };
constexpr char kSeen[] = "uniform vec4 pm_seen0;\nuniform vec4 pm_seen1;\nuniform vec4 pm_seen2;\n"
                         "vec3 PmSeen(vec3 shown) { return SeenApart(shown, pm_seen0, pm_seen1, pm_seen2); }\n"
                         "vec3 PmSeenLight(vec3 light) { return PmSat(ToShown(SeenLight(light, pm_seen0, pm_seen1, pm_seen2), int(pm_seen0.w))); }\n";
constexpr char kLay[] = "uniform sampler2D pm_src;\nuniform vec2 pm_size;\n"
                        "void main() { gl_FragColor = vec4(PmSeen(texture2D(pm_src, gl_FragCoord.xy / pm_size).rgb), 1.0); }\n";
}

std::string Text() { return std::string(k_pm_seen_glsl) + kSeen; }
void Use(const opengl_vtable_t &vt, GLuint program, const Ask &a)
{
    const vision::Numbers n = vision::NumbersOf(a.wish, a.how);
    for (size_t i = 0; i < std::size(kRows); ++i) vt.Uniform4fv(vt.GetUniformLocation(program, kRows[i]), 1, n.row[i]);
}

bool Pass::Make(vlc_object_t *obj, vlc_gl_t *gl, const opengl_vtable_t *vt, unsigned glsl_version, const char *precision_header)
{
    if (PM_GlPassInit(&m_pass, obj, gl, vt, glsl_version, precision_header, "PushMPC Colour vision assist")) m_program = PM_GlProgram(&m_pass, Text().c_str(), kLay);
    return m_program != 0;
}
Pass::~Pass()
{
    if (!m_pass.vbo) return;                                       // nothing was made
    PM_GlTargetEnd(&m_pass, &m_film);
    if (m_program) m_pass.vt->DeleteProgram(m_program);
    PM_GlPassEnd(&m_pass);
}

bool Pass::Begin(const unsigned (&window)[2])
{
    const opengl_vtable_t &vt = *m_pass.vt;
    if (!m_open) { vt.GetIntegerv(GL_FRAMEBUFFER_BINDING, &m_prev); vt.GetIntegerv(GL_VIEWPORT, m_port); }   // VLC breaks a drawing off when it has no memory: then the picture is still bound
    // from the window's corner to the film's end, or the window's where that comes first, so that VLC draws the film at the very place it has without us, and it is cut at the same edge: it reads the film between
    // its pixels, and where exactly, an OpenGL may round by both.
    // 16 bits a colour: what the film has is rounded once, by the window
    const auto end = [&](int i) { const unsigned film = unsigned(std::max(m_port[i] + m_port[i + 2], 1)); return window[i] ? std::min(film, window[i]) : film; };   // 1: a film that lies beside the window as a whole
    m_open = m_port[2] > 0 && m_port[3] > 0 && PM_GlTarget(&m_pass, &m_film, end(0), end(1), GL_RGBA16);
    if (!m_open) m_pass.BindFramebuffer(GL_FRAMEBUFFER, GLuint(m_prev));
    return m_open;
}

void Pass::Lay(const Ask &a)
{
    if (!m_open) return;
    m_open = false;
    const opengl_vtable_t &vt = *m_pass.vt; GLint used = 0;
    vt.GetIntegerv(GL_CURRENT_PROGRAM, &used);
    m_pass.BindFramebuffer(GL_FRAMEBUFFER, GLuint(m_prev));
    vt.Viewport(m_port[0], m_port[1], m_port[2], m_port[3]);
    vt.Clear(GL_COLOR_BUFFER_BIT);                                 // VLC's own went to the picture: what lies beside the film
    vt.UseProgram(m_program);
    vt.Uniform1i(vt.GetUniformLocation(m_program, "pm_src"), 0);
    vt.Uniform2f(vt.GetUniformLocation(m_program, "pm_size"), float(m_film.w), float(m_film.h));
    Use(vt, m_program, a);
    PM_GlDraw(&m_pass, m_program, m_film.tex);
    vt.UseProgram(GLuint(used));
}

}  // namespace pm::glvision
