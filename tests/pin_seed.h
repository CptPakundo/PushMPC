// A stored calibration pick for tests of the pin (platform/display/hdr_pin_host.h): one made-up screen, in the run's own registry root.
// Refused in the default root and in a copy of it: a player's screen host follows what is chosen there, down to a driver's settings.
// Never the user's root, never a real screen or driver: tests/support/own_world.cpp, WinPinSource and WinHostSource see to it for every suite.
#pragma once
#include "../platform/display/hdr_host.h"
#ifdef _WIN32
inline bool OwnSettings()   // a root of this run's own, with no choice of a user in it
{
    return pm::Root() != pm::names::kRegRoot && RegGetValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"VrrSwitch", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND;
}
inline bool SeedPick(const wchar_t* mode, const pm::hdr::ScreenId& screen, const char* profile)
{
    if (!OwnSettings()) return false;
    pm::hdr::PinStore st; st.pairings.push_back({ { screen }, profile, 1, "" });
    return RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"HdrPin", REG_SZ, mode, DWORD((wcslen(mode) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS && pm::hdr::WritePinStore(st);
}
inline void DropPick() { if (pm::Root() != pm::names::kRegRoot) for (const wchar_t* v : { L"HdrPin", L"HdrPinStore" }) RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), v); }
#endif
