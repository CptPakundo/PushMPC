// pushcore_path_test (Windows): the Kodi add-on's own way of a decoded picture on PushMPC's core: its real sources (routes/kodi/src) on the stand-in of Kodi's API
// (tests/kodistub), the bridge pm_pushcore.dll next to this program and the stub core, on WARP. A picture goes in as FFmpeg's decoder hands it over (PcFrame) and its pictures
// are taken from the queue Kodi is served from, so whatever stands between them, the late rule too, is what runs in Kodi.
//   pushcore_path_test <folder with the stub pushcore.dll>
#include "../../routes/kodi/src/adapter.h"
#include "../../platform/store/setting_seed.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace pmkodi;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

namespace {
constexpr int W = 640, H = 360;
// a film as Kodi plays it: the plan at its open, then one decoded picture after the other. drawn: pushcore hands out the real pictures too (every picture waits in the decoder)
struct Film {
    InputSys in; CodecSys sys; AVFormatContext* fmt = avformat_alloc_context(); AVFrame *frame = av_frame_alloc(), *sw = av_frame_alloc(); int64_t n = 0; int made = 0, stood = 0; bool open = false;
    explicit Film(bool drawn)
    {
        AVStream* st = avformat_new_stream(fmt, nullptr);
        st->codecpar->codec_type = AVMEDIA_TYPE_VIDEO; st->codecpar->codec_id = AV_CODEC_ID_H264; st->codecpar->format = AV_PIX_FMT_YUV420P; st->codecpar->width = W; st->codecpar->height = H;
        st->avg_frame_rate = { 24, 1 };
        in.file.fmt = fmt; in.file.videoIndex = 0; in.plan.decode = in.plan.playback = in.plan.prepared = true; in.plan.fps = 24; in.plan.cfg.srcFps = 24; in.plan.cfg.displayHz = 240;
        _putenv_s("PUSHMPC_KODI_DRAWN", drawn ? "1" : "");   // the C runtime's copy: the add-on reads that one
        std::string why; open = PcPrepare(&in, st, 8, 240, why); if (!open) { std::printf("  not opened: %s\n", why.c_str()); return; }
        sys.in = &in; EngineOpen(&sys);
    }
    ~Film() { if (open) { PcClose(&sys); sys.pc.route.reset(); PicsClose(&sys); } in.file.fmt = nullptr; av_frame_free(&frame); av_frame_free(&sw); avformat_free_context(fmt); }
    void Next()
    {
        av_frame_unref(frame); frame->format = AV_PIX_FMT_YUV420P; frame->width = W; frame->height = H; av_frame_get_buffer(frame, 0);
        for (int p = 0; p < 3; ++p) std::memset(frame->data[p], p ? 128 : n % 2 ? 180 : 60, size_t(frame->linesize[p]) * (p ? H / 2 : H));
        frame->pts = frame->best_effort_timestamp = n++ * 1000000 / 24;
        OnFrame(&sys, frame, sw);
        for (Out o; QueueTake(&sys, o);) if (!o.slot.real) ++(o.pc >= 0 && o.pc != sys.pc.prev ? made : stood);
    }
    int K() const { return PaceK(&sys); }
    void Seek() { Flush(&sys); }
};
// a core that makes no pictures (every pair is skipped): each one expected is waited for and does not come
void Core(bool makes) { SetEnvironmentVariableA("PUSHCORE_STUB_SKIP_EVERY", makes ? nullptr : "1"); }

// grain: the core takes film grain out, so a picture comes with the source picture after it: that wait is no lateness. Held drawings are not re-timed there, whose own wait
// would hide it
void LateFilm(bool drawn, bool grain = false)
{
    CHECK(pm::test::SeedSetting(ks::kRow_grainRemoval, grain ? L"On" : L"Off") && pm::test::SeedSetting(ks::kRow_animation, grain ? L"Off" : L"Auto"), "the settings are stored");
    Core(true); Film f(drawn); CHECK(f.open, "the film opens"); if (!f.open) return;
    const char* const id = grain ? "without its grain" : drawn ? "every picture pushcore's" : "added pictures alone"; const int k0 = f.K();
    CHECK(!grain || !PcRoute(&f.sys)->Held(), "%s: held drawings are re-timed", id);
    CHECK(k0 >= 4 && PcRoute(&f.sys)->AllOut() == drawn, "%s: x%d, pushcore hands out all: %d", id, k0, int(PcRoute(&f.sys)->AllOut()));
    const auto play = [&](double seconds, auto&& until) { for (const double t0 = pm::MonoS(); !until() && pm::MonoS() - t0 < seconds;) f.Next(); };
    play(grain ? 12 : 5, [] { return false; }); const int kept = f.K(), made = f.made;
    Core(false); play(60, [&] { return f.K() < k0; }); const int late = f.K();
    Core(true); f.Seek(); play(20, [&] { return f.K() == k0; });
    std::printf("  %s: x%d, in time x%d (%d pictures made), none comes: x%d, after a seek x%d\n", id, k0, kept, made, late, f.K());
    CHECK(kept == k0 && made > 0, "%s: a film in time keeps its count: x%d, %d made", id, kept, made);
    CHECK(late < k0, "%s: none of the pictures comes and the count stays x%d", id, late);
    CHECK(f.K() == k0, "%s: after a seek x%d, at the open x%d", id, f.K(), k0);
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: pushcore_path_test <stub core folder>\n"); return 2; }
    SetEnvironmentVariableA("PUSHMPC_CORE_DIR", argv[1]); _putenv_s("PUSHMPC_KODI_WARP", "1");
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_SCREEN", L"SDR");   // not this PC's own screen
    LateFilm(false);
    LateFilm(true);
    LateFilm(true, true);
    std::printf(fails ? "pushcore path: %d FAILED\n" : "pushcore path: all passed\n", fails);
    return fails ? 1 : 0;
}
