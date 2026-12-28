// iina_film_test: a film through IINA's side of PushMPC (routes/vapoursynth/src/iina_film.cpp), called as mpv's filter bridge calls libavfilter, with FFmpeg's own frames and stand-ins for what
// is the Mac's: the engine module (tests/support/pmeng_stand.h), Apple's engine (below) and Core Video's buffers (tests/support/apple_stand.h). An engine that stands in a call (a driver
// that hangs) holds no film: it goes on with its own pictures, and what the call was lent stays until it is back. What the settings say reaches the engine.
//   Not here: libmpv's import slots, VideoToolbox itself, IINA (iina_bridge.mm, apple_engine.mm).
//   iina_film_test      exit 0 = every row passed
#include "../../routes/vapoursynth/src/iina_film.h"
#include "../../engines/apple/apple_bounded.h"
#include "../../platform/store/setting_seed.h"
#include "../support/pmeng_stand.h"
#include "../support/rows.h"
#include "../../base/clock.h"
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
extern "C" {
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
}

namespace ks = pm::settings;

static std::mutex saidLock; static std::string said;
void pmiina::Log(const char* f, ...) { char b[2048]; va_list ap; va_start(ap, f); std::vsnprintf(b, sizeof(b), f, ap); va_end(ap); const std::lock_guard<std::mutex> lk(saidLock); said += b; said += '\n'; }
static bool Said(const char* what) { const std::lock_guard<std::mutex> lk(saidLock); return said.find(what) != std::string::npos; }

// ---- Apple's engine: one picture between two; it stands in the call `at`, or in its end
namespace vt {
struct Of { std::mutex lock; std::condition_variable on; int calls = 0, at = 0, opened = 0; bool holds = false, atEnd = false; pmvs::apple::Config told; } of;
static void Stand(std::unique_lock<std::mutex>& lk) { of.holds = true; of.on.notify_all(); of.on.wait(lk, [] { return !of.holds; }); }
static void GoOn() { { const std::lock_guard<std::mutex> lk(of.lock); of.holds = false; } of.on.notify_all(); }
static void Anew(int at = 0, bool atEnd = false) { const std::lock_guard<std::mutex> lk(of.lock); of.calls = 0; of.at = at; of.opened = 0; of.atEnd = atEnd; }
}
namespace pmvs::apple {
struct Engine::Impl { bool made = false; };
Engine::Engine() : m(new Impl) {}
Engine::~Engine() { std::unique_lock<std::mutex> lk(vt::of.lock); if (m->made && vt::of.atEnd) vt::Stand(lk); }
bool Engine::Configure(const Config& c, std::string&, std::string& info) { const std::lock_guard<std::mutex> lk(vt::of.lock); vt::of.told = c; ++vt::of.opened; m->made = true; info = "stand"; return true; }
int Engine::K() const { return 2; } int Engine::OutWidth() const { return stand::kW; } void Engine::Limit(int) {} void Engine::Forget() {}
bool Engine::ProcessBuffer(void* pb, const Colour&, int64_t, bool follows, std::vector<void*>& gen, void*& cur, bool& pair, std::string&)
{
    std::unique_lock<std::mutex> lk(vt::of.lock); if (++vt::of.calls == vt::of.at) vt::Stand(lk);
    cur = CVPixelBufferRetain(static_cast<CVPixelBufferRef>(pb)); if ((pair = follows)) gen.push_back(CVPixelBufferCreateStand(stand::kW, stand::kH));
    return true;
}
}

