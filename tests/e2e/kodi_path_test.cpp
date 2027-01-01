// pushcore_path_test (Windows): the Kodi add-on's own way of a decoded picture on PushMPC's core: its real sources (routes/kodi/src) on the stand-in of Kodi's API
// (tests/kodistub), the bridge pm_pushcore.dll next to this program and the stub core, on WARP. A picture goes in as FFmpeg's decoder hands it over (PcFrame) and its pictures
// are taken from the queue Kodi is served from, so whatever stands between them, the late rule too, is what runs in Kodi.
//   pushcore_path_test <folder with the stub pushcore.dll>
#include "../../routes/kodi/src/adapter.h"
#include "../../platform/store/setting_seed.h"
#include "../support/live_seen.h"
#include "../../routes/vlc/pushcore_bridge/pm_pushcore.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <process.h>
#include <set>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using namespace pmkodi;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

namespace {
constexpr int W = 640, H = 360;
// a film as Kodi plays it: the plan at its open, then one decoded picture after the other. drawn: pushcore hands out the real pictures too (every picture waits in the decoder)
struct Film {
    // what Kodi is handed: each picture as it leaves (output_stage.cpp), how it lies and its first light
    using Handed = std::tuple<int, int, int>;   // format, light, colour
    static inline std::vector<uint8_t> room; kodi::addon::CInstanceVideoCodec kodi{ {} }; std::set<Handed> handed; int unhanded = 0;
    static bool Give(VIDEOCODEC_PICTURE& p) { room.assign(p.decodedDataSize, 0); p.decodedData = room.data(); return true; }
    InputSys in; CodecSys sys; AVFormatContext* fmt = avformat_alloc_context(); AVFrame *frame = av_frame_alloc(), *sw = av_frame_alloc(); int64_t n = 0; int made = 0, stood = 0, real = 0; std::vector<int64_t> times; bool open = false; AVStream* st = nullptr;   // times: of what went out
    explicit Film(bool drawn)
    {
        st = avformat_new_stream(fmt, nullptr);
        st->codecpar->codec_type = AVMEDIA_TYPE_VIDEO; st->codecpar->codec_id = AV_CODEC_ID_H264; st->codecpar->format = AV_PIX_FMT_YUV420P; st->codecpar->width = W; st->codecpar->height = H;
        st->avg_frame_rate = { 24, 1 };
        kodi::addon::CInstanceVideoCodec::give = Give; sys.kodi = &kodi;
        in.file.fmt = fmt; in.file.videoIndex = 0; in.plan.decode = in.plan.playback = in.plan.prepared = true; in.plan.fps = 24; in.plan.cfg.srcFps = 24; in.plan.cfg.displayHz = 240;
        _putenv_s("PUSHMPC_KODI_DRAWN", drawn ? "1" : "");   // the C runtime's copy: the add-on reads that one
        Open(); if (!open) std::printf("  not opened\n");
    }
    void Open() { std::string why; if ((open = PcPrepare(&in, st, 8, 240, why))) sys.in = &in, EngineOpen(&sys); }
    void End() { if (std::exchange(open, false)) { PcClose(&sys); sys.pc.route.reset(); PicsClose(&sys); } }
    ~Film() { End(); in.file.fmt = nullptr; av_frame_free(&frame); av_frame_free(&sw); avformat_free_context(fmt); }
    void Next()
    {
        av_frame_unref(frame); frame->format = AV_PIX_FMT_YUV420P; frame->width = W; frame->height = H; av_frame_get_buffer(frame, 0);
        for (int p = 0; p < 3; ++p) std::memset(frame->data[p], p ? 128 : n % 2 ? 180 : 60, size_t(frame->linesize[p]) * (p ? H / 2 : H));
        frame->pts = frame->best_effort_timestamp = n++ * 1000000 / 24;
        OnFrame(&sys, frame, sw); Taken();
    }
    void Taken()
    {
        for (Out o; QueueTake(&sys, o);) {
            VIDEOCODEC_PICTURE p{}; if (Emit(&sys, p, o) != VC_PICTURE) ++unhanded; else if (o.slot.real) handed.insert({ int(p.videoFormat), p.decodedData[0], (p.decodedData + p.planeOffsets[1])[0] });
            if (times.push_back(o.slot.pts); o.slot.real) ++real; else ++(o.pc >= 0 && o.pc != sys.pc.prev ? made : stood);
        }
    }
    int K() const { return PaceK(&sys); }
    void Seek() { Flush(&sys); }
};
// what the stub core was last told (its log): with grain removal and an area, whatever the count
const std::string kStubLog = (std::filesystem::temp_directory_path() / ("pushcore_path_test-" + std::to_string(GetCurrentProcessId()) + ".log")).string();
bool BothRun() { std::ifstream f(kStubLog); std::string l, last; while (std::getline(f, l)) if (l.rfind("settings ", 0) == 0) last = l; return last.find(" grain 1 areas 1") != last.npos; }
// a core that makes its pictures one after the other, or none (every pair is skipped): each one expected is waited for and does not come
void Core(bool makes) { SetEnvironmentVariableA("PUSHCORE_STUB_SKIP_EVERY", makes ? nullptr : "1"); SetEnvironmentVariableA("PUSHCORE_STUB_APART", makes ? "1" : nullptr); }

// grain: the core takes film grain out of every picture, the real ones too, and hands one out with the source picture after it: that wait is no lateness, drawn or not. Held
// drawings are not re-timed there, whose own wait would hide it. An area is left alone in that film too: a late film gives up neither. retimed: held drawings are, without removal; where nothing is held back in the core nobody waits a source picture longer
void LateFilm(bool drawn, bool grain = false, bool retimed = true)
{
    CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, grain ? L"On" : L"Off") && pm::test::SeedSetting(ks::kRow_animation, grain || !retimed ? L"Off" : L"Auto") && pm::test::SeedSetting(ks::kRow_areas, grain ? L"TopLeft" : L"Off"), "the settings are stored");
    Core(true); Film f(drawn); CHECK(f.open, "the film opens"); if (!f.open) return;
    const char* const id = grain ? drawn ? "without its grain, drawn" : "without its grain, not drawn" : !retimed ? "drawn, held drawings as they are" : drawn ? "every picture pushcore's" : "added pictures alone"; const int k0 = f.K();
    CHECK((!grain && retimed) || !PcRoute(&f.sys)->Held(), "%s: held drawings are re-timed", id);
    CHECK(PcRoute(&f.sys)->Lag() == (grain ? 1 : PcRoute(&f.sys)->Held() ? PM_PC_LATE_MOST : 0), "%s: a picture may come %d source pictures late", id, PcRoute(&f.sys)->Lag());
    CHECK(k0 >= 4 && PcRoute(&f.sys)->AllOut() == (drawn || grain), "%s: x%d, pushcore hands out all: %d", id, k0, int(PcRoute(&f.sys)->AllOut()));
    const auto play = [&](double seconds, auto&& until) { for (const double t0 = pm::MonoS(); !until() && pm::MonoS() - t0 < seconds;) f.Next(); };
    play(grain ? 12 : 5, [] { return false; }); const int kept = f.K(), made = f.made; const auto missed = PcRoute(&f.sys)->Missed(), ranOut = PcRoute(&f.sys)->RanOut(), stood = PcRoute(&f.sys)->AllOut() ? f.sys.pc.stood : 0;
    Core(false); play(60, [&] { return f.K() < k0; }); const int late = f.K(); const bool lateBoth = BothRun();
    Core(true); f.Seek(); play(20, [&] { return f.K() == k0; });
    std::printf("  %s: x%d, in time x%d (%d pictures made), none comes: x%d, after a seek x%d\n", id, k0, kept, made, late, f.K());
    CHECK(kept == k0 && made > 0 && !missed && !ranOut && !stood, "%s: a film in time keeps its count and its pictures, and nobody waits for one that cannot be there yet: x%d, %d made, %d did not come, %d of the real ones, %d waits ran out", id, kept, made, int(missed), int(stood), int(ranOut));
    CHECK(!grain || (lateBoth && BothRun()), "%s: grain removal and the area run on, late %d and after a seek %d", id, lateBoth, BothRun());
    CHECK(late < k0, "%s: none of the pictures comes and the count stays x%d", id, late);
    CHECK(f.K() == k0, "%s: after a seek x%d, at the open x%d", id, f.K(), k0);
}
// the user switches grain removal on and off while a film that is not drawn plays, then the film ends: every made picture arrives, the last ones too, and the real ones go on
// coming from the core where they once did
void Switched()
{
    const auto store = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, word), "the setting is stored"); };
    store(L"Off"); Core(true); Film f(false); CHECK(f.open, "the film opens"); if (!f.open) return;
    const auto play = [&](int lag) { for (const double t0 = pm::MonoS(); pm::MonoS() - t0 < 20 && PcRoute(&f.sys)->Lag() != lag;) f.Next(); for (int i = 0; i < 48; ++i) f.Next(); return PcRoute(&f.sys)->Lag() == lag; };
    const bool off = play(0) && !PcRoute(&f.sys)->AllOut(); store(L"On"); const bool on = play(1) && PcRoute(&f.sys)->AllOut(); store(L"Off"); const bool again = play(0) && PcRoute(&f.sys)->AllOut(); store(L"On"); const bool last = play(1);
    LastFrame(&f.sys); f.Taken();
    std::printf("  grain removal switched while the film plays: off %d, on %d, off %d, on %d; %d pictures made, %d did not come, %d of the real ones, %d waits ran out\n", off, on, again, last, f.made, int(PcRoute(&f.sys)->Missed()), int(f.sys.pc.stood), int(PcRoute(&f.sys)->RanOut()));
    CHECK(off && on && again && last && f.made > 0 && !PcRoute(&f.sys)->Missed() && !PcRoute(&f.sys)->RanOut() && !f.sys.pc.stood, "grain removal switched while the film plays");
}
// the core is behind for a while, as on a full PC, and takes no picture until the ones it has made are fetched: as soon as it keeps up, every pair has its made pictures again
void Behind()
{
    constexpr int kReadyMs = 1500, kBehind = 12, kAfter = 24, kFirst = 2; const char* const ready = "PUSHCORE_STUB_READY_MS";
    CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, L"Off") && pm::test::SeedSetting(ks::kRow_animation, L"Off") && pm::test::SeedSetting(ks::kRow_areas, L"Off"), "the settings are stored");
    Core(true); Film f(false); CHECK(f.open && !PcRoute(&f.sys)->AllOut(), "the core behind: the film opens"); if (!f.open) return;
    SetEnvironmentVariableA(ready, std::to_string(kReadyMs).c_str()); for (int i = 0; i < kBehind; ++i) f.Next();
    SetEnvironmentVariableA(ready, nullptr); Sleep(kReadyMs); const int was = f.made; for (int i = 0; i < kAfter; ++i) f.Next();
    std::printf("  the core behind: %d pictures made meanwhile, then %d for %d pairs at x%d\n", was, f.made - was, kAfter, f.K());
    CHECK(f.made - was >= (kAfter - kFirst) * (f.K() - 1), "the core behind: once it keeps up %d pictures are made for %d pairs at x%d", f.made - was, kAfter, f.K());
}
int Opens() { std::ifstream f(kStubLog); int n = 0; for (std::string l; std::getline(f, l);) n += l.rfind("open ", 0) == 0 && std::isdigit(static_cast<unsigned char>(l[5])); return n; }   // graphs so far
// a core that was only slow. While it starts or builds something a call has longer than a picture's (after a seek here): 6 s cost nothing but themselves. A picture's own call that takes that long
// costs the film its added pictures until it is back: then they come again, in their order and time, and nothing waited for the graph that opens. The second time they stay away
void SlowOnce()
{
    constexpr double kSlowS = 6, kQuickS = 0.5, kBackS = 30; constexpr int kBefore = 8, kStretch = 24; const char* const id = "PUSHCORE_STUB_STANDS";
    CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, L"Off") && pm::test::SeedSetting(ks::kRow_animation, L"Off") && pm::test::SeedSetting(ks::kRow_areas, L"Off"), "the settings are stored");
    Core(true); Film f(false); CHECK(f.open, "slow once: the film opens"); if (!f.open) return;
    double longest = 0; const auto timed = [&](auto&& what) { const double from = pm::MonoS(); what(); const double took = pm::MonoS() - from; longest = std::max(longest, took); return took; }; const auto play = [&](int pictures) { for (int i = 0; i < pictures; ++i) timed([&] { f.Next(); }); };
    const auto slow = [&] { SetEnvironmentVariableA(id, "submit"); std::thread back([&] { Sleep(DWORD(kSlowS * 1000)); SetEnvironmentVariableA(id, nullptr); }); const double took = timed([&] { f.Next(); }); back.join(); longest = 0; return took; };
    play(kBefore); const int opens = Opens(), k = f.K(); f.Seek(); const double start = slow(); int was = f.made; play(kStretch); const int kept = f.made - was; const bool same = Opens() == opens;
    std::printf("  slow after a seek: held for %.1f s, then %d added pictures for %d pairs at x%d, the graph %s\n", start, kept, kStretch, k, same ? "is the same" : "is another one");
    CHECK(start >= kSlowS - 0.5 && same && kept >= (kStretch - 1) * (k - 1) && LiveSeen().find("does not answer") == std::string::npos, "slow after a seek: held for %.1f s, %d added pictures at x%d, the same graph %d: %s", start, kept, k, int(same), LiveSeen().c_str());
    const double held = slow(); const std::string off = LiveSeen(); was = f.made; const double from = pm::MonoS(); while (f.made == was && pm::MonoS() - from < kBackS) play(1);
    const double back = pm::MonoS() - from; play(1); f.times.clear(); was = f.made; play(kStretch); const int made = f.made - was; const double wait = longest; int apart = 0;
    for (size_t i = 1; i < f.times.size(); ++i) apart += std::llabs(f.times[i] - f.times[i - 1] - 1000000 / 24 / k) > 2;
    std::printf("  slow once: held for %.1f s; added pictures again after %.1f s, %d for %d pairs at x%d, %d of %zu not in their time; at most %.2f s a picture meanwhile\n", held, back, made, kStretch, k, apart, f.times.size(), wait);
    CHECK(held < kSlowS - 0.5 && made == kStretch * (k - 1) && !apart && wait < kQuickS && Opens() == opens + 1 && off.find("does not answer") != std::string::npos && LiveSeen().find("does not answer") == std::string::npos,
        "slow once: held for %.1f s, %d added pictures at x%d, %d not in their time, %.2f s a picture, %d graphs; the status text said %s, then %s", held, made, k, apart, wait, Opens() - opens, off.c_str(), LiveSeen().c_str());
    const double again = slow(); was = f.made; play(kStretch); const double seek = timed([&] { f.Seek(); }); play(kStretch);
    std::printf("  twice slow: held for %.1f s, then at most %.2f s a picture, a seek %.2f s, %d added\n", again, longest, seek, f.made - was);
    CHECK(f.made == was && longest < kQuickS && Opens() == opens + 1 && LiveSeen().find("does not answer") != std::string::npos, "twice slow: %d added, %.2f s a picture, %d graphs: %s", f.made - was, longest, Opens() - opens, LiveSeen().c_str());
}
// a change of the user's opens a second graph beside the running one, and that one's first picture stands: the film keeps the pictures of the one that runs, and the status text does not say otherwise
void BesideStands()
{
    constexpr double kPatienceS = 12; constexpr int kAfter = 24; const char* const id = "PUSHCORE_STUB_STANDS";
    Core(true); Film f(false); for (const double t0 = pm::MonoS(); !f.open && pm::MonoS() - t0 < 20;) { Sleep(20); f.Open(); } CHECK(f.open, "beside: the film opens"); if (!f.open) return;
    for (int i = 0; i < kAfter; ++i) f.Next(); const int k = f.K(), opens = Opens(); SetEnvironmentVariableA(id, "first"); CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, L"On"), "the setting is stored");
    double held = 0; for (const double t0 = pm::MonoS(); held < 1 && pm::MonoS() - t0 < 30;) { const double from = pm::MonoS(); f.Next(); held = std::max(held, pm::MonoS() - from); }
    const int was = f.made; for (int i = 0; i < kAfter; ++i) f.Next(); const std::string seen = LiveSeen(); const int made = f.made - was, graphs = Opens() - opens; SetEnvironmentVariableA(id, nullptr);
    std::printf("  a graph beside the running one stands: held for %.1f s, then %d added pictures for %d pairs at x%d\n", held, made, kAfter, k);
    CHECK(graphs == 1 && held >= 1 && held < kPatienceS && made >= (kAfter - 1) * (k - 1) && seen.find("does not answer") == std::string::npos, "a graph beside the running one stands: %d opened, held for %.1f s, %d added pictures at x%d: %s", graphs, held, made, k, seen.c_str());
}
// another graph has taken over for a setting of the user's (behind a quick start: vs_core_test.cpp), and the one before, whose last pictures are still to come, does not come back from a call: the running
// one's show at once, and the status text does not say that the engine is gone
void OldStands()
{
    constexpr double kPatienceS = 12; constexpr int kAfter = 24; const char *const id = "PUSHCORE_STUB_STANDS", *const what = "the graph before a change";
    CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, L"Off"), "the setting is stored"); Core(true);
    Film f(false); for (const double t0 = pm::MonoS(); !f.open && pm::MonoS() - t0 < 20;) { Sleep(20); f.Open(); } CHECK(f.open, "%s stands: the film opens", what); if (!f.open) return;
    for (int i = 0; i < kAfter; ++i) f.Next();
    SetEnvironmentVariableA(id, "old");   // not before the film is open: the call of the film before has to see that nobody asks any more
    CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, L"On"), "the setting is stored");
    double held = 0; for (const double t0 = pm::MonoS(); held < 1 && pm::MonoS() - t0 < 30;) { const double from = pm::MonoS(); f.Next(); held = std::max(held, pm::MonoS() - from); }
    const int was = f.made; for (int i = 0; i < kAfter; ++i) f.Next(); const std::string seen = LiveSeen(); const int made = f.made - was, k = f.K(); SetEnvironmentVariableA(id, nullptr);
    std::printf("  %s stands: held for %.1f s, then %d added pictures for %d pairs at x%d\n", what, held, made, kAfter, k);
    CHECK(held >= 1 && held < kPatienceS && k > 1 && made >= (kAfter - 1) * (k - 1) && seen.find("does not answer") == std::string::npos, "%s stands: held for %.1f s, %d added pictures at x%d: %s", what, held, made, k, seen.c_str());
}
// a call into the core that does not come back, at each stage of a film: Kodi's thread waits for it as long as the film can, once; then every picture of the film's own goes on coming, the
// pairs without added ones, and as soon as the call is back the next film has them again
void Stands()
{
    constexpr double kPatienceS = 10, kLookS = 2; constexpr int kBefore = 8, kAfter = 24; const char* const id = "PUSHCORE_STUB_STANDS";
    for (const char* stage : { "submit", "poll", "presented", "flush", "close" }) {
        Core(true); double held = 0, longest = 0; int shown = 0, made = 0; const auto timed = [&](auto&& f) { const double from = pm::MonoS(); f(); const double took = pm::MonoS() - from; held = std::max(held, took); longest = took; };
        {
            Film f(false); for (const double t0 = pm::MonoS(); !f.open && pm::MonoS() - t0 < 20;) { Sleep(20); f.Open(); }   // refused until the call of the row before is back
            CHECK(f.open, "a %s that stands: the film opens", stage); if (!f.open) return;
            for (int i = 0; i < kBefore; ++i) f.Next();
            made = f.made; const int real = f.real;
            SetEnvironmentVariableA(id, stage);
            if (*stage == 'f') timed([&] { f.Seek(); });
            for (int i = 0; i < kAfter; ++i) timed([&] { f.Next(); });
            if (*stage != 'c') CHECK(LiveSeen().find("does not answer") != std::string::npos, "a %s that stands: the status text says %s", stage, LiveSeen().c_str());
            shown = f.real - real; made = f.made - made;
            // with the core and without it: every picture of the film lies the same way and is the film's own (60 and 180 in turn)
            const bool one = f.handed == std::set<Film::Handed>{ { VIDEOCODEC_FORMAT_NV12, 60, 128 }, { VIDEOCODEC_FORMAT_NV12, 180, 128 } }; std::string how; for (const auto& h : f.handed) how += std::to_string(std::get<0>(h)) + ": " + std::to_string(std::get<1>(h)) + ", " + std::to_string(std::get<2>(h)) + "; ";
            CHECK(one && !f.unhanded, "a %s that stands: Kodi's pictures lie as (format: light, colour) %s%d were not handed out", stage, how.c_str(), f.unhanded);
            if (*stage == 'c') { timed([&] { f.End(); }); }
        }
        std::printf("  a %s that stands: %.1f s, then %.3f s a picture; %d of the film's %d pictures, %d added\n", stage, held, longest, shown, kAfter, made);
        CHECK(held < kPatienceS + kLookS && (*stage == 'c' || (shown >= kAfter - 1 && longest < 0.5)), "a %s that stands: held for %.1f s, %d of %d pictures of the film", stage, held, shown, kAfter);
        SetEnvironmentVariableA(id, nullptr);
    }
}
// the film after one whose call stands: the core is not opened for it, and the app hears why; once the call is back it has the core again
void NextFilm()
{
    const char* const id = "PUSHCORE_STUB_STANDS"; Core(true);
    { Film f(false); for (const double t0 = pm::MonoS(); !f.open && pm::MonoS() - t0 < 20;) { Sleep(20); f.Open(); } CHECK(f.open, "the next film: the one before opens"); if (!f.open) return; f.Next(); SetEnvironmentVariableA(id, "submit"); f.Next(); }
    Film f(false); const bool refused = !f.open; EngineRuns(&f.in, nullptr, W, H, W, H, 1);   // as the plan says it where no engine of ours opens either
    std::string off, lack; for (const auto& x : pm::live::List()) if (const auto r = pm::live::Read(x.text); r && r->player == pm::live::Program()) { off = r->off; for (const auto& l : r->lacks) lack += pm::live::LackText(l) + "|"; }
    SetEnvironmentVariableA(id, nullptr); for (const double t0 = pm::MonoS(); !f.open && pm::MonoS() - t0 < 20;) { Sleep(20); f.Open(); }
    std::printf("  the next film: %s, off '%s', it lacks '%s', then %s\n", refused ? "refused" : "opened", off.c_str(), lack.c_str(), f.open ? "opened" : "refused");
    CHECK(refused && off == pm::live::Plain(pm::live::kLeft) && lack == pm::live::LackText(pm::live::EngineAway()) + "|" && f.open, "the next film: refused %d, off '%s', it lacks '%s', then opened %d", refused, off.c_str(), lack.c_str(), f.open);
}
// a film that plays is planned again (another decoder, a changed setting) and the screen has turned meanwhile: what Kodi was told of it stays, so a core that makes no HDR now is not taken for a
// film told as HDR10 (our own engines bring it back in order), and none makes HDR of a film told as ordinary
void PlannedAgain()
{
    const auto screen = [](bool hdr) { SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_SCREEN", hdr ? L"HDR" : L"SDR"); }; Core(true);
    for (const bool hdr : { true, false }) {
        screen(hdr); Film f(false); const bool told = ToldHdr10(&f.in); CHECK(f.open && told == hdr, "planned again: the film opens %d, told as HDR10 %d", int(f.open), int(told)); if (!f.open) break; HdrPlays(&f.sys); f.End();
        screen(!hdr); f.Open(); const bool taken = f.open, makes = taken && PcRoute(&f.sys)->Hdr(), still = ToldHdr10(&f.in); f.End(); screen(hdr); f.Open(); const bool again = f.open && PcRoute(&f.sys)->Hdr();
        CHECK(taken == !hdr && !makes && still == hdr && again == hdr, "planned again, told as HDR10 %d: on the other screen the core is taken %d and makes HDR %d, Kodi's word stands %d; on the first one again it makes HDR %d", int(hdr), int(taken), int(makes), int(still), int(again));
        HdrOver(&f.sys);
    }
    screen(false);
}
// a process of its own: the film is closed and the program returns while a call still stands
constexpr int kEnds = 5;
int Ends()
{
    Core(true); { Film f(false); if (!f.open) return 1; for (int i = 0; i < 8; ++i) f.Next(); SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", "submit"); f.Next(); }
    return fails ? 1 : kEnds;
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: pushcore_path_test <stub core folder>\n"); return 2; }
    SetEnvironmentVariableA("PUSHMPC_CORE_DIR", argv[1]); _putenv_s("PUSHMPC_KODI_WARP", "1");
    SetEnvironmentVariableA("PUSHCORE_STUB_LOG", kStubLog.c_str());
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_SCREEN", L"SDR");   // not this PC's own screen
    if (argc > 2) return Ends();
    LateFilm(false);
    LateFilm(true);
    LateFilm(true, false, false);
    LateFilm(true, true);
    LateFilm(false, true);
    Switched();
    Behind();
    PlannedAgain();
    SlowOnce();
    Stands();
    NextFilm();
    BesideStands();
    OldStands();
    CHECK(_spawnl(_P_WAIT, argv[0], argv[0], argv[1], "ends", nullptr) == kEnds, "Kodi ends in its usual way while a call stands");
    std::error_code gone; std::filesystem::remove(kStubLog, gone);
    std::printf(fails ? "pushcore path: %d FAILED\n" : "pushcore path: all passed\n", fails);
    return fails ? 1 : 0;
}
