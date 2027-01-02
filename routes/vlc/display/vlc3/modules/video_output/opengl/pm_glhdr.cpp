// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glhdr: SDR to HDR in PushMPC's OpenGL output forks; see pm_glhdr.h.
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vlc_common.h>
#include <vlc_variables.h>
#include "pm_film.h"
#include "pm_glhdr.h"
#include "pm_glvision.h"
#include "pm_sdr_curve_glsl.h"   // generated from engine/shaders/sdr_curve.hlsli
#include "../../../../../../../logic/hdr/sdr_curve.h"
#include "../../../../../pushcore_bridge/pm_status.h"

#ifndef GL_PIXEL_PACK_BUFFER
# define GL_PIXEL_PACK_BUFFER 0x88EB
#endif
#ifndef GL_STREAM_READ
# define GL_STREAM_READ 0x88E1
#endif
#ifndef GL_READ_ONLY
# define GL_READ_ONLY 0x88B8
#endif

using pm::hdr::SdrCurve;

namespace {

// the picture as the limiter sees it: kW x kH samples of it, averaged to one by the mip chain (powers of two: every sample counts the same), as on Windows (pm_hdr_d3d11.cpp)
constexpr GLsizei kW = 256, kH = 128;
constexpr GLint kLast = 8;                               // the mip of one pixel
constexpr int kReads = 3, kChannels = 4;                 // averages on their way back
constexpr GLsizeiptr kBytes = kChannels * sizeof(GLfloat);

constexpr char kUniforms[] = "uniform sampler2D pm_src;\nuniform vec4 pm_a;\nuniform vec4 pm_b;\nuniform float pm_wide;\n"
                             "vec3 PmFilm(vec2 at) { vec3 c = texture2D(pm_src, at).rgb; return pm_wide > 0.5 ? To709(c, pm_a.x) : c; }\n";
// the film as it is shown, and with what lies over it. Colour vision assist stands between the two: the curve's light goes through it, a grey stays the curve's own
constexpr char kEyed[] = "vec3 PmEyed(vec3 c) { return c.r == c.g && c.g == c.b ? SdrCurve(c, pm_a, pm_b) : PmSeenLight(SdrCurveLight(c, pm_a, pm_b)); }\n";
std::string Curve(const std::string &shown) { return "uniform vec2 pm_size;\nvoid main() { gl_FragColor = vec4(" + shown + ", 1.0); }\n"; }
std::string Under(const std::string &shown)
{
    return "uniform vec2 pm_size;\nuniform sampler2D pm_over;\n"
           "void main() { vec2 at = gl_FragCoord.xy / pm_size; vec3 c = " + shown + "; vec4 o = texture2D(pm_over, at); gl_FragColor = vec4(o.a > 0.0 ? CurveUnder(c, o, pm_a) : c, 1.0); }\n";
}
constexpr char kSums[] = "uniform vec4 pm_at;\n"         // the film's place in the picture, as shares: left, low, width, height
                         "void main() { gl_FragColor = vec4((SdrCurveSums(clamp(PmFilm(pm_at.xy + gl_FragCoord.xy * pm_at.zw), 0.0, 1.0), pm_a, pm_b) - 0.5) / 1024.0, 1.0); }\n";

// how a film is shown
struct Look {
    SdrCurve c; bool wide = false;                               // the film has BT.2020's primaries
    bool operator==(const Look &) const = default;
};

// what draws it, while a film is shown so
struct Stage {
    pm_glpass pass = {};
    void (APIENTRY *GenerateMipmap)(GLenum) = nullptr;
    void (APIENTRY *ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) = nullptr;
    void *(APIENTRY *MapBuffer)(GLenum, GLenum) = nullptr;
    GLboolean (APIENTRY *UnmapBuffer)(GLenum) = nullptr;
    void (APIENTRY *BlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum) = nullptr;
    Look look;
    pm::glvision::Ask eyes{ {}, pm::Light::Pq };                  // what the curve makes is PQ
    pm::hdr::CurveLimiter limiter;
    struct Drawn { GLuint curve = 0, under = 0; } bare, eyed;     // the film, and with what lies over it (0: this OpenGL has no way to keep that apart); eyed: with the assist, made when it is first asked for
    GLuint sums = 0;
    bool laid = false, within = false, told = false;             // something lies over this picture: in a picture of its own, or drawn into the film's, which has no extra light then: white is paper white. That was said
    pm_gltarget film = {}, over = {}, done[2] = {}, tiny = {}, last = {};   // last: the framebuffer of tiny's last mip, no picture of its own
    GLuint read[kReads] = {};
    mtime_t at[kReads] = {}, seen = VLC_TS_INVALID;             // the picture whose average read[i] holds (VLC_TS_INVALID: none)
    int next = 0, to = 0;
    pm_gldrawn was = {};                                         // the film in the picture finished last, done[to ^ 1]; what 0: something lay over it, or it had another look
    GLint prev = 0, port[4] = {};                                // what was bound at Begin: the framebuffer, the viewport