// ---- libavfilter: what reaches the real graph is the film's own picture passed on
struct Shown { int64_t pts; const void* own; };   // own: the source picture it is (its first plane, or its pixel buffer), null: a made one
static std::vector<Shown>* passed = nullptr;
static AVRational Rate(const AVFilterContext*) { return { 24, 1 }; }
static std::atomic<int> alive{ 0 }, filled{ 0 };   // the film's pictures somebody holds, and the ones to be made
static void Memory(AVFrame* f, std::atomic<int>& count)
{
    constexpr int kBytes = stand::kW * stand::kH * 3 / 2; uint8_t* const p = static_cast<uint8_t*>(av_malloc(kBytes)); std::memset(p, 60, kBytes); ++count;
    f->buf[0] = av_buffer_create(p, kBytes, [](void* its, uint8_t* d) { --*static_cast<std::atomic<int>*>(its); av_free(d); }, &count, 0); f->data[0] = p; f->data[1] = p + stand::kW * stand::kH; f->data[2] = f->data[1] + stand::kW * stand::kH / 4;
    f->linesize[0] = stand::kW; f->linesize[1] = f->linesize[2] = stand::kW / 2;
}
static void* Ff(const char* name)
{
    if (!std::strcmp(name, "av_frame_get_buffer")) return reinterpret_cast<void*>(+[](AVFrame* f, int) { Memory(f, filled); return 0; });   // FFmpeg's, counted
#define ITS(f) if (!std::strcmp(name, #f)) return reinterpret_cast<void*>(&f)
    ITS(avutil_version); ITS(av_frame_alloc); ITS(av_frame_free); ITS(av_frame_copy_props); ITS(av_frame_move_ref); ITS(av_frame_unref); ITS(av_frame_ref); ITS(av_buffer_create);
    ITS(av_buffer_ref); ITS(av_buffer_unref); ITS(av_hwframe_ctx_alloc); ITS(av_hwframe_ctx_init); ITS(av_hwdevice_ctx_create); ITS(av_hwframe_transfer_data);
#undef ITS
    if (!std::strcmp(name, "avfilter_version")) return reinterpret_cast<void*>(+[]() -> unsigned { return LIBAVFILTER_VERSION_INT; });
    return nullptr;
}
using Add = int (*)(AVFilterContext*, AVFrame*); using Get = int (*)(AVFilterContext*, AVFrame*, int); using Parse = int (*)(AVFilterGraph*, const char*, AVFilterInOut**, AVFilterInOut**);
using Alloc = AVFilterContext* (*)(AVFilterGraph*, const AVFilter*, const char*); using Free = void (*)(AVFilterGraph**);
template <class F> static F Ours(const char* name) { for (const pmiina::Hook& h : pmiina::Hooks()) if (!std::strcmp(h.name, name)) return reinterpret_cast<F>(h.ours); return nullptr; }
static void Originals()
{
    const auto its = [](const char* name, void* f) { for (const pmiina::Hook& h : pmiina::Hooks()) if (!std::strcmp(h.name, name)) *h.original = f; };
    its("avfilter_graph_parse2", reinterpret_cast<void*>(+[](AVFilterGraph*, const char*, AVFilterInOut**, AVFilterInOut**) { return 0; }));
    its("avfilter_graph_alloc_filter", reinterpret_cast<void*>(+[](AVFilterGraph* g, const AVFilter*, const char*) { return reinterpret_cast<AVFilterContext*>(reinterpret_cast<char*>(g) + 1); }));   // a name for it, nothing more
    its("avfilter_graph_free", reinterpret_cast<void*>(+[](AVFilterGraph** g) { *g = nullptr; }));
    its("av_buffersrc_add_frame", reinterpret_cast<void*>(+[](AVFilterContext*, AVFrame* f) { if (f) { passed->push_back({ f->pts, f->format == AV_PIX_FMT_VIDEOTOOLBOX ? f->data[3] : f->data[0] }); av_frame_unref(f); } return 0; }));
    its("av_buffersrc_get_nb_failed_requests", reinterpret_cast<void*>(+[](AVFilterContext*) { return 1u; }));
    its("av_buffersink_get_frame_flags", reinterpret_cast<void*>(+[](AVFilterContext*, AVFrame*, int) { return AVERROR(EAGAIN); }));
    its("av_buffersink_get_frame_rate", reinterpret_cast<void*>(&Rate));
}

