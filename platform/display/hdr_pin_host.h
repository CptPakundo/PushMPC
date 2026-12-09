// The HDR calibration pin's one host object (rule: logic/hdr/profile_pin.h; Windows calls: hdr_profile.h; the screens:
// the display model, logic/display/identity.h). Every Windows host that knows its player window uses it as is:
//   start:  pin = pm::hdr::ScreenPin::Start(mode, log);   null = Off or no pick stored: no thread, nothing runs
//   any time, any thread:  pin->On(window)   the numbers and the status word for the screen that window is on
//   player closes:  hand the pointer to a detached thread to drop it, so the close never waits for a display call
// Writes happen on player start and when a screen joins, for every connected screen with a pick (a window moved later then
// finds its screen right already); never mid-play. The setting, the store and the screens are read inside the store's lock:
// several players take turns, and the second one finds the work done. Closing the player changes nothing in Windows (the
// user's choice "fix Windows too"); the way back is UndoAllPins (the page's button, the uninstaller).
#pragma once
#include "hdr_profile.h"

#ifdef _WIN32
#include <memory>

namespace pm::hdr {

struct PinView { PinWord word = PinWord::None; double peakNits = 0, minNits = 0; };   // 0 = no pinned number: DXGI's as today

class ScreenPin {
public:
    using Mode = std::function<PinMode()>;   // the setting, read at every event
    static std::shared_ptr<ScreenPin> Start(Mode mode, DisplayWatcher::Log log)
    {
        PinStore st;
        if (mode() == PinMode::Off || (LoadPinStore(st) && st.pairings.empty())) return nullptr;
        auto p = std::shared_ptr<ScreenPin>(new ScreenPin);
        p->m_mode = std::move(mode); p->m_log = std::move(log);
        p->m_watch.Start({}, [](const TierRecord&) { return DisplayState{}; }, TitleTier::Hdr10, {}, [self = p.get()](DisplayWatcher::Seen s) { self->Event(s); });
        return p;
    }
    // The screen the window is on (largest overlap; no window, off every screen, or a cloned desktop = not known).
    PinView On(HWND player) const
    {
        RECT r = {};
        if (!player || !GetWindowRect(player, &r)) return {};
        std::lock_guard<std::mutex> lk(m_lock);
        const auto i = display::ScreenOf(display::Rect{ r.left, r.top, r.right, r.bottom }, m_facts);
        if (!i || !m_facts[*i].hdrOn || m_done[*i].from == NumbersFrom::Os) return {};
        return { WordOf(m_done[*i]), m_done[*i].peakNits, m_done[*i].minNits };
    }

private:
    ScreenPin() = default;
    void Event(DisplayWatcher::Seen seen)   // watcher thread
    {
        const PinEvent ev = seen == DisplayWatcher::Seen::Start ? PinEvent::PlayerStart : seen == DisplayWatcher::Seen::Joined ? PinEvent::ScreenAppears : PinEvent::MidPlay;
        const PinSave saved = UpdatePinStore([&](PinStore& st) {
            const auto live = ReadActiveDisplays();   // inside the lock: a screen may have gone while it waited
            std::vector<display::DisplayFacts> facts;
            for (const auto& a : live) facts.push_back(a.facts);
            std::vector<std::vector<ScreenId>> same;  // the stored "same screen" sets (a TV's inputs)
            for (const auto& p : st.pairings) same.push_back(p.aliases);
            bool changed = false;
            auto done = PinOnEvent(m_mode(), ev, display::Resolve(facts, same), st, WinPinOs(live), changed);
            std::string line = "HDR calibration pin:";
            for (size_t i = 0; i < done.size(); ++i)
                line += " screen " + std::to_string(i + 1) + " " + (done[i].act == PinAct::Write ? done[i].inPlace ? "set in Windows" : "NOT set in Windows" : *done[i].why ? done[i].why : "off") + ";";
            m_log(line);
            std::lock_guard<std::mutex> lk(m_lock);
            m_facts = std::move(facts); m_done = std::move(done);
            return changed;
        });
        if (saved != PinSave::Ok && saved != PinSave::Unchanged) m_log(std::string("HDR calibration pin: the stored choices were ") + (saved == PinSave::Reset ? "damaged and were reset" : saved == PinSave::Busy ? "busy (another player)" : "not saved"));
    }

    Mode m_mode; DisplayWatcher::Log m_log;
    mutable std::mutex m_lock;
    std::vector<display::DisplayFacts> m_facts; std::vector<PinDecision> m_done;   // the last event's screens and decisions, same order
    DisplayWatcher m_watch;   // last: its thread ends before the rest goes
};

}  // namespace pm::hdr
#endif
