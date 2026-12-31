// pm_layer_test: the layer that shows a film's HDR pictures on a Mac (pm_layer_macosx), over a view as VLC's output has it, in a window of its own: float pictures, the colour space PQ, a drawing for each
// picture shown and none by itself, a new size, full screen, another screen, the mouse, the end. Whether a screen then shows HDR, and how bright, no program can tell.
//   pm_layer_test [folder]   folder: the screen as `screencapture` has it, with three grey fields of 100, 203 and 600 cd/m2
// Ends with 2 where this Mac's OpenGL has no such layer beside VLC's context: nothing was tried then. No VLC or no view is an error
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <vlc_common.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <string>
#include <vector>
#include "../../logic/hdr/tier.h"
#include "../support/rows.h"
#include "../../routes/vlc/display/vlc3/modules/video_output/pm_layer_macosx.h"
extern "C" {
struct libvlc_instance_t { libvlc_int_t *core; };   // its first member in VLC 3 (lib/libvlc_internal.h)
libvlc_instance_t *libvlc_new(int, const char *const *);
}
const char vlc_module_name[] = "pm_layer_test";

namespace {

constexpr int kW = 640, kH = 360, kShown = 120, kFields = 3, kNoLayer = 2, kError = 1;
constexpr float kLight[kFields] = { 100, 203, 600 };   // cd/m2
NSWindow *g_window; NSOpenGLView *g_view; vlc_object_t *g_vlc; std::string g_out;
video_format_t g_film; vout_display_cfg_t g_cfg;   // what the pictures show: a film that fills them

void Main(const std::function<void()> &f) { const auto *const p = &f; dispatch_sync(dispatch_get_main_queue(), ^{ (*p)(); }); }
void Sleep(double s) { [NSThread sleepForTimeInterval:s]; }
void Screen(const char *name) { if (!g_out.empty() && std::system(("screencapture -x '" + g_out + "/" + name + ".png'").c_str())) std::printf("NOT RUN: no picture of the screen here (%s)\n", name); }

void Show(pm_layer *l, GLuint picture) { PM_LayerShow(l, picture, &g_film, &g_cfg); }

GLuint Picture()   // as pm_glhdr leaves it: half floats, R'G'B' in PQ, BT.2020
{
    std::vector<float> px(size_t(kW) * kH * 4);
    for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) for (int c = 0; c < 4; ++c) px[(size_t(y) * kW + size_t(x)) * 4 + size_t(c)] = c == 3 ? 1.0f : float(pm::hdr::PqOfNits(double(kLight[x * kFields / kW])));
    GLuint t = 0; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, 0x881A /* GL_RGBA16F */, kW, kH, 0, GL_RGBA, GL_FLOAT, px.data()); glFlush();
    return t;
}