constexpr int64_t kStep = 41667;
struct Film {
    AVFilterGraph graph{}; AVFilterGraph* g = &graph; AVFilterContext* c; std::vector<Shown> out; std::vector<const void*> own; int64_t at = 0; double longest = 0;
    Film() { std::vector<Shown>* const before = passed; passed = &out; Ours<Parse>("avfilter_graph_parse2")(g, "null@pushmpc", nullptr, nullptr); c = Ours<Alloc>("avfilter_graph_alloc_filter")(g, nullptr, "in"); (void)before; }
    void Next(bool buffer)   // buffer: decoded by VideoToolbox
    {
        AVFrame* const f = av_frame_alloc(); f->width = stand::kW; f->height = stand::kH; f->pts = at; at += kStep;
        if (buffer) {
            CVPixelBufferRef const pb = CVPixelBufferCreateStand(stand::kW, stand::kH); f->format = AV_PIX_FMT_VIDEOTOOLBOX; f->data[3] = reinterpret_cast<uint8_t*>(pb);
            f->buf[0] = av_buffer_create(f->data[3], 0, [](void*, uint8_t* p) { CVPixelBufferRelease(reinterpret_cast<CVPixelBufferRef>(p)); }, nullptr, 0); own.push_back(pb);
        } else {
            f->format = AV_PIX_FMT_YUV420P; Memory(f, alive); own.push_back(f->data[0]);
        }
        passed = &out; const double from = pm::MonoMs(); (void)Ours<Add>("av_buffersrc_add_frame")(c, f); AVFrame* const o = av_frame_alloc();
        while (Ours<Get>("av_buffersink_get_frame_flags")(c, o, 0) == 0) { const void* const its = buffer ? o->data[3] : o->data[0]; const size_t i = size_t(o->pts / kStep); const bool mine = o->pts % kStep == 0 && i < own.size() && own[i] == its; Sort({ o->pts, mine ? its : nullptr }); av_frame_unref(o); }
        longest = std::max(longest, pm::MonoMs() - from); AVFrame *a = f, *b = o; av_frame_free(&a); av_frame_free(&b);
    }
    void Sort(const Shown& s) { auto to = out.end(); while (to != out.begin() && to[-1].pts > s.pts) --to; out.insert(to, s); }
    void End() { const double from = pm::MonoMs(); if (g) Ours<Free>("avfilter_graph_free")(&g); ended = pm::MonoMs() - from; }
    double ended = 0;
    ~Film() { End(); }
    int Made() const { int n = 0; for (const Shown& s : out) n += !s.own; return n; }
    bool Whole(int n) const { int i = 0; for (const Shown& s : out) if (s.own) { if (s.pts != i * kStep) return false; ++i; } for (size_t k = 1; k < out.size(); ++k) if (out[k].pts <= out[k - 1].pts) return false; return i == n; }
};

constexpr int kPictures = 8;
static bool Set(int row, const wchar_t* word) { return pm::test::SeedSetting(row, word); }