    const opengl_vtable_t &vt() const { return *pass.vt; }
    void Use(GLuint program, float gain) const
    {
        const SdrCurve::Numbers n = look.c.For(gain); const auto at_ = [&](const char *name) { return vt().GetUniformLocation(program, name); };
        vt().UseProgram(program); vt().Uniform1i(at_("pm_src"), 0); vt().Uniform1f(at_("pm_wide"), look.wide ? 1.0f : 0.0f);
        vt().Uniform4fv(at_("pm_a"), 1, n.a); vt().Uniform4fv(at_("pm_b"), 1, n.b);
    }
    void Forget() { std::fill(at, at + kReads, mtime_t(VLC_TS_INVALID)); seen = VLC_TS_INVALID; }
    bool Limits() const { return look.c.average > 0 && sums; }   // 0: the user's, no limiter
    bool Make(const pm_glhdr_host &);
    bool Eyes(const pm::vision::Wish &);                         // the curve with the assist, or without; false: it cannot be drawn, and the film stays without it
    void Take(const Look &l) { look = l; was.what = 0; limiter.Restart(); Forget(); }
    bool Begin(unsigned w, unsigned h);
    void Over();
    GLuint Done(mtime_t date, const pm_gldrawn &now);
    ~Stage();
private:
    bool Programs(Drawn &, bool eyes);
    void End(Drawn &);
    void Measure(mtime_t date);
    bool MeasureSet();
};

bool Stage::Make(const pm_glhdr_host &o)   // false: this OpenGL lacks what it needs, the log says what
{
    if (!PM_GlPassInit(&pass, VLC_OBJECT(o.gl), o.gl, o.vt, o.glsl_version, o.precision_header, "PushMPC SDR to HDR")) return false;
    const auto of = [&](auto &f, const char *name) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(vlc_gl_GetProcAddress(o.gl, name)); return f != nullptr; };
    const bool reads = of(GenerateMipmap, "glGenerateMipmap") & of(ReadPixels, "glReadPixels") & of(MapBuffer, "glMapBuffer") & of(UnmapBuffer, "glUnmapBuffer");
    of(BlendFuncSeparate, "glBlendFuncSeparate");
    if (!Programs(bare, false)) return false;
    if (!bare.under) msg_Warn(o.gl, "PushMPC SDR to HDR: the film has no extra light while something lies over it (the subtitles' pass could not be set up)");
    GLint was = 0; vt().GetIntegerv(GL_FRAMEBUFFER_BINDING, &was);
    if (reads) sums = PM_GlProgram(&pass, (std::string(k_pm_sdr_curve_glsl) + kUniforms).c_str(), kSums);
    if (sums && !MeasureSet()) { vt().DeleteProgram(sums); sums = 0; }
    pass.BindFramebuffer(GL_FRAMEBUFFER, GLuint(was));
    if (!sums) msg_Warn(o.gl, "PushMPC SDR to HDR: bright scenes are not limited (the measurement could not be set up)");
    return true;
}

