// pm_vlc_film_test: a film through VLC's filter as VLC runs it (tests/support/vlc_stand.h: the module's own sources without VLC) and the Vulkan engine: what the screen
// gets, with its dates.
//   Film grain removal: the same film with it and without gives the same pictures at the same dates, byte for byte while the film is clean (start, a cut, a seek, a
// gap, a pause, held drawings, interlaced video): VLC tells a filter of no end, so where a run ends the pictures that wait stay unseen, one interval more with
// removal. The film is the same on a full PC, where the module's own thread is always late. A film with grain: the meter reads it, and every picture, real or made,
// comes nearer to the clean film. Where it cannot run the log says why.
//   On PushMPC's core (PM_TEST_BRIDGE: its bridge, PM_TEST_CORE: the stub core's folder), which takes the grain out itself: a picture comes with the source picture after it, and that wait is
// no lateness: no made picture is given up for it.
//   pm_vlc_film_test hash: the outputs' hashes without removal, to hold two builds side by side
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <random>
#include <string>
#include <vector>
#include "../../base/fmt.h"
#include "../../platform/store/setting_seed.h"
#include "../../engines/portable/portable_engine.h"
#include "../../logic/settings/core_wire.h"
#include "../comb_synth.h"
#include "../support/grain_film.h"
#include "../support/vlc_stand.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

namespace {
constexpr int W = grain_film::kW, H = grain_film::kH, kFps = 24;
constexpr int64_t kStep = 1000000 / kFps, kAhead = 3600 * 1000000ll;   // the dates lie an hour ahead: every made picture has all the time it needs

struct Shown { int64_t at; bool made; std::vector<uint8_t> luma; uint64_t hash; bool operator==(const Shown& o) const { return at == o.at && hash == o.hash; } };
struct Film {
    std::vector<Shown> out; int64_t zero = vlc_stand_now() + kAhead; bool open = false;
    Film(int x, bool stage = true, int engine = 3, int refuse = 0, bool starved = false, int slow = 0, int clock = 1)
    {
        vlc_stand_cfg c{}; c.width = W; c.height = H; c.bits = 8; c.fps = kFps; c.smoother = x; c.engine = engine; c.out_stage = stage; c.refuse = refuse; c.starved = starved; c.slow_ms = slow; c.clock = clock; c.user = this;
        c.shown = [](void* user, int64_t date, int made, const uint8_t* const plane[3], const int pitch[3]) {
            Film& f = *static_cast<Film*>(user); Shown s{ date - f.zero, made != 0, {}, 14695981039346656037ull }; s.luma.reserve(size_t(W) * H);
            for (int i = 0; i < 3; ++i) for (int y = 0; y < (i ? H / 2 : H); ++y) { const uint8_t* row = plane[i] + size_t(y) * size_t(pitch[i]); if (!i) s.luma.insert(s.luma.end(), row, row + W); for (int k = 0; k < (i ? W / 2 : W); ++k) s.hash = (s.hash ^ row[k]) * 1099511628211ull; }
            f.out.push_back(std::move(s)); };
        open = vlc_stand_open(&c) == 0;
    }
    ~Film() { close(); }
    void shed() { for (Shown& s : out) if (!s.luma.empty()) { s.luma.clear(); s.luma.shrink_to_fit(); } }   // a long film: its pictures are not kept
    void close() { if (open) vlc_stand_close(); open = false; }
    void put(const std::vector<uint8_t>& luma, int colour, int64_t at)
    {
        std::vector<uint8_t> c[2]; for (int i = 0; i < 2; ++i) { c[i].resize(size_t(W / 2) * (H / 2)); for (size_t k = 0; k < c[i].size(); ++k) c[i][k] = uint8_t(100 + (k / 8 + size_t(colour) * 3 + size_t(i)) % 50); }
        const uint8_t* const plane[3] = { luma.data(), c[0].data(), c[1].data() }; const int pitch[3] = { W, W / 2, W / 2 }; vlc_stand_put(plane, pitch, zero + at);
    }
};
bool Set(bool on) { return pm::test::SeedSetting(pm::settings::kRow_grainRemoval, on ? L"On" : L"Off"); }
bool Said(const char* what) { return std::strstr(vlc_stand_log(), what) != nullptr; }
std::vector<uint8_t> Draw(double picture, bool other = false) { std::vector<uint8_t> v(size_t(W) * H); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const double l = grain_film::Luma(picture, x, y); v[size_t(y) * W + x] = uint8_t((other ? 250 - l : l) + 0.5); } return v; }

