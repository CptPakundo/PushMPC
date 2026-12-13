// One writer at a time for what PushMPC stores: StoreSave says what a write did; on Windows a WriterLock is the cross-process
// lock of one store, and UpdateStored is load -> change -> save -> read back under it. Users: the settings
// (routes/dshow/src/PushMpcSettings.h UpdateSettings) and the HDR calibration pins (platform/display/hdr_profile.h UpdatePinStore).
#pragma once

namespace pm {

enum class StoreSave { Ok, Unchanged, Busy, Failed };   // Busy = another writer kept the lock; Failed = not written, or not kept and undone

}  // namespace pm

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "../../engine/include/pushmpc/pm_root.h"

namespace pm {

// names::k...MutexWin, scoped to the registry root: a run on another root never waits for this one
class WriterLock {
    static constexpr DWORD kWaitMs = 2000;   // a save takes milliseconds: longer means a stuck writer, the caller says so
    HANDLE h;
    DWORD r;
public:
    explicit WriterLock(const wchar_t* name) : h(CreateMutexW(nullptr, FALSE, ScopedName(name).c_str())), r(h ? WaitForSingleObject(h, kWaitMs) : WAIT_FAILED) {}
    WriterLock(const WriterLock&) = delete; WriterLock& operator=(const WriterLock&) = delete;
    ~WriterLock() { if (held()) ReleaseMutex(h); if (h) CloseHandle(h); }
    bool held() const { return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED; }
};

// fn changes the value as stored NOW, so it must set only what its user changed; nothing is written when it changed nothing
template <class Load, class Save, class F> StoreSave UpdateStored(const wchar_t* lockName, Load load, Save save, F&& fn)
{
    const WriterLock lock(lockName);
    if (!lock.held()) return StoreSave::Busy;
    const auto was = load();
    auto now = was;
    fn(now);
    if (now == was) return StoreSave::Unchanged;
    if (!save(now)) return StoreSave::Failed;
    if (load() == now) return StoreSave::Ok;
    save(was);
    return StoreSave::Failed;
}

}  // namespace pm
#endif
