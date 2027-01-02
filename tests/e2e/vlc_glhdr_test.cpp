// pm_glhdr_test: an ordinary film shown in HDR by PushMPC's OpenGL outputs for VLC (pm_glhdr), through VLC's own drawing (vout_helper.c, with a real libvlccore), without a window: the curve against its
// figures, Colour vision assist in and without HDR (pm_glvision), what VLC lays over the film, the bright-scene limiter against the processor's, who gets it and who doesn't, the film without HDR byte for byte, the output opened and closed many times.
// On Linux by EGL (Mesa's software driver will do), on a Mac by CGL: the one place where Apple's own compiler sees these shaders.
//   pm_glhdr_test [folder]   folder: the pictures as raw halves of what was drawn (32 bit floats, R G B, low line first; <name>-<w>x<h>.f32)
#include <vlc_common.h>
#include <vlc_picture.h>
#include <vlc_subpicture.h>
#include <vlc_vout_display.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
extern "C" {
#include "../../routes/vlc/display/vlc3/modules/video_output/opengl/vout_helper.h"
#include "../../routes/vlc/display/vlc3/modules/video_output/opengl/pm_glhdr.h"
#include "../../routes/vlc/display/vlc3/modules/video_output/opengl/pm_glpace.h"
#include "../../routes/vlc/display/vlc3/modules/video_output/opengl/pm_glturn.h"
#include "../../routes/vlc/display/vlc3/modules/video_output/pm_layer_place.h"
struct libvlc_instance_t { libvlc_int_t *core; };   // its first member in VLC 3 (lib/libvlc_internal.h)
libvlc_instance_t *libvlc_new(int, const char *const *);
void libvlc_release(libvlc_instance_t *);
}
const char vlc_module_name[] = "pm_glhdr_test";      // a plug-in's module descriptor has it
#include "../../logic/hdr/tier.h"
#include "../support/live_seen.h"
#include "../support/rows.h"
#include "../../routes/vlc/display/tests/sdr_curve_figures.h"
#include "../../routes/vlc/display/tests/seen_apart.h"
#include "../../routes/vlc/src/shown.h"
#include "../../routes/vlc/pushcore_bridge/status_give.h"
#ifdef __APPLE__
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <dlfcn.h>
#else
#include <EGL/egl.h>
#endif

using pm::hdr::SdrCurve;

namespace {

constexpr double kCode = 1023;                          // codes of 10 bits
constexpr double kMostCodes = 1.0, kMostGain = 0.02;    // how far the picture and the limiter's gain may lie from the figures (stated before the first run)
constexpr mtime_t kFrame = CLOCK_FREQ / 24;
constexpr int kNever = -9;
libvlc_int_t *g_vlc;
const char *g_without = "";                             // an OpenGL without this function
bool g_full = false;                                    // ... that has no memory for another picture
std::filesystem::path g_ini, g_out;

#ifdef __APPLE__
void *Raw(const char *name) { return dlsym(RTLD_DEFAULT, name); }
bool Context()
{
    const CGLPixelFormatAttribute ways[] = { kCGLPFAAllowOfflineRenderers, kCGLPFAColorSize, CGLPixelFormatAttribute(24), CGLPixelFormatAttribute(0) };
    CGLPixelFormatObj f = nullptr; GLint n = 0; CGLContextObj c = nullptr;
    if (CGLChoosePixelFormat(ways, &f, &n) || !f || CGLCreateContext(f, nullptr, &c) || CGLSetCurrentContext(c)) return false;
    GLuint tex = 0, window = 0;                         // no window here, so a picture stands for it: VLC draws into what is bound
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 640, 360, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &window); glBindFramebuffer(GL_FRAMEBUFFER, window); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}
#else
void *Raw(const char *name) { return reinterpret_cast<void *>(eglGetProcAddress(name)); }
bool Context()
{
    const EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); EGLConfig c; EGLint n = 0;
    const EGLint ways[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_NONE }, size[] = { EGL_WIDTH, 640, EGL_HEIGHT, 360, EGL_NONE };
    if (!eglInitialize(d, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(d, ways, &c, 1, &n) || !n) return false;
    const EGLSurface s = eglCreatePbufferSurface(d, c, size); const EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, nullptr);
    return s && x && eglMakeCurrent(d, s, s, x);
}
#endif
template <class F> F Gl(const char *name) { return reinterpret_cast<F>(Raw(name)); }
int g_programs;  // programs made
GLuint Program() { ++g_programs; return Gl<GLuint (*)()>("glCreateProgram")(); }
int g_passes;   // drawings of our own steps: each asks for its corner's name once (PM_GlDraw), VLC only when it opens
GLint Corner(GLuint program, const GLchar *name) { g_passes += !std::strcmp(name, "pm_pos"); return Gl<GLint (*)(GLuint, const GLchar *)>("glGetAttribLocation")(program, name); }
void *Proc(vlc_gl_t *, const char *name) { return std::strcmp(name, "glGetAttribLocation") ? Raw(name) : reinterpret_cast<void *>(Corner); }
std::array<GLint, 4> g_film;   // the viewport VLC draws a picture's film at: where it stands as VLC names its first matrix (on a Mac the drawing itself asks nobody for its name)
void Matrix(GLint at, GLsizei n, GLboolean turned, const GLfloat *m) { if (!g_film[2]) Gl<void (*)(GLenum, GLint *)>("glGetIntegerv")(GL_VIEWPORT, g_film.data()); Gl<void (*)(GLint, GLsizei, GLboolean, const GLfloat *)>("glUniformMatrix4fv")(at, n, turned, m); }
void *Given(vlc_gl_t *gl, const char *name)             // ... as the output gets it
{
    if (!std::strcmp(name, g_without)) return nullptr;
    if (!std::strcmp(name, "glCreateProgram")) return reinterpret_cast<void *>(Program);
    if (!std::strcmp(name, "glUniformMatrix4fv")) return reinterpret_cast<void *>(Matrix);
    if (!std::strcmp(name, "glCheckFramebufferStatus")) return reinterpret_cast<void *>(+[](GLenum of) -> GLenum { return g_full ? GL_FRAMEBUFFER_UNSUPPORTED : Gl<GLenum (*)(GLenum)>("glCheckFramebufferStatus")(of); });
    return Proc(gl, name);
}

void Settings(const std::string &lines) { std::ofstream(g_ini, std::ios::trunc) << lines; }
constexpr char kOn[] = "SdrToHdr=On\nHdrBoost=High\nHdrLimit=0\nDisplayPeak=1000\n";
SdrCurve On(float times = 5) { SdrCurve c = pm::hdr::SdrCurveFor(times, 1000, 0, false); c.average = 0; return c; }

struct Rgb { uint8_t r, g, b; };
using Paint = std::function<Rgb(int x, int y)>;

// the output as macosx.m drives it: a film of w x h in a window of W x H, at the place `at` (left, low, width, height)
struct Output {
    struct Look { bool lit = false; int w = 0, h = 0; std::vector<float> px; std::array<GLint, 4> film = {}; const float *at(int x, int y) const { return &px[(size_t(h - 1 - y) * size_t(w) + size_t(x)) * 3]; } };   // y from the top
    vlc_gl_t *gl; vout_display_opengl_t *vgl = nullptr; video_format_t fmt; int W, H, w, h, screen; int at[4]; mtime_t date = VLC_TS_0; int passes = 0; const video_format_t *cut = nullptr; bool names = false;   // passes: of our own steps, for the last picture; cut: the part of it that is shown; names: its window, with the viewport (a Mac)
    Output(int w_, int h_, int W_, int H_, int screen_, const std::function<void(video_format_t &)> &as = {}) : W(W_), H(H_), w(w_), h(h_), screen(screen_), at{ 0, 0, W_, H_ }
    {
        gl = static_cast<vlc_gl_t *>(vlc_object_create(g_vlc, sizeof(*gl)));
        gl->getProcAddress = Given; gl->swap = [](vlc_gl_t *) {}; gl->makeCurrent = [](vlc_gl_t *) { return VLC_SUCCESS; }; gl->releaseCurrent = [](vlc_gl_t *) {};
        video_format_Init(&fmt, VLC_CODEC_RGBA); video_format_Setup(&fmt, VLC_CODEC_RGBA, w, h, w, h, 1, 1);
        fmt.primaries = COLOR_PRIMARIES_BT709; fmt.transfer = TRANSFER_FUNC_BT709; if (as) as(fmt);
        const vlc_viewpoint_t view = {}; const vlc_fourcc_t *over = nullptr;
        vgl = vout_display_opengl_New(&fmt, &over, gl, &view);
    }
    ~Output() { vout_display_opengl_Delete(vgl); vlc_object_release(gl); }
    int Told(const char *of = PM_STATUS_HDR) const { return int(var_GetInteger(g_vlc, of)); }
    pm_glhdr *Hdr() const { return vout_display_opengl_PushHdr(vgl); }
    bool Tell() const { return screen != kNever && PM_GlHdrScreen(Hdr(), screen, unsigned(W), unsigned(H)); }   // kNever: an output that never asks (Linux)
    Look Show(const Paint &paint, subpicture_t *over = nullptr, bool again = false)
    {
        picture_t *p = picture_NewFromFormat(&fmt);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const Rgb c = paint(x, y); uint8_t *const to = p->p[0].p_pixels + y * p->p[0].i_pitch + x * 4; to[0] = c.r; to[1] = c.g; to[2] = c.b; to[3] = 255; }
        return Put(p, over, again);
    }
    Look Put(picture_t *p, subpicture_t *over = nullptr, bool again = false)
    {
        p->date = date; if (!again) date += kFrame;
        g_passes = 0; g_film = {}; Tell(); vout_display_opengl_Prepare(vgl, p, over);
        vout_display_opengl_Viewport(vgl, at[0], at[1], unsigned(at[2]), unsigned(at[3])); if (names) PM_GlHdrWindow(Hdr(), unsigned(W), unsigned(H));
        Tell(); vout_display_opengl_Display(vgl, cut ? cut : &fmt); passes = g_passes;
        picture_Release(p); if (over) subpicture_Delete(over);
        Look l; l.lit = PM_GlHdrPicture(Hdr()) != 0; l.film = g_film; l.w = W; l.h = H; l.px.resize(size_t(W) * size_t(H) * 3);
        if (l.lit) {
            Gl<void (*)(GLenum, GLuint)>("glBindTexture")(GL_TEXTURE_2D, PM_GlHdrPicture(Hdr()));
            Gl<void (*)(GLenum, GLint)>("glPixelStorei")(GL_PACK_ALIGNMENT, 1);
            Gl<void (*)(GLenum, GLint, GLenum, GLenum, void *)>("glGetTexImage")(GL_TEXTURE_2D, 0, GL_RGB, GL_FLOAT, l.px.data());
        } else Gl<void (*)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)>("glReadPixels")(0, 0, W, H, GL_RGB, GL_FLOAT, l.px.data());
        return l;
    }
    // ... after what a setting's change takes (settings_watch.h looks every two seconds)
    Look Later(const Paint &paint) { std::this_thread::sleep_for(std::chrono::milliseconds(2100)); return Show(paint); }
};
// a window of 16 bits a colour in the place of the one that is bound, as long as it lives: what the film is before the window rounds it
struct Fine {
    GLint was = 0; GLuint tex = 0, window = 0; template <class... A> static void Call(const char *name, A... a) { Gl<void (*)(A...)>(name)(a...); }
    Fine(int w, int h)
    {
        Call("glGetIntegerv", GLenum(GL_FRAMEBUFFER_BINDING), &was); Call("glGenTextures", GLsizei(1), &tex); Call("glBindTexture", GLenum(GL_TEXTURE_2D), tex); Call("glTexParameteri", GLenum(GL_TEXTURE_2D), GLenum(GL_TEXTURE_MIN_FILTER), GLint(GL_NEAREST));
        Call("glTexImage2D", GLenum(GL_TEXTURE_2D), GLint(0), GLint(GL_RGBA16), GLsizei(w), GLsizei(h), GLint(0), GLenum(GL_RGBA), GLenum(GL_UNSIGNED_SHORT), static_cast<const void *>(nullptr));
        Call("glGenFramebuffers", GLsizei(1), &window); Call("glBindFramebuffer", GLenum(GL_FRAMEBUFFER), window); Call("glFramebufferTexture2D", GLenum(GL_FRAMEBUFFER), GLenum(GL_COLOR_ATTACHMENT0), GLenum(GL_TEXTURE_2D), tex, GLint(0));
    }
    ~Fine() { Call("glBindFramebuffer", GLenum(GL_FRAMEBUFFER), GLuint(was)); Call("glDeleteFramebuffers", GLsizei(1), static_cast<const GLuint *>(&window)); Call("glDeleteTextures", GLsizei(1), static_cast<const GLuint *>(&tex)); }
};
void Keep(const Output::Look &l, const std::string &name)
{
    if (g_out.empty()) return;
    std::ofstream f(g_out / (name + "-" + std::to_string(l.w) + "x" + std::to_string(l.h) + ".f32"), std::ios::binary);
    f.write(reinterpret_cast<const char *>(l.px.data()), std::streamsize(l.px.size() * sizeof(float)));
}
// a region over the film, a colour and an opacity at each point; with: over that one's
using pm::test::Overlay;
subpicture_t *Over(int x, int y, int w, int h, const std::function<Overlay(int, int)> &paint, int pw, int ph, subpicture_t *with = nullptr)
{
    subpicture_t *const s = with ? with : subpicture_New(nullptr); video_format_t f; video_format_Init(&f, VLC_CODEC_RGBA);
    video_format_Setup(&f, VLC_CODEC_RGBA, w, h, w, h, 1, 1);
    subpicture_region_t *const r = subpicture_region_New(&f), **last = &s->p_region; while (*last) last = &(*last)->p_next;
    *last = r; s->i_original_picture_width = pw; s->i_original_picture_height = ph; s->i_alpha = 255;
    r->i_x = x; r->i_y = y; r->i_alpha = 255;
    plane_t &p = r->p_picture->p[0];
    for (int i = 0; i < h; ++i) for (int j = 0; j < w; ++j) { uint8_t *const to = p.p_pixels + i * p.i_pitch + j * 4; const Overlay c = paint(j, i); to[0] = c.r; to[1] = c.g; to[2] = c.b; to[3] = c.a; }
    return s;
}

