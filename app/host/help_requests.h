// The Help card's requests (bridge.h), from the pieces the filter's About page uses too (platform/os/diagnostics.h), on every system.
//   help.copy      the diagnostics, scrubbed, on the clipboard and beside the logs: {"copied"}
//   help.logs      opens the log folder: {"opened"}
//   help.defaults  every setting of the page at its default: {"changed": how many were not}
#pragma once
#include "settings_requests.h"
#include <chrono>
#include "../../logic/components/release_list.h"   // InstalledRelease
#include "../../platform/os/diagnostics.h"
#include "../../platform/os/open.h"
#include "../../platform/store/log_folder.h"
#ifdef _WIN32
#include "../../platform/store/registry.h"   // SettingsKey
#else
#include "../../platform/store/system_store.h"   // SettingsIni
#include "platform.h"
#endif

namespace pm { namespace app {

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

template <class Host> Reply HelpCopy(const JValue&)
{
    const std::filesystem::path dir = store::LogFolder();
#ifdef _WIN32
    const std::wstring stored = diag::RegDump(HKEY_CURRENT_USER, SettingsKey());
#else
    const std::wstring stored = stored::Wide(ini::Text(store::SettingsIni())) + L"\n";
#endif
    std::wstring text = Anonymise(std::wstring(names::kProductName) + L" diagnostics " + stored::Wide(InstalledRelease(Host::Root())) + L"\r\n" + diag::Screens() + L"\r\n[Settings]\r\n" + stored + diag::NewestLog(dir, L"*.log"));
    const std::time_t now = std::time(nullptr); std::tm t{}; char name[64];
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t); std::erase(text, L'\r');
#endif
    std::strftime(name, sizeof name, "diagnostics-%Y%m%d-%H%M%S-app.txt", &t);
#ifdef _WIN32
    const bool copied = diag::SaveAndCopy(nullptr, (dir / name).wstring(), text);
#else
    diag::Save(dir / name, text); const bool copied = os::Copy(stored::Bytes(text));
#endif
    return { std::format("{{\"copied\":{}}}", copied) };
}
inline Reply HelpLogs(const JValue&) { return { std::format("{{\"opened\":{}}}", OpenForUser(stored::Text(store::LogFolder()))) }; }

} }  // namespace pm::app
