// The app's signal that a record of platform/os/live_table.h came, changed or went: the system wakes it, nothing is looked at by the clock.
// f runs on a thread of this object (or of the system's pool), once or more per change: it hands over to the window's thread, which lists anew.
// The watch is set when the constructor returns, so a List after it misses nothing; after the destructor f runs no more.
#pragma once
#include <functional>
#include "live_table.h"
#if defined(_WIN32)
#include <atomic>
#else
#include <poll.h>
#include <thread>
#if defined(__linux__)
#include <sys/inotify.h>
#else
#include <sys/event.h>
#endif
#endif

namespace pm { namespace live {

class Watch {
public:
    Watch(const Watch&) = delete; Watch& operator=(const Watch&) = delete;
#if defined(_WIN32)
    explicit Watch(std::function<void()> f) : m_f(std::move(f))
    {
        std::error_code e; std::filesystem::create_directories(Folder(), e);
        m_change = FindFirstChangeNotificationW(Folder().c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
        if (m_change == INVALID_HANDLE_VALUE) return;
        m_wait = CreateThreadpoolWait([](PTP_CALLBACK_INSTANCE, void* p, PTP_WAIT w, TP_WAIT_RESULT) {
            Watch& me = *static_cast<Watch*>(p);
            if (me.m_end) return;
            FindNextChangeNotification(me.m_change); SetThreadpoolWait(w, me.m_change, nullptr);   // before f: a change during it counts
            me.m_f();
        }, this, nullptr);
        if (m_wait) SetThreadpoolWait(m_wait, m_change, nullptr);
    }
    ~Watch()
    {
        m_end = true;
        for (int i = 0; m_wait && i < 2; ++i) { SetThreadpoolWait(m_wait, nullptr, nullptr); WaitForThreadpoolWaitCallbacks(m_wait, TRUE); }   // twice: a call under way may have set it again
        if (m_wait) CloseThreadpoolWait(m_wait);
        if (m_change != INVALID_HANDLE_VALUE) FindCloseChangeNotification(m_change);
    }

private:
    std::function<void()> m_f; std::atomic<bool> m_end{ false };
    HANDLE m_change = INVALID_HANDLE_VALUE; PTP_WAIT m_wait = nullptr;
#else
    explicit Watch(std::function<void()> f) : m_f(std::move(f))
    {
        std::error_code e; std::filesystem::create_directories(Folder(), e);
        if (::pipe(m_end) != 0) return;
        Set();
        m_thread = std::thread([this] { while (Wait()) m_f(); });
    }
    ~Watch()
    {
        if (m_thread.joinable()) { if (::write(m_end[1], "", 1) < 0) {} m_thread.join(); }
        Drop();
        for (const int x : m_end) if (x >= 0) ::close(x);
    }

private:
    std::function<void()> m_f; std::thread m_thread;
    int m_end[2] = { -1, -1 }, m_fd = -1;
#if defined(__linux__)
    void Set() { m_fd = ::inotify_init1(IN_CLOEXEC); ::inotify_add_watch(m_fd, Folder().c_str(), IN_MODIFY | IN_CLOSE_WRITE | IN_CREATE | IN_DELETE); }   // a killed player's file: IN_CLOSE_WRITE
    void Drop() { if (m_fd >= 0) ::close(m_fd); }
    bool Wait()
    {
        pollfd p[] = { { m_fd, POLLIN, 0 }, { m_end[0], POLLIN, 0 } };
        if (::poll(p, 2, -1) < 0 || p[1].revents) return false;
        char b[4096]; return ::read(m_fd, b, sizeof(b)) > 0;
    }
#else
    std::vector<int> m_open;   // the folder and every file in it: a folder alone does not tell of a write or a lock that went
    void Set()
    {
        m_fd = ::kqueue();
        struct kevent e; EV_SET(&e, m_end[0], EVFILT_READ, EV_ADD, 0, 0, nullptr); ::kevent(m_fd, &e, 1, nullptr, 0, nullptr);
        Files();
    }
    void Files()
    {
        std::vector<std::filesystem::path> at{ Folder() }; std::error_code e;
        for (std::filesystem::directory_iterator i(Folder(), e), end; !e && i != end; i.increment(e)) at.push_back(i->path());
        std::vector<int> now;
        for (const auto& p : at) {
            const int f = ::open(p.c_str(), O_EVTONLY | O_CLOEXEC);
            if (f < 0) continue;
            struct kevent k; EV_SET(&k, f, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_DELETE | NOTE_FUNLOCK, 0, nullptr); ::kevent(m_fd, &k, 1, nullptr, 0, nullptr);
            now.push_back(f);
        }
        std::swap(now, m_open);
        for (const int f : now) ::close(f);
    }
    void Drop() { for (const int f : m_open) ::close(f); if (m_fd >= 0) ::close(m_fd); }
    bool Wait()
    {
        struct kevent e;
        if (::kevent(m_fd, nullptr, 0, &e, 1, nullptr) < 1 || int(e.ident) == m_end[0]) return false;
        Files();
        return true;
    }
#endif
#endif
};

} }  // namespace pm::live
