// Module "calls": an engine whose calls come back (base/bounded_calls.h) by itself, with stand-ins: on which thread and in which order they run, who ends that thread, two at once, that nothing
// runs while a film stands still, and what the way over the thread takes (printed: a time on a busy PC judges nothing). Each host's own row has a hanging engine of its kind.
#include "logic_test.h"
#include "base/bounded_calls.h"
#include <atomic>
#include <memory>
#include <vector>
#ifdef _WIN32
#include "platform/os/win.h"
#else
#include <sys/resource.h>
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
std::unique_ptr<Calls> Make(const std::shared_ptr<Engine::Of>& of, const char* name, double most, std::function<void()> back = {}) { return std::make_unique<Calls>(std::make_unique<Engine>(of), BoundedHost{ { name }, [most] { return most; }, {}, {}, std::move(back), {} }); }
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
        const auto a = std::make_shared<Engine::Of>(), b = std::make_shared<Engine::Of>(); std::atomic<int> back{ 0 }; auto one = Make(a, "twins", kShort, [&] { ++back; }), two = Make(b, "twins", kLong); a->holds = true;
        const auto its = std::make_shared<int>(1); double from = MonoMs();
        const bool stands = !one->Do("stand", [](Engine& e, Kept&) { e.Stand(); }, 0, its); const double held = MonoMs() - from; from = MonoMs(); const bool again = !one->Do("next", [](Engine&, Kept&) {}); const double then = MonoMs() - from;
        int others = 0; for (int i = 1; i <= 50; ++i) others += two->Do("next", [i](Engine& e, Kept& k) { e.Next(i); k.n = i; }) && two->Has().n == i;
        from = MonoMs(); one.reset(); const double end = MonoMs() - from; two.reset(); const bool away = EnginesAway::Is("twins");   // a sound one's end says nothing of the other
        CHECK_MSG(stands && again && held >= kShort - 60 && held < 20 * kShort && then < kShort && others == 50 && b->gone, "calls: one stands (%d, %d) for %.0f ms, then %.0f; the other made %d of 50 meanwhile", int(stands), int(again), held, then, others);
        { std::unique_lock<std::mutex> lk(a->lock); CHECK_MSG(end < kShort && away && !a->gone && !back && its.use_count() > 1, "calls: the end of the standing one took %.0f ms; away %d, its engine gone %d, what it was lent held %d", end, int(away), int(a->gone), int(its.use_count() > 1));
          a->holds = false; a->on.notify_all(); a->on.wait_for(lk, std::chrono::seconds(20), [&] { return a->gone; }); }
        for (int i = 0; i < 4000 && EnginesAway::Is("twins"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK_MSG(a->gone && back == 1 && !EnginesAway::Is("twins") && its.use_count() == 1, "calls: back: the engine gone %d, said %d times, away %d, what it was lent let go %d", int(a->gone), int(back), int(EnginesAway::Is("twins")), int(its.use_count() == 1));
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
