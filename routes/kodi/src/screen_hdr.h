// screen_hdr.h: does the screen Kodi draws on show HDR (off Windows, where the add-on interface has no word for it): Kodi's own rule, asked from outside, for every engine of ours.
//   Without a desktop (GBM: LibreELEC, a TV box) Kodi switches the screen to HDR by itself for each HDR film, where the driver, the screen and Kodi's own setting allow it
// (xbmc/windowing/gbm/WinSystemGbm.cpp SetHDR, 22.0rc2): the kernel tells the first two, guisettings.xml the third. Through X11 it never does. On a desktop it knows that the
// desktop takes HDR, not what the screen shows: nobody can tell, and it is the user's to switch on. Pure
#pragma once
#include <optional>
#include <string>
#include <vector>
#include "kodi_platform.h"
#include "../../../platform/display/drm_screens.h"

namespace pmk {

// says: as pm::Display::ReadHdr takes it, 1 / 0 / -1 (cannot tell). at: none = the kernel cannot be asked while the film plays
struct ScreenHdr { int says = -1; double peak = 0; pmvs::DrmAt at; std::string id, driver, why; };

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

// While HDR10 pictures go out: does the kernel say that HDR is on. It says what Kodi set there, not what the screen makes of it: a driver that sends nothing on, or a screen that
// doesn't follow, is not seen. A "no" counts only when it stood for a whole second in which pictures went out: the switch takes
// a moment, and a pause asks nothing. Never: it did not come on in this film; WentOff: it was on before
class HdrWatch {
public:
    enum class Is { Fine, Never, WentOff };
    static constexpr double kEvery = 0.25, kSteady = 1.0;   // s
    bool Due(double now) const { return now >= m_next; }
    bool Seen() const { return m_seen; }
    Is Look(double now, int on)   // on: DrmHdrOn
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
