// The one screen host of a player on Windows: one screen watcher (hdr_watch.h), and the two that act on what it sees: the HDR calibration
// pin (hdr_pin_host.h) and HDR10+ Gaming (logic/hdr/tier_host.h). Every Windows host uses it as is:
//   host = pm::hdr::ScreenHost::Open(log, stays)   at every engine open; the same one for the whole process. null = neither has anything to do:
//                                                  no thread, nothing runs. stays: it lives to the process end (an engine that outlives a stream)
//   host->Playing(mine, tier, findWindow)          what plays, as often as the caller likes; it plays until the caller's pointer (mine) goes
//   host->On(window), host->Why()                  any thread: the pin's numbers and word; why a title goes out as it does
// The last owner of one that does not stay hands its pointer to a detached thread to drop it, so a close never waits for a display call; a
// screen held in HDR10+ Gaming is given back there. An engine's end lets its title go: given back when that has settled (tier_host.h).
// A player that ends before either, or is killed: its helper gives the screen back (keeper.h, hdr_lent.h), else the next player start.
#pragma once
#include "hdr_pin_host.h"

#ifdef _WIN32
#include "../../logic/hdr/tier_host.h"
#include "../os/keeper.h"
#include "../store/settings_watch.h"
#include "hdr_lent.h"

namespace pm::hdr {

using WindowRect = std::function<std::optional<display::Rect>()>;
// Where the window find() names is now; asked again for another window once that one is hidden or gone.
inline WindowRect RectOf(HWND (*find)())
{
    return [find, wnd = HWND()]() mutable { if (!wnd || !IsWindowVisible(wnd)) wnd = find(); return RectNow(wnd); };
}

// The user's half of the decision (tier.h Policy); the gate stays as tier.h has it: no setting opens it.
inline Policy GamingPolicy() { Policy p; p.gamingSetting = LoadSettings().hdr10PlusGaming != 0; return p; }

// What the host takes from the PC; a stand-in in the contract.
struct HostSource {
    std::function<std::shared_ptr<void>(DisplayWatcher::Hear)> watch;   // the screen events, until the returned handle goes
    PinSource pin;
    WindowRect (*window)(HWND (*)()) = RectOf;
    std::function<std::optional<TierHost::Os>()> tier;                  // empty: no HDR10+ Gaming in this run; asked on the watcher's thread (a driver's start takes its time)
    std::function<int64_t()> now = [] { return int64_t(GetTickCount64()); };
};
// This PC; a run in a settings root of its own (pm_root.h: a test, a trial) sees no screen and no driver.
inline HostSource WinHostSource()
{
    HostSource s; s.pin = WinPinSource();
    if (Root() != names::kRegRoot) {
        s.watch = [](DisplayWatcher::Hear h) -> std::shared_ptr<void> { h.screens(DisplayWatcher::Seen::Start, {}); return std::make_shared<int>(0); };
        return s;
    }
    s.watch = [](DisplayWatcher::Hear h) -> std::shared_ptr<void> { auto w = std::make_shared<DisplayWatcher>(); w->Start(std::move(h)); return w; };
    s.tier = []() -> std::optional<TierHost::Os> {
        const auto records = LentRecords();
        if (!records) return std::nullopt;   // no place for the record of the mode to put back: never switched
        records->keep = [] { return keeper::Watch(UpdaterPath(), keeper::kArg); };
        return TierHost::Os{ std::make_shared<NvapiBackend>(), records, GetCurrentProcessId(), OwnStartTime(), ProcessAlive, GamingPolicy };
    };
    return s;
}

struct Title { TitleTier tier; WindowRect window; };

class ScreenHost {
public:

    static std::shared_ptr<ScreenHost> Open(DisplayWatcher::Log log, bool stays, HostSource source = WinHostSource())
    {
        static auto& live = *new std::weak_ptr<ScreenHost>;     // neither is destroyed: no thread is joined at the process end
        static auto& kept = *new std::shared_ptr<ScreenHost>;
        std::lock_guard<std::mutex> lk(Turn());
        auto h = live.lock();
        const bool pin = !(h && h->m_pinOn) && ScreenPin::Wanted(), tier = bool(source.tier);
        if (!h) {
            if (!pin && !tier) return nullptr;
            h = std::shared_ptr<ScreenHost>(new ScreenHost(std::move(log), std::move(source)), [](ScreenHost* p) { std::lock_guard<std::mutex> lk(Turn()); delete p; });
            live = h;
            h->m_askPin = pin;
            h->m_watch = h->m_source.watch({ h->m_log, [p = h.get()](DisplayWatcher::Seen s, const std::vector<ActiveDisplay>& a) { p->Screens(s, a); },
                                             [p = h.get()](const TierRecord& r) { return p->m_tier ? p->m_tier->RouteNote(r) : std::string(); },
                                             [p = h.get()] { p->Tick(); }, [p = h.get()](bool asleep) { p->Power(asleep); } });
        }
        else if (pin) h->m_askPin = true;
        if (stays && !kept) {
            kept = h;   // and so does the module its thread runs in
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&RectNow), &self);
        }
        return h;
    }
    ~ScreenHost()
    {
        m_watch.reset();   // its thread has ended: nothing below runs twice
        if (m_tier) m_tier->Close(m_source.now());
    }
    PinView On(HWND player) const { return m_pin.On(player); }
    void Playing(std::shared_ptr<Title>& mine, TitleTier tier, HWND (*find)())
    {
        if (mine && mine->tier == tier) return;
        m_log(std::string("screens: a title plays: ") + TitleText(tier));
        std::shared_ptr<Title> t(new Title{ tier, m_source.window(find) }, [log = m_log](Title* p) { log(std::string("screens: the title ends: ") + TitleText(p->tier)); delete p; });
        { std::lock_guard<std::mutex> lk(m_lock); m_titles.push_back(t); }
        mine = std::move(t);
    }
    std::optional<Reason> Why() const { std::lock_guard<std::mutex> lk(m_lock); return m_tier ? m_tier->Why() : std::nullopt; }

private:
    ScreenHost(DisplayWatcher::Log log, HostSource source) : m_log(std::move(log)), m_source(std::move(source)), m_pin(m_log, m_source.pin) { m_set.Start(LoadSettings()); }
    static std::mutex& Turn() { static auto& m = *new std::mutex; return m; }   // one is gone before the next one starts: they would write the same records
    // ---- the watcher's thread ----
    void Screens(DisplayWatcher::Seen seen, const std::vector<ActiveDisplay>& active)
    {
        if (seen == DisplayWatcher::Seen::Start && m_source.tier)
            if (auto os = m_source.tier()) { auto t = std::make_unique<TierHost>(std::move(*os), m_log); std::lock_guard<std::mutex> lk(m_lock); m_tier = std::move(t); }
        if (m_pinOn) m_pin.Event(seen);
        TakePin();
        if (m_tier) m_tier->Screens({ active.begin(), active.end() }, m_source.now());
    }
    void Tick()
    {
        UserSet();
        TakePin();
        if (!m_tier) return;
        std::shared_ptr<Title> t;   // the newest one still playing
        { std::lock_guard<std::mutex> lk(m_lock); while (!m_titles.empty() && !(t = m_titles.back().lock())) m_titles.pop_back(); }
        m_tier->See(t ? std::optional<TitleTier>(t->tier) : std::nullopt, t ? t->window() : std::nullopt, m_source.now());
    }
    void UserSet()   // the user's choice while a player runs counts as at a player's start
    {
        const int was = m_set.Last().hdrPin;
        if (!m_set.Look([] { return LoadSettings(); })) return;
        if (m_tier) m_tier->Changed(m_source.now());
        if (m_set.Last().hdrPin == was) return;
        if (m_pinOn) m_pin.Event(DisplayWatcher::Seen::Start);
        else if (ScreenPin::Wanted()) m_askPin = true;
    }
    void Power(bool asleep) { if (m_tier) asleep ? m_tier->Sleep(m_source.now()) : m_tier->Wake(m_source.now()); }
    void TakePin() { if (m_askPin.exchange(false) && !m_pinOn.exchange(true)) m_pin.Event(DisplayWatcher::Seen::Start); }   // a pick stored after the player's start is taken too

    DisplayWatcher::Log m_log; HostSource m_source;
    SettingsWatch m_set;
    ScreenPin m_pin; std::atomic<bool> m_askPin{ false }, m_pinOn{ false };
    mutable std::mutex m_lock;
    std::unique_ptr<TierHost> m_tier;                 // made once, on the watcher's thread; another thread asks under the lock
    std::vector<std::weak_ptr<Title>> m_titles;
    std::shared_ptr<void> m_watch;
};

// The light of the screen a player window is on: what Windows reports (read = false: light holds it already), the pinned calibration's own numbers over it
inline PinView ScreenLight(HWND player, const ScreenHost* host, display::OutputLuminance& light, bool read = true)
{
    if (read) light = display::ReadOutputLuminance(MonitorFromWindow(player, MONITOR_DEFAULTTONEAREST));
    const PinView v = host ? host->On(player) : PinView{};
    if (v.peakNits > 0) { light.peakNits = v.peakNits; light.minNits = v.minNits; light.fullFrameNits = (std::min)(light.fullFrameNits, v.peakNits); }
    return v;
}

}  // namespace pm::hdr
#endif
