// kodi_film_test (Windows): a film through the Kodi add-on's own sources (routes/kodi/src) on the stand-in of Kodi's API (tests/kodistub) and the Vulkan engine, then the processor's: decoded
// pictures go in as FFmpeg's decoder hands them over, and what Kodi would show is read out of its frame buffers, with its time.
//   Film grain removal: the same film with it and without gives the same pictures at the same times, byte for byte while the film is clean (start, a seek, a gap, a pause,
// a cut, held drawings, the end); the drawn truth set (tests/support/grain_scene.h) through the decoder, also where nothing else is asked of the engine.
//   --tool: kodi_film_test <width> <height> <bits> <grain> <x>: the truth set in another size; kodi_film_test hash: the outputs' hashes without removal, to hold two builds side by side
#include "../../routes/kodi/src/adapter.h"
#include "../../routes/kodi/src/engine/bounded_engine.h"
#include "../../routes/kodi/src/windows_screen.h"
#include "../../platform/os/in_front.h"
#include "../../platform/store/engine_costs.h"
#include "../../platform/store/setting_seed.h"
#include "../support/grain_film.h"
#include "../support/grain_laid.h"
#include "../support/grain_scene.h"
#include "../support/grain_slow.h"
#include "gpu_backend.h"   // the card and the costs a row states
#include "portable_engine.h"
#include "../row_table.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
extern "C" {
#include <libavutil/opt.h>
}
#include <deque>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>
#include <tuple>

using namespace pmkodi; namespace gs = grain_scene;

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

namespace {
constexpr double kFps = 1;   // slow enough that no PC is late for it, whatever else it does: a late film gives made pictures up
constexpr int64_t kStep = int64_t(1e6 / kFps);

struct Shown { int64_t pts; bool real; std::vector<uint8_t> luma, colour; uint64_t hash; bool hdr = false, packed = false; bool operator==(const Shown& o) const { return pts == o.pts && real == o.real && hash == o.hash; } };
uint64_t Hash(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) { uint64_t h = 14695981039346656037ull; for (const auto* v : { &a, &b }) for (const uint8_t x : *v) h = (h ^ x) * 1099511628211ull; return h; }

// a row for the Vulkan engine where there is none
void Skipped(const std::string& why) { std::printf("skipped: %s\n", why.c_str()); CHECK(!pm_env("PM_REQUIRE_GPU"), "a Vulkan engine is required here"); }

std::vector<uint8_t> given;   // Kodi's frame buffer
bool Give(VIDEOCODEC_PICTURE& p) { given.assign(p.decodedDataSize, 0); p.decodedData = given.data(); return true; }

bool Set(bool on) { return pm::test::SeedSetting(ks::kRow_grainRemoval, on ? L"On" : L"Off"); }

// what the add-on writes into Kodi's log, from here on
struct Heard {
    std::shared_ptr<std::vector<std::string>> lines = std::make_shared<std::vector<std::string>>(); std::shared_ptr<std::mutex> lock = std::make_shared<std::mutex>();
    Heard() { kodi::LogTo() = [to = lines, lk = lock](ADDON_LOG, const std::string& s) { const std::lock_guard<std::mutex> l(*lk); to->push_back(s); }; }
    ~Heard() { kodi::LogTo() = {}; }
    int times(const std::string& what) const { const std::lock_guard<std::mutex> l(*lock); return int(std::count_if(lines->begin(), lines->end(), [&](const std::string& s) { return s.find(what) != s.npos; })); }
};
// what the app reads of this program: what runs, and what does not
std::string Recorded()
{
    for (const auto& x : pm::live::List()) if (const auto r = pm::live::Read(x.text); r && r->player == pm::live::Program()) { std::string s = r->off.empty() ? "" : "off: " + r->off; for (const auto& p : r->runs) s += p + "|"; for (const auto& l : r->lacks) s += pm::live::LackText(l) + "|"; return s; }
    return "nothing";
}

// the add-on with one film open, as Kodi has it: the plan at its open, then a decoder that takes its engine. x: the multiplier (1: nothing is added)
int ColourOf(int colour, int plane, int x, int y) { return 100 + (x / 8 + y / 8 + colour * 3 + plane) % 50; }
struct Film {
    static inline pmk::ScreenHdr screen; static inline int hdr = pm::wire::kUnset; static inline int64_t bitRate = 0; static inline int hz = 0; static inline AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;   // trc: the light the film says it holds. what is known of the screen, Kodi's own SDR to HDR, the film's bits a second, the screen's rate (0: this PC's): its HDR is never asked for
    int w, h, bits; InputSys in; CodecSys sys; kodi::addon::CInstanceVideoCodec kodi{ {} }; AVFormatContext* fmt = avformat_alloc_context(); AVFrame *frame = av_frame_alloc(), *sw = av_frame_alloc(); std::vector<Shown> out; int refused = 0;
    Film(int W, int H, int bits_, int x, const char* engine = "GPU", bool larger = false, double fps = kFps) : w(W), h(H), bits(bits_)   // x 0: Auto
    {
        kodi::addon::CInstanceVideoCodec::give = Give;
        AVStream* st = avformat_new_stream(fmt, nullptr); AVCodecParameters* p = st->codecpar;
        p->codec_type = AVMEDIA_TYPE_VIDEO; p->codec_id = AV_CODEC_ID_H264; p->format = bits > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P; p->width = w; p->height = h; p->color_range = AVCOL_RANGE_MPEG; p->bit_rate = bitRate;
        st->avg_frame_rate = { int(fps), 1 };
        in.settings.saved[ks::kKodi_kodiEngine.row] = engine[0] == 'G' ? Value(ks::kKodi_kodiEngine, "GPU") : Value(ks::kKodi_kodiEngine, "CPU");
        in.settings.saved[ks::kKodi_smoother.row] = x > 1 ? x : x ? Value(ks::kKodi_smoother, "Off") : Value(ks::kKodi_smoother, "Auto");
        in.colour.trc = trc; in.file.fmt = fmt; in.file.videoIndex = 0; in.plan.decode = true; in.plan.fps = fps; in.plan.bits = bits; if (larger) in.settings.saved[ks::kKodi_kodiUpscale.row] = Value(ks::kKodi_kodiUpscale, "NIS"); PlanScreen(&in, larger ? 2 * w : w, larger ? 2 * h : h);
        in.screen.ask = [] { return screen; }; in.screen.own = true; in.settings.saved[ks::kKodi_sdrToHdr.row] = hdr; if (hz) in.settings.saved[ks::kKodi_kodiDisplayHz.row] = hz;
        PlanPrepare(&in); sys.in = &in; sys.kodi = &kodi; if (in.plan.engine) EngineOpen(&sys);
    }
    // the test's own engine in the place of the one that runs. Where none runs (one that did not answer is away for every later film too) there is no place to take: that is said, and the row ends
    [[nodiscard]] bool Takes(std::unique_ptr<pmk::IEngine> e)
    {
        if (!Eng(&sys)) { CHECK(false, "no engine runs whose place the test's could take; the app hears '%s'", Recorded().c_str()); return false; }
        SwapEngine(&sys, std::move(e), sys.io.cfg); return true;
    }
    ~Film() { PicsClose(&sys); IoClose(&sys); in.file.fmt = nullptr; av_frame_free(&frame); av_frame_free(&sw); avformat_free_context(fmt); }
    size_t bytes() const { return bits > 8 ? 2 : 1; }
    // the truth set's strengths in the place of measured ones: the stage opened as the decoder opens it (frames.cpp GrainOn), which knows its output's size only from its first picture on
    void Pin(const gs::Scene& scene)
    {
        pm::grain::Wish wish = Eng(&sys)->Grain(); if (!wish.on) return;
        sys.frames.grainFor = { true, wish.back, wish.strength, w, h, bits, wish.back ? Eng(&sys) : nullptr, wish.back ? std::max(w, Eng(&sys)->OutWidth()) : 0, wish.back ? std::max(h, Eng(&sys)->OutHeight()) : 0 }; wish.levels.emplace(); gs::Scene::levels(scene.grain(), wish.levels->data()); wish.across = scene.taps().likes().across1; wish.down = scene.taps().likes().down1;
        pmvs::gpu::OpenGrainStage(sys.frames.grain, uint32_t(w), uint32_t(h), pm::grain::StorageOf(uint32_t(bits)), { w, h, pm::grain::ShownAs::Films() }, wish);
    }
    void Take()
    {
        for (Out o; QueueTake(&sys, o);) {
            VIDEOCODEC_PICTURE p; if (Emit(&sys, p, o) != VC_PICTURE) { ++refused; continue; }
            out.push_back(Of(p, o.slot.real)); }
    }
    static Shown Of(const VIDEOCODEC_PICTURE& p, bool real)
    {
            Shown s{ p.pts, real, {}, {}, 0 }; const int w = int(p.width), h = int(p.height);
            if (p.videoFormat == VIDEOCODEC_FORMAT_NV12) {   // Kodi 22's 8 bits: the colour's two in turn
                for (int i = 0; i < kPlanes; ++i) for (int y = 0; y < (i ? h / 2 : h); ++y) for (int x = 0; x < (i ? w / 2 : w); ++x) (i ? s.colour : s.luma).push_back((p.decodedData + p.planeOffsets[i ? 1 : 0] + size_t(y) * p.stride[i ? 1 : 0])[i ? 2 * x + i - 1 : x]);
            } else if (p.videoFormat == VIDEOCODEC_FORMAT_P010) {   // ... its 10 bits: the high ones
                for (int i = 0; i < kPlanes; ++i) for (int y = 0; y < (i ? h / 2 : h); ++y) for (int x = 0; x < (i ? w / 2 : w); ++x) {
                    const uint16_t v = uint16_t(reinterpret_cast<const uint16_t*>(p.decodedData + p.planeOffsets[i ? 1 : 0] + size_t(y) * p.stride[i ? 1 : 0])[i ? 2 * x + i - 1 : x] >> 6);
                    auto& to = i ? s.colour : s.luma; to.push_back(uint8_t(v)); to.push_back(uint8_t(v >> 8)); }
            } else for (int i = 0; i < kPlanes; ++i) { const size_t row = size_t(i ? w / 2 : w) * (p.videoFormat == VIDEOCODEC_FORMAT_YUV420P10 ? 2 : 1); auto& to = i ? s.colour : s.luma;
                for (int y = 0; y < (i ? h / 2 : h); ++y) { const uint8_t* from = p.decodedData + p.planeOffsets[i] + size_t(y) * p.stride[i]; to.insert(to.end(), from, from + row); } }
            s.hash = Hash(s.luma, s.colour); s.packed = p.videoFormat == VIDEOCODEC_FORMAT_P010; s.hdr = p.hdrType == VIDEOCODEC_HDR_TYPE_HDR10 && (s.packed || p.videoFormat == VIDEOCODEC_FORMAT_YUV420P10); return s;
    }
    // luma: rows as long as the picture is wide; the colour is its own in every picture
    void Next(const uint8_t* luma, int colour, int64_t pts)
    {
        av_frame_unref(frame); frame->format = bits > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P; frame->width = w; frame->height = h; av_frame_get_buffer(frame, 0);
        for (int y = 0; y < h; ++y) std::memcpy(frame->data[0] + ptrdiff_t(y) * frame->linesize[0], luma + size_t(y) * size_t(w) * bytes(), size_t(w) * bytes());
        for (int i = 1; i < 3; ++i) for (int y = 0; y < h / 2; ++y) { uint8_t* row = frame->data[i] + ptrdiff_t(y) * frame->linesize[i];
            for (int x = 0; x < w / 2; ++x) { const int v = ColourOf(colour, i, x, y); if (bits > 8) reinterpret_cast<uint16_t*>(row)[x] = uint16_t(v * 4); else row[x] = uint8_t(v); } }
        frame->pts = frame->best_effort_timestamp = pts; OnFrame(&sys, frame, sw); Take();
    }
    void End() { while (LastFrame(&sys)) Take(); Take(); }
};

std::vector<uint8_t> Clean(int drawn, int w, int h, bool other) { std::vector<uint8_t> v(size_t(w) * h); for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const double l = grain_film::Luma(drawn, x, y); v[size_t(y) * w + x] = uint8_t((other ? 250 - l : l) + 0.5); } return v; }

// one clean film with everything in it that breaks its run; each picture is told by its time. A seek drops the pictures that wait: one, and with removal two
constexpr int64_t kSought = 40 * kStep;
std::vector<Shown> Play(bool on, int x, int& refused, std::string& said, const char* engine = "GPU")
{
    constexpr int W = 640, H = 368; CHECK(Set(on), "store GrainRemoval"); Film f(W, H, 8, x, engine); if (!Eng(&f.sys) || Eng(&f.sys)->IsGpu() != (engine[0] == 'G')) { said = "no Vulkan engine"; return {}; }
    int64_t t = 0; const auto run = [&](int from, int n, bool other = false, int held = 1) { for (int i = 0; i < n; ++i, t += kStep) f.Next(Clean((from + i / held) % grain_film::kDrawn, W, H, other).data(), i / held, t); };
    run(0, 6);                                   // the start
    run(6, 4, true);                             // a cut
    Flush(&f.sys); t = kSought; run(20, 5);      // a seek
    t += 20 * kStep; run(3, 4);                  // a gap in the times, nobody sought
    PlanSpeed(&f.in, 0); Sleep(300); PlanSpeed(&f.in, 1000); run(7, 4);   // a pause
    run(12, 9, false, 3);                        // drawings held for three pictures
    f.End(); refused += f.refused; said = f.sys.frames.grain.front.line(); return std::move(f.out);
}
void SameFilm(const char* engine)
{
    for (const int x : { 1, 2, 4 }) {
        int refused = 0; std::string off, on; const auto a = Play(false, x, refused, off, engine); if (a.empty()) return Skipped(off);
        const auto b = Play(true, x, refused, on, engine);
        const auto sought = [](const std::vector<Shown>& v) { return std::find_if(v.begin(), v.end(), [](const Shown& s) { return s.pts >= kSought; }); }; const auto as = sought(a), bs = sought(b);
        const bool head = as - a.cbegin() == bs - b.cbegin() + x && std::equal(b.cbegin(), bs, a.cbegin()), tail = std::equal(as, a.cend(), bs, b.cend()); const int real = int(std::count_if(b.begin(), b.end(), [](const Shown& s) { return s.real; }));
        std::printf("  %s x%d: %zu pictures without removal, %zu with it (%s); up to the seek %s, behind it %s\n", engine, x, a.size(), b.size(), on.c_str(), head ? "the same" : "NOT the same", tail ? "the same" : "NOT the same");
        CHECK(off == "grain removal: off" && on.rfind(engine[0] == 'G' ? "grain removal: on, strength 0.50" : "grain removal: on, strength 0.50, on the processor", 0) == 0, "x%d: the setting reaches the decoder: '%s', '%s'", x, off.c_str(), on.c_str());
        CHECK(head && tail && !refused, "x%d: a clean film keeps its pictures, times and bytes: %zu and %zu pictures, %d refused", x, a.size(), b.size(), refused);
        CHECK(x > 1 || (real == 30 && b.size() == 30), "x1: %d of 32 pictures, the two before the seek dropped", real);
    }
}

