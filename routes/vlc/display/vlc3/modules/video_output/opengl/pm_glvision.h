// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glvision: Colour vision assist (logic/picture/colour_vision.h) in PushMPC's OpenGL output forks: the last step over the film's finished picture, whoever made or enlarged it, once. What VLC lays
// over the film keeps its colours. pm_glhdr says for which picture: where the film is shown in HDR the step stands in the curve's own pass (Text, Use); everywhere else it has the pass below.
// Off: nothing of it is made. C++ alone: pm_glhdr is its one user.
#ifndef PM_GLVISION_H
#define PM_GLVISION_H

#include <string>
#include "pm_glpass.h"
#include "../../../../../../../logic/picture/colour_vision.h"

namespace pm::glvision {

struct Ask {
    vision::Wish wish; Light how = Light::Sdr;                   // what the user chose, and how the film's codes hold light
    bool operator==(const Ask &) const = default;
};
// GLSL, in the place of the curve's text, which it holds: vec3 PmSeen(vec3 shown), and vec3 PmSeenLight(vec3 light) for a picture that is light yet (cd/m2): no PQ is made only to be undone
std::string Text();
void Use(const opengl_vtable_t &, GLuint program, const Ask &);  // the numbers of it, in the program in use

// The film in a picture of its own, and from there into the framebuffer and the viewport VLC draws into
class Pass {
public:
    ~Pass();
    bool Make(vlc_object_t *, vlc_gl_t *, const opengl_vtable_t *, unsigned glsl_version, const char *precision_header);   // false: this OpenGL cannot, the log says why
    // from here on VLC draws the film into the picture. window: its width and height, 0: nobody knows. false: there is none of this size, and the film goes where it ever went
    bool Begin(const unsigned (&window)[2]);
    // the film is drawn: it goes to its place, as a whole, also while VLC blends already what comes next. Once after each Begin that took it
    void Lay(const Ask &);
private:
    pm_glpass m_pass = {};
    GLuint m_program = 0;
    pm_gltarget m_film = {};
    bool m_open = false;
    GLint m_prev = 0, m_port[4] = {};                             // what was bound at Begin: the framebuffer, the viewport
};

}  // namespace pm::glvision
#endif
