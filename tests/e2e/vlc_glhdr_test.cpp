// pm_glhdr_test: an ordinary film shown in HDR by PushMPC's OpenGL outputs for VLC (pm_glhdr), through VLC's own drawing (vout_helper.c, with a real libvlccore), without a window: the curve against its
// figures, what VLC lays over the film, the bright-scene limiter against the processor's, who gets it and who doesn't, the film without HDR byte for byte, the output opened and closed many times.
// On Linux by EGL (Mesa's software driver will do), on a Mac by CGL: the one place where Apple's own compiler sees these shaders.
//   pm_glhdr_test [folder]   folder: the pictures as raw halves of what was drawn (32 bit floats, R G B, low line first; <name>-<w>x<h>.f32)
#include <vlc_common.h>
#include <vlc_picture.h>
#include <vlc_subpicture.h>
#include <vlc_vout_display.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>
extern "C" {
#include "../../routes/vlc/display/vlc3/modules/video_output/opengl/vout_helper.h"
#include "../../routes/vlc/display/vlc3/modules/video_output/opengl/pm_glhdr.h"
struct libvlc_instance_t { libvlc_int_t *core; };   // its first member in VLC 3 (lib/libvlc_internal.h)
libvlc_instance_t *libvlc_new(int, const char *const *);
void libvlc_release(libvlc_instance_t *);
}
const char vlc_module_name[] = "pm_glhdr_test";      // a plug-in's module descriptor has it
#include "../../logic/hdr/tier.h"
#include "../support/live_seen.h"
#include "../support/rows.h"
#include "../support/sdr_curve_figures.h"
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
std::filesystem::path g_ini, g_out;

#ifdef __APPLE__
void *Proc(vlc_gl_t *, const char *name) { return dlsym(RTLD_DEFAULT, name); }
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
void *Proc(vlc_gl_t *, const char *name) { return reinterpret_cast<void *>(eglGetProcAddress(name)); }
bool Context()
{
    const EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); EGLConfig c; EGLint n = 0;
    const EGLint ways[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_NONE }, size[] = { EGL_WIDTH, 640, EGL_HEIGHT, 360, EGL_NONE };
    if (!eglInitialize(d, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(d, ways, &c, 1, &n) || !n) return false;
    const EGLSurface s = eglCreatePbufferSurface(d, c, size); const EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, nullptr);
    return s && x && eglMakeCurrent(d, s, s, x);
}
#endif
template <class F> F Gl(const char *name) { return reinterpret_cast<F>(Proc(nullptr, name)); }

void Settings(const std::string &lines) { std::ofstream(g_ini, std::ios::trunc) << lines; }
constexpr char kOn[] = "SdrToHdr=On\nHdrBoost=High\nHdrLimit=0\nDisplayPeak=1000\n";
SdrCurve On(float times = 5) { SdrCurve c = pm::hdr::SdrCurveFor(times, 1000, 0, false); c.average = 0; return c; }

struct Rgb { uint8_t r, g, b; };
using Paint = std::function<Rgb(int x, int y)>;

