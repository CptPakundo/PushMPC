// Windows: the bridge's settings store = the one reader and writer every player uses (filter/src/PushMpcSettings.h), under
// the app's writer mutex. Other processes see a change at their own next read; the DirectShow filter re-reads while it plays.
#pragma once
#include "../../filter/src/PushMpcSettings.h"
#include "settings_requests.h"

namespace pm { namespace app {

struct WinStore {
    using Settings = pm::Settings;
    static Settings Load() { return pm::LoadSettings(); }
    static bool Save(const Settings& s) { return pm::SaveSettings(s); }
    // the property page's own rule: another Neural Rendering strength drops the exact tone / structure
    static void Follow(Settings& now, const Settings& was) { if (now.strength != was.strength) pm::KeepNrExact(now, was); }
    class Lock {
        static constexpr DWORD kWaitMs = 2000;   // a save takes milliseconds: longer means a stuck writer, the page says so
        HANDLE h = CreateMutexW(nullptr, FALSE, pm::ScopedName(names::kSettingsWriteMutexWin).c_str());
        DWORD r = h ? WaitForSingleObject(h, kWaitMs) : WAIT_FAILED;
    public:
        Lock() = default; Lock(const Lock&) = delete; Lock& operator=(const Lock&) = delete;
        ~Lock() { if (held()) ReleaseMutex(h); if (h) CloseHandle(h); }
        bool held() const { return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED; }
    };
};

} }  // namespace pm::app