void Figures(Rgb c, const SdrCurve &k, bool wide, double e[3]) { const double rgb[3] = { c.r / 255.0, c.g / 255.0, c.b / 255.0 }; pm::test::CurveFigures(rgb, k, wide, e); }
using pm::test::NitsOfPq;

// every colour of a lattice and 256 greys, against the figures
void TheCurve()
{
    constexpr int kSide = 17, w = kSide * kSide, h = kSide + 1;
    const Paint lattice = [](int x, int y) { const auto step = [](int i) { return uint8_t(std::lround(i * 255.0 / (kSide - 1))); }; return y == kSide ? Rgb{ uint8_t(std::min(x, 255)), uint8_t(std::min(x, 255)), uint8_t(std::min(x, 255)) } : Rgb{ step(x % kSide), step(x / kSide), step(y) }; };
    const struct { const char *name, *more; float times; bool g24, wide; } ways[] = {
        { "boost High", "HdrBoost=High\n", 5, false, false }, { "boost Off", "HdrBoost=Off\n", 1, false, false }, { "gamma 2.4", "HdrBoost=High\nSdrGamma=2.4\n", 5, true, false }, { "a film of BT.2020", "HdrBoost=High\n", 5, false, true } };
    for (const auto &t : ways) {
        Settings(std::string("SdrToHdr=On\nHdrLimit=0\nDisplayPeak=1000\n") + t.more);
        Output o(w, h, w, h, -1, [&](video_format_t &f) { if (t.wide) f.primaries = COLOR_PRIMARIES_BT2020; });
        const Output::Look l = o.Show(lattice); SdrCurve k = pm::hdr::SdrCurveFor(t.times, 1000, 0, t.g24);
        double worst = 0; Rgb where{};
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { double e[3]; const Rgb c = lattice(x, y); Figures(c, k, t.wide, e); for (int i = 0; i < 3; ++i) if (const double d = std::fabs(l.at(x, y)[i] - e[i]) * kCode; !(d <= worst)) { worst = d; where = c; } }
        std::printf("the curve, %s: %d colours, at most %.3f codes of 10 bits off (at %d %d %d)\n", t.name, w * h, worst, where.r, where.g, where.b);
        ROW(l.lit && worst <= kMostCodes, "%s: lit %d, %.3f codes off, allowed %.1f", t.name, l.lit, worst, kMostCodes);
    }
}

