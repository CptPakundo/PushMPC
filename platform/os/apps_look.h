// Whether Windows is set to light for apps, the setting a web view reports as prefers-color-scheme
#pragma once
#include "win.h"
namespace pm { namespace os {
inline bool AppsAreLight()
{
    DWORD light = 1, n = sizeof light;   // not there: light, as Windows itself takes it
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &n);
    return light != 0;
}
}}
