// apple_stand_test: what the Mac's hosts do with an engine that stands in a call (a driver that hangs), on any system: VLC's one-copy path (routes/vlc/src/engine_portable.cpp, built here as
// for the Mac) with a stand-in for libpushmpc_engine_apple.dylib, and the zero-copy hosts' engine (engines/apple/apple_bounded.h) with a stand-in for Apple's. Apple's headers and dlopen are
// tests/support/apple_stand.h. The film goes on in time, what the standing call was lent stays until it is back, and is let go once then.
//   apple_stand_test      exit 0 = every row passed
#include "../../engines/apple/apple_bounded.h"
#include "../../engines/portable/pm_engine.h"
#include "../../logic/number.h"
#include "../../logic/status/lack.h"
#include "../../routes/mpv/include/pmeng.h"
#include "../../base/clock.h"
#ifdef _WIN32
#include "../../platform/store/setting_seed.h"
#endif
#include "../support/grain_film.h"
#include "../support/pmeng_stand.h"
#include "../support/rows.h"
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <random>
#include <string>
#include <thread>
#include <vector>

// memory of one size, counted, and refused once so many more of it were given
namespace mem { static std::atomic<size_t> size{ 0 }; static std::atomic<int> held{ 0 }, more{ 1 << 30 }; constexpr size_t kHead = 16; }
void* operator new(size_t n)
{
    const bool its = n && n == mem::size; if (its && mem::more-- <= 0) { ++mem::more; throw std::bad_alloc(); }
    auto* const p = static_cast<char*>(std::malloc(n + mem::kHead)); if (!p) throw std::bad_alloc(); std::memcpy(p, &n, sizeof(n)); mem::held += its; return p + mem::kHead;
}
void operator delete(void* p) noexcept { if (!p) return; char* const at = static_cast<char*>(p) - mem::kHead; size_t n; std::memcpy(&n, at, sizeof(n)); mem::held -= n && n == mem::size; std::free(at); }
void operator delete(void* p, size_t) noexcept { operator delete(p); }

