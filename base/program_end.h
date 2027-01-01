// The end of a program while a thread of ours is still at work in a library or a driver. A program runs the ends it was asked for from the newest to the oldest, and a library asks for its own when it
// loads. So ours is asked for anew each time there is such a thread, and runs before those of every library there was by then. The player's own is over by then, its main has returned. Two things can be
// under way:
//   Work, short work on a thread of its own: the end waits for it, kWaitMs at most, and none begins any more.
//   A call that does not come back (who: their names), or work that is not done by then. Windows ends every other thread before a library's own end runs. Elsewhere they run on while the libraries they
//   are in take down what they use (ncnn at mpv's end: a segmentation fault), so the program ends there and then, with the code it was ending with.
// In a DLL on Windows all this comes when the other threads are gone already: work that was under way is not done any more, and the end has waited its half second for nothing. What helps there is an end
// that runs before the libraries' own, where one of them would wait for a thread that is gone: platform/os/exit_first.h, which counts the same two things (UnderWay).
// It runs as often as it was asked for: it looks each time for what stands, and waits once. The library that asks stays loaded until then: its thread is in it, and so is this end.
// Test: tests/contract/calls.cpp
#pragma once
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace pm {

// platform/os/exit_first.h, which this folder may not include: who asks for the end includes it, or does not link. The second one: so many things more are under way in the process (Windows)
inline void StayLoaded(const void* inside);
inline void UnderWay(int by);

class ProgramEnd {
public:
    static constexpr int kWaitMs = 500;   // the last run for the card's memory took 3 to 95 ms
    // the host's log, for the one line that an end at once leaves
    static void Tell(void (*log)(const std::string&)) { Now().log = log; }
    static void Ask(std::string (*who)()) { Now().who = who; Ask(); }
    // for work that comes later: from the program's end on Begun says so, before the libraries there are now end
    static void Ask()
    {
#ifdef __GLIBC__
        void (*const ends)(int, void*) = [](int code, void*) { Ends(code); };
#else
        void (*const ends)() = [] { Ends(0); };   // the Mac does not say the code here
#endif
        static const bool stays = (StayLoaded(reinterpret_cast<const void*>(ends)), true); (void)stays;
#ifdef __GLIBC__
        (void)on_exit(ends, nullptr);
#else
        (void)std::atexit(ends);
#endif
    }
    static bool Begun() { return Now().begun; }
    class Work {
    public:
        Work() : m_may((Begun() ? void() : Ask(), ++Now().work, !Begun())) { if (m_may) UnderWay(1); else --Now().work; }
        ~Work() { if (m_may) --Now().work, UnderWay(-1); }
        Work(const Work&) = delete; Work& operator=(const Work&) = delete;
        explicit operator bool() const { return m_may; }   // false: the end has begun, it is not to be done
    private:
        const bool m_may;
    };
    // from here on no work begins
    static void Begin() { Now().begun = true; }
    // the work under way is done; false: not in kWaitMs
    static bool Waited()
    {
        const All& a = Now();
        for (const auto from = std::chrono::steady_clock::now(); a.work;) {
            if (std::chrono::steady_clock::now() - from >= std::chrono::milliseconds(kWaitMs)) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }
private:
    struct All { std::atomic<bool> begun{ false }, waited{ false }; std::atomic<int> work{ 0 }; std::atomic<std::string (*)()> who{ nullptr }; std::atomic<void (*)(const std::string&)> log{ nullptr }; };   // no lock: a thread that is gone could have it
    static All& Now() { static All* a = new All(); return *a; }   // never destroyed: a call may come back after the statics
    static void Ends(int code)
    {
        Begin(); const bool done = Now().waited.exchange(true) || Waited();
#ifdef _WIN32
        (void)done; (void)code;
#else
        std::string (*const who)() = Now().who; std::string names = who ? who() : ""; if (!done) names += names.empty() ? "short work" : ", short work"; if (names.empty()) return;
        const std::string line = "the program ends while a call still stands (" + names + "): it leaves at once, without the ends of the libraries";
        if (void (*const log)(const std::string&) = Now().log) log(line);
        std::fprintf(stderr, "PushMPC: %s\n", line.c_str());
        std::fflush(nullptr); std::_Exit(code);
#endif
    }
};

}  // namespace pm
