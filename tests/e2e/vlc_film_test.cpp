// pm_vlc_film_test: a film through VLC's filter as VLC runs it (tests/support/vlc_stand.h: the module's own sources without VLC) and the Vulkan engine: what the screen
// gets, with its dates.
//   Film grain removal: the same film with it and without gives the same pictures at the same dates, byte for byte while the film is clean (start, a cut, a seek, a
// gap, a pause, held drawings, interlaced video): VLC tells a filter of no end, so where a run ends the pictures that wait stay unseen, one interval more with
// removal. The film is the same on a full PC, where the module's own thread is always late. A film with grain: the meter reads it, and every picture, real or made,
// comes nearer to the clean film. Where it cannot run the log says why.
//   On PushMPC's core (PM_TEST_BRIDGE: its bridge, PM_TEST_CORE: the stub core's folder), which takes the grain out itself: a picture comes with the source picture after it, and that wait is
// no lateness: no made picture is given up for it. The same on pictures that lie on the graphics device, as VLC's hardware decoder hands them over: with removal every picture of the film keeps its
// date and comes once, through a cut, a seek, a gap, a pause and the setting changed in the film; on the PC's card (PM_TEST_CARD_CORE: the core itself) a grainy film loses its grain there and gets it back.
//   Beside an output that draws enlarged pictures (pm_enlarged.h) each picture of the film keeps its place, date and content, and brings the enlarged one with it; fifty films and
// seeks leave nothing behind. pm_vlc_film_test enlarged, enlarged-card: these rows alone
//   A core that is behind for a while takes pictures again as soon as it keeps up, and what is shown meanwhile is the film's. pm_vlc_film_test behind: these rows alone
//   A call into one of the module's own engines that stands: OwnStands. pm_vlc_film_test own: these rows alone; own-auto: those of Auto
//   pm_vlc_film_test hash: the outputs' hashes without removal, to hold two builds side by side
#include <windows.h>
#include <process.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include "../../base/fmt.h"
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "../../platform/store/setting_seed.h"
#include "../../engines/bounded_engine.h"
#include "../../engines/gpu/vk_context.h"
#include "../../engines/portable/pm_engine.h"
#include "../../engines/portable/portable_engine.h"
#include "../../engines/portable/programs.h"   // kGrainRows
#include "../../logic/auto/step/patience.h"
#include "../../logic/settings/core_wire.h"
#include "../comb_synth.h"
#include "../support/grain_film.h"
#include "../support/grain_slow.h"
#include "../support/live_seen.h"
#include "../support/vlc_stand.h"
#include "vlc_film_enlarged.h"   // what an output finds on a picture's texture, and what the process uses

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

namespace {
constexpr int kTen = 10;
constexpr int W = grain_film::kW, H = grain_film::kH, kFps = 24;
constexpr int64_t kStep = 1000000 / kFps, kAhead = 3600 * 1000000ll;   // the dates lie an hour ahead: every made picture has all the time it needs

struct Shown { int64_t at; bool made; std::vector<uint8_t> luma; uint64_t hash; std::vector<uint8_t> big = {}; bool operator==(const Shown& o) const { return at == o.at && hash == o.hash; } };
struct On { int where = VLC_STAND_MEMORY; bool poolOnly = false, hdr = false; };   // where the film's pictures lie
constexpr int kBy = 3;   // the enlarged pictures against the film's own size here
std::vector<uint8_t>* whole = nullptr;   // set: the last enlarged picture's light goes there at its own size
struct Film {
    std::vector<Shown> out; std::vector<uint8_t> big; int64_t zero = vlc_stand_now() + kAhead; bool open = false, ten = false;
    Film(int x, bool stage = true, int engine = 3, int refuse = 0, bool starved = false, int slow = 0, int clock = 1, int fails = 0, int failTimes = 0, bool written = false, int held = 0, On on = {})
    {
        vlc_stand_cfg c{}; c.width = W; c.height = H; c.bits = 8; c.fps = kFps; c.smoother = x; c.engine = engine; c.out_stage = stage; c.refuse = refuse; c.fails = fails; c.fail_times = failTimes; c.written = written; c.held_ms = held; c.starved = starved; c.slow_ms = slow; c.clock = clock; c.on = on.where; c.pool_only = on.poolOnly; c.hdr = on.hdr; if (on.hdr) c.bits = kTen; ten = on.hdr; c.user = this;
        c.shown = [](void* user, int64_t date, int made, const uint8_t* const plane[3], const int pitch[3]) {
            Film& f = *static_cast<Film*>(user); Shown s{ date - f.zero, made != 0, {}, 14695981039346656037ull }; s.luma.reserve(size_t(W) * H);
            for (int i = 0; i < 3; ++i) for (int y = 0; y < (i ? H / 2 : H); ++y) { const uint8_t* row = plane[i] + size_t(y) * size_t(pitch[i]); if (!i && !f.ten) s.luma.insert(s.luma.end(), row, row + W); for (int k = 0; !i && f.ten && k < W; ++k) s.luma.push_back(uint8_t(std::min(255, (reinterpret_cast<const uint16_t*>(row)[k] + 2) / 4))); for (int k = 0; k < (i ? W / 2 : W) * (f.ten ? 2 : 1); ++k) s.hash = (s.hash ^ row[k]) * 1099511628211ull; }
            s.big = std::move(f.big); f.big.clear(); f.out.push_back(std::move(s)); };
        if (on.where != VLC_STAND_MEMORY) c.texture = [](void* user, void* ctx, void* t) { auto* const c11 = static_cast<ID3D11DeviceContext*>(ctx); auto* const t11 = static_cast<ID3D11Texture2D*>(t); auto& big = static_cast<Film*>(user)->big; big = EnlargedLuma(c11, t11, W, H); if (whole && !big.empty()) *whole = EnlargedLuma(c11, t11, W * kBy, H * kBy); };
        open = vlc_stand_open(&c) == 0;
    }
    ~Film() { close(); }
    void shed() { for (Shown& s : out) if (!s.luma.empty()) { s.luma.clear(); s.luma.shrink_to_fit(); } }   // a long film: its pictures are not kept
    void close() { if (open) vlc_stand_close(); open = false; }
    void put(const std::vector<uint8_t>& luma, int colour, int64_t at)
    {
        std::vector<uint8_t> c[2]; for (int i = 0; i < 2; ++i) { c[i].resize(size_t(W / 2) * (H / 2)); for (size_t k = 0; k < c[i].size(); ++k) c[i][k] = uint8_t(100 + (k / 8 + size_t(colour) * 3 + size_t(i)) % 50); }
        if (!ten) { const uint8_t* const plane[3] = { luma.data(), c[0].data(), c[1].data() }; const int pitch[3] = { W, W / 2, W / 2 }; vlc_stand_put(plane, pitch, zero + at); return; }
        std::vector<uint16_t> t[3]; const uint8_t* plane[3]; const std::vector<uint8_t>* const from[3] = { &luma, &c[0], &c[1] }; for (int i = 0; i < 3; ++i) { t[i].assign(from[i]->begin(), from[i]->end()); for (uint16_t& v : t[i]) v = uint16_t(v * 4); plane[i] = reinterpret_cast<const uint8_t*>(t[i].data()); }
        const int pitch[3] = { W * 2, W, W }; vlc_stand_put(plane, pitch, zero + at);
    }
};
bool Set(bool on) { return pm::test::SeedSetting(pm::settings::kRow_grainRemoval, on ? L"On" : L"Off"); }
bool Said(const char* what) { return std::strstr(vlc_stand_log(), what) != nullptr; }
// another shot, as a cut finds it: darker, its drawing lies across the first one's and moves as far. The first one's negative has its spread of light: the core did not see that as a cut when another had just been
double Other(double picture, int x, int y) { const double u = y - 2.0 * picture, w = x - 1.0 * picture; return 45 + 26 * std::sin(0.11 * u + 0.05 * w) * std::cos(0.07 * w - 0.03 * u); }
const std::vector<uint8_t>& Draw(double picture, bool other = false)   // each is drawn once: the films here show the same forty thousands of times
{
    static std::map<std::pair<double, bool>, std::vector<uint8_t>> all; std::vector<uint8_t>& v = all[{ picture, other }]; if (!v.empty()) return v;
    v.resize(size_t(W) * H); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) v[size_t(y) * W + x] = uint8_t((other ? Other(picture, x, y) : grain_film::Luma(picture, x, y)) + 0.5);
    return v;
}

