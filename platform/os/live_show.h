// The player's one writer of what it plays: New at another video, Say whenever something may have changed (from any of its threads, as often as it
// likes: a file is written only when a word differs), Stop when the video ends. The last change outlives a Stop: a player that builds its filters
// again at every seek keeps it. A video that starts also asks for the automatic update check (updates.h). The file goes with the object, or with the process.
#pragma once
#include <chrono>
#include <mutex>
#include <optional>
#include "../../logic/status/live.h"
#include "live_table.h"
#include "updates.h"
#ifdef __APPLE__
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
#elif defined(__APPLE__)
    return getprogname();
#else
    return program_invocation_short_name;
#endif
}

class Showing {
public:
    void New() { const std::lock_guard<std::mutex> l(m_lock); m_teller.New(); }
    void Say(const Facts& f, OsdWhy why = OsdWhy::None, const std::wstring& note = {}) { const std::lock_guard<std::mutex> l(m_lock); m_teller.Say(f, why, note); }
    void Stop() { const std::lock_guard<std::mutex> l(m_lock); m_slot.reset(); m_teller.Again(); }

private:
    std::mutex m_lock; std::optional<Slot> m_slot;
    Teller m_teller{ Program(), [this](const std::string& t) { if (!m_slot) { m_slot.emplace(); AskUpdate(); } m_slot->Put(t); },
                     [] { return int64_t(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()); } };
};

} }  // namespace pm::live