static std::atomic<int> letGo{ 0 };
// ---- the made pictures' memory: as many as the count asks for, given back when it falls; and one there is no memory for is missing, the film goes on
static void Memory()
{
    using namespace stand; constexpr int W = 66, H = 50; m = {}; m.k = 10; pm_engine_cfg c{}; c.width = W; c.height = H; c.bits = 8; c.quality = 1; c.engine = PM_ENGINE_AUTO; c.fps = 24; char err[300] = "";
    pm_engine* const e = pm_engine_open(&c, err, sizeof(err)); if (!e) { ROW(false, "no engine: %s", err); return; }
    std::vector<uint8_t> y(size_t(W) * H + 1, 60), uv(size_t(W) * H, 128), out(size_t(W) * H * 2); pm_yuv src{ { y.data(), uv.data(), uv.data() }, { W, W / 2, W / 2 } }; pm_yuv_out to{ { out.data(), out.data() + W * H, out.data() + W * H * 5 / 4 }, { W, W / 2, W / 2 } };
    mem::size = size_t(W) * H; mem::held = 0; int64_t date = 0; std::string all; bool right = true;
    const auto play = [&](int k, int most, int made, int held) {   // most: so many are given at most
        const int got = pm_engine_decide(e, k, 24, 240, err, sizeof(err)), before = mem::held; mem::more = most; int n = 0, bad = 0;
        for (int i = 0; i < 3; ++i) { bad += pm_engine_push(e, &src, i > 0, err, sizeof(err)) != 0; n = 0; for (int j = 1; j < got && pm_engine_have_pair(e); ++j) n += pm_engine_generate(e, float(j) / float(got), &to) == 0; }
        mem::more = 1 << 30; const int now = mem::held; all += pm::Printed("x%d, %d given: %d refused pushes, %d made, %d buffers (%d before); ", got, most, bad, n, now, before); right = right && got == k && !bad && n == made && now == held && before == 0; };
    play(10, 1 << 30, 9, 9); m.k = 3; play(3, 1 << 30, 2, 2); m.k = 10; play(10, 4, 4, 4); play(10, 0, 0, 0); play(10, 1 << 30, 9, 9); pm_engine_close(e); const int left = mem::held; mem::size = 0;
    ROW(right && !left, "VLC, the made pictures' memory: %s%d left", all.c_str(), left);
}
static void Vlc(stand::Call call, const char* what)
{
    using namespace stand; m = {}; m.at = call; m.from = call == kSubmit ? 3 : 2; letGo = 0;
    pm_engine_cfg c{}; c.width = kW; c.height = kH; c.bits = 8; c.quality = 1; c.engine = PM_ENGINE_AUTO; c.fps = 24; char err[300] = "";
    pm_engine* const e = pm_engine_open(&c, err, sizeof(err)); if (!e) { ROW(false, "%s: no engine: %s", what, err); return; }
    const int k = pm_engine_decide(e, 2, 24, 60, err, sizeof(err)); std::vector<uint8_t> y(size_t(kW) * kH, 60), uv(size_t(kW) * kH / 4, 128), out(size_t(kW) * kH * 3 / 2);
    pm_yuv src{ { y.data(), uv.data(), uv.data() }, { kW, kW / 2, kW / 2 } }; pm_yuv_out to{ { out.data(), out.data() + kW * kH, out.data() + kW * kH * 5 / 4 }, { kW, kW / 2, kW / 2 } };
    int made = 0, stuck = 0, asked = 0, first = 0;
    for (int i = 0; i < 8; ++i) {   // as engine_io.c EnginePush does it
        char why[200] = ""; (void)pm_engine_pair(e, int64_t(i) * 41667, i == 0, 1, why, sizeof(why));
        if (pm_engine_rests(e)) continue;
        const int before = m.submits; const int r = pm_engine_push(e, &src, i > 0, why, sizeof(why)); asked += m.submits - before;
        if (r < 0) { if (!first) first = r; if (r == PM_ENGINE_STUCK) { ++stuck; pm_engine_keep(e, [](void*) { ++letGo; }, y.data()); } pm_engine_failed(e, why); continue; }
        if (pm_engine_have_pair(e) && pm_engine_generate(e, 0.5f, &to) == 0) { ++made; if (out[0] != 90) made = -100; }
    }
    const int wants = call == kNone ? 7 : 1; const bool rests = pm_engine_rests(e) != 0;
    ROW(k == 2 && m.options.find("wait_ms=10000\n") != std::string::npos && m.options.find("own_pictures=1\n") != std::string::npos, "%s: x%d, told '%s'", what, k, m.options.c_str());
    ROW(made == wants && rests == (call != kNone) && asked == (call == kNone ? 8 : 3), "%s: %d pictures made, asked for %d, rests %d", what, made, asked, rests);
    ROW(stuck == (call == kSubmit) && (call != kSubmit || (first == PM_ENGINE_STUCK && m.reads == y.data())), "%s: its picture given into keeping %d times, answer %d", what, stuck, first);
    pm_engine_close(e); ROW(m.ends == 1 && !letGo, "%s: closed %d times, let go %d times while it stands", what, m.ends, int(letGo));
    if (m.stuck) {
        if (m.fills) std::memset(m.fills, 7, size_t(kW) * kH);   // the late write: the engine is closed, its buffer is there (a debug heap or AddressSanitizer would say otherwise)
        std::thread([] { m.back(m.its); }).join(); ROW(letGo == (call == kSubmit), "%s: let go %d times once it is back", what, int(letGo));
    }
}

