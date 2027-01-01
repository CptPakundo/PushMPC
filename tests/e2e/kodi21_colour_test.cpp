// kodi21_colour_test (Windows): the Kodi add-on's own sources (routes/kodi/src) built as for Kodi 21, on the stand-in of Kodi's API (tests/kodistub). That Kodi hears no word of
// the colours of an add-on's pictures: it takes each for limited range, and for BT.601 up to 1024 x 599, for BT.709 above (its YUV2RGBShader*.cpp, WinVideoFilter.cpp SetColParams,
// behind AddonVideoCodec.cpp, 21.2). So each picture is read here as that Kodi reads it and has to show the colours of the film: the film's own pictures and the made ones, at the
// film's size and enlarged, on the processor and on the card.
#include "../../routes/kodi/src/adapter.h"
#include "../../routes/kodi/src/windows_screen.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static_assert(!PM_KODI22);
using namespace pmkodi;

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

namespace {
constexpr double kColours[][3] = { { 0.1, 0.1, 0.1 }, { 0.9, 0.9, 0.9 }, { 0.75, 0.2, 0.2 }, { 0.2, 0.65, 0.3 }, { 0.25, 0.3, 0.75 }, { 0.85, 0.65, 0.5 } };   // the last: skin
constexpr int kFields = int(std::size(kColours));
int FieldAt(int x, int w) { return x * kFields / w; }

std::vector<uint8_t> given;   // Kodi's frame buffer
bool Give(VIDEOCODEC_PICTURE& p) { given.assign(p.decodedDataSize, 0); p.decodedData = given.data(); return true; }

struct Case { const char* name; int w, h, matrix, range, bits; const char* engine; const char* upscale; bool anew; };   // anew: its pictures are written in another matrix or range than the file's

struct Film {
    const Case& c; InputSys in; CodecSys sys; kodi::addon::CInstanceVideoCodec kodi{ {} }; AVFormatContext* fmt = avformat_alloc_context(); AVFrame *frame = av_frame_alloc(), *sw = av_frame_alloc();
    std::vector<int> file[3];   // the last decoded picture's samples: the add-on gives the frame itself back
    int real = 0, made = 0, outW = 0, outH = 0; double worst = 0; bool same = true; bool plays = false;
    explicit Film(const Case& of) : c(of)
    {
        kodi::addon::CInstanceVideoCodec::give = Give;
        AVStream* st = avformat_new_stream(fmt, nullptr); AVCodecParameters* p = st->codecpar;
        p->codec_type = AVMEDIA_TYPE_VIDEO; p->codec_id = AV_CODEC_ID_H264; p->format = Format(); p->width = c.w; p->height = c.h; p->color_range = AVColorRange(c.range); p->color_space = AVColorSpace(c.matrix); st->avg_frame_rate = { 1, 1 };
        p->color_trc = AVCOL_TRC_BT709;
        in.settings.saved[ks::kKodi_kodiEngine.row] = c.engine[0] == 'G' ? Value(ks::kKodi_kodiEngine, "GPU") : Value(ks::kKodi_kodiEngine, "CPU"); in.settings.saved[ks::kKodi_smoother.row] = 2;
        in.settings.saved[ks::kKodi_kodiUpscale.row] = c.upscale[0] == 'X' ? Value(ks::kKodi_kodiUpscale, "X2") : c.upscale[0] == 'N' ? Value(ks::kKodi_kodiUpscale, "NIS") : Value(ks::kKodi_kodiUpscale, "Kodi");
        in.file.fmt = fmt; in.file.videoIndex = 0; in.plan.decode = true; in.plan.fps = 1; in.plan.bits = c.bits; PlanScreen(&in, 2 * c.w, 2 * c.h);
        in.screen.ask = [] { return pmk::ScreenHdr{}; }; in.screen.own = true;
        ColourMeasure(&in, st, c.bits); PlanPrepare(&in); sys.in = &in; sys.kodi = &kodi; if ((plays = in.plan.engine != nullptr)) EngineOpen(&sys);
    }
    ~Film() { PicsClose(&sys); IoClose(&sys); in.file.fmt = nullptr; av_frame_free(&frame); av_frame_free(&sw); avformat_free_context(fmt); }
    AVPixelFormat Format() const { return c.bits > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P; }
    int Sample(const uint8_t* row, int x) const { return c.bits > 8 ? reinterpret_cast<const uint16_t*>(row)[x] : row[x]; }
    // the film's colours in its own matrix: one that names none has Kodi's own for its size. Its upper quarter changes, so that no picture counts as held; the rest is looked at
    void Next(int n)
    {
        const int matrix = c.matrix != 2 ? c.matrix : c.w > 1024 || c.h >= 600 ? 1 : 6; const pm::LumaShare s = pm::LumaShareOf(matrix); const pm::ChromaShare h = pm::ChromaShareOf(matrix); const pm::YuvCodes codes = pm::CodesOf(c.range, c.bits);
        av_frame_unref(frame); frame->format = Format(); frame->width = c.w; frame->height = c.h; av_frame_get_buffer(frame, 0);
        for (int i = 0; i < kPlanes; ++i) file[i].clear();
        for (int i = 0; i < kPlanes; ++i) for (int y = 0; y < (i ? c.h / 2 : c.h); ++y) for (int x = 0; x < (i ? c.w / 2 : c.w); ++x) {
            const double* k = kColours[(FieldAt(x, i ? c.w / 2 : c.w) + (y < (i ? c.h / 2 : c.h) / 4 ? n : 0)) % kFields]; const double l = s.r * k[0] + (1.0 - s.r - s.b) * k[1] + s.b * k[2];
            const int v = int(std::lround(i == 0 ? codes.black + codes.luma * l : codes.mid + codes.chroma * (i == 1 ? (k[2] - l) / h.bu : (k[0] - l) / h.rv)));
            uint8_t* row = frame->data[i] + ptrdiff_t(y) * frame->linesize[i]; if (c.bits > 8) reinterpret_cast<uint16_t*>(row)[x] = uint16_t(v); else row[x] = uint8_t(v);
            file[i].push_back(v);
        }
        frame->pts = frame->best_effort_timestamp = int64_t(n) * 1000000; OnFrame(&sys, frame, sw); Take();
    }
    void Take()
    {
        for (Out o; QueueTake(&sys, o);) {
            VIDEOCODEC_PICTURE p; if (Emit(&sys, p, o) != VC_PICTURE) continue;
            ++(o.slot.real ? real : made); outW = int(p.width); outH = int(p.height);
            const auto at = [&](int i, int x, int y) { return Sample(p.decodedData + p.planeOffsets[i] + size_t(y) * p.stride[i], x); };
            // as Kodi 21 reads it
            const pm::ChromaShare h = pm::ChromaShareOf(outW > 1024 || outH >= 600 ? 1 : 6); const pm::YuvCodes codes = pm::CodesOf(pm::YuvColour::kLimited, c.bits);
            for (int f = 0; f < kFields; ++f) {
                const int x = (2 * f + 1) * outW / (2 * kFields) & ~1, y = outH / 2 & ~1; const double l = (at(0, x, y) - codes.black) / codes.luma, u = (at(1, x / 2, y / 2) - codes.mid) / codes.chroma, v = (at(2, x / 2, y / 2) - codes.mid) / codes.chroma;
                const double seen[3] = { l + h.rv * v, l + h.gu * u + h.gv * v, l + h.bu * u };
                for (int i = 0; i < 3; ++i) worst = std::max(worst, std::fabs(seen[i] - kColours[f][i]) * 255);
            }
            if (o.slot.real && outW == c.w && outH == c.h)   // at the film's size its own picture: byte for byte, or written anew
                for (int i = 0; i < kPlanes; ++i) for (int yy = (i ? outH / 2 : outH) / 4; yy < (i ? outH / 2 : outH); ++yy) for (int xx = 0; xx < (i ? outW / 2 : outW); ++xx) same = same && at(i, xx, yy) == file[i][size_t(yy) * size_t(i ? outW / 2 : outW) + size_t(xx)];
        }
    }
};
}  // namespace

