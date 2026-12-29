// Module "core_account": contract of platform/core/core_account.h, the one reader of the core's time account for every host: the same pictures give the same
// figures whatever the host's way of asking. A made-up core hands the samples out; no GPU.
#include "logic_test.h"
#include "platform/core/core_account.h"
#include "platform/os/load_look.h"
#include <semaphore>

namespace {
constexpr int64_t kSecond = 1000;   // of the host's clock here
std::vector<PushCoreGpuTiming> gMade; size_t gGiven = 0, gReady = 0;
int Give(PushCore*, PushCoreGpuTiming* to, uint32_t size, uint32_t capacity, uint32_t* n)
{
    for (*n = 0; *n < capacity && gGiven < gReady; ++gGiven) pmGiveAt(to, size, (*n)++, &gMade[gGiven], sizeof gMade[0]);
    return PUSHCORE_OK;
}
int Figures(PushCore*, uint32_t, PushCoreAccountSum* sum, PushCoreElementCost* rows, uint32_t size, uint32_t capacity, uint32_t* n)
{
    auto s = pmSized<PushCoreAccountSum>(); s.pictures = 480; s.state = pm::measure::kResting; s.untimed = 2; s.busyMsP50 = 7; s.busyMsP95 = 8; s.spanMsP50 = 9; pmGive(sum, &s, sizeof s);
    const PushCoreElementCost made[] = { { sizeof(PushCoreElementCost), pm::measure::element::Sr, 0, 480, 5, 6, 1, 1, 0 }, { sizeof(PushCoreElementCost), pm::measure::element::Account, 1, 480, 0.02, 0.03, 1, 0, 0 } };
    for (*n = 0; *n < capacity && *n < 2; ++*n) pmGiveAt(rows, size, *n, &made[*n], sizeof made[0]);
    return PUSHCORE_OK;
}
// what the card's counters say at each look, given out only when the test lets it
struct SlowProbe : pm::platform::ILoadProbe {
    pm::platform::FakeLoadProbe fake{ 10 }; std::vector<double> others; size_t at = 0; std::binary_semaphore* go = nullptr;
    pm::measure::LoadSnapshot snapshot() override { if (go) go->acquire(); fake.run(1, pm::measure::Engine::k3D, 0.5, others[at++]); return fake.snapshot(); }
};
// what a host handed over
std::string gTold;
int Told(PushCore*, const PushCoreAccountNote* x, uint32_t size, uint32_t n)
{
    if (size == sizeof *x) for (uint32_t i = 0; i < n; ++i) gTold += std::to_string(x[i].element) + "/" + std::to_string(x[i].state) + "/" + std::to_string(x[i].to100ns - x[i].from100ns) + " ";
    return PUSHCORE_OK;
}
std::string Ms(double v) { return v < 0 ? "-" : std::to_string(std::llround(v * 1000)); }
}  // namespace

