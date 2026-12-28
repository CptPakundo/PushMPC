// kodi_film_test (Windows): a film through the Kodi add-on's own sources (routes/kodi/src) on the stand-in of Kodi's API (tests/kodistub) and the Vulkan engine, then the processor's: decoded
// pictures go in as FFmpeg's decoder hands them over, and what Kodi would show is read out of its frame buffers, with its time.
//   Film grain removal: the same film with it and without gives the same pictures at the same times, byte for byte while the film is clean (start, a seek, a gap, a pause,
// a cut, held drawings, the end); the drawn truth set (tests/support/grain_scene.h) through the decoder, also where nothing else is asked of the engine.
//   --tool: kodi_film_test <width> <height> <bits> <grain> <x>: the truth set in another size; kodi_film_test hash: the outputs' hashes without removal, to hold two builds side by side
#include "../../routes/kodi/src/adapter.h"
#include "../../routes/kodi/src/engine/bounded_engine.h"
#include "../../platform/store/setting_seed.h"
#include "../support/grain_film.h"
#include "../support/grain_laid.h"
#include "../support/grain_scene.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <condition_variable>
extern "C" {
#include <libavutil/opt.h>
}
#include <deque>
#include <tuple>

using namespace pmkodi; namespace gs = grain_scene;

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