// VLC's subtitles: white is paper white whatever the boost makes of the film's, what is half open darkens the film as in the ordinary picture (sdr_curve_figures.h), and what is beside them stays
void Overlays()
{
    using pm::test::OverTable; constexpr double kPlain = 1.5;   // steps of 8 bits the ordinary picture may be beside the table
    Settings(kOn); constexpr int w = 352, h = 80, kX = w / OverTable::kColumns, kY = h / OverTable::kRows; const SdrCurve k = On(); const OverTable t(k, 255);
    const Paint white = [](int, int) { return Rgb{ 255, 255, 255 }; }, bands = [&](int, int y) { const uint8_t v = uint8_t(t.film[y / kY]); return Rgb{ v, v, v }; };
    const auto subs = [&] { return Over(kX * (OverTable::kColumns - 1), 0, kX, h, [&](int, int y) { Overlay c = OverTable::kText; if (y % kY < 4) c.a = 0; return c; }, w, h, Over(0, 0, w, h, [&](int x, int y) { Overlay c = OverTable::kOver[x / kX]; if (y % kY < 4) c.a = 0; return c; }, w, h)); };
    const auto near = [&](double got, double want) { return std::fabs(got - want) * kCode <= kMostCodes; };
    const double paper = pm::hdr::PqOfNits(k.white), top = pm::hdr::PqOfNits(double(k.Peak()));
    std::vector<float> plain; { Output o(w, h, w, h, kNever); plain = o.Show(bands, subs()).px; }
    Output o(w, h, w, h, -1); const auto solid = [](Overlay c) { return [c](int, int) { return c; }; };
    const Output::Look a = o.Show(white, Over(100, 20, 80, 20, solid({ "", 255, 255, 255, 255 }), w, h));
    std::printf("a white subtitle over a white film: %.1f cd/m2 on %.1f\n", NitsOfPq(a.at(140, 30)[1]), NitsOfPq(a.at(10, 10)[1]));
    ROW(near(a.at(140, 30)[0], paper) && near(a.at(140, 30)[1], paper) && near(a.at(140, 30)[2], paper) && near(a.at(10, 10)[1], top), "white %.1f cd/m2, paper white is %.1f; the film's %.1f, not %.1f", NitsOfPq(a.at(140, 30)[1]), double(k.white), NitsOfPq(a.at(10, 10)[1]), double(k.Peak()));
    const Output::Look bare = o.Show(bands), b = o.Show(bands, subs()), after = o.Show(bands); double off, plainOff; std::string where;
    const auto field = [&](const float *px, int r, int n, double v[3]) { const float *const at = px + (size_t(h - 1 - (r * kY + kY / 2 + 2)) * w + size_t(n * kX + kX / 2)) * 3; for (int i = 0; i < 3; ++i) v[i] = double(at[i]); };
    t.Read([&](int r, int n, double v[3]) { field(b.px.data(), r, n, v); }, [&](int r, int n, double v[3]) { field(plain.data(), r, n, v); }, off, where, plainOff);
    int moved = 0; for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) if (y % kY < 4) moved += !std::equal(b.at(x, y), b.at(x, y) + 3, bare.at(x, y));
    std::printf("over the film: at most %.2f codes off (%s); the ordinary picture %.2f steps\n", off, where.c_str(), plainOff);
    ROW(plainOff <= kPlain, "the ordinary picture is %.2f steps beside what the table says of it", plainOff);
    ROW(b.lit && off <= kMostCodes, "over the film: %.2f codes off (%s)", off, where.c_str());
    ROW(!moved && after.px == bare.px, "%d points of the film beside what lies over it moved; the next picture without it is the one before %d", moved, after.px == bare.px);
    {   // a colour over a colour, on a film of either primaries
        const Rgb film{ 200, 60, 30 }; const Overlay over{ "", 20, 90, 255, 100 };
        for (const bool wide : { false, true }) {
            Output c(w, h, w, h, -1, [&](video_format_t &f) { if (wide) f.primaries = COLOR_PRIMARIES_BT2020; }); const Output::Look l = c.Show([&](int, int) { return film; }, Over(100, 20, 80, 20, solid(over), w, h));
            const double rgb[3] = { film.r / 255.0, film.g / 255.0, film.b / 255.0 }, on[3] = { over.r / 255.0, over.g / 255.0, over.b / 255.0 }, part = over.a / 255.0; double s[3], e[3]; pm::test::CurveLight(rgb, k, wide, s);
            for (int i = 0; i < 3; ++i) s[i] = std::pow(part * on[i] + (1 - part) * std::pow(std::min(s[i], 1.0) + std::max(s[i] - 1, 0.0) * std::pow(1 - part, 4), 1 / double(k.gamma)), double(k.gamma));
            pm::test::LightAsPq(s, k, e); const float *const at = l.at(140, 30); ROW(near(at[0], e[0]) && near(at[1], e[1]) && near(at[2], e[2]), "blue over red, wide %d: %.4f %.4f %.4f, not %.4f %.4f %.4f", wide, double(at[0]), double(at[1]), double(at[2]), e[0], e[1], e[2]);
        }
    }
    {   // from 30 % opacity on a black box is darker than the white letter in it, whatever lies behind: the film from black to white, a letter at the right
        constexpr int kLetter = 16, kBands = 5, kFull = w - 2 * kLetter; constexpr uint8_t kOpacity[kBands] = { 77, 102, 128, 191, 255 };
        const Output::Look l = o.Show([](int x, int) { const uint8_t v = uint8_t(std::min(255, x * 255 / kFull)); return Rgb{ v, v, v }; }, Over(0, 0, w, h, [&](int x, int y) { return x >= w - kLetter ? Overlay{ "", 255, 255, 255, 255 } : Overlay{ "", 0, 0, 0, kOpacity[y * kBands / h] }; }, w, h));
        for (int b = 0; b < kBands; ++b) { const int y = b * h / kBands + 4; float most = 0; for (int x = 0; x < w - kLetter; ++x) most = std::max(most, l.at(x, y)[1]); const float letter = l.at(w - 2, y)[1]; ROW(most < letter, "a black box of %d %%: up to %.0f cd/m2 beside a letter of %.0f", kOpacity[b] * 100 / 255, NitsOfPq(double(most)), NitsOfPq(double(letter))); }
    }
    for (const bool full : { true, false }) {   // no picture of their own for the subtitles, for want of memory or of a way to blend them: white is paper white all the same, and the film goes down to it as long as they lie there
        g_without = full ? "" : "glBlendFuncSeparate"; Output p(w, h, w, h, -1); const auto with = [&] { return p.Show(white, Over(100, 20, 80, 20, solid({ "", 255, 255, 255, 255 }), w, h)); }; (void)p.Show(white); const Output::Look before = p.Show(white);   // both of the pictures it hands out in turn are made
        g_full = full; const Output::Look less = with(); g_full = false; const Output::Look alone = p.Show(white), again = with(); g_without = "";
        ROW(near(before.at(10, 10)[1], top) && less.lit && near(less.at(140, 30)[1], paper) && near(less.at(10, 10)[1], paper) && near(alone.at(10, 10)[1], top) && near(again.at(140, 30)[1], paper) && near(again.at(10, 10)[1], full ? top : paper),
            "%s: the film %.0f cd/m2, a white subtitle %.0f on %.0f, then the film %.0f, and once more %.0f on %.0f", full ? "no memory once" : "no way to blend", NitsOfPq(before.at(10, 10)[1]), NitsOfPq(less.at(140, 30)[1]), NitsOfPq(less.at(10, 10)[1]), NitsOfPq(alone.at(10, 10)[1]), NitsOfPq(again.at(140, 30)[1]), NitsOfPq(again.at(10, 10)[1]));
    }
    if (!g_out.empty()) {   // to look at: a dusk with its sun, and a box with bars for its letters, each with a soft shadow; without HDR and with it
        constexpr int W = 640, H = 360, bx = 120, by = 270, bw = 400, bh = 60;
        const Paint dusk = [](int x, int y) { const double sun = std::exp(-((x - 430.0) * (x - 430.0) + (y - 250.0) * (y - 250.0)) / 5000), sky = y < 300 ? 0.15 + 0.45 * y / 300 : 0.12; const auto of = [](double v) { return uint8_t(std::lround(std::clamp(v, 0.0, 1.0) * 255)); }; return Rgb{ of(sky + sun), of(sky * 0.75 + sun * 0.9), of(sky * 0.9 + sun * 0.6) }; };
        const auto box = [](int x, int y) { const auto to = [&](int gx, int gy) { const int i = std::clamp((x - 20) / 24, 0, 14); const double dx = std::max({ 24 * i + 20 + gx - x, x - (24 * i + 32 + gx), 0 }), dy = std::max({ 14 + gy - y, y - (46 + gy), 0 }); return std::sqrt(dx * dx + dy * dy); };
            const double letter = std::clamp(1.5 - to(0, 0), 0.0, 1.0), shade = std::max(0.35, 0.9 * std::clamp(1 - to(3, 3) / 6, 0.0, 1.0)), a = letter + (1 - letter) * shade; const uint8_t v = uint8_t(std::lround(255 * letter / a)); return Overlay{ "", v, v, v, uint8_t(std::lround(a * 255)) }; };
        for (const int screen : { kNever, -1 }) { Output p(W, H, W, H, screen); Keep(p.Show(dusk, Over(bx, by, bw, bh, box, W, H)), screen == kNever ? "subtitle-ordinary" : "subtitle-hdr"); }
    }
}

