// The screen as a player tells it, for one film (a player whose script names it once the first picture is drawn: mpv). The film is opened before that, by what the same player said the last
// time. HDR of an ordinary film goes at most once in a film and only down: a screen that has it after all counts from the next film on. Pure. Contract: tests/contract/display.cpp
#pragma once
#include <optional>
#include <string>
#include "../number.h"   // Printed, ReadNumber

namespace pm::display {

struct ScreenSaid {
    int hdr = -1; double peak = 0, full = 0;   // 1 it shows HDR now, 0 it does not, -1 nobody can tell; its light, cd/m2, 0 = not reported
    bool Known() const { return hdr >= 0; }
    bool operator==(const ScreenSaid&) const = default;
};
// a player that is told no peak names ordinary white, or less: that is none
inline constexpr double kSdrWhite = 203;   // ITU-R BT.2408
inline ScreenSaid SaidOf(int hdr, double peak) { return { hdr < 0 ? -1 : hdr > 0, hdr > 0 && peak > kSdrWhite ? peak : 0 }; }
inline std::string SaidText(const ScreenSaid& s) { return Printed("%.0f %.0f", double(s.hdr), s.peak); }   // the record's
inline ScreenSaid ReadSaid(const std::string& t)
{
    const size_t at = t.find(' ');
    return at == t.npos ? ScreenSaid{} : SaidOf(int(ReadNumber(std::string_view(t).substr(0, at))), ReadNumber(std::string_view(t).substr(at + 1)));
}

class FilmScreen {
public:
    // an engine opens for the film (the player's number of it; "": a film of its own). given: what the player says with this open (none: nothing yet); before: what it said last
    const ScreenSaid& Opens(const std::string& film, const std::optional<ScreenSaid>& given, const ScreenSaid& before)
    {
        if (film.empty() || film != m_film) { m_film = film; m_is = given.value_or(before); m_late = false; }
        else if (given) Says(*given);
        return m_is;
    }
    // ... and while it plays. true: it was not known to be without HDR until now
    bool Says(const ScreenSaid& now) { if (now.hdr != 0) return false; const bool had = m_is.hdr != 0; m_is = { 0 }; return had; }
    // the film has no time for HDR: Auto shows it in none any more, whatever the screen says. The user's own On is no matter of this
    void Late() { m_late = true; }
    bool IsLate() const { return m_late; }
private:
    std::string m_film; ScreenSaid m_is; bool m_late = false;
};

}  // namespace pm::display
