// The refresh rate for a player that does not tell it (the VLC plug-in, the Kodi add-on): the screen its window is on (WindowHz); no window known:
// the main screen, on Linux and BSD the fastest one. *of says which. PUSHMPC_DISPLAY_HZ goes first. 0: not known
#include "vrr_active.h"
#include "../../logic/number.h"
#include <cstdlib>
#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#endif

static double NoWindowHz()
{
#if defined(_WIN32)
    const pm::Display d = pm::LookAtScreen(nullptr).d;
    return d.refreshRead ? d.refreshHz : 0.0;
#elif defined(__APPLE__)
    const CGDisplayModeRef m = CGDisplayCopyDisplayMode(CGMainDisplayID());
    if (!m) return 0.0;
    const double hz = CGDisplayModeGetRefreshRate(m);
    CGDisplayModeRelease(m);
    return hz;   // 0 on some built-in panels (ProMotion reports 120 on recent macOS)
#elif defined(__linux__) || defined(__FreeBSD__)
    double best = 0;
    for (const auto& s : pmvs::RandrScreens()) best = std::max(best, double(s.refresh.num) / s.refresh.den);
    return best;
#else
    return 0.0;
#endif
}
extern "C" double pm_display_hz(const char** of)
{
    const char* e = pm_env("PUSHMPC_DISPLAY_HZ");
    if (const double hz = e ? pm::ReadNumber(std::string_view(e)) : 0.0; hz > 0) { *of = "PUSHMPC_DISPLAY_HZ"; return hz; }
    if (const double hz = pmvs::WindowHz(); hz > 0) { *of = "the screen of the player's window"; return hz; }
    *of = "the player's window is not known: the main or fastest screen";
    return NoWindowHz();
}