// the limiter, against the processor's sums of the same pictures: bright from the first, then dark, then bright again; the black beside the film doesn't count
void Limiter()
{
    Settings("SdrToHdr=On\nHdrBoost=High\nDisplayPeak=1000\n");
    constexpr int w = 256, h = 128, kLate = 3, kPictures = 60; SdrCurve k = pm::hdr::SdrCurveFor(5, 1000, 0, false);   // kLate: pictures until an average is back
    Output o(w, h, 640, 360, -1); o.at[0] = 64; o.at[1] = 52; o.at[2] = 512; o.at[3] = 256;
    pm::hdr::CurveLimiter by; std::vector<std::array<uint32_t, 4>> sums; double worst = 0, least = k.gain; int at = 0;
    for (int n = 0; n < kPictures; ++n) {
        const bool dark = n / 20 == 1; const auto level = [&](int x) { return uint8_t(dark ? 20 + x / 16 : 215 + x * 40 / 255); }; const Paint paint = [&](int x, int) { const uint8_t v = level(x); return Rgb{ v, v, uint8_t(v - 10) }; };
        double s[3] = {}; for (int x = 0; x < w; ++x) {   // sdr_curve.hlsli SdrCurveSums
            const double c[3] = { level(x) / 255.0, level(x) / 255.0, (level(x) - 10) / 255.0 }; double L[3]; for (int i = 0; i < 3; ++i) L[i] = std::pow(c[i], double(k.gamma));
            const double Y = 0.2126 * L[0] + 0.7152 * L[1] + 0.0722 * L[2], most = std::max({ L[0], L[1], L[2] }), light = most + (Y - most) * 2 / 3;
            s[0] += light > 1e-6 ? std::min(4.0, Y * std::pow(std::clamp((light - 0.30) / 0.70, 0.0, 1.0), 2.2) / light) : 0; s[1] += Y; s[2] += 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
        sums.push_back({ uint32_t(s[0] * 1024), uint32_t(s[1] * 1024), uint32_t(s[2] * 1024), uint32_t(w) });
        if (n >= kLate) by.Take(sums[size_t(n - kLate)].data(), double(VLC_TS_0 + (n - kLate) * kFrame) / CLOCK_FREQ, 0, k);
        const Output::Look l = o.Show(paint);
        SdrCurve now = k; now.gain = by.Gain(k);             // what the picture shows of it: a gain by its brightest column
        const auto bright = [&](float gain) { SdrCurve c = k; c.gain = gain; double e[3]; Figures(paint(w - 1, 0), c, false, e); return e[1]; };
        const double got = l.at(64 + 511, 180)[1]; double lo = 0, hi = k.gain; for (int i = 0; i < 40; ++i) { const double m = (lo + hi) / 2; (bright(float(m)) < got ? lo : hi) = m; }
        if (!dark) { if (const double d = std::fabs(lo - double(now.gain)); d > worst) { worst = d; at = n; } least = std::min(least, lo); }
        if (n == 0) ROW(std::fabs(lo - k.gain) < 0.02, "the first picture: extra light %.3f, not the curve's own %.3f", lo, double(k.gain));
    }
    std::printf("the limiter: extra light down to %.3f of %.3f, at most %.4f beside the processor's (picture %d)\n", least, double(k.gain), worst, at);
    ROW(worst <= kMostGain && least < k.gain - 0.5, "the limiter's gain is %.4f beside the processor's at picture %d; it went down to %.3f of %.3f", worst, at, least, double(k.gain));
    const Output::Look one = o.Show([](int, int) { return Rgb{ 200, 200, 200 }; }), two = o.Show([](int, int) { return Rgb{ 200, 200, 200 }; }, nullptr, true); (void)one;
    ROW(two.lit, "the same picture again: %d", two.lit);
}

// the film as an output draws it that never heard of HDR. Equal to the last bit, unless this OpenGL does not repeat itself: Apple's software renderer gave rows of one run now this, now that (12-29).
// Then other outputs that never heard of HDR say how far it strays, and that is the limit, never more than a code of the window's 8 bits. It is the OpenGL's own property and it shows by chance: what
// one picture of the run showed holds for all of its kind (8 bits, HDR), and nobody asks further than the difference in hand (12-30: twelve repeats of one picture showed nothing twice in a run of 21).
// It may also have two ways for one picture, further apart than a code (1.74 in HDR at an edge that is enlarged, 01-01): the picture is held to the nearest of those such outputs drew, by the same limit
struct AsEver {
    std::function<Output::Look()> draw; Output::Look first = draw(); static inline float s_strays[2] = {};
    static float Apart(const Output::Look &a, const Output::Look &b, size_t *where = nullptr)
    {
        if (a.px.size() != b.px.size()) return 1;
        float most = 0; for (size_t i = 0; i < a.px.size(); ++i) if (const float d = std::fabs(a.px[i] - b.px[i]); d > most) { most = d; if (where) *where = i; }
        return most;
    }
    bool operator()(const Output::Look &l)
    {
        size_t at = 0; float d = Apart(l, first, &at); if (d == 0) return true;
        constexpr float kCode = 1 / 255.0f, kRounding = 1e-6f; constexpr int kRepeats = 60; float &strays = s_strays[first.lit];
        const auto near = [&] { return d <= std::min(strays, kCode) + kRounding; };
        for (int i = 0; i < kRepeats && !near(); ++i) { const Output::Look again = draw(); strays = std::max(strays, Apart(again, first)); if (size_t n = 0; Apart(l, again, &n) < d) d = Apart(l, again, &at); }
        const int n = int(at / 3);
        std::printf("  not to the last bit as ever: at most %.2f codes of 8 bits, at %d,%d of %dx%d from the lower left, colour %d; this OpenGL strays from itself by %.2f\n", double(d / kCode), n % l.w, n / l.w, l.w, l.h, int(at % 3), double(strays / kCode));
        return near();
    }
};

// who gets it
void Who()
{
    constexpr int w = 160, h = 90, W = 640, H = 360; const Paint film = [](int x, int y) { return Rgb{ uint8_t(x * 255 / 159), uint8_t(y * 255 / 89), uint8_t((x / 8 + y / 8) % 2 * 200) }; };
    const auto hdr10 = [](video_format_t &f) { f.transfer = TRANSFER_FUNC_SMPTE_ST2084; f.primaries = COLOR_PRIMARIES_BT2020; };
    Settings(""); AsEver ordinary{ [&] { return Output(w, h, W, H, kNever).Show(film); } }, plain{ [&] { return Output(w, h, W, H, kNever, hdr10).Show(film); } };
    const struct { const char *name, *settings; int screen; bool hdr, lit; int told; } rows_[] = {
        { "nothing stored, a screen nobody can judge", "", -1, false, false, PM_STATUS_HDR_OFF }, { "Auto, a screen nobody can judge", "SdrToHdr=Auto\n", -1, false, false, PM_STATUS_HDR_OFF },
        { "Off", "SdrToHdr=Off\n", -1, false, false, PM_STATUS_HDR_OFF }, { "On", kOn, -1, false, true, PM_STATUS_HDR_ON }, { "On, an HDR film", kOn, -1, true, false, PM_STATUS_HDR_OFF },
        { "On, a screen without HDR", kOn, 0, false, false, PM_STATUS_HDR_NO_SCREEN }, { "Auto, a screen without HDR", "SdrToHdr=Auto\n", 0, false, false, PM_STATUS_HDR_OFF },
        { "On, but PushMPC is off", "SdrToHdr=On\nEnable=0\n", -1, false, false, PM_STATUS_HDR_OFF }, { "On, an output that never asks", kOn, kNever, false, false, PM_STATUS_HDR_OFF },
        { "On, nobody looked at the screen yet", kOn, PM_SCREEN_NOT_YET, false, false, PM_STATUS_HDR_OFF }, { "On, the output has no float picture", kOn, PM_SCREEN_NO_WAY, false, false, PM_STATUS_HDR_FAILED },
        { "Auto, the output has no float picture", "", PM_SCREEN_NO_WAY, false, false, PM_STATUS_HDR_OFF } };
    for (const auto &r : rows_) {
        Settings(r.settings); Output o(w, h, W, H, r.screen, r.hdr ? std::function<void(video_format_t &)>(hdr10) : nullptr); const Output::Look l = o.Show(film);
        const bool same = std::strstr(r.settings, "Enable") || l.lit || (r.hdr ? plain : ordinary)(l);   // PushMPC off: VLC's own enlarging, another picture
        ROW(l.lit == r.lit && (r.lit || same) && o.Told() == r.told, "%s: in HDR %d, told %d (not %d), the film as ever %d", r.name, l.lit, o.Told(), r.told, same);
        if (r.lit) Keep(l, "film");
    }
    {   // Auto leaves a film alone today, on a screen that names more than white too; the screen is looked at all the same, so that the one word in PM_GlUserScreen is all that Auto waits for
        const auto on = [&](const char *set, int screen, bool &wants) { Settings(set); Output o(w, h, W, H, screen); const bool lit = o.Show(film).lit; wants = o.Tell(); return lit; }; bool a, b, c, d;
        const bool today = on("", PM_GlUserScreen(2.0), a), later = on("SdrToHdr=Auto\n", PM_SCREEN_HDR, b), off = on("SdrToHdr=Off\n", PM_SCREEN_HDR, c), plain = on("", PM_GlUserScreen(1.0), d);
        ROW(!today && a && later && b && !off && !c && !plain && d, "Auto: today %d (looks %d), once the screen is judged %d (%d), Off %d (%d), a screen without HDR %d (%d)", today, a, later, b, off, c, plain, d);
    }
    {   // whether the first picture waits for a look at the screen: only where a screen with HDR would show the film in it
        const auto waits = [&](const char *set) { Settings(set); Output o(w, h, W, H, -1); return PM_GlHdrAtOnce(o.Hdr()); }; const bool on = waits(kOn), aut = waits("SdrToHdr=Auto\n"), off = waits("SdrToHdr=Off\n"), all = waits("SdrToHdr=On\nEnable=0\n");
        ROW(on && !aut && !off && !all, "the first picture waits: On %d, Auto %d, Off %d, PushMPC off %d", on, aut, off, all);
    }
    {   // switched while it plays, and another screen
        Settings(""); Output o(w, h, W, H, -1); const bool a = ordinary(o.Show(film)); Settings(kOn); const bool b = o.Later(film).lit; o.screen = 0; const Output::Look c = o.Show(film); const int told = o.Told();
        o.screen = -1; const bool d = o.Show(film).lit; Settings("SdrToHdr=Off\n"); const Output::Look e = o.Later(film); const bool there = !c.lit && ordinary(c), end = !e.lit && ordinary(e);
        ROW(a && b && there && told == PM_STATUS_HDR_NO_SCREEN && d && end && o.Told() == PM_STATUS_HDR_OFF, "in the film: off %d, on %d, a screen without HDR %d told %d, back %d, off again %d", a, b, there, told, d, end);
    }
    {   // a window larger than any picture of this OpenGL: once refused, the film goes on as ever and the app hears it
        GLint most = 0; Gl<void (*)(GLenum, GLint *)>("glGetIntegerv")(GL_MAX_TEXTURE_SIZE, &most); Settings(kOn); Output o(w, h, W, H, -1); const bool a = o.Show(film).lit;
        o.W = 2 * most; o.H = 4; const bool b = o.Show(film).lit; o.W = W; o.H = H; const Output::Look c = o.Show(film); const bool ever = !c.lit && ordinary(c); while (Gl<GLenum (*)()>("glGetError")()) {}
        ROW(a && !b && ever && o.Told() == PM_STATUS_HDR_FAILED, "a window of %d: in HDR %d, refused %d, then the film as ever %d, told %d", 2 * most, a, !b, ever, o.Told());
    }
    {   // HDR ends in the film: its last picture stands while the first ordinary one is shown, for the screen may still have it; then the memory is given back
        const auto stands = Gl<GLboolean (*)(GLuint)>("glIsTexture"); Settings(kOn); Output o(w, h, W, H, -1); (void)o.Show(film); const GLuint last = PM_GlHdrPicture(o.Hdr()); o.screen = PM_SCREEN_SDR;
        const bool lit = o.Show(film).lit, first = stands(last); (void)o.Show(film); const bool second = stands(last);
        ROW(last && !lit && first && !second, "after HDR: the picture %u stands beside the first ordinary one %d, and beside the second %d", last, first, second);
    }
    {   // another window, another boost
        Settings(kOn); Output o(w, h, W, H, -1); (void)o.Show(film); o.W = 480; o.H = 270; o.at[2] = 480; o.at[3] = 270; const Output::Look l = o.Show(film);
        const Paint white = [](int, int) { return Rgb{ 255, 255, 255 }; }; const double before = NitsOfPq(o.Show(white).at(200, 100)[1]);   // before the setting changes: a slow OpenGL is past the two seconds by then
        Settings("SdrToHdr=On\nHdrBoost=Off\nHdrLimit=0\nDisplayPeak=1000\n"); const double after = NitsOfPq(o.Later(white).at(200, 100)[1]);
        ROW(l.lit && l.px.size() == size_t(480 * 270 * 3) && std::fabs(before - 1000) < 10 && std::fabs(after - 203) < 2, "a window of another size %d, white %.0f and with another boost %.0f cd/m2", l.lit, before, after);
    }
}

// Colour vision assist: every colour of the film is the truth's (seen_apart.h) of the picture without it, a grey keeps its codes, and what lies beside and over the film is as ever
using pm::vision::Kind;
std::string Eyes(Kind k, unsigned percent = 100) { static const char *const kWords[] = { "Off", "RedWeak", "GreenWeak", "BlueWeak" }; return pm::Printed("ColourVision=%s\nColourVisionStrength=%u\n", kWords[int(k)], percent); }
void Vision()
{
    constexpr int kSide = 17, w = kSide * kSide, h = kSide + 1; constexpr double kMoved = 20;   // codes that some colour moves at least
    const Paint lattice = [](int x, int y) { const auto step = [](int i) { return uint8_t(std::lround(i * 255.0 / (kSide - 1))); }; const uint8_t v = uint8_t(std::min(x, 255)); return y == kSide ? Rgb{ v, v, v } : Rgb{ step(x % kSide), step(x / kSide), step(y) }; };
    const auto judge = [&](const Output::Look &l, const Output::Look &off, double codes, pm::Light how, const pm::vision::Wish &by, const std::function<pm::test::Rgb(int, int)> &from, const std::string &name) {
        double worst = 0, moved = 0; int greys = 0; Rgb where{};
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            const pm::test::Rgb v = from(x, y), want = pm::test::SeenApart(v, by, how);
            for (int i = 0; i < 3; ++i) {
                if (const double d = pm::test::CodesOff(double(l.at(x, y)[i]), want[size_t(i)], v, how) * codes; !(d <= worst)) { worst = d; where = lattice(x, y); }
                moved = std::max(moved, std::fabs(double(l.at(x, y)[i] - off.at(x, y)[i])) * codes); if (const Rgb c = lattice(x, y); c.r == c.g && c.g == c.b) greys += l.at(x, y)[i] != off.at(x, y)[i];
            }
        }
        std::printf("the assist, %s: %d colours, at most %.3f codes of %.0f off (at %d %d %d), moved up to %.0f\n", name.c_str(), w * h, worst, codes, where.r, where.g, where.b, moved);
        ROW(worst <= 1 && moved > kMoved && !greys, "the assist, %s: %.3f codes of %.0f off, moved %.0f, %d greys are others", name.c_str(), worst, codes, moved, greys);
    };
    const auto plain = [&](int x, int y) { const Rgb c = lattice(x, y); return pm::test::Rgb{ c.r / 255.0, c.g / 255.0, c.b / 255.0 }; };
    const struct { const char *name; pm::Light how; std::function<void(video_format_t &)> as; } films[] = {
        { "an ordinary film", pm::Light::Sdr, {} }, { "an HDR10 film", pm::Light::Pq, [](video_format_t &f) { f.transfer = TRANSFER_FUNC_SMPTE_ST2084; f.primaries = COLOR_PRIMARIES_BT2020; } },
        { "an HLG film", pm::Light::Hlg, [](video_format_t &f) { f.transfer = TRANSFER_FUNC_HLG; f.primaries = COLOR_PRIMARIES_BT2020; } } };
    for (const auto &f : films) {
        Settings(""); const Output::Look off = Output(w, h, w, h, kNever, f.as).Show(lattice);
        for (const pm::vision::Wish by : { pm::vision::Wish{ Kind::Red, 100 }, { Kind::Green, 100 }, { Kind::Blue, 100 }, { Kind::Green, 50 } }) {
            Settings(Eyes(by.kind, by.percent)); Output o(w, h, w, h, kNever, f.as); const Output::Look l = o.Show(lattice);
            judge(l, off, 255, f.how, by, plain, pm::Printed("%s, kind %d at %u %%", f.name, int(by.kind), by.percent)); ROW(!o.Told(PM_STATUS_VISION) && o.passes == 1, "%s: told %d, drawn %d times, not 1", f.name, o.Told(PM_STATUS_VISION), o.passes);
        }
    }
    {   // the curve's picture, in HDR
        Settings(kOn); const Output::Look off = Output(w, h, w, h, -1).Show(lattice); const SdrCurve k = On();
        for (const Kind by : { Kind::Red, Kind::Green, Kind::Blue }) {
            Settings(kOn + Eyes(by)); Output o(w, h, w, h, -1); const Output::Look l = o.Show(lattice);
            judge(l, off, kCode, pm::Light::Pq, { by, 100 }, [&](int x, int y) { pm::test::Rgb e; Figures(lattice(x, y), k, false, e.data()); return e; }, pm::Printed("shown in HDR, kind %d", int(by))); ROW(l.lit && !o.Told(PM_STATUS_VISION) && o.passes == 1, "in HDR %d, told %d, drawn %d times, not 1", l.lit, o.Told(PM_STATUS_VISION), o.passes);
        }
    }
    {   // the greys of a film as it is stored, in their place beside black and in one that reaches over the window too: the truth, in a window as fine as the picture the pass reads. In one of 8 bits those of 8 bits keep their code,
        // but for one that lies next to its rounding: Apple's software renderer has the same of them a code beside it each time (01-02). VLC's own greys of 10 bits are none: it scales them as 8
        constexpr double kGreys = 0.1;   // codes of 255; that renderer: 0.013 at 10 bits
        const auto ramp = [](int chroma, int bits, int W, int H, std::array<int, 4> at) {
            Output o(at[2], at[3], W, H, kNever, [&](video_format_t &f) { video_format_Setup(&f, vlc_fourcc_t(chroma), at[2], at[3], at[2], at[3], 1, 1); f.space = COLOR_SPACE_BT709; }); o.names = true;
            picture_t *const p = picture_NewFromFormat(&o.fmt); const int least = 16 << (bits - 8), steps = (219 << (bits - 8)) + 1;
            for (int i = 0; i < p->i_planes; ++i) for (int y = 0; y < p->p[i].i_visible_lines; ++y) for (int x = 0; x < p->p[i].i_visible_pitch / (bits > 8 ? 2 : 1); ++x) {
                const int v = i ? 128 << (bits - 8) : least + (x + y * at[2]) % steps; uint8_t *const row = p->p[i].p_pixels + y * p->p[i].i_pitch; if (bits > 8) reinterpret_cast<uint16_t *>(row)[x] = uint16_t(v); else row[x] = uint8_t(v); }
            (void)o.Put(picture_Hold(p)); std::copy(at.begin(), at.end(), o.at); return o.Put(p); };   // over the whole window before: what stays of that beside the film shows
        const struct { const char *name; int chroma, bits; std::array<int, 4> at; } rows_[] = { { "8 bits", VLC_CODEC_I420, 8, { 0, 0, 640, 360 } }, { "8 bits, beside black", VLC_CODEC_I420, 8, { 100, 20, 320, 180 } }, { "8 bits, over the window's edge", VLC_CODEC_I420, 8, { -100, -50, 800, 460 } }, { "10 bits", VLC_CODEC_I420_10L, 10, { 0, 0, 640, 360 } } };
        for (const auto &r : rows_) {
            const auto both = [&] { Settings(Eyes(Kind::Green)); const Output::Look on = ramp(r.chroma, r.bits, 640, 360, r.at); Settings(""); return std::pair(on, ramp(r.chroma, r.bits, 640, 360, r.at)); };
            const auto shown = both(); const auto fine = [&] { const Fine window(640, 360); return both(); }(); int others = 0, wrong = 0; float most = 0; double worst = 0, moved = 0; size_t where = 0;
            if (r.at[0] || r.at[1]) {   // told, not judged: VLC alone, in a window that ends where the film does
                Settings(""); const int wide = r.at[0] + r.at[2], high = r.at[1] + r.at[3]; const Fine own(wide, high); const Output::Look other = ramp(r.chroma, r.bits, wide, high, r.at);
                for (int y = std::max(r.at[1], 0); y < std::min(r.at[1] + r.at[3], 360); ++y) for (int x = std::max(r.at[0], 0); x < std::min(r.at[0] + r.at[2], 640); ++x) for (int c = 0; c < 3; ++c)
                    moved = std::max(moved, std::fabs(double(fine.second.px[size_t((y * 640 + x) * 3 + c)]) - other.px[size_t((y * wide + x) * 3 + c)]) * 255);
            }
            for (size_t i = 0; i < fine.first.px.size(); ++i) {
                const float *const was = &fine.second.px[i / 3 * 3]; const double want = pm::test::SeenApart({ was[0], was[1], was[2] }, { Kind::Green, 100 }, pm::Light::Sdr)[i % 3] * 255; if (const double d = std::fabs(fine.first.px[i] * 255.0 - want); d > worst) { worst = d; where = i / 3; }
                const double by = std::fabs(double(shown.first.px[i] - shown.second.px[i])) * 255; others += by > 0; wrong += by > 0 && (by > 1.01 || std::fabs(want - std::floor(want) - 0.5) > kGreys); most = std::max(most, shown.second.px[i]);
            }
            std::printf("the assist, a film of greys, %s: at most %.3f codes off the truth, at %d,%d from the lower left; VLC alone, in a window that ends with the film: %.3f off itself; in a window of 8 bits %d values are others\n", r.name, worst, int(where % 640), int(where / 640), moved, others);
            ROW(fine.first.film == fine.second.film && shown.first.film == shown.second.film && fine.first.film == r.at, "a film of greys, %s: VLC draws it at %d,%d %dx%d with the assist, at %d,%d %dx%d without", r.name, fine.first.film[0], fine.first.film[1], fine.first.film[2], fine.first.film[3], fine.second.film[0], fine.second.film[1], fine.second.film[2], fine.second.film[3]);
            ROW(worst <= kGreys && (r.bits > 8 || (!wrong && most == 1)), "a film of greys, %s: %.3f codes off the truth, allowed %.1f; in a window of 8 bits %d values are others, %d of them not next to its rounding; the brightest is %.3f", r.name, worst, kGreys, others, wrong, double(most));
        }
    }
    {   // a window that grows and is drawn anew at once: the film to its new end, as in a window that was so large from the start
        const auto grown = [&](int W, int H) { Settings(Eyes(Kind::Green) + "Sharper=Off\n"); Output o(w, h, W, H, kNever); o.names = true; (void)o.Show(lattice); o.W = 640; o.H = 360; o.at[2] = 640; o.at[3] = 360; return o.Show(lattice).px; };
        ROW(grown(320, 180) == grown(640, 360), "the film ends where the window ended before");
    }
    constexpr int W = 640, H = 360; const Paint fields = [](int x, int) { static const Rgb of[] = { { 200, 60, 30 }, { 60, 140, 40 }, { 30, 60, 210 }, { 128, 128, 128 } }; return of[x * 4 / 160]; };   // a film of 160x90
    const auto near = [&](const Output::Look &l, const Output::Look &off, const pm::vision::Wish &by, pm::Light how) { double worst = 0; for (int i = 0; i < 4; ++i) { const float *const was = off.at(80 + 160 * i, 300), *const is = l.at(80 + 160 * i, 300); const pm::test::Rgb want = pm::test::SeenApart({ was[0], was[1], was[2] }, by, how); for (size_t c = 0; c < 3; ++c) worst = std::max(worst, std::fabs(double(is[c]) - want[c]) * 255); } return worst; };
    for (const bool lit : { false, true }) {   // chosen, changed and given up while the film plays, enlarged by us; what lies over it; and in a pause
        const pm::Light how = lit ? pm::Light::Pq : pm::Light::Sdr; const std::string base = std::string(lit ? kOn : "") + "Sharper=1\n"; const char *const name = lit ? "in HDR" : "ordinary"; const int screen = lit ? -1 : kNever;
        const auto letter = [] { return Over(30, 10, 80, 20, [](int x, int) { return x < 40 ? Overlay{ "", 200, 30, 30, 255 } : Overlay{ "", 30, 200, 30, 255 }; }, 160, 90); };
        Settings(base); AsEver never{ [&] { return Output(160, 90, W, H, screen).Show(fields); } }; Output o(160, 90, W, H, screen); const bool before = never(o.Show(fields)); const int drawn = o.passes; const Output::Look over = o.Show(fields, letter()); std::string said; double worst = 0;
        for (const pm::vision::Wish by : { pm::vision::Wish{ Kind::Green, 100 }, { Kind::Green, 50 }, { Kind::Blue, 50 } }) { Settings(base + Eyes(by.kind, by.percent)); const double off = near(o.Later(fields), never.first, by, how); worst = std::max(worst, off); said += pm::Printed(" %.2f (drawn %d)", off, o.passes); }
        const int with = o.passes; const Output::Look laid = o.Show(fields, letter()); int others = 0; for (int y = 60; y < 100; ++y) for (int x = 140; x < 420; ++x) others += !std::equal(laid.at(x, y), laid.at(x, y) + 3, over.at(x, y)); const double beside = near(laid, never.first, { Kind::Blue, 50 }, how);
        (void)o.Show(fields, nullptr, true); (void)o.Show(fields, nullptr, true); Settings(base + Eyes(Kind::Red)); std::this_thread::sleep_for(std::chrono::milliseconds(2100)); const double paused = near(o.Show(fields, nullptr, true), never.first, { Kind::Red, 100 }, how), still = near(o.Show(fields, nullptr, true), never.first, { Kind::Red, 100 }, how);
        Settings(base); (void)o.Later(fields); const bool after = never(o.Show(fields)); const int last = o.passes;
        std::printf("the assist while a film plays, %s:%s codes of 255 off; in a pause %.2f, %.2f\n", name, said.c_str(), paused, still);
        ROW(before && worst <= 1 && with == drawn + !lit, "%s: as ever before %d, then%s codes off, drawn %d times without it", name, before, said.c_str(), drawn); ROW(!others && beside <= 1, "%s: %d points of what lies over the film are others, the film beside it %.2f off", name, others, beside);
        ROW(paused <= 1 && still <= 1, "%s: another kind in a pause: %.2f and %.2f off", name, paused, still); ROW(after && last == drawn, "%s: off again: as ever %d, drawn %d times, not %d", name, after, last, drawn);
    }
    {   // half open over the film: blended with the film as the assist has it
        Settings(Eyes(Kind::Green) + "Sharper=Off\n"); Output o(160, 90, W, H, kNever); const Output::Look film = o.Show(fields), l = o.Show(fields, Over(0, 0, 160, 90, [](int, int) { return Overlay{ "", 20, 90, 255, 100 }; }, 160, 90)); double worst = 0; const double by[3] = { 20, 90, 255 }, part = 100 / 255.0;
        for (int i = 0; i < 4; ++i) for (int c = 0; c < 3; ++c) worst = std::max(worst, std::fabs(l.at(80 + 160 * i, 180)[c] * 255 - (part * by[c] + (1 - part) * film.at(80 + 160 * i, 180)[c] * 255))); ROW(worst <= 1, "half open over the film: %.2f codes off", worst);
    }
    {   // off, and PushMPC off as a whole: nothing more is made
        const auto makes = [&](const std::string &set) { Settings(set); g_programs = 0; Output o(w, h, w, h, kNever); const Output::Look l = o.Show(lattice); return std::tuple(g_programs, o.passes, l.px); }; const auto none = makes(""), off = makes(Eyes(Kind::Off, 50)), all = makes("Enable=0\n" + Eyes(Kind::Red)), on = makes(Eyes(Kind::Red));
        ROW(none == off && none == all && std::get<0>(on) == std::get<0>(none) + 1, "programs made: nothing stored %d, off %d, PushMPC off %d, on %d; drawn %d, %d, %d, %d times", std::get<0>(none), std::get<0>(off), std::get<0>(all), std::get<0>(on), std::get<1>(none), std::get<1>(off), std::get<1>(all), std::get<1>(on));
    }
    {   // no memory for its picture, and an OpenGL without framebuffers: the film as ever, and the app hears it as long as it is so
        Settings(""); AsEver ordinary{ [&] { return Output(w, h, w, h, kNever).Show(lattice); } }; Settings(Eyes(Kind::Green)); Output o(w, h, w, h, kNever); g_full = true; const bool less = ordinary(o.Show(lattice)); const int told = o.Told(PM_STATUS_VISION); g_full = false; const bool again = !(AsEver::Apart(o.Show(lattice), ordinary.first) < 0.05f); const int then = o.Told(PM_STATUS_VISION); while (Gl<GLenum (*)()>("glGetError")()) {}
        ROW(less && told == 1 && again && !then, "no memory once: as ever %d, told %d; then the assist %d, told %d", less, told, again, then);
        g_without = "glGenFramebuffers"; { Output p(w, h, w, h, kNever); const bool ever = ordinary(p.Show(lattice)); ROW(ever && p.Told(PM_STATUS_VISION) == 1, "no framebuffers: as ever %d, told %d", ever, p.Told(PM_STATUS_VISION)); Settings(""); (void)p.Later(lattice); ROW(!p.Told(PM_STATUS_VISION), "switched off: still told"); } g_without = "";
    }
}