// the output as macosx.m drives it: a film of w x h in a window of W x H, at the place `at` (left, low, width, height)
struct Output {
    struct Look { bool lit = false; int w = 0, h = 0; std::vector<float> px; const float *at(int x, int y) const { return &px[(size_t(h - 1 - y) * size_t(w) + size_t(x)) * 3]; } };   // y from the top
    vlc_gl_t *gl; vout_display_opengl_t *vgl = nullptr; video_format_t fmt; int W, H, w, h, screen; int at[4]; mtime_t date = VLC_TS_0;
    Output(int w_, int h_, int W_, int H_, int screen_, const std::function<void(video_format_t &)> &as = {}) : W(W_), H(H_), w(w_), h(h_), screen(screen_), at{ 0, 0, W_, H_ }
    {
        gl = static_cast<vlc_gl_t *>(vlc_object_create(g_vlc, sizeof(*gl)));
        gl->getProcAddress = Proc; gl->swap = [](vlc_gl_t *) {}; gl->makeCurrent = [](vlc_gl_t *) { return VLC_SUCCESS; }; gl->releaseCurrent = [](vlc_gl_t *) {};
        video_format_Init(&fmt, VLC_CODEC_RGBA); video_format_Setup(&fmt, VLC_CODEC_RGBA, w, h, w, h, 1, 1);
        fmt.primaries = COLOR_PRIMARIES_BT709; fmt.transfer = TRANSFER_FUNC_BT709; if (as) as(fmt);
        const vlc_viewpoint_t view = {}; const vlc_fourcc_t *over = nullptr;
        vgl = vout_display_opengl_New(&fmt, &over, gl, &view);
    }
    ~Output() { vout_display_opengl_Delete(vgl); vlc_object_release(gl); }
    int Told() const { return int(var_GetInteger(g_vlc, PM_STATUS_HDR)); }
    pm_glhdr *Hdr() const { return vout_display_opengl_PushHdr(vgl); }
    bool Tell() const { return screen != kNever && PM_GlHdrScreen(Hdr(), screen, unsigned(W), unsigned(H)); }   // kNever: an output that never asks (Linux)
    Look Show(const Paint &paint, subpicture_t *over = nullptr, bool again = false)
    {
        picture_t *p = picture_NewFromFormat(&fmt);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const Rgb c = paint(x, y); uint8_t *const to = p->p[0].p_pixels + y * p->p[0].i_pitch + x * 4; to[0] = c.r; to[1] = c.g; to[2] = c.b; to[3] = 255; }
        p->date = date; if (!again) date += kFrame;
        Tell(); vout_display_opengl_Prepare(vgl, p, over);
        vout_display_opengl_Viewport(vgl, at[0], at[1], unsigned(at[2]), unsigned(at[3]));
        Tell(); vout_display_opengl_Display(vgl, &fmt);
        picture_Release(p); if (over) subpicture_Delete(over);
        Look l; l.lit = PM_GlHdrPicture(Hdr()) != 0; l.w = W; l.h = H; l.px.resize(size_t(W) * size_t(H) * 3);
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
void Keep(const Output::Look &l, const std::string &name)
{
    if (g_out.empty()) return;
    std::ofstream f(g_out / (name + "-" + std::to_string(l.w) + "x" + std::to_string(l.h) + ".f32"), std::ios::binary);
    f.write(reinterpret_cast<const char *>(l.px.data()), std::streamsize(l.px.size() * sizeof(float)));
}
// one region over the film, opaque or not
subpicture_t *Over(int x, int y, int w, int h, Rgb c, uint8_t opacity, int pw, int ph)
{
    subpicture_t *const s = subpicture_New(nullptr); video_format_t f; video_format_Init(&f, VLC_CODEC_RGBA);
    video_format_Setup(&f, VLC_CODEC_RGBA, w, h, w, h, 1, 1);
    s->p_region = subpicture_region_New(&f); s->i_original_picture_width = pw; s->i_original_picture_height = ph; s->i_alpha = 255;
    s->p_region->i_x = x; s->p_region->i_y = y; s->p_region->i_alpha = 255;
    plane_t &p = s->p_region->p_picture->p[0];
    for (int i = 0; i < h; ++i) for (int j = 0; j < w; ++j) { uint8_t *const to = p.p_pixels + i * p.i_pitch + j * 4; to[0] = c.r; to[1] = c.g; to[2] = c.b; to[3] = opacity; }
    return s;
}

void Figures(Rgb c, const SdrCurve &k, bool wide, double e[3]) { const double rgb[3] = { c.r / 255.0, c.g / 255.0, c.b / 255.0 }; pm::test::CurveFigures(rgb, k, wide, e); }
double Nits(double pq) { double lo = 0, hi = 10000; for (int i = 0; i < 60; ++i) { const double m = (lo + hi) / 2; (pm::hdr::PqOfNits(m) < pq ? lo : hi) = m; } return lo; }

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

// VLC's subtitles: white is paper white whatever the boost makes of the film's, half open is mixed in the picture's own signal, and what is beside them stays
void Overlays()
{
    Settings(kOn); constexpr int w = 320, h = 180; const SdrCurve k = On();
    Output o(w, h, w, h, -1); const Paint white = [](int, int) { return Rgb{ 255, 255, 255 }; }, grey = [](int, int) { return Rgb{ 60, 60, 60 }; };
    const auto near = [&](double got, double want) { return std::fabs(got - want) * kCode <= kMostCodes; };
    const double paper = pm::hdr::PqOfNits(k.white), top = pm::hdr::PqOfNits(double(k.Peak())); double e[3]; Figures({ 60, 60, 60 }, k, false, e);
    const Output::Look a = o.Show(white, Over(100, 120, 80, 20, { 255, 255, 255 }, 255, w, h)); Keep(a, "white-over-white");
    std::printf("a white subtitle over a white film: %.1f cd/m2 on %.1f\n", Nits(a.at(140, 130)[1]), Nits(a.at(10, 10)[1]));
    ROW(near(a.at(140, 130)[0], paper) && near(a.at(140, 130)[1], paper) && near(a.at(140, 130)[2], paper) && near(a.at(10, 10)[1], top), "white %.1f cd/m2, paper white is %.1f; the film's %.1f, not %.1f", Nits(a.at(140, 130)[1]), double(k.white), Nits(a.at(10, 10)[1]), double(k.Peak()));
    const Output::Look b = o.Show(grey, Over(100, 120, 80, 20, { 255, 255, 255 }, 128, w, h)); const double part = 128 / 255.0;
    ROW(near(b.at(140, 130)[1], part * paper + (1 - part) * e[1]) && near(b.at(10, 10)[1], e[1]) && near(b.at(140, 100)[1], e[1]) && near(b.at(140, 145)[1], e[1]), "half open: %.4f, not %.4f; beside it %.4f, not %.4f", double(b.at(140, 130)[1]), part * paper + (1 - part) * e[1], double(b.at(10, 10)[1]), e[1]);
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

// who gets it. ordinary: the film as an output draws it that never heard of HDR
void Who()
{
    constexpr int w = 160, h = 90, W = 640, H = 360; const Paint film = [](int x, int y) { return Rgb{ uint8_t(x * 255 / 159), uint8_t(y * 255 / 89), uint8_t((x / 8 + y / 8) % 2 * 200) }; };
    const auto hdr10 = [](video_format_t &f) { f.transfer = TRANSFER_FUNC_SMPTE_ST2084; f.primaries = COLOR_PRIMARIES_BT2020; };
    Settings(""); std::vector<float> ordinary, plain; { Output o(w, h, W, H, kNever); ordinary = o.Show(film).px; } { Output o(w, h, W, H, kNever, hdr10); plain = o.Show(film).px; }
    const struct { const char *name, *settings; int screen; bool hdr, lit; int told; } rows_[] = {
        { "nothing stored, a screen nobody can judge", "", -1, false, false, PM_STATUS_HDR_OFF }, { "Auto, a screen nobody can judge", "SdrToHdr=Auto\n", -1, false, false, PM_STATUS_HDR_OFF },
        { "Off", "SdrToHdr=Off\n", -1, false, false, PM_STATUS_HDR_OFF }, { "On", kOn, -1, false, true, PM_STATUS_HDR_ON }, { "On, an HDR film", kOn, -1, true, false, PM_STATUS_HDR_OFF },
        { "On, a screen without HDR", kOn, 0, false, false, PM_STATUS_HDR_NO_SCREEN }, { "Auto, a screen without HDR", "SdrToHdr=Auto\n", 0, false, false, PM_STATUS_HDR_OFF },
        { "On, but PushMPC is off", "SdrToHdr=On\nEnable=0\n", -1, false, false, PM_STATUS_HDR_OFF }, { "On, an output that never asks", kOn, kNever, false, false, PM_STATUS_HDR_OFF },
        { "On, nobody looked at the screen yet", kOn, PM_SCREEN_NOT_YET, false, false, PM_STATUS_HDR_OFF }, { "On, the output has no float picture", kOn, PM_SCREEN_NO_WAY, false, false, PM_STATUS_HDR_FAILED },
        { "Auto, the output has no float picture", "", PM_SCREEN_NO_WAY, false, false, PM_STATUS_HDR_OFF } };
    for (const auto &r : rows_) {
        Settings(r.settings); Output o(w, h, W, H, r.screen, r.hdr ? std::function<void(video_format_t &)>(hdr10) : nullptr); const Output::Look l = o.Show(film);
        const bool same = std::strstr(r.settings, "Enable") || l.px == (r.hdr ? plain : ordinary);   // PushMPC off: VLC's own enlarging, another picture
        ROW(l.lit == r.lit && (r.lit || same) && o.Told() == r.told, "%s: in HDR %d, told %d (not %d), the film as ever %d", r.name, l.lit, o.Told(), r.told, same);
        if (r.lit) Keep(l, "film");
    }
    {   // Auto leaves a film alone today, on a screen that names more than white too; the screen is looked at all the same, so that the one word in PM_GlUserScreen is all that Auto waits for
        const auto on = [&](const char *set, int screen, bool &wants) { Settings(set); Output o(w, h, W, H, screen); const bool lit = o.Show(film).lit; wants = o.Tell(); return lit; }; bool a, b, c, d;
        const bool today = on("", PM_GlUserScreen(2.0), a), later = on("SdrToHdr=Auto\n", PM_SCREEN_HDR, b), off = on("SdrToHdr=Off\n", PM_SCREEN_HDR, c), plain = on("", PM_GlUserScreen(1.0), d);
        ROW(!today && a && later && b && !off && !c && !plain && d, "Auto: today %d (looks %d), once the screen is judged %d (%d), Off %d (%d), a screen without HDR %d (%d)", today, a, later, b, off, c, plain, d);
    }
    {   // switched while it plays, and another screen
        Settings(""); Output o(w, h, W, H, -1); const bool a = o.Show(film).px == ordinary; Settings(kOn); const bool b = o.Later(film).lit; o.screen = 0; const Output::Look c = o.Show(film); const int told = o.Told();
        o.screen = -1; const bool d = o.Show(film).lit; Settings("SdrToHdr=Off\n"); const Output::Look e = o.Later(film);
        ROW(a && b && !c.lit && c.px == ordinary && told == PM_STATUS_HDR_NO_SCREEN && d && !e.lit && e.px == ordinary && o.Told() == PM_STATUS_HDR_OFF, "in the film: off %d, on %d, a screen without HDR %d told %d, back %d, off again %d", a, b, !c.lit && c.px == ordinary, told, d, !e.lit && e.px == ordinary);
    }
    {   // a window larger than any picture of this OpenGL: once refused, the film goes on as ever and the app hears it
        GLint most = 0; Gl<void (*)(GLenum, GLint *)>("glGetIntegerv")(GL_MAX_TEXTURE_SIZE, &most); Settings(kOn); Output o(w, h, W, H, -1); const bool a = o.Show(film).lit;
        o.W = 2 * most; o.H = 4; const bool b = o.Show(film).lit; o.W = W; o.H = H; const Output::Look c = o.Show(film); while (Gl<GLenum (*)()>("glGetError")()) {}
        ROW(a && !b && !c.lit && c.px == ordinary && o.Told() == PM_STATUS_HDR_FAILED, "a window of %d: in HDR %d, refused %d, then the film as ever %d, told %d", 2 * most, a, !b, !c.lit && c.px == ordinary, o.Told());
    }
    {   // HDR ends in the film: its last picture stands while the first ordinary one is shown, for the screen may still have it; then the memory is given back
        const auto stands = Gl<GLboolean (*)(GLuint)>("glIsTexture"); Settings(kOn); Output o(w, h, W, H, -1); (void)o.Show(film); const GLuint last = PM_GlHdrPicture(o.Hdr()); o.screen = PM_SCREEN_SDR;
        const bool lit = o.Show(film).lit, first = stands(last); (void)o.Show(film); const bool second = stands(last);
        ROW(last && !lit && first && !second, "after HDR: the picture %u stands beside the first ordinary one %d, and beside the second %d", last, first, second);
    }
    {   // another window, another boost
        Settings(kOn); Output o(w, h, W, H, -1); (void)o.Show(film); o.W = 480; o.H = 270; o.at[2] = 480; o.at[3] = 270; const Output::Look l = o.Show(film); Settings("SdrToHdr=On\nHdrBoost=Off\nHdrLimit=0\nDisplayPeak=1000\n");
        const Paint white = [](int, int) { return Rgb{ 255, 255, 255 }; }; const double before = Nits(o.Show(white).at(200, 100)[1]), after = Nits(o.Later(white).at(200, 100)[1]);
        ROW(l.lit && l.px.size() == size_t(480 * 270 * 3) && std::fabs(before - 1000) < 10 && std::fabs(after - 203) < 2, "a window of another size %d, white %.0f and with another boost %.0f cd/m2", l.lit, before, after);
    }
}

// what the app hears of it, over VLC's status text (status_give.h)
void App()
{
    const auto lacks = [] { for (const auto &x : pm::live::List()) if (const auto r = pm::live::Read(x.text)) return pm::live::Lacks(r->lacks); return std::string("nothing plays"); };
    pm::live::Showing live; pm_status_ask ask = {}; ask.struct_size = sizeof(ask); live.Say({});
    const auto says = [&](int hdr) { ask.hdr = hdr; pm::TellOutput(live, ask); return lacks(); };
    const std::string none = says(PM_STATUS_HDR_OFF), screen = says(PM_STATUS_HDR_NO_SCREEN), failed = says(PM_STATUS_HDR_FAILED), on = says(PM_STATUS_HDR_ON);
    ROW(none == "[]" && on == "[]" && screen.find("SdrToHdr") != screen.npos && screen.find("\"macScreen\"") != screen.npos && failed.find("\"failed\"") != failed.npos, "the app hears: off %s, no HDR screen %s, failed %s, on %s", none.c_str(), screen.c_str(), failed.c_str(), on.c_str());
    live.Lacks({ "SdrToHdr", "slow", 9, 4 }); const std::string engine = says(PM_STATUS_HDR_OFF);
    ROW(engine.find("\"slow\"") != engine.npos, "an engine's own reason is gone: %s", engine.c_str());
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
    TheCurve(); Overlays(); Limiter(); Who(); App(); ManyTimes();
    libvlc_release(vlc); std::filesystem::remove_all(home);
    return RowsEnd("pm_glhdr_test");
}
