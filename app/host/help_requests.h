// The Help tab's requests (bridge.h), from the pieces the filter's About page uses too (platform/os/diagnostics.h).
//   help.copy      the diagnostics, scrubbed, on the clipboard and beside the logs: {"copied"}
//   help.logs      opens the log folder: {"opened"}
//   help.defaults  every setting of the page at its default: {"changed": how many were not}
#pragma once
#include "../../platform/os/diagnostics.h"
#include "../../platform/store/registry.h"   // SettingsKey
#include "settings_requests.h"
#include <shellapi.h>

namespace pm { namespace app {

inline std::wstring LogFolder() { const std::wstring d = DataPath(L"logs"); std::error_code e; std::filesystem::create_directories(d, e); return d; }
inline Reply HelpCopy(const JValue&)
{
    SYSTEMTIME t; GetLocalTime(&t); const std::wstring dir = LogFolder();
    const std::wstring text = Anonymise(std::wstring(names::kProductName) + L" diagnostics " + ReadUpdateInfo().installed + L"\r\n" + diag::Screens() + L"\r\n[Settings]\r\n" + diag::RegDump(HKEY_CURRENT_USER, SettingsKey()) + diag::NewestLog(dir, L"*.log"));
    return { std::format("{{\"copied\":{}}}", diag::SaveAndCopy(nullptr, dir + std::format(L"\\diagnostics-{:04}{:02}{:02}-{:02}{:02}{:02}-app.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond), text)) };
}
inline Reply HelpLogs(const JValue&) { return { std::format("{{\"opened\":{}}}", INT_PTR(ShellExecuteW(nullptr, L"open", LogFolder().c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > HINSTANCE_ERROR) }; }
template <class Store, class Acts = NoActs> Reply HelpDefaults(const JValue&)
{
    int changed = 0;
    for (int i = 0; i < settings::kCount; ++i) if (OnPage(settings::kTable[i])) {
        const Reply r = WriteRow<Store>(i, settings::kTable[i].def);
        if (r.error) return r;
        if (r.data.find("\"changed\":true") != std::string::npos) { ++changed; Acts::After(i, Store::Load()); }
    }
    return { std::format("{{\"changed\":{}}}", changed) };
}

} }  // namespace pm::app
