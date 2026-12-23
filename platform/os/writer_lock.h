// One writer at a time for what PushMPC stores: StoreSave says what a write did; a WriterLock is the cross-process lock of one store
// (Windows: a named mutex; elsewhere: flock on a lock file beside the store), and UpdateStored is load -> change -> save -> read back
// under it. Users: the settings (platform/store/registry.h UpdateSettings, platform/store/ini.h Update) and the HDR calibration
// pins (platform/display/hdr_profile.h UpdatePinStore), the user presets (platform/store/policy_files.h StoreLock), the records of what
// is lent from the system (platform/os/crash_store.h Turn).
#pragma once

namespace pm {

enum class StoreSave { Ok, Unchanged, Busy, Failed };   // Busy = another writer kept the lock; Failed = not written, or not kept and undone

}  // namespace pm

#ifdef _WIN32
#include "win.h"   // windows.h lean, without min / max
#include "../../engine/include/pushmpc/pm_root.h"

namespace pm {

// names::k...MutexWin, scoped to the registry root: a run on another root never waits for this one
class WriterLock {
    HANDLE h;
    DWORD r;
public:
    static constexpr DWORD kWaitMs = 2000;   // a save takes milliseconds: longer means a stuck writer, the caller says so
    explicit WriterLock(const wchar_t* name, DWORD waitMs = kWaitMs) : h(CreateMutexW(nullptr, FALSE, ScopedName(name).c_str())), r(h ? WaitForSingleObject(h, waitMs) : WAIT_FAILED) {}
    WriterLock(const WriterLock&) = delete; WriterLock& operator=(const WriterLock&) = delete;
    ~WriterLock() { if (held()) ReleaseMutex(h); if (h) CloseHandle(h); }
    bool held() const { return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED; }
};

}  // namespace pm
#else
#include <chrono>
#include <thread>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pm {

// the lock file's path (beside the store it guards, never the store: a save replaces that file); the same wait as on Windows
class WriterLock {
    static constexpr int kWaitMs = 2000, kStepMs = 10;
    int fd;
    bool h = false;
public:
    explicit WriterLock(const char* path) : fd(::open(path, O_RDWR | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR))
    {
        for (int ms = 0; fd >= 0 && !(h = ::flock(fd, LOCK_EX | LOCK_NB) == 0) && ms < kWaitMs; ms += kStepMs) std::this_thread::sleep_for(std::chrono::milliseconds(kStepMs));
    }
    WriterLock(const WriterLock&) = delete; WriterLock& operator=(const WriterLock&) = delete;
    ~WriterLock() { if (h) ::flock(fd, LOCK_UN); if (fd >= 0) ::close(fd); }
    bool held() const { return h; }
};

}  // namespace pm
#endif

namespace pm {

// fn changes the value as stored NOW, so it must set only what its user changed; nothing is written when it changed nothing
template <class Name, class Load, class Save, class F> StoreSave UpdateStored(Name lockName, Load load, Save save, F&& fn)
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
