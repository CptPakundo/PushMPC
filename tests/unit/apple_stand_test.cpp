// apple_stand_test: what the Mac's hosts do with an engine that stands in a call (a driver that hangs), on any system: VLC's one-copy path (routes/vlc/src/engine_portable.cpp, built here as
// for the Mac) with a stand-in for libpushmpc_engine_apple.dylib, and the zero-copy hosts' engine (engines/apple/apple_bounded.h) with a stand-in for Apple's. Apple's headers and dlopen are
// tests/support/apple_stand.h. The film goes on in time, what the standing call was lent stays until it is back, and is let go once then.
//   apple_stand_test      exit 0 = every row passed
#include "../../engines/apple/apple_bounded.h"
#include "../../engines/portable/pm_engine.h"
#include "../../routes/mpv/include/pmeng.h"
#include "../../base/clock.h"
#include "../support/pmeng_stand.h"
#include "../support/rows.h"
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>



static std::atomic<int> letGo{ 0 };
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
    const int before = CVPixelBuffersStanding(); auto of = Fake::next = std::make_shared<Fake::Of>(); of->at = at; std::string err, info; int made = 0, failed = 0; double longest = 0;
    {
        pmvs::apple::BoundedOn<Fake> e(700); ROW(e.Configure({}, err, info) && e.K() == 2, "zero copy: it opens");
        for (int i = 0; i < 6; ++i) {
            CVPixelBufferRef pb = CVPixelBufferCreateStand(); std::vector<void*> gen; void* cur = nullptr; bool pair = false; const double from = pm::MonoMs();
            if (e.ProcessBuffer(pb, {}, i, i > 0, 2, gen, cur, pair, err)) { made += int(gen.size()); for (void* g : gen) CVPixelBufferRelease(static_cast<CVPixelBufferRef>(g)); CVPixelBufferRelease(static_cast<CVPixelBufferRef>(cur)); } else ++failed;
            longest = (std::max)(longest, pm::MonoMs() - from); CVPixelBufferRelease(pb);
        }
        ROW(e.Stands() == (at > 0), "zero copy: stands %d", e.Stands());
    }
    if (!at) { ROW(made == 5 && !failed && CVPixelBuffersStanding() == before && of->gone, "zero copy, a sound engine: %d made, %d failed, %d buffers left", made, failed, CVPixelBuffersStanding() - before); return; }
    pmvs::apple::BoundedOn<Fake> other(700); const bool again = other.Configure({}, err, info), away = pm::EnginesAway::Is("apple"); const int standing = CVPixelBuffersStanding() - before;
    { const std::lock_guard<std::mutex> lk(of->lock); of->holds = false; } of->on.notify_all(); const bool gone = Until([&] { return CVPixelBuffersStanding() == before && !pm::EnginesAway::Is("apple"); });
    ROW(made == at - 2 && failed == 6 - at + 1 && longest >= 640 && longest < 7000 && standing == 1 && of->held == 1, "zero copy, stands in call %d: %d made, %d failed, held for %.0f ms, %d buffer stays, its count then %d", at, made, failed, longest, standing, of->held);
    ROW(!again && away && gone && of->gone, "zero copy, stands in call %d: opened again %d, away %d; back: all let go %d, the engine gone %d", at, again, away, gone, of->gone);
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    Unloaded(false); Unloaded(true);
#endif
    Vlc(stand::kNone, "VLC, a sound engine"); Vlc(stand::kSubmit, "VLC, it stands in a picture's push"); Vlc(stand::kWrite, "VLC, it stands in a made picture");
    ZeroCopy(0); ZeroCopy(3);
    return RowsEnd("apple_stand_test");
}
