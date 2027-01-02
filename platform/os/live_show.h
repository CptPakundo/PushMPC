// The player's one writer of what it plays: New at another video, Say whenever something may have changed (from any of its threads, as often as it
// likes: a file is written only when a word differs), Stop when the video ends. The last change outlives a Stop: a player that builds its filters
// again at every seek keeps it. What was told not to run (Lacks) is the engine's that told it: New, Again and Stop forget it, and whoever opens next tells its own. The same facts are the status text's: `box` (status_box.h) gives it as a picture to a player that draws it. A video that starts also asks for the automatic update check (updates.h). The file goes with the object, or with the process.
#pragma once
#include <chrono>
#include <mutex>
#include <optional>
#include <utility>
#include "../../logic/settings/settings_table.h"
#include "../../logic/status/live.h"
#include "live_table.h"
#include "status_box.h"
#include "updates.h"
#if defined(__APPLE__) || defined(__ANDROID__)
#include <stdlib.h>   // getprogname
#elif !defined(_WIN32)
#include <errno.h>    // program_invocation_short_name
#endif

namespace pm { namespace live {

inline std::string Program()   // this player's program, as players.json's proc names it
{
#ifdef _WIN32
    wchar_t p[MAX_PATH] = {}; GetModuleFileNameW(nullptr, p, MAX_PATH);
    return stored::Bytes(std::filesystem::path(p).stem().wstring());
#elif defined(__APPLE__) || defined(__ANDROID__)
    return getprogname();
#else
    return program_invocation_short_name;
#endif
}

class Showing {
public:
    void New() { const std::lock_guard<std::mutex> l(m_lock); m_said.reset(); m_lacks.clear(); m_teller.New(); box.New(); }
    void Again() { const std::lock_guard<std::mutex> l(m_lock); m_lacks.clear(); }   // the engine opens again in the same video: another setting, a seek
    bool Say(const Facts& f, OsdWhy why = OsdWhy::None, const std::wstring& note = {})   // true = news (status_now.h Take)
    {
        const std::lock_guard<std::mutex> l(m_lock);
        m_said = f;
        return Tell(why, note);
    }
    // the player's own video output shows an ordinary video in HDR, enlarges it (Auto: not, or nobody knows), and what of it was switched on and does not run there (why empty: nothing): what
    // the engine in front of it cannot know. As often as the player likes
    // eyes: why it does not draw Colour vision assist (lack.h; "": it does, or nobody can tell)
    void Output(bool hdr, Upscaler scaler = Upscaler::Auto, const Lack& lack = {}, const char* eyes = "")
    {
        const std::lock_guard<std::mutex> l(m_lock); Of now{ hdr, scaler, lack }; m_eyes = eyes;
        if (!(now == std::exchange(m_output, now)) && m_said) Tell(OsdWhy::None, {});
    }
    // ... and whether the user asked for the assist, which that output alone draws: then the app hears that nobody does. As often as the player likes, too
    void Eyes(bool asked)
    {
        const char* why = ""; if (asked) { const std::lock_guard<std::mutex> l(m_lock); why = m_eyes; }
        Lacks({ settings::kTable[settings::kRow_colourVision].key, why });
    }
    // a setting that does not run in this film, or runs again (why empty). As often as the player likes, behind the open's New or Again, before the first Say too
    void Lacks(const Lack& l)
    {
        const std::lock_guard<std::mutex> g(m_lock); if (Takes(m_lacks, l) && m_said) Tell(OsdWhy::None, {});
    }
    // the film's screen in variable refresh, from the player's screen host (platform/display/hdr_host.h Film). As often as the player likes
    void Screen(const vrr::FilmWord& w)
    {
        const std::lock_guard<std::mutex> l(m_lock);
        if (!(w == std::exchange(m_film, w)) && m_said) Tell(OsdWhy::None, {});
    }
    void Stop() { box.Stop(); const std::lock_guard<std::mutex> l(m_lock); m_slot.reset(); m_said.reset(); m_lacks.clear(); m_film = {}; m_teller.Again(); }

private:
    bool Tell(OsdWhy why, const std::wstring& note)
    {
        Facts f = *m_said; f.st.hdr |= m_output.hdr; f.lacks.insert(f.lacks.end(), m_lacks.begin(), m_lacks.end()); if (!m_output.lack.why.empty()) f.lacks.push_back(m_output.lack);
        if (f.outside.film = m_film; m_film.refused) f.lacks.push_back({ settings::kTable[settings::kRow_vrrSwitch].key, "refused" });
        if (!f.st.sr && m_output.scaler != Upscaler::Auto) { f.st.sr = true; f.st.srMethod = m_output.scaler; f.st.srLevel = 0; }
        WithoutEngine(f);
        const bool news = m_teller.Say(f, why, note);
        box.Told(m_teller.Status(), news);
        return news;
    }
    std::mutex m_lock; std::optional<Slot> m_slot;
    std::vector<Lack> m_lacks; std::optional<Facts> m_said;   // what the engine said last
    struct Of { bool hdr = false; Upscaler scaler = Upscaler::Auto; Lack lack; bool operator==(const Of&) const = default; } m_output; const char* m_eyes = "";   // what the output adds
    vrr::FilmWord m_film;
    Teller m_teller{ Program(), [this](const std::string& t) { if (!m_slot) { m_slot.emplace(); AskUpdate(); } m_slot->Put(t); },
                     [] { return int64_t(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()); } };
public:
    StatusBox box;   // last: its thread ends first
};

} }  // namespace pm::live
