// A stored calibration pick for tests of the pin (platform/display/hdr_pin_host.h): one made-up screen, in the run's own registry root.
// Never the user's root, never a real screen or driver: tests/support/own_world.cpp, WinPinSource and WinHostSource see to it for every suite.
#pragma once
#include "../platform/display/hdr_host.h"
#ifdef _WIN32
inline bool SeedPick(const wchar_t* mode, const pm::hdr::ScreenId& screen, const char* profile)
{
    pm::hdr::PinStore st; st.pairings.push_back({ { screen }, profile, 1, "" });
    return RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"HdrPin", REG_SZ, mode, DWORD((wcslen(mode) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS && pm::hdr::WritePinStore(st);
}
inline void DropPick() { for (const wchar_t* v : { L"HdrPin", L"HdrPinStore" }) RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), v); }
#endif