bool Stage::Programs(Drawn &to_, bool with)
{
    const std::string text = with ? pm::glvision::Text() + kUniforms + kEyed : std::string(k_pm_sdr_curve_glsl) + kUniforms;
    const auto shown = [&](const char *at_) { const std::string film_ = std::string("PmFilm(") + at_ + ")"; return with ? "PmEyed(" + film_ + ")" : "SdrCurve(" + film_ + ", pm_a, pm_b)"; };
    to_.curve = PM_GlProgram(&pass, text.c_str(), Curve(shown("gl_FragCoord.xy / pm_size")).c_str());
    if (to_.curve && BlendFuncSeparate) to_.under = PM_GlProgram(&pass, text.c_str(), Under(shown("at")).c_str());
    return to_.curve != 0;
}
void Stage::End(Drawn &d)
{
    for (const GLuint p : { std::exchange(d.curve, 0), std::exchange(d.under, 0) }) if (p) vt().DeleteProgram(p);
}
bool Stage::Eyes(const pm::vision::Wish &w)
{
    if (w == eyes.wish) return true;
    if (w.On() && !eyed.curve && (!Programs(eyed, true) || (bare.under && !eyed.under))) { End(eyed); eyes.wish = {}; was.what = 0; return false; }
    if (!w.On()) End(eyed);
    eyes.wish = w; was.what = 0;                                   // drawn anew, in a pause too
    return true;
}

bool Stage::MeasureSet()
{
    if (!PM_GlTarget(&pass, &tiny, kW, kH, GL_RGBA16F)) return false;
    vt().BindTexture(GL_TEXTURE_2D, tiny.tex);
    vt().TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    GenerateMipmap(GL_TEXTURE_2D);                               // makes the mips
    pass.GenFramebuffers(1, &last.fbo);
    pass.BindFramebuffer(GL_FRAMEBUFFER, last.fbo);
    pass.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tiny.tex, kLast);
    if (pass.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
    vt().GenBuffers(kReads, read);
    for (const GLuint b : read) { vt().BindBuffer(GL_PIXEL_PACK_BUFFER, b); vt().BufferData(GL_PIXEL_PACK_BUFFER, kBytes, nullptr, GL_STREAM_READ); }
    vt().BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return true;
}

Stage::~Stage()
{
    if (!pass.vbo) return;                                         // nothing was made
    for (pm_gltarget *t : { &film, &over, &done[0], &done[1], &tiny, &last }) PM_GlTargetEnd(&pass, t);
    if (read[0]) vt().DeleteBuffers(kReads, read);
    End(bare); End(eyed);
    if (sums) vt().DeleteProgram(sums);
    PM_GlPassEnd(&pass);
}

bool Stage::Begin(unsigned w, unsigned h)
{
    vt().GetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
    vt().GetIntegerv(GL_VIEWPORT, port);
    laid = within = false;
    if (PM_GlTarget(&pass, &done[to], w, h, GL_RGBA16F) && PM_GlTarget(&pass, &film, w, h, GL_RGBA16)) return true;   // the film's stays bound
    pass.BindFramebuffer(GL_FRAMEBUFFER, GLuint(prev));
    msg_Warn(pass.obj, "PushMPC SDR to HDR: no picture of %ux%u in half floats", w, h);
    return false;
}