// ---- the module's engine, on pictures in memory
static void Module(stand::Call call, const char* what)
{
    using namespace stand; m = {}; m.at = call; m.from = call == kSubmit ? 3 : 2; Film f; for (int i = 0; i < kPictures; ++i) f.Next(false); f.End(); f.own.clear();
    ROW(f.Whole(kPictures) && f.Made() == (call == kNone ? kPictures - 1 : 1), "%s: %zu pictures, %d of them made; the film's own are all there: %d", what, f.out.size(), f.Made(), f.Whole(kPictures));
    ROW(m.options.find("own_pictures=1\n") != std::string::npos && m.options.find("wait_ms=10000\n") != std::string::npos, "%s: it is told '%s'", what, m.options.c_str());
    const int held = alive, fills = filled; ROW(held == (call == kSubmit) && fills == (call == kWrite) && (call == kNone) == !m.without && m.ends >= 1, "%s: %d of the film's pictures stay while the call stands, and %d it was to make; the module hears that the film goes on %d times, ended %d times", what, held, fills, m.without, m.ends);
    if (!m.stuck) return;
    if (m.fills && fills) std::memset(m.fills, 7, size_t(kW) * kH);   // the late write: the film is over, its picture is there (a debug heap or AddressSanitizer would say otherwise)
    std::thread([] { m.back(m.its); }).join(); ROW(!alive && !filled, "%s: back, and %d of the film's pictures stay, %d it was to make", what, int(alive), int(filled));
}
// ---- Apple's engine on the decoder's own buffers
static void ZeroCopy()
{
    vt::Anew(); { Film f; for (int i = 0; i < kPictures; ++i) f.Next(true); ROW(f.Whole(kPictures) && f.Made() == kPictures - 1, "zero copy, a sound engine: %zu pictures, %d made", f.out.size(), f.Made()); } ROW(!CVPixelBuffersStanding(), "zero copy, a sound engine: %d buffers left", CVPixelBuffersStanding());
    vt::Anew(3); stand::m = {}; Film f; for (int i = 0; i < kPictures; ++i) f.Next(true); f.End();
    ROW(f.Whole(kPictures) && f.Made() == 1 && f.longest < 9000 && f.ended < 2000, "zero copy, it stands: %zu pictures, %d made, held for %.0f ms at most, ended in %.0f ms", f.out.size(), f.Made(), f.longest, f.ended);
    ROW(CVPixelBuffersStanding() == 1, "zero copy, it stands: %d buffers stay with the call", CVPixelBuffersStanding());
    // a seek: the graph is made anew while the call still stands. Apple's engine is not opened again, through the module neither
    { Film again; for (int i = 0; i < kPictures; ++i) again.Next(false); again.End(); ROW(again.Whole(kPictures) && again.Made() == kPictures - 1 && vt::of.opened == 1 && stand::m.options.find("backend=portable-vulkan\n") != std::string::npos, "behind a seek, it still stands: %d made, opened %d times, the module is told '%s'", again.Made(), vt::of.opened, stand::m.options.c_str()); }
    vt::GoOn(); ROW(Until([] { return !CVPixelBuffersStanding() && !pm::EnginesAway::Is("apple"); }), "zero copy, back: %d buffers left, away %d", CVPixelBuffersStanding(), pm::EnginesAway::Is("apple"));
    // an engine that stands at its end holds the film it was for, no longer than it may, and never another one
    vt::Anew(0, true); auto one = std::make_unique<Film>(); for (int i = 0; i < 3; ++i) one->Next(true); std::atomic<bool> over{ false }; std::thread ends([&] { one->End(); over = true; });
    { std::unique_lock<std::mutex> lk(vt::of.lock); vt::of.on.wait_for(lk, std::chrono::seconds(20), [] { return vt::of.holds; }); }
    { Film other; for (int i = 0; i < kPictures; ++i) other.Next(false); ROW(!over && other.Whole(kPictures) && other.longest < 2000, "another film while one's engine stands at its end (%d): held for %.0f ms", !over, other.longest); }
    ends.join(); ROW(one->ended < 11000, "an engine that stands at its end holds its film for %.0f ms", one->ended); vt::GoOn(); one.reset(); ROW(Until([] { return !CVPixelBuffersStanding() && !pm::EnginesAway::Is("apple"); }), "back from its end: %d buffers left", CVPixelBuffersStanding());
    vt::Anew();
}
// ---- the settings
static void Settings()
{
    const struct { const wchar_t* word; int mode; } locks[] = { { L"Off", 0 }, { L"On", 1 }, { L"Auto", 2 } };
    for (const auto& l : locks) { ROW(Set(ks::kRow_hudLock, l.word), "HUD Lock is stored"); Film f; f.Next(true); f.Next(true); ROW(vt::of.told.hudLock == l.mode, "HUD Lock %ls reaches Apple's engine as %d, wanted %d", l.word, vt::of.told.hudLock, l.mode); }
    const char* const line = "grain removal"; for (const bool on : { false, true }) { said.clear(); ROW(Set(ks::kRow_grainRemoval, on ? L"On" : L"Off"), "GrainRemoval is stored"); Film f; f.Next(false); f.Next(false); ROW(Said(line) == on, "grain removal %d: the log says that it is not here: '%s'", on, said.c_str()); }
    Set(ks::kRow_grainRemoval, L"Off");
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    _putenv_s("PUSHMPC_IINA_K", "2");
#else
    setenv("PUSHMPC_IINA_K", "2", 1);
#endif
    standSymbol = Ff; ROW(pmiina::g_av.Load(), "FFmpeg's functions"); Originals(); pmiina::g_containerFps = 24;
    Module(stand::kNone, "a sound engine"); Module(stand::kSubmit, "it stands in a push"); Module(stand::kWrite, "it stands in a made picture");
    ZeroCopy(); Settings();
    return RowsEnd("iina_film_test");
}