constexpr int64_t kSought = 1000 * kStep;
// a clean film with everything in it that breaks its run
std::vector<Shown> Play(bool on, int x, bool& vulkan, int refuse = 0, bool starved = false)
{
    CHECK(Set(on), "store GrainRemoval"); Film f(x, true, 3, refuse, starved); CHECK(f.open, "x%d: the filter opens", x); vulkan = x == 1 && !on ? true : Said("GPU engine (Vulkan)"); if (!vulkan) return {};
    if (on) CHECK(Said("grain removal: on, strength 0.50"), "x%d: the setting reaches the filter: %s", x, vlc_stand_log());
    int64_t t = 0; const auto run = [&](int from, int n, bool other = false, int held = 1) { for (int i = 0; i < n; ++i, t += kStep) f.put(Draw((from + i / held) % grain_film::kDrawn, other), i / held, t); };
    run(0, 6); run(6, 4, true);                 // the start, a cut
    vlc_stand_flush(); t = kSought; run(20, 5); // a seek
    t += 20 * kStep; run(3, 4);                 // a gap in the dates, nobody sought
    Sleep(300); run(7, 4);                      // a pause: VLC asks for nothing
    run(12, 9, false, 3); run(16, 5);           // drawings held for three pictures
    f.close(); return std::move(f.out);
}
// b is a without the last `short_` pictures
bool Less(const std::vector<Shown>& a, size_t af, size_t at, const std::vector<Shown>& b, size_t bf, size_t bt, size_t short_) { return at - af == bt - bf + short_ && std::equal(b.begin() + ptrdiff_t(bf), b.begin() + ptrdiff_t(bt), a.begin() + ptrdiff_t(af)); }
bool SameFilm()
{
    for (const auto& [x, refuse] : { std::pair{ 1, 0 }, std::pair{ 2, 0 }, std::pair{ 4, 0 }, std::pair{ 1, 4 }, std::pair{ 2, 4 } }) {   // refuse: a hand-over fails in the middle
        bool vulkan = false; const auto b = (Play(false, 2, vulkan), vulkan ? Play(true, x, vulkan, refuse) : std::vector<Shown>{}), a = vulkan ? Play(false, x, vulkan, refuse) : b;
        if (!vulkan) { std::printf("skipped: no Vulkan engine\n"); const char* need = std::getenv("PM_REQUIRE_GPU"); CHECK(!need || need[0] != '1', "a Vulkan engine is required here"); return false; }
        const auto sought = [](const std::vector<Shown>& v) { return size_t(std::find_if(v.begin(), v.end(), [](const Shown& s) { return s.at >= kSought; }) - v.begin()); }; const size_t as = sought(a), bs = sought(b);
        const bool head = Less(a, 0, as, b, 0, bs, size_t(x)), tail = Less(a, as, a.size(), b, bs, b.size(), size_t(x)); const auto made = std::count_if(b.begin(), b.end(), [](const Shown& s) { return s.made; });
        std::printf("  clean film x%d%s: %zu pictures without removal, %zu with it; up to the seek %s, behind it %s\n", x, refuse ? ", a hand-over failed" : "", a.size(), b.size(), head ? "the same" : "NOT the same", tail ? "the same" : "NOT the same");
        CHECK(head && tail && (x > 1 || !made), "x%d%s: a clean film keeps its pictures, dates and bytes: %zu and %zu pictures, %d made", x, refuse ? ", a hand-over failed" : "", a.size(), b.size(), int(made));
        if (!refuse) for (const bool on : { false, true }) CHECK(Play(on, x, vulkan, 0, true) == (on ? b : a), "x%d, removal %s: another film on a full PC", x, on ? "on" : "off");
        CHECK(vlc_stand_alive() == 0, "x%d: %d pictures were not given back", x, vlc_stand_alive());
    }
    return true;
}
void Sought()   // a job the worker has not begun: the next picture waits for it, a seek does not
{
    Set(false); Film f(2, true, 3, 0, true); const int none = vlc_stand_waits(); f.put(Draw(0), 0, 0); vlc_stand_flush(); const int seek = vlc_stand_waits(); f.put(Draw(1), 1, kStep); const int first = vlc_stand_waits(); f.put(Draw(2), 2, 2 * kStep); const int next = vlc_stand_waits();
    f.close(); CHECK(seek == none && first == seek && next > first, "a seek waited %d times for a job not begun, the picture after one %d times", seek - none, next - first);
}
void Overdue()   // the time of a pair's pictures is over before the worker comes to them: it makes none, but the engine has the film's pictures all the same
{
    Set(false); Film f(4); f.zero -= 2 * kAhead; for (int i = 0; i < 6; ++i) f.put(Draw(i), i, i * kStep);
    f.close(); const bool real = std::all_of(f.out.begin(), f.out.end(), [](const Shown& s) { return s.luma == Draw(double(s.at / kStep)); });
    CHECK(f.out.size() == 20 && real && Said("frame 0.0 ms") && !Said("motion 0.0 ms"), "overdue: %zu pictures, %s; %s", f.out.size(), real ? "real ones" : "others too", vlc_stand_log());
}
void Interlaced()   // measured in the first pictures, then deinterlaced here: what waits at the switch goes out before the new pictures
{
    const auto film = [](bool on) { Set(on); Film f(2); std::vector<uint8_t> y(size_t(W) * H); for (int i = 0; i < 60; ++i) { pm_comb_synth8(y.data(), W, W, H, i, 1, 0); f.put(y, 0, i * kStep); } CHECK(Said("deinterlaced here"), "woven pictures are deinterlaced: %s", vlc_stand_log()); f.close(); return std::move(f.out); };
    const std::vector<Shown> out[2] = { film(false), film(true) };
    size_t at = 0, left = 0, real = 0; for (const Shown& s : out[0]) if (at < out[1].size() && s == out[1][at]) ++at; else if (at < out[1].size()) { ++left; real += !s.made; }   // the one between the two pictures that go out as they came
    std::printf("  interlaced, x2: %zu pictures without removal, %zu with it, %zu made one left out at the switch\n", out[0].size(), out[1].size(), left);
    CHECK(out[1].size() > 60 && at == out[1].size() && left == 1 && !real && out[0].size() - out[1].size() == left + 2, "interlaced: %zu and %zu pictures, %zu of them found, %zu left out", out[0].size(), out[1].size(), at, left);
    CHECK(vlc_stand_alive() == 0, "interlaced: %d pictures were not given back", vlc_stand_alive());
}
void Grain(int x)   // nothing pinned: the meter reads the film, and what is shown is nearer to the clean one
{
    constexpr int kFilm = 600, kWant = 20; Set(true); std::mt19937 rng(3); std::normal_distribution<double> noise(0, grain_film::kGrain); std::vector<std::vector<uint8_t>> grainy;
    for (int i = 0; i < grain_film::kDrawn; ++i) { grainy.emplace_back(size_t(W) * H); for (int y = 0; y < H; ++y) for (int c = 0; c < W; ++c) grainy.back()[size_t(y) * W + c] = uint8_t(grain_film::Luma(i, c, y) + noise(rng) + 0.5); }
    const auto apart = [](const std::vector<uint8_t>& v, double picture) { double e = 0; for (int y = 0; y < H; ++y) for (int c = 0; c < W; ++c) { const double d = v[size_t(y) * W + c] - grain_film::Luma(picture, c, y); e += d * d; } return e / (double(W) * H); };
    Film f(x); int put = 0, real = 0, made = 0, seen = 0, misplaced = 0; double was = 0, is = 0, between = 0; size_t looked = 0; bool colour = true; (void)colour;
    for (; put < kFilm && (real < kWant || (x > 1 && made < kWant)); ++put) {
        f.put(grainy[grain_film::At(put)], 0, put * kStep);
        for (; looked < f.out.size(); ++looked) { Shown& s = f.out[looked]; const int64_t slot = (s.at * x + kStep / 2) / kStep; misplaced += slot != seen++; const int before = int(slot / x), sub = int(slot % x); const auto &a = grainy[grain_film::At(before)], &b = grainy[grain_film::At(before + 1)];
            const double p0 = double(grain_film::At(before)), p1 = double(grain_film::At(before + 1));
            if (!sub) { if (s.luma != a) { ++real; was += apart(a, p0); is += apart(s.luma, p0); } } else if (real > 1 && a != b) { ++made; between += apart(s.luma, p0 + (p1 - p0) * sub / x); }
            s.luma.clear(); s.luma.shrink_to_fit(); }
        Sleep(DWORD(grain_film::Pause(put, real > 0)));
    }
    f.close(); std::printf("  a film with grain, x%d: %d pictures in, %d shown without their grain: error %.3f was %.3f; %d made ones: %.3f\n", x, put, real, real ? is / real : 0, real ? was / real : 0, made, made ? between / made : 0);
    CHECK(real >= kWant && is < 0.6 * was && !misplaced, "a film with grain, x%d: %d cleaned, error %.3f was %.3f, %d out of place", x, real, is / std::max(real, 1), was / std::max(real, 1), misplaced);
    CHECK(x == 1 || (made >= kWant && between / made < 0.6 * was / real), "a film with grain, x%d: the made pictures have grain: %.3f of %.3f", x, between / std::max(made, 1), was / std::max(real, 1));
    CHECK(vlc_stand_alive() == 0, "%d pictures were not given back", vlc_stand_alive());
}
void Cannot(bool vulkan)
{
    Set(true);
    for (const auto& [stage, engine, why] : { std::tuple{ true, 1, "grain removal: off, the CPU engine has none" }, std::tuple{ false, 3, "grain removal: off, VLC has too few pictures" } }) {
        if (engine == 3 && !vulkan) { std::printf("skipped (no Vulkan engine): '%s'\n", why); continue; }
        Film f(2, stage, engine); for (int i = 0; i < 4; ++i) f.put(Draw(i), i, i * kStep); const bool said = Said(why); f.close();
        CHECK(said && f.out.size() == 6 && f.out[2].luma == Draw(1), "'%s' is said and nothing waits: %zu pictures; %s", why, f.out.size(), vlc_stand_log()); }
}
// A film that does not keep up on the processor's engine (logic/auto/step/playing.h), at real dates: the count goes down and is back after a seek. Asked for too late (nothing was
// left of a picture's time, so nothing is said of the engine) and at the user's own count it stays. On the Vulkan engine without its grain and with an area left alone: neither is given up
void LateFilm()
{
    pmvs::portable::Costs().Give(pmvs::portable::KeyOf(W, H, 8, 0, pm::wire::CpuLevel(1)), { 2, 1, 0.2 });   // as measured on a quick PC: what Auto plans with
    const struct { const char* id; int x, slow; int64_t ahead; bool late; int engine, clock = 1; } rows[] = { { "the processor's engine, late", 0, 15, 200000, true, 1 }, { "the processor's engine, asked for too late", 0, 0, -500000, false, 1 }, { "the processor's engine, the user's own count", 4, 15, 200000, false, 1 }, { "the Vulkan engine, late, without its grain and with an area", 0, 15, 200000, true, 3, 4 } };   // ms: four made pictures are more than a picture's time
    for (const auto& w : rows) {
        const bool both = w.engine == 3; CHECK(Set(both) && pm::test::SeedSetting(pm::settings::kRow_areas, both ? L"TopLeft" : L"Off"), "the settings are stored");
        Film f(w.x, true, w.engine, 0, false, w.slow, w.clock); CHECK(f.open, "the filter opens"); if (both && !Said("GPU engine (Vulkan)")) { std::printf("skipped: no Vulkan engine is late\n"); continue; } int corner = 0, left = 0; f.zero = vlc_stand_now() + w.ahead; int put = 0; std::vector<std::vector<uint8_t>> drawn; for (int i = 0; i < grain_film::kDrawn; ++i) drawn.push_back(Draw(i));
        // pictures of a second of the film, for each of its own; the player gives each source picture `ahead` of its date
        const auto second = [&] { const int from = put; const size_t had = f.out.size(); for (; put < from + kFps; ++put) { for (const int64_t at = f.zero - w.ahead + put * kStep; vlc_stand_now() < at;) Sleep(1); f.put(drawn[size_t(put % grain_film::kDrawn)], 0, put * kStep); }
            for (size_t i = std::max<size_t>(had, 1); both && i < f.out.size(); ++i) if (const auto &a = f.out[i - 1].luma, &b = f.out[i].luma; f.out[i].made && !a.empty()) { ++corner; bool same = true; for (int y = 0; y < H * 3 / 20 - 8; ++y) same = same && std::equal(b.begin() + ptrdiff_t(y) * W, b.begin() + ptrdiff_t(y) * W + W / 5 - 8, a.begin() + ptrdiff_t(y) * W); left += same; }
            f.shed(); return double(f.out.size() - had) / kFps; };
        second(); const double k = second(); double now = k; for (int s = 0; s < (w.late ? 30 : 6) && !(w.late && now < k - 0.9); ++s) now = second();
        double back = 0; if (w.late) { vlc_stand_flush(); second(); back = second(); }
        std::printf("  %s: x%.1f, then x%.1f, after a seek x%.1f; the area in %d of %d made pictures\n", w.id, k, now, back, left, corner); const bool said = Said("pictures a frame from here"); const bool cleaned = Said("grain removal: on"); f.close();
        CHECK(!both || (corner && left == corner && cleaned && !Said("grain removal: off")), "%s: the area in %d of %d made pictures, grain removal %d; %s", w.id, left, corner, cleaned, vlc_stand_log());
        CHECK(k > 1.9 && (w.late ? now < k - 0.9 && back > k - 0.5 && said : now > k - 0.5 && !said), "%s: x%.1f, then x%.1f, after a seek x%.1f; %s", w.id, k, now, back, vlc_stand_log());
    }
    pm::test::SeedSetting(pm::settings::kRow_areas, L"Off");
}
// Too late for any added picture: the film's own go on, no motion is searched for a pair that gets none, and a drawing held for two pictures is shown twice as it came
void LateAlone()
{
    pmvs::portable::Costs().Give(pmvs::portable::KeyOf(W, H, 8, 0, pm::wire::CpuLevel(1)), { 2, 1, 0.2 }); CHECK(Set(false), "store GrainRemoval"); Film f(0, true, 1, 0, false, 120); f.zero = vlc_stand_now() + 200000; int put = 0;
    const auto second = [&] { const size_t had = f.out.size(); f.shed(); for (const int from = put; put < from + kFps; ++put) { for (const int64_t at = f.zero - 200000 + put * kStep; vlc_stand_now() < at;) Sleep(1); f.put(Draw(put / 2 % grain_film::kDrawn), 0, put * kStep); } return int(f.out.size() - had); };
    int now = second(); const int first = now; for (int s = 0; s < 40 && now > kFps; ++s) now = second();
    const uint64_t was = vlc_stand_pairs(); const size_t had = f.out.size(); second(); const uint64_t searched = vlc_stand_pairs() - was; const auto made = std::count_if(f.out.begin() + ptrdiff_t(had), f.out.end(), [](const Shown& s) { return s.made; });
    vlc_stand_flush(); second(); const uint64_t again = vlc_stand_pairs() - was - searched; std::printf("  late for any added picture: %d, then %d pictures a second; motion for %d pairs of the next one, for %d after a seek\n", first, now, int(searched), int(again));
    CHECK(first > kFps && now == kFps && !made && !searched && again, "late for any added picture: %d, then %d a second, %d made, motion for %d pairs, %d after a seek; %s", first, now, int(made), int(searched), int(again), vlc_stand_log());
}
void LateByGrain(bool drawn)
{
    const char* const bridge = std::getenv("PM_TEST_BRIDGE"); if (!bridge) { std::printf("skipped: no bridge is named, PushMPC's core is not tried\n"); return; }
    char here[MAX_PATH] = {}; GetModuleFileNameA(nullptr, here, MAX_PATH); static bool stands = false; const std::string beside = std::string(here, std::strrchr(here, '\\') + 1) + "pm_pushcore.dll"; CHECK(stands = stands || CopyFileA(bridge, beside.c_str(), FALSE), "the bridge stands beside the filter");
    const wchar_t* const core = _wgetenv(L"PM_TEST_CORE"); CHECK(core && RegSetKeyValueW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubFilter).c_str(), L"CoreFolder", REG_SZ, core, DWORD((wcslen(core) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS, "the core's folder is stored");
    // the core hands out every picture then, also of a film that is not measured as drawn. Held drawings are not re-timed: their own longer wait would hide this one
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); SetEnvironmentVariableA("PUSHCORE_STUB_APART", "1"); _putenv_s("PUSHMPC_VLC_DRAWN", drawn ? "1" : ""); CHECK(Set(true) && pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "the settings are stored");
    // a second of the film at least, however few pictures a full PC takes in the time: the last pair is still on its way when the count is read
    constexpr double kFilmS = 14, kEndS = 2; Film f(0, true, 2); CHECK(f.open, "the filter opens on the core"); int put = 0; const auto play = [&](double seconds) { const int first = put; const size_t had = f.out.size(); for (const ULONGLONG t0 = GetTickCount64(); double(GetTickCount64() - t0) < seconds * 1000 || put - first < kFps; ++put) { f.put(Draw(put % grain_film::kDrawn), put, put * kStep); Sleep(2); } return double(f.out.size() - had) / (put - first); };
    play(kEndS); const double before = play(kEndS); play(kFilmS); const double after = play(kEndS); const bool ran = Said("pushcore: stub"); f.close(); const bool all = Said(" 0 not delivered"); const char* const id = drawn ? "drawn" : "not drawn";
    std::printf("  on PushMPC's core, without its grain, %s: %.1f pictures for each of the film's, %.1f after %.0f s\n", id, before, after, kFilmS);
    CHECK(ran && before > 1.5 && after > before - 0.5 && all, "a film without its grain on the core, %s, is not late: %.1f pictures for each, then %.1f; %s", id, before, after, vlc_stand_log());
    CHECK(vlc_stand_alive() == 0, "on the core: %d pictures were not given back", vlc_stand_alive());
}
// a film without the output stage, then one with it: the second has the first one's pictures at their addresses again, and shows none the worker has not made
void AddressAgain()
{
    const char* const bad = vlc_stand_register(); CHECK(!bad, "the register of made pictures: %s", bad);
    Set(false); const auto play = [](bool stage, bool starved) { Film f(2, stage, 1, 0, starved); for (int i = 0; i < 8; ++i) f.put(Draw(i), i, i * kStep); f.close(); return std::move(f.out); };
    const auto want = play(true, false); play(false, false); const auto got = play(true, true); size_t other = 0; for (size_t i = 0; i < want.size() && i < got.size(); ++i) other += !(want[i] == got[i]);
    CHECK(got.size() == want.size() && want.size() == 14 && !other, "after a film without the output stage %zu of %zu pictures are others than in the first film (%zu)", other, got.size(), want.size());
}
void Areas(bool vulkan)   // the stored corner reaches both engines: there a made picture is the real one before it, elsewhere the film without it; the edge between is the engines' own rows
{
    Set(false); const int inW = W / 5 - 8, inH = H * 3 / 20 - 8, outW = W / 5 + 8, outH = H * 3 / 20 + 8;   // 20 x 15 %
    std::string told; const auto play = [&](int engine, const wchar_t* corner, bool& says) { CHECK(pm::test::SeedSetting(pm::settings::kRow_areas, corner), "store Areas"); Film f(2, true, engine); for (int i = 0; i < 4; ++i) f.put(Draw(i), i, i * kStep); says = Said("areas left alone: 1"); f.close();
        for (const Shown& s : f.out) told += pm::Fmt("%s %.1f, ", s.made ? "made" : "real", std::accumulate(s.luma.begin(), s.luma.end(), 0.0) / double(s.luma.size())); told += std::string("\n") + vlc_stand_log(); return std::move(f.out); };   // each film's pictures, by their mean light, and its log: red twice so far (J31, CLOUD-4), one picture wrong as a whole, never when it was looked for
    for (const int engine : { 3, 1 }) {
        if (engine == 3 && !vulkan) { std::printf("skipped (no Vulkan engine): areas on it\n"); continue; }
        told.clear(); bool with = false, without = false; const auto a = play(engine, L"Off", without), b = play(engine, L"TopLeft", with); int made = 0, wrong = 0, moved = 0;
        for (size_t i = 0; i < a.size() && a.size() == b.size(); ++i) { made += b[i].made; if (!b[i].made || !i) { wrong += !(a[i] == b[i]); continue; }
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const size_t k = size_t(y) * W + x; if (x < inW && y < inH) { wrong += b[i].luma[k] != b[i - 1].luma[k]; moved += a[i].luma[k] != b[i].luma[k]; } else if (x >= outW || y >= outH) wrong += b[i].luma[k] != a[i].luma[k]; } }
        CHECK(made == 3 && !wrong && moved && with && !without, "areas, engine %d: %d of %zu made, %d samples wrong, %d changed in the corner, said %d; without and with:\n%s", engine, made, b.size(), wrong, moved, with, told.c_str());
    }
    pm::test::SeedSetting(pm::settings::kRow_areas, L"Off");
}
}  // namespace

int main(int argc, char**)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // a run that is cut says how far it came
    if (argc == 2) { for (const int x : { 1, 2, 4 }) { bool vulkan = false; const auto a = Play(false, x, vulkan); uint64_t all = 0; for (const Shown& s : a) all = (all ^ s.hash ^ uint64_t(s.at)) * 1099511628211ull; std::printf("HASH vlc x%d %zu pictures %016llx\n", x, a.size(), (unsigned long long)all); } return 0; }
    _putenv_s("PUSHMPC_DISPLAY_HZ", "240");      // the screen every film here is shown on: a machine's own gives Auto another count (64 Hz on a hosted one: x2, and nothing is late)
    const bool vulkan = SameFilm(); if (vulkan) { Sought(); Overdue(); Interlaced(); Grain(1); Grain(2); }
    AddressAgain();
    Cannot(vulkan);
    Areas(vulkan);
    LateFilm();
    LateAlone();
    for (const bool drawn : { true, false }) LateByGrain(drawn);
    std::printf(fails ? "FAILED (%d)\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