// an engine that stands in one of its calls (a driver that hangs): the film goes on with all its pictures at their times, its own ones untouched; and what that call does once it comes back
// reaches nothing of the film's: not the picture Kodi holds, nor the decoder's planes, which are there until then
struct Standing : pmk::IEngine {
    struct Of { std::mutex lock; std::condition_variable on; bool holds = false, gone = false; int calls = 0, at = 0; std::weak_ptr<void> planes; bool there = false; };
    std::shared_ptr<Of> of; int w, h; bool have = false; explicit Standing(std::shared_ptr<Of> o, int W, int H) : of(std::move(o)), w(W), h(H) {}
    ~Standing() override { const std::lock_guard<std::mutex> lk(of->lock); of->gone = true; of->on.notify_all(); }
    bool Stand() { std::unique_lock<std::mutex> lk(of->lock); if (++of->calls != of->at) return false; of->holds = true; of->on.wait(lk, [&] { return !of->holds; }); of->there = !of->planes.expired(); return true; }
    pm::grain::ShownAs Shown() const override { return pm::grain::ShownAs::Films(); }
    std::string Describe() const override { return "one that stands"; } std::vector<std::string> Names() const override { return { "before it", pmk::kCpuName }; } bool IsGpu() const override { return false; } int OutWidth() const override { return w; } int OutHeight() const override { return h; }
    bool Push(const pm_yuv& s, bool follows, bool, std::string&) override { const bool late = Stand(); volatile uint8_t sum = 0; for (int y = 0; y < h; ++y) sum = uint8_t(sum + s.data[0][ptrdiff_t(y) * s.stride[0]]); have = follows && !late; return true; }
    bool HavePair() const override { return have; } bool PairIsCut() const override { return false; } bool Real(bool, const pm_yuv_out&, std::string&) override { return false; } void Forget() override { have = false; }
    bool Generate(float, const pm_yuv_out& o, std::string&) override { const uint8_t v = Stand() ? 255 : 77; for (int y = 0; y < h; ++y) std::memset(o.data[0] + ptrdiff_t(y) * o.stride[0], v, size_t(w)); return true; }
    pmk::EngineStats Stats() const override { return {}; } int DecideK(int, double, double, std::string&) override { return 2; }
};
void StandsInFilm(int at, const char* what)
{
    constexpr int W = 320, H = 180, kPictures = 8; CHECK(Set(false), "store GrainRemoval"); Film f(W, H, 8, 2, "CPU");
    static std::vector<std::vector<uint8_t>> buffers; buffers.clear(); buffers.reserve(256); kodi::addon::CInstanceVideoCodec::give = [](VIDEOCODEC_PICTURE& p) { buffers.emplace_back(p.decodedDataSize, uint8_t(0)); p.decodedData = buffers.back().data(); return true; };   // each its own: a late writer is seen
    const auto of = std::make_shared<Standing::Of>(); of->at = at;
    if (!f.Takes(std::make_unique<pmk::BoundedEngine>(std::make_unique<Standing>(of, W, H), EngineLeft(&f.in), 1000.0, 600.0))) return;
    const Heard heard; const std::string runs = Recorded(); f.sys.frames.warned = true;   // another warning of this film went before
    double longest = 0; for (int i = 0; i < kPictures; ++i) { const double from = pm::MonoMs(); f.Next(Clean(i, W, H, false).data(), i, i * kStep); if (!i) of->planes = f.sys.pics.lent; longest = std::max(longest, pm::MonoMs() - from); }
    { const std::string now = Recorded(); CHECK(runs.find("CPU engine") != runs.npos && now == "off: " + pm::live::Plain(pm::live::kLeft) && heard.times("the engine does not answer (") == 1, "%s: the app heard '%s' before it and '%s' then, the log says it %d times", what, runs.c_str(), now.c_str(), heard.times("the engine does not answer ("));
      EngineRuns(&f.in, Eng(&f.sys), W, H, W, H, 2); CHECK(Recorded() == now, "%s: a plan that tells what runs afterwards: the app hears '%s'", what, Recorded().c_str()); }
    f.End(); const size_t used = buffers.size(); const auto before = buffers; bool own = true, times = true; int real = 0;
    for (size_t i = 0; i < f.out.size(); ++i) { const Shown& s = f.out[i]; times = times && (!i || s.pts > f.out[i - 1].pts); if (s.real) own = own && s.pts == real * kStep && s.luma == Clean(int(s.pts / kStep), W, H, false), ++real; }
    const bool away = pm::EnginesAway::Is("portable-cpu") && pm::EnginesAway::Is("before it"); IoClose(&f.sys); PicsClose(&f.sys); f.sys.pics.lent = std::make_shared<Pics::Lent>();   // the film is over: only the standing call holds its planes
    { std::unique_lock<std::mutex> lk(of->lock); const bool held = of->holds && !of->planes.expired(); of->holds = false; of->on.notify_all(); of->on.wait_for(lk, std::chrono::seconds(20), [&] { return of->gone; });
      CHECK(held && of->gone && of->there, "%s: the planes stay with the standing call: %d, there when it came back %d, the engine gone then %d", what, held, of->there, of->gone); }
    for (int i = 0; i < 2000 && (pm::EnginesAway::Is("portable-cpu") || !of->planes.expired()); ++i) Sleep(5);
    size_t changed = 0; for (size_t i = 0; i < used; ++i) changed += buffers[i] != before[i];   // the one it was to fill: Kodi never got that
    CHECK(real == kPictures && own && times && !f.refused && f.out.size() > size_t(kPictures), "%s: %zu pictures, %d of the film's own as they came %d, at their times %d, refused %d", what, f.out.size(), real, own, times, f.refused);
    CHECK(away && !pm::EnginesAway::Is("portable-cpu") && of->planes.expired(), "%s: away while it stands %d, and back %d, its planes gone %d", what, away, !pm::EnginesAway::Is("portable-cpu"), of->planes.expired());
    CHECK(longest < 5000 && used == f.out.size() + (changed ? 1 : 0) && changed <= 1, "%s: held for %.0f ms at most; %zu buffers of Kodi's for %zu pictures, %zu written late", what, longest, used, f.out.size(), changed);
    kodi::addon::CInstanceVideoCodec::give = Give;
}

// the same where the decoder's pictures lie on the graphics device (Android): nobody has their planes, so the ordinary decoder brings the film's own from the next key picture on. What is
// shown meanwhile is the last whole picture, as nothing is handed out; a picture that is none of the film's never comes. The way is the add-on's own (decoder.cpp), the hardware a stand-in
constexpr int kGop = 8; int LightOf(int64_t pts) { return 40 + 6 * int(pts / kStep % 30); }
struct OnDevice final : Standing {
    int before = 0, now = 0; using Standing::Standing;
    bool PushExternal(const SlotFiller& fill, bool follows, bool, std::string& err) override { before = now; (void)Stand(); have = follows; return fill(&now, err) >= 0; }
    bool Real(bool current, const pm_yuv_out& o, std::string&) override { const uint8_t v = Stand() ? 255 : uint8_t(current ? now : before); for (int y = 0; y < h; ++y) std::memset(o.data[0] + ptrdiff_t(y) * o.stride[0], v, size_t(w)); return true; }
};
struct Hardware final : pmk::HwPictures {   // hands out its pictures by their light alone
    int w, h; std::deque<int64_t> in; int64_t at = -1; Hardware(int W, int H) : w(W), h(H) {}
    bool Send(const uint8_t*, int, int64_t pts) override { in.push_back(pts); return true; } void SendEnd() override {} void Release() override { at = -1; } void Flush() override { in.clear(); }
    bool Receive(int64_t& pts, bool& eof) override { eof = in.empty(); if (eof) return false; at = pts = in.front(); in.pop_front(); return true; }
    int Fill(void* engine, std::string&) override { *static_cast<int*>(engine) = LightOf(at); return 0; }
    int Width() const override { return w; } int Height() const override { return h; } int Bits() const override { return 8; }
};
// the film as packets: a key picture every kGop, each picture of one light
std::vector<std::vector<uint8_t>> Packets(int w, int h, int n, AVCodecParameters* par, bool keys = true)   // keys false: without the key pictures
{
    std::vector<std::vector<uint8_t>> all; const AVCodec* const c = avcodec_find_encoder(AV_CODEC_ID_MPEG2VIDEO); if (!c) return all;
    AVCodecContext* e = avcodec_alloc_context3(c); e->width = w; e->height = h; e->pix_fmt = AV_PIX_FMT_YUV420P; e->time_base = { 1, 25 }; e->framerate = { 25, 1 }; e->gop_size = kGop; e->max_b_frames = 0; e->bit_rate = 4000000; av_opt_set_int(e->priv_data, "sc_threshold", 1000000000, 0);   // no key picture of its own at a jump in light
    AVFrame* f = av_frame_alloc(); AVPacket* p = av_packet_alloc(); f->format = e->pix_fmt; f->width = w; f->height = h;
    if (avcodec_open2(e, c, nullptr) >= 0 && av_frame_get_buffer(f, 0) >= 0) for (int i = 0; i <= n; ++i) {
        if (i < n) { av_frame_make_writable(f); for (int k = 0; k < 3; ++k) for (int y = 0; y < (k ? h / 2 : h); ++y) std::memset(f->data[k] + ptrdiff_t(y) * f->linesize[k], k ? 128 : LightOf(i * kStep), size_t(k ? w / 2 : w)); f->pts = i; }
        avcodec_send_frame(e, i < n ? f : nullptr); while (avcodec_receive_packet(e, p) >= 0) { if (keys || !(p->flags & AV_PKT_FLAG_KEY)) { all.emplace_back(p->data, p->data + p->size); all.back().resize(size_t(p->size) + AV_INPUT_BUFFER_PADDING_SIZE); } av_packet_unref(p); } }
    avcodec_parameters_from_context(par, e); av_frame_free(&f); av_packet_free(&p); avcodec_free_context(&e); return all;
}
void StandsOnDevice(int at, const char* what, bool keys = true)   // keys: the film goes on to have key pictures; else it has none for a long time
{
    constexpr int W = 320, H = 176, kFew = 26, kMany = 1540, kOff = 4; const int kPictures = keys ? kFew : kMany; CHECK(Set(false), "store GrainRemoval"); Film f(W, H, 8, 2, "CPU");
    const auto packets = Packets(W, H, kFew, f.fmt->streams[0]->codecpar, keys); if (int(packets.size()) != (keys ? kFew : kFew - (kFew + kGop - 1) / kGop)) { std::printf("NOT EXERCISED: this FFmpeg writes no MPEG-2\n"); return; }
    static std::vector<std::vector<uint8_t>> buffers; buffers.clear(); buffers.reserve(256); kodi::addon::CInstanceVideoCodec::give = [](VIDEOCODEC_PICTURE& p) { buffers.emplace_back(p.decodedDataSize, uint8_t(0)); p.decodedData = buffers.back().data(); return true; };
    OptionsRead(&f.in);   // as at a film's open: else the first look finds them changed, and another engine opens in the place of the one that stands
    _putenv_s("PUSHMPC_NO_HWDEC", "1");   // the ordinary decoder in memory: opening one on this PC's card takes as long as the card is busy, and is no part of this
    const auto of = std::make_shared<Standing::Of>(); of->at = at; auto hw = std::make_shared<Hardware>(W, H); const std::weak_ptr<Hardware> decoder = hw; f.sys.dec.pictures = std::move(hw);
    if (!f.Takes(std::make_unique<pmk::BoundedEngine>(std::make_unique<OnDevice>(of, W, H), EngineLeft(&f.in), 1000.0, 600.0))) return;
    struct Got { int64_t pts; int light; }; std::vector<Got> got; double longest = 0; bool ended = false;
    const auto take = [&](bool drain) { for (;;) { VIDEOCODEC_PICTURE p{}; p.flags = drain ? VIDEOCODEC_PICTURE_FLAG_DRAIN : 0; const double from = pm::MonoMs(); const auto r = DecoderPicture(&f.sys, p); longest = std::max(longest, pm::MonoMs() - from); if (r != VC_PICTURE) { ended = r == VC_EOF; return; }
        const uint8_t* const y = p.decodedData + p.planeOffsets[0]; long sum = 0; for (int i = 0; i < H; ++i) for (int x = 0; x < W; ++x) sum += y[size_t(i) * p.stride[0] + size_t(x)]; got.push_back({ int64_t(p.pts), int(sum / (W * H)) }); } };
    for (int i = 0; i < kPictures; ++i) { DEMUX_PACKET p{}; std::vector<uint8_t> bytes = packets[size_t(i) % packets.size()]; p.pData = bytes.data(); p.iSize = int(bytes.size()) - AV_INPUT_BUFFER_PADDING_SIZE; p.pts = p.dts = double(i * kStep); while (!DecoderSend(&f.sys, p)) take(false); take(false); }
    while (!DecoderSend(&f.sys, {})) take(false);   // the film's end
    const bool held = [&] { const std::lock_guard<std::mutex> lk(of->lock); return of->holds; }(), with = !decoder.expired(); take(true); std::string why; (void)Eng(&f.sys)->Generate(0.5f, {}, why);   // it says how long it was waited for
    int wrong = 0, back = 0, own = 0; int64_t gap = 0; std::string which;
    for (size_t i = 0; i < got.size(); ++i) { const int64_t whole = got[i].pts / kStep * kStep; const bool real = got[i].pts == whole; back += i && got[i].pts <= got[i - 1].pts; if (i) gap = std::max(gap, got[i].pts - got[i - 1].pts); own += real;
        const bool ok = std::abs(got[i].light - LightOf(whole)) <= kOff || std::abs(got[i].light - LightOf(whole + kStep)) <= kOff || (!real && got[i].light == 77); if (!ok) { ++wrong; which += " " + std::to_string(got[i].light) + " at " + std::to_string(got[i].pts / 1000) + " ms;"; } }
    std::printf("  on the graphics device, %s: %zu pictures, %d of the film's own, the longest gap %.1f pictures, held for %.0f ms at most; %s\n", what, got.size(), own, double(gap) / kStep, longest, why.c_str());
    CHECK(held && ended && !wrong && !back, "on the graphics device, %s: the engine stands %d, the film ends %d, %d pictures are none of the film's:%s %d out of order", what, held, ended, wrong, which.c_str(), back);
    if (!keys) CHECK(!got.empty() && got.back().pts < at * kStep && !f.sys.dec.packets, "on the graphics device, %s: its last picture is at %.1f s, %d packets reached the decoder", what, got.empty() ? -1.0 : double(got.back().pts) / 1e6, f.sys.dec.packets);
    else CHECK(!got.empty() && got.back().pts == (kPictures - 1) * kStep && gap <= (kGop + 1) * kStep && gap > 2 * kStep && f.sys.dec.packets && (kPictures - f.sys.dec.packets) % kGop == 0, "on the graphics device, %s: its last picture is at %.1f s, the longest gap %.1f pictures (up to the next key picture: more than 2, %d at most), the ordinary decoder begins with picture %d", what, got.empty() ? -1.0 : double(got.back().pts) / 1e6, double(gap) / kStep, kGop + 1, kPictures - f.sys.dec.packets);
    DecoderCloseGpu(&f.sys); IoClose(&f.sys); { std::unique_lock<std::mutex> lk(of->lock); of->holds = false; of->on.notify_all(); of->on.wait_for(lk, std::chrono::seconds(20), [&] { return of->gone; }); }
    for (int i = 0; i < 2000 && (pm::EnginesAway::Is("portable-cpu") || !decoder.expired()); ++i) Sleep(5);
    CHECK(decoder.expired() && !pm::EnginesAway::Is("portable-cpu"), "on the graphics device, %s: the decoder goes with the call that had it (with it while it stood: %d)", what, with);
    DecoderClose(&f.sys); _putenv_s("PUSHMPC_NO_HWDEC", ""); kodi::addon::CInstanceVideoCodec::give = Give;
}

