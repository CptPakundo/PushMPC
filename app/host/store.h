// The bridge's settings store = this system's own, by the one reader and writer every player uses (platform/store/system_store.h).
// Other processes see a change at their own next read; the DirectShow filter re-reads while it plays.
#pragma once
#include "../../logic/auto/plan_types.h"   // Display
#include "../../platform/store/system_store.h"
#ifdef _WIN32
#include "../../platform/display/screen_look.h"
#include "../../platform/gpu/adapter.h"
#include "../../platform/store/measured_gpu.h"
#endif
#include "settings_requests.h"

namespace pm { namespace app {

struct HostStore {
    using Settings = pm::Settings;
    static Settings Load() { return store::SavedSettings(); }
    // the player's measured GPU when one has played, else the first hardware adapter (Setup's pick; capability bits not known).
    // Linux and macOS have no reader of either yet: no name, not measured (every choice is offered)
    static AppGpu Gpu() {
#ifdef _WIN32
        if (const auto m = LoadMeasuredGpu()) return { m->name, m->family, true, m->available };
        const GpuAdapter a = FirstGpu();
        return { a.name, a.family, false };
#else
        return {};
#endif
    }
    // the main screen as it is now
    static Display Screen()
    {
#ifdef _WIN32
        return LookAtScreen(nullptr).d;
#else
        return {};
#endif
    }
    template <class F> static StoreSave Update(F&& fn) { return store::UpdateSavedSettings(fn); }
    // the property page's own rule: another Neural Rendering strength drops the exact tone / structure
    static void Follow(Settings& now, const Settings& was) { if (now.strength != was.strength) pm::KeepNrExact(now, was); }
};

} }  // namespace pm::app
