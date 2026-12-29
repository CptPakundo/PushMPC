// Module "calls": an engine whose calls come back (base/bounded_calls.h) by itself, with stand-ins: on which thread and in which order they run, who ends that thread, two at once, that nothing
// runs while a film stands still, and what the way over the thread takes (printed: a time on a busy PC judges nothing). Each host's own row has a hanging engine of its kind.
// logic_test runs it on Windows, capture_test on Linux and the Mac (routes/capture/capture.cmake): a program's end is another there.
#include "logic_test.h"
#include "base/bounded_calls.h"
#include "logic/auto/step/patience.h"   // BoundBy
#include "platform/os/exit_first.h"
#include <atomic>
#include <memory>
#include <vector>
#ifdef _WIN32
#include "platform/os/win.h"
#else
#include <csignal>
#include <dlfcn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __GLIBC__
constexpr bool kSaysCode = true;
#else
constexpr bool kSaysCode = false;
#endif
#endif

using namespace pm;
namespace {
struct Engine {
    struct Of { std::mutex lock; std::condition_variable on; bool holds = false, gone = false; std::thread::id ended; };
    std::shared_ptr<Of> of; int last = 0; bool order = true; std::thread::id by;
    explicit Engine(std::shared_ptr<Of> o) : of(std::move(o)) {}
    ~Engine() { const std::lock_guard<std::mutex> lk(of->lock); of->gone = true; of->ended = std::this_thread::get_id(); of->on.notify_all(); }
    void Stand() { std::unique_lock<std::mutex> lk(of->lock); of->on.wait(lk, [&] { return !of->holds; }); }
    void Next(int n) { order = order && n == last + 1; last = n; const auto me = std::this_thread::get_id(); if (by == std::thread::id()) by = me; order = order && by == me; }
};
struct Kept { int n = 0; bool order = false; std::thread::id by; };
using Calls = BoundedCalls<Engine, Kept>;
// a host has to say what whoever watches hears of an engine that does not answer: one that has no word for it does not compile
template <class Time> concept BoundsInSilence = requires(Time t) { step::BoundBy(std::vector<std::string>{}, t); };
static_assert(!std::is_default_constructible_v<BoundedHost> && !std::is_default_constructible_v<BoundedHost::Left> && !BoundsInSilence<std::shared_ptr<step::CallTime>>);
std::unique_ptr<Calls> Make(const std::shared_ptr<Engine::Of>& of, const char* name, double most, std::function<void()> back = {}, std::string* said = nullptr) { return std::make_unique<Calls>(std::make_unique<Engine>(of), BoundedHost{ { name }, [most] { return most; }, {}, [said](const std::string& why, bool ends) { if (said) *said += why + (ends ? ", at its end" : ""); }, std::move(back), {} }); }
int Under()   // what is under way in this process as Windows' helper of its end counts it; elsewhere nothing counts
{
#ifdef _WIN32
    return TheExits().underWay;
#else
    return -1;
#endif
}
struct Asked { Asked() { const ProgramEnd::Work w; } };   // the end was asked for once before, for work that is done
#ifdef _WIN32
constexpr int kAsks = 20;
#else
// a program ends in the usual way with something of ours under way in a library that takes down what it uses at that end. The library came (comes()) after the end was first asked for. -> how it ended
int EndsWith(void (*begins)(void (*comes)(), void (*in)()))
{
    std::fflush(nullptr); const pid_t child = fork();
    if (!child) {
        const Asked before; static std::atomic<bool> gone{ false };
        begins([] { std::atexit([] { gone = true; std::this_thread::sleep_for(std::chrono::milliseconds(3 * ProgramEnd::kWaitMs)); }); },   // its end
               [] { while (!gone) std::this_thread::sleep_for(std::chrono::milliseconds(1)); std::raise(SIGSEGV); }); std::exit(7);
    }
    int how = 0; return child > 0 && waitpid(child, &how, 0) == child ? how : -1;
}
#endif
double CpuMs()   // what this process has had of a processor so far
{
#ifdef _WIN32
    FILETIME a, b, k, u; GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u); const auto ms = [](const FILETIME& t) { return double((uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e4; }; return ms(k) + ms(u);
#else
    rusage r{}; getrusage(RUSAGE_SELF, &r); const auto ms = [](const timeval& t) { return double(t.tv_sec) * 1e3 + double(t.tv_usec) / 1e3; }; return ms(r.ru_utime) + ms(r.ru_stime);
#endif
}
}  // namespace

LOGIC_MODULE(calls)
{
    constexpr double kLong = 60000, kShort = 600;   // the first: a bound for a busy machine, not a judgement
    {   // one thread, not the caller's, in the caller's order, and the end too; the caller has the answer when the call is over
        const auto of = std::make_shared<Engine::Of>(); auto c = Make(of, "orderly", kLong); constexpr int kCalls = 2000; bool each = true;
        for (int i = 1; i <= kCalls; ++i) each = c->Do("next", [i](Engine& e, Kept& k) { e.Next(i); k = { e.last, e.order, e.by }; }) && c->Has().n == i && each;
        const Kept k = c->Has(); c.reset();
        CHECK_MSG(each && k.order && k.by != std::this_thread::get_id() && of->gone && of->ended == k.by, "calls: %d in order %d on one thread that is not the caller's %d, its end there and waited for %d", k.n, int(k.order), int(k.by != std::this_thread::get_id()), int(of->gone && of->ended == k.by));
    }
    {   // two films at once with an engine of the same name: one stands, the other goes on and ends as ever, and the name is away until the standing call is back
        const auto a = std::make_shared<Engine::Of>(), b = std::make_shared<Engine::Of>(); std::atomic<int> back{ 0 }; std::string said; auto one = Make(a, "twins", kShort, [&] { ++back; }, &said), two = Make(b, "twins", kLong); a->holds = true;
        const auto its = std::make_shared<int>(1); double from = MonoMs();
        const bool stands = !one->Do("stand", [](Engine& e, Kept&) { e.Stand(); }, 0, its); const double held = MonoMs() - from; from = MonoMs(); const bool again = !one->Do("next", [](Engine&, Kept&) {}); const double then = MonoMs() - from;
        const int standing = Under(); int others = 0; for (int i = 1; i <= 50; ++i) others += two->Do("next", [i](Engine& e, Kept& k) { e.Next(i); k.n = i; }) && two->Has().n == i;
        from = MonoMs(); one.reset(); const double end = MonoMs() - from; two.reset(); const bool away = EnginesAway::Is("twins");   // a sound one's end says nothing of the other
        CHECK_MSG(stands && again && held >= kShort - 60 && held < 20 * kShort && then < kShort && others == 50 && b->gone, "calls: one stands (%d, %d) for %.0f ms, then %.0f; the other made %d of 50 meanwhile", int(stands), int(again), held, then, others);
        CHECK_MSG(said.rfind("stand has not come back for ", 0) == 0 && said.ends_with(" ms"), "calls: the host heard of it once, and of which call: '%s'", said.c_str());
        { std::unique_lock<std::mutex> lk(a->lock); CHECK_MSG(end < kShort && away && !a->gone && !back && its.use_count() > 1, "calls: the end of the standing one took %.0f ms; away %d, its engine gone %d, what it was lent held %d", end, int(away), int(a->gone), int(its.use_count() > 1));
          a->holds = false; a->on.notify_all(); a->on.wait_for(lk, std::chrono::seconds(20), [&] { return a->gone; }); }
        for (int i = 0; i < 4000 && EnginesAway::Is("twins"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK_MSG(standing == (Under() == 0 ? 1 : -1), "calls: under way while a call stands %d, once it is back %d", standing, Under());
        CHECK_MSG(a->gone && back == 1 && !EnginesAway::Is("twins") && its.use_count() == 1, "calls: back: the engine gone %d, said %d times, away %d, what it was lent let go %d", int(a->gone), int(back), int(EnginesAway::Is("twins")), int(its.use_count() == 1));
    }
#ifdef _WIN32
    {   // an end that was asked for often waits once for what is not done
        wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH); std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tool calls_end"; STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{}; DWORD code = 0;
        const bool runs = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi); if (runs) { WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        const HMODULE lib = LoadLibraryW(L"end_module.dll"); const auto asks = reinterpret_cast<void (*)()>(GetProcAddress(lib, "asks")); CHECK(asks); if (asks) { asks(); FreeLibrary(lib); CHECK_MSG(GetModuleHandleW(L"end_module.dll"), "calls: a library that asked for the program's end was unloaded before it"); }
        CHECK_MSG(runs && code == 7, "calls: a program whose end was asked for %d times ended with %d (8: it waited more than once, or not at all)", kAsks, int(code));
    }
#else
    static constexpr auto stands = [](void (*in)()) { auto c = Make(std::make_shared<Engine::Of>(), "at the end", 50); (void)c->Do("stand", [in](Engine&, Kept&) { in(); }); };
    for (const auto& [what, begins] : std::initializer_list<std::pair<const char*, void (*)(void (*)(), void (*)())>>{
             { "a call stands", [](void (*comes)(), void (*in)()) { comes(); stands(in); } },
             { "a call stands and a library came with the next engine", [](void (*comes)(), void (*in)()) { stands(in); comes(); (void)Make(std::make_shared<Engine::Of>(), "the next", 60000)->Do("next", [](Engine&, Kept&) {}); } },
             { "a library that asked for it was let go of", [](void (*)(), void (*)()) { void* const m = dlopen(PM_END_MODULE, RTLD_NOW | RTLD_LOCAL); const auto asks = m ? reinterpret_cast<void (*)()>(dlsym(m, "asks")) : nullptr; if (!asks) std::_Exit(8); asks(); dlclose(m); } },
             { "short work is not done", [](void (*comes)(), void (*in)()) { comes(); static std::atomic<bool> at{ false }; std::thread([in] { const ProgramEnd::Work w; at = true; in(); }).detach(); while (!at) std::this_thread::yield(); } } }) {
        const int how = EndsWith(begins); CHECK_MSG(how != -1 && WIFEXITED(how) && (WEXITSTATUS(how) == 7 || !kSaysCode), "calls: the program's end while %s: exited %d with %d, signal %d", what, int(WIFEXITED(how)), int(WEXITSTATUS(how)), int(WIFSIGNALED(how) ? WTERMSIG(how) : 0));
    }
#endif
    {   // the end of the program waits for short work, for one that does not come back only half a second, and none begins any more. Nothing else of this program asks for any
        std::atomic<bool> began{ false }; const auto job = [&](int ms) { began = false; std::thread t([&, ms] { const ProgramEnd::Work w; began = true; std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }); while (!began) std::this_thread::yield(); return t; };
        constexpr int kShortMs = 100, kNeverMs = 3 * ProgramEnd::kWaitMs; const auto end = [](bool& all) { const double from = MonoMs(); all = ProgramEnd::Waited(); return MonoMs() - from; };
        std::thread soon = job(kShortMs); const int working = Under(); bool over = false; const double waited = end(over); soon.join(); const int rests = Under();
        std::thread stands = job(kNeverMs); bool done = true; const double held = end(done); stands.join(); ProgramEnd::Begin(); bool may = true; { const ProgramEnd::Work late; may = bool(late); } bool none = false; const double idle = end(none);
        CHECK_MSG(working == (rests == 0 ? 1 : -1), "calls: under way with short work %d, behind it %d", working, rests);
        CHECK_MSG(over && waited < kNeverMs, "calls: the program's end waits for short work: %.0f ms, done %d", waited, int(over));
        CHECK_MSG(!done && held >= ProgramEnd::kWaitMs && held < kNeverMs && !may && none && idle < ProgramEnd::kWaitMs, "calls: the program's end with work that does not come back: waited %.0f ms, done %d; another may begin %d; with none %.0f ms, done %d", held, int(done), int(may), idle, int(none));
    }
    {   // a film that stands still: engines nobody asks take no processor time
        constexpr int kEngines = 8, kRestMs = 1000; std::vector<std::unique_ptr<Calls>> all; const auto of = std::make_shared<Engine::Of>(); for (int i = 0; i < kEngines; ++i) { all.push_back(Make(of, "resting", kLong)); (void)all.back()->Do("next", [](Engine&, Kept&) {}); }
        const double from = CpuMs(); std::this_thread::sleep_for(std::chrono::milliseconds(kRestMs)); const double took = CpuMs() - from;
        printf("calls: %d resting engines: %.0f ms of a processor in %d ms\n", kEngines, took, kRestMs); CHECK_MSG(took < kRestMs / 5.0, "calls: %d resting engines took %.0f ms of a processor in %d ms", kEngines, took, kRestMs);
    }
    for (const int restMs : { 0, 5 }) {   // the way over the thread and without it, in turns; rest: between two pictures the thread sleeps, and has to be woken
        const auto of = std::make_shared<Engine::Of>(); auto c = Make(of, "timed", kLong); Engine plain(std::make_shared<Engine::Of>()); std::vector<double> with, without; const int turns = restMs ? 300 : 2000;
        for (int i = 1; i <= turns; ++i) {
            if (restMs) std::this_thread::sleep_for(std::chrono::milliseconds(restMs));
            double from = MonoMs(); (void)c->Do("next", [i](Engine& e, Kept& k) { e.Next(i); k.n = i; }); with.push_back(MonoMs() - from);
            const std::function<void(Engine&)> f = [i](Engine& e) { e.Next(i); }; from = MonoMs(); f(plain); without.push_back(MonoMs() - from);
        }
        const auto at = [](std::vector<double>& v, double share) { std::sort(v.begin(), v.end()); return v[size_t(share * double(v.size() - 1))] * 1000; };
        printf("calls: a call over the thread %.1f us (the slowest of a hundred %.1f), without it %.2f us; %d in turns, %d ms apart\n", at(with, 0.5), at(with, 0.99), at(without, 0.5), turns, restMs);
    }
}
#ifdef _WIN32
LOGIC_TOOL(calls_end)   // a program that ends with work that is not done, its end asked for kAsks times
{
    (void)argc; (void)argv; static double from = 0;   // main's return; the first end that is asked for runs last
    std::atexit([] { const double took = MonoMs() - from; if (took < ProgramEnd::kWaitMs || took > kAsks * ProgramEnd::kWaitMs / 2) std::_Exit(8); }); for (int i = 1; i < kAsks; ++i) const Asked one;
    static std::atomic<bool> at{ false }; std::thread([] { const ProgramEnd::Work w; at = true; std::this_thread::sleep_for(std::chrono::minutes(1)); }).detach(); while (!at) std::this_thread::yield(); from = MonoMs(); return 7;
}
#endif