// what VLC draws from here on lies over the film: into a picture of its own, colour times opacity, and how much it covers
void Stage::Over()
{
    laid = bare.under && PM_GlTarget(&pass, &over, film.w, film.h, GL_RGBA16F);
    if (!laid) {                                                   // asked again with the next picture
        within = true;
        if (bare.under && !std::exchange(told, true)) msg_Warn(pass.obj, "PushMPC SDR to HDR: no memory for the subtitles' own picture: the film has no extra light while they lie over it");
        pass.BindFramebuffer(GL_FRAMEBUFFER, film.fbo);
        return;
    }
    vt().ClearColor(0, 0, 0, 0); vt().Clear(GL_COLOR_BUFFER_BIT);
    vt().ClearColor(0, 0, 0, 1);                                   // VLC's own, set once when it opens
    BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

// the picture just drawn, small and averaged, on its way back; and the oldest one that comes back moves the gain
void Stage::Measure(mtime_t date)
{
    if (!Limits() || date == seen) return;                        // the same picture drawn again
    seen = date;
    const float w = float(film.w), h = float(film.h);              // of the film only what lies in the window
    const float x0 = std::clamp(float(port[0]), 0.0f, w), y0 = std::clamp(float(port[1]), 0.0f, h), x1 = std::clamp(float(port[0] + port[2]), 0.0f, w), y1 = std::clamp(float(port[1] + port[3]), 0.0f, h);
    if (x1 <= x0 || y1 <= y0) return;
    pass.BindFramebuffer(GL_FRAMEBUFFER, tiny.fbo);
    vt().Viewport(0, 0, kW, kH);
    Use(sums, 1.0f);                                              // the extra light at gain 1
    const GLfloat at_[] = { x0 / w, y0 / h, (x1 - x0) / w / kW, (y1 - y0) / h / kH };
    vt().Uniform4fv(vt().GetUniformLocation(sums, "pm_at"), 1, at_);
    PM_GlDraw(&pass, sums, film.tex);
    vt().BindTexture(GL_TEXTURE_2D, tiny.tex);
    GenerateMipmap(GL_TEXTURE_2D);
    vt().BindBuffer(GL_PIXEL_PACK_BUFFER, read[next]);
    if (at[next] != VLC_TS_INVALID)
        if (const void *const got = MapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY)) {
            GLfloat mean[kChannels]; std::memcpy(mean, got, sizeof(mean)); UnmapBuffer(GL_PIXEL_PACK_BUFFER);
            limiter.TakeAverage(mean, double(at[next]) / CLOCK_FREQ, look.c);
        }
    pass.BindFramebuffer(GL_FRAMEBUFFER, last.fbo);
    ReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, nullptr);            // into the buffer, without waiting
    vt().BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    at[next] = date;
    next = (next + 1) % kReads;
}

GLuint Stage::Done(mtime_t date, const pm_gldrawn &now)
{
    const pm_gltarget &last = done[to ^ 1];
    if (!laid && PM_GlSame(&was, &now) && last.w == film.w && last.h == film.h) { pass.BindFramebuffer(GL_FRAMEBUFFER, GLuint(prev)); return last.tex; }
    was = now;
    if (laid) was.what = 0;
    Measure(date);
    const Drawn &d = eyes.wish.On() ? eyed : bare;
    const GLuint by = laid ? d.under : d.curve;
    pass.BindFramebuffer(GL_FRAMEBUFFER, done[to].fbo);
    vt().Viewport(0, 0, GLsizei(film.w), GLsizei(film.h));
    Use(by, within ? 0.0f : Limits() ? limiter.Gain(look.c) : look.c.gain);
    if (eyes.wish.On()) pm::glvision::Use(vt(), by, eyes);
    vt().Uniform2f(vt().GetUniformLocation(by, "pm_size"), float(film.w), float(film.h));
    if (laid) { vt().Uniform1i(vt().GetUniformLocation(by, "pm_over"), 1); vt().ActiveTexture(GL_TEXTURE0 + 1); vt().BindTexture(GL_TEXTURE_2D, over.tex); }
    PM_GlDraw(&pass, by, film.tex);
    vt().Viewport(port[0], port[1], port[2], port[3]);
    pass.BindFramebuffer(GL_FRAMEBUFFER, GLuint(prev));
    vt().Flush();                                                  // for the context that shows it
    const GLuint tex = done[to].tex;
    to ^= 1;
    return tex;
}

} // namespace

