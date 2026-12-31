// platform/core/player_lock.h - the lock a player's own threads take round its Direct3D 11 context, for a host whose core works on the player's device. It stands between the two because
// the core outlives the film's lock (a graph stays warm, mpv makes its filter anew at every seek): the core is given this one, for good, and the player's own is set and taken away behind
// it. The core takes it round its own recordings alone; the host takes it for drawing of its own (Mine) and holds it nowhere else (locked_core.h: a core that does not take it yet).
// It is the last lock of all: whoever has it asks for no other. Windows, as the core.
#pragma once
#ifdef _WIN32
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include "../os/caught.h"
#include "../os/win.h"

namespace pm {

class PlayerLock {
public:
    using Fn = void (*)(void*);
    class Hold {
    public:
        explicit Hold(PlayerLock& l) : m_l(l) { m_l.Take(); }
        ~Hold() { m_l.Give(); }
        Hold(const Hold&) = delete; Hold& operator=(const Hold&) = delete;
    private:
        PlayerLock& m_l;
    };
    // the player's lock from here on; keeps: what the two reach. None: nobody else is at the context, or its device sees to it. Whoever holds the one before ends first
    void Set(Fn lock, Fn unlock, void* its, std::shared_ptr<void> keeps = {})
    {
        const std::lock_guard<std::recursive_mutex> lk(m_mine);
        m_lock = lock && unlock ? lock : nullptr; m_unlock = m_lock ? unlock : nullptr; m_its = its; std::swap(m_keeps, keeps);
    }
    // a Win32 mutex, as VLC and FFmpeg have one; null: none. A handle of our own: the player closes its
    void SetMutex(HANDLE mutex)
    {
        HANDLE ours = nullptr;
        if (!mutex || !DuplicateHandle(GetCurrentProcess(), mutex, GetCurrentProcess(), &ours, 0, FALSE, DUPLICATE_SAME_ACCESS)) return None();
        Set([](void* m) { WaitForSingleObjectEx(m, INFINITE, FALSE); }, [](void* m) { ReleaseMutex(m); }, ours, { ours, [](void* m) { CloseHandle(m); } });
    }
    void None() { Set(nullptr, nullptr, nullptr); }
    // how deep this thread has it, and back to there: for who swallows a fault a driver raised inside the core (graph_open.h): no holder in the core gives anything back then
    int Deep() const { return m_by == GetCurrentThreadId() ? m_deep : 0; }
    void BackTo(int deep) { while (Deep() > deep) Give(); }
    [[nodiscard]] Hold Mine() { return Hold(*this); }
    void Into(PushCoreConfig& c)
    {
        c.lockPlayer = [](void* p) { static_cast<PlayerLock*>(p)->Take(); }; c.unlockPlayer = [](void* p) { static_cast<PlayerLock*>(p)->Give(); }; c.playerLock = this;
    }

private:
    void Take() { m_mine.lock(); m_by = GetCurrentThreadId(); if (m_deep++) return; OnFault::Here() = { [](void* p) { static_cast<PlayerLock*>(p)->BackTo(0); }, this }; if (m_lock) m_lock(m_its); }   // the player's own need not nest
    void Give() { if (!--m_deep) { OnFault::Here() = {}; if (m_unlock) m_unlock(m_its); m_by = 0; } m_mine.unlock(); }
    std::recursive_mutex m_mine; int m_deep = 0; std::atomic<DWORD> m_by{ 0 };   // m_by: the thread that has it
    Fn m_lock = nullptr, m_unlock = nullptr; void* m_its = nullptr; std::shared_ptr<void> m_keeps;
};

}  // namespace pm
#endif
