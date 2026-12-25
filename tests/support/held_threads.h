// tests/support/held_threads.h: threads that get no turn, as on a full PC, without any load: from its making on every other thread of this process stands still, and a new one waits at its
// beginning, until this goes, or a clock of its own lets them go (late: whoever waited for one of them). Windows with MSVC
#pragma once
#if defined(_MSC_VER)
#define PM_HELD_THREADS 1
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace pm::test {
inline std::atomic<bool> gNewOnesWait{ false };
inline void NTAPI AtThreadStart(PVOID, DWORD why, PVOID) { while (why == DLL_THREAD_ATTACH && gNewOnesWait) ::Sleep(1); }

class HeldThreads {
public:
    explicit HeldThreads(int mostMs) : clock_([this, mostMs] { std::unique_lock<std::mutex> lk(m_); if (!go_.wait_for(lk, std::chrono::milliseconds(mostMs), [&] { return ended_; })) { late_ = true; release(); } })
    {
        const DWORD me = GetCurrentThreadId(), clock = GetThreadId(clock_.native_handle()); const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 e{ sizeof(e) };
        const std::lock_guard<std::mutex> lk(m_); gNewOnesWait = true;
        // all of them are found first and stopped then: one that stands may have the heap's lock, and who asked for memory between two stops would stand with it, m_ in hand, the clock behind it
        for (BOOL is = Thread32First(all, &e); is; is = Thread32Next(all, &e)) if (e.th32OwnerProcessID == GetCurrentProcessId() && e.th32ThreadID != me && e.th32ThreadID != clock)
            if (const HANDLE t = OpenThread(THREAD_SUSPEND_RESUME, FALSE, e.th32ThreadID)) held_.push_back(t);
        CloseHandle(all); stood_ = held_.size(); for (const HANDLE t : held_) SuspendThread(t);
    }
    ~HeldThreads() { { const std::lock_guard<std::mutex> lk(m_); ended_ = true; release(); } go_.notify_all(); clock_.join(); }
    HeldThreads(const HeldThreads&) = delete; HeldThreads& operator=(const HeldThreads&) = delete;
    size_t stood() const { return stood_; }
    bool late() { const std::lock_guard<std::mutex> lk(m_); return late_; }
private:
    void release() { gNewOnesWait = false; for (const HANDLE t : held_) { ResumeThread(t); CloseHandle(t); } held_.clear(); }   // m_ held
    std::mutex m_; std::condition_variable go_; bool ended_ = false, late_ = false; std::vector<HANDLE> held_; size_t stood_ = 0;
    std::thread clock_;   // last: it uses the others
};
}  // namespace pm::test

// Windows calls what stands in this section at each thread's start
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:pm_test_at_thread_start")
#pragma const_seg(push, ".CRT$XLM")
extern "C" __declspec(selectany) const PIMAGE_TLS_CALLBACK pm_test_at_thread_start = pm::test::AtThreadStart;
#pragma const_seg(pop)
#endif