#ifdef _WIN32
// ---- film grain removal in front of Apple's engine, a drawn film with grain, each picture handed over ahead of its turn as grain.c does it: what the module is handed is nearer to the clean film, and is
// what VLC shows; it may make ten pictures of one. stands: its call does not come back, and the picture it reads is the engine's own, there until it does. Off: the caller's own memory
static void Grain(bool on, bool stands)
{
    using namespace stand; constexpr int W = grain_film::kW, H = grain_film::kH, kWant = 25, kFilm = 600, kTimes = 10; m = {}; m.k = kTimes; if (stands) m.at = kSubmit, m.from = 5;
    ROW(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, on ? L"On" : L"Off"), "GrainRemoval is stored"); std::mt19937 rng(3); std::normal_distribution<double> noise(0, grain_film::kGrain);
    std::vector<std::vector<uint8_t>> grainy(grain_film::kDrawn, std::vector<uint8_t>(size_t(W) * H)); for (int i = 0; i < grain_film::kDrawn; ++i) for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) grainy[size_t(i)][size_t(y) * W + size_t(x)] = uint8_t(grain_film::Luma(i, x, y) + noise(rng) + 0.5);
    const auto error = [](const uint8_t* p, size_t drawn) { double e = 0; for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const double d = p[size_t(y) * W + size_t(x)] - grain_film::Luma(double(drawn), x, y); e += d * d; } return e; };
    std::vector<uint8_t> uv(size_t(W) * H / 4, 128), out(size_t(W) * H * 3 / 2), real(size_t(W) * H * 3 / 2), handed; m.sees = [&](const pmeng_image& i, int64_t) { handed.assign(i.data[0], i.data[0] + size_t(W) * H); };
    const auto planes = [&](std::vector<uint8_t>& p) { return pm_yuv_out{ { p.data(), p.data() + W * H, p.data() + W * H * 5 / 4 }, { W, W / 2, W / 2 } }; };
    pm_engine_cfg c{}; c.width = W; c.height = H; c.bits = 8; c.quality = 1; c.engine = PM_ENGINE_AUTO; c.fps = 1; char err[300] = ""; std::string said;   // one picture a second: any machine has the time
    pm_engine* const e = pm_engine_open_grain(&c, [](void* to, const char* line) { *static_cast<std::string*>(to) += std::string(line) + "\n"; }, &said, err, sizeof(err)); if (!e) { ROW(false, "no engine: %s", err); return; }
    const bool card = std::strstr(pm_engine_name(e), "Vulkan") != nullptr; std::printf("%s\n", card ? "the Vulkan engine opened first, as on a Mac" : "NOT RUN: Apple's engine behind the Vulkan one, which does not open here: the processor's did");
    const int k = pm_engine_decide(e, PM_SMOOTHER_AUTO, 1, 60, err, sizeof(err)), later = pm_engine_later(e); int cleaned = 0, nearer = 0, odd = 0, made = 0, pushed = 0, i = 0, stuck = 0; bool callers = true; const uint8_t* held = nullptr;   // held: what the standing call was handed; no copy, which could lie where that was
    for (; i < (on ? kFilm : 8) && cleaned < kWant && !stuck; ++i) {
        char why[200] = ""; const auto date = [](int n) { return int64_t(n) * 1000000; }; const auto source = [&](int n) { const uint8_t* const y = grainy[grain_film::At(n)].data(); return pm_yuv{ { y, uv.data(), uv.data() }, { W, W / 2, W / 2 } }; };
        if (later) { const pm_yuv src = source(i); pm_engine_ahead_date(e, date(i)); odd += pm_engine_ahead(e, &src, i > 0, why, sizeof(why)) != 0; std::this_thread::sleep_for(std::chrono::milliseconds(grain_film::Pause(i, cleaned > 0))); if (!i) continue; }
        const int at = i - later; const size_t drawn = grain_film::At(at); const pm_yuv src = source(at); const bool clean = later && pm_engine_cleaned(e); if (clean) { const pm_yuv_out to = planes(real); odd += pm_engine_real(e, &to, why, sizeof(why)) != 0; }
        (void)pm_engine_pair(e, date(at), at == 0, 1, why, sizeof(why)); const int r = pm_engine_push(e, &src, at > 0, why, sizeof(why)); ++pushed; if (r == PM_ENGINE_STUCK) { ++stuck; held = clean ? real.data() : src.data[0]; callers = m.reads == src.data[0]; break; } odd += r != 0;
        callers = callers && m.reads == src.data[0]; odd += std::memcmp(handed.data(), clean ? real.data() : src.data[0], handed.size()) != 0; if (clean) { ++cleaned; nearer += error(handed.data(), drawn) < 0.6 * error(src.data[0], drawn); }
        for (int j = 1; j < k && pm_engine_have_pair(e); ++j) { const pm_yuv_out to = planes(out); made += pm_engine_generate(e, float(j) / float(k), &to) == 0 && out[0] == 90; }
    }
    std::printf("VLC, a film with grain through Apple's module, removal %d: %d of %d pictures cleaned, %d nearer\n", on, cleaned, pushed, nearer);
    ROW(k == kTimes && later == int(on) && (m.options.find("grain_ms=") != std::string::npos) == on, "removal %d: x%d, later %d, told '%s'", on, k, later, m.options.c_str());
    if (stands) {
        std::vector<std::vector<uint8_t>> others(8, std::vector<uint8_t>(size_t(W) * H, 7));   // whoever let it go too soon finds one of these there
        ROW(stuck && !callers, "it stands: %d", stuck); pm_engine_close(e); ROW(held && !std::memcmp(held, m.reads, size_t(W) * H), "it stands: the picture is there after the close"); std::thread([] { m.back(m.its); }).join();
    } else {
        ROW(!odd && made == (pushed - 1) * (kTimes - 1) && (on ? cleaned >= kWant && nearer == cleaned && !callers : callers && !cleaned && said.find("grain removal: on") == said.npos), "removal %d: %d cleaned, %d nearer, %d odd, %d made of %d, the caller's own memory %d; %s", on, cleaned, nearer, odd, made, pushed, callers, said.c_str());
        pm_engine_close(e);
    }
    pm::test::SeedSetting(pm::settings::kRow_grainRemoval, L"Off");
}
// would removal run for that film, asked before anything is open (the Mac's no-copy path does)? The same as an engine opened for it does and tells
static void Runs()
{
    const struct { const char* what; bool on; int w, h; double fps; int few; const char* why; } kinds[] = { { "the time for it", true, 640, 480, 1, 0, "" }, { "no time for it, on the processor", true, 640, 480, 1e6, 0, "slow" }, { "a small picture", true, 64, 48, 1, 0, "size" },
                                                                                                            { "too few pictures", true, 640, 480, 1, 1, "fewPictures" }, { "off", false, 640, 480, 1, 0, "" } };
    for (const auto& k : kinds) {
        stand::m = {}; ROW(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, k.on ? L"On" : L"Off"), "GrainRemoval is stored"); pm_engine_cfg c{}; c.width = k.w; c.height = k.h; c.bits = 8; c.quality = 1; c.engine = k.fps > 1 ? PM_ENGINE_CPU : PM_ENGINE_AUTO; c.fps = k.fps; c.few_pictures = k.few;   // a card nobody measured is tried: only the processor's own figure is a verdict
        char lack[PM_LACK_LINE] = "?", log[300] = "?", told[PM_LACK_LINE] = "?", err[300] = ""; const int runs = pm_engine_grain_runs(&c, lack, sizeof(lack), log, sizeof(log)); std::string said;
        pm_engine* const e = pm_engine_open_grain(&c, [](void* to, const char* line) { *static_cast<std::string*>(to) += std::string(line) + "\n"; }, &said, err, sizeof(err)); if (!e) { ROW(false, "%s: no engine: %s", k.what, err); continue; }
        (void)pm_engine_decide(e, 2, k.fps, 60, err, sizeof(err)); const int later = pm_engine_later(e), has = pm_engine_lack(e, told, sizeof(told)); pm_engine_close(e);
        const std::string why = pm::live::ReadLack(lack).why; const bool off = k.on && *k.why; const bool right = off ? why == k.why && *log && said.find("grain removal: off, ") != said.npos : !*lack && !*log;
        ROW(right && runs == (k.on && !off) && later == runs && has == int(off) && pm::live::ReadLack(told).why == why, "%s: runs %d, '%s', '%s'; opened: %d, '%s'; %s", k.what, runs, lack, log, later, told, said.c_str());
    }
    pm::test::SeedSetting(pm::settings::kRow_grainRemoval, L"Off");
}
#endif