// the enlarging gives way: to a window whose size changes, and to a film whose pictures come faster than it is (on Auto). every: the film's time for a picture
void Gives()
{
    constexpr int w = 160, h = 90, W = 640, H = 360; const Paint film = [](int x, int y) { return Rgb{ uint8_t(x * 255 / 159), uint8_t(y * 255 / 89), uint8_t((x / 8 + y / 8) % 2 * 200) }; };
    const auto rate = [](unsigned per) { return [per](video_format_t &f) { f.i_frame_rate = per; f.i_frame_rate_base = 1; }; };
    const auto pause = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    Settings("Sharper=Off\n"); std::vector<float> vlc; { Output o(w, h, W, H, kNever); vlc = o.Show(film).px; } std::vector<float> vlcSmall; { Output o(w, h, 480, 270, kNever); vlcSmall = o.Show(film).px; }
    {   // a size that has just come: VLC enlarges until it has stood still. By the clock: a picture alone took 300 ms on GitHub's Mac, and one begun after the size has stood still is enlarged by right
        Settings(""); Output o(w, h, W, H, kNever); const bool first = o.Show(film).px != vlc; o.W = 480; o.H = 270; o.at[2] = 480; o.at[3] = 270;
        const mtime_t from = mdate(); const bool moves = o.Show(film).px == vlcSmall; pause(100); const mtime_t since = mdate() - from; const bool still = o.Show(film).px == vlcSmall; pause(200); const bool then = o.Show(film).px != vlcSmall;
        const bool judged = since < PM_GL_STILL; if (!judged) std::printf("a new size: its second picture began after %d ms, so it is not judged\n", int(since / 1000));
        ROW(first && moves && (still || !judged) && then, "a new size: enlarged before %d, left to VLC at once %d and after %d ms %d, enlarged after 0.3 s %d", first, moves, int(since / 1000), still, then);
    }
    {   // a film in HDR keeps its size while the window changes its own: no enlarging then either
        Settings(std::string(kOn) + "Sharper=1\n"); Output o(w, h, W, H, -1); int n[3], i = 0; for (const bool moves : { false, true, false }) { PM_GlPaceMoves(vout_display_opengl_PushPace(o.vgl), moves); (void)o.Show(film); n[i++] = o.passes; }
        ROW(n[0] == 3 && n[1] == 1 && n[2] == 3, "in HDR our steps drew %d times, %d while the window's size changed, then %d, not 3 1 3", n[0], n[1], n[2]);
    }
    {   // a hiccup: the first pictures timed take 60 ms of the film's 40, those a few seconds later 10 (or 60 again). The times are made up here, no drawing is waited for
        const auto runs = [](mtime_t then) {
            video_format_t f; video_format_Init(&f, VLC_CODEC_RGBA); f.i_frame_rate = 25; f.i_frame_rate_base = 1; pm_glpace *const p = PM_GlPace(VLC_OBJECT(g_vlc), &f, "PushMPC FSR, made up");
            constexpr mtime_t kFilm = 40000, kSlow = 60000; int timed = 0, n = 0; bool on = true;
            for (mtime_t at = CLOCK_FREQ; on && n < 1000; at += kFilm, ++n) { PM_GlPaceFilm(p, at, false); on = PM_GlPaceRuns(p, 640, 360); if (!on) break; const bool t = PM_GlPaceTimes(p); timed += t; PM_GlPaceDrew(p, at, !t ? 0 : timed <= 4 ? kSlow : then); }
            PM_GlPaceEnd(p); return std::tuple(on, timed, n);
        };
        const auto [stays, timedA, nA] = runs(10000); const auto [on, timedB, nB] = runs(60000);
        ROW(stays && !on && timedA == 8 && timedB == 8, "slow once and quick later: it runs %d after %d pictures, %d timed; slow twice: it runs %d after %d, %d timed", stays, nA, timedA, on, nB, timedB);
    }
    for (const char *const set : { "Sharper=Off\n", "Sharper=1\n", "SdrToHdr=On\nSharper=Off\n" }) {   // told, not judged: what a new size costs beside the same one again, drawn to the end. Apple's processor is asked: Mesa's builds nothing anew but the first time
        Settings(set); Output o(w, h, W, H, -1); const auto finish = Gl<void (*)()>("glFinish"); std::string said;
        for (const int wide : { 640, 672, 704, 672 }) {
            o.W = o.at[2] = wide; o.H = o.at[3] = wide * 9 / 16; (void)PM_GlHdrScreen(o.Hdr(), -1, unsigned(o.W), unsigned(o.H));
            for (int i = 0; i < 4; ++i) { finish(); const mtime_t t = mdate(); (void)o.Show(film); finish(); said += (i ? " " : "; " + std::to_string(wide) + ": ") + std::to_string((mdate() - t) / 1000); if (!i) pause(300); }
        }
        std::printf("a new size, ms a picture, %.*s%s\n", int(std::strcspn(set, "\n")), set, said.c_str());
    }
    // a film of 1000 pictures a second and one of 2, until the rule has had what it goes by, however long a picture takes here: four pictures to time one, twelve it does not judge, twice 3 s, and four
    // more that have to agree. Each of the two times ends with a picture that began in it, the rest is to spare. The clock alone ends only what hangs
    constexpr int kFirst = 4 + 12, kLast = 4 + 2 + 4; constexpr mtime_t kBetween = 2 * 3 * CLOCK_FREQ, kHangs = 180 * CLOCK_FREQ;
    const struct { const char *name, *set; unsigned per; bool stays; } rows_[] = { { "Auto, too slow", "", 1000, false }, { "by hand, too slow", "Sharper=1\n", 1000, true }, { "Auto, a film of 2 a second", "", 2, true } };
    for (const auto &r : rows_) {
        Settings(r.set); Output o(w, h, W, H, kNever, rate(r.per)); const mtime_t from = mdate(); mtime_t first = 0; bool enlarged = true; int n = 0, last = 0;
        while (last < kLast && mdate() - from < kHangs && (n < 3 || enlarged || r.stays)) {
            o.date = mdate(); enlarged = o.Show(film).px != vlc; pause(r.per == 2 ? 100 : 1);
            if (++n == kFirst) first = mdate();
            last += first && mdate() - first >= kBetween;
        }
        ROW(enlarged == r.stays && (!r.stays || last == kLast), "%s: enlarged %d after %d pictures, %d of the last %d", r.name, enlarged, n, last, kLast);
        if (!r.stays) { o.W = 480; o.H = 270; o.at[2] = 480; o.at[3] = 270; (void)o.Show(film); pause(300); ROW(o.Show(film).px != vlcSmall, "%s: another size is not tried", r.name); }
    }
}