struct pm_glhdr {
    pm_glhdr_host o;
    int screen = PM_SCREEN_NOT_YET; unsigned w = 0, h = 0;         // as the output named them; w 0: it never did
    unsigned window[2] = {};                                       // ... with the viewport (PM_GlHdrWindow)
    bool asked = false, wants = false;                             // the settings were asked for this screen; they may ask for HDR on some screen
    int may = PM_STATUS_HDR_OFF, is = PM_STATUS_HDR_OFF;           // for an ordinary film, and for the one that plays
    SdrCurve curve;                                                // with may _ON
    std::unique_ptr<Stage> stage;
    bool failed = false;                                           // this OpenGL cannot: not tried again in this output
    pm::glvision::Ask eyes;                                        // Colour vision assist: asked of this film
    std::unique_ptr<pm::glvision::Pass> plain;                     // ... and its own pass, while the film is not shown in HDR
    bool cannot = false, blind = false, lays = false;              // this OpenGL cannot draw the assist: not tried again until another one is asked; the app was told so; this picture goes through `plain`
    mtime_t date = VLC_TS_INVALID;                                 // the prepared picture's
    GLuint picture = 0;

    void Ask() { SdrCurve c; wants = PM_GlUserCurve(o.user, PM_SCREEN_HDR, &c) == PM_STATUS_HDR_ON; }   // as if the screen could show it: a look at it decides
    bool Lit(const Look &l);
    void Tell(int now);
    void Eyes(const video_format_t &film, bool lit);
    void Blind(bool now);
};

pm_glhdr *PM_GlHdrOpen(const pm_glhdr_host *o)
{
    for (const char *const name : { PM_STATUS_HDR, PM_STATUS_VISION }) var_Create(o->gl->obj.libvlc, name, VLC_VAR_INTEGER);
    return new pm_glhdr{ *o };
}
void PM_GlHdrClose(pm_glhdr *h)
{
    if (!h) return;
    h->stage.reset(); h->plain.reset();
    for (const char *const name : { PM_STATUS_HDR, PM_STATUS_VISION }) { var_SetInteger(h->o.gl->obj.libvlc, name, 0); var_Destroy(h->o.gl->obj.libvlc, name); }
    delete h;
}

bool PM_GlHdrScreen(pm_glhdr *h, int screen, unsigned width, unsigned height)
{
    if (!width || !height) return h->wants;
    if (!h->w) h->Ask();
    if (screen != h->screen) h->asked = false;
    h->screen = screen; h->w = width; h->h = height;
    return h->wants;
}
void PM_GlHdrWindow(pm_glhdr *h, unsigned width, unsigned height) { h->window[0] = width; h->window[1] = height; }
bool PM_GlHdrAtOnce(const pm_glhdr *h) { SdrCurve c; return PM_GlUserCurve(h->o.user, PM_GlUserScreen(2.0), &c) == PM_STATUS_HDR_ON; }   // 2: any screen that names more than white
GLuint PM_GlHdrPicture(const pm_glhdr *h) { return h->picture; }

// the stage for this look. false: this OpenGL cannot, and the film stays as it is
bool pm_glhdr::Lit(const Look &l)
{
    if (failed) return false;
    if (stage && stage->look == l) return true;
    if (!stage) { stage = std::make_unique<Stage>(); failed = !stage->Make(o); }
    if (failed) return false;                                      // what is there goes once nobody holds its picture (Prepare)
    stage->Take(l);
    msg_Info(o.gl, "PushMPC SDR to HDR: PushMPC's curve, paper white %.0f cd/m2, up to %.0f, bright scenes %s", double(l.c.white), double(l.c.Peak()), l.c.average > 0 ? "limited" : "as they are");
    return true;
}
void pm_glhdr::Tell(int now)
{
    if (now == is) return;
    is = now;
    if (is != PM_STATUS_HDR_ON)
        msg_Info(o.gl, "PushMPC SDR to HDR: %s", is == PM_STATUS_HDR_NO_SCREEN ? "switched on, but the screen shows no HDR: the film stays as it is" :
                 is == PM_STATUS_HDR_FAILED ? "switched on, but this OpenGL cannot do it: the film stays as it is" : "off");
    var_SetInteger(o.gl->obj.libvlc, PM_STATUS_HDR, is);           // the app hears it (pm_status.h)
}