int main(int argc, char**)
{
    SetEnvironmentVariableW(L"PUSHMPC_CORE_DIR", pm::DataPath(L"no-core-here").c_str());   // the engines here are our own, whatever is installed on this PC
    if (argc > 1) kodi::LogTo() = [](ADDON_LOG, const std::string& s) { std::printf("  %s\n", s.c_str()); std::fflush(stdout); };   // any word: the add-on's log
    const Case cases[] = {
        { "SD without names, enlarged", 720, 480, 2, 1, 8, "CPU", "X2", true }, { "SD named BT.601, enlarged", 720, 576, 6, 1, 8, "CPU", "X2", true }, { "SD named BT.601 by its other number, 10 bit, enlarged", 720, 576, 5, 1, 10, "CPU", "X2", true },
        { "SD in full range, enlarged", 720, 480, 6, 2, 8, "CPU", "X2", true }, { "SD named BT.709, enlarged", 720, 480, 1, 1, 8, "CPU", "X2", false }, { "SD that stays under the size, enlarged", 480, 270, 6, 1, 8, "CPU", "X2", false },
        { "SD without names at its size", 720, 480, 2, 1, 8, "CPU", "Kodi", false }, { "SD named BT.601 at its size", 720, 576, 6, 1, 8, "CPU", "Kodi", false }, { "HD without names", 1280, 720, 2, 1, 8, "CPU", "Kodi", false },
        { "HD named BT.709", 1280, 720, 1, 1, 8, "CPU", "Kodi", false }, { "HD in full range", 1280, 720, 1, 2, 8, "CPU", "Kodi", true }, { "SD named BT.709 at its size", 720, 480, 1, 1, 8, "CPU", "Kodi", true },
        { "SD without names, enlarged on the card", 720, 480, 2, 1, 8, "GPU", "NIS", true }, { "SD named BT.601, 10 bit, enlarged on the card", 720, 576, 6, 1, 10, "GPU", "NIS", true }, { "SD named BT.709, enlarged on the card", 720, 480, 1, 1, 8, "GPU", "NIS", false } };
    for (const Case& c : cases) {
        if (argc > 1) { std::printf("== %s\n", c.name); std::fflush(stdout); }
        Film f(c);
        if (c.engine[0] == 'G' && (!f.plays || !Eng(&f.sys)->IsGpu())) { std::printf("skipped: %s: no Vulkan engine here\n", c.name); CHECK(!pm_env("PM_REQUIRE_GPU"), "a Vulkan engine is required here"); continue; }
        CHECK(f.plays, "%s: no engine", c.name); if (!f.plays) continue;
        for (int i = 0; i < 4; ++i) f.Next(i);
        while (LastFrame(&f.sys)) f.Take();
        f.Take();
        const int times = c.upscale[0] == 'K' ? 1 : 2;
        CHECK(f.real >= 3 && f.made >= 2 && f.outW == times * c.w && f.outH == times * c.h, "%s: %d pictures of the film and %d made, %dx%d", c.name, f.real, f.made, f.outW, f.outH);
        CHECK(f.worst <= 3.5, "%s: Kodi 21 shows its colours up to %.1f of 255 off", c.name, f.worst);
        CHECK(Rewritten(&f.in) == c.anew, "%s: written anew: %d", c.name, Rewritten(&f.in));
        if (times == 1) CHECK(f.same != c.anew, "%s: its own pictures are%s the file's, byte for byte", c.name, f.same ? "" : " not");
        std::printf("%s: %d + %d pictures at %dx%d, up to %.1f of 255 off as Kodi 21 shows them\n", c.name, f.real, f.made, f.outW, f.outH, f.worst);
    }
    if (fails) { std::printf("kodi21_colour_test: %d of %d checks FAILED\n", fails, checks); return 1; }
    std::printf("kodi21_colour_test: all %d checks passed\n", checks); return 0;
}