// the same picture again, as VLC draws it every 80 ms in a pause: what was made of it is shown, and nothing else ever is. Two of our steps enlarge, one shows what was kept, one is HDR's curve
void Paused()
{
    constexpr int w = 160, h = 90, W = 640, H = 360; const Paint film = [](int x, int y) { return Rgb{ uint8_t(x * 255 / 159), uint8_t(y * 255 / 89), uint8_t((x / 8 + y / 8) % 2 * 200) }; };
    const Paint other = [&](int x, int y) { Rgb c = film(x, y); if (x == 159 && y == 89) c.b ^= 1; return c; };   // a single bit of the last point
    const auto letter = [] { return Over(40, 20, 60, 30, [](int, int) { return Overlay{ "", 255, 255, 255, 160 }; }, 160, 90); };
    const auto still = [](Output &o, const Paint &p, subpicture_t *over = nullptr) { return o.Show(p, over, true); };
    const auto fresh = [&](const Paint &p, bool over, const std::function<void(Output &)> &as = {}) { return AsEver{ [=] { Output o(w, h, W, H, -1); if (as) as(o); return o.Show(p, over ? letter() : nullptr); } }; };
    const auto twice = [&](Output &o, const Paint &p) { (void)still(o, p); (void)still(o, p); };   // known from the second time on, and kept
    const char *const by = "Sharper=1\nSdrToHdr=Off\n"; Settings(by);
    {
        Output o(w, h, W, H, -1); AsEver ever = fresh(film, false); int n[4]; bool same = true; for (int &k : n) { same = ever(still(o, film)) && same; k = o.passes; }
        ROW(same && n[0] == 2 && n[1] == 3 && n[2] == 1 && n[3] == 1, "a pause: our steps drew %d %d %d %d times, not 2 3 1 1; the picture as ever %d", n[0], n[1], n[2], n[3], same);
        const Output::Look a = still(o, other); const int one = o.passes; ROW(fresh(other, false)(a) && one == 3, "the same date, one bit of a point another: drawn %d times, not 3", one);
        AsEver lettered = fresh(film, true); (void)still(o, film); const bool over = lettered(still(o, film, letter())); const int with = o.passes; const bool bare = ever(still(o, film)); ROW(over && with == 1 && bare, "a subtitle in a pause: as ever %d, drawn %d times, gone again %d", over, with, bare);
    }
    {   // nothing is read from the window, for a part that another one covers is not its own: here it cannot be read at all while the picture is made that is kept
        const auto of = Gl<void (*)(GLenum)>("glReadBuffer"); GLint was = 0; Gl<void (*)(GLenum, GLint *)>("glGetIntegerv")(GL_READ_BUFFER, &was);
        Output o(w, h, W, H, -1); (void)still(o, film); of(GL_NONE); (void)still(o, film); of(GLenum(was)); while (Gl<GLenum (*)()>("glGetError")()) {}
        const bool same = fresh(film, false)(still(o, film)); const int n = o.passes; ROW(same && n == 1, "a window that cannot be read: the kept picture as ever %d, drawn %d times, not 1", same, n);
    }
    {   // the same pixels elsewhere, at another size, another part of them, in other colours, with another setting: made anew each time
        const auto anew = [&](const char *name, const std::function<void(Output &)> &change, bool compare = true) {
            Settings(by); Output o(w, h, W, H, -1); twice(o, film); (void)still(o, film); const int before = o.passes; change(o); std::this_thread::sleep_for(std::chrono::milliseconds(300));
            const Output::Look l = still(o, film); const int n = o.passes; const bool same = !compare || fresh(film, false, change)(l); ROW(before == 1 && n == 3 && same, "%s: kept before %d, drawn %d times, not 3; as ever %d", name, before == 1, n, same); };
        static video_format_t part;
        anew("another place", [](Output &o) { o.at[0] = 100; });
        anew("another part", [](Output &o) { video_format_Copy(&part, &o.fmt); part.i_x_offset = 20; o.cut = &part; });
        anew("other colours", [](Output &o) { o.fmt.space = COLOR_SPACE_BT2020; });
        anew("another setting", [](Output &) { Settings("Sharper=3\nSdrToHdr=Off\n"); std::this_thread::sleep_for(std::chrono::milliseconds(2100)); }, false);
        Settings(by); Output o(w, h, W, H, -1); twice(o, film); o.at[2] = 480; o.at[3] = 270; (void)still(o, film); const int moves = o.passes; std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const Output::Look l = still(o, film); const int n = o.passes; const bool same = fresh(film, false, [](Output &s) { s.at[2] = 480; s.at[3] = 270; })(l); (void)still(o, film); const int then = o.passes;
        ROW(moves == 0 && n == 3 && same && then == 1, "another size: while it is new %d of our steps, then %d, then %d, not 0 3 1; as ever %d", moves, n, then, same);
    }
    {   // in HDR: neither the enlarging nor the curve
        const std::string lit = std::string(kOn) + "Sharper=1\n"; Settings(lit); Output o(w, h, W, H, -1); AsEver ever = fresh(film, false); int n[4]; GLuint of[4]; bool same = true;
        for (int i = 0; i < 4; ++i) { const Output::Look l = still(o, film); same = l.lit && ever(l) && same; n[i] = o.passes; of[i] = PM_GlHdrPicture(o.Hdr()); }
        ROW(same && n[0] == 3 && n[1] == 4 && n[2] == 1 && n[3] == 1 && of[2] == of[1] && of[3] == of[1], "a pause in HDR: our steps drew %d %d %d %d times, not 3 4 1 1; one picture %d, as ever %d", n[0], n[1], n[2], n[3], of[3] == of[1], same);
        const bool over = fresh(film, true)(still(o, film, letter())), bare = ever(still(o, film)); const int back = o.passes; ROW(over && bare && back == 2, "a subtitle in a pause in HDR: as ever %d, gone again %d, drawn %d times, not 2", over, bare, back);
        Settings("SdrToHdr=On\nHdrBoost=Off\nHdrLimit=0\nDisplayPeak=1000\nSharper=1\n"); std::this_thread::sleep_for(std::chrono::milliseconds(2100)); const Output::Look l = still(o, film); ROW(fresh(film, false)(l) && l.px != ever.first.px, "another boost in a pause is not shown");
    }
    {   // HDR switched on in a pause: the kept picture is as fine as the film's own there, not of the window's 8 bits any more
        Settings(by); Output o(w, h, W, H, -1); twice(o, film); Settings(std::string(kOn) + "Sharper=1\n"); std::this_thread::sleep_for(std::chrono::milliseconds(2100)); twice(o, film);
        const Output::Look l = still(o, film); const int n = o.passes; const bool same = l.lit && fresh(film, false)(l); ROW(same && n == 1, "HDR switched on in a pause: as ever %d, drawn %d times, not 1", same, n);
    }
}

