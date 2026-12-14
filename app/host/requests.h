// Every request the page can make: the ONE table (bridge.h serves it). A new page adds its rows here.
#pragma once
#include "hdrpin_requests.h"
#include "pins_win.h"
#include "policy_requests.h"
#include "store_win.h"

namespace pm { namespace app {

using Store = WinStore;   // Linux and macOS: their settings.ini store, same shape
using Pins = WinPins;       // a system that ties profiles to screens itself has no such rows
inline constexpr Request kRequests[] = {
    { "settings.read", SettingsRead<Store> },
    { "settings.write", SettingsWrite<Store> },
    { "hdrpin.read", HdrPinRead<Store, Pins> },
    { "hdrpin.change", HdrPinChange<Store, Pins> },
    { "policy.read", PolicyRead<Store> },
    { "policy.save", PolicySave },
    { "policy.remove", PolicyRemove },
};

} }  // namespace pm::app
