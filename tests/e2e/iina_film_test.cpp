// iina_film_test: a film through IINA's side of PushMPC (routes/vapoursynth/src/iina_film.cpp), called as mpv's filter bridge calls libavfilter, with FFmpeg's own frames and stand-ins for what
// is the Mac's: the engine module (tests/support/pmeng_stand.h), Apple's engine (below) and Core Video's buffers (tests/support/apple_stand.h). An engine that stands in a call (a driver
// that hangs) holds no film: it goes on with its own pictures, and what the call was lent stays until it is back. What the settings say reaches the engine.
// An allocation that fails inside a hook, whichever it is, ends nobody's player.
// Film grain removal, in front of each of the engines: a drawn film with grain, on the processor (no Vulkan is linked here).
//   Not here: libmpv's import slots, VideoToolbox itself, IINA (iina_bridge.mm, apple_engine.mm).
//   iina_film_test      exit 0 = every row passed
#include "../../routes/vapoursynth/src/iina_film.h"
#include "../../engines/apple/apple_bounded.h"
#include "../../engines/apple/apple_buffers.h"
#include "../../platform/os/live_show.h"
#include "../../platform/store/setting_seed.h"
#include "../support/grain_film.h"
#include "../support/pmeng_stand.h"
#include "../support/rows.h"
#include "../support/seen_film.h"
extern "C" {
#include <libavutil/dovi_meta.h>
#include <libavutil/mem.h>
}
#include "../../base/clock.h"
#include "../../base/fnv.h"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <random>
#include <string>
#include <thread>
#include <vector>
extern "C" {
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
}

namespace ks = pm::settings;