// ---- the player lets go of the plug-in while a call still stands: what the call finds when it comes back is code of the plug-in's
#ifdef _WIN32
static void Unloaded(bool stands)
{
    using namespace stand; constexpr const char* kHost = "apple_stand_host.dll"; m = {}; letGo = 0; const HMODULE host = LoadLibraryA(kHost); if (!host) { ROW(false, "%s is not beside this program", kHost); return; }
    reinterpret_cast<void (*)(const pmeng_api*, void (*)())>(GetProcAddress(host, "host_opens"))(Api(), stands ? +[] { ++letGo; } : nullptr); m.stuck = stands;
    reinterpret_cast<void (*)()>(GetProcAddress(host, "host_ends"))(); FreeLibrary(host); const bool there = GetModuleHandleA(kHost) != nullptr; ROW(there == stands, "the plug-in is let go, a call stands %d: it is there %d", stands, there);
    if (stands && there) { std::thread([] { m.back(m.its); }).join(); ROW(letGo == 1, "the plug-in is let go: back, the picture is let go %d times", int(letGo)); }
}
#endif

// ---- Apple's engine: buffers are counted (tests/support/apple_stand.h)
struct Fake {
    struct Of { std::mutex lock; std::condition_variable on; int calls = 0, at = 0, held = 0; bool holds = false, gone = false; }; static inline std::shared_ptr<Of> next;
    std::shared_ptr<Of> of = next; std::function<void(const std::string&)> log;
    ~Fake() { const std::lock_guard<std::mutex> lk(of->lock); of->gone = true; of->on.notify_all(); }
    bool Configure(const pmvs::apple::Config&, std::string&, std::string&) { return true; } int K() const { return 2; } int OutWidth() const { return 64; } void Limit(int) {} void Forget() {}
    bool ProcessBuffer(void* pb, const pmvs::apple::Colour&, int64_t, bool follows, std::vector<void*>& gen, void*& cur, bool& pair, std::string&)
    {
        std::unique_lock<std::mutex> lk(of->lock);
        if (++of->calls == of->at) { of->holds = true; of->on.wait(lk, [&] { return !of->holds; }); of->held = static_cast<CVPixelBufferRef>(pb)->refs; }
        cur = CVPixelBufferRetain(static_cast<CVPixelBufferRef>(pb)); if ((pair = follows)) gen.push_back(CVPixelBufferCreateStand());
        return true;
    }
};
static void ZeroCopy(int at)
{
    const int before = CVPixelBuffersStanding(); auto of = Fake::next = std::make_shared<Fake::Of>(); of->at = at; std::string err, info, which; int made = 0, failed = 0, said = 0; double longest = 0;
    {
        pmvs::apple::BoundedOn<Fake> e([&](const std::string& why) { ++said; which = why; }, 700); ROW(e.Configure({}, err, info) && e.K() == 2, "zero copy: it opens");
        for (int i = 0; i < 6; ++i) {
            CVPixelBufferRef pb = CVPixelBufferCreateStand(); std::vector<void*> gen; void* cur = nullptr; bool pair = false; const double from = pm::MonoMs();
            if (e.ProcessBuffer(pb, {}, i, i > 0, 2, gen, cur, pair, err)) { made += int(gen.size()); for (void* g : gen) CVPixelBufferRelease(static_cast<CVPixelBufferRef>(g)); CVPixelBufferRelease(static_cast<CVPixelBufferRef>(cur)); } else ++failed;
            longest = (std::max)(longest, pm::MonoMs() - from); CVPixelBufferRelease(pb);
        }
        ROW(e.Stands() == (at > 0), "zero copy: stands %d", e.Stands());
        ROW(said == (at > 0) && (which.rfind("make pictures", 0) == 0) == (at > 0), "zero copy: its host heard of it %d times: %s", said, which.c_str());
    }
    if (!at) { ROW(made == 5 && !failed && CVPixelBuffersStanding() == before && of->gone, "zero copy, a sound engine: %d made, %d failed, %d buffers left", made, failed, CVPixelBuffersStanding() - before); return; }
    pmvs::apple::BoundedOn<Fake> other([](const std::string&) {}, 700); const bool again = other.Configure({}, err, info), away = pm::EnginesAway::Is("apple"); const int standing = CVPixelBuffersStanding() - before;
    { const std::lock_guard<std::mutex> lk(of->lock); of->holds = false; } of->on.notify_all(); const bool gone = Until([&] { return CVPixelBuffersStanding() == before && !pm::EnginesAway::Is("apple"); });
    ROW(made == at - 2 && failed == 6 - at + 1 && longest >= 640 && longest < 7000 && standing == 1 && of->held == 1, "zero copy, stands in call %d: %d made, %d failed, held for %.0f ms, %d buffer stays, its count then %d", at, made, failed, longest, standing, of->held);
    ROW(!again && away && gone && of->gone, "zero copy, stands in call %d: opened again %d, away %d; back: all let go %d, the engine gone %d", at, again, away, gone, of->gone);
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    Unloaded(false); Unloaded(true); Grain(true, false); Grain(true, true); Grain(false, false); Runs();
#endif
    Memory();
    Vlc(stand::kNone, "VLC, a sound engine"); Vlc(stand::kSubmit, "VLC, it stands in a picture's push"); Vlc(stand::kWrite, "VLC, it stands in a made picture");
    ZeroCopy(0); ZeroCopy(3);
    return RowsEnd("apple_stand_test");
}