int Test()
{
    CGLContextObj const own = static_cast<CGLContextObj>([[g_view openGLContext] CGLContextObj]);
    CGLLockContext(own); CGLSetCurrentContext(own); std::printf("OpenGL %s, %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER)); const GLuint two[] = { Picture(), Picture() }; CGLUnlockContext(own);
    Main([] { for (NSScreen *s in [NSScreen screens]) std::printf("a screen of %.0fx%.0f: up to %.2f times as bright as white, now %.2f\n", s.frame.size.width, s.frame.size.height, double(s.maximumPotentialExtendedDynamicRangeColorComponentValue), double(s.maximumExtendedDynamicRangeColorComponentValue)); });
    video_format_Init(&g_film, VLC_CODEC_RGBA); video_format_Setup(&g_film, VLC_CODEC_RGBA, kW, kH, kW, kH, 1, 1);
    g_cfg.display.sar = { 1, 1 }; g_cfg.zoom = { 1, 1 }; g_cfg.is_display_filled = true; g_cfg.align = { VOUT_DISPLAY_ALIGN_CENTER, VOUT_DISPLAY_ALIGN_CENTER };
    pm_layer *l = PM_LayerCreate(g_vlc, g_view, own);
    if (!l) { std::printf("pm_layer_test: NOT RUN: this Mac's OpenGL has no float layer beside VLC's context (the line above says what it lacks)\n"); return kNoLayer; }
    for (int i = 0; i < 500 && !PM_LayerSeen(l).there; ++i) { Show(l, two[1]); Sleep(0.01); }
    ROW(PM_LayerSeen(l).there, "the layer did not come up in five seconds");
    int without = 0; Sleep(0.5);
    for (int i = 0; i < kShown; ++i) { const unsigned was = PM_LayerSeen(l).drawn; Show(l, two[i % 2]); without += PM_LayerSeen(l).drawn == was; Sleep(1 / 60.0); }
    const unsigned shown = PM_LayerSeen(l).drawn; for (int i = 0; i < 5; ++i) Show(l, two[(kShown - 1) % 2]);
    const unsigned rest = PM_LayerSeen(l).drawn; ROW(rest == shown, "the picture that is there was drawn %u times again", rest - shown); Sleep(1); const pm_layer_seen s = PM_LayerSeen(l);
    std::printf("the layer drew %u times, %dx%d, %d bits a colour, floats %d; %d of %d pictures were not drawn when the call was over, %u drawings by itself in a second\n", s.drawn, s.width, s.height, s.bits, s.floats, without, kShown, s.drawn - rest);
    ROW(s.floats && s.bits >= 16, "not half floats or finer: %d bits, floats %d", s.bits, s.floats);
    ROW(without == 0, "%d of %d pictures were not drawn when PM_LayerShow was over", without, kShown);
    ROW(s.drawn == rest, "the layer drew %u times by itself", s.drawn - rest);
    Main([] {
        CAOpenGLLayer *const c = static_cast<CAOpenGLLayer *>([[[g_view subviews] lastObject] layer]);
        NSString *const space = [static_cast<NSString *>(CGColorSpaceCopyName(c.colorspace)) autorelease];
        ROW([space isEqualToString:static_cast<NSString *>(kCGColorSpaceITUR_2100_PQ)] && c.wantsExtendedDynamicRangeContent && [c.contentsFormat isEqualToString:kCAContentsFormatRGBA16Float] && !c.asynchronous,
            "colour space %s, extended range %d, contents %s, by itself %d", space.UTF8String, c.wantsExtendedDynamicRangeContent, c.contentsFormat.UTF8String, c.asynchronous);
        ROW([g_view hitTest:NSMakePoint(kW / 2, kH / 2)] == g_view, "the mouse does not reach VLC's view");
    });
    Screen("layer");
    double scale = 1;
    const auto width = [&](double points) { const auto is = [&] { return PM_LayerSeen(l).width == int(points * scale + 0.5); }; for (int i = 0; i < 300 && !is(); ++i) { Show(l, two[i % 2]); Sleep(0.01); } return is(); };
    Main([] { [g_window setContentSize:NSMakeSize(800, 450)]; }); Main([&] { scale = g_window.backingScaleFactor; });
    ROW(width(800), "a window of 800 points at %.0f: the layer draws %d wide", scale, PM_LayerSeen(l).width);
    Main([] { [g_window setCollectionBehavior:NSWindowCollectionBehaviorFullScreenPrimary]; [g_window toggleFullScreen:nil]; }); Sleep(4);
    double full = 0; Main([&] { if (g_window.styleMask & NSWindowStyleMaskFullScreen) full = g_view.bounds.size.width; });
    if (full > 0) {
        ROW(width(full), "full screen, %.0f points: the layer draws %d wide", full, PM_LayerSeen(l).width); const pm_layer_seen f = PM_LayerSeen(l);   // these pictures are not made for this size: they keep their shape
        const double shape = double(f.width) * double(f.across) / (double(f.height) * double(f.up)); ROW(shape > 0.99 * kW / kH && shape < 1.01 * kW / kH && std::max(f.across, f.up) == 1, "a picture of %dx%d on a layer of %dx%d takes %.3f and %.3f of it", kW, kH, f.width, f.height, double(f.across), double(f.up));
        Screen("full"); Main([] { [g_window toggleFullScreen:nil]; }); Sleep(4);
    }
    else std::printf("NOT RUN: this session has no full screen\n");
    bool other = false; Main([&] { for (NSScreen *x in [NSScreen screens]) if (x != g_window.screen) { [g_window setFrameOrigin:x.frame.origin]; other = true; scale = x.backingScaleFactor; break; } });
    if (other) { double w = 0; Main([&] { w = g_view.bounds.size.width; }); ROW(width(w), "another screen: the layer draws %d wide", PM_LayerSeen(l).width); } else std::printf("NOT RUN: another screen, there is one here\n");
    PM_LayerEnd(l);
    for (int i = 0; i < 40; ++i) { pm_layer *const m = PM_LayerCreate(g_vlc, g_view, own); if (m) { Show(m, two[0]); if (i % 4 == 0) Sleep(0.05); Show(m, two[1]); PM_LayerEnd(m); } }   // ended before it came up, too
    unsigned left = 1; Sleep(0.5); Main([&] { left = unsigned([[g_view subviews] count]); });
    ROW(left == 0, "opened and ended 41 times: %u layers left", left);
    return RowsEnd("pm_layer_test");
}

} // namespace

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc > 1) g_out = argv[1];
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        const char *const words[] = { "--ignore-config", "--verbose=1" };
        libvlc_instance_t *const vlc = libvlc_new(2, words); if (!vlc) { std::printf("FAIL: no VLC here\n"); return kError; }
        g_vlc = VLC_OBJECT(vlc->core);
        [NSApplication sharedApplication]; [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        g_window = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, kW, kH) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
        const NSOpenGLPixelFormatAttribute ways[] = { NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8, NSOpenGLPFADepthSize, 24, NSOpenGLPFAAllowOfflineRenderers, 0 };   // macosx.m's
        NSOpenGLPixelFormat *const f = [[NSOpenGLPixelFormat alloc] initWithAttributes:ways];
        g_view = f ? [[NSOpenGLView alloc] initWithFrame:NSMakeRect(0, 0, kW, kH) pixelFormat:f] : nil;
        if (!g_view) { std::printf("FAIL: no OpenGL view here\n"); return kError; }
        g_view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable; g_view.wantsBestResolutionOpenGLSurface = YES;
        g_window.contentView = g_view; [g_window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{ int rc; @autoreleasepool { rc = Test(); } std::exit(rc); });
        [NSApp run];
    }
    return 1;
}
