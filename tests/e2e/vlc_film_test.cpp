// pm_vlc_film_test: a film through VLC's filter as VLC runs it (tests/support/vlc_stand.h: the module's own sources without VLC) and the Vulkan engine: what the screen
// gets, with its dates.
//   Film grain removal: the same film with it and without gives the same pictures at the same dates, byte for byte while the film is clean (start, a cut, a seek, a
// gap, a pause, held drawings, interlaced video): VLC tells a filter of no end, so where a run ends the pictures that wait stay unseen, one interval more with
// removal. A film with grain: the meter reads it, and every picture, real or made, comes nearer to the clean film. Where it cannot run the log says why.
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
#include <random>
#include <string>
#include <vector>
#include "../../platform/store/setting_seed.h"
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
    Film(int x, bool stage = true, int engine = 3, int refuse = 0)
    {
        vlc_stand_cfg c{}; c.width = W; c.height = H; c.bits = 8; c.fps = kFps; c.smoother = x; c.engine = engine; c.out_stage = stage; c.refuse = refuse; c.user = this;
        c.shown = [](void* user, int64_t date, int made, const uint8_t* const plane[3], const int pitch[3]) {
            Film& f = *static_cast<Film*>(user); Shown s{ date - f.zero, made != 0, {}, 14695981039346656037ull }; s.luma.reserve(size_t(W) * H);
            for (int i = 0; i < 3; ++i) for (int y = 0; y < (i ? H / 2 : H); ++y) { const uint8_t* row = plane[i] + size_t(y) * size_t(pitch[i]); if (!i) s.luma.insert(s.luma.end(), row, row + W); for (int k = 0; k < (i ? W / 2 : W); ++k) s.hash = (s.hash ^ row[k]) * 1099511628211ull; }
            f.out.push_back(std::move(s)); };
        open = vlc_stand_open(&c) == 0;
    }
    ~Film() { close(); }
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
// A film without removal, with it, and once more without: on a full PC the engine's made pictures change over in the middle of a process, removal or not, and stay so. Where the two
// without are the same, the one between them is held against them byte for byte; where no try has that, the made ones count by their dates
struct Both { std::vector<Shown> a, b; bool steady = false; };
template <class Film> Both WithAndWithout(Film&& film)
{
    Both r; for (int n = 0; n < 4 && !r.steady; ++n) { r.a = film(false); r.b = film(true); r.steady = r.a == film(false); }
    if (!r.steady) { std::printf("  the engine's own pictures did not stay the same: the made ones are compared by their dates\n"); for (auto* v : { &r.a, &r.b }) for (Shown& s : *v) if (s.made) s.hash = 0; }
    return r;
}
// The engine's own motion search: NVIDIA's optical flow keeps a history over a break (gpu_engine.cpp MotionOf)
void OwnMotion(bool on) { _putenv_s("PUSHMPC_GPU_MOTION", on ? "blocks" : ""); }
// a clean film with everything in it that breaks its run
std::vector<Shown> Play(bool on, int x, bool& vulkan, int refuse = 0)
{
    CHECK(Set(on), "store GrainRemoval"); Film f(x, true, 3, refuse); CHECK(f.open, "x%d: the filter opens", x); vulkan = x == 1 && !on ? true : Said("GPU engine (Vulkan)"); if (!vulkan) return {};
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
        bool vulkan = false; Play(false, 2, vulkan); const auto [a, b, steady] = vulkan ? WithAndWithout([&](bool on) { return Play(on, x, vulkan, refuse); }) : Both{};
        if (!vulkan) { std::printf("skipped: no Vulkan engine\n"); const char* need = std::getenv("PM_REQUIRE_GPU"); CHECK(!need || need[0] != '1', "a Vulkan engine is required here"); return false; }
        const auto sought = [](const std::vector<Shown>& v) { return size_t(std::find_if(v.begin(), v.end(), [](const Shown& s) { return s.at >= kSought; }) - v.begin()); }; const size_t as = sought(a), bs = sought(b);
        const bool head = Less(a, 0, as, b, 0, bs, size_t(x)), tail = Less(a, as, a.size(), b, bs, b.size(), size_t(x)); const auto made = std::count_if(b.begin(), b.end(), [](const Shown& s) { return s.made; });
        std::printf("  clean film x%d%s: %zu pictures without removal, %zu with it; up to the seek %s, behind it %s\n", x, refuse ? ", a hand-over failed" : "", a.size(), b.size(), head ? "the same" : "NOT the same", tail ? "the same" : "NOT the same");
        CHECK(head && tail && (x > 1 || !made), "x%d%s: a clean film keeps its pictures, dates and bytes: %zu and %zu pictures, %d made", x, refuse ? ", a hand-over failed" : "", a.size(), b.size(), int(made));
        CHECK(vlc_stand_alive() == 0, "x%d: %d pictures were not given back", x, vlc_stand_alive());
    }
    return true;
}
void Interlaced()   // measured in the first pictures, then deinterlaced here: what waits at the switch goes out before the new pictures
{
    const auto film = [](bool on) { Set(on); Film f(2); std::vector<uint8_t> y(size_t(W) * H); for (int i = 0; i < 60; ++i) { pm_comb_synth8(y.data(), W, W, H, i, 1, 0); f.put(y, 0, i * kStep); } CHECK(Said("deinterlaced here"), "woven pictures are deinterlaced: %s", vlc_stand_log()); f.close(); return std::move(f.out); };
    const Both two = WithAndWithout(film); const std::vector<Shown> out[2] = { two.a, two.b };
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
void Cannot()
{
    Set(true);
    for (const auto& [stage, engine, why] : { std::tuple{ true, 1, "grain removal: off, the CPU engine has none" }, std::tuple{ false, 3, "grain removal: off, VLC has too few pictures" } }) {
        Film f(2, stage, engine); for (int i = 0; i < 4; ++i) f.put(Draw(i), i, i * kStep); const bool said = Said(why); f.close();
        CHECK(said && f.out.size() == 6 && f.out[2].luma == Draw(1), "'%s' is said and nothing waits: %zu pictures; %s", why, f.out.size(), vlc_stand_log()); }
}
void LateByGrain()
{
    const char* const bridge = std::getenv("PM_TEST_BRIDGE"); if (!bridge) { std::printf("skipped: no bridge is named, PushMPC's core is not tried\n"); return; }
    char here[MAX_PATH] = {}; GetModuleFileNameA(nullptr, here, MAX_PATH); const std::string beside = std::string(here, std::strrchr(here, '\\') + 1) + "pm_pushcore.dll"; CHECK(CopyFileA(bridge, beside.c_str(), FALSE), "the bridge stands beside the filter");
    const wchar_t* const core = _wgetenv(L"PM_TEST_CORE"); CHECK(core && RegSetKeyValueW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubFilter).c_str(), L"CoreFolder", REG_SZ, core, DWORD((wcslen(core) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS, "the core's folder is stored");
    // measured as drawn: the core hands out every picture. Held drawings are not re-timed: their own longer wait would hide this one
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); _putenv_s("PUSHMPC_VLC_DRAWN", "1"); CHECK(Set(true) && pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "the settings are stored");
    constexpr double kFilmS = 14, kEndS = 2; Film f(0, true, 2); CHECK(f.open, "the filter opens on the core"); int put = 0; const auto play = [&](double seconds) { const int first = put; const size_t had = f.out.size(); for (const ULONGLONG t0 = GetTickCount64(); double(GetTickCount64() - t0) < seconds * 1000; ++put) { f.put(Draw(put % grain_film::kDrawn), put, put * kStep); Sleep(2); } return double(f.out.size() - had) / (put - first); };
    play(kEndS); const double before = play(kEndS); play(kFilmS); const double after = play(kEndS); const bool ran = Said("pushcore: stub"); f.close();
    std::printf("  on PushMPC's core, without its grain: %.1f pictures for each of the film's, %.1f after %.0f s\n", before, after, kFilmS);
    CHECK(ran && before > 1.5 && after > before - 0.5, "a film without its grain on the core is not late: %.1f pictures for each, then %.1f; %s", before, after, vlc_stand_log());
    CHECK(vlc_stand_alive() == 0, "on the core: %d pictures were not given back", vlc_stand_alive());
}
}  // namespace

int main(int argc, char**)
{
    OwnMotion(true);
    if (argc == 2) { for (const int x : { 1, 2, 4 }) { bool vulkan = false; const auto a = Play(false, x, vulkan); uint64_t all = 0; for (const Shown& s : a) all = (all ^ s.hash ^ uint64_t(s.at)) * 1099511628211ull; std::printf("HASH vlc x%d %zu pictures %016llx\n", x, a.size(), (unsigned long long)all); } return 0; }
    if (SameFilm()) { Interlaced(); OwnMotion(false); Grain(1); Grain(2); }
    Cannot();
    LateByGrain();
    std::printf(fails ? "FAILED (%d)\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
