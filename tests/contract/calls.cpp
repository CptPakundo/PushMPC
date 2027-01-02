// Module "calls": an engine whose calls come back (base/bounded_calls.h) by itself, with stand-ins: on which thread and in which order they run, who ends that thread, two at once, that nothing
// runs while a film stands still, and what the way over the thread takes (printed: a time on a busy PC judges nothing). Each host's own row has a hanging engine of its kind.
// logic_test runs it on Windows, capture_test on Linux and the Mac (routes/capture/capture.cmake): a program's end is another there.
#include "logic_test.h"
#include "base/bounded_calls.h"
#include "engines/bounded_engine.h"
#include "logic/auto/step/patience.h"   // BoundBy
#include "platform/os/exit_first.h"
#include "platform/os/caught.h"
#include "platform/os/runs_as.h"
#include "platform/os/short_wait.h"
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
    {   // an engine of ours (engines/bounded_engine.h): its open is a call with a time of its own, and one that stands is refused by name; what it is given to keep and the way to its player are let go when it
        // is back and when it is left; a test's word stands ahead of the call it names
        struct Mine { Door door; std::atomic<int>* said; std::shared_ptr<Engine::Of> of; bool Say() { return door.Through([&] { ++*said; }); } ~Mine() { const std::lock_guard<std::mutex> lk(of->lock); of->gone = true; of->on.notify_all(); } };
        using Ours = BoundedEngine<Mine, int>; static std::shared_ptr<Engine::Of> of; of = std::make_shared<Engine::Of>(); of->holds = true; std::atomic<int> said{ 0 }; const auto kept = std::make_shared<int>(1); std::string why, left; bool ends = true;
        static const TestStands test{ [](const char*, const char* call) { if (call != std::string("open")) return; std::unique_lock<std::mutex> lk(of->lock); of->on.wait(lk, [] { return !of->holds; }); }, [](const char*) { return double(kShort); } };
        auto own = std::make_unique<Mine>(); Mine* const at = own.get(); at->said = &said; at->of = of; const bool sound = at->Say();
        auto e = std::make_unique<Ours>(std::vector<std::string>{ "of ours", "its own" }, 24.0, [&](const std::string& w, bool x) { at->door.Shut(); left = w; ends = x; }, std::move(own), 0, 50.0);
        testStands = &test; const double from = MonoMs(); const bool opened = e->Open(why, [](Mine& m, int& k) { k = 1 + m.Say(); }); const double held = MonoMs() - from; e->Keep(kept); std::string no;
        const double asked = MonoMs(); const bool away = Ours::Away("of ours", no) && Ours::Away("its own", no) && MonoMs() - asked < kShort, again = e->Do("push", no, [](Mine&, int&) {}), stands = e->Stands(); e.reset();
        CHECK_MSG(sound && !opened && !again && stands && away && !ends && left.rfind("open has not come back for ", 0) == 0 && why == "it stands (" + left + ")" && no == why && kept.use_count() == 2 && held >= kShort && held < 20 * kShort,
                  "calls: an open of ours that stands: opened %d, asked again %d, away %d, '%s' after %.0f ms, kept %d", int(opened), int(again), int(away), why.c_str(), held, int(kept.use_count()));
        { std::unique_lock<std::mutex> lk(of->lock); of->holds = false; of->on.notify_all(); of->on.wait_for(lk, std::chrono::seconds(20), [&] { return of->gone; }); } for (int i = 0; i < 4000 && EnginesAway::Any(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        testStands = nullptr; CHECK_MSG(said == 1 && kept.use_count() == 1 && !Ours::Away("of ours", no), "calls: back: its player heard it %d times, kept %d, away %d", int(said), int(kept.use_count()), int(EnginesAway::Any()));
    }
    {   // the end of one of ours takes longer than anybody waits for it: whoever opens that engine next waits until it is over, as long as for a call that was left, and has it. One that has more out than its end is refused at once
        struct Mine { std::shared_ptr<Engine::Of> of; ~Mine() { std::unique_lock<std::mutex> lk(of->lock); of->on.wait(lk, [&] { return !of->holds; }); } }; using Ours = BoundedEngine<Mine, int>;
        const auto slow = std::make_shared<Engine::Of>(); slow->holds = true; auto own = std::make_unique<Mine>(); own->of = slow; bool ends = false; { const Ours e({ "ends late" }, 24.0, [&](const std::string&, bool x) { ends = x; }, std::move(own), 0, 50.0); }
        std::string no; const double from = MonoMs(); const bool out = EnginesAway::Is("ends late"), waits = EnginesAway::OnlyEnds("ends late", kLong), given = !EnginesAway::OnlyEnds("ends late", 0);
        EnginesAway::Goes("ends late"); const bool both = Ours::Away("ends late", no) && MonoMs() - from < kShort; EnginesAway::Back("ends late");
        std::thread over([&] { std::this_thread::sleep_for(std::chrono::milliseconds(int(kShort))); const std::lock_guard<std::mutex> lk(slow->lock); slow->holds = false; slow->on.notify_all(); });
        const bool away = Ours::Away("ends late", no); const double held = MonoMs() - from; over.join();
        CHECK_MSG(ends && out && waits && given && both && !away && held >= kShort && held < step::kGoneMs, "calls: an end that is late: left %d, out %d, waited for %d, given up %d, beside a call refused %d, then refused %d after %.0f ms", int(ends), int(out), int(waits), int(given), int(both), int(away), held);
    }
    {   // whoever waits has a word at each look: a no ends the wait long before the bound, and only this thread's last word is asked
        const auto of = std::make_shared<Engine::Of>(); auto c = Make(of, "given up", kLong); int outer = 0, inner = 0; const WhileWaiting word([&](double ms) { ++outer; return ms < kShort; });
        { const WhileWaiting in([&](double) { ++inner; return true; }); (void)c->Do("sleep", [](Engine&, Kept&) { std::this_thread::sleep_for(std::chrono::milliseconds(int(kShort))); }); } const int before = outer; of->holds = true;
        const double from = MonoMs(); const bool stands = !c->Do("stand", [](Engine& e, Kept&) { e.Stand(); }); const double held = MonoMs() - from;
        CHECK_MSG(inner > 0 && !before && stands && c->Away() && held >= kShort - 60 && held < 20 * kShort, "calls: a word that says no: asked %d and %d times, left %d after %.0f ms", inner, before, int(stands), held);
        { const std::lock_guard<std::mutex> lk(of->lock); of->holds = false; of->on.notify_all(); } c.reset(); for (int i = 0; i < 4000 && EnginesAway::Is("given up"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    {   // an end that is left where the host wants to hear nothing of one (endTold): the engine may be opened again at once; the call is under way all the same, so the library it is in stays
        const auto of = std::make_shared<Engine::Of>(); std::string said; BoundedHost h{ { "quiet" }, [] { return double(kShort); }, {}, [&](const std::string& why, bool) { said += why; }, {}, {} }; h.endTold = false; of->holds = true;
        std::make_unique<Calls>(std::make_unique<Engine>(of), std::move(h))->Close([](Engine& e, Kept&) { e.Stand(); }); const int standing = Under(); const std::string names = EnginesAway::Names(); const bool away = EnginesAway::Is("quiet");
        { std::unique_lock<std::mutex> lk(of->lock); of->holds = false; of->on.notify_all(); of->on.wait_for(lk, std::chrono::seconds(20), [&] { return of->gone; }); } for (int i = 0; i < 4000 && EnginesAway::Any(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK_MSG(standing == (Under() == 0 ? 1 : -1) && names.find("quiet") == 0 && !away && said.empty() && of->gone && !EnginesAway::Any(), "calls: a quiet end that is left: under way %d ('%s'), then %d; its engine away %d, said '%s', gone %d", standing, names.c_str(), Under(), int(away), said.c_str(), int(of->gone));
    }
#ifdef _WIN32
    {   // a call runs at the priority of whoever waits for it, each time anew
        auto c = Make(std::make_shared<Engine::Of>(), "urgent", kLong); int as[3] = {}; const HANDLE me = GetCurrentThread(); const int mine = GetThreadPriority(me); int i = 0;
        for (const int p : { THREAD_PRIORITY_ABOVE_NORMAL, THREAD_PRIORITY_HIGHEST, mine }) { SetThreadPriority(me, p); (void)c->Do("priority", [&](Engine&, Kept& k) { k.n = GetThreadPriority(GetCurrentThread()); }); as[i++] = c->Has().n; }
        CHECK_MSG(as[0] == THREAD_PRIORITY_ABOVE_NORMAL && as[1] == THREAD_PRIORITY_HIGHEST && as[2] == mine, "calls: made at the priorities 1, 2 and %d, they ran at %d, %d and %d", mine, as[0], as[1], as[2]);
    }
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
    {   // the short wait of a host that looks again: about its millisecond, never Windows' tick of 15.6. The first one begins anywhere in a tick and says nothing; a busy PC makes some longer, not all.
        // Red without the fine timer only while no program on the PC holds the tick fine (the system's own wait, printed beside it, says so); that nobody goes back to Sleep(1) is check-structure's to see. Elsewhere it is the system's own wait, and how long that takes says how busy the machine is (9.6 ms on a Mac, 12-31): it only may not end early
        constexpr int kWaits = 20; double least = kLong;
#ifdef _WIN32
        constexpr double kMostMs = 15.625 / 2;   // half a tick
#else
        constexpr double kMostMs = kLong;
#endif
        for (int i = 0; i < kWaits; ++i) { const double from = MonoMs(); ShortWait(); if (i) least = std::min(least, MonoMs() - from); }
        double plain = kLong; for (int i = 0; i < kWaits; ++i) { const double from = MonoMs(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); if (i) plain = std::min(plain, MonoMs() - from); }
        printf("calls: a short wait of 1 ms: %.2f ms; the system's own: %.2f\n", least, plain);
        CHECK_MSG(least >= 0.5 && least < kMostMs, "calls: a short wait of 1 ms took %.2f ms at least", least);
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
#ifdef _WIN32
    {   // a driver's fault in a call: the host hears of it once and where it was raised, and nothing of that name is asked any more, neither this engine nor another film's, not even to end. The last row: what fell stays under way in this process
        const auto a = std::make_shared<Engine::Of>(), b = std::make_shared<Engine::Of>(); std::string said, other; auto one = Make(a, "falls", kLong, {}, &said), two = Make(b, "falls", kLong, {}, &other); const double from = MonoMs();
        const bool sound = two->Do("next", [](Engine&, Kept&) {}), fell = !one->Do("raise", [](Engine&, Kept&) { RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr); }) && !one->Do("next", [](Engine&, Kept&) {});
        const double held = MonoMs() - from; const bool also = !two->Do("next", [](Engine&, Kept&) {}); one.reset(); two.reset();
        CHECK_MSG(sound && fell && also && held < kLong && said.rfind("raise raised 0xC0000005 at KERNELBASE.dll+0x", 0) == 0 && other.find("falls raised a fault") != std::string::npos, "calls: a fault: %d %d, the other film's engine %d; '%s', '%s'", int(sound), int(fell), int(also), said.c_str(), other.c_str());
        CHECK_MSG(EnginesAway::Fell("falls") && EnginesAway::Is("falls") && !a->gone && !b->gone, "calls: behind a fault: away for good %d, the engines' ends were run %d and %d", int(EnginesAway::Is("falls")), int(a->gone), int(b->gone));
        // a fault at an end is said, whatever the host wants to hear of ends; and one in the last word to an engine whose call was left ends no program: it is away for good
        const auto raise = [](Engine&, Kept&) { RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr); }; const auto c = std::make_shared<Engine::Of>(), d = std::make_shared<Engine::Of>(); std::string end;
        const auto host = [&](const char* name) { BoundedHost h{ { name }, [] { return double(kShort); }, {}, [&end](const std::string& why, bool) { end += why; }, {}, {} }; h.endTold = false; return h; };
        std::make_unique<Calls>(std::make_unique<Engine>(c), host("ends badly"))->Close(raise); CHECK_MSG(end.rfind("close raised 0xC0000005 at KERNELBASE.dll+0x", 0) == 0 && !EnginesAway::Is("ends badly"), "calls: a fault at a quiet end: '%s', its engine away %d", end.c_str(), int(EnginesAway::Is("ends badly")));
        d->holds = true; { Calls late(std::make_unique<Engine>(d), host("late"), {}, raise); (void)late.Do("stand", [](Engine& e, Kept&) { e.Stand(); }); } { const std::lock_guard<std::mutex> lk(d->lock); d->holds = false; d->on.notify_all(); }
        for (int i = 0; i < 4000 && !EnginesAway::Fell("late"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5)); CHECK_MSG(EnginesAway::Fell("late") && EnginesAway::Is("late") && !d->gone, "calls: a fault in the last word: away for good %d, the engine's end was run %d", int(EnginesAway::Fell("late")), int(d->gone));
    }
    {   // the same in an engine of ours, on its way to the player: whoever shuts the door behind it does not wait
        struct Mine { Door door; }; using Ours = BoundedEngine<Mine, int>; auto own = std::make_unique<Mine>(); Mine* const at = own.get(); std::string left, why, no; const double from = MonoMs();
        Ours e({ "ours falls" }, 24.0, [&](const std::string& w, bool) { at->door.Shut(); left = w; }, std::move(own));
        const bool back = e.Do("say", why, [](Mine& m, int&) { m.door.Through([&] { m.door.Through([] { RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr); }); }); }), away = Ours::Away("ours falls", no); const double held = MonoMs() - from;
        CHECK_MSG(!back && away && at->door.IsShut() && held < kLong && left.rfind("say raised 0xC0000005 at ", 0) == 0 && no.find("raised a fault") != std::string::npos, "calls: a fault behind a door: back %d, away %d, '%s', '%s' after %.0f ms", int(back), int(away), left.c_str(), no.c_str(), held);
    }
#endif
}
#ifdef _WIN32
LOGIC_TOOL(calls_end)   // a program that ends with work that is not done, its end asked for kAsks times
{
    (void)argc; (void)argv; static double from = 0;   // main's return; the first end that is asked for runs last
    std::atexit([] { const double took = MonoMs() - from; if (took < ProgramEnd::kWaitMs || took > kAsks * ProgramEnd::kWaitMs / 2) std::_Exit(8); }); for (int i = 1; i < kAsks; ++i) const Asked one;
    static std::atomic<bool> at{ false }; std::thread([] { const ProgramEnd::Work w; at = true; std::this_thread::sleep_for(std::chrono::minutes(1)); }).detach(); while (!at) std::this_thread::yield(); from = MonoMs(); return 7;
}
#endif
