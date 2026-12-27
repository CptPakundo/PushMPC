// One writer at a time for what PushMPC stores: StoreSave says what a write did; a WriterLock is the cross-process lock of one store
// (Windows: a named mutex; elsewhere: a lock on a file beside the store), and UpdateStored is load -> change -> save -> read back
// under it. Users: the settings (platform/store/registry.h UpdateSettings, platform/store/ini.h Update) and the HDR calibration
// pins (platform/display/hdr_profile.h UpdatePinStore), the user presets (platform/store/policy_files.h StoreLock), the records of what
// is lent from the system (platform/os/crash_store.h Turn).
#pragma once
#include <cstdint>

namespace pm {

enum class StoreSave { Ok, Unchanged, Busy, Failed };   // Busy = the lock was not had: another writer kept it, or it cannot be had there; Failed = not written, or not kept and undone

// One try for a lock: it is had; another has it, so the next try may have it; it cannot be had there however long one waits (a file system without locks)
enum class LockTry { Had, Taken, Never };
// tries until it is had, waitMs at most by the clock (a sleep may take far longer than it was asked for). True: had
template <class Try, class NowMs, class SleepMs> bool WaitForLock(Try&& once, double waitMs, NowMs&& now, SleepMs&& sleep)
{
    constexpr int kStepMs = 10;
    for (const double from = now();; sleep(kStepMs)) if (const LockTry t = once(); t != LockTry::Taken || now() - from >= waitMs) return t == LockTry::Had;
}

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
    static constexpr uint32_t kWaitMs = 2000;   // a save takes milliseconds: longer means a stuck writer, the caller says so
    explicit WriterLock(const wchar_t* name, uint32_t waitMs = kWaitMs) : h(CreateMutexW(nullptr, FALSE, ScopedName(name).c_str())), r(h ? WaitForSingleObject(h, waitMs) : WAIT_FAILED) {}
    WriterLock(const WriterLock&) = delete; WriterLock& operator=(const WriterLock&) = delete;
    ~WriterLock() { if (held()) ReleaseMutex(h); if (h) CloseHandle(h); }
    bool held() const { return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED; }
};

}  // namespace pm
#else
#include <cerrno>
#include <chrono>
#include <thread>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../base/clock.h"

namespace pm {

// the lock file's path (beside the store it guards, never the store: a save replaces that file); the same wait as on Windows. flock, and where the file system refuses it (as
// Android's shared storage does, which Kodi lives on: seen on the emulator, where nothing was ever stored without the second one) the lock of fcntl that belongs to the open file as flock's does. A file system answers all writers alike. Only for a
// store that lives where the player puts it: the app's own locks lie in its own folders (live_table.h, main.cpp). Linux says EAGAIN for a lock another has; EACCES is a refusal
class WriterLock {
    int fd;
    bool h = false;
    static bool taken() { return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR; }
    bool whole(short type) const   // the file's lock by fcntl: struct flock and flock64 both begin with type and whence (0: the start), and all else of the whole file is 0
    {
#if defined(__linux__) && defined(F_OFD_SETLK)
        alignas(int64_t) const short l[32] = { type }; return ::fcntl(fd, F_OFD_SETLK, l) == 0;
#else
        (void)type; errno = ENOSYS; return false;
#endif
    }
    LockTry once() const { return ::flock(fd, LOCK_EX | LOCK_NB) == 0 ? LockTry::Had : taken() ? LockTry::Taken : whole(F_WRLCK) ? LockTry::Had : taken() ? LockTry::Taken : LockTry::Never; }
public:
    static constexpr uint32_t kWaitMs = 2000;
    explicit WriterLock(const char* path, uint32_t waitMs = kWaitMs) : fd(::open(path, O_RDWR | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR))
    {
        h = fd >= 0 && WaitForLock([this] { return once(); }, waitMs, MonoMs, [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); });
    }
    WriterLock(const WriterLock&) = delete; WriterLock& operator=(const WriterLock&) = delete;
    ~WriterLock() { if (h && ::flock(fd, LOCK_UN) != 0) whole(F_UNLCK); if (fd >= 0) ::close(fd); }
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