// ---- memory that runs out on one thread, for as long as a hook of ours runs: the allocation number `at` of it, or every one of `large` bytes and more
namespace scarce {
static thread_local bool on = false; static thread_local long at = -1, seen = 0; static thread_local size_t large = SIZE_MAX; static thread_local int failed = 0;
struct In { In() { on = true; seen = 0; failed = 0; } ~In() { on = false; } };
static void* Of(size_t n)
{
    if (on && (seen++ == at || n >= large)) { ++failed; throw std::bad_alloc(); }
    if (void* const p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
}
void* operator new(size_t n) { return scarce::Of(n); }
void* operator new[](size_t n) { return scarce::Of(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
void operator delete[](void* p, size_t) noexcept { std::free(p); }

static std::mutex saidLock; static std::string said;
void pmiina::Log(const char* f, ...) { char b[2048]; va_list ap; va_start(ap, f); std::vsnprintf(b, sizeof(b), f, ap); va_end(ap); const std::lock_guard<std::mutex> lk(saidLock); said += b; said += '\n'; }
static bool Said(const char* what) { const std::lock_guard<std::mutex> lk(saidLock); return said.find(what) != std::string::npos; }

// ---- Apple's engine: one picture between two; it stands in the call `at`, or in its end
namespace vt {
struct Of { std::mutex lock; std::condition_variable on; int calls = 0, at = 0, opened = 0; bool holds = false, atEnd = false; pmvs::apple::Config told; std::function<void(CVPixelBufferRef, int64_t)> sees; } of;
static std::atomic<int> alike{ 0 }, pools{ 0 };   // buffers made like the decoder's, and how often a pool was made for them (one of a size, as apple_buffers.mm)
static int times = 1, count = 2;   // the engine's pictures are so many times as large, and so many for one of the film
constexpr uint8_t kGrey = 128;   // ... and of one light, so what is laid over them shows
static void Stand(std::unique_lock<std::mutex>& lk) { of.holds = true; of.on.notify_all(); of.on.wait(lk, [] { return !of.holds; }); }
static void GoOn() { { const std::lock_guard<std::mutex> lk(of.lock); of.holds = false; } of.on.notify_all(); }
static void Anew(int at = 0, bool atEnd = false) { const std::lock_guard<std::mutex> lk(of.lock); of.calls = 0; of.at = at; of.opened = 0; of.atEnd = atEnd; }
}
namespace pmvs::apple {
struct Engine::Impl { bool made = false; };
Engine::Engine() : m(new Impl) {}
Engine::~Engine() { std::unique_lock<std::mutex> lk(vt::of.lock); if (m->made && vt::of.atEnd) vt::Stand(lk); }
bool Engine::Configure(const Config& c, std::string&, std::string& info) { const std::lock_guard<std::mutex> lk(vt::of.lock); vt::of.told = c; ++vt::of.opened; m->made = true; info = "stand"; return true; }
struct BuffersLike::Impl { int w = 0, h = 0; }; BuffersLike::BuffersLike() : m(new Impl) {} BuffersLike::~BuffersLike() = default;
void* BuffersLike::Of(void* pb, std::string&) { ++vt::alike; const auto* const b = static_cast<CVPixelBufferRef>(pb); if (m->w != b->w || m->h != b->h) m->w = b->w, m->h = b->h, ++vt::pools; return CVPixelBufferCreatePicture(b->w, b->h); }
int Engine::K() const { return vt::count; } int Engine::OutWidth() const { return vt::times * vt::of.told.width; } void Engine::Limit(int) {} void Engine::Forget() {}
bool Engine::ProcessBuffer(void* pb, const Colour&, int64_t pts, bool follows, std::vector<void*>& gen, void*& cur, bool& pair, std::string&)
{
    std::unique_lock<std::mutex> lk(vt::of.lock); if (++vt::of.calls == vt::of.at) vt::Stand(lk); if (vt::of.sees) vt::of.sees(static_cast<CVPixelBufferRef>(pb), pts);
    const auto picture = [] { auto* const b = CVPixelBufferCreatePicture(vt::times * vt::of.told.width, vt::times * vt::of.told.height); std::fill(b->planes[0].begin(), b->planes[0].end(), vt::kGrey); return b; }; cur = vt::times > 1 ? picture() : CVPixelBufferRetain(static_cast<CVPixelBufferRef>(pb)); if ((pair = follows)) for (int i = 1; i < vt::count; ++i) gen.push_back(picture());
    return true;
}
}

// ---- libavfilter: what reaches the real graph is the film's own picture passed on
struct Shown { int64_t pts; const void* own; };   // own: the source picture it is (its first plane, or its pixel buffer), null: a made one
static std::vector<Shown>* passed = nullptr;
static std::deque<AVFrame*>* through = nullptr;   // set: the real graph hands the pictures on again that reach it, as libavfilter does
static AVRational Rate(const AVFilterContext*) { return { 24, 1 }; }
static std::atomic<int> alive{ 0 }, filled{ 0 };   // the film's pictures somebody holds, and the ones to be made
static void Memory(AVFrame* f, std::atomic<int>& count)
{
    const int w = f->width, h = f->height; const size_t bytes = size_t(w) * h * 3 / 2; uint8_t* const p = static_cast<uint8_t*>(av_malloc(bytes)); std::memset(p, 60, bytes); ++count;
    f->buf[0] = av_buffer_create(p, bytes, [](void* its, uint8_t* d) { --*static_cast<std::atomic<int>*>(its); av_free(d); }, &count, 0); f->data[0] = p; f->data[1] = p + size_t(w) * h; f->data[2] = f->data[1] + size_t(w) * h / 4;
    f->linesize[0] = w; f->linesize[1] = f->linesize[2] = w / 2;
}
static void* Ff(const char* name)
{
    if (!std::strcmp(name, "av_frame_get_buffer")) return reinterpret_cast<void*>(+[](AVFrame* f, int) { Memory(f, filled); return 0; });   // FFmpeg's, counted
#define ITS(f) if (!std::strcmp(name, #f)) return reinterpret_cast<void*>(&f)
    ITS(avutil_version); ITS(av_frame_alloc); ITS(av_frame_free); ITS(av_frame_copy_props); ITS(av_frame_move_ref); ITS(av_frame_unref); ITS(av_frame_ref); ITS(av_buffer_create);
    ITS(av_buffer_ref); ITS(av_buffer_unref); ITS(av_hwframe_ctx_alloc); ITS(av_hwframe_ctx_init); ITS(av_hwdevice_ctx_create); ITS(av_hwframe_transfer_data); ITS(av_frame_remove_side_data);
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
    its("av_buffersrc_add_frame", reinterpret_cast<void*>(+[](AVFilterContext*, AVFrame* f) { if (f && through) through->push_back(av_frame_clone(f)); if (f) { passed->push_back({ f->pts, f->format == AV_PIX_FMT_VIDEOTOOLBOX ? f->data[3] : f->data[0] }); av_frame_unref(f); } return 0; }));
    its("av_buffersrc_get_nb_failed_requests", reinterpret_cast<void*>(+[](AVFilterContext*) { return 1u; }));
    its("av_buffersink_get_frame_flags", reinterpret_cast<void*>(+[](AVFilterContext*, AVFrame* to, int) { if (!through || through->empty()) return AVERROR(EAGAIN); AVFrame* f = through->front(); through->pop_front(); av_frame_move_ref(to, f); av_frame_free(&f); return 0; }));
    its("av_buffersink_get_frame_rate", reinterpret_cast<void*>(&Rate));
}

static int64_t step = 41667;   // from one picture to the next, us
// ---- a drawn film with grain, and what came of it
struct Reel {
    static constexpr int kW = grain_film::kW, kH = grain_film::kH; std::vector<std::vector<uint8_t>> grainy{ size_t(grain_film::kDrawn) };
    Reel() { std::mt19937 rng(3); std::normal_distribution<double> noise(0, grain_film::kGrain); for (size_t i = 0; i < grainy.size(); ++i) { grainy[i].resize(size_t(kW) * kH); for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) grainy[i][size_t(y) * kW + size_t(x)] = uint8_t(grain_film::Luma(double(i), x, y) + noise(rng) + 0.5); } }
    static uint8_t Colour(size_t drawn) { return uint8_t(100 + drawn); }
    static double Error(const uint8_t* luma, ptrdiff_t pitch, size_t drawn) { double e = 0; for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) { const double d = luma[y * pitch + x] - grain_film::Luma(double(drawn), x, y); e += d * d; } return e / (double(kW) * kH); }
};
struct Film {
    AVFilterGraph graph{}; AVFilterGraph* g = &graph; AVFilterContext* c; std::vector<Shown> out; std::vector<const void*> own; int64_t at = 0; double longest = 0;
    const Reel* reel = nullptr; int cleaned = 0, nearer = 0, odd = 0; double is = 0, was = 0; std::map<int64_t, uint32_t> handed;   // odd: another picture, other colours, or not what the engine was handed
    Film() { std::vector<Shown>* const before = passed; passed = &out; Ours<Parse>("avfilter_graph_parse2")(g, "null@pushmpc", nullptr, nullptr); c = Ours<Alloc>("avfilter_graph_alloc_filter")(g, nullptr, "in"); (void)before; }
    void Next(bool buffer)   // buffer: decoded by VideoToolbox
    {
        AVFrame* const f = av_frame_alloc(); f->width = reel ? Reel::kW : stand::kW; f->height = reel ? Reel::kH : stand::kH; f->pts = at; at += step; const size_t drawn = grain_film::At(f->pts / step);
        if (buffer) {
            CVPixelBufferRef const pb = reel ? CVPixelBufferCreatePicture(Reel::kW, Reel::kH) : CVPixelBufferCreateStand(stand::kW, stand::kH);
            if (reel) pb->planes[0] = reel->grainy[drawn], std::fill(pb->planes[1].begin(), pb->planes[1].end(), Reel::Colour(drawn)); f->format = AV_PIX_FMT_VIDEOTOOLBOX; f->data[3] = reinterpret_cast<uint8_t*>(pb);
            f->buf[0] = av_buffer_create(f->data[3], 0, [](void*, uint8_t* p) { CVPixelBufferRelease(reinterpret_cast<CVPixelBufferRef>(p)); }, nullptr, 0); own.push_back(pb);
        } else {
            f->format = AV_PIX_FMT_YUV420P; Memory(f, alive); own.push_back(f->data[0]); if (reel) std::copy(reel->grainy[drawn].begin(), reel->grainy[drawn].end(), f->data[0]), std::memset(f->data[1], Reel::Colour(drawn), size_t(Reel::kW) * Reel::kH / 2);
        }
        if (dress) dress(f); Pass(f, buffer); AVFrame* a = f; av_frame_free(&a);
    }
    void Over(bool buffer) { Pass(nullptr, buffer); }   // the film's end, as mpv tells it
    void Judge(const AVFrame* o)   // a picture of the drawn film
    {
        const size_t drawn = grain_film::At(o->pts / step); auto* const pb = o->format == AV_PIX_FMT_VIDEOTOOLBOX ? reinterpret_cast<CVPixelBufferRef>(o->data[3]) : nullptr; const uint8_t* const luma = pb ? pb->planes[0].data() : o->data[0], * const colour = pb ? pb->planes[1].data() : o->data[1];
        if (pb && pb->w != Reel::kW) return;   // made larger: nothing to hold it against
        const ptrdiff_t pitch = pb ? pb->w : o->linesize[0]; bool as = true; for (int y = 0; y < Reel::kH && as; ++y) as = !std::memcmp(luma + y * pitch, &reel->grainy[drawn][size_t(y) * Reel::kW], size_t(Reel::kW));
        odd += colour[0] != Reel::Colour(drawn) || colour[size_t(Reel::kW) * Reel::kH / 4 - 1] != Reel::Colour(drawn); if (const auto at = handed.find(o->pts); at != handed.end() && !laid) odd += at->second != pm::Fnv1a32(luma, size_t(pitch) * Reel::kH);
        if (as) return; ++cleaned; const double e = Reel::Error(luma, pitch, drawn), e0 = Reel::Error(reel->grainy[drawn].data(), Reel::kW, drawn); nearer += e < 0.6 * e0; is += e; was += e0;
    }
    std::function<void(AVFrame*)> dress;   // what its decoder says beside each picture
    std::function<void(const AVFrame*)> sees;   // who takes the pictures in this film's place
    bool laid = false;   // its grain is put back, over what the engine got
    struct { int n = 0, bare = 0; double is = 0, same = 0, apart = 0; } larger[2];   // pictures made larger, [1]: the film's own; bare: nothing lies over it; is: the squares of what does; the share of its samples that are as they were, and 2 and more codes off
    void Larger(const AVFrame* o)
    {
        auto* const pb = reinterpret_cast<CVPixelBufferRef>(o->data[3]); auto& to = larger[o->pts % step == 0]; double e = 0, same = 0, apart = 0; const double all = double(pb->planes[0].size()); for (const uint8_t v : pb->planes[0]) { const int d = std::abs(int(v) - vt::kGrey); e += d * d; same += d == 0; apart += d > 1; } ++to.n; if (e == 0) { ++to.bare; return; } to.is += e / all; to.same += same / all; to.apart += apart / all;
    }
    void Pass(AVFrame* f, bool buffer)
    {
        passed = &out; const double from = pm::MonoMs(); { const scarce::In in; (void)Ours<Add>("av_buffersrc_add_frame")(c, f); } AVFrame* const o = av_frame_alloc();
        while (Ours<Get>("av_buffersink_get_frame_flags")(c, o, 0) == 0) { if (sees) { sees(o); av_frame_unref(o); continue; } if (reel && vt::times > 1) Larger(o); if (reel && o->pts % step == 0) { Judge(o); Sort({ o->pts, o }); av_frame_unref(o); continue; } const void* const its = buffer ? o->data[3] : o->data[0]; const size_t i = size_t(o->pts / step); const bool mine = o->pts % step == 0 && i < own.size() && own[i] == its; Sort({ o->pts, mine ? its : nullptr }); av_frame_unref(o); }
        longest = std::max(longest, pm::MonoMs() - from); AVFrame* b = o; av_frame_free(&b);
    }
    void Sort(const Shown& s) { auto to = out.end(); while (to != out.begin() && to[-1].pts > s.pts) --to; out.insert(to, s); }
    void End() { const double from = pm::MonoMs(); if (g) Ours<Free>("avfilter_graph_free")(&g); ended = pm::MonoMs() - from; }
    double ended = 0;
    ~Film() { End(); }
    int Made() const { int n = 0; for (const Shown& s : out) n += !s.own; return n; }
    bool Whole(int n) const { int i = 0; for (const Shown& s : out) if (s.own) { if (s.pts != i * step) return false; ++i; } for (size_t k = 1; k < out.size(); ++k) if (out[k].pts <= out[k - 1].pts) return false; return i == n; }
};

constexpr int kPictures = 8;
static bool Set(int row, const wchar_t* word) { return pm::test::SeedSetting(row, word); }
static void Environment(const char* k)   // how many pictures for one of the film's; "": by the film's rate and the screen's
{
#ifdef _WIN32
    _putenv_s("PUSHMPC_IINA_K", k);
#else
    setenv("PUSHMPC_IINA_K", k, 1);
#endif
}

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
// ---- no memory, in each of the engines: as it opens, and in the middle of the film. What cannot be had costs the picture it was for, and the one that waited; the film goes on in order
static void Scarce()
{
    constexpr int kLost = 2, kFib = 30; { const std::lock_guard<std::mutex> lk(saidLock); said.reserve(size_t(1) << 22); }
    int some[2] = {}; const int usual = std::exchange(vt::count, 4); for (const bool buffer : { false, true }) for (const int when : { 0, 1, 2, 4 }) {   // the queue takes room at the first pairs
        int tries = 0, wrong = 0, least = kPictures; bool all = false; std::string what;
        for (long n = 0, last = 1; !all && tries < 400; ++tries) {
            stand::m = {}; vt::Anew(); Film f; f.out.reserve(64); for (int i = 0; i < kPictures; ++i) { scarce::at = i == when ? n : -1; f.Next(buffer); if (i == when) all = !scarce::failed; } scarce::at = -1;
            int its = 0; bool order = true; for (size_t i = 0; i < f.out.size(); ++i) its += f.out[i].own != nullptr, order = order && (!i || f.out[i].pts > f.out[i - 1].pts);
            least = std::min(least, its); if (!order || its < kPictures - kLost) { ++wrong; what = std::to_string(n) + ": " + std::to_string(its) + " of the film's own"; }
            if (when || n < kFib) ++n; else n += std::exchange(last, last + n / 8);   // an engine opens with thousands: closer together at first
        }
        ROW(all && !wrong && !alive && !CVPixelBuffersStanding(), "no memory, buffers %d, picture %d: %d tries to the end %d, %d bad (%s), at least %d of %d pictures, %d held, %d buffers left", buffer, when, tries, all, wrong, what.c_str(), least, kPictures, int(alive), CVPixelBuffersStanding()); some[buffer] += tries - 1;
        std::printf("no memory, buffers %d, in picture %d: %d allocations failed in turn, at least %d of the film's %d pictures each time\n", buffer, when, tries - 1, least, kPictures);
    }
    vt::count = usual; ROW(some[0] && some[1], "no memory: nothing was asked for (%d, %d)", some[0], some[1]);
}
// ---- Apple's engine on the decoder's own buffers
#ifdef _WIN32
static std::string Without()   // why nothing runs, by this program's record
{
    for (const auto& x : pm::live::List()) if (const auto r = pm::live::Read(x.text); r && r->player == pm::live::Program()) return r->off;
    return "no record";
}
#endif
static void ZeroCopy()
{
    vt::Anew(); { Film f; for (int i = 0; i < kPictures; ++i) f.Next(true); ROW(f.Whole(kPictures) && f.Made() == kPictures - 1, "zero copy, a sound engine: %zu pictures, %d made", f.out.size(), f.Made()); } ROW(!CVPixelBuffersStanding(), "zero copy, a sound engine: %d buffers left", CVPixelBuffersStanding());
    vt::Anew(3); stand::m = {}; Film f; for (int i = 0; i < kPictures; ++i) f.Next(true);
#ifdef _WIN32
    { const std::string why = Without(); ROW(why == pm::live::Plain(pm::live::kLeft), "zero copy, it stands: the app hears '%s'", why.c_str()); }
#endif
    f.End();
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
}
// ---- film grain removal, in front of the module's engine (pictures in memory), of Apple's (the decoder's buffers) and alone (x1)
static void Grain()
{
    double taken = 0;   // the squares of the grain that goes out of a picture
    const Reel reel; constexpr int kWant = 25, kFilm = 600; const int64_t usual = std::exchange(step, 1000000); pmiina::g_containerFps = 1;   // one picture a second: any machine has the time
    ROW(Set(ks::kRow_grainRemoval, L"On"), "GrainRemoval is stored");
    const struct { const char* what; bool buffer, alone, back; } kinds[] = { { "the module", false, false, false }, { "Apple's engine", true, false, false }, { "no engine", false, true, false }, { "the module, put back", false, false, true }, { "Apple's engine, put back", true, false, true } };
    // the film plays on until its grain is measured, and its length counts from there. A round that never comes is the fault, and that is waited for once
    const auto rounds = [] { const std::lock_guard<std::mutex> lk(saidLock); int n = 0; for (size_t at = 0; (at = said.find("grain meter: round", at)) != said.npos; ++at) ++n; return n; }; constexpr double kRoundS = 100; constexpr int kSlowMs = 250; bool never = false;
    struct Pace { int had = 0, known = 0; double from = pm::MonoS(); };   // the rounds a film has seen, the last picture its grain was not known at, and since when it waits for a round
    const auto pause = [&](Pace& p, int n, bool knows) {
        if (knows || never) return; p.known = n; if (const int now = rounds(); now > p.had) p.had = now, p.from = pm::MonoS();
        never = pm::MonoS() - p.from > kRoundS; std::this_thread::sleep_for(std::chrono::milliseconds(n < kFilm ? grain_film::Pause(n, false) : kSlowMs)); };
    const auto plays = [&](const Pace& p, int n) { return n < (never ? grain_film::kCollects : p.known + kFilm); };
    for (const auto& k : kinds) {
        ROW(Set(ks::kRow_grainRestore, k.back ? L"On" : L"Off"), "GrainRestore is stored"); if (k.alone) Environment("1"); pmiina::g_rateReset = true;   // another film
        stand::m = {}; vt::Anew(); said.clear(); const int buffers = CVPixelBuffersStanding();
        const auto play = [&](Film& f, auto&& on) {
            f.reel = &reel; f.laid = k.back; stand::m.sees = [&f](const pmeng_image& i, int64_t pts) { f.handed[pts] = pm::Fnv1a32(i.data[0], size_t(i.linesize[0]) * i.height); }; vt::of.sees = [&f](CVPixelBufferRef pb, int64_t pts) { f.handed[pts] = pm::Fnv1a32(pb->planes[0].data(), pb->planes[0].size()); };
            int n = 0; Pace p; for (; plays(p, n) && on(f, n); ++n) { f.Next(k.buffer); pause(p, n, f.cleaned > 0); } return n; };
        auto one = std::make_unique<Film>(); const int n = play(*one, [&](Film& f, int) { return f.cleaned < kWant; }); one->Over(k.buffer); Film& f = *one; const double is = f.is / std::max(f.cleaned, 1), was = f.was / std::max(f.cleaned, 1);
        if (k.buffer && !k.back) taken = was - is;
        std::printf("a film with grain, %s: %d of %d pictures cleaned, %d nearer, error %.3f of %.3f\n", k.what, f.cleaned, n, f.nearer, is, was);
        ROW(f.cleaned >= kWant && !f.odd && (k.back ? is > 0.72 * was && is < 1.32 * was : f.nearer == f.cleaned), "%s: %d of %d cleaned, %d nearer, %d odd, error %.3f of %.3f, %d rounds measured; '%s'", k.what, f.cleaned, n, f.nearer, f.odd, is, was, rounds(), said.c_str());
        ROW(f.Whole(n) && f.Made() == (k.alone ? 0 : n - 1) && int(f.handed.size()) == (k.alone ? 0 : n), "%s: %zu pictures for %d, %d made, all there in order %d, %zu handed on", k.what, f.out.size(), n, f.Made(), f.Whole(n), f.handed.size());
        const int64_t at = one->at; one.reset(); Film next; next.at = at; const int before = 6; play(next, [&](Film&, int i) { return i < before; });   // a seek: another graph
        ROW(next.cleaned >= before - 3 && !next.odd, "%s, behind a seek: %d of %d cleaned at once, %d odd", k.what, next.cleaned, before, next.odd);
        {   // no memory for a whole picture, which its clean luma needs and the grain that goes back: the film plays on, and the next ones are whole again
            const size_t own = next.own.size(), had = next.out.size(); scarce::large = size_t(Reel::kW) * Reel::kH; next.Next(k.buffer); const int failed = scarce::failed; scarce::large = SIZE_MAX; for (int i = 0; i < before; ++i) next.Next(k.buffer);
            int film = 0; bool order = true; for (size_t i = had; i < next.out.size(); ++i) film += next.out[i].own != nullptr, order = order && next.out[i].pts > next.out[i - 1].pts;
            ROW(failed && order && film >= int(next.own.size() - own) - 3, "%s, no memory for a picture (%d times): %d of the film's %zu, in order %d", k.what, failed, film, next.own.size() - own, order); }
        next.End(); stand::m.sees = {}; vt::of.sees = {}; ROW(CVPixelBuffersStanding() == buffers && !alive, "%s: %d buffers and %d pictures left", k.what, CVPixelBuffersStanding() - buffers, int(alive)); if (k.alone) Environment("2");
    }
    // the engine stands in a call: every picture of the film is there once, in order, and what the call was lent stays until it is back
    for (const bool buffer : { false, true }) {
        pmiina::g_rateReset = true; stand::m = {}; if (!buffer) stand::m.at = stand::kSubmit, stand::m.from = 3; vt::Anew(buffer ? 3 : 0); const int buffers = CVPixelBuffersStanding(); Film f; f.reel = &reel; for (int i = 0; i < kPictures; ++i) f.Next(buffer); f.Over(buffer); f.End();
        ROW(f.Whole(kPictures) && !f.odd && f.Made() == 1, "it stands, buffers %d: %zu pictures, %d made, all there %d, %d odd", buffer, f.out.size(), f.Made(), f.Whole(kPictures), f.odd);
        ROW(buffer ? CVPixelBuffersStanding() - buffers == 1 : alive == 1, "it stands, buffers %d: %d buffers and %d pictures stay with the call", buffer, CVPixelBuffersStanding() - buffers, int(alive));
        if (buffer) vt::GoOn(); else std::thread([] { stand::m.back(stand::m.its); }).join(); ROW(Until([&] { return CVPixelBuffersStanding() == buffers && !alive && !pm::EnginesAway::Is("apple"); }), "it stands, buffers %d, back: %d buffers, %d pictures left", buffer, CVPixelBuffersStanding() - buffers, int(alive));
    }
    // Apple's engine makes them larger and their grain goes back: the film's buffers and the larger ones come in turn, and each size has its pool for as long as the film plays
    { ROW(Set(ks::kRow_grainRestore, L"On"), "GrainRestore is stored"); vt::times = 2; pmiina::g_rateReset = true; stand::m = {}; vt::Anew(); said.clear(); vt::alike = vt::pools = 0; Film f; f.reel = &reel; f.laid = true; int n = 0, out = 0; bool known = false; Pace p;
      for (; plays(p, n) && out < 6; ++n) { f.Next(true); known = Said("measured and goes out from here on"); out += known; pause(p, n, known); }
      for (const bool own : { false, true }) { const auto& l = f.larger[own]; const int over = l.n - l.bare; const double each = std::max(over, 1), is = l.is / each, same = l.same / each, apart = l.apart / each; std::printf("made larger and put back, the film's own %d: grain over %d of %d pictures, %.4f of the %.4f taken out; %.3f of the samples as they were, %.3f 2 codes off and more\n", own, over, l.n, is, taken, same, apart);
        ROW(over >= 5 && is > 0.72 * taken && is < 1.32 * taken && same > 0.1 && apart > 0.01, "made larger and put back, the film's own %d: grain over %d of %d pictures, %.4f of %.4f, %.3f and %.3f", own, over, l.n, is, taken, same, apart); }
      ROW(known && vt::alike > n && vt::pools == 2, "made larger and put back: %d buffers for %d pictures, a pool made %d times; '%s'", int(vt::alike), n, int(vt::pools), said.c_str()); vt::times = 1; }
    ROW(!CVPixelBuffersGoneLocked(), "%d buffers went while they were locked", int(CVPixelBuffersGoneLocked()));
    // off: the film's own memory goes through, no buffer is made, nothing waits
    step = usual; pmiina::g_containerFps = 24; Set(ks::kRow_grainRemoval, L"Off"); Set(ks::kRow_grainRestore, L"Off"); pmiina::g_rateReset = true; vt::alike = 0; vt::Anew(); stand::m = {}; said.clear();
    for (const bool buffer : { false, true }) { stand::m.heard.clear(); Film f; f.Next(buffer); f.Next(buffer); ROW(stand::m.heard.find("lacks") == std::string::npos, "removal off, buffers %d: the module hears '%s'", buffer, stand::m.heard.c_str()); ROW(f.Whole(2) && f.Made() == 1 && !vt::alike && !Said("grain"), "removal off, buffers %d: %zu pictures at once, the film's own %d, %d buffers made; '%s'", buffer, f.out.size(), f.Whole(2), int(vt::alike), said.c_str()); }
}

// ---- Colour vision assist over every picture that IINA gets, the film's own and the made ones, whoever makes them and where nobody does: the same film without it, changed once, in memory of its own
static void Seen()
{
    struct Pic { int64_t pts; int w, h; std::vector<uint8_t> y, u, v; const void* at; int light; };   // light: how much it says of its own light
    constexpr AVFrameSideDataType kLight[] = { AV_FRAME_DATA_DYNAMIC_HDR_PLUS, AV_FRAME_DATA_DYNAMIC_HDR_VIVID }; const auto dress = [&](AVFrame* f) { for (const auto t : kLight) av_frame_new_side_data(f, t, 8); };
    const Reel reel; pm::vision::Film as; as.wish = { pm::vision::Kind::Green }; as.codes = { pm::YuvColour::kBt601, pm::YuvColour::kLimited };   // of this size and with no word of its own, as mpv takes it
    const struct { const char* what; bool buffer; const char* k; bool combed = false; } kinds[] = { { "the module", false, "2" }, { "Apple's engine", true, "2" }, { "no engine", false, "1" }, { "no engine, the decoder's buffers", true, "1" }, { "an interlaced film behind a seek", false, "2", true } };
    for (const auto& k : kinds) {
        std::vector<Pic> out[2]; int held = 0; const int buffers = CVPixelBuffersStanding(); Environment(k.k); std::deque<AVFrame*> graph; through = &graph; said.clear();
        for (const bool on : { false, true }) {
            ROW(Set(ks::kRow_colourVision, on ? L"GreenWeak" : L"Off"), "ColourVision is stored"); pmiina::g_rateReset = true; stand::m = {}; vt::Anew(); Film f; f.reel = &reel; if (k.combed) pmiina::g_rateReset = false, pmiina::g_ilVerdict = 2;   // as the graph before the seek measured it
            f.dress = dress;            f.sees = [&, on](const AVFrame* o) {
                auto* const pb = o->format == AV_PIX_FMT_VIDEOTOOLBOX ? reinterpret_cast<CVPixelBufferRef>(o->data[3]) : nullptr; Pic p{ o->pts, o->width, o->height, {}, {}, {}, pb ? static_cast<const void*>(pb) : o->data[0], 0 }; for (const auto t : kLight) p.light += av_frame_get_side_data(o, t) != nullptr; const int cw = p.w / 2, ch = p.h / 2;
                for (int y = 0; y < p.h; ++y) for (int x = 0; x < p.w; ++x) p.y.push_back(pb ? pb->planes[0][size_t(y) * p.w + x] : o->data[0][y * o->linesize[0] + x]);
                for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) { p.u.push_back(pb ? pb->planes[1][size_t(y) * p.w + 2 * x] : o->data[1][y * o->linesize[1] + x]); p.v.push_back(pb ? pb->planes[1][size_t(y) * p.w + 2 * x + 1] : o->data[2][y * o->linesize[2] + x]); }
                if (on && o->pts % step == 0) held += f.own[size_t(o->pts / step)] == p.at; out[on].push_back(std::move(p)); };
            for (int i = 0; i < kPictures; ++i) f.Next(k.buffer); f.Over(k.buffer); f.End();
        }
        through = nullptr; pm::test::SeenOff all; bool same = out[0].size() == out[1].size(); for (size_t i = 0; same && i < out[0].size(); ++i) { const Pic &a = out[0][i], &b = out[1][i]; same = a.pts == b.pts && a.w == b.w && a.h == b.h && !b.light && (a.light || a.pts % step);
            const auto at = [](const Pic& p) { return [&p](int plane, int x, int y) { return int(plane ? (plane == 1 ? p.u : p.v)[size_t(y) * (p.w / 2) + x] : p.y[size_t(y) * p.w + x]); }; }; if (same) all.Add(pm::test::Against(a.w, a.h, 8, as, at(a), at(b))); }
        std::printf("the assist in IINA, %s: %zu pictures, %.2f codes off at most\n", k.what, out[1].size(), all.off);
        ROW(same && all.pictures >= kPictures && all.Right() && !held && Said("Colour vision assist: on, green-weak, 100 %, an ordinary film"), "the assist, %s: %zu pictures (%zu without), off by %.2f codes, moved by %.0f, %d in the decoder's own memory; '%s'", k.what, out[1].size(), out[0].size(), all.off, all.moved, held, said.c_str());
        ROW(CVPixelBuffersStanding() == buffers && !alive, "the assist, %s: %d buffers and %d pictures left", k.what, CVPixelBuffersStanding() - buffers, int(alive)); pmiina::g_ilVerdict = 0;
    }
    Set(ks::kRow_colourVision, L"Off"); Environment("2"); pmiina::g_rateReset = true;
}

// ---- what the app hears of a film whose grain stays though removal is on (its picture is too small to be measured): from each engine that is set up for it, and also where none is
static std::string Recorded()   // this program's record: what runs, and what does not
{
#ifdef _WIN32
    for (const auto& x : pm::live::List()) if (const auto r = pm::live::Read(x.text); r && r->player == pm::live::Program()) { std::string s; for (const auto& p : r->runs) s += p + "|"; for (const auto& l : r->lacks) s += pm::live::LackText(l); return s; }
#endif
    return "none";
}
static void Told()
{
    const std::string kWhy = "GrainRemoval size 64.0 48.0"; ROW(Set(ks::kRow_grainRemoval, L"On"), "GrainRemoval is stored");
    // the container says 30 pictures a second, their times 24: on a screen of 120 the engine is set up a second time
    Environment(""); pmiina::g_containerFps = 30; pmiina::g_displayFps = 120; pmiina::g_rateReset = true; said.clear(); stand::m = {}; stand::m.k = 4;
    { Film f; for (int i = 0; i < 12; ++i) f.Next(false); const std::string& h = stand::m.heard; int n = 0; for (size_t at = 0; (at = h.find("lacks=" + kWhy, at)) != h.npos; ++at) ++n;
      ROW(Said("the engine is set up again") && n == 2 && h.rfind("lacks=") > h.rfind("open"), "set up again for the measured rate: the module hears '%s'; '%s'", h.c_str(), said.c_str()); }
    pmiina::g_containerFps = 24; pmiina::g_displayFps = 0; pmiina::g_rateReset = true;
#ifdef _WIN32
    {   // Colour vision assist in a film whose colours only the player makes, where no engine runs: the picture stays, and the app hears why
        Set(ks::kRow_grainRemoval, L"Off"); Set(ks::kRow_colourVision, L"GreenWeak"); Environment("1"); vt::Anew(); pmiina::g_rateReset = true; Film f;
        f.dress = [](AVFrame* p) { size_t size = 0; AVDOVIMetadata* const d = av_dovi_metadata_alloc(&size); av_dovi_get_header(d)->bl_video_full_range_flag = 1; av_frame_new_side_data_from_buf(p, AV_FRAME_DATA_DOVI_METADATA, av_buffer_create(reinterpret_cast<uint8_t*>(d), size, [](void*, uint8_t* of) { av_free(of); }, nullptr, 0)); };
        f.Next(false); f.Next(false); const std::string r = Recorded(); ROW(r.ends_with("ColourVision dolby 0.0 0.0"), "the assist in Dolby Vision's own colours, no engine: the record says '%s'", r.c_str());
        f.End(); Set(ks::kRow_colourVision, L"Off"); Set(ks::kRow_grainRemoval, L"On"); pmiina::g_rateReset = true;
    }
    for (const bool alone : { false, true }) {   // Apple's engine; none (x1)
        Environment(alone ? "1" : "2"); vt::Anew(); Film f; f.Next(!alone); f.Next(!alone); const std::string r = Recorded(); ROW(r.ends_with(kWhy) && r == (alone ? "" : "2x Apple VideoToolbox|24 \xE2\x86\x92 48 fps|") + kWhy && f.Whole(2), "alone %d: the record says '%s'", alone, r.c_str());
        Set(ks::kRow_grainRemoval, L"Off"); f.End(); Film next; next.Next(!alone); const std::string after = Recorded(); ROW(alone ? after == "none" : after.find("Grain") == after.npos && after != "none", "alone %d, switched off, the same film: '%s'", alone, after.c_str()); Set(ks::kRow_grainRemoval, L"On"); }
#endif
    Set(ks::kRow_grainRemoval, L"Off"); Environment("2");
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Environment("2");
    standSymbol = Ff; ROW(pmiina::g_av.Load(), "FFmpeg's functions"); Originals(); pmiina::g_containerFps = 24;
    Scarce(); Module(stand::kNone, "a sound engine"); Module(stand::kSubmit, "it stands in a push"); Module(stand::kWrite, "it stands in a made picture");
    ZeroCopy(); Settings(); Told(); Seen(); Grain();
    return RowsEnd("iina_film_test");
}
