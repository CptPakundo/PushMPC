// The HDR calibration pin in a player (rule: logic/hdr/profile_pin.h; Windows calls: hdr_profile.h; the screens: the display model,
// logic/display/identity.h). Its player is the screen host (hdr_host.h), which hands it the watcher's events; only an Off mode or no
// stored pick leaves it out (Wanted).
// Writes happen on player start and when a screen joins, for every connected screen with a pick (a window moved later then
// finds its screen right already); never mid-play. The setting, the store and the screens are read inside the store's lock:
// several players take turns, and the second one finds the work done. Closing the player changes nothing in Windows (the
// user's choice "fix Windows too"); the way back is UndoAllPins (the page's button, the uninstaller).
#pragma once
#include "hdr_profile.h"

#ifdef _WIN32
#include <memory>
#include "../store/registry.h"   // the setting, read at every event

namespace pm::hdr {

struct PinView { PinWord word = PinWord::None; double peakNits = 0, minNits = 0; };   // 0 = no pinned number: DXGI's as today

inline std::optional<display::Rect> RectNow(HWND w)
{
    RECT r = {};
    if (!w || !GetWindowRect(w, &r)) return std::nullopt;
    return display::Rect{ r.left, r.top, r.right, r.bottom };
}

// What the pin asks of Windows: the screens as they are now. A stand-in in the contract.
struct PinSource {
    using Use = std::function<void(std::vector<display::DisplayFacts>, const PinOs&)>;
    std::function<void(const Use&)> screens;
};
// This PC's screens; none for a run in a settings root of its own (pm_root.h: a test, a trial): it never reads or sets them.
inline PinSource WinPinSource()
{
    if (Root() != names::kRegRoot) return { [](const PinSource::Use& use) { PinOs none; none.profiles = [] { return std::vector<Profile>(); }; use({}, none); } };
    return { [](const PinSource::Use& use) {
                 const auto live = ReadActiveDisplays();
                 std::vector<display::DisplayFacts> facts;
                 for (const auto& a : live) facts.push_back(a.facts);
                 use(std::move(facts), WinPinOs(live)); } };
}

class ScreenPin {
public:
    ScreenPin(DisplayWatcher::Log log, PinSource source) : m_log(std::move(log)), m_source(std::move(source)) {}
    static bool Wanted() { PinStore st; return Mode() != PinMode::Off && !(LoadPinStore(st) && st.pairings.empty()); }
    // The screen the window is on (largest overlap; no window, off every screen, or a cloned desktop = not known).
    PinView On(HWND player) const
    {
        const auto r = RectNow(player);
        std::lock_guard<std::mutex> lk(m_lock);
        const auto i = display::ScreenOf(r, m_facts);
        if (!i || !m_facts[*i].hdrOn || m_done[*i].from == NumbersFrom::Os) return {};
        return { WordOf(m_done[*i]), m_done[*i].peakNits, m_done[*i].minNits };
    }
    void Event(DisplayWatcher::Seen seen)   // the watcher's thread
    {
        const PinEvent ev = seen == DisplayWatcher::Seen::Start ? PinEvent::PlayerStart : seen == DisplayWatcher::Seen::Joined ? PinEvent::ScreenAppears : PinEvent::MidPlay;
        const PinSave saved = UpdatePinStore([&](PinStore& st) {
            std::vector<std::vector<ScreenId>> same;  // the stored "same screen" sets (a TV's inputs)
            for (const auto& p : st.pairings) same.push_back(p.aliases);
            bool changed = false;
            m_source.screens([&](std::vector<display::DisplayFacts> facts, const PinOs& os) {   // inside the lock: a screen may have gone while it waited
                auto done = PinOnEvent(Mode(), ev, display::Resolve(facts, same), st, os, changed);
                std::string line = "HDR calibration pin:";
                for (size_t i = 0; i < done.size(); ++i)
                    line += " screen " + std::to_string(i + 1) + " " + (done[i].act == PinAct::Write ? done[i].inPlace ? "set in Windows" : "NOT set in Windows" : *done[i].why ? done[i].why : "off") + ";";
                m_log(line);
                std::lock_guard<std::mutex> lk(m_lock);
                m_facts = std::move(facts); m_done = std::move(done);
            });
            return changed;
        });
        if (saved != PinSave::Ok && saved != PinSave::Unchanged) m_log(std::string("HDR calibration pin: the stored choices were ") + (saved == PinSave::Reset ? "damaged and were reset" : saved == PinSave::Busy ? "busy (another player)" : "not saved"));
    }

private:
    static PinMode Mode() { return PinMode(LoadSettings().hdrPin); }
    DisplayWatcher::Log m_log; PinSource m_source;
    mutable std::mutex m_lock;
    std::vector<display::DisplayFacts> m_facts; std::vector<PinDecision> m_done;   // the last event's screens and decisions, same order
};

}  // namespace pm::hdr
#endif