void PM_GlHdrPrepare(pm_glhdr *h, bool news, mtime_t date)
{
    h->date = date;
    if (h->stage && h->is != PM_STATUS_HDR_ON && !h->picture) h->stage.reset();   // a picture was shown without it: nobody holds its own any more
    if (h->w) {
        if (news) h->Ask();
        if (news || !h->asked) h->may = PM_GlUserCurve(h->o.user, h->screen, &h->curve);
        h->asked = true;
    }
    int is = h->may;
    // VLC keeps an output for the next film of the same size and tells it none of that one's colours: they are asked of the decoder
    video_format_t film = *h->o.film; const void *id;
    if ((is == PM_STATUS_HDR_ON || PM_GlUserEyes(h->o.user).On()) && !PM_FilmOf(VLC_OBJECT(h->o.gl), h->o.film, &film, &id)) film = *h->o.film;
    if (is == PM_STATUS_HDR_ON) {
        Look l; l.c = h->curve; l.c.dither = false; l.wide = film.primaries == COLOR_PRIMARIES_BT2020;
        if (film.transfer == TRANSFER_FUNC_SMPTE_ST2084 || film.transfer == TRANSFER_FUNC_HLG) is = PM_STATUS_HDR_OFF;   // it is HDR itself
        else if (!h->Lit(l)) is = PM_STATUS_HDR_FAILED;
    }
    h->Tell(is);
    h->Eyes(film, is == PM_STATUS_HDR_ON);
}

// the assist for this film, where it is drawn now: the end of the curve, or its own pass
void pm_glhdr::Eyes(const video_format_t &film, bool lit)
{
    // without HDR VLC hands an HDR film's codes to the window as they are
    const pm::glvision::Ask now{ PM_GlUserEyes(o.user), film.transfer == TRANSFER_FUNC_SMPTE_ST2084 ? pm::Light::Pq : film.transfer == TRANSFER_FUNC_HLG ? pm::Light::Hlg : pm::Light::Sdr };
    if (!(now.wish == eyes.wish)) { cannot = false; msg_Info(o.gl, "PushMPC Colour vision assist: %s", now.wish.On() ? "on" : "off"); }
    eyes = now;
    if (lit && !cannot) cannot = !stage->Eyes(now.wish);
    if (lit || !now.wish.On()) plain.reset();
    else if (!plain && !cannot) {
        plain = std::make_unique<pm::glvision::Pass>();
        cannot = !plain->Make(VLC_OBJECT(o.gl), o.gl, o.vt, o.glsl_version, o.precision_header);
        if (cannot) plain.reset();
    }
    if (cannot || lit || !now.wish.On()) Blind(cannot);            // else its next picture tells (PM_GlHdrBegin)
}
void pm_glhdr::Blind(bool now)
{
    if (now == std::exchange(blind, now)) return;
    if (now) msg_Warn(o.gl, "PushMPC Colour vision assist: it cannot be drawn here: the film stays as it is");
    var_SetInteger(o.gl->obj.libvlc, PM_STATUS_VISION, now);       // the app hears it (pm_status.h)
}

bool PM_GlHdrBegin(pm_glhdr *h)
{
    h->picture = 0; h->lays = false;
    if (h->is == PM_STATUS_HDR_ON && h->stage) {
        if (h->stage->Begin(h->w, h->h)) return true;
        h->failed = true;                                          // from the next picture on it is not tried again
        return false;
    }
    if (!h->plain) return false;
    h->lays = h->plain->Begin(h->window);
    h->Blind(!h->lays);                                            // no picture of this size: each one is asked for again
    return h->lays;
}
void PM_GlHdrOver(pm_glhdr *h) { if (h->lays) h->plain->Lay(h->eyes); else h->stage->Over(); }
void PM_GlHdrDone(pm_glhdr *h, const pm_gldrawn *film) { if (h->lays) h->plain->Lay(h->eyes); else h->picture = h->stage->Done(h->date, *film); }
