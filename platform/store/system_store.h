// This system's own store of the settings, the one place that picks it: on Windows the registry by its one reader (registry.h
// LoadSettings: typed values, D18; it binds the user's Auto policy set itself), elsewhere settings.ini (ini.h) with the policy set
// bound (policy_files.h Bind). route: the player route, for what it says of a row itself (settings.json routes[].defaults, byOption).
// Every route reads its stored rows here (K6: Kodi and VLC too, without a route's own header).
#pragma once
#include <string>
#include "../../base/env.h"   // the one environment reader
#include "../../logic/settings/route_tells.h"
#include "../../logic/settings/stored.h"
#include "policy_files.h"
#include "ini.h"
#ifdef _WIN32
#include "registry.h"
#endif

namespace pm::store {

inline std::string SettingsIni() { return ini::ResolveSettingsIni(pm_env_str("XDG_CONFIG_HOME"), pm_env_str("HOME")); }   // off Windows: this user's settings.ini
#ifdef _WIN32
inline Settings StoredSettings(RouteId route = kRouteCount) { return LoadSettings(stored::kRegistryTyped, route); }
#else
inline Settings StoredSettings(RouteId route = kRouteCount) { policy_files::Bind(); return ini::Load([] { return ini::Current(SettingsIni()); }, route); }   // one read per load
#endif
// the set as the app shows and changes it: read as it was written, and the ONE writer of this system (registry.h UpdateSettings, ini.h Update)
#ifdef _WIN32
inline Settings SavedSettings() { return LoadSettings(); }
template <class F> StoreSave UpdateSavedSettings(F&& fn) { return UpdateSettings(fn); }
#else
inline Settings SavedSettings() { return StoredSettings(); }
template <class F> StoreSave UpdateSavedSettings(F&& fn) { policy_files::Bind(); return ini::Update(SettingsIni(), fn); }
#endif
// the one Enable gate (stored.h Enabled) on this system's store: opt(name) = the host's own word ("" = not given)
template <class Opt> bool Enabled(RouteId route, Opt&& opt) { return stored::Enabled([](RouteId r) { return StoredSettings(r); }, opt, route); }
inline bool Enabled(RouteId route) { return Enabled(route, [](const char*) { return std::string(); }); }
// the stored settings that player route does not take (route_tells.h), in the host's log: every host whose engine is not pushcore asks once per open
template <class Log> void TellRoute(RouteId route, Log&& log, unsigned answers = 0) { pm::TellRoute(StoredSettings(), route, log, answers); }

} // namespace pm::store