// a finished picture on a layer of another size (pm_layer_macosx.m): its film, of 320x180, stands where VLC has it in a window of that size: left, top, width, height
void Places()
{
    video_format_t f; video_format_Init(&f, VLC_CODEC_I420); video_format_Setup(&f, VLC_CODEC_I420, 320, 180, 320, 180, 1, 1);
    vout_display_cfg_t cfg = {}; cfg.display.sar = { 1, 1 }; cfg.zoom = { 1, 1 }; cfg.align = { VOUT_DISPLAY_ALIGN_CENTER, VOUT_DISPLAY_ALIGN_CENTER };
    const struct { const char *name; bool fills; int low, from[2], to[2]; double was[4], now[4]; } rows_[] = {
        { "bars at the sides, then above and below", true, 0, { 604, 270 }, { 1024, 768 }, { 62, 0, 480, 270 }, { 0, 96, 1024, 576 } }, { "and back", true, 0, { 1024, 768 }, { 604, 180 }, { 0, 96, 1024, 576 }, { 142, 0, 320, 180 } },
        { "half way", true, 0, { 640, 360 }, { 817, 548 }, { 0, 0, 640, 360 }, { 0, 44, 817, 459 } }, { "its own size", true, 0, { 604, 270 }, { 604, 270 }, { 62, 0, 480, 270 }, { 62, 0, 480, 270 } },
        { "a film that does not grow with its window", false, 0, { 640, 360 }, { 1024, 768 }, { 160, 90, 320, 180 }, { 352, 294, 320, 180 } }, { "a film at the lower end", true, 1, { 640, 360 }, { 1024, 768 }, { 0, 0, 640, 360 }, { 0, 192, 1024, 576 } } };
    for (const auto &r : rows_) {
        cfg.is_display_filled = r.fills; cfg.align.vertical = r.low ? VOUT_DISPLAY_ALIGN_BOTTOM : VOUT_DISPLAY_ALIGN_CENTER; float at[4]; PM_LayerPlace(&f, &cfg, r.from[0], r.from[1], r.to[0], r.to[1], at);
        const auto x = [&](double v) { return (double(at[0]) + v / r.from[0] * double(at[2] - at[0])) * r.to[0]; }; const auto y = [&](double v) { return (1 - double(at[3]) + v / r.from[1] * double(at[3] - at[1])) * r.to[1]; };
        const double is[4] = { x(r.was[0]), y(r.was[1]), x(r.was[0] + r.was[2]) - x(r.was[0]), y(r.was[1] + r.was[3]) - y(r.was[1]) }; double off = 0; for (int i = 0; i < 4; ++i) off = std::max(off, std::fabs(is[i] - r.now[i]));
        ROW(off <= 1, "%s: the film at %.1f %.1f %.1f %.1f, not %.0f %.0f %.0f %.0f", r.name, is[0], is[1], is[2], is[3], r.now[0], r.now[1], r.now[2], r.now[3]);
    }
}