constexpr int64_t kSought = 1000 * kStep;
// a clean film with everything in it that breaks its run
constexpr int kAuto = 0, kCpu = 1, kVulkan = 3;   // the filter's word for its engine: the best that runs, the processor's, the Vulkan one or none
std::vector<Shown> Play(bool on, int x, bool& there, int refuse = 0, bool starved = false, int engine = kVulkan)   // there: the engine asked for runs
{
    CHECK(Set(on), "store GrainRemoval"); Film f(x, true, engine, refuse, starved); CHECK(f.open, "x%d: the filter opens", x); there = x == 1 && !on ? true : Said(engine == kCpu ? "CPU engine" : "GPU engine (Vulkan)"); if (!there) return {};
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
bool SameFilm(int engine = kVulkan)
{
    for (const auto& [x, refuse] : { std::pair{ 1, 0 }, std::pair{ 2, 0 }, std::pair{ 4, 0 }, std::pair{ 1, 4 }, std::pair{ 2, 4 } }) {   // refuse: a hand-over fails in the middle
        bool vulkan = false; const auto b = (Play(false, 2, vulkan, 0, false, engine), vulkan ? Play(true, x, vulkan, refuse, false, engine) : std::vector<Shown>{}), a = vulkan ? Play(false, x, vulkan, refuse, false, engine) : b;
        if (!vulkan) { std::printf("NOT EXERCISED: no Vulkan engine: %s\n", vlc_stand_log()); const char* need = std::getenv("PM_REQUIRE_GPU"); CHECK(!need || need[0] != '1', "a Vulkan engine is required here"); return false; }
        const auto sought = [](const std::vector<Shown>& v) { return size_t(std::find_if(v.begin(), v.end(), [](const Shown& s) { return s.at >= kSought; }) - v.begin()); }; const size_t as = sought(a), bs = sought(b);
        const bool head = Less(a, 0, as, b, 0, bs, size_t(x)), tail = Less(a, as, a.size(), b, bs, b.size(), size_t(x)); const auto made = std::count_if(b.begin(), b.end(), [](const Shown& s) { return s.made; });
        std::printf("  clean film x%d%s: %zu pictures without removal, %zu with it; up to the seek %s, behind it %s\n", x, refuse ? ", a hand-over failed" : "", a.size(), b.size(), head ? "the same" : "NOT the same", tail ? "the same" : "NOT the same");
        CHECK(head && tail && (x > 1 || !made), "x%d%s: a clean film keeps its pictures, dates and bytes: %zu and %zu pictures, %d made", x, refuse ? ", a hand-over failed" : "", a.size(), b.size(), int(made));
        if (!refuse) for (const bool on : { false, true }) CHECK(Play(on, x, vulkan, 0, true, engine) == (on ? b : a), "x%d, removal %s: another film on a full PC", x, on ? "on" : "off");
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
// what taking grain out and putting it back take is given, not measured: on a full PC they would find themselves too slow, which is another row's matter (GrainTooSlow)
void GrainHasTheTime()
{
    constexpr double kMs = 0.1; const int64_t now = pm::cost_file::NowMs(); std::string why; const auto card = pmvs::gpu::Context::Get({}, why);
    for (const char* const what : { pm::learned::kGrain, pm::learned::kGrainBack }) CHECK(pm::test::GrainFilmsHere(pmvs::portable::kGrainRows, now, W, H, kMs, 0, what) && (!card || pm::test::GrainFilmsOn(card->Info().name, "vulkan", card->Info().driver, now, W, H, kMs, what)), "three films' figures are stored: %s", what);
}
void Grain(int x, int engine = kVulkan, bool back = false, On on = {})   // nothing pinned: the meter reads the film, and what is shown is nearer to the clean one; back: as far from it as the film came, real and made alike
{
    CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRestore, back ? L"On" : L"Off"), "store GrainRestore"); GrainHasTheTime();
    // there: on the device every picture goes through the core, so another one is no cleaned one: judged once the meter has read the film
    constexpr int kFilm = 600, kWant = 20, kSettled = 250; Set(true); const bool there = on.where != VLC_STAND_MEMORY; std::mt19937 rng(3); std::normal_distribution<double> noise(0, grain_film::kGrain); std::vector<std::vector<uint8_t>> grainy;
    for (int i = 0; i < grain_film::kDrawn; ++i) { grainy.emplace_back(size_t(W) * H); for (int y = 0; y < H; ++y) for (int c = 0; c < W; ++c) grainy.back()[size_t(y) * W + c] = uint8_t(grain_film::Luma(i, c, y) + noise(rng) + 0.5); }
    const auto apart = [](const std::vector<uint8_t>& v, double picture) { double e = 0; for (int y = 0; y < H; ++y) for (int c = 0; c < W; ++c) { const double d = v[size_t(y) * W + c] - grain_film::Luma(picture, c, y); e += d * d; } return e / (double(W) * H); };
    Film f(x, true, engine, 0, false, 0, 1, 0, 0, false, 0, on); int put = 0, real = 0, made = 0, seen = 0, misplaced = 0; double was = 0, is = 0, between = 0; size_t looked = 0; bool colour = true; (void)colour;
    for (; put < kFilm && (real < kWant || (x > 1 && made < kWant)); ++put) {
        f.put(grainy[grain_film::At(put)], 0, put * kStep);
        for (; looked < f.out.size(); ++looked) { Shown& s = f.out[looked]; const int64_t slot = (s.at * x + kStep / 2) / kStep; misplaced += slot != seen++; const int before = int(slot / x), sub = int(slot % x); const auto &a = grainy[grain_film::At(before)], &b = grainy[grain_film::At(before + 1)];
            const double p0 = double(grain_film::At(before)), p1 = double(grain_film::At(before + 1));
            if (!sub) { if (there ? before >= kSettled : s.luma != a) { ++real; was += apart(a, p0); is += apart(s.luma, p0); } } else if (real > 1 && a != b) { ++made; between += apart(s.luma, p0 + (p1 - p0) * sub / x); }
            s.luma.clear(); s.luma.shrink_to_fit(); }
        Sleep(DWORD(there ? 15 : grain_film::Pause(put, real > 0)));
    }
    const bool told = there ? back : Said(", as much grain put back"), runs = !there || Said("grain removal on"); CHECK(runs, "x%d on the card: grain removal does not run: %s", x, vlc_stand_log()); f.close(); pm::test::SeedSetting(pm::settings::kRow_grainRestore, L"Off"); std::printf("  a film with grain%s, engine %d, x%d: %d pictures in, %d shown without their grain: error %.3f was %.3f; %d made ones: %.3f\n", back ? ", put back" : "", engine, x, put, real, real ? is / real : 0, real ? was / real : 0, made, made ? between / made : 0);
    CHECK(told == back, "grain put back: %s", vlc_stand_log());
    if (back) { const double came = was / std::max(real, 1), shown = is / std::max(real, 1), mid = between / std::max(made, 1);
        CHECK(real >= kWant && !misplaced && shown > 0.72 * came && shown < 1.32 * came && (x == 1 || (made >= kWant && mid > 0.72 * came && mid < 1.5 * came)), "put back, x%d: error %.3f of %.3f, over made ones %.3f, %d out of place", x, shown, came, mid, misplaced);
        CHECK(vlc_stand_alive() == 0, "%d pictures were not given back", vlc_stand_alive()); return; }
    CHECK(real >= kWant && is < 0.6 * was && !misplaced, "a film with grain, x%d: %d cleaned, error %.3f was %.3f, %d out of place", x, real, is / std::max(real, 1), was / std::max(real, 1), misplaced);
    CHECK(x == 1 || (made >= kWant && between / made < 0.6 * was / real), "a film with grain, x%d: the made pictures have grain: %.3f of %.3f", x, between / std::max(made, 1), was / std::max(real, 1));
    CHECK(vlc_stand_alive() == 0, "%d pictures were not given back", vlc_stand_alive());
}
void Cannot(bool vulkan)
{
    Set(true);
    for (const auto& [stage, engine, why] : { std::tuple{ false, kVulkan, "grain removal: off, VLC has too few pictures" } }) {
        if (engine == kVulkan && !vulkan) { std::printf("skipped (no Vulkan engine): '%s'\n", why); continue; }
        Film f(2, stage, engine); for (int i = 0; i < 4; ++i) f.put(Draw(i), i, i * kStep); const bool said = Said(why); f.close();
        CHECK(said && f.out.size() == 6 && f.out[2].luma == Draw(1), "'%s' is said and nothing waits: %zu pictures; %s", why, f.out.size(), vlc_stand_log()); }
}
// A film that does not keep up on the processor's engine (logic/auto/step/playing.h), at real dates: the count goes down and is back after a seek. Asked for too late (nothing was
// left of a picture's time; now and then the engine is held up, as on a full PC: the pairs it had time for speak for it) and at the user's own count it stays. On the Vulkan engine without its grain and
// with an area left alone: neither is given up
void LateFilm()
{
    pmvs::portable::Costs().Give(pmvs::portable::KeyOf(W, H, 8, 0, pm::wire::CpuLevel(1)), { 2, 1, 0.2 });   // as measured on a quick PC: what Auto plans with
    const struct { const char* id; int x, slow; int64_t ahead; bool late; int engine, clock = 1, held = 0; } rows[] = { { "the processor's engine, late", 0, 15, 200000, true, 1 }, { "the processor's engine, asked for too late", 0, 0, -500000, false, 1, 1, 200 }, { "the processor's engine, the user's own count", 4, 15, 200000, false, 1 }, { "the Vulkan engine, late, without its grain and with an area", 0, 15, 200000, true, 3, 4 } };   // ms: four made pictures are more than a picture's time
    for (const auto& w : rows) {
        const bool both = w.engine == 3; CHECK(Set(both) && pm::test::SeedSetting(pm::settings::kRow_areas, both ? L"TopLeft" : L"Off"), "the settings are stored");
        Film f(w.x, true, w.engine, 0, false, w.slow, w.clock, 0, 0, false, w.held); CHECK(f.open, "the filter opens"); if (both && !Said("GPU engine (Vulkan)")) { std::printf("NOT EXERCISED: no Vulkan engine is late\n"); continue; } int corner = 0, left = 0; f.zero = vlc_stand_now() + w.ahead; int put = 0;
        // pictures of a second of the film, for each of its own; the player gives each source picture `ahead` of its date
        const auto second = [&] { const int from = put; const size_t had = f.out.size(); for (; put < from + kFps; ++put) { for (const int64_t at = f.zero - w.ahead + put * kStep; vlc_stand_now() < at;) Sleep(1); f.put(Draw(put % grain_film::kDrawn), 0, put * kStep); }
            for (size_t i = std::max<size_t>(had, 1); both && i < f.out.size(); ++i) if (const auto &a = f.out[i - 1].luma, &b = f.out[i].luma; f.out[i].made && !a.empty()) { ++corner; bool same = true; for (int y = 0; y < H * 3 / 20 - 8; ++y) same = same && std::equal(b.begin() + ptrdiff_t(y) * W, b.begin() + ptrdiff_t(y) * W + W / 5 - 8, a.begin() + ptrdiff_t(y) * W); left += same; }
            f.shed(); return double(f.out.size() - had) / kFps; };
        second(); const double k = second(); double now = k; for (int s = 0; s < (w.late ? 30 : 6) && !(w.late && now < k - 0.9); ++s) now = second();
        double back = 0; if (w.late) { vlc_stand_flush(); back = second(); back = std::max(back, second()); }   // back in either: where the PC is full the second one may lie behind the next judgement
        std::printf("  %s: x%.1f, then x%.1f, after a seek x%.1f; the area in %d of %d made pictures\n", w.id, k, now, back, left, corner); const bool said = Said("pictures a frame from here"); const bool cleaned = Said("grain removal: on"); f.close();
        CHECK(!both || (corner && left == corner && cleaned && !Said("grain removal: off")), "%s: the area in %d of %d made pictures, grain removal %d; %s", w.id, left, corner, cleaned, vlc_stand_log());
        CHECK(k > 1.9 && (w.late ? now < k - 0.9 && back > k - 0.5 && said : now > k - 0.5 && !said), "%s: x%.1f, then x%.1f, after a seek x%.1f; %s", w.id, k, now, back, vlc_stand_log());
    }
    pm::test::SeedSetting(pm::settings::kRow_areas, L"Off");
}
// Too late for any added picture: the film's own go on, no motion is searched for a pair that gets none, and a drawing held for two pictures is shown twice as it came. One made picture takes six of
// the film's, so the worker comes too late to most pairs and makes none of them: those may not hide that it is too much
void LateAlone()
{
    pmvs::portable::Costs().Give(pmvs::portable::KeyOf(W, H, 8, 0, pm::wire::CpuLevel(1)), { 2, 1, 0.2 }); CHECK(Set(false), "store GrainRemoval"); Film f(0, true, 1, 0, false, 240); f.zero = vlc_stand_now() + 200000; int put = 0;
    const auto second = [&] { const size_t had = f.out.size(); f.shed(); for (const int from = put; put < from + kFps; ++put) { for (const int64_t at = f.zero - 200000 + put * kStep; vlc_stand_now() < at;) Sleep(1); f.put(Draw(put / 2 % grain_film::kDrawn), 0, put * kStep); } return int(f.out.size() - had); };
    int now = second(); const int first = now; for (int s = 0; s < 40 && now > kFps; ++s) now = second();
    const uint64_t was = vlc_stand_pairs(); const size_t had = f.out.size(); second(); const uint64_t searched = vlc_stand_pairs() - was; const auto made = std::count_if(f.out.begin() + ptrdiff_t(had), f.out.end(), [](const Shown& s) { return s.made; });
    vlc_stand_flush(); second(); const uint64_t again = vlc_stand_pairs() - was - searched; std::printf("  late for any added picture: %d, then %d pictures a second; motion for %d pairs of the next one, for %d after a seek\n", first, now, int(searched), int(again));
    CHECK(first > kFps && now == kFps && !made && !searched && again, "late for any added picture: %d, then %d a second, %d made, motion for %d pairs, %d after a seek; %s", first, now, int(made), int(searched), int(again), vlc_stand_log());
}
bool Core(const char* folder)   // the bridge stands beside the filter, the core's folder is stored; one core a process
{
    const char *const bridge = std::getenv("PM_TEST_BRIDGE"), *const core = std::getenv(folder); if (!bridge || !core) { std::printf("NOT EXERCISED: no bridge or core is named (%s)\n", folder); return false; }
    char here[MAX_PATH] = {}; GetModuleFileNameA(nullptr, here, MAX_PATH); static bool stands = false; const std::string beside = std::string(here, std::strrchr(here, '\\') + 1) + "pm_pushcore.dll"; CHECK(stands = stands || CopyFileA(bridge, beside.c_str(), FALSE) || GetLastError() == ERROR_SHARING_VIOLATION, "the bridge stands beside the filter");   // held: by the process that has just put it there and started this one
    const std::wstring at(core, core + std::strlen(core)); CHECK(RegSetKeyValueW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubFilter).c_str(), L"CoreFolder", REG_SZ, at.c_str(), DWORD((at.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS, "the core's folder is stored");
    return true;
}
void LateByGrain(bool drawn)
{
    if (!Core("PM_TEST_CORE")) return;
    // the core hands out every picture then, also of a film that is not measured as drawn. Held drawings are not re-timed: their own longer wait would hide this one
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); SetEnvironmentVariableA("PUSHCORE_STUB_APART", "1"); _putenv_s("PUSHMPC_VLC_DRAWN", drawn ? "1" : ""); CHECK(Set(true) && pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "the settings are stored");
    // a second of the film at least, however few pictures a full PC takes in the time: the last pair is still on its way when the count is read
    constexpr double kFilmS = 14, kEndS = 2; Film f(0, true, 2); CHECK(f.open, "the filter opens on the core"); int put = 0; const auto play = [&](double seconds) { const int first = put; const size_t had = f.out.size(); for (const ULONGLONG t0 = GetTickCount64(); double(GetTickCount64() - t0) < seconds * 1000 || put - first < kFps; ++put) { f.put(Draw(put % grain_film::kDrawn), put, put * kStep); Sleep(2); } return double(f.out.size() - had) / (put - first); };
    play(kEndS); const double before = play(kEndS); play(kFilmS); const double after = play(kEndS); const bool ran = Said("pushcore: stub"); f.close(); const bool all = Said(" 0 not delivered"); const char* const id = drawn ? "drawn" : "not drawn";
    std::printf("  on PushMPC's core, without its grain, %s: %.1f pictures for each of the film's, %.1f after %.0f s\n", id, before, after, kFilmS);
    CHECK(ran && before > 1.5 && after > before - 0.5 && all, "a film without its grain on the core, %s, is not late: %.1f pictures for each, then %.1f; %s", id, before, after, vlc_stand_log());
    CHECK(vlc_stand_alive() == 0, "on the core: %d pictures were not given back", vlc_stand_alive());
}
// ---- pictures on the graphics device. What each shown one has to be: the film's picture of its date, or between two of them where the core adds some
struct Put { int64_t at; double picture; bool other; int run; };   // run: up to a seek
double Off(const std::vector<uint8_t>& v, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, double t) { double e = 0; for (size_t i = 0; i < v.size(); ++i) e += std::abs(v[i] - (a[i] * (1 - t) + b[i] * t)); return e / double(v.size()); }
// a shown picture that is not the film's of its date: where it stands, and which drawing it is nearest to
std::string Foreign(const Shown& s, const std::vector<Put>& film, size_t next)
{
    const auto name = [&](size_t i) { return i < film.size() ? pm::Fmt("%.0f%s", film[i].picture, film[i].other ? " other" : "") : std::string("none"); };
    double least = 1e9; std::string nearest; for (int d = 0; d < grain_film::kDrawn; ++d) for (const bool other : { false, true }) { const auto& v = Draw(d, other); if (const double e = Off(s.luma, v, v, 0); e < least) { least = e; nearest = pm::Fmt("%d%s", d, other ? " other" : ""); } }
    return pm::Fmt(" foreign: %.2f pictures into the film's %zu, between drawings %s and %s, nearest to %s (%.1f codes off)%s;", next && next < film.size() ? double(next - 1) + double(s.at - film[next - 1].at) / double(film[next].at - film[next - 1].at) : double(next), film.size(), name(next - 1).c_str(), name(next).c_str(), nearest.c_str(), least, s.big.empty() ? "" : ", enlarged");
}
// every picture of the film once, in order, at its own date and as it is, but the last `unseen` of each run; what else is shown lies between two neighbours
void Whole(const char* id, const std::vector<Put>& film, const std::vector<Shown>& out, int unseen, double most = 2, bool core = false)   // core: the core itself, which holds the picture before a cut until the new shot's own first one; its stand-in lays one over the other
{
    std::string where;
    size_t lost = 0, twice = 0, other = 0, out_of = 0, made = 0; double worst = 0; const auto want = [&](size_t i) { return std::count_if(film.begin() + ptrdiff_t(i) + 1, film.end(), [&](const Put& q) { return q.run == film[i].run; }) >= unseen; };
    for (size_t i = 1; i < out.size(); ++i) out_of += out[i].at <= out[i - 1].at;
    for (size_t i = 0; i < film.size(); ++i) { const auto n = std::count_if(out.begin(), out.end(), [&](const Shown& s) { return s.at == film[i].at; }); if (!n && want(i)) { ++lost; const auto left = std::count_if(film.begin() + ptrdiff_t(i) + 1, film.end(), [&](const Put& q) { return q.run == film[i].run; }); where += pm::Fmt(" lost: run %d, %d before its end;", film[i].run, int(left)); } twice += n > 1; }
    for (const Shown& s : out) { const auto next = std::find_if(film.begin(), film.end(), [&](const Put& q) { return q.at >= s.at; }); double e = 1e9;
        if (next != film.end() && next->at == s.at) { const auto& d = Draw(next->picture, next->other); e = Off(s.luma, d, d, 0); }
        else if (next != film.end() && next != film.begin() && next[-1].run == next->run && next->at - next[-1].at < 2 * kStep) { ++made; e = Off(s.luma, Draw(next[-1].picture, next[-1].other), Draw(next->picture, next->other), double(s.at - next[-1].at) / double(next->at - next[-1].at));
            if (core && next[-1].other == next->other && std::abs(next->picture - next[-1].picture) > 1) e = 0;   // where this film jumps by several drawings the core's motion search shows a way of its own: its place counts there
            if (core && next[-1].other != next->other) { const auto& d = Draw(next[-1].picture, next[-1].other); e = Off(s.luma, d, d, 0); } }
        if (e > most) { ++other; where += Foreign(s, film, size_t(next - film.begin())); } worst = std::max(worst, e); }
    std::printf("  on the graphics device, %s: %zu pictures of the film, %zu shown, %zu of them made; at most %.2f codes off on average\n", id, film.size(), out.size(), made, worst);
    CHECK(!lost && !twice && !other && !out_of, "on the graphics device, %s: %zu lost, %zu twice, %zu show another picture (%.1f), %zu out of order;%s %s", id, lost, twice, other, worst, out_of, where.c_str(), vlc_stand_log());
    CHECK(vlc_stand_alive() == 0, "on the graphics device, %s: %d pictures were not given back", id, vlc_stand_alive());
}
// the core is behind at a film's start, as on a full PC, and takes no picture until the ones it has made are fetched; then it keeps up. While it is behind each made picture is one
// of the film, the real one before it where it did not come; from there on each pair has its own again. x2: the made ones alone are the core's, and they go through the filter's jobs
void Behind(bool device)
{
    if (!Core("PM_TEST_CORE")) return;
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); _putenv_s("PUSHMPC_VLC_DRAWN", ""); CHECK(Set(false) && pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "the settings are stored");
    constexpr int kBehind = 30, kAfter = 24, kReadyMs = 1500, kFirst = 2; const char* const id = device ? "on the graphics device" : "in memory", *const ready = "PUSHCORE_STUB_READY_MS";
    Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { device ? VLC_STAND_WARP : VLC_STAND_MEMORY }); CHECK(f.open, "the core behind, %s: the filter opens: %s", id, vlc_stand_log()); if (!f.open) return;
    std::vector<Put> film; const auto put = [&](int n, int64_t from) { for (int i = 0; i < n; ++i) { film.push_back({ from + i * kStep, double(int(film.size()) % grain_film::kDrawn), false, 0 }); f.put(Draw(film.back().picture), 0, film.back().at); Sleep(10); } };
    SetEnvironmentVariableA(ready, std::to_string(kReadyMs).c_str()); f.zero -= 2 * kAhead; put(kBehind, 0); SetEnvironmentVariableA(ready, nullptr); Sleep(kReadyMs);
    put(kAfter, 2 * kAhead); CHECK(Said("pushcore: stub"), "the core behind, %s: the core runs: %s", id, vlc_stand_log()); f.close(); int other = 0, made = 0, own = 0;
    for (const Shown& s : f.out) { const auto next = std::find_if(film.begin(), film.end(), [&](const Put& q) { return q.at >= s.at; }); if (next == film.end() || next->at == s.at || next == film.begin()) continue;
        const auto &a = Draw(next[-1].picture), &b = Draw(next->picture); const bool mid = Off(s.luma, a, b, 0.5) < 2; ++made; other += !mid && Off(s.luma, a, a, 0) >= 2; own += mid && next - film.begin() > kBehind; }
    std::printf("  the core behind, %s: %zu shown, %d between two of the film, %d of them no picture of it; then %d of %d pairs have their own\n", id, f.out.size(), made, other, own, kAfter - 1);
    CHECK(made >= kBehind && !other && own >= kAfter - 1 - kFirst, "the core behind, %s: %d of %d made pictures are none of the film's, and once it keeps up %d of %d pairs have their own; %s", id, other, made, own, kAfter - 1, vlc_stand_log());
    CHECK(Said(" 0 errors"), "the core behind, %s: being busy is no error: %s", id, vlc_stand_log());
    CHECK(vlc_stand_alive() == 0, "the core behind, %s: %d pictures were not given back", id, vlc_stand_alive());
}
#include "vlc_film_stands.h"   // a call into the core that does not come back
void OnDevice()
{
    if (!Core("PM_TEST_CORE")) return;
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); _putenv_s("PUSHMPC_VLC_DRAWN", ""); CHECK(pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "store Animation"); constexpr int kCore = 2;
    const auto play = [&](const char* id, int x, bool on, On where, bool changes) {   // changes: the setting is switched there and back while it plays
        Set(on); std::vector<Put> film; Film f(x, true, kCore, 0, false, 0, 1, 0, 0, false, 0, where); CHECK(f.open, "%s: the filter opens: %s", id, vlc_stand_log()); if (!f.open) return std::tuple{ film, std::move(f.out), false, false, std::string(id) }; int64_t t = 0; int run = 0;
        const auto part = [&](int from, int n, bool other = false, int held = 1) { for (int i = 0; i < n; ++i, t += kStep) { film.push_back({ t, double((from + i / held) % grain_film::kDrawn), other, run }); f.put(Draw(film.back().picture, other), i / held, t); } };
        const auto change = [&](bool to) {   // the film goes on until the core runs that way: the log says which. It says so too when the bridge has seen the change, with what still runs until the new graph is there
            if (!changes) return; const char* const line = "pushcore runs from here"; const auto told = [&] { const char* last = nullptr; for (const char* at = vlc_stand_log(); (at = std::strstr(at, line)) != nullptr; ++at) last = at; return last ? std::string(last, std::strcspn(last, "\n")) + std::to_string(last - vlc_stand_log()) : std::string(); };
            constexpr ULONGLONG kMostMs = 90000; const std::string was = told(); const auto runs = [&] { const std::string now = told(); return now != was && (now.find("grain removal on") != std::string::npos) == to; };
            Set(to); int n = 0; for (const ULONGLONG t0 = GetTickCount64(); !runs() && GetTickCount64() - t0 < kMostMs; ++n) { part(n % grain_film::kDrawn, 1); Sleep(10); }
            CHECK(runs(), "%s: removal %d did not come in %d pictures: %s", id, to, n, vlc_stand_log()); part(3, 8); };
        part(0, 6); part(6, 4, true); change(!on); part(10, 12);
        vlc_stand_flush(); ++run; t = kSought; part(20, 5); t += 20 * kStep; part(3, 4); Sleep(300); part(7, 4); change(on); part(12, 9, false, 3); part(16, 5);
        const bool ran = Said("zero copy on the player's D3D11 device"), removes = Said("grain removal on"); f.close(); return std::tuple{ film, std::move(f.out), ran, removes, std::string(id) }; };
    const On warp{ VLC_STAND_WARP }; std::vector<Shown> without[3];
    for (const int x : { 1, 2 }) { auto [film, out, ran, removes, id] = play("removal off", x, false, warp, false); CHECK(ran == (x > 1) && !removes, "x%d, removal off: the core runs %d", x, ran); Whole((id + ", x" + std::to_string(x)).c_str(), film, out, x > 1); without[x] = std::move(out); }
    CHECK(std::none_of(without[1].begin(), without[1].end(), [](const Shown& s) { return s.made; }), "removal off, x1: the film's own pictures go on");
    for (const int x : { 1, 2 }) { auto [film, out, ran, removes, id] = play("removal on", x, true, warp, false); CHECK(ran && removes, "x%d, removal on: the core runs %d; %s", x, ran, vlc_stand_log()); Whole((id + ", x" + std::to_string(x)).c_str(), film, out, 1); }
    for (const bool on : { false, true }) { auto [film, out, ran, removes, id] = play(on ? "removal switched off and on again" : "removal switched on and off again", 2, on, warp, true); CHECK(ran, "%s: %s", id.c_str(), vlc_stand_log()); Whole(id.c_str(), film, out, 1); }
    { auto [film, out, ran, removes, id] = play("HDR10, removal on, x2", 2, true, { VLC_STAND_WARP, false, true }, false); CHECK(ran && removes, "%s: %s", id.c_str(), vlc_stand_log()); Whole(id.c_str(), film, out, 1); }
    { auto [film, out, ran, removes, id] = play("only VLC's own pool, removal on, x2", 2, true, { VLC_STAND_WARP, true }, false); CHECK(ran && !removes && out == without[2], "%s: the film without removal: %zu and %zu pictures, removal %d; %s", id.c_str(), out.size(), without[2].size(), removes, vlc_stand_log()); }
    {   // interlaced: measured in the first pictures, then they pass as they are; what waited goes out before them
        Set(true); std::vector<int64_t> at; Film f(2, true, kCore, 0, false, 0, 1, 0, 0, false, 0, warp); std::vector<uint8_t> y(size_t(W) * H); for (int i = 0; i < 60; ++i) { pm_comb_synth8(y.data(), W, W, H, i, 1, 0); f.put(y, 0, i * kStep); }
        const bool passes = Said("interlaced input: no frame generation from here"); const std::string log = vlc_stand_log(); f.close(); int lost = 0, twice = 0; for (int i = 0; i < 60; ++i) { const auto n = std::count_if(f.out.begin(), f.out.end(), [&](const Shown& s) { return s.at == i * kStep; }); lost += !n; twice += n > 1; }
        const bool order = std::is_sorted(f.out.begin(), f.out.end(), [](const Shown& a, const Shown& b) { return a.at < b.at; });
        std::printf("  on the graphics device, interlaced, removal on: %zu shown of 60, %d lost\n", f.out.size(), lost); CHECK(passes && !lost && !twice && order && vlc_stand_alive() == 0, "interlaced on the graphics device: %d lost, %d twice, in order %d; %s", lost, twice, order, log.c_str());
    }
    Set(false);
}
// an enlarged picture's luma against the film's own, enlarged between its pixels: at its edges, where a scaler shows: on average, what one place in ten reaches, and how many places that were
std::tuple<double, double, size_t> Against(const std::vector<uint8_t>& big, const std::vector<uint8_t>& small)
{
    constexpr int by = kBy, w = W * by, h = H * by; std::vector<double> off; double sum = 0;
    for (int y = by; y < h - by; ++y) for (int x = by; x < w - by; ++x) {
        const double u = (x + 0.5) / by - 0.5, v = (y + 0.5) / by - 0.5; const int a = int(u), b = int(v); const double p = u - a, q = v - b; const auto at = [&](int i, int j) { return double(small[size_t(j) * W + i]); };
        constexpr double kEdge = 8; const auto [low, top] = std::minmax({ at(a, b), at(a + 1, b), at(a, b + 1), at(a + 1, b + 1) }); if (top - low < kEdge) continue;
        off.push_back(std::fabs(big[size_t(y) * w + x] - ((at(a, b) * (1 - p) + at(a + 1, b) * p) * (1 - q) + (at(a, b + 1) * (1 - p) + at(a + 1, b + 1) * p) * q))); sum += off.back();
    }
    if (off.empty()) return { 0, 0, 0 };
    const auto high = off.end() - 1 - ptrdiff_t(off.size() / 10); std::nth_element(off.begin(), high, off.end()); return { sum / double(off.size()), *high, off.size() };
}
// VLC's output draws enlarged pictures: the wish as the output says it, with a pinned model, so that no film has to be measured as drawn first
void Asks(bool on) { pmpc::Wish(static_cast<ID3D11Device*>(vlc_stand_device()), { on ? 1920u : 0u, on ? 1440u : 0u, 0, 0, 1, 0, 1 }); }
void Bigger(int where)
{
    const bool card = where == VLC_STAND_CARD; SetEnvironmentVariableA("PUSHCORE_STUB_SR", "1"); SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); constexpr int kCore = 2; Set(false);
    CHECK(pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "store Animation");
    for (const bool hdr : { false, true }) for (const int x : { 1, 2, 3 }) {
        if (x == 1) Set(true);   // the filter has the core at x1 for grain removal alone
        const std::string id = std::string(hdr ? "HDR10, " : "") + "enlarged beside it, x" + std::to_string(x); std::vector<Put> film; Film f(x, true, kCore, 0, false, 0, 1, 0, 0, false, 0, { where, false, hdr });
        CHECK(f.open, "%s: the filter opens: %s", id.c_str(), vlc_stand_log()); if (!f.open) return;
        int64_t t = 0; int run = 0; const auto part = [&](int from, int n, bool other = false, int held = 1) { for (int i = 0; i < n; ++i, t += kStep) { film.push_back({ t, double((from + i / held) % grain_film::kDrawn), other, run }); f.put(Draw(film.back().picture, other), i / held, t); } };
        const auto until = [&](bool big) { Asks(big); constexpr ULONGLONG kMostMs = 90000; int n = 0; for (const ULONGLONG t0 = GetTickCount64(); (f.out.empty() || f.out.back().big.empty() == big) && GetTickCount64() - t0 < kMostMs; ++n) { part(n % grain_film::kDrawn, 1); Sleep(10); } return !f.out.empty() && f.out.back().big.empty() != big; };
        const auto bigs = [&](size_t from) { return size_t(std::count_if(f.out.begin() + ptrdiff_t(from), f.out.end(), [](const Shown& s) { return !s.big.empty(); })); };
        part(0, 6);
        if (!until(true)) { if (card) std::printf("NOT EXERCISED: no enlarged picture came from this PC's card in time (no anime model for it, or its graph took too long to open): %s\n", vlc_stand_log()); else CHECK(false, "%s: no enlarged picture came: %s", id.c_str(), vlc_stand_log()); Set(false); return; }
        const size_t from = f.out.size(); part(6, 4, true); part(10, 12); vlc_stand_flush(); ++run; t = kSought; part(20, 5); t += 20 * kStep; part(3, 4); Sleep(300); part(7, 4); part(12, 9, false, 3); const size_t all = f.out.size() - from, big = bigs(from);
        const bool gone = until(false); const size_t back = f.out.size(); part(4, 6); const size_t still = bigs(back); const bool again = until(true); part(3, 6); double apart = 0; for (const Shown& s : f.out) if (!s.big.empty()) apart = std::max(apart, Off(s.big, s.luma, s.luma, 0));
        if (x == 1 && card) {   // for people: what a change of look would be
            std::vector<uint8_t> big; whole = &big; for (int i = 0; i < 200 && big.empty(); ++i) { part(i % 4, 1); Sleep(20); } whole = nullptr; const auto at = std::find_if(f.out.rbegin(), f.out.rend(), [](const Shown& s) { return !s.big.empty(); });
            if (at != f.out.rend() && !big.empty()) { const auto [mean, high, places] = Against(big, at->luma); if (places) std::printf("  %s: an enlarged picture against one scaled plainly: at the film's edges (%zu places) %.1f codes apart on average, %.0f or more at one place in ten\n", id.c_str(), places, mean, high); else std::printf("  %s: this film's picture has no edges to hold an enlarged one against a plain one\n", id.c_str()); }
        }
        const double most = card ? 6 : 2;   // on the card a real model draws them
        f.close(); std::printf("  %s: %zu of %zu pictures came enlarged through a cut, a seek, a gap and a pause; at most %.2f codes from the film's own size\n", id.c_str(), big, all, apart);
        CHECK(big == all && gone && !still && again && apart < most, "%s: %zu of %zu, taken back %d (%zu after it), again %d, %.2f codes apart; %s", id.c_str(), big, all, gone, still, again, apart, vlc_stand_log());
        Whole(id.c_str(), film, f.out, card ? 2 : 1, most + 1, card); Set(false);   // the core itself is not done with the last pair yet when this film seeks right behind it: that pair has until the next picture
        if (x == 2 && !card) {   // the core leaves a made picture out now and then: no other look comes between the enlarged ones, the one before stays on for its time
            constexpr int kNth = 4, kLong = 48; Film g(x, true, kCore, 0, false, 0, 1, 0, 0, false, 0, { where, false, hdr }); Asks(true); int n = 0; const auto one = [&] { g.put(Draw(n % grain_film::kDrawn), 0, n * kStep); ++n; };
            for (const ULONGLONG t0 = GetTickCount64(); (g.out.empty() || g.out.back().big.empty()) && GetTickCount64() - t0 < 60000; Sleep(10)) one();
            SetEnvironmentVariableA("PUSHCORE_STUB_SKIP_EVERY", "4"); const size_t first = g.out.size(); for (int i = 0; i < kLong; ++i) one(); SetEnvironmentVariableA("PUSHCORE_STUB_SKIP_EVERY", nullptr);
            const size_t shown = g.out.size() - first, big = size_t(std::count_if(g.out.begin() + ptrdiff_t(first), g.out.end(), [](const Shown& s) { return !s.big.empty(); })), none = size_t(2 * kLong) - shown;
            std::printf("  %s: the core leaves every %dth made picture out: %zu of %zu pictures plain between enlarged ones, %zu left out\n", id.c_str(), kNth, shown - big, shown, none);
            CHECK(big == shown && none >= kLong / kNth - 2 && none <= kLong / kNth + 2, "%s: %zu of %zu pictures come plain between enlarged ones, %zu are left out", id.c_str(), shown - big, shown, none); g.close(); Asks(false);
        }
    }
    // films with a seek in each: what the first ones leave (caches, the warm core) stands, and nothing grows with the others. Judged a film, by the slope (the middle one between any two films), which
    // memory given back or taken at one end of the run moves little; and by the last one against the first, so that one big jump is red as well.
    // The ordinary memory in three ways, since the graphics drivers' own goes up and down by some 40 MB. The heaps grow evenly: NVIDIA's provider leaves 0.97 MB in them for each session, whatever
    // we do. No size of block may come once more for every other film: at most 0.3 a film where nothing stays, 1 where one does. What is left is the private bytes outside the heaps, for
    // memory that grows inside a block: at most 0.8 MB a film over any sixty films of five runs of 120 where nothing stays. With 1.3 as the limit a leak of 1.5 is red over every such sixty,
    // one of 1 over three of four; over forty films, which need 1.75, those are four of five and one of four
    constexpr int kFilms = 70, kFirst = 10, kEach = 5, more = kFilms - kFirst; constexpr double kProviderMb = 0.97, kHeapMb = 0.25, kBlocks = 0.5, kOutsideMb = 1.3;
    std::vector<Used> at; const auto uses = [] { return Uses(static_cast<ID3D11Device*>(vlc_stand_device())); };
    for (int i = 0; i < kFilms; ++i) {
        Film f(2, true, kCore, 0, false, 0, 1, 0, 0, false, 0, { where }); Asks(true); const auto came = [&] { return !f.out.empty() && !f.out.back().big.empty(); };
        for (int n = 0; n < 2000 && !came(); ++n) { f.put(Draw(n % 8), 0, n * kStep); Sleep(5); } vlc_stand_flush(); for (int n = 0; n < 6; ++n) f.put(Draw(n), 0, kSought + n * kStep);
        CHECK(came(), "film %d: enlarged pictures come", i); f.close(); if (i + 1 >= kFirst) at.push_back(uses()); }
    Asks(false); constexpr double kPictureMb = 1920.0 * 1440 * 1.5 / 1048576, kHalf = kPictureMb / 2; const bool provider = GetModuleHandleW(L"onnxruntime_providers_nv_tensorrt_rtx.dll") != nullptr;
    const auto slope = [&](const auto& of) { std::vector<double> s; for (size_t a = 0; a < at.size(); ++a) for (size_t b = a + 1; b < at.size(); ++b) s.push_back((of(at[b]) - of(at[a])) / double(b - a));
        const auto middle = s.begin() + ptrdiff_t(s.size() / 2); std::nth_element(s.begin(), middle, s.end()); return *middle; };
    const auto grew = [&](const char* what, double Used::* v, double most, double ends) {   // most: a film, by the slope; ends: a film, by the last against the first
        const double by = slope([v](const Used& u) { return u.*v; }), all = (at.back().*v - at.front().*v) / more;
        std::printf("  %d films and seeks with enlarged pictures, %s: %+.2f a film by the slope, at most %.2f, %+.2f by the last against film %d, at most %.2f; for each %d films", kFilms, what, by, most, all, kFirst, ends, kEach); for (size_t a = 0; a + kEach < at.size(); a += kEach) std::printf(" %+.1f", at[a + kEach].*v - at[a].*v); std::printf("\n");
        return by >= most || all >= ends; };
    const double heap = kHeapMb + (provider ? kProviderMb : 0); std::map<size_t, int> sizes; for (const Used& u : at) sizes.insert(u.blocks.begin(), u.blocks.end()); std::pair<double, size_t> block;
    for (const auto& [size, n] : sizes) block = std::max(block, { slope([s = size](const Used& u) { const auto i = u.blocks.find(s); return i == u.blocks.end() ? 0.0 : double(i->second); }), size });
    std::printf("  %d films and seeks with enlarged pictures, blocks of one size: %+.2f a film by the slope, at most %.2f (%zu KB, of %zu sizes)\n", kFilms, block.first, kBlocks, block.second / 1024, sizes.size());
    CHECK(!grew("handles", &Used::handles, 1, 1), "each film leaves a handle behind"); CHECK(!grew(provider ? "MB in the heaps, NVIDIA's own share in it" : "MB in the heaps", &Used::heapMb, heap, heap), "each film leaves memory in the heaps behind");
    CHECK(block.first < kBlocks, "each film leaves a block of %zu KB behind", block.second / 1024); CHECK(!grew("MB outside the heaps", &Used::outsideMb, kOutsideMb, kHalf), "each film leaves memory outside the heaps behind"); CHECK(!grew("MB on the card", &Used::cardMb, kHalf, kHalf), "each film leaves memory on the card behind");
    const Left left = LeftOver(); CHECK(left.films >= kFilms && !left.with, "of %d films with enlarged pictures %d left some behind at their close", left.films, left.with);
    CHECK(vlc_stand_alive() == 0, "enlarged: %d pictures were not given back", vlc_stand_alive());
}
int OnCard()   // a process of its own: the core itself, on the PC's card
{
    if (!Core("PM_TEST_CARD_CORE")) return 0;
    const On card{ VLC_STAND_CARD }; CHECK(pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "store Animation");
    { Set(true); Film f(1, true, 2, 0, false, 0, 1, 0, 0, false, 0, card); if (!f.open || !Said("zero copy on the player's D3D11 device")) { std::printf("NOT EXERCISED: the core on this PC's card: %s\n", vlc_stand_log()); return 0; } }
    Grain(1, 2, false, card); Grain(2, 2, false, card); Grain(1, 2, true, card); Bigger(VLC_STAND_CARD);
    return fails ? 1 : 0;
}
// a film without the output stage, then one with it: the second has the first one's pictures at their addresses again, and shows none the worker has not made
void AddressAgain()
{
    const char* const bad = vlc_stand_register(); CHECK(!bad, "the register of made pictures: %s", bad);
    Set(false); const auto play = [](bool stage, bool starved) { Film f(2, stage, 1, 0, starved); for (int i = 0; i < 8; ++i) f.put(Draw(i), i, i * kStep); f.close(); return std::move(f.out); };
    const auto want = play(true, false); play(false, false); const auto got = play(true, true); size_t other = 0; for (size_t i = 0; i < want.size() && i < got.size(); ++i) other += !(want[i] == got[i]);
    CHECK(got.size() == want.size() && want.size() == 14 && !other, "after a film without the output stage %zu of %zu pictures are others than in the first film (%zu)", other, got.size(), want.size());
}
// a card too slow for grain removal at the film's rate, as three films before have measured it: the processor takes it, which has the time for a film this small, and says so; the film comes
// one of its pictures later, and one without grain is the one without removal. Both too slow: gpu_test's grain_route
void GrainTooSlow()
{
    std::string why; const auto card = pmvs::gpu::Context::Get({}, why); if (!card) { std::printf("NOT EXERCISED: %s\n", why.c_str()); return; }
    CHECK(pm::test::GrainFilmsOn(card->Info().name, "vulkan", card->Info().driver, pm::cost_file::NowMs(), W, H, 100), "three films' figures are stored");
    bool vulkan = false;
    const auto a = Play(false, 2, vulkan); Set(true); Film f(2); const bool own = Said("grain removal: on, strength 0.50, on the processor"); for (int i = 0; i < 6; ++i) f.put(Draw(i), i, i * kStep); const std::string log = vlc_stand_log(); f.close();
    CHECK(own && f.out.size() == 8 && std::equal(f.out.begin(), f.out.end(), a.begin()), "grain removal too slow on the card: on the processor %d, %zu pictures; %s", own, f.out.size(), log.c_str());
    // the decoder's surfaces go in by zero copy: nothing on the processor sees them, so it stays off. They do not after all: it runs there
    std::string said; char err[200] = ""; const auto say = [](void* to, const char* line) { *static_cast<std::string*>(to) += line; };
    for (const int zero : { 1, 0 }) { pm_engine_cfg c{ W, H, 8, 0, 1, PM_ENGINE_GPU, 0, 0, double(kFps), zero }; pm_engine* const e = pm_engine_open_grain(&c, say, &said, err, sizeof err); CHECK(e, "the engine opens: %s", err); if (!e) return;
        const int later = pm_engine_later(e), left = pm_engine_left_on_card(e), then = pm_engine_off_card(e), after = pm_engine_later(e), again = pm_engine_off_card(e); pm_engine_close(e);
        CHECK(zero ? !later && left && then == 1 && after == 1 && !again && said.find("on the processor: the pictures stay on the card") != said.npos && said.find("grain removal: on, strength 0.50, on the processor") != said.npos : later && !left && !then && after,
              "the card is too slow, surfaces by zero copy %d: on %d, off for that alone %d; without zero copy %d, %d, %d; %s", zero, later, left, then, after, again, said.c_str()); }
}
// an engine that fails in the film: one line says why, the film's own pictures go on, and it is asked again behind a seek alone; after the second time not any more
void Failing()
{
    Set(false);
    for (const bool stage : { true, false }) {   // with the worker, and without
        Film f(2, stage, 1, 0, false, 0, 1, 4); int asked[3] = {}, lines[3] = {}; const auto said = [] { int n = 0; for (const char* at = vlc_stand_log(); (at = std::strstr(at, "the engine failed in the film")) != nullptr; ++at) ++n; return n; };
        for (int part = 0; part < 3; ++part) { for (int i = 0; i < 8; ++i) f.put(Draw(i), i, (part * 100 + i) * kStep); vlc_stand_flush(); asked[part] = vlc_stand_failed(); lines[part] = said(); }
        const bool why = Said("until the next seek: failed by the test") && Said("from here on: it failed twice in this film (failed by the test)"); const std::string log = vlc_stand_log(); f.close();
        const auto real = std::count_if(f.out.begin(), f.out.end(), [](const Shown& s) { return !s.made; }); const bool order = std::is_sorted(f.out.begin(), f.out.end(), [](const Shown& a, const Shown& b) { return a.at < b.at; });
        CHECK(real == 21 && order && asked[0] == 1 && asked[1] == 2 && asked[2] == 2 && lines[0] == 1 && lines[1] == 2 && lines[2] == 2 && why, "a failing engine, %s the worker: %d of the film's pictures, asked %d, %d and %d times, said %d, %d and %d times; %s", stage ? "with" : "without", int(real), asked[0], asked[1], asked[2], lines[0], lines[1], lines[2], log.c_str());
        CHECK(vlc_stand_alive() == 0, "a failing engine: %d pictures were not given back", vlc_stand_alive());
    }
}
// a film that is written has no seek: there the engine is asked once more after a while of the film's own time, and a failure that has passed costs no more than that while
void FailingWritten()
{
    Set(false);
    for (const int times : { 1, 0 }) {   // one picture is not taken, or none any more
        constexpr int kWhile = 10 * kFps; Film f(2, true, 1, 0, false, 0, 1, 4, times, true); for (int i = 0; i < 3 * kWhile; ++i) { f.put(Draw(i % grain_film::kDrawn), 0, i * kStep); f.shed(); }
        const int asked = vlc_stand_failed(); const std::string log = vlc_stand_log(); f.close(); int early = 0, late = 0; for (const Shown& s : f.out) if (s.made) ++(s.at < 5 * kStep + kWhile * kStep / 2 ? early : late);
        const auto real = std::count_if(f.out.begin(), f.out.end(), [](const Shown& s) { return !s.made; });
        std::printf("  a written film whose engine fails %s: asked %d times in vain; %d of the film's pictures, made before and long after: %d and %d\n", times ? "once" : "for good", asked, int(real), early, late);
        CHECK(real == 3 * kWhile - 1 && early <= 4 && (times ? asked == 1 && late > kWhile : asked == 2 && !late), "a written film whose engine fails %s: %d real, %d and %d made, asked %d times in vain; %s", times ? "once" : "for good", int(real), early, late, asked, log.c_str());
    }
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

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // a run that is cut says how far it came
    if (argc == 2 && !std::strncmp(argv[1], "enlarged", 8)) { _putenv_s("PUSHMPC_DISPLAY_HZ", "240"); const bool card = argv[1][8] != 0; if (Core(card ? "PM_TEST_CARD_CORE" : "PM_TEST_CORE")) Bigger(card ? VLC_STAND_CARD : VLC_STAND_WARP); std::printf(fails ? "FAILED (%d)\n" : "OK\n", fails); return fails ? 1 : 0; }
    if (argc == 2 && !std::strcmp(argv[1], "behind")) { _putenv_s("PUSHMPC_DISPLAY_HZ", "240"); for (const bool device : { false, true }) Behind(device), SlowOnce(device), Stands(device); std::printf(fails ? "FAILED (%d)\n" : "OK\n", fails); return fails ? 1 : 0; }
    if (argc == 2 && !std::strncmp(argv[1], "own", 3)) { _putenv_s("PUSHMPC_DISPLAY_HZ", "240"); for (const int engine : { kVulkan, kCpu, kAuto }) if (!argv[1][3] || engine == kAuto) OwnStands(engine); std::printf(fails ? "FAILED (%d)\n" : "OK\n", fails); return fails ? 1 : 0; }
    if (argc == 2 && !std::strcmp(argv[1], "ends")) { _putenv_s("PUSHMPC_DISPLAY_HZ", "240"); return Ends(); }
    if (argc == 2 && !std::strcmp(argv[1], "card")) { _putenv_s("PUSHMPC_DISPLAY_HZ", "240"); return OnCard(); }
    if (argc == 2) { for (const int x : { 1, 2, 4 }) { bool vulkan = false; const auto a = Play(false, x, vulkan); uint64_t all = 0; for (const Shown& s : a) all = (all ^ s.hash ^ uint64_t(s.at)) * 1099511628211ull; std::printf("HASH vlc x%d %zu pictures %016llx\n", x, a.size(), (unsigned long long)all); } return 0; }
    _putenv_s("PUSHMPC_DISPLAY_HZ", "240");      // the screen every film here is shown on: a machine's own gives Auto another count (64 Hz on a hosted one: x2, and nothing is late)
    const bool vulkan = SameFilm(); if (vulkan) { Sought(); Overdue(); Interlaced(); Grain(1); Grain(2); Grain(1, kVulkan, true); Grain(2, kVulkan, true); }
    {   // the processor's engine takes it out as well, where this machine has the time for it
        bool here = false; Set(true); { Film f(2, true, kCpu); here = !Said("too slow here"); }
        if (here) { SameFilm(kCpu); Grain(1, kCpu); Grain(2, kCpu); Grain(2, kCpu, true); } else std::printf("NOT EXERCISED: grain removal on the processor's engine: %s\n", vlc_stand_log());
    }
    AddressAgain();
    Failing();
    FailingWritten();
    Cannot(vulkan);
    Areas(vulkan);
    LateFilm();
    LateAlone();
    for (const bool drawn : { true, false }) LateByGrain(drawn);
    for (const bool device : { false, true }) Behind(device), SlowOnce(device), Stands(device);
    for (const int engine : { kVulkan, kCpu }) if (vulkan || engine == kCpu) OwnStands(engine);
    if (vulkan) CHECK(_spawnl(_P_WAIT, argv[0], argv[0], "own-auto", nullptr) == 0, "Auto with an engine of ours that stands");   // a process without a core: Auto takes one first, and here it is loaded by now
    CHECK(_spawnl(_P_WAIT, argv[0], argv[0], "ends", nullptr) == kEnds, "VLC ends in its usual way while a call stands");
    OnDevice();
    if (Core("PM_TEST_CORE")) Bigger(VLC_STAND_WARP);
    CHECK(_spawnl(_P_WAIT, argv[0], argv[0], "card", nullptr) == 0, "the core on the card");
    if (vulkan) GrainTooSlow();   // last: its figures stay in the store
    CHECK(vlc_stand_owed() == 0, "%d pieces of VLC's memory did not come back to VLC", vlc_stand_owed());
    std::printf(fails ? "FAILED (%d)\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