LOGIC_MODULE(core_account) {
    PushCoreApi api{}; api.takeGpuTimings = Give; api.account = Figures;
    PushCore* const core = reinterpret_cast<PushCore*>(&gMade);
    // 24 pictures a second for a minute, an upscaler that gets dearer; a picture in ten without an account
    for (uint64_t i = 0; i < 1440; ++i) gMade.push_back({ .structSize = sizeof(PushCoreGpuTiming), .pairMultiplier = 4, .sourceFrameId = i + 1, .srMs = 2 + double(i) / 1000, .fgBatchMs = i % 2 ? 6.0 : -1, .nrMs = -1, .videoHdrMs = -1,
                                                             .busyMs = i % 10 ? 8 + double(i) / 1000 : -1, .graphBusyMs = i % 10 ? 8 + double(i) / 1000 : -1 });
    // each host: how many pictures play between two of its looks (a look each second: 24; mpv and VapourSynth at each picture: 1; a screen that stood still: 400)
    const struct { const char* id; size_t between; bool twoSteps; } hosts[] = { { "dshow/once-a-second", 24, true }, { "mpv/at-each-picture", 1, false }, { "vapoursynth/in-bursts", 10, false }, { "after-a-standstill", 480, false } };
    for (const auto& h : hosts) {
        pm::CoreAccount a; gGiven = gReady = 0;
        for (size_t i = h.between; i <= gMade.size(); i += h.between) {
            gReady = i; const int64_t at = int64_t(i) * kSecond / 24;
            if (h.twoSteps) { pm::CoreAccount::Batch b; pm::CoreAccount::Take(api, core, b); a.Keep(b, 0, at); } else a.Read(api, core, at, kSecond);
        }
        if (!h.twoSteps) a.Read(api, core, 1000 * kSecond, kSecond);   // the last look
        logic_test::Eq(lt_counts_, std::to_string(a.Pictures().size()) + " " + Ms(a.GpuMs(0)) + " " + Ms(a.GpuMs(1001 * kSecond)) + " " + Ms(a.Last(&PushCoreGpuTiming::srMs, 240)) + " " + Ms(a.Last(&PushCoreGpuTiming::fgBatchMs, 240)) + " " + Ms(a.Last(&PushCoreGpuTiming::nrMs, 240)),
                       std::string("1440 8721 - 3320 6000 0"), h.id, __FILE__, __LINE__);
    }
    // what was judged of a stretch stands with its pictures alone
    pm::CoreAccount a; pm::CoreAccount::Batch b; b.n = 3; int loaded = 0;
    for (int64_t at : { 1, 2, 3 }) a.Keep(b, 0, at);
    a.Judge(1, 2, true, true); for (const auto& p : a.Pictures()) loaded += p.loaded && p.watched ? 1 : 0;
    CHECK(loaded == 3 && a.Newest() == 3 && !a.Pictures()[0].loaded && !a.Pictures()[0].watched && a.Pictures()[3].loaded);
    const std::string text = pm::CoreAccount::Text(api, core);
    CHECK_EQ(text, std::string("time account: 480 pictures, GPU 7.00 / 8.00 ms each (median / p95), from first to last 9.00 ms, the card hardly used (upper bounds), 2 passes untimed; ms each time, x a picture: sr 5.00 / 6.00 x1.00, account (processor) 0.02 / 0.03 x1.00"));
    api.account = nullptr; CHECK(pm::CoreAccount::Text(api, core).empty());   // a core before this one

    // what only a host knows: noted on any thread, handed over where it reads the account; a scope's work with what went before; a core without the call
    {
        pm::CoreAccount h; gTold.clear();
        std::thread([to = h.notes] { to->Work(pm::measure::element::Ingress, 2.5); }).join();
        h.notes->State(pm::measure::kWatched, 10, 30);
        { const pm::NotedWork nobody{ nullptr, pm::measure::element::PictureLook }; }
        api.accountNote = Told; h.Read(api, core, 5 * kSecond, kSecond); h.notes->Give(api, core);
        { const pm::NotedWork look{ h.notes, pm::measure::element::PictureLook, 4 }; }
        h.notes->Give(api, core); const long long took = std::atoll(gTold.substr(gTold.rfind('/') + 1).c_str());
        CHECK_EQ(gTold.substr(0, gTold.rfind('/')), std::format("{}/0/25000 0/16/20 {}/0", int(pm::measure::element::Ingress), int(pm::measure::element::PictureLook)));
        CHECK(took >= 40000);
        for (int i = 0; i < 300; ++i) h.notes->Work(pm::measure::element::Ingress, 1);
        gTold.clear(); h.notes->Give(api, core); CHECK(std::count(gTold.begin(), gTold.end(), ' ') == 256);
        h.notes->Work(pm::measure::element::Ingress, 1); api.accountNote = nullptr; h.notes->Give(api, core); api.accountNote = Told; gTold.clear(); h.notes->Give(api, core); CHECK(gTold.empty());
        // behind a bridge: each piece of work once, as element and ms, no state
        double ms[2] = {}; int told = 0; const auto tell = [&] { h.notes->Tell([&](int e, double x) { ++told; ms[e == pm::measure::element::Ingress ? 0 : 1] += x; }); };
        h.notes->Work(pm::measure::element::Ingress, 1.5); h.notes->State(pm::measure::kWatched, 1, 2); h.notes->Work(pm::measure::element::PictureLook, 0.5); tell(); tell();
        CHECK(told == 2 && ms[0] == 1.5 && ms[1] == 0.5);
    }

    // do other programs use the card: the asker never waits, a second question while one runs is refused, each answer names the pictures it goes for, and
    // the answers are those of a look on the asker's own thread
    const std::vector<double> others{ 0, 0.3, 0, 0, 0.3, 0.3 }; std::string want, got; std::binary_semaphore go{ 0 };
    SlowProbe own; own.others = others; pm::measure::ForeignWatch watch(0.05);
    for (size_t i = 0; i < others.size(); ++i) { using Is = pm::measure::ForeignWatch::Is; const Is is = watch.look(own.snapshot(), 10, {}); want += is == Is::Loaded ? "loaded " : is == Is::Quiet ? "quiet " : "unknown "; }
    pm::platform::LoadLook look(0.05, 10, {}, [&] { auto p = std::make_unique<SlowProbe>(); p->others = others; p->go = &go; return p; }, 1e9);   // however full the PC is
    for (size_t i = 0; i < others.size(); ++i) {
        CHECK(look.Ask(int64_t(i) + 1) && !look.Ask(99) && !look.Take());
        go.release();
        auto said = look.Take(); while (!said) { std::this_thread::yield(); said = look.Take(); }
        CHECK(said->upTo == int64_t(i) + 1); got += said->loaded ? "loaded " : said->known ? "quiet " : "unknown ";
    }
    CHECK_EQ(got, want); CHECK(got.find("loaded") != std::string::npos && got.find("quiet") != std::string::npos && got.starts_with("unknown "));
    // a look that is late: others were at work, as far as it was asked for, and so for each question while it is still away; when it comes back it undoes nothing, and the next one is answered by the card again
    {
        constexpr double kLate = 50; pm::platform::LoadLook slow(0.05, 10, {}, [&] { auto p = std::make_unique<SlowProbe>(); p->others = { 0, 0, 0, 0 }; p->go = &go; return p; }, kLate);
        const auto answer = [&] { auto said = slow.Take(); while (!said) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); said = slow.Take(); } return *said; };
        CHECK(slow.Ask(1)); const double from = pm::MonoMs(); const auto late = answer(); const double took = pm::MonoMs() - from; const bool again = slow.Ask(2), twice = slow.Ask(3); const auto next = answer();
        go.release(); while (slow.Busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool undone = slow.Take().has_value(); CHECK(slow.Ask(4)); go.release(); while (slow.Busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); const auto last = answer();
        CHECK_MSG(late.late && late.loaded && late.upTo == 1 && took >= kLate && again && !twice && next.late && next.loaded && next.upTo == 2 && !undone && !last.late && !last.loaded && last.upTo == 4,
                  "a look that is late: after %.0f ms loaded %d up to %lld; asked again %d, loaded up to %lld; back, it undoes something %d; then its own answer: late %d, loaded %d", took, int(late.loaded), (long long)late.upTo, int(again), (long long)next.upTo, int(undone), int(last.late), int(last.loaded));
    }
}