// the window's thread and the drawing one want the same lock (macosx.m: the OpenGL context's), and the drawing one never pauses, as in a pause of a film that is slow to draw. Counted in drawings, not in ms
void Turns()
{
    const auto ms = [](int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); };
    const auto pause = [](mtime_t from) { while (mdate() - from < CLOCK_FREQ * 15 / 1000) std::this_thread::yield(); };   // the window's, between two takings: by the clock, a sleep of 15 ms took 140 on GitHub's Mac
    {   // a window that moves takes the lock six times: the film is drawn twice at most, the drawing at work and one more on a PC that is full, and once more for each pause in which the window gave its turn up
        // (PM_GL_TURN_STEP), as a full PC makes them. One run without such a pause has to be there
        constexpr int kTakes = 6, kMost = 60, kTries = 5; std::string said; int tries = 0; bool held = true, clean = false;
        while (tries < kTries && !clean) {
            pm_glturn *const t = PM_GlTurn(); std::mutex gl; std::atomic<int> drawn = 0; std::atomic<bool> moved = false;
            std::thread film([&] { while (!moved && drawn < kMost) { PM_GlTurnLet(t); const std::lock_guard hold(gl); ms(60); ++drawn; } });
            while (drawn < 2) ms(1);
            const int before = drawn; int during = 0, away = 0; mtime_t gave = 0, longest = 0;
            for (int i = 0; i <= kTakes; ++i) {
                if (i) pause(gave);
                if (i < kTakes) PM_GlTurnAsk(t); else during = drawn - before;
                if (i) { const mtime_t was = mdate() - gave; longest = std::max(longest, was); away += was >= PM_GL_TURN_STEP; }
                if (i < kTakes) { { const std::lock_guard hold(gl); (void)PM_GlTurnTook(t); ms(1); } gave = mdate(); PM_GlTurnGave(t); }
            }
            moved = true; film.join(); PM_GlTurnEnd(t); ++tries; held = held && during <= 2 + away; clean = !away;
            said += pm::Printed("%sdrawn %d times, %d pauses too long, the longest %.1f ms", said.empty() ? "" : "; ", during, away, double(longest) / 1000);
        }
        std::printf("a window that moves, %d takings: %s\n", kTakes, said.c_str());
        ROW(held, "the window took its lock %d times, and the film was drawn more than twice and once for each pause longer than %.0f ms: %s", kTakes, double(PM_GL_TURN_STEP) / 1000, said.c_str());
        ROW(clean, "the window gave its turn up in each of %d runs, so none says what the film does while it keeps it: %s", tries, said.c_str());
    }
    {   // it moves on and on: the film still gets a picture in a quarter of a second and its own drawing
        pm_glturn *const t = PM_GlTurn(); std::mutex gl; std::atomic<int> drawn = 0; std::atomic<bool> moved = false;
        std::thread film([&] { while (!moved) { PM_GlTurnLet(t); const std::lock_guard hold(gl); ms(60); ++drawn; } });
        while (drawn < 2) ms(1);
        const int before = drawn; const mtime_t from = mdate(); while (mdate() - from < 3 * CLOCK_FREQ / 2) { PM_GlTurnAsk(t); { const std::lock_guard hold(gl); (void)PM_GlTurnTook(t); } const mtime_t gave = mdate(); PM_GlTurnGave(t); pause(gave); }
        const int during = drawn - before; moved = true; film.join(); PM_GlTurnEnd(t); ROW(during >= 3, "a window moved for 1.5 s, and the film was drawn %d times, not at least 3", during);
    }
    {   // what tells our enlarging to give way: not a window that did not wait; one that did, until it has not asked for half a second
        pm_glturn *const t = PM_GlTurn(); const auto takes = [&](int waits) { PM_GlTurnAsk(t); ms(waits); (void)PM_GlTurnTook(t); PM_GlTurnGave(t); };
        const bool none = PM_GlTurnMoves(t); int quick = 0; for (int i = 0; i < 5; ++i) { takes(0); quick += !PM_GlTurnMoves(t); } ms(600); takes(30); const bool waited = PM_GlTurnMoves(t); ms(300); const bool fades = PM_GlTurnMoves(t); takes(0); const bool on = PM_GlTurnMoves(t);
        ms(600); const bool rest = PM_GlTurnMoves(t); takes(0); const bool anew = quick < 5 || PM_GlTurnMoves(t); PM_GlTurnEnd(t);
        ROW(!none && quick > 0 && waited && fades && on && !rest && (quick < 5 || !anew), "the window moves: before %d, without waiting %d of 5 not; it waited %d, 0.3 s later %d, at its next step %d, at rest %d, a step without waiting then %d", none, quick, waited, fades, on, rest, anew);
    }
    {   // a window that asks and never comes; one that did not have to wait; one taking in the other
        pm_glturn *const t = PM_GlTurn(); const auto lets = [&](int n) { const mtime_t from = mdate(); for (int i = 0; i < n; ++i) PM_GlTurnLet(t); return int((mdate() - from) / 1000); };
        PM_GlTurnAsk(t); const int first = lets(1), then = lets(50); PM_GlTurnGave(t);
        ROW(first >= 240 && first < 2000 && then < 200, "a window that never comes: the film waited %d ms, and %d in its next fifty drawings", first, then);
        PM_GlTurnAsk(t); (void)PM_GlTurnTook(t); PM_GlTurnGave(t); int quick = 1000; for (int i = 0; i < 5; ++i) { PM_GlTurnAsk(t); (void)PM_GlTurnTook(t); PM_GlTurnGave(t); quick = std::min(quick, lets(1)); }
        PM_GlTurnAsk(t); PM_GlTurnAsk(t); PM_GlTurnGave(t); const int inner = lets(1); PM_GlTurnGave(t); const int over = lets(1); PM_GlTurnEnd(t);
        ROW(quick < 20 && inner >= 240 && over < 200, "a window that did not wait holds the film for %d ms; one that has given back the inner of two takings %d, and both %d", quick, inner, over);
    }
}

// what the app hears of it, over VLC's status text (status_give.h)
void App()
{
    const auto lacks = [] { for (const auto &x : pm::live::List()) if (const auto r = pm::live::Read(x.text)) return pm::live::Lacks(r->lacks); return std::string("nothing plays"); };
    pm::live::Showing live; pm_status_ask ask = {}; ask.struct_size = sizeof(ask); live.Say({});
    const auto says = [&](int hdr) { ask.hdr = hdr; pm::TellOutput(live, ask); return lacks(); };
    ask.output = PM_STATUS_OUTPUT_OURS; const std::string none = says(PM_STATUS_HDR_OFF), screen = says(PM_STATUS_HDR_NO_SCREEN), failed = says(PM_STATUS_HDR_FAILED), lit = says(PM_STATUS_HDR_ON);
    ROW(none == "[]" && lit == "[]" && screen.find("SdrToHdr") != screen.npos && screen.find("\"macScreen\"") != screen.npos && failed.find("\"failed\"") != failed.npos, "the app hears: off %s, no HDR screen %s, failed %s, on %s", none.c_str(), screen.c_str(), failed.c_str(), lit.c_str());
    live.Lacks({ "SdrToHdr", "slow", 9, 4 }); const std::string engine = says(PM_STATUS_HDR_OFF);
    ROW(engine.find("\"slow\"") != engine.npos, "an engine's own reason is gone: %s", engine.c_str());
    live.Stop();
    // Colour vision assist, which PushMPC's output alone draws: with another one, or where ours cannot, the app hears it, beside an engine of the module's and without one (shown.h)
    const auto told = [&](const std::string &set, int output, bool plays) {
        Settings(set); pm_shown *const s = plays ? pm_shown_open("CPU engine", 320, 180, 24, 2, "") : nullptr; ask.hdr = 0; ask.output = output; (void)pm_shown_status(&ask, [](void *, int, const pm_status_part *, ptrdiff_t *) -> uint8_t * { return nullptr; }, nullptr);
        const std::string l = lacks(); pm_shown_over(); if (s) pm_shown_close(s); return l; };
    const std::string on = Eyes(Kind::Green); for (const bool plays : { false, true }) {
        const std::string another = told(on, PM_STATUS_OUTPUT_ANOTHER, plays), blind = told(on, PM_STATUS_OUTPUT_BLIND, plays), ours = told(on, PM_STATUS_OUTPUT_OURS, plays), off_ = told("", PM_STATUS_OUTPUT_ANOTHER, plays), all = told("Enable=0\n" + on, PM_STATUS_OUTPUT_ANOTHER, plays); const char *const nothing = plays ? "[]" : "nothing plays";
        ROW(another.find("\"ColourVision\"") != another.npos && another.find("\"output\"") != another.npos && blind.find("\"failed\"") != blind.npos && ours == nothing && off_ == nothing && all == nothing, "the assist, an engine plays %d: the app hears: another output %s, ours that cannot %s, ours %s, switched off %s, PushMPC off %s", plays, another.c_str(), blind.c_str(), ours.c_str(), off_.c_str(), all.c_str());
    }
    {   // and our output names itself, wherever it runs
        Settings(""); { Output o(64, 36, 64, 36, kNever); ROW(var_Type(g_vlc, PM_STATUS_HDR), "our output is taken for another one"); } ROW(!var_Type(g_vlc, PM_STATUS_HDR) && !var_Type(g_vlc, PM_STATUS_VISION), "the words of an output that is gone are left behind");
    }
}

void ManyTimes()
{
    Settings(kOn); constexpr int kTimes = 40; int lit = 0; const auto err = Gl<GLenum (*)()>("glGetError"); while (err()) {}
    for (int i = 0; i < kTimes; ++i) { Output o(64 + i, 36, 320, 180, -1); lit += o.Show([](int, int) { return Rgb{ 128, 128, 128 }; }).lit; lit += o.Show([](int, int) { return Rgb{ 90, 90, 90 }; }).lit; }
    const GLenum e = err(); ROW(lit == 2 * kTimes && !e && !var_Type(g_vlc, PM_STATUS_HDR), "opened and closed %d times: %d pictures in HDR, OpenGL says 0x%x, the word to the app is left behind %d", kTimes, lit, e, var_Type(g_vlc, PM_STATUS_HDR));
}

} // namespace

int main(int argc, char **argv)
{
    const std::filesystem::path home = std::filesystem::temp_directory_path() / ("pm_glhdr_test-" + std::to_string(pm::live::Self()));
    std::filesystem::create_directories(home / "pushmpc"); g_ini = home / "pushmpc/settings.ini"; if (argc > 1) { g_out = argv[1]; std::filesystem::create_directories(g_out); }
    setenv("XDG_CONFIG_HOME", home.c_str(), 1); setenv("PUSHMPC_DATA_DIR", home.c_str(), 1); setenv("HOME", home.c_str(), 1);   // this test's own settings and records
    const char *const words[] = { "--no-video-title-show", "--ignore-config", argc > 1 ? "--verbose=1" : "--quiet" };
    libvlc_instance_t *const vlc = libvlc_new(3, words); g_vlc = vlc ? vlc->core : nullptr;
    if (!vlc || !Context()) { std::printf("pm_glhdr_test: NOT RUN: no %s here\n", vlc ? "OpenGL context" : "VLC"); return 1; }
    std::printf("OpenGL %s, %s\n", Gl<const GLubyte *(*)(GLenum)>("glGetString")(GL_VERSION), Gl<const GLubyte *(*)(GLenum)>("glGetString")(GL_RENDERER));
    var_Create(g_vlc, "pushmpc-gl-upscale", VLC_VAR_STRING); var_Create(g_vlc, "pushmpc-gl-sharpness", VLC_VAR_FLOAT);   // the module's options
    var_SetString(g_vlc, "pushmpc-gl-upscale", "fsr"); var_SetFloat(g_vlc, "pushmpc-gl-sharpness", 0.5f);
    TheCurve(); Overlays(); Limiter(); Who(); Vision(); Gives(); Paused(); Turns(); Places(); App(); ManyTimes();
    libvlc_release(vlc); std::filesystem::remove_all(home);
    return RowsEnd("pm_glhdr_test");
}