namespace {
constexpr double kFps = 1;   // slow enough that no PC is late for it, whatever else it does: a late film gives made pictures up
constexpr int64_t kStep = int64_t(1e6 / kFps);

struct Shown { int64_t pts; bool real; std::vector<uint8_t> luma, colour; uint64_t hash; bool operator==(const Shown& o) const { return pts == o.pts && real == o.real && hash == o.hash; } };
uint64_t Hash(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) { uint64_t h = 14695981039346656037ull; for (const auto* v : { &a, &b }) for (const uint8_t x : *v) h = (h ^ x) * 1099511628211ull; return h; }

// a row for the Vulkan engine where there is none
void Skipped(const std::string& why) { std::printf("skipped: %s\n", why.c_str()); CHECK(!pm_env("PM_REQUIRE_GPU"), "a Vulkan engine is required here"); }

std::vector<uint8_t> given;   // Kodi's frame buffer
bool Give(VIDEOCODEC_PICTURE& p) { given.assign(p.decodedDataSize, 0); p.decodedData = given.data(); return true; }

bool Set(bool on) { return pm::test::SeedSetting(ks::kRow_grainRemoval, on ? L"On" : L"Off"); }

// the add-on with one film open, as Kodi has it: the plan at its open, then a decoder that takes its engine. x: the multiplier (1: nothing is added)
struct Film {
    int w, h, bits; InputSys in; CodecSys sys; kodi::addon::CInstanceVideoCodec kodi{ {} }; AVFormatContext* fmt = avformat_alloc_context(); AVFrame *frame = av_frame_alloc(), *sw = av_frame_alloc(); std::vector<Shown> out; int refused = 0;
    Film(int W, int H, int bits_, int x, const char* engine = "GPU", bool larger = false, double fps = kFps) : w(W), h(H), bits(bits_)   // x 0: Auto
    {
        kodi::addon::CInstanceVideoCodec::give = Give;
        AVStream* st = avformat_new_stream(fmt, nullptr); AVCodecParameters* p = st->codecpar;
        p->codec_type = AVMEDIA_TYPE_VIDEO; p->codec_id = AV_CODEC_ID_H264; p->format = bits > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P; p->width = w; p->height = h; p->color_range = AVCOL_RANGE_MPEG;
        st->avg_frame_rate = { int(fps), 1 };
        in.settings.saved[ks::kKodi_kodiEngine.row] = engine[0] == 'G' ? Value(ks::kKodi_kodiEngine, "GPU") : Value(ks::kKodi_kodiEngine, "CPU");
        in.settings.saved[ks::kKodi_smoother.row] = x > 1 ? x : x ? Value(ks::kKodi_smoother, "Off") : Value(ks::kKodi_smoother, "Auto");
        in.file.fmt = fmt; in.file.videoIndex = 0; in.plan.decode = true; in.plan.fps = fps; in.plan.bits = bits; if (larger) in.settings.saved[ks::kKodi_kodiUpscale.row] = Value(ks::kKodi_kodiUpscale, "NIS"); PlanScreen(&in, larger ? 2 * w : w, larger ? 2 * h : h);
        PlanPrepare(&in); sys.in = &in; sys.kodi = &kodi; if (in.plan.engine) EngineOpen(&sys);
    }
    ~Film() { PicsClose(&sys); IoClose(&sys); in.file.fmt = nullptr; av_frame_free(&frame); av_frame_free(&sw); avformat_free_context(fmt); }
    size_t bytes() const { return bits > 8 ? 2 : 1; }
    // the truth set's strengths in the place of measured ones: the stage opened as the decoder opens it (frames.cpp GrainOn), which knows its output's size only from its first picture on
    void Pin(const gs::Scene& scene)
    {
        pm::grain::Wish wish = Eng(&sys)->Grain(); if (!wish.on) return;
        sys.frames.grainFor = { true, wish.back, wish.strength, w, h, bits, wish.back ? Eng(&sys) : nullptr, wish.back ? std::max(w, Eng(&sys)->OutWidth()) : 0, wish.back ? std::max(h, Eng(&sys)->OutHeight()) : 0 }; wish.levels.emplace(); gs::Scene::levels(scene.grain(), wish.levels->data()); wish.across = scene.taps().likes().across1; wish.down = scene.taps().likes().down1;
        pmvs::gpu::OpenGrainStage(sys.frames.grain, uint32_t(w), uint32_t(h), pm::grain::StorageOf(uint32_t(bits)), { w, h }, wish);
    }
    void Take()
    {
        for (Out o; QueueTake(&sys, o);) {
            VIDEOCODEC_PICTURE p; if (Emit(&sys, p, o) != VC_PICTURE) { ++refused; continue; }
            Shown s{ p.pts, o.slot.real, {}, {}, 0 }; const int w = int(p.width), h = int(p.height);
            if (p.videoFormat == VIDEOCODEC_FORMAT_NV12) {   // Kodi 22's 8 bits: the colour's two in turn
                for (int i = 0; i < kPlanes; ++i) for (int y = 0; y < (i ? h / 2 : h); ++y) for (int x = 0; x < (i ? w / 2 : w); ++x) (i ? s.colour : s.luma).push_back((p.decodedData + p.planeOffsets[i ? 1 : 0] + size_t(y) * p.stride[i ? 1 : 0])[i ? 2 * x + i - 1 : x]);
            } else if (p.videoFormat == VIDEOCODEC_FORMAT_P010) {   // ... its 10 bits: the high ones
                for (int i = 0; i < kPlanes; ++i) for (int y = 0; y < (i ? h / 2 : h); ++y) for (int x = 0; x < (i ? w / 2 : w); ++x) {
                    const uint16_t v = uint16_t(reinterpret_cast<const uint16_t*>(p.decodedData + p.planeOffsets[i ? 1 : 0] + size_t(y) * p.stride[i ? 1 : 0])[i ? 2 * x + i - 1 : x] >> 6);
                    auto& to = i ? s.colour : s.luma; to.push_back(uint8_t(v)); to.push_back(uint8_t(v >> 8)); }
            } else for (int i = 0; i < kPlanes; ++i) { const size_t row = size_t(i ? w / 2 : w) * bytes(); auto& to = i ? s.colour : s.luma;
                for (int y = 0; y < (i ? h / 2 : h); ++y) { const uint8_t* from = p.decodedData + p.planeOffsets[i] + size_t(y) * p.stride[i]; to.insert(to.end(), from, from + row); } }
            s.hash = Hash(s.luma, s.colour); out.push_back(std::move(s)); }
    }
    // luma: rows as long as the picture is wide; the colour is its own in every picture
    void Next(const uint8_t* luma, int colour, int64_t pts)
    {
        av_frame_unref(frame); frame->format = bits > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P; frame->width = w; frame->height = h; av_frame_get_buffer(frame, 0);
        for (int y = 0; y < h; ++y) std::memcpy(frame->data[0] + ptrdiff_t(y) * frame->linesize[0], luma + size_t(y) * size_t(w) * bytes(), size_t(w) * bytes());
        for (int i = 1; i < 3; ++i) for (int y = 0; y < h / 2; ++y) { uint8_t* row = frame->data[i] + ptrdiff_t(y) * frame->linesize[i];
            for (int x = 0; x < w / 2; ++x) { const int v = 100 + (x / 8 + y / 8 + colour * 3 + i) % 50; if (bits > 8) reinterpret_cast<uint16_t*>(row)[x] = uint16_t(v * 4); else row[x] = uint8_t(v); } }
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
    std::string Describe() const override { return "one that stands"; } std::vector<std::string> Names() const override { return { "before it", pmk::kCpuName }; } bool IsGpu() const override { return false; } int OutWidth() const override { return w; } int OutHeight() const override { return h; }
    bool Push(const pm_yuv& s, bool follows, bool, std::string&) override { const bool late = Stand(); volatile uint8_t sum = 0; for (int y = 0; y < h; ++y) sum = uint8_t(sum + s.data[0][ptrdiff_t(y) * s.stride[0]]); have = follows && !late; return true; }
    bool HavePair() const override { return have; } bool PairIsCut() const override { return false; } bool Real(bool, const pm_yuv_out&, std::string&) override { return false; } void Forget() override { have = false; }
    bool Generate(float, const pm_yuv_out& o, std::string&) override { const uint8_t v = Stand() ? 255 : 77; for (int y = 0; y < h; ++y) std::memset(o.data[0] + ptrdiff_t(y) * o.stride[0], v, size_t(w)); return true; }
    pmk::EngineStats Stats() const override { return {}; } int DecideK(int, double, double, std::string&) override { return 2; }
};
void StandsInFilm(int at, const char* what)
{
    constexpr int W = 320, H = 180, kPictures = 8; CHECK(Set(false), "store GrainRemoval"); Film f(W, H, 8, 2, "CPU"); if (!Eng(&f.sys)) { CHECK(false, "the film does not open"); return; }
    static std::vector<std::vector<uint8_t>> buffers; buffers.clear(); buffers.reserve(256); kodi::addon::CInstanceVideoCodec::give = [](VIDEOCODEC_PICTURE& p) { buffers.emplace_back(p.decodedDataSize, uint8_t(0)); p.decodedData = buffers.back().data(); return true; };   // each its own: a late writer is seen
    const auto of = std::make_shared<Standing::Of>(); of->at = at;
    SwapEngine(&f.sys, std::make_unique<pmk::BoundedEngine>(std::make_unique<Standing>(of, W, H), 1000.0, 600.0), f.sys.io.cfg);
    double longest = 0; for (int i = 0; i < kPictures; ++i) { const double from = pm::MonoMs(); f.Next(Clean(i, W, H, false).data(), i, i * kStep); if (!i) of->planes = f.sys.pics.lent; longest = std::max(longest, pm::MonoMs() - from); }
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
    constexpr int W = 320, H = 176, kFew = 26, kMany = 1540, kOff = 4; const int kPictures = keys ? kFew : kMany; CHECK(Set(false), "store GrainRemoval"); Film f(W, H, 8, 2, "CPU"); if (!Eng(&f.sys)) { CHECK(false, "the film does not open"); return; }
    const auto packets = Packets(W, H, kFew, f.fmt->streams[0]->codecpar, keys); if (int(packets.size()) != (keys ? kFew : kFew - (kFew + kGop - 1) / kGop)) { std::printf("NOT EXERCISED: this FFmpeg writes no MPEG-2\n"); return; }
    static std::vector<std::vector<uint8_t>> buffers; buffers.clear(); buffers.reserve(256); kodi::addon::CInstanceVideoCodec::give = [](VIDEOCODEC_PICTURE& p) { buffers.emplace_back(p.decodedDataSize, uint8_t(0)); p.decodedData = buffers.back().data(); return true; };
    OptionsRead(&f.in);   // as at a film's open: else the first look finds them changed, and another engine opens in the place of the one that stands
    _putenv_s("PUSHMPC_NO_HWDEC", "1");   // the ordinary decoder in memory: opening one on this PC's card takes as long as the card is busy, and is no part of this
    const auto of = std::make_shared<Standing::Of>(); of->at = at; auto hw = std::make_shared<Hardware>(W, H); const std::weak_ptr<Hardware> decoder = hw; f.sys.dec.pictures = std::move(hw);
    SwapEngine(&f.sys, std::make_unique<pmk::BoundedEngine>(std::make_unique<OnDevice>(of, W, H), 1000.0, 600.0), f.sys.io.cfg);
    struct Got { int64_t pts; int light; }; std::vector<Got> got; double longest = 0; bool ended = false;
    const auto take = [&](bool drain) { for (;;) { VIDEOCODEC_PICTURE p{}; p.flags = drain ? VIDEOCODEC_PICTURE_FLAG_DRAIN : 0; const double from = pm::MonoMs(); const auto r = DecoderPicture(&f.sys, p); longest = std::max(longest, pm::MonoMs() - from); if (r != VC_PICTURE) { ended = r == VC_EOF; return; }
        const uint8_t* const y = p.decodedData + p.planeOffsets[0]; long sum = 0; for (int i = 0; i < H; ++i) for (int x = 0; x < W; ++x) sum += y[size_t(i) * p.stride[0] + size_t(x)]; got.push_back({ int64_t(p.pts), int(sum / (W * H)) }); } };
    for (int i = 0; i < kPictures; ++i) { DEMUX_PACKET p{}; std::vector<uint8_t> bytes = packets[size_t(i) % packets.size()]; p.pData = bytes.data(); p.iSize = int(bytes.size()) - AV_INPUT_BUFFER_PADDING_SIZE; p.pts = p.dts = double(i * kStep); while (!DecoderSend(&f.sys, p)) take(false); take(false); }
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
}  // namespace

int main(int argc, char** argv)
{
    if (argc == 6) {
        const gs::Scene scene(std::atoi(argv[1]), std::atoi(argv[2]), pm::grain::StorageOf(uint32_t(std::atoi(argv[3]))), std::atof(argv[4])); std::string said; const auto j = Truth(scene, std::atoi(argv[5]), 8, said);
        std::printf("%s%s\n", j.text().c_str(), said.c_str()); return j.ok() && said.empty() ? 0 : 1; }
    if (argc == 2) { for (const int x : { 1, 2, 4 }) { int refused = 0; std::string said; uint64_t all = 0; const auto a = Play(false, x, refused, said); for (const Shown& s : a) all = (all ^ s.hash ^ uint64_t(s.pts)) * 1099511628211ull; std::printf("HASH kodi x%d %zu pictures %016llx\n", x, a.size(), (unsigned long long)all); } return 0; }
    for (const char* engine : { "GPU", "CPU" }) SameFilm(engine);
    TruthSet();
    Back();
    Alone();
    Areas();
    Speeds();
    StandsInFilm(4, "it stands in a push"); StandsInFilm(5, "it stands in a made picture");
    StandsOnDevice(9, "it stands as it takes a picture"); StandsOnDevice(10, "it stands in one of the film's pictures"); StandsOnDevice(11, "it stands in a made one"); StandsOnDevice(9, "it stands, and no key picture comes", false);
    if (fails) std::printf("kodi_film_test: %d of %d checks FAILED\n", fails, checks); else std::printf("kodi_film_test: all %d checks passed\n", checks);
    return fails ? 1 : 0;
}