gs::Judge Truth(const gs::Scene& scene, int x, int threads, std::string& said, const char* engine = "GPU")
{
    Set(true); _putenv_s("PUSHMPC_DEDUP", "0");   // each picture for itself: the set's first shot stands still, and its pictures would count as one drawing
    const int bits = pm::grain::SampleBytes(scene.store()) == 2 ? 10 : 8; Film f(scene.width(), scene.height(), bits, x, engine); gs::Judge judge(scene, threads);
    if (!Eng(&f.sys) || Eng(&f.sys)->IsGpu() != (engine[0] == 'G')) { said = "no Vulkan engine"; return judge; }
    for (int i = 0; i < gs::Scene::pictures(); ++i) { if (!i) f.Pin(scene); f.Next(static_cast<const uint8_t*>(scene.drawn(i)), i, i * kStep); if (!i) CHECK(f.sys.frames.grain.later() == 1, "the stage stays as it was pinned: %s", f.sys.frames.grain.front.line().c_str()); }
    f.End(); int made = 0, late = 0; int64_t before = -1;
    for (const Shown& s : f.out) { late += s.pts <= before; before = s.pts; if (s.real) judge.take(int(s.pts / kStep), s.luma.data(), size_t(f.w) * f.bytes()); else ++made; }
    if (late || f.refused || made != (gs::Scene::pictures() - 1) * (x - 1)) said = std::to_string(late) + " out of order, " + std::to_string(f.refused) + " refused, " + std::to_string(made) + " made";
    return judge;
}
void TruthSet()
{
    for (const auto& [bits, x] : { std::tuple{ 8u, 2 }, std::tuple{ 10u, 1 } }) {   // the processor's engine at SD: the reference's own pictures
        const gs::Scene scene(720, 480, pm::grain::StorageOf(bits), 5); std::string said; const auto j = Truth(scene, x, 4, said, "CPU");
        std::printf("  through Kodi's decoder on the processor, x%d: %s", x, j.text().c_str()); CHECK(j.ok() && said.empty(), "the truth set on the processor, %u bit, x%d: %s", bits, x, said.c_str()); }
    for (const auto& [bits, grain, x, threads] : { std::tuple{ 10u, 5.0, 2, 4 }, std::tuple{ 8u, 5.0, 1, 4 }, std::tuple{ 10u, 0.0, 1, 0 }, std::tuple{ 8u, 0.0, 2, 0 } }) {
        const gs::Scene scene(768, 512, pm::grain::StorageOf(bits), grain); std::string said; const auto j = Truth(scene, x, threads, said); if (said == "no Vulkan engine") return;
        std::printf("  through Kodi's decoder, x%d: %s", x, j.text().c_str()); CHECK(j.ok() && said.empty(), "the truth set, %u bit, grain %g, x%d: %s", bits, grain, x, said.c_str()); }
}
// what goes back through the decoder: the truth set with it less the set without it, real and made pictures alike and each as the processor's rows lay it, however the picture leaves
void Back()
{
    _putenv_s("PUSHMPC_DEDUP", "0"); Set(true);
    for (const auto& [engine, bits, x, larger] : { std::tuple{ "CPU", 8u, 2, false }, std::tuple{ "GPU", 10u, 2, false }, std::tuple{ "GPU", 8u, 1, false }, std::tuple{ "GPU", 8u, 2, true } }) {
        const gs::Scene scene(larger ? 640 : 720, larger ? 368 : 480, pm::grain::StorageOf(bits), 5, { 0.5, 0.25 }); const auto& st = scene.store(); std::vector<Shown> out[2]; int w = 0, h = 0; std::string said;
        for (const bool back : { false, true }) {
            CHECK(pm::test::SeedSetting(ks::kRow_grainRestore, back ? L"On" : L"Off"), "store GrainRestore"); Film f(scene.width(), scene.height(), int(bits), x, engine, larger); if (!Eng(&f.sys) || Eng(&f.sys)->IsGpu() != (engine[0] == 'G')) { Skipped("no Vulkan engine"); return; }
            w = Eng(&f.sys)->OutWidth(); h = Eng(&f.sys)->OutHeight();
            for (int i = 0; i < gs::Scene::pictures(); ++i) { if (!i) f.Pin(scene); f.Next(static_cast<const uint8_t*>(scene.drawn(i)), i, i * kStep); }
            f.End(); said = f.sys.frames.grain.front.line(); out[back] = std::move(f.out); }
        pm::test::SeedSetting(ks::kRow_grainRestore, L"Off");
        pm::grain::Reference ref(pm::grain::MakePlan(uint32_t(scene.width()), uint32_t(scene.height()), st, true), st, 4); std::vector<pm::grain::Back> back; for (int i = 0; i < gs::Scene::pictures(); ++i) back.push_back(scene.back(ref, i));
        pm::grain::Layer rows(4); const size_t pitch = size_t(w) * pm::grain::SampleBytes(st); double spread[2] = {}; int n[2] = {}, whole = 0, other = 0, most = 0;
        for (size_t i = 0; i < out[1].size() && out[0].size() == out[1].size(); ++i) { const Shown &a = out[0][i], &b = out[1][i]; other += a.pts != b.pts || a.colour != b.colour || a.luma.size() != pitch * size_t(h); if (other) { std::printf("  picture %zu: at %lld and %lld, colour alike %d, %zu bytes of luma\n", i, (long long)a.pts, (long long)b.pts, a.colour == b.colour, a.luma.size()); break; }
            const int64_t past = a.pts % kStep; const int film = int(a.pts / kStep) + (past && past >= kStep - past); const grain_laid::Laid laid(b.luma.data(), a.luma.data(), w, h, st); if (gs::Scene::border(film)) { whole += !laid.none(); continue; }
            spread[a.real] += laid.spread(); ++n[a.real]; auto as = a.luma; rows.lay({ as.data(), pitch }, uint32_t(w), uint32_t(h), st, back[size_t(film)], film * kStep * 10); const grain_laid::Laid apart(b.luma.data(), as.data(), w, h, st); for (const float v : apart.codes) most = std::max(most, int(std::abs(v / st.toCode) + 0.5f)); }
        std::printf("  grain back through Kodi's decoder, %s, %u bit, x%d%s: laid %.2f over %d real, %.2f over %d made pictures, %d codes from the processor's rows; %s\n", engine, bits, x, larger ? ", made larger" : "", spread[1] / std::max(n[1], 1), n[1], spread[0] / std::max(n[0], 1), n[0], most, said.c_str());
        CHECK(out[0].size() == out[1].size() && !other && !whole && n[1] >= 10 && (x == 1 || (n[0] >= 10 && std::abs(spread[0] * n[1] / (spread[1] * n[0]) - 1) < 0.15)) && spread[1] / n[1] > 3 && most <= 1, "grain back, %s x%d: %zu and %zu pictures, %d of another kind, %d changed that came whole, laid %.2f and %.2f, %d codes off", engine, x, out[0].size(), out[1].size(), other, whole, spread[1] / std::max(n[1], 1), spread[0] / std::max(n[0], 1), most);
        CHECK(said.ends_with(", as much grain put back"), "%s", said.c_str());
    }
}
void StaysOnCard()   // the decoder's pictures go from the card to the screen (Android): grain removal cannot run, and says so; it runs again once they come through memory
{
    Set(true); Film f(640, 368, 8, 2); if (!Eng(&f.sys) || !Eng(&f.sys)->IsGpu()) return Skipped("no Vulkan engine");
    f.Next(Clean(0, f.w, f.h, false).data(), 0, 0); const bool runs = GrainOn(&f.sys); const auto as = [&](bool there) { f.in.plan.cfg.external = there; std::string why; f.in.plan.engine = pmk::OpenEngine(f.in.plan.cfg, EngineLeft(&f.in), why); EngineOpen(&f.sys); CHECK(Eng(&f.sys), "the engine opens: %s", why.c_str()); return Eng(&f.sys) && GrainOn(&f.sys); };
    const bool there = as(true); const std::string line = f.sys.frames.grain.front.line(), lack = pm::live::LackText(f.sys.frames.grain.front.lack()); const bool again = as(false); Set(false);
    CHECK(runs && !there && again && lack == "GrainRemoval onCard 0.0 0.0" && line.rfind("grain removal: off, the decoder's pictures stay on the graphics card", 0) == 0, "pictures that stay on the card: before %d, there %d, after %d; %s; %s", runs, there, again, lack.c_str(), line.c_str());
}
void Alone()   // only made larger: no motion is searched where no picture is made, and all of the film's pictures come
{
    Set(false); for (const int x : { 1, 2 }) {
        Film f(640, 368, 8, x, "GPU", true); if (!Eng(&f.sys) || !Eng(&f.sys)->IsGpu()) return Skipped("no Vulkan engine");
        for (int i = 0; i < 5; ++i) f.Next(Clean(i, f.w, f.h, false).data(), i, i * kStep); f.End(); const auto s = Eng(&f.sys)->Stats(); const int real = int(std::count_if(f.out.begin(), f.out.end(), [](const Shown& p) { return p.real; }));
        CHECK(Eng(&f.sys)->OutWidth() == 1280 && real == 5 && int(f.out.size()) == 4 * x + 1 && s.pushed == 5 && s.pairs == (x > 1 ? 4u : 0u), "made larger, x%d: %d wide, %d of the film's pictures, %zu in all, motion for %d pairs", x, Eng(&f.sys)->OutWidth(), real, f.out.size(), int(s.pairs)); }
}
void Areas()   // the stored corner reaches both engines: there a made picture is the real one before it, elsewhere the film without it; the edge between is the engines' own rows
{
    constexpr int W = 640, H = 368, kInW = 120, kInH = 48, kOutW = 136, kOutH = 64;   // 20 x 15 % are 128 x 55
    Set(false); const auto play = [](const char* engine, const wchar_t* corner, std::string& says) {
        CHECK(pm::test::SeedSetting(ks::kRow_areas, corner), "store Areas"); Film f(W, H, 8, 2, engine); if (!Eng(&f.sys) || Eng(&f.sys)->IsGpu() != (engine[0] == 'G')) { says = "no Vulkan engine"; return std::vector<Shown>{}; } says = Eng(&f.sys)->Describe();
        for (int i = 0; i < 4; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); f.End(); return std::move(f.out); };
    for (const char* engine : { "GPU", "CPU" }) {
        std::string with, without; const auto a = play(engine, L"Off", without), b = play(engine, L"TopLeft", with); int made = 0, wrong = 0, moved = 0;
        if (with == "no Vulkan engine") { Skipped(with); continue; }
        for (size_t i = 0; i < a.size() && a.size() == b.size(); ++i) { made += !b[i].real; if (b[i].real || !i) { wrong += !(a[i] == b[i]); continue; }
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const size_t k = size_t(y) * W + x; if (x < kInW && y < kInH) { wrong += b[i].luma[k] != b[i - 1].luma[k]; moved += a[i].luma[k] != b[i].luma[k]; } else if (x >= kOutW || y >= kOutH) wrong += b[i].luma[k] != a[i].luma[k]; } }
        CHECK(made == 3 && !wrong && moved && with.find("areas left alone: 1") != with.npos && without.find("areas") == without.npos, "areas on the %s engine: %d made, %d samples wrong, %d changed in the corner; %s", engine, made, wrong, moved, with.c_str());
    }
    pm::test::SeedSetting(ks::kRow_areas, L"Off");
}
void Speeds()   // the playing speed reaches the late rule: the same work is too long for a picture at one speed and not at another
{
    Set(false); constexpr double kRate = 10; const int64_t step = int64_t(1e6 / kRate);
    for (const auto& [speed, workMs, late] : { std::tuple{ 1500, 90, true }, std::tuple{ 500, 150, false }, std::tuple{ 1000, 70, false } }) {
        Film f(320, 192, 8, 0, "GPU", false, kRate); if (!Eng(&f.sys) || !Eng(&f.sys)->IsGpu()) return Skipped("no Vulkan engine");
        const int k = PaceK(&f.sys); PlanSpeed(&f.in, speed); std::string said; const double from = pm::MonoS(), a = 1 / (kRate * speed / 1000);
        for (int i = 0; i < 100 && PaceK(&f.sys) == k; ++i) {   // a player takes a picture when its turn comes; our work holds it up
            const double t = pm::MonoS(); f.Next(Clean(i % grain_film::kDrawn, f.w, f.h, false).data(), i, i * step);
            while (pm::MonoS() - t < workMs / 1000.0) Sleep(1); LateWork(&f.sys, t); while (pm::MonoS() - from < a * i) Sleep(1); }
        CHECK(k > 1 && (PaceK(&f.sys) < k) == late, "at %.1fx with %d ms of work for a picture of %.0f ms: x%d of x%d", speed / 1000.0, workMs, a * 1000, PaceK(&f.sys), k);
    }
}

