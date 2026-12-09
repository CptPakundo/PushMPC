// Every request the page can make: the ONE table (bridge.h serves it). A new page adds its rows here.
#pragma once
#include "store_win.h"

namespace pm { namespace app {

using Store = WinStore;   // Linux and macOS: their settings.ini store, same shape
inline constexpr Request kRequests[] = {
    { "settings.read", SettingsRead<Store> },
    { "settings.write", SettingsWrite<Store> },
};

} }  // namespace pm::app
