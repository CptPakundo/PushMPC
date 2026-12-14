// Windows: the bridge's settings store = the one reader and writer every player uses (routes/dshow/src/PushMpcSettings.h).
// Other processes see a change at their own next read; the DirectShow filter re-reads while it plays.
#pragma once
#include "../../routes/dshow/src/PushMpcSettings.h"
#include "settings_requests.h"

namespace pm { namespace app {

struct WinStore {
    using Settings = pm::Settings;
    static Settings Load() { return pm::LoadSettings(); }
    template <class F> static StoreSave Update(F&& fn) { return pm::UpdateSettings(fn); }
    // the property page's own rule: another Neural Rendering strength drops the exact tone / structure
    static void Follow(Settings& now, const Settings& was) { if (now.strength != was.strength) pm::KeepNrExact(now, was); }
};

} }  // namespace pm::app