// Between films (between_films.cpp; its service: kodi_status_test): what a film under Auto ran with, on a processor nobody has measured, is measured once, and the next one has its pictures.
// Whether others are at work is no matter of chance here: `works` says that Kodi itself is, and nobody else counts
extern "C" { int pushmpc_between_films_start(const char*, int, int); int pushmpc_between_films_done(); void pushmpc_between_films_stop(); const char* pushmpc_between_films_said(); }
void Between()
{
    namespace ms = pm::measure; namespace engine = pmvs::portable; constexpr const char* kState = "trials-kodi.json"; const std::string file = pm::SideFile("measure"); std::error_code gone;
    // the store with the product's own look, of which other programs' part is left out: on a full PC they take the whole processor
    ms::CostHome home = pm::CostHomeOf(ms::Side::Processor); home.beside = [real = home.beside] { return [look = real()] { const uint32_t is = look(); return uint32_t(ms::kWatched) | (pm::PlayerWorks() ? is & ms::kLoaded : 0u); }; };
    auto& costs = engine::Costs(); std::destroy_at(&costs); std::construct_at(&costs, std::move(home));
    const auto note = [&] { std::ifstream in(file, std::ios::binary); std::stringstream b; b << in.rdbuf(); return b.str(); };
    const auto of = [](int w, int h, int bits, int threads) { return "it\n14 0\n" + std::to_string(w) + " " + std::to_string(h) + " " + std::to_string(bits) + " " + std::to_string(threads) + " 1\nend\n"; };
    const auto start = [](const std::string& n, int works = 0) { return pushmpc_between_films_start(n.c_str(), 0, works); };
    const auto end = [] { int is; while ((is = pushmpc_between_films_done()) < 0) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return is; };   // the suite's own limit ends one that hangs
    const auto said = [] { return std::string(pushmpc_between_films_said()); };
    const auto state = [&](const char* version = engine::kProgram) { return pm::cost_file::Trials(version, kState); };
    const auto anew = [&](int sittings = 0, const char* version = engine::kProgram) { std::filesystem::remove(std::filesystem::path(pm::cost_file::Folder()) / kState, gone); if (sittings) pm::cost_file::ChangeTrials(version, [&](ms::TrialState& s) { s.sittings = sittings; }, kState); };
    const auto lacks = [](int w, int h, int bits, int threads = 0) { return engine::PlanCosts(w, h, bits, threads, 1, false)().pairMs >= pm::PortableCosts::kNeverFits; };
    const auto film = [&](int x, bool same = false) { if (!same) std::filesystem::remove(file, gone); Film f(320, 180, 8, x, "CPU"); return PaceK(&f.sys); };   // same: Kodi goes on; else it was started anew, and took the note with it
    const auto cpuMs = [] { FILETIME a, b, k, u; GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u); return ((uint64_t(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (uint64_t(u.dwHighDateTime) << 32 | u.dwLowDateTime)) / 1e4; };   // of all its threads
    if (pm::platform::OnBattery()) { CHECK(start(of(320, 180, 8, 0)) == -1, "it runs on the battery"); return Skipped("this PC runs on its battery"); }

    film(2); CHECK(note().empty(), "a film with a count of its own asks for nothing"); const int first = film(0);
    CHECK(first == 1 && lacks(320, 180, 8) && note().find("\n14 0\n320 180 8 ") != std::string::npos && note().find("kodi_film_test") != std::string::npos, "a film on a processor nobody measured: x%d, its note '%s'", first, note().c_str());
    { const pm::cost_file::OneRun other; CHECK(start(note()) == 1 && end() == 0 && !state().sittings && !state().whole && said() == "this PC is being measured already", "beside another run: '%s'", said().c_str()); }

    // Told to end inside its first size: with one thread that takes a second or more, and the library says when it is at it. No figure is left, and what is not measured is not said to be
    struct Cut { const char* what; int threads, after; bool film; }; const int all = engine::ThreadsOf(0) + 1; double took[3], used[3]; int n = 0;   // all: a count of its own, so what it may leave is no other row's
    for (const Cut& c : { Cut{ "one thread", 1, 0, false }, Cut{ "a film's open says it", 1, 0, true }, Cut{ "every thread at work", all, 60, false } }) {
        anew(n); CHECK(start(of(1920, 1080, 10, c.threads)) == 1 && start(of(1920, 1080, 10, c.threads)) == -1, "%s: one at a time", c.what); bool inside = false;
        while (!inside && pushmpc_between_films_done() < 0) { inside = said().find("10bit 1920x1080") != std::string::npos; std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        CHECK(inside && state().sittings == n + 2, "%s: while it works an end nobody sees weighs two: %d", c.what, state().sittings); std::this_thread::sleep_for(std::chrono::milliseconds(c.after)); const double from = pm::MonoMs(), cpu = cpuMs();
        if (c.film) film(2); else pushmpc_between_films_stop();
        const int is = end(); took[n] = pm::MonoMs() - from; used[n] = cpuMs() - cpu;
        if (c.threads == 1) CHECK(is == 0 && lacks(1920, 1080, 10, c.threads) && said().find("told to end") != std::string::npos && said().find("ms a pair") == std::string::npos, "%s: told to end inside its first size: %d, a figure %d, '%s'", c.what, is, int(!lacks(1920, 1080, 10, c.threads)), said().c_str());
        CHECK(!pm::InTrial() && !state().whole && state().sittings == ++n, "%s: %d sittings", c.what, state().sittings); }
    std::printf("between films: from the word to the end %.0f ms (1 thread), %.0f (1 thread, a film's open with it), %.0f (%d threads); the processor worked on for %.0f, %.0f and %.0f ms of all threads together\n", took[0], took[1], took[2], all, used[0], used[1], used[2]);

    // three that came to no end, or two whose end nobody saw: over, and no film asks again; another version of the engine begins anew
    CHECK(start(of(1920, 1080, 10, 0)) == 0, "three cut ones"); film(0); CHECK(note().empty(), "given up: no film asks again");
    anew(2); CHECK(start(of(1920, 1080, 10, 1)) == 1, "one end nobody saw: once more"); pushmpc_between_films_stop(); end(); CHECK(start(of(1920, 1080, 10, 1)) == 0, "... and no third time");
    anew(3, "another version"); film(0); CHECK(!note().empty(), "another version of the engine begins anew");

    {   // an uninstall of our app wants the one run of this PC over, and says so from a process of its own (here: another thread): heard inside a size, as Kodi's own word is
        anew(); CHECK(start(of(1920, 1080, 10, 1)) == 1, "a sitting before an uninstall"); while (pushmpc_between_films_done() < 0 && said().find("10bit 1920x1080") == std::string::npos) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::atomic<int> asks{ 0 }; std::thread other([&] { const pm::cost_file::EndRun over; asks = over.held() ? 1 : -1; while (asks == 1) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }); while (!asks) std::this_thread::yield();
        const bool held = asks == 1; const int is = end(); asks = 2; other.join();
        CHECK(held && is == 0 && lacks(1920, 1080, 10, 1) && said().find("told to end") != std::string::npos && said().find("ms a pair") == std::string::npos && pm::cost_file::OneRun().held(), "an uninstall asks for the end: %d, '%s'", is, said().c_str());
    }

    // cut behind the film's own size, then Kodi is started anew: the film has its pictures, and asks for the rest all the same
    anew(1); CHECK(engine::Measure(320, 180, 8, 0, 1).has_value() && !lacks(320, 180, 8), "the film's own size alone"); const int own = film(0); CHECK(!note().empty() && lacks(1920, 1080, 10), "Kodi started anew: no film asks for the sizes that are missing");
    // Kodi itself at work beside it: its figures are in doubt and it is not the last one; the next one takes them anew
    anew(); CHECK(start(note(), 1) == 1 && end() == 0 && !state().whole && state().beside && state().sittings == 1 && !lacks(1920, 1080, 10) && said().find("in doubt: other programs used it") != std::string::npos, "beside Kodi's own work: '%s'", said().c_str());
    film(0); CHECK(!note().empty(), "figures in doubt: a film asks again");
    CHECK(start(note()) == 1 && end() == 1 && state().whole && !state().beside && said().find("ms a pair") != std::string::npos && said().find("other programs") == std::string::npos && !pm::PlayerWorks(), "alone: '%s'", said().c_str()); std::printf("between films: %s\n", said().c_str());
    // whole: this size and the common ones, so the largest films have an estimate too. Once
    for (const auto& [w, h, bits] : { std::tuple{ 320, 180, 8 }, std::tuple{ 1920, 1080, 8 }, std::tuple{ 3840, 2160, 10 }, std::tuple{ 3840, 1600, 10 }, std::tuple{ 1280, 720, 8 } }) CHECK(!lacks(w, h, bits), "%dx%d in %d bits has no figure", w, h, bits);
    CHECK(start(note()) == 0, "once a version"); const int next = film(0); CHECK(own > 1 && next > 1 && note().empty(), "the next films: x%d, x%d, '%s'", own, next, note().c_str());
    // a larger film first: its own plan finds a figure, though a smaller size was measured. Another count of threads is another processor to the store
    for (const auto& [w, h, threads] : { std::tuple{ 3840, 2160, 5 }, std::tuple{ 3841, 1601, 6 }, std::tuple{ 4096, 2160, 7 } }) { anew(); CHECK(lacks(w, h, 8, threads) && start(of(w, h, 8, threads)) == 1 && end() == 1 && !lacks(w, h, 8, threads), "a film of %dx%d: '%s'", w, h, said().c_str()); }
    // ... what the engine does not take (7 bits) is no measured film, though every common size is, and it is given up after three
    anew(); int runs = 0; while (runs < 9 && start(of(320, 180, 7, 3)) == 1) { ++runs; CHECK(end() == 0 && !state().whole, "7 bits were measured"); } CHECK(runs == 3, "a film the engine does not take: %d sittings", runs);
    // the app's runner has been here: it measures this PC
    // that needs both: the runner's file may outlive the app, and an app that never measured has nothing to say
    const std::filesystem::path trials = std::filesystem::path(pm::cost_file::Folder()) / pm::cost_file::kTrials, app = pm::InstalledApp();
    CHECK(!app.empty() && !std::filesystem::exists(app), "an app in this test's own world: %s", app.string().c_str());
    for (const auto& [ran, there] : { std::pair{ true, false }, std::pair{ false, true }, std::pair{ true, true } }) {
        anew(); std::filesystem::remove(trials, gone); std::filesystem::remove(app, gone); if (ran) pm::cost_file::ChangeTrials("a PC", [](ms::TrialState& s) { s.whole = true; }); if (there) { std::filesystem::create_directories(app.parent_path(), gone); std::ofstream(app) << "app"; }
        film(0); const bool measures = ran && there, says = note() == "app\n"; int is = 0; if (!measures) { is = start(of(320, 180, 8, 0)); pushmpc_between_films_stop(); end(); } else is = start(of(320, 180, 8, 0));
        CHECK(says == measures && is == !measures, "its runner was here %d, the app is there %d: the note '%s', it runs %d", int(ran), int(there), note().c_str(), is); }
    std::filesystem::remove(trials, gone); std::filesystem::remove(app, gone);
    // three films that asked in vain: from then on Kodi's own work is waited for no longer. "Measure again" begins anew here too
    anew(); std::string asks; for (int i = 0; i < 3; ++i) { film(0); asks += note().find("\n14 1\n") != std::string::npos ? '1' : note().find("\n14 0\n") != std::string::npos ? '0' : '?'; } CHECK(asks == "001" && state().asked == 3, "three films in vain: %s, %d", asks.c_str(), state().asked);
    pm::cost_file::Again(); CHECK(!state().asked && !state().whole, "measured again"); std::filesystem::remove(trials, gone);
    for (const char* none : { "", "app\n", "it\n14 0\n1920 1080\nend\n", "it\n14 0\n1920 1080 8 0 1\n" }) CHECK(pushmpc_between_films_start(none, 0, 0) == 0, "half a note");
    // Android's number of who is in front
    { const std::string f = file + ".adj"; std::ofstream(f) << "700\n"; CHECK(!pm::platform::InFrontBy(f), "behind another program"); std::ofstream(f) << "0\n"; CHECK(pm::platform::InFrontBy(f), "in front"); std::filesystem::remove(f); CHECK(pm::platform::InFrontBy(f), "nobody says"); }
    pm::cost_file::Again(); anew(); std::filesystem::remove(file, gone);
}
}  // namespace

// an ordinary film handed out as HDR10: what Kodi was told decides, whatever the engine does. The engine is a stand-in for NVIDIA's (engines/nvidia-linux makes HDR10 there): its pictures are known by their code
struct MakesHdr final : pmk::IEngine {
    bool sees = false; bool Sees() const override { return sees; }   // it says that it lays Colour vision assist itself
    enum Lays { None, Planar, Packed };   // whether it says how its own pictures lie, as the Vulkan engine does: Kodi's then lie so too
    static constexpr uint16_t kReal = 500, kMade = 600, kColour = 512; int w, h, fails, larger; Lays lays; int bits; int calls = 0; bool have = false; MakesHdr(int W, int H, int failsAt, int larger_ = 1, Lays l = None, int plain = 0) : w(W), h(H), fails(failsAt), larger(larger_), lays(l), bits(plain) {}   // failsAt -1: every time; plain: it leaves the film as it is, in so many bits
    pm::grain::ShownAs Shown() const override { return bits ? pm::grain::ShownAs::Films() : pm::grain::ShownAs::Hdr(0); }
    std::string Describe() const override { return "one that makes HDR10"; } std::vector<std::string> Names() const override { return { pmk::kNvidiaName }; } bool IsGpu() const override { return true; } int OutWidth() const override { return w * larger; } int OutHeight() const override { return h * larger; }
    pmk::Hdr10 Hdr() const override { return bits ? pmk::Hdr10{} : pmk::Hdr10{ 1000, 500 }; } bool Push(const pm_yuv&, bool follows, bool, std::string&) override { have = follows; return true; } bool HavePair() const override { return have; } bool PairIsCut() const override { return false; } void Forget() override { have = false; }
    bool Layout(pmk::OutLayout& l) const override   // rows longer than the picture, and room below it
    {
        if (lays == None) return false;
        const uint64_t rows = uint64_t(OutHeight()) + 8; l.pitchY = OutWidth() * (bits == 8 ? 1 : 2) + 64; l.pitchC = lays == Packed ? l.pitchY : l.pitchY / 2;
        l.offU = rows * l.pitchY; l.offV = lays == Packed ? 0 : l.offU + rows / 2 * l.pitchC; l.size = l.offU + rows / 2 * l.pitchY; return true;
    }
    bool Fill(const pm_yuv_out& o, uint16_t v)
    {
        if (++calls == fails || fails < 0) return false; const bool packed = lays == Packed;
        for (int i = 0; i < (packed ? 2 : 3); ++i) for (int y = 0; y < (i ? h / 2 : h); ++y) std::fill_n(reinterpret_cast<uint16_t*>(o.data[i] + ptrdiff_t(y) * o.stride[i]), i && !packed ? w / 2 : w, uint16_t((i ? kColour : v) << (packed ? 6 : 0)));
        return true;
    }
    bool Generate(float, const pm_yuv_out& o, std::string&) override { return Fill(o, kMade); } bool Real(bool, const pm_yuv_out& o, std::string&) override { return Fill(o, kReal); }
    pmk::EngineStats Stats() const override { return {}; } int FixedK() const override { return 2; } int DecideK(int, double, double, std::string&) override { return 2; }
};
uint16_t CodeIn(const std::vector<uint8_t>& v, size_t i) { return uint16_t(v[2 * i] | v[2 * i + 1] << 8); }
uint16_t CodeAt(const Shown& s, size_t i) { return CodeIn(s.luma, i); }
std::vector<uint8_t> Deep(const std::vector<uint8_t>& v, int bits) { if (bits == 8) return v; std::vector<uint8_t> t; for (const uint8_t c : v) { t.push_back(uint8_t(c * 4)); t.push_back(uint8_t(c * 4 >> 8)); } return t; }
// a picture of the test's film with its two colours, as Film::Next hands it in
struct Drawn {
    std::vector<uint8_t> luma, uv[2]; const uint8_t* at[3]; ptrdiff_t rows[3];
    Drawn(const std::vector<uint8_t>& l, int colour, int w, int h, int bits) : luma(l)
    {
        const int b = bits > 8 ? 2 : 1; for (int i = 0; i < 2; ++i) for (int y = 0; y < h / 2; ++y) for (int x = 0; x < w / 2; ++x) { const int v = ColourOf(colour, i + 1, x, y) * (b > 1 ? 4 : 1); uv[i].push_back(uint8_t(v)); if (b > 1) uv[i].push_back(uint8_t(v >> 8)); }
        at[0] = luma.data(); at[1] = uv[0].data(); at[2] = uv[1].data(); rows[0] = w * b; rows[1] = rows[2] = w / 2 * b;
    }
    Drawn(const Drawn&) = delete;
};
// ... with that curve, by the processor's form of it: its luma's codes, then its two colours'
std::vector<uint16_t> Curved(const pm::hdr::SdrToHdr10& curve, const std::vector<uint8_t>& luma, int colour, int w, int h, int bits)
{
    const Drawn from(luma, colour, w, h, bits); const size_t all = size_t(w) * h; std::vector<uint16_t> to(all * 3 / 2); const uint8_t* sp[3] = { from.at[0], from.at[1], from.at[2] }; const ptrdiff_t ss[3] = { from.rows[0], from.rows[1], from.rows[2] }, ds[3] = { w * 2, w, w };
    uint8_t* dp[3] = { reinterpret_cast<uint8_t*>(to.data()), reinterpret_cast<uint8_t*>(to.data() + all), reinterpret_cast<uint8_t*>(to.data() + all * 5 / 4) }; curve(sp, ss, w, h, dp, ds); return to;
}
// how far a picture is from those codes at most
int Apart(const Shown& s, const std::vector<uint16_t>& of)
{
    const size_t all = s.luma.size() / 2; if (of.size() != all * 3 / 2 || s.colour.size() != all) return 9999;
    int most = 0; for (size_t i = 0; i < of.size(); ++i) most = std::max(most, std::abs(int(of[i]) - int(i < all ? CodeAt(s, i) : CodeIn(s.colour, i - all)))); return most;
}
// a picture made twice as large, against the one of w x h it was made from: how many of its quarters have another light
template <class At, class Of> int QuartersOff(At&& at, Of&& of, int w, int h)
{
    int off = 0;
    for (int q = 0; q < 4; ++q) {
        double large = 0, less = 0; const int down = q / 2, right = q % 2;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) large += at(size_t(down * h + y) * 2 * w + size_t(right * w + x));
        for (int y = 0; y < h / 2; ++y) for (int x = 0; x < w / 2; ++x) less += of(size_t(down * h / 2 + y) * w + size_t(right * w / 2 + x));
        off += std::abs(large / (double(w) * h) - less / (double(w) * h / 4)) > 1.5;
    }
    return off;
}
bool AllOf(const Shown& s, uint16_t v) { for (size_t i = 0; i < s.luma.size() / 2; ++i) if (CodeAt(s, i) != v) return false; return true; }
[[nodiscard]] bool TellHdr(Film& f, int failsAt, int x = 2, int larger = 1, MakesHdr::Lays lays = MakesHdr::None)
{
    f.sys.io.cfg.semiPlanar = lays == MakesHdr::Packed;
    ShowHdr10(&f.in, pm::HandedOut(1, 1, true), 1000, 500); if (!f.Takes(std::make_unique<MakesHdr>(f.w, f.h, failsAt, larger, lays))) return false;
    PaceSet(&f.sys, x); HdrPlays(&f.sys); return true;
}
void HdrOut()
{
    constexpr int W = 320, H = 180; CHECK(Set(false), "store GrainRemoval");
    for (const auto& [bits, packs, lays] : { std::tuple{ 8, true, MakesHdr::None }, std::tuple{ 10, true, MakesHdr::None }, std::tuple{ 8, false, MakesHdr::None }, std::tuple{ 10, false, MakesHdr::None },
                                             std::tuple{ 8, true, MakesHdr::Packed }, std::tuple{ 10, true, MakesHdr::Packed }, std::tuple{ 8, false, MakesHdr::Planar } }) {   // packs: P010, as Kodi on Windows takes it; else planar, as everywhere else
        Film f(W, H, bits, 2, "CPU"); f.in.bufs.packs10 = packs;
        const auto picture = [&](int i) { return Deep(Clean(i, W, H, false), bits); };
        if (!TellHdr(f, 6, 2, 1, lays)) return;
        for (int i = 0; i < 6; ++i) f.Next(picture(i).data(), i, i * kStep);   // the sixth picture asked of it does not come: a real or a made one, the film's own stands in
        size_t engine = 0, stood = 0, wrong = 0; for (const Shown& s : f.out) { const bool e = AllOf(s, s.real ? MakesHdr::kReal : MakesHdr::kMade); engine += e; stood += !e; wrong += !s.hdr || s.packed != packs || s.luma.size() != size_t(W) * H * 2 || s.colour.size() != size_t(W) * H; }
        CHECK(engine >= 8 && stood == 1 && !wrong && !f.refused, "%d bit, layout %d: %zu pictures of the engine's, %zu that stood in, %zu not HDR10", bits, int(lays), engine, stood, wrong);
        // the one that stood in is that picture with the curve
        const pm::hdr::SdrToHdr10 curve(pm::hdr::SdrCurveFor(1000 / 203.0f, 1000, 0, false), { f.sys.io.cfg.matrix, 1 }, false, bits, 1);
        const auto curved = [&](const Shown& s) { const int n = int(s.pts / kStep); return Curved(curve, picture(n), n, W, H, bits); };
        const auto apart = [&](const Shown& s) { return Apart(s, curved(s)); };
        for (const Shown& s : f.out) if (!AllOf(s, s.real ? MakesHdr::kReal : MakesHdr::kMade)) { const int most = apart(s); CHECK(!most, "%d bit, layout %d: the picture that stood in is off by %d codes", bits, int(lays), most); }
        // another engine in its place makes none: the pictures stay HDR10, and Kodi is to hear once that this ends
        f.out.clear(); const auto of = std::make_shared<Standing::Of>(); if (!f.Takes(std::make_unique<Standing>(of, W, H))) return; CHECK(!HdrToTell(&f.in), "nothing to tell before a picture went out");
        for (int i = 6; i < 10; ++i) f.Next(picture(i).data(), i, i * kStep);
        size_t plain = 0; for (const Shown& s : f.out) plain += !s.hdr || AllOf(s, 77 * 4) || apart(s); CHECK(f.out.size() >= 6 && !plain && !ToldHdr10(&f.in) && HdrToTell(&f.in) && !HdrToTell(&f.in), "%d bit: %zu of %zu pictures were not HDR10 of their own picture before Kodi heard", bits, plain, f.out.size());
        CHECK(HdrToldNew(&f.in), "Kodi's second decoder is not needed"); f.out.clear(); HdrRecoloured(&f.sys); CHECK(HdrTurned(&f.sys) && !Hands10(&f.sys), "the running one goes on");
        for (int i = 10; i < 13; ++i) f.Next(picture(i).data(), i, i * kStep);
        size_t own = 0, real = 0, hdr = 0; for (const Shown& s : f.out) { real += s.real; own += s.real && s.luma == picture(int(s.pts / kStep)); hdr += s.hdr; } CHECK(real >= 2 && own == real && !hdr, "%d bit, after it heard: %zu of %zu real pictures as they came, %zu HDR10", bits, own, real, hdr);
        HdrOver(&f.sys);
        // an engine that gives none, one that enlarges too: each is its own picture with the curve, behind a seek as well, where it lies in the same planes as the last one shown; and one made between two is the one before it
        for (const int larger : { 1, 2 }) { Film g(W, H, bits, 2, "CPU"); g.in.bufs.packs10 = packs; if (!TellHdr(g, -1, 2, larger, lays)) return; for (int i = 0; i < 4; ++i) g.Next(picture(i).data(), i, i * kStep); Flush(&g.sys); for (int i = 9; i < 13; ++i) g.Next(picture(i).data(), i, i * kStep); size_t off = 0;
          for (size_t i = 0; i < g.out.size(); ++i) { const Shown& s = g.out[i]; if (!s.hdr || s.packed != packs || s.luma.size() != size_t(W) * H * 2 * larger * larger || (!s.real && (!i || s.luma != g.out[i - 1].luma))) { ++off; continue; } if (larger == 1) { off += apart(s) != 0; continue; } const auto y = curved(s);
              off += QuartersOff([&](size_t k) { return CodeAt(s, k); }, [&](size_t k) { return y[k]; }, W, H); }
          CHECK(g.out.size() == 12 && !off, "%d bit, layout %d, all on the processor, x%d as large: %zu faults in %zu pictures", bits, int(lays), larger, off, g.out.size()); HdrOver(&g.sys); }
    }
    // the same in a film left as it is: an engine that hands out no picture, whose own would lie packed: NV12 or P010, as large and twice
    for (const auto& [bits, larger] : { std::pair{ 8, 1 }, std::pair{ 10, 1 }, std::pair{ 8, 2 }, std::pair{ 10, 2 } }) {
        Film f(W, H, bits, 2, "CPU"); f.sys.io.cfg.semiPlanar = true; if (!f.Takes(std::make_unique<MakesHdr>(W, H, -1, larger, MakesHdr::Packed, bits))) return;
        const auto code = [deep = bits > 8](const std::vector<uint8_t>& v, size_t k) { return deep ? int(CodeIn(v, k)) : int(v[k]); }; const size_t colours = size_t(W) * H / 4; size_t off = 0;
        for (int i = 0; i < 4; ++i) f.Next(Deep(Clean(i, W, H, false), bits).data(), i, i * kStep);
        for (const Shown& s : f.out) {
            const int n = int(s.pts / kStep); const auto of = Deep(Clean(n, W, H, false), bits);
            if (s.hdr || s.packed != (bits > 8) || s.luma.size() != of.size() * larger * larger || s.colour.size() * 2 != s.luma.size()) { ++off; continue; }
            if (larger == 2) { off += QuartersOff([&](size_t k) { return code(s.luma, k); }, [&](size_t k) { return code(of, k); }, W, H); continue; }
            off += s.luma != of; for (size_t k = 0; k < 2 * colours; ++k) off += code(s.colour, k) != ColourOf(n, k < colours ? 1 : 2, int(k % colours % (W / 2)), int(k % colours / (W / 2))) * (bits > 8 ? 4 : 1);
        }
        CHECK(f.out.size() == 6 && !off, "%d bit as it is, x%d as large: %zu faults in %zu pictures that stood in", bits, larger, off, f.out.size());
    }
    // told ordinary pictures while the engine still makes HDR10 (Kodi heard, the engine has not followed): the film's own, never the engine's
    { Film f(W, H, 8, 2, "CPU"); if (!TellHdr(f, 0)) return; for (int i = 0; i < 3; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); f.out.clear(); HdrLeave(&f.in, "a test"); HdrRecoloured(&f.sys); for (int i = 3; i < 6; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep);
      size_t bad = 0; for (const Shown& s : f.out) { const int i = int(s.pts / kStep); bad += s.hdr || (s.luma != Clean(i, W, H, false) && (s.real || s.luma != Clean(i + 1, W, H, false))); } CHECK(f.out.size() >= 4 && !bad, "%zu of %zu pictures of the engine's HDR10 were told as ordinary", bad, f.out.size()); HdrOver(&f.sys); }
    // x1 at the film's own size: the real pictures come through the engine as well
    { Film f(W, H, 8, 1, "CPU"); if (!TellHdr(f, 0, 1)) return; for (int i = 0; i < 4; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); size_t e = 0; for (const Shown& s : f.out) e += s.hdr && AllOf(s, MakesHdr::kReal); CHECK(e >= 3 && e == f.out.size(), "x1: %zu of %zu pictures from the engine", e, f.out.size()); HdrOver(&f.sys); }
}
#include "kodi_film_seen.h"   // Seen: Colour vision assist
// the Vulkan engine shows an ordinary film in HDR: every picture that Kodi gets, the film's own too, by the user's own settings, however it leaves; what goes first where the film has no time for
// it, and what is said of it
struct HdrFilm : Film {
    HdrFilm(int W, int H, int bits, int x, int own, bool pairs = true, double fps = kFps) : Film(W, H, bits, x, (hdr = own, screen = { .says = 1, .peak = 800, .why = "a test's" }, "GPU"), false, fps)   // pairs: P010, as Kodi on Windows takes it; else planar
    {
        hdr = pm::wire::kUnset; screen = {};
        if (!pairs && Vulkan()) { std::string why; in.bufs.packs10 = in.plan.cfg.semiPlanar = false; in.plan.engine = pmk::OpenEngine(in.plan.cfg, EngineLeft(&in), why); EngineOpen(&sys); }
        HdrPlays(&sys);
    }
    ~HdrFilm() { HdrOver(&sys); }
    bool Vulkan() const { return Eng(&sys) && Eng(&sys)->IsGpu(); }
    // the film's n-th picture as the Vulkan engine by itself shows it with the curve that Kodi was told of: how near that is to the curve is the engine's own proof (vs_gpu_out_test), here not a byte may differ
    std::unique_ptr<pmvs::gpu::Engine> alone;
    bool Same(const Shown& s, int n)
    {
        if (!in.screen.curve) return false;
        std::string why; pmvs::gpu::Config c; c.width = w; c.height = h; c.bits = bits; c.semiPlanarOut = c.msbOut = sys.io.cfg.semiPlanar; c.hdr.emplace(*in.screen.curve, pm::YuvColour{ sys.io.cfg.matrix, pm::YuvColour::kLimited }, sys.io.cfg.wide);
        pmvs::gpu::DeviceRequest on; const pmk::VkPick pick = pmk::VkOf(); on.allowCpu = pick.allowCpu; on.device = pick.device; if (!alone) { alone = std::make_unique<pmvs::gpu::Engine>(); if (!alone->Configure(c, on, why)) return false; }
        const Drawn from(Deep(Clean(n % 20, w, h, false), bits), n, w, h, bits); pmvs::portable::YuvView v; v.width = w; v.height = h; v.bits = bits; for (int i = 0; i < 3; ++i) { v.data[i] = from.at[i]; v.stride[i] = from.rows[i]; }
        const pmvs::gpu::OutputLayout l = alone->Layout(); std::vector<uint8_t> raw(size_t(l.stride)); int made = -1; uint64_t ticket = 0; const int slot = alone->Upload(v, why); if (slot < 0 || !alone->Real(slot, made, ticket, why) || !alone->Wait(ticket, why)) return false;
        VIDEOCODEC_PICTURE p; p.pts = s.pts; p.width = uint32_t(w); p.height = uint32_t(h); p.hdrType = VIDEOCODEC_HDR_TYPE_HDR10; p.videoFormat = c.msbOut ? VIDEOCODEC_FORMAT_P010 : VIDEOCODEC_FORMAT_YUV420P10; p.decodedData = raw.data(); p.stride[0] = uint32_t(l.pitchY); p.stride[1] = p.stride[2] = uint32_t(l.pitchC); p.planeOffsets[1] = uint32_t(l.offU); p.planeOffsets[2] = uint32_t(l.offV);
        pmvs::portable::YuvOut to; for (int i = 0; i < (c.semiPlanarOut ? 2 : 3); ++i) { to.data[i] = raw.data() + p.planeOffsets[i]; to.stride[i] = p.stride[i]; } alone->Read(made, to); alone->ReleaseSlot(slot);
        const Shown is = Of(p, true); return is.luma == s.luma && is.colour == s.colour && !s.luma.empty();
    }
    // the film's n-th picture with the curve that runs; none runs: no codes, and no picture is near them (Apart)
    std::vector<uint16_t> Curved(int n) const { if (!in.screen.curve) return {}; return ::Curved(pm::hdr::SdrToHdr10(*in.screen.curve, { sys.io.cfg.matrix, 1 }, false, bits, 1), Deep(Clean(n % 20, w, h, false), bits), n, w, h, bits); }
};
void HdrOwn()
{
    constexpr int W = 320, H = 192, kPictures = 7; CHECK(Set(false) && pm::test::SeedSwitch(ks::kRow_hdrLimit, 0), "store GrainRemoval, HdrLimit");   // without the limiter each picture has the whole curve, so one can be held against it
    { const HdrFilm f(W, H, 8, 1, pm::wire::kUnset); if (!f.Vulkan()) return Skipped("no Vulkan engine"); }
    for (const auto& [bits, x, pairs, copied] : { std::tuple{ 8, 2, true, false }, std::tuple{ 8, 1, false, false }, std::tuple{ 10, 2, false, false }, std::tuple{ 10, 1, true, false }, std::tuple{ 8, 2, true, true }, std::tuple{ 8, 1, false, true }, std::tuple{ 10, 2, false, true }, std::tuple{ 10, 1, true, true } }) {   // copied: Kodi's buffers cannot be taken in, and the engine's pictures are copied there; else it writes into them itself where the card can
        HdrFilm f(W, H, bits, x, pm::wire::kUnset, pairs); if (copied) InPlaceOff(&f.sys); const std::string runs = Recorded(); const unsigned peak = bits == 8 ? 650 : 800; int at = 0;   // Auto's boost: Medium for 8 bit of an unknown bit rate, else High, up to what the screen has
         const auto next = [&] { f.Next(Deep(Clean(at % 20, W, H, false), bits).data(), at, at * kStep); ++at; };
        CHECK(Hands10(&f.sys) && f.in.screen.curve && f.in.shown->cll.MaxCLL == peak && runs.find("HDR") != runs.npos && runs.find("SdrToHdr") == runs.npos, "%d bit, x%d: Kodi was told %d, up to %u cd/m2; the app hears '%s'", bits, x, Hands10(&f.sys), f.in.shown ? f.in.shown->cll.MaxCLL : 0u, runs.c_str());
        if (!f.in.screen.curve) continue;
        for (int i = 0; i < kPictures; ++i) next(); Flush(&f.sys); for (int i = 0; i < kPictures; ++i) next(); f.End();   // a seek
        int real = 0, other = 0, apart = 0; for (const Shown& s : f.out) { other += !s.hdr || s.packed != pairs || s.luma.size() != size_t(W) * H * 2; if (!s.real || other) continue; ++real; apart += !f.Same(s, int(s.pts / kStep)); }
        const bool stood = f.sys.frames.warned || f.sys.pics.curve; CHECK((!copied || !InPlaceCount(&f.sys)) && real == 2 * kPictures - 1 && !other && !apart && !stood && !f.refused && int(f.out.size()) == real + (x - 1) * (2 * kPictures - 2) && (x == 1 || Eng(&f.sys)->Stats().generated), "%d bit, x%d, %s%s: %zu pictures, %d of the film's own, %d not HDR10 of 10 bit, %d not what the engine by itself makes of them, one that stood in or a warning %d", bits, x, pairs ? "P010" : "planar", copied ? ", copied" : "", f.out.size(), real, other, apart, int(stood));
    }
    // the film's own bit rate, and the user's own settings of the curve
    { Film::bitRate = 40000000; const HdrFilm f(W, H, 8, 1, pm::wire::kUnset); Film::bitRate = 0; CHECK(f.in.shown && f.in.shown->cll.MaxCLL == 800, "many bits a picture: up to %u cd/m2", f.in.shown ? f.in.shown->cll.MaxCLL : 0u); }
    for (const auto& [row, word, peak] : { std::tuple{ ks::kRow_hdrBoost, L"Low", 406u }, std::tuple{ ks::kRow_hdrBoost, L"Off", 203u }, std::tuple{ ks::kRow_displayPeak, L"500", 500u } }) {
        CHECK(pm::test::SeedSetting(row, word), "store it"); const HdrFilm f(W, H, 8, 1, pm::wire::kUnset); CHECK(f.in.shown && f.in.shown->cll.MaxCLL == peak, "%ls %s: up to %u cd/m2", word, ks::kTable[row].key, f.in.shown ? f.in.shown->cll.MaxCLL : 0u); pm::test::SeedSetting(row, L"Auto"); }
    // a picture which the engine doesn't give has the same light as those it gives, whatever the settings made of them
    { CHECK(pm::test::SeedSetting(ks::kRow_hdrBoost, L"Low"), "store HdrBoost"); HdrFilm f(W, H, 8, 1, pm::wire::kUnset); pm::test::SeedSetting(ks::kRow_hdrBoost, L"Auto"); int most = 0;
      if (f.Takes(std::make_unique<MakesHdr>(W, H, -1))) { for (int i = 0; i < 4; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); for (const Shown& s : f.out) most = std::max(most, s.hdr ? Apart(s, f.Curved(int(s.pts / kStep))) : 9999); CHECK(f.out.size() == 3 && f.sys.pics.curve && !most, "it gives none: %zu pictures, %d codes from the light of its own, with a curve %d, its own form of it %d", f.out.size(), most, bool(f.in.screen.curve), bool(f.sys.pics.curve)); } }
    // a changed one while the film plays: another engine, and the film stays in HDR
    { HdrFilm f(W, H, 8, 2, pm::wire::kUnset); for (int i = 0; i < 3; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); const auto told = [&] { return f.in.screen.curve ? double(f.in.screen.curve->Peak()) : 0.0; }; const auto runs = [&] { return Eng(&f.sys) ? Eng(&f.sys)->Hdr().peak : 0.0; }; const double was = told(), ran = runs();   // the plan's curve, and that of the engine that runs: an engine keeps the one it opened with
      Film::screen = { .says = 1, .peak = 800 }; CHECK(pm::test::SeedSetting(ks::kRow_hdrBoost, L"Low"), "store HdrBoost"); EngineAgain(&f.sys); Film::screen = {}; const double now = told(), then = runs();
      const size_t from = f.out.size(); for (int i = 3; i < 8; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); size_t hdr = 0; for (size_t i = from; i < f.out.size(); ++i) hdr += f.out[i].hdr;
      const bool toTell = HdrToTell(&f.in), warned = f.sys.frames.warned;
      CHECK(was > 600 && ran == was && now > 400 && now < 410 && then == now && ToldHdr10(&f.in) && Hands10(&f.sys) && f.out.size() > from + 3 && hdr == f.out.size() - from && !toTell && !warned,
          "a setting changed: planned up to %.0f, then %.0f cd/m2, the engine that ran up to %.0f, the one that runs %.0f; Kodi is told of HDR %d, gets it %d, is still to hear that it ends %d; %zu of %zu pictures behind it in HDR; an engine that failed %d", was, now, ran, then, ToldHdr10(&f.in), Hands10(&f.sys), toTell, hdr, f.out.size() - from, warned);
      pm::test::SeedSetting(ks::kRow_hdrBoost, L"Auto"); }
    // what was decided when the film opened stays, whatever a second plan would find: no time for a picture ends no HDR that runs, and all the time starts no enlarging that was left out
    { HdrFilm f(1920, 1080, 8, 1, pm::wire::kUnset); const bool was = ToldHdr10(&f.in); for (int i = 0; i < 2; ++i) f.Next(Clean(i, f.w, f.h, false).data(), i, i * kStep); f.in.plan.fps = 20000; Film::screen = { .says = 1, .peak = 800 }; EngineAgain(&f.sys); Film::screen = {};
      f.out.clear(); for (int i = 2; i < 5; ++i) f.Next(Clean(i, f.w, f.h, false).data(), i, i * kStep); size_t hdr = 0; for (const Shown& s : f.out) hdr += s.hdr; const std::string says = Recorded();
      CHECK(was && Eng(&f.sys) && Eng(&f.sys)->Hdr() && !f.out.empty() && hdr == f.out.size() && !HdrToTell(&f.in) && says.find("SdrToHdr ") == says.npos, "a setting changed in a film without time: HDR ran %d, the engine then makes it %d, %zu of %zu pictures; the app hears '%s'", was, Eng(&f.sys) && Eng(&f.sys)->Hdr(), hdr, f.out.size(), says.c_str()); }
    { Film f(1920, 1080, 8, 1, "GPU", false, 20000); const auto open = [&] { f.in.plan.prepared = false; PlanPrepare(&f.in); IoClose(&f.sys); EngineOpen(&f.sys); return Eng(&f.sys) ? Eng(&f.sys)->OutWidth() : 0; };
      f.in.plan.kodiEnlarges = false; f.in.settings.saved[ks::kKodi_kodiUpscale.row] = Value(ks::kKodi_kodiUpscale, "Auto"); PlanScreen(&f.in, 3840, 2160); const int left = open(); f.in.plan.fps = kFps; const int opens = open(); f.in.plan.fps = 20000; (void)open(); HdrPlays(&f.sys); f.in.plan.fps = kFps; const int again = open(); HdrOver(&f.sys);
      CHECK(left == 1920 && opens == 3840 && again == 1920, "Auto's enlarging: left out of a film without time (%d wide), there in one that opens with time (%d), and not started in the one that plays (%d)", left, opens, again); }
    // switched off, and the engine is planned again before anybody told Kodi: it ends, and nobody misses it
    { HdrFilm f(W, H, 8, 1, pm::wire::kUnset); f.Next(Clean(0, W, H, false).data(), 0, 0); f.in.settings.saved[ks::kKodi_sdrToHdr.row] = f.in.screen.own ? 0 : -1; if (!f.in.screen.own) CHECK(pm::test::SeedSetting(ks::kRow_sdrToHdr, L"Off"), "store SdrToHdr");
      f.in.plan.prepared = false; PlanPrepare(&f.in); IoClose(&f.sys); EngineOpen(&f.sys); CHECK(pm::test::SeedSetting(ks::kRow_sdrToHdr, L"Auto"), "store SdrToHdr"); for (int i = 1; i < 4; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); const std::string says = Recorded();
      CHECK(f.in.screen.left && HdrToTell(&f.in) && f.in.screen.lack.why.empty() && says.find("SdrToHdr ") == says.npos, "switched off: HDR ended %d, the app hears '%s'", int(f.in.screen.left), says.c_str()); }
    // switched on where no engine makes any: said. A film without the time for it: Auto leaves it out and says why, by hand it stays
    { Film::hdr = 1; Film f(W, H, 8, 1, "CPU"); Film::hdr = pm::wire::kUnset; const std::string says = Recorded(); CHECK(!ToldHdr10(&f.in) && says.find("SdrToHdr other") != says.npos, "On with the processor's engine: the app hears '%s'", says.c_str()); }
    for (const int own : { pm::wire::kUnset, 1 }) {
        HdrFilm f(1920, 1080, 8, 1, own, true, 20000); const std::string says = Recorded(), line = Eng(&f.sys) ? Eng(&f.sys)->Describe() : ""; const bool on = own == 1;   // 0.05 ms a picture
        CHECK(ToldHdr10(&f.in) == on && (says.find("SdrToHdr slow") != says.npos) == !on && line.find(on ? "SDR to HDR stays as you set it, expect dropped frames" : "SDR to HDR left out: this card needs about") != line.npos, "no time for it, %s: told HDR10 %d; the app hears '%s'; the log '%s'", on ? "On" : "Auto", ToldHdr10(&f.in), says.c_str(), line.c_str()); }
    // the film falls behind while it plays: the added pictures go first, then Auto's HDR, once; On stays. What the film gave up stays given up behind it
    constexpr double kRate = 10; constexpr int kWorkMs = 130, kMost = 260;
    for (const int own : { pm::wire::kUnset, 1 }) {
        Film::hz = int(2 * kRate); HdrFilm f(W, H, 8, 0, own, true, kRate); Film::hz = 0; OptionsRead(&f.in); const int k = PaceK(&f.sys); int one = -1, left = -1; const int64_t step = int64_t(1e6 / kRate);
        for (int i = 0; i < kMost && left < 0 && (own != 1 || one < 0 || i < one + 80); ++i) { const double t = pm::MonoS(); f.Next(Clean(i % 20, W, H, false).data(), i, i * step); while (pm::MonoS() - t < kWorkMs / 1000.0) Sleep(1); LateWork(&f.sys, t); if (one < 0 && PaceK(&f.sys) == 1) one = i; if (f.in.screen.left) left = i; }
        const std::string says = Recorded(); const size_t all = f.out.size(); const size_t hdr = size_t(std::count_if(f.out.begin(), f.out.end(), [](const Shown& s) { return s.hdr; }));
        std::printf("  a film that falls behind in HDR, %s: x%d, x1 from picture %d, HDR ends at %d\n", own == 1 ? "On" : "Auto", k, one, left);
        if (own == 1) { CHECK(k > 1 && one > 0 && left < 0 && hdr == all, "On, and the film is late: x%d, x1 at %d, HDR ended at %d", k, one, left); continue; }
        CHECK(k > 1 && one > 0 && left > one && hdr == all && HdrToTell(&f.in) && !HdrToTell(&f.in) && says.find("SdrToHdr slow ") != says.npos && says.find(" 100.0|") != says.npos, "Auto, and the film is late: x%d, x1 at %d, HDR ended at %d, %zu of %zu pictures in HDR; the app hears '%s'", k, one, left, hdr, all, says.c_str());
        HdrRecoloured(&f.sys); CHECK(HdrTurned(&f.sys), "the engine is to follow"); Film::screen = { .says = 1, .peak = 800 }; EngineAgain(&f.sys); Film::screen = {}; f.out.clear(); for (int i = left + 1; i < left + 6; ++i) f.Next(Clean(i % 20, W, H, false).data(), i, i * step);
        const std::string then = Recorded(); size_t again = 0; for (const Shown& s : f.out) again += s.hdr;
        CHECK(!f.out.empty() && !again && PaceK(&f.sys) == 1 && Eng(&f.sys) && !Eng(&f.sys)->Hdr() && !HdrToTell(&f.in) && then.find("SdrToHdr slow ") != then.npos, "behind it: %zu of %zu pictures in HDR, x%d; the app hears '%s'", again, f.out.size(), PaceK(&f.sys), then.c_str());
    }
    pm::test::SeedSwitch(ks::kRow_hdrLimit, 1);
}
// no time for HDR and for taking the grain out in front of the engine, each alone fits: the user's own grain removal goes before Auto's HDR; one that a default switched on (here a preset's) gives way to it,
// and is there once HDR has ended
void GrainAndHdr()
{
    constexpr double kRate = 24, kGrainMs = 18, kHdrMs = 20; constexpr int W = 640; std::string why; pmvs::gpu::DeviceRequest req; const pmk::VkPick pick = pmk::VkOf(); req.allowCpu = pick.allowCpu; req.device = pick.device;
    const auto card = pmvs::gpu::Context::Get(req, why); if (!card) return Skipped("no Vulkan engine"); const pmvs::gpu::DeviceInfo& on = card->Info();
    std::string preset; for (const auto& f : pm::policy::builtin::kFiles) if (std::string_view(f.id) == "visuals") preset = f.bytes; for (const auto& [a, b] : { std::pair{ "\"id\": \"visuals\"", "\"id\": \"clean\"" }, std::pair{ "\"readOnly\": true", "\"readOnly\": false" } }) if (const size_t at = preset.find(a); at != preset.npos) preset.replace(at, std::strlen(a), b);
    preset.insert(preset.rfind('}'), ", \"autoOn\": [\"grainRemoval\"]\n"); const std::string report = pm::policy::Install(pm::policy::Build({ { "clean", preset } })).report;
    for (const bool byHand : { true, false }) {
        const int H = byHand ? 400 : 416; pmvs::gpu::Config c; c.width = W; c.height = H; c.semiPlanarOut = true; c.hdr.emplace(pm::hdr::SdrCurve{}, pm::YuvColour{}, false);   // HDR's own key: without it the key is the assist's
        pmvs::gpu::CurveCosts().Give(pmvs::gpu::CurveKeyOf(on, c), { kHdrMs });   // a size of its own: keys of its own
        CHECK(pm::test::GrainFilmsOn(on.name, "vulkan", on.driver, pm::cost_file::NowMs(), W, H, kGrainMs) && pm::test::SeedSetting(ks::kRow_grainRemoval, byHand ? L"On" : L"Auto") && pm::test::SeedSetting(ks::kRow_preset, byHand ? L"" : L"clean"), "what each takes, and who asks for it");
        HdrFilm f(W, H, 8, 1, pm::wire::kUnset, true, kRate); if (!f.Vulkan()) return Skipped("no Vulkan engine"); const int64_t step = int64_t(1e6 / kRate); const auto line = [&] { return f.sys.frames.grain.front.line(); }; const auto byCard = [&] { return f.sys.frames.grain.later() && line().find("on the processor") == std::string::npos; };
        const auto next = [&](int from) { for (int i = from; i < from + 3; ++i) f.Next(Clean(i, W, H, false).data(), i, i * step); }; next(0); const bool hdr = Hands10(&f.sys), out = byCard(); const std::string was = line(), lack = f.in.screen.lack.why;
        CHECK(hdr == !byHand && out == byHand && (lack == "slow") == byHand, "no time for both, grain removal by %s (%s): HDR %d, the grain goes on the card %d; '%s', HDR '%s'; %s", byHand ? "hand" : "default", report.c_str(), hdr, out, was.c_str(), lack.c_str(), Eng(&f.sys) ? Eng(&f.sys)->Describe().c_str() : "no engine runs");
        if (byHand || !hdr) continue;
        HdrLeave(&f.in, "a test"); HdrRecoloured(&f.sys); EngineAgain(&f.sys); next(3); CHECK(Eng(&f.sys) && !Eng(&f.sys)->Hdr() && byCard(), "HDR has ended, and there is time for the grain: '%s'", line().c_str());
    }
    pm::test::SeedSetting(ks::kRow_preset, L""); pm::policy::Install(pm::policy::Build({})); CHECK(Set(false), "store GrainRemoval");
}
// an engine that opens because HDR has ended takes the anime model as the film left it: one that gave way stays away, a cheaper one goes on; for a film that opens, or a change of the user's, the first is back
void AnimeStays()
{
    CHECK(Set(false), "store GrainRemoval"); Film f(320, 180, 8, 2, "CPU"); if (!Eng(&f.sys)) { CHECK(false, "the film does not open"); return; }
    const std::string first = pmk::AnimeModelPlain(AnimeModelId(3)), cheaper = pmk::AnimeModelPlain(AnimeModelId(0)); f.sys.io.cfg.animeAutoModel = first; pmk::AnimeAutoSwitch& sw = AnimeSwitch(&f.sys);
    const auto takes = [&] { return sw.Armed() && sw.Update(pushmpc::content::kDrawn, false, pm::MonoS()) ? sw.Next() : std::string(); };
    AnimeOpen(&f.sys, true); const bool there = takes() == first; sw.Commit(pm::MonoS()); AnimeOpen(&f.sys, false); const bool on = sw.Running().empty() && takes() == first;
    sw.StepDown(cheaper, pm::MonoS()); AnimeOpen(&f.sys, false); const bool less = sw.SteppedDown() && sw.Running().empty() && takes() == cheaper;
    sw.Pause(); AnimeOpen(&f.sys, false); const bool away = sw.Paused() && takes().empty(); AnimeOpen(&f.sys, true); const bool back = !sw.Paused() && takes() == first;
    CHECK(first != cheaper && there && on && less && away && back, "the anime model behind HDR's end: at the open %d, one that ran %d, a cheaper one goes on %d, one that gave way stays away %d, back for a change of the user's %d", there, on, less, away, back);
}
// no decoder of ours opened: Kodi's reset asks until it hears the end (AddonVideoCodec.cpp Reset, 22.0rc2)
void NoDecoder()
{
    Film f(320, 180, 8, 1, "CPU"); VIDEOCODEC_PICTURE p{}; const auto asked = DecoderPicture(&f.sys, p); p = {}; p.flags = VIDEOCODEC_PICTURE_FLAG_DRAIN; const auto drained = DecoderPicture(&f.sys, p);
    CHECK(asked == VC_ERROR && drained == VC_EOF, "without a decoder: a picture %d, a drain %d", int(asked), int(drained));
}
// Kodi drains the decoder in mid-film: before a stream change (HDR that ends), when its packets are late, before a reset. The film goes on behind each as if nothing had been, all of its pictures
// there, and only its end brings the decoder's last ones out. Real films, 10 s with one key picture at the start and B pictures, all read ahead before the first is decoded, as Kodi has them; a picture lasts a second here (kFps)
struct Reader final : kodi::addon::CInstanceInputStream { Reader() : CInstanceInputStream({}) {} void GetCapabilities(kodi::addon::InputstreamCapabilities&) override {} bool Open(const kodi::addon::InputstreamProperty&) override { return true; } void Close() override {} };
enum class Drain { Never, Stall, Colours, EndsTwice, PauseSoon, PauseLate, Sought, Broken, AsTold };   // Broken: no pause, but the picture before its place goes out alone, so the engine has the same break there
// what the reader says of the video's end and of a pause in it: how often, behind how many of its packets, before how many of the sound's, and the first of those
struct Told { int times = 0, before = 0, sound = 0; double at = -1; };
struct Packet { std::vector<uint8_t> data; int64_t at; bool key; };   // at: which picture
struct Read { std::vector<Packet> video; Told end, pause; };
Read ReadAll(Film& f)
{
    Read r; Reader kodi; const int video = f.in.file.videoIndex + 1;
    while (DEMUX_PACKET* const p = FileRead(&f.in, kodi)) {
        if (p->iStreamId != video) for (Told* const t : { &r.end, &r.pause }) { if (t->times && t->at < 0) t->at = p->pts; t->sound += t->times > 0; }
        else if (p->iSize) r.video.push_back({ { p->pData, p->pData + p->iSize + 64 }, int64_t(std::llround(p->pts * 24 / 1e6)), p->recoveryPoint != 0 });
        else { Told& t = p->recoveryPoint ? r.pause : r.end; ++t.times; t.before = int(r.video.size()); }
        kodi.FreeDemuxPacket(p); }
    return r;
}
struct FromFile {   // a film whose packets come out of a file
    Film f; AVFormatContext* own; bool there = false;
    explicit FromFile(const char* leaf, int x = 2) : f(320, 180, 8, x, "CPU"), own(f.in.file.fmt)
    {
        AVFormatContext* c = nullptr; if (avformat_open_input(&c, rows::Table(leaf).c_str(), nullptr, nullptr) < 0) return;
        avformat_find_stream_info(c, nullptr); f.in.file.fmt = c; f.in.file.videoIndex = av_find_best_stream(c, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0); there = Eng(&f.sys) && c->nb_streams == 2; f.in.plan.fps = 24; OptionsRead(&f.in); there = there && DecoderOpen(&f.sys, FileVideo(&f.in)->codecpar); f.in.plan.fps = kFps;
    }
    ~FromFile() { DecoderClose(&f.sys); if (f.in.file.fmt != own) avformat_close_input(&f.in.file.fmt); f.in.file.fmt = own; }
};
std::vector<Shown> Drained(const char* leaf, Drain how, std::string& said, int* paused = nullptr)   // paused: no pictures are made, and how many of those decoded were not out in the pause
{
    FromFile film(leaf, how == Drain::EndsTwice || paused ? 1 : 2); Film& f = film.f; if (!film.there) { said = "the film does not open"; return {}; }
    if (how == Drain::Colours && !TellHdr(f, 0)) { said = "the film has no engine"; return {}; }
    const Read r = ReadAll(f); const int n = int(r.video.size()); bool ended = true;
    const auto whole = [&](int from) { int64_t most = 0; for (int i = 0; i < n; ++i) if (most = std::max(most, r.video[size_t(i)].at); i >= from && most == i) return i + 1; return 0; };   // as a film pauses: no B picture is still to come from before
    const int pauses = how == Drain::PauseSoon || how == Drain::Sought || how == Drain::Broken ? whole(10) : how == Drain::PauseLate ? whole(n / 2) : how == Drain::AsTold ? r.pause.before : 0;
    bool broken = how != Drain::Broken;
    const auto take = [&](bool drain) { for (;;) { VIDEOCODEC_PICTURE p{}; p.flags = drain ? VIDEOCODEC_PICTURE_FLAG_DRAIN : 0; const auto got = DecoderPicture(&f.sys, p); if (!broken && Prev(&f.sys).have && Prev(&f.sys).pts == (pauses - 1) * kStep) broken = LastFrame(&f.sys); if (got == VC_PICTURE) { f.out.push_back(Film::Of(p, int64_t(p.pts) % kStep == 0)); continue; } if (drain) ended = ended && got == VC_EOF; return; } };
    const auto end = [&] { while (!DecoderSend(&f.sys, {})) take(false); take(false); };
    const auto feed = [&](Packet k) { DEMUX_PACKET p{}; p.pData = k.data.data(); p.iSize = int(k.data.size()) - 64; p.pts = double(k.at * kStep); p.dts = kNoPts; p.recoveryPoint = k.key; while (!DecoderSend(&f.sys, p)) take(false); take(false); };
    const auto pause = [&] { DEMUX_PACKET p{}; p.recoveryPoint = 1; while (!DecoderSend(&f.sys, p)) take(false); take(false); take(true); };
    if (how == Drain::Sought) { for (int i = 0; i < 5; ++i) feed(r.video[size_t(i)]); Flush(&f.sys); f.out.clear(); }
    for (int i = 0; i < n; ++i) {
        feed(r.video[size_t(i)]);
        if (i + 1 == pauses) { pause(); if (paused) *paused = i + 1 - int(f.out.size()); }
        if (i != n / 2) continue;
        if (how == Drain::Stall || how == Drain::Colours) take(true);
        if (how == Drain::Colours) { HdrLeave(&f.in, "a test"); HdrRecoloured(&f.sys); }
        if (how == Drain::EndsTwice) end();   // the file seemed to be over, and goes on
    }
    if (how == Drain::EndsTwice) CHECK(f.sys.dec.key && f.sys.dec.key->packets == n - n / 2 - 1, "%s: behind an end every packet waits for a key picture: %d of %d", leaf, f.sys.dec.key ? f.sys.dec.key->packets : -1, n - n / 2 - 1);   // some FFmpegs hide what is not whole by themselves
    end(); take(true); said = std::string(ended ? "" : "a drain did not end; ") + std::to_string(n) + " packets"; if (how == Drain::Colours) HdrOver(&f.sys); return std::move(f.out);
}
void Drains()
{
    _putenv_s("PUSHMPC_NO_HWDEC", "1"); CHECK(Set(false), "store GrainRemoval"); constexpr int kFilm = 240;
    for (const char* leaf : { "kodi_drain_h264.mkv", "kodi_drain_hevc.mkv" }) {
        std::string said, s; const auto whole = Drained(leaf, Drain::Never, said); const auto reals = [](const std::vector<Shown>& v) { return std::count_if(v.begin(), v.end(), [](const Shown& p) { return p.real; }); };
        CHECK(reals(whole) == kFilm && whole.size() == size_t(2 * kFilm - 1) && whole.back().pts == (kFilm - 1) * kStep, "%s: %zu pictures, %d of its own (%s)", leaf, whole.size(), int(reals(whole)), said.c_str());
        const auto stall = Drained(leaf, Drain::Stall, s); CHECK(stall == whole && s == said, "%s, drained at 5 s: %zu pictures of %zu, %d of its own, the first other one %d (%s)", leaf, stall.size(), whole.size(), int(reals(stall)), int(std::mismatch(stall.begin(), stall.begin() + std::min(stall.size(), whole.size()), whole.begin()).first - stall.begin()), s.c_str());
        // its colours change there: each of its own pictures is there, and as decoded from where they are its own again
        const auto turned = Drained(leaf, Drain::Colours, s); int64_t next = 0; int missing = 0, own = 0, other = 0;
        for (const Shown& p : turned) if (p.real) { missing += p.pts != next; next = p.pts + kStep; if (p.hdr) continue; const auto was = std::find_if(whole.begin(), whole.end(), [&](const Shown& x) { return x.pts == p.pts; }); ++own; other += was == whole.end() || was->luma != p.luma || was->colour != p.colour; }
        CHECK(!missing && next == kFilm * kStep && own > kFilm / 3 && own < kFilm * 2 / 3 && !other && s == said, "%s, its colours change at 5 s: %d places without a picture, the last at %.0f s, %d in its own colours, %d of them not as decoded (%s)", leaf, missing, double(next) / 1e6 - 1, own, other, s.c_str());
        // it goes on behind an end, and no key picture comes any more: the last whole picture stays, nothing broken comes
        const auto over = Drained(leaf, Drain::EndsTwice, s); int wrong = 0; for (const Shown& p : over) wrong += p.real && std::find(whole.begin(), whole.end(), p) == whole.end();
        CHECK(reals(over) > kFilm / 3 && reals(over) < kFilm * 2 / 3 && !wrong, "%s, behind an end without a key picture: %d of its pictures, %d of them broken", leaf, int(reals(over)), wrong);
    }
    // the video pauses: nothing is lost behind it, and nothing comes twice. Up to 32 packets behind a key picture all of its pictures are out in the pause; else those its threads still hold come when it goes on
    for (const char* leaf : { "kodi_drain_h264.mkv", "kodi_drain_hevc.mkv", "kodi_pause.mkv" }) {
        std::string s; int out = 0; const auto whole = Drained(leaf, Drain::Never, s, &out); CHECK(whole.size() == size_t(kFilm), "%s: %zu pictures", leaf, whole.size());
        for (const Drain how : { Drain::PauseSoon, Drain::PauseLate, Drain::Sought, Drain::AsTold }) {
            const auto p = Drained(leaf, how, s, &out); if (how == Drain::PauseLate) std::printf("  %s, a pause far behind a key picture: %d pictures come when it goes on\n", leaf, out);
            CHECK(p == whole && (how == Drain::PauseLate || !out), "%s, a pause (%d): %zu pictures of %zu, %d not out in the pause, the first other one %d", leaf, int(how), p.size(), whole.size(), out, int(std::mismatch(p.begin(), p.begin() + std::min(p.size(), whole.size()), whole.begin()).first - p.begin())); }
    }
    {   // with pictures made between: every picture at its time but the one across the pause, and the film's own to the byte. A made one behind it is what it is behind any break (the processor's engine
        // takes the pair before as a hint for the next): to the byte that of a run without a pause in which the engine has the same break
        std::string s; auto want = Drained("kodi_drain_h264.mkv", Drain::Never, s); const auto p = Drained("kodi_drain_h264.mkv", Drain::PauseSoon, s), broken = Drained("kodi_drain_h264.mkv", Drain::Broken, s);
        size_t at = 0; while (at < p.size() && p[at].pts == want[at].pts) ++at;
        const bool across = p.size() + 1 == want.size() && !want[at].real; if (across) want.erase(want.begin() + ptrdiff_t(at)); int wrong = 0, other = 0;
        for (size_t i = 0; across && i < p.size(); ++i) { const bool same = p[i] == want[i]; other += !same; wrong += p[i].pts != want[i].pts || (!same && (i < at || p[i].real || want[i].real)); }
        std::printf("  a pause at x2: %zu pictures, none across it (behind number %zu), %d made ones behind it other than without a break\n", p.size(), at, other);
        CHECK(across && at > 0 && !wrong, "a pause at x2: %zu pictures, %zu without it less one, none made across it %d (behind number %zu), %d wrong", p.size(), want.size(), across, at, wrong);
        CHECK(p == broken, "a pause at x2: %zu pictures, %zu with the same break and no pause, the first other one %d", p.size(), broken.size(), int(std::mismatch(p.begin(), p.begin() + std::min(p.size(), broken.size()), broken.begin()).first - p.begin()));
    }
    {   // a film Kodi's own decoder plays: no mark on a key picture, which that decoder would read, and no word
        FromFile film("kodi_pause.mkv"); if (!film.there) { CHECK(false, "the film does not open"); return; } const Read ours = ReadAll(film.f); double start = 0; FileSeek(&film.f.in, 1, true, start); film.f.in.plan.decode = false; const Read r = ReadAll(film.f);
        const auto keys = [](const Read& x) { return std::count_if(x.video.begin(), x.video.end(), [](const Packet& k) { return k.key; }); };
        CHECK(keys(ours) == 2 && int(r.video.size()) == kFilm && !keys(r) && !r.pause.times && !r.end.times, "not ours: %zu packets, %d marked (%d in a film of ours), a pause told %d times, an end %d times", r.video.size(), int(keys(r)), int(keys(ours)), r.pause.times, r.end.times);
    }
    {   // as a screen recording has it: 3 s without a picture, no word on how long it lasts, no index
        FromFile film("kodi_pause.mkv"); if (!film.there) { CHECK(false, "the film does not open"); return; } const Read r = ReadAll(film.f);
        CHECK(r.pause.times == 1 && r.pause.before == kFilm / 2 && r.end.times == 1 && r.end.before == kFilm && !r.end.sound, "a pause of 3 s: told %d times, behind %d packets; the end %d times, behind %d, %d of the sound follow", r.pause.times, r.pause.before, r.end.times, r.end.before, r.end.sound);
    }
    {   // one picture and a song, its own time as long as the song: the index says that it is the only one, so it is there at once
        FromFile film("kodi_song.mp4"); if (!film.there) { CHECK(false, "the film does not open"); return; } const Read r = ReadAll(film.f); std::string s; int out = 0;
        CHECK(r.end.times == 1 && r.end.before == 1 && r.end.sound > 200 && !r.pause.times && Drained("kodi_song.mp4", Drain::Never, s, &out).size() == 1, "one picture and a song: the end told %d times, behind %d packets, %d of the sound follow", r.end.times, r.end.before, r.end.sound);
    }
    // where the end is told: a sound track goes on for 6 s behind the last picture. Where the file says that its video lasts no longer, 2 s behind that picture; else a pause is told there, and the end when all is read. Again after a seek. from: where the film starts, us
    for (const auto& [lasts, from] : { std::pair{ "00:00:10.000000000", 0 }, std::pair{ "", 0 }, std::pair{ "00:00:16.000000000", 0 }, std::pair{ "00:00:10.000000000", 5000000 } }) {
        FromFile film("kodi_drain_h264.mkv"); if (!film.there) { CHECK(false, "the film does not open"); return; } film.f.in.file.startUs = from; av_dict_set(&film.f.in.file.fmt->streams[0]->metadata, "DURATION", *lasts ? lasts : nullptr, 0);
        const Read r = ReadAll(film.f); double start = 0; const bool sought = FileSeek(&film.f.in, 1000, true, start); const Read again = ReadAll(film.f); const bool known = lasts[0] && lasts[7] == '0'; const Told& first = known ? r.end : r.pause;
        CHECK(r.end.times == 1 && r.end.before == kFilm && r.pause.times == !known && first.before == kFilm && first.sound > 20 && first.at + from >= 12e6 && first.at + from < 12.2e6 && (known || !r.end.sound), "its video lasts '%s': the end told %d times, behind %d packets, %d of the sound follow; a pause %d times; the first word at %.2f s", lasts, r.end.times, r.end.before, r.end.sound, r.pause.times, first.at / 1e6);
        CHECK(sought && again.end.times == 1 && again.end.before == kFilm, "sought back from the end: told %d times, behind %d packets", again.end.times, again.end.before);
    }
    // a recording with a cut: its times jump by 10 s in mid-film, and the sound comes first behind it. That is no end
    for (const char* leaf : { "kodi_jump_up.ts", "kodi_jump_down.ts" }) {
        FromFile film(leaf); if (!film.there) { CHECK(false, "%s does not open", leaf); continue; } const Read r = ReadAll(film.f);
        CHECK(r.end.times == 1 && r.end.before == 130 && r.video.size() == 130 && !r.end.sound && !r.pause.times, "%s: the end told %d times, behind %d of %zu packets, %d of the sound follow; a pause %d times", leaf, r.end.times, r.end.before, r.video.size(), r.end.sound, r.pause.times); }
    _putenv_s("PUSHMPC_NO_HWDEC", "");
}
// where a film begins (data/streams.txt): what decides about it reads ahead, and the player gets every packet of the file all the same, from the first one on
void Begins()
{
    struct One { int stream; int64_t pts; int size; bool operator==(const One&) const = default; };
    const int read = rows::ForEach(rows::Table("streams.txt"), "", [](const rows::Row& row) {
        std::string leaf; if (row.rule != "begins") return; row.in >> leaf; const std::string file = rows::Table(leaf); std::vector<One> want; bool later = false;   // later: a key picture comes behind the first packet
        { AVFormatContext* c = nullptr; if (avformat_open_input(&c, file.c_str(), nullptr, nullptr) < 0) { CHECK(false, "%s does not open", leaf.c_str()); return; } avformat_find_stream_info(c, nullptr);
          AVPacket* p = av_packet_alloc(); while (av_read_frame(c, p) >= 0) { later = later || (!want.empty() && (p->flags & AV_PKT_FLAG_KEY) && c->streams[p->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO); if (p->size) want.push_back({ p->stream_index + 1, int64_t(double(av_rescale_q(p->pts, c->streams[p->stream_index]->time_base, AV_TIME_BASE_Q) - c->start_time) / 1000), p->size }); av_packet_unref(p); } av_packet_free(&p); avformat_close_input(&c); }
        for (const char* how : { "", "http://", "live" }) {
            const Heard heard; using File = kodi::vfs::CFile; File::live = *how == 'l'; File::opens = 0; InputSys in; OptionsRead(&in); const std::string url = std::string(File::live ? "http://" : how) + file;
            if (File::live && leaf.ends_with(".mp4")) continue;   // its index lies at the end
            CHECK(LinkOpen(&in, url) && LinkOurs(&in), "%s %s does not open", how, leaf.c_str()); PlanDecide(&in); Reader kodi; std::vector<One> got; double first = -1; const int video = in.file.videoIndex + 1; int changes = 0;
            in.plan.playback = true; in.plan.decode = false;   // it plays with Kodi's decoder, and behind its first packet the user changes a setting that makes it ours
            while (DEMUX_PACKET* const p = FileRead(&in, kodi)) { changes += p->iStreamId == DEMUX_SPECIALID_STREAMCHANGE; if (p->iSize) { if (got.empty()) in.set.changed = true;  got.push_back({ p->iStreamId, int64_t(p->pts / 1000), p->iSize }); if (first < 0 && p->iStreamId == video) first = p->pts / 1000; } kodi.FreeDemuxPacket(p); }
            const size_t same = size_t(std::mismatch(got.begin(), got.begin() + ptrdiff_t(std::min(got.size(), want.size())), want.begin()).first - got.begin());
            CHECK(std::fabs(first - std::atof(row.want.c_str())) < 1 && got == want && File::opens == 1, "%s %s: the first picture's packet at %.0f ms of %s, %zu of %zu packets, the first other one %zu; opened %d times", how, leaf.c_str(), first, row.want.c_str(), got.size(), want.size(), same, File::opens);
            CHECK(heard.times("interlacing measured") == 1, "%s %s: its fields were measured %d times", how, leaf.c_str(), heard.times("interlacing measured"));
            CHECK(changes == int(later) && in.plan.decode == later, "%s %s: a setting changed: Kodi is told %d times, ours then %d, a key picture comes %d", how, leaf.c_str(), changes, in.plan.decode, later);
            CHECK(FileLive(&in) == File::live && (!File::live || FileDuration(&in) == 0), "%s %s: live %d, length %lld us", how, leaf.c_str(), FileLive(&in), static_cast<long long>(FileDuration(&in)));
            FileClose(&in); File::live = false;
        }
    });
    CHECK(read > 0, "data/streams.txt is not there");
}
void Names()   // an address in the log
{
    for (const auto& [url, want] : std::initializer_list<std::pair<const char*, const char*>>{ { "http://tv.example:8080/live/name/password/1.ts?token=a.b#c", "http://tv.example:8080/*.ts" }, { "https://name:password@h/a.b/secret|User-Agent=x.y", "https://h/*" },
                                                                                                { "http://h/list.m3u8", "http://h/*.m3u8" }, { "http://h/a.longtoken", "http://h/*" }, { "http://h", "http://h/*" }, { "C:/films/a.mkv", "C:/films/a.mkv" } })
        CHECK(AddressName(url) == want, "%s is %s in the log, not %s", url, AddressName(url).c_str(), want);
}
// who plays a link (data/streams.txt): ours, or Kodi's own player by one of the two ways back; and then it lacks nothing
void Links()
{
    using File = kodi::vfs::CFile;
    const int read = rows::ForEach(rows::Table("streams.txt"), "", [](const rows::Row& row) {
        std::string leaf, word; if (row.rule != "goes") return; row.in >> leaf; const std::string file = (std::filesystem::path(rows::Table("streams.txt")).parent_path() / leaf).generic_string(); bool web = false, answers = false; InputSys in; OptionsRead(&in); File::live = false;
        while (row.in.Next(word)) { web = web || word == "web"; answers = answers || word == "answers"; File::live = File::live || word == "live"; if (word == "off") in.settings.saved[ks::kKodi_enable.row] = 0; if (word == "noweb") in.settings.saved[ks::kKodi_kodiWeb.row] = 0; }
        const std::string note = pm::SideFile("again"); std::atomic<bool> over = false; std::string asked;
        std::thread service([&] { std::error_code e; while (!over) { if (answers && std::filesystem::exists(note, e)) { { std::ifstream f(note); f >> asked; } std::filesystem::remove(note, e); } Sleep(5); } });
        File::opens = 0; const bool opened = LinkOpen(&in, (web ? "http://" : "") + file); over = true; service.join(); Reader kodi; const uint32_t can = LinkCan(&in);
        const char* const who = in.link.who == InLink::Who::kOurs ? "ours" : in.link.who == InLink::Who::kKodi ? "kodi" : "again";
        CHECK(opened && row.want == who && File::opens == (leaf == "nothing.ts" ? 0 : leaf == "kodi_list.m3u8" ? 2 : leaf == "kodi_many.m3u8" ? 3 : row.want == "kodi" && leaf.ends_with(".m3u8") ? 2 : 1), "%s: opened %d, played by %s, not %s; %d connections", row.id.c_str(), opened, who, row.want.c_str(), File::opens);
        if (*who == 'k') { std::ifstream f(file, std::ios::binary); const std::string all((std::istreambuf_iterator<char>(f)), {}); std::string got; uint8_t some[1000]; for (int n; (n = LinkRead(&in, some, sizeof(some))) > 0;) got.append(reinterpret_cast<char*>(some), size_t(n));
            CHECK(got == all && !(can & INPUTSTREAM_SUPPORTS_IDEMUX) && LinkSeek(&in, 0, 0x10) == !File::live, "%s: Kodi reads %zu of %zu bytes, may %x", row.id.c_str(), got.size(), all.size(), can); }
        if (*who == 'a') { DEMUX_PACKET* const p = LinkWaits(&in, kodi); CHECK(p && !p->iSize && can == INPUTSTREAM_SUPPORTS_IDEMUX && asked.size() == 32, "%s: it waits for Kodi, may %x, asked '%s'", row.id.c_str(), can, asked.c_str()); kodi.FreeDemuxPacket(p); in.link.since -= 1e5; CHECK(!LinkWaits(&in, kodi), "%s: Kodi never comes, and it waits for ever", row.id.c_str()); }
        CHECK(!std::filesystem::exists(note), "%s: the file stays", row.id.c_str()); FileClose(&in); File::live = false;
    });
    CHECK(read > 0, "data/streams.txt is not there");
}
// the hardware decoder's device does not come (a driver that hangs): the film is decoded on the processor after a second and a half, the next one at once, and the call that stands is asked no more
void DeviceStands()
{
    static std::mutex lock; static std::condition_variable on; static bool holds; static int asked; holds = true; asked = 0; constexpr const char* kLeaf = "kodi_drain_h264.mkv", *kDevice = "hardware decoder device";
    static const pm::TestStands stands{ [](const char*, const char* call) { if (std::strcmp(call, "open the decoder's device")) return; std::unique_lock<std::mutex> lk(lock); ++asked; on.wait(lk, [] { return !holds; }); } };
    _putenv_s("PUSHMPC_NO_HWDEC", ""); pm::testStands = &stands; double took[2] = {}; bool there = true, hardware = false;
    for (double& t : took) { const double from = pm::MonoMs(); const FromFile film(kLeaf); t = pm::MonoMs() - from; there = there && film.there; hardware = hardware || HwDecoding(&film.f.sys); }
    const bool away = pm::EnginesAway::Is(kDevice); const int times = asked; { const std::lock_guard<std::mutex> lk(lock); holds = false; on.notify_all(); } for (int i = 0; i < 2000 && pm::EnginesAway::Is(kDevice); ++i) Sleep(5);
    { const FromFile film(kLeaf); there = there && film.there; } pm::testStands = nullptr;
    std::printf("  the decoder's device stands: the film opens after %.0f ms, the next one after %.0f ms\n", took[0], took[1]);
    CHECK(there && !hardware && away && times == 1 && asked == 2 && took[0] >= 1400 && took[0] < 10000 && took[1] < 1400, "the decoder's device stands: opened %d, on hardware %d, away %d, asked %d times, then %d; %.0f and %.0f ms", there, hardware, away, times, asked, took[0], took[1]);
}
// the screen's answer into the plan, and the no that is kept until something changes
int kernel = 0;
void HdrNo()
{
    if (!pm_env("PUSHMPC_DATA_DIR")) { std::printf("NOT RUN: the stored no needs the runner's own data folder (scripts/run-tests.py)\n"); CHECK(false, "no data folder of the test's own"); return; }
    static pmk::ScreenHdr screen; bool own = true; screen.says = 1; screen.peak = 800; screen.at = { 0, 77 }; screen.id = "abc at 0-11-1"; screen.driver = "nvidia-drm 610.1"; screen.why = "a test's";
    constexpr int W = 320, H = 180; const int row = ks::kKodi_sdrToHdr.row;
    const auto plan = [&](Film& f, int asked) { f.in.screen.own = own; f.in.screen.ask = [] { return screen; }; f.in.screen.on = [](const pmvs::DrmAt&) { return kernel; }; f.in.settings.saved[row] = asked; f.in.plan.prepared = false; PlanPrepare(&f.in); return f.in.plan.cfg; };
    const auto says = [&](int asked) { Film f(W, H, 8, 2, "CPU"); const pmk::EngineCfg c = plan(f, asked); return std::pair(c.screenHdr, c.sdrToHdr); };
    const auto play = [&](int asked, std::vector<int> on) { Film f(W, H, 8, 2, "CPU"); plan(f, asked); if (!TellHdr(f, 0)) return false; int i = 0; for (const int v : on) { kernel = v; for (int n = 0; n < 6; ++n, ++i) { f.Next(Clean(i % 20, W, H, false).data(), i, i * kStep); Sleep(100); } } const bool back = HdrToTell(&f.in); HdrOver(&f.sys); return back; };
    CHECK(says(-1) == std::pair(1, -1) && says(1) == std::pair(1, 1) && says(0) == std::pair(1, 0), "the screen and the switch reach the engine");
    CHECK(!play(-1, { 0, 1, 1, 1 }) && says(-1).first == 1, "it came on after a moment: it stays, and nothing is kept");
    CHECK(play(-1, { 1, 0, 0, 0 }) && says(-1).first == 1, "it went off in the film: this film goes back, nothing is kept");
    CHECK(play(-1, { 0, 0, 0 }) && says(-1).first == 0, "it never came on: the film goes back, and the next one does not try");
    CHECK(says(1).first == 1, "On tries again");
    for (std::string* const x : { &screen.id, &screen.driver }) { const std::string was = std::exchange(*x, *x + "x"); CHECK(says(-1).first == 1, "another %s tries again", x == &screen.id ? "screen" : "driver"); *x = was; }
    CHECK(says(-1).first == 0 && !play(1, { 1 }) && says(-1).first == 1, "On, and it came on: the no is gone");
    screen.says = -1; CHECK(says(-1) == std::pair(-1, -1), "cannot tell stays cannot tell"); screen.says = 1;
    // Windows' HDR is on before a film: switched off while it plays, or just as it begins, this one goes back, and the next one tries again
    { const pmk::ScreenHdr was = std::exchange(screen, pmk::WindowsScreen(true, true, 800, 400)); const bool stays = !play(-1, { 1, 1, 1 }), goes = play(-1, { 1, 0, 0, 0 }), first = play(-1, { 0, 0, 0 });
      CHECK(stays && goes && first && says(-1).first == 1, "Windows' HDR: it stays on, and the film in HDR %d; it goes off, and the film goes back %d, from the first picture on %d", stays, goes, first); screen = was; }
    // ... by the one reader (windows_screen.h), over a Windows of the test's own: what it says, then switched off while HDR goes out; and one whose call does not come back holds nobody
    { static std::atomic<bool> on; on = true; pm::DisplayIo io = pmk::WindowsScreenReader::Io(); io.look = [](HWND) { pm::ScreenLook l; l.mon = reinterpret_cast<HMONITOR>(uintptr_t(1)); l.d.hdrRead = true; l.d.hdr = on; return l; }; io.light = [](HMONITOR) { pm::display::OutputLuminance l; l.peakNits = 700; l.fullFrameNits = 300; return l; };
      pmk::WindowsScreenReader reads(io); const pmk::ScreenHdr is = reads.Plan(nullptr); const auto until = [&](int v) { for (const double t0 = pm::MonoS(); pm::MonoS() - t0 < 20;) { if (reads.On() == v) return true; Sleep(5); } return false; }; const bool lit = until(1); on = false; const bool dark = until(0); const pmk::ScreenHdr then = reads.Plan(nullptr);
      CHECK(is.says == 1 && is.steady && is.peak == 700 && is.full == 300 && lit && dark && then.says == 0 && !then.peak, "Windows' screen: says %d, %.0f and %.0f cd/m2; on while it plays %d, switched off %d, then says %d", is.says, is.peak, is.full, lit, dark, then.says); }
    // ... and nobody asks Windows any more once HDR ended in the film, until a plan asks again
    { static std::atomic<int> looks; looks = 0; pm::DisplayIo io = pmk::WindowsScreenReader::Io(); io.look = [](HWND) { ++looks; pm::ScreenLook l; l.mon = reinterpret_cast<HMONITOR>(uintptr_t(1)); l.d.hdrRead = l.d.hdr = true; return l; }; io.light = [](HMONITOR) { return pm::display::OutputLuminance{}; };
      Film f(W, H, 8, 1, "CPU"); pmk::WindowsScreenReader reads(io); f.in.screen.rest = [&] { reads.Rest(); }; const auto during = [&](int n) { const int was = looks; Sleep(DWORD(n * pm::display::kLookEveryMs)); return looks - was; };
      const int before = reads.Plan(nullptr).says; (void)reads.On(); const int runs = during(8); HdrLeave(&f.in, "planted: HDR ends"); (void)during(1); const int rests = during(8), again = reads.Plan(nullptr).says;
      CHECK(before == 1 && runs > 1 && !rests && again == 1, "Windows is asked %d times while HDR goes out, %d times once it has ended; a plan before it says %d, behind it %d", runs, rests, before, again); }
    { struct Gate { std::mutex lock; std::condition_variable open; bool stands = true; int in = 0, out = 0; }; const auto gate = std::make_shared<Gate>(); pm::DisplayIo io = pmk::WindowsScreenReader::Io();
      io.look = [gate](HWND) { std::unique_lock<std::mutex> lk(gate->lock); ++gate->in; gate->open.wait(lk, [&] { return !gate->stands; }); ++gate->out; gate->open.notify_all(); return pm::ScreenLook{}; };
      const double most = std::chrono::duration<double>(pmk::WindowsScreenReader::kPatience).count(); double first = 0, second = 0, end = 0; pmk::ScreenHdr is, again; int while_ = 0;
      { pmk::WindowsScreenReader reads(io); double t = pm::MonoS(); is = reads.Plan(nullptr); first = pm::MonoS() - t; t = pm::MonoS(); again = reads.Plan(nullptr); while_ = reads.On(); second = pm::MonoS() - t; end = pm::MonoS(); } end = pm::MonoS() - end;
      bool back; { std::unique_lock<std::mutex> lk(gate->lock); gate->stands = false; gate->open.notify_all(); back = gate->open.wait_for(lk, std::chrono::seconds(20), [&] { return gate->out == 1; }); }
      CHECK(is.says == -1 && again.says == -1 && while_ == -1 && !is.steady && first >= most - 0.1 && first < 2 * most && second < 1 && end < 1 && back && gate->in == 1, "a call of Windows' that stands: says %d and %d, held for %.1f s, then %.1f and at the end %.1f s, asked %d times, back %d", is.says, again.says, first, second, end, gate->in, back); }
    // PushMPC's own row, for all players. Where the add-on has no setting of its own (Windows): the word itself
    own = false; for (const auto& [word, is] : { std::pair{ L"On", 1 }, std::pair{ L"Off", 0 }, std::pair{ L"Auto", -1 } }) CHECK(pm::test::SeedSetting(ks::kRow_sdrToHdr, word) && says(-1) == std::pair(1, is), "no setting of the add-on's: PushMPC's %ls is the word", word); own = true;
    // ... and where it has one: its Off counts here, its On is no more than Auto
    CHECK(pm::test::SeedSetting(ks::kRow_sdrToHdr, L"On"), "store SdrToHdr"); screen.says = -1; CHECK(says(-1) == std::pair(-1, -1) && says(1) == std::pair(-1, 1), "PushMPC's On switches nothing on where nobody can tell, Kodi's own does"); screen.says = 1;
    CHECK(says(-1).second == -1 && play(-1, { 0, 0, 0 }) && says(-1).first == 0, "PushMPC's On does not try again where it never came on");
    CHECK(pm::test::SeedSetting(ks::kRow_sdrToHdr, L"Off") && says(-1).second == 0 && says(1).second == 1, "PushMPC's Off counts, Kodi's own On goes before it"); CHECK(pm::test::SeedSetting(ks::kRow_sdrToHdr, L"Auto"), "store SdrToHdr");
    { Film f(W, H, 8, 2, "CPU"); plan(f, -1); HdrPlays(&f.sys); CHECK(plan(f, 1).sdrToHdr == 0, "a film told as ordinary stays so when it is switched on"); HdrOver(&f.sys); }
}

// the film after one that a call of still stands: that engine is not opened. The app hears why, beside the engine that plays in its place, or as the reason where none does; and nothing of it once the call is back
void NextFilm()
{
    constexpr int W = 320, H = 180; { const Film f(W, H, 8, 1); if (!Eng(&f.sys) || !Eng(&f.sys)->IsGpu()) return Skipped("no Vulkan engine"); }
    const std::string away = pm::live::LackText(pm::live::EngineAway()) + "|"; std::string none, beside, back; std::vector<std::string> heard; bool opened = false, cpu = false, gpu = false;
    pm::EnginesAway::Goes(pmk::kVulkanName);
    { const Film f(W, H, 8, 1); opened = Eng(&f.sys) != nullptr; none = Recorded(); }
    { Film f(W, H, 8, 2, "CPU"); pmk::EngineCfg c = f.in.plan.cfg; c.backend = 0; std::string why; const auto lacks = std::exchange(c.lacks, [&](const pm::live::Lack& l) { heard.push_back(pm::live::LackText(l)); f.in.plan.live.Lacks(l); }); const auto e = pmk::OpenEngine(c, EngineLeft(&f.in), why); cpu = lacks && e && !e->IsGpu(); beside = Recorded(); }
    pm::EnginesAway::Back(pmk::kVulkanName);
    { const Film f(W, H, 8, 2); gpu = Eng(&f.sys) && Eng(&f.sys)->IsGpu(); back = Recorded(); }
    std::printf("  the next film: '%s', beside another engine '%s', then '%s'\n", none.c_str(), beside.c_str(), back.c_str());
    CHECK(!opened && none == "off: " + pm::live::Plain(pm::live::kLeft) + away, "the next film, no other engine: opened %d, the app hears '%s'", opened, none.c_str());
    CHECK(cpu && heard.size() == 1 && beside.find("CPU engine") != beside.npos && beside.ends_with(away) && beside.find("off: ") == beside.npos, "the next film beside another engine: %d, said %zu times, the app hears '%s'", cpu, heard.size(), beside.c_str());
    CHECK(gpu && back.find(away) == back.npos && back.find("off: ") == back.npos, "the call is back: the film has it %d, the app hears '%s'", gpu, back.c_str());
    // the film's engine takes longer to end than anybody waits for it: the log says so once, and the next film waits for that end and has the engine
    static std::mutex lock; static std::condition_variable on; static bool holds; holds = true; static const pm::TestStands stands{ [](const char*, const char* call) { if (std::strcmp(call, "close")) return; std::unique_lock<std::mutex> lk(lock); on.wait(lk, [] { return !holds; }); } };
    pm::testStands = &stands; const Heard said; double t = pm::MonoS(); { Film f(W, H, 8, 1); for (int i = 0; i < 5; ++i) f.Next(Clean(i, W, H, false).data(), i, i * kStep); t = pm::MonoS(); } const double held = pm::MonoS() - t; const bool late = pm::EnginesAway::OnlyEnds(pmk::kVulkanName, 20000);
    std::thread over([] { Sleep(1000); const std::lock_guard<std::mutex> lk(lock); holds = false; on.notify_all(); }); t = pm::MonoS(); { const Film f(W, H, 8, 2); gpu = Eng(&f.sys) && Eng(&f.sys)->IsGpu(); } const double waited = pm::MonoS() - t; over.join(); pm::testStands = nullptr;
    std::printf("  an end that is late: held for %.1f s, the next film opens after %.1f s\n", held, waited);
    CHECK(late && gpu && held < 12 && waited > 0.5 && waited < 12 && said.times("the engine's end is left to itself (close has not come back for ") == 1, "an end that is late: left %d after %.1f s, the next film has the engine %d after %.1f s, said %d times", late, held, gpu, waited, said.times("the engine's end is left to itself"));
}

int main(int argc, char** argv)
{
    // the engines here are our own. A setting changed in mid-film is read anew with Kodi's defaults, so that plan asks for PushMPC's core first: there is none for it, whatever is installed or built on this PC (CoreDir takes this folder before any other)
    SetEnvironmentVariableW(L"PUSHMPC_CORE_DIR", pm::DataPath(L"no-core-here").c_str());
    if (argc == 6) {
        const gs::Scene scene(std::atoi(argv[1]), std::atoi(argv[2]), pm::grain::StorageOf(uint32_t(std::atoi(argv[3]))), std::atof(argv[4])); std::string said; const auto j = Truth(scene, std::atoi(argv[5]), 8, said);
        std::printf("%s%s\n", j.text().c_str(), said.c_str()); return j.ok() && said.empty() ? 0 : 1; }
    if (argc == 2) { for (const int x : { 1, 2, 4 }) { int refused = 0; std::string said; uint64_t all = 0; const auto a = Play(false, x, refused, said); for (const Shown& s : a) all = (all ^ s.hash ^ uint64_t(s.pts)) * 1099511628211ull; std::printf("HASH kodi x%d %zu pictures %016llx\n", x, a.size(), (unsigned long long)all); } return 0; }
    const auto part = [&](const char* word) { return argc == 3 && !std::strcmp(argv[1], word) && !std::strcmp(argv[2], "late"); };   // the runner's: --module late, or --but late
    if (!part("--module")) {
    Between();   // first: no other film has measured anything yet
    for (const char* engine : { "GPU", "CPU" }) SameFilm(engine);
    TruthSet();
    Back();
    StaysOnCard();
    Alone();
    Areas();
    Seen("GPU"); Seen("CPU"); SeenStoodIn();
    Speeds();
    AnimeStays(); NoDecoder(); Begins(); Names(); Links(); Drains(); DeviceStands();
    }
    if (!part("--but")) {   // HDR, films that fall behind and engines that stand: most of it waits for the clock
    HdrOut(); HdrNo(); HdrOwn(); GrainAndHdr();
    NextFilm();
    StandsInFilm(4, "it stands in a push"); StandsInFilm(5, "it stands in a made picture");
    StandsOnDevice(11, "it stands as it takes a picture"); StandsOnDevice(9, "it stands in one of the film's pictures"); StandsOnDevice(10, "it stands in a made one"); StandsOnDevice(11, "it stands, and no key picture comes", false);
    }
    CHECK(!GetModuleHandleW(L"pushcore.dll"), "a core was loaded in this test");
    if (fails) std::printf("kodi_film_test: %d of %d checks FAILED\n", fails, checks); else std::printf("kodi_film_test: all %d checks passed\n", checks);
    return fails ? 1 : 0;
}
