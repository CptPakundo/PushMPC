// platform/store/settings_watch.h - what the user sets while a film plays: the settings read again as often as the MPC filter's Auto loop does (one tick a
// second, settingsReadTicks), on every system. Every route that keeps a film open asks it; what a change then does is platform/core/change_over.h WayOf.
#pragma once
#include <chrono>
#include <functional>
#include <string>
#include <utility>
#include "../../logic/auto/step/window.h"
#include "../../logic/settings/settings.h"
#include "system_store.h"

namespace pm {

template <class T> class ChangeWatch {   // T: what is read
public:
    void Start(const T& s) { m_last = s; m_at = Clock::now(); }
    template <class Read> bool Look(Read&& read)   // true once per change
    {
        constexpr std::chrono::seconds kTick{ 1 };
        const auto now = Clock::now();
        if (now - m_at < kTick * step::kParams.settingsReadTicks) return false;
        m_at = now;
        T s = read();
        if (s == m_last) return false;
        m_last = std::move(s);
        return true;
    }
    const T& Last() const { return m_last; }
private:
    using Clock = std::chrono::steady_clock;
    T m_last;
    Clock::time_point m_at{};
};
// a change counts where an engine or a decision reads it; what only the status text shows (EnginePart) is in Last() and opens nothing again
class SettingsWatch : public ChangeWatch<Settings> {
public:
    template <class Read> bool Look(Read&& read) { const Settings was = EnginePart(Last()); return ChangeWatch::Look(std::forward<Read>(read)) && !(EnginePart(Last()) == was); }
};

// the same for an engine without pushcore: what this system's store holds of a player route's settings (kRouteCount: Enable alone), own(name) = the host's
// own word for one ("" = not given). Changed: the engine opens again
class StoredWatch {
public:
    using Own = std::function<std::string(const char*)>;
    explicit StoredWatch(RouteId route, Own own = [](const char*) { return std::string(); }) : m_route(route), m_own(std::move(own)) { m_watch.Start(Stored()); }
    bool Changed() { return m_watch.Look([this] { return Stored(); }); }
    const Settings& Last() const { return m_watch.Last(); }
private:
    Settings Stored() const
    {
        Settings s = m_route == kRouteCount ? Settings{} : ForRoute(store::StoredSettings(m_route), m_route);
        s.enable = store::Enabled(m_route, m_own);
        return s;
    }
    RouteId m_route;
    Own m_own;
    SettingsWatch m_watch;
};

}  // namespace pm
