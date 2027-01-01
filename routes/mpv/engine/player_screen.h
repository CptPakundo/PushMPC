// The player's screen for the engines of this module (logic/display/film_screen.h): what mpv's script says of it (display_hdr, display_peak), kept for the next start; on Windows, where nobody
// says it, Windows' own word
#pragma once
#include <iterator>
#include <mutex>
#include "engine.h"
#include "file_pace.h"   // SettingsWith
#include "../../../logic/settings/to_curve.h"
#include "../../../platform/display/said_file.h"
#include "../../../platform/os/live_show.h"   // Program
#ifdef _WIN32
#include "../../../platform/display/hdr_host.h"   // ScreenLight
#include "../../../platform/display/screen_look.h"   // LookAtScreen
#include "../../../platform/display/vrr_active.h"    // ProcessPlayerWindow
#endif

namespace pme {

inline constexpr const char* kScreenWords[] = { "display_hdr", "display_peak" };
inline constexpr int kPq = 16;   // H.273
inline std::string SaidBy() { return pm::live::Program(); }   // each program its own: one that shows mpv's pictures in another way says nothing

inline std::optional<pm::display::ScreenSaid> ScreenOf(const Options& o) { const std::string hdr = Opt(o, kScreenWords[0]); return hdr.empty() ? std::nullopt : std::optional(pm::display::SaidOf(std::atoi(hdr.c_str()), OptNumber(o, kScreenWords[1]))); }

struct TheScreen { std::mutex m; pm::display::FilmScreen film; };
inline TheScreen& Screen() { static TheScreen* s = new TheScreen(); return *s; }   // never destroyed: a filter may close after the statics

// an open: the options get what this film goes by. shown: somebody watches it; a film that is written to a file has no screen
inline void ScreenOpens(Options& o, bool shown)
{
    std::optional<pm::display::ScreenSaid> given = ScreenOf(o); pm::display::ScreenSaid before;
#ifdef _WIN32
    if (!given && shown) if (const HWND wnd = pmvs::ProcessPlayerWindow()) {
        const pm::Display d = pm::LookAtScreen(wnd).d; pm::display::OutputLuminance light; pm::hdr::ScreenLight(wnd, nullptr, light);
        if (d.hdrRead) given = pm::display::SaidOf(d.hdr, light.peakNits), given->full = d.hdr ? light.fullFrameNits : 0;
    }
#endif
    if (!given && shown) before = pm::display::LoadSaid(SaidBy());
    pm::display::ScreenSaid is;
    { TheScreen& s = Screen(); const std::lock_guard<std::mutex> lk(s.m); is = s.film.Opens(Opt(o, "file"), given, before); if (s.film.IsLate()) o[kHdrLate] = "1"; }
    if (given && shown) pm::display::SaveSaid(SaidBy(), *given);
    if (!given && !is.Known()) return;
    o[kScreenWords[0]] = std::to_string(is.hdr); o[kScreenWords[1]] = pm::Printed("%.0f", is.peak); o["display_full"] = pm::Printed("%.0f", is.full);
}
// while the film plays. true: it may have to go on without HDR
inline bool ScreenSays(const pm::display::ScreenSaid& now)
{
    pm::display::SaveSaid(SaidBy(), now);
    TheScreen& s = Screen(); const std::lock_guard<std::mutex> lk(s.m); return s.film.Says(now);
}
inline constexpr const char* kSdrToHdr = pm::settings::kTable[pm::settings::kRow_sdrToHdr].key;   // for the app's record
inline void FilmLate() { TheScreen& s = Screen(); const std::lock_guard<std::mutex> lk(s.m); s.film.Late(); }   // no time for HDR in it: Auto makes none in it any more

// what an ordinary film goes by here: the settings, and the screen as this open was told of it
struct HdrBy {
    pm::Settings set; pm::display::ScreenSaid screen; float full = 0;
    HdrBy() = default;
    explicit HdrBy(const Options& o) : set(InFilm(pmvs::SettingsWith([&](const char* n) { return Opt(o, n); }, pm::kRouteMpvVulkan), o)), screen(ScreenOf(o).value_or(pm::display::ScreenSaid{})), full(float(OptNumber(o, "display_full"))) {}
    bool ByAuto() const { return set.sdrToHdr == pm::kAuto; }
    std::optional<pm::hdr::SdrCurve> Curve(const pm::Source& film) const { pm::Display d; d.hdr = screen.hdr > 0; d.hdrRead = screen.Known(); return pm::CurveFor(set, film, d, float(screen.peak), full); }
};
// "ask=hdr10" (pmeng.h): would an ordinary film leave in HDR, by the settings and the screen? Which engine will run nobody knows yet: one without HDR gives the film as it is, in 10 bits
inline bool AsksHdr(const Options& o)
{
#ifdef __APPLE__
    (void)o; return false;   // show_hdr.h
#else
    const std::string by = Opt(o, "backend", "auto"); if (by == "portable-cpu" || by == "ml") return false;
    return HdrBy(o).Curve(pm::Source{}).has_value();
#endif
}

}  // namespace pme
