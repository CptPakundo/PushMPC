// screen_hdr.h: does the screen Kodi draws on show HDR (the add-on interface has no word for it): Kodi's own rule, asked from outside, for every engine of ours.
//   Without a desktop (GBM: LibreELEC, a TV box) Kodi switches the screen to HDR by itself for each HDR film, where the driver, the screen and Kodi's own setting allow it
// (xbmc/windowing/gbm/WinSystemGbm.cpp SetHDR, 22.0rc2): the kernel tells the first two, guisettings.xml the third. Through X11 it never does. On a desktop it knows that the
// desktop takes HDR, not what the screen shows: nobody can tell, and it is the user's to switch on. Pure
#pragma once
#include <optional>
#include <string>
#include <vector>
#include "kodi_platform.h"
#include "../../../logic/settings/core_wire.h"   // kUnset: Auto
#include "../../../platform/display/drm_screens.h"

namespace pmk {

// says: 1 / 0 / -1 (cannot tell). peak, full: its brightest and its light over the whole picture, cd/m2 (0: not known). at: where the kernel is asked whether Kodi has switched it on for the film; steady: nobody switches it for
// a film, it is on before (Windows). Neither: it cannot be asked while the film plays
struct ScreenHdr { int says = -1; double peak = 0, full = 0; pmvs::DrmAt at; bool steady = false; std::string id, driver, why; };

inline constexpr const char* kKodiHdrSetting = "winsystem.ishdrdisplay";   // Kodi: Settings, System, Display, "Use display HDR capabilities"; on by default

inline ScreenHdr JudgeScreen(KodiDraws by, const std::vector<pmvs::DrmConnector>& live, const std::optional<std::string>& setting)
{
    using pm::display::Tri;
    ScreenHdr s;
    if (by == KodiDraws::X11) { s.says = 0; s.why = "Kodi shows no HDR through X11"; return s; }
    if (by == KodiDraws::Elsewhere) return s;
    if (by != KodiDraws::Gbm) { s.why = "a desktop does not tell Kodi whether the screen shows HDR now"; return s; }
    if (live.size() != 1) { s.why = live.empty() ? "the kernel names no connected screen" : "more than one screen is connected"; return s; }
    const pmvs::DrmConnector& c = live[0];
    char id[24]; std::snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(c.edidHash));
    s.at = c.at; s.id = std::string(id) + " at " + c.facts.attachment; s.driver = c.facts.driver; s.peak = c.facts.edidPeak;
    if (!setting) { s.why = "Kodi's own settings could not be read"; return s; }
    if (*setting == "false") { s.says = 0; s.why = "Kodi's own setting \"Use display HDR capabilities\" is off"; return s; }
    s.says = c.facts.hdrCapable == Tri::Yes ? 1 : c.facts.hdrCapable == Tri::No ? 0 : -1;
    s.why = s.says == 1 ? "Kodi switches this screen to HDR for the film" : c.why;
    return s;
}

// On Windows its own word, as the core goes by it: while Windows HDR is on, Kodi hands our HDR10 on to the screen (xbmc/cores/VideoPlayer/VideoRenderers/windows/RendererBase.cpp ProcessHDR,
// 22.0rc2). While it is off, Kodi would map the pictures down again, or switch Windows HDR on for the film, where its own setting says so: nobody asked for either. read: Windows answered
inline ScreenHdr WindowsScreen(bool read, bool on, double peak, double full)
{
    ScreenHdr s;
    if (!read) { s.why = "Windows does not say whether its HDR is on"; return s; }
    s.steady = true; s.says = on; s.peak = peak; s.full = full; s.why = on ? "Windows HDR is on" : "Windows HDR is off";
    return s;
}

// The user's word on SDR to HDR (Auto, 0 off, 1 on). addOn: the add-on's own setting, where Kodi shows it (own: on Linux, settings.json); app: PushMPC's, for all players. Where there is a
// setting here, its Auto takes PushMPC's Off but not its On, which was said for another player: On switches HDR on where nobody can tell what the screen shows, and tries again where it did
// not come on. Where there is none, PushMPC's is the word, as on the core
inline int SdrToHdrWord(bool own, int addOn, int app)
{
    if (!own) return app;
    return addOn == pm::wire::kUnset && app == 0 ? 0 : addOn;
}

// While HDR10 pictures go out: does the kernel, or Windows, say that HDR is on. The kernel says what Kodi set there, not what the screen makes of it: a driver that sends nothing on, or a screen that
// doesn't follow, is not seen. A "no" counts only when it stood for a whole second in which pictures went out: the switch takes
// a moment, and a pause asks nothing. Never: it did not come on in this film; WentOff: it was on before
class HdrWatch {
public:
    enum class Is { Fine, Never, WentOff };
    static constexpr double kEvery = 0.25, kSteady = 1.0;   // s
    bool Due(double now) const { return now >= m_next; }
    bool Seen() const { return m_seen; }
    Is Look(double now, int on)   // on: 1 / 0 / -1 (cannot tell)
    {
        const double since = m_last < 0 ? 0 : std::min(now - m_last, 2 * kEvery);   // a pause between two looks is no time without HDR
        m_last = now; m_next = now + kEvery;
        if (on > 0) m_seen = true;
        m_off = on == 0 ? m_off + since : 0;
        return m_off < kSteady ? Is::Fine : m_seen ? Is::WentOff : Is::Never;
    }
private:
    double m_next = 0, m_last = -1, m_off = 0; bool m_seen = false;
};

} // namespace pmk
