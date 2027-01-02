// tests/e2e/mpv_engine_test_hdr.h - part of mpv_engine_test.cpp: an ordinary film shown in HDR by the Vulkan engine, with frames in host memory and (where the build has it) on the card:
// what the filter is told of it (format, matrix, primaries, transfer, light), the pictures against the curve on the processor (logic/hdr/sdr_to_hdr10.h), and the screen's word over films
#pragma once
#include "../../logic/hdr/sdr_to_hdr10.h"
#include "../../logic/settings/to_curve.h"
#include "../../routes/mpv/engine/yuv_io.h"   // Deep

namespace mpv_hdr {

constexpr int W = 320, H = 180, kPeakNits = 1000;
struct Tags { int range = 1, matrix = 1, primaries = 1, transfer = 1; };   // the film's, as the decoder names them
constexpr Tags kSdr{}, kHdrFilm{ 1, 9, 9, 16 }, kSdr2020{ 1, 9, 9, 1 };

// a picture whose every shade and some colour come out in HDR, in 10-bit codes of the film
int Shade(int x, int y) { return 64 + 4 * ((x / 4 + y / 8) * 7 % 220); }
int Tint(int x, int y, int plane) { return 512 + (plane ? 1 : -1) * 4 * ((x / 8 + y / 8) % 24); }
// shade(x, y), tint(x, y, which colour): 10-bit codes
template <class Shades, class Tints> void Draw(Pic& p, Shades shade, Tints tint)
{
    const bool wide = p.bps == 2, msb = p.fmt == PMENG_FMT_P010, semi = msb || p.fmt == PMENG_FMT_NV12;
    const auto put = [&](int plane, size_t i, int code10) { if (wide) reinterpret_cast<uint16_t*>(p.p[plane].data())[i] = uint16_t(msb ? code10 << 6 : code10); else p.p[plane][i] = uint8_t(code10 >> 2); };
    for (int y = 0; y < p.h; ++y) for (int x = 0; x < p.w; ++x) put(0, size_t(y) * p.w + x, shade(x, y));
    for (int y = 0; y < p.h / 2; ++y) for (int x = 0; x < p.w / 2; ++x) for (int c = 0; c < 2; ++c) put(semi ? 1 : 1 + c, semi ? size_t(y) * p.w + 2 * x + c : size_t(y) * (p.w / 2) + x, tint(x, y, c));
}
void Fill(Pic& p) { Draw(p, Shade, Tint); }
int At(const Pic& p, int plane, int x, int y)   // a sample in 10-bit codes; plane 0 luma, 1 and 2 the colours
{
    const bool semi = p.fmt == PMENG_FMT_P010 || p.fmt == PMENG_FMT_NV12; const int w = plane ? p.w / 2 : p.w; const size_t i = plane && semi ? size_t(y) * p.w + 2 * x + plane - 1 : size_t(y) * w + x; const int in = semi && plane ? 1 : plane;
    if (p.bps == 1) return p.p[in][i] << 2;
    const int v = reinterpret_cast<const uint16_t*>(p.p[in].data())[i]; return p.fmt == PMENG_FMT_P010 ? v >> 6 : v;
}
// what has to leave: the film's own codes, or the curve's
struct Want {
    std::vector<uint16_t> p[3]; float peak = 0;
    Want(const Pic& src, const Tags& t, bool hdr, float screenPeak)
    {
        const bool ten = src.bps == 2; std::vector<uint16_t> own[3];
        for (int i = 0; i < 3; ++i) { const int w = i ? W / 2 : W, h = i ? H / 2 : H; for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) own[i].push_back(uint16_t(At(src, i, x, y))); p[i] = own[i]; }
        if (!hdr) return;
        pm::Source s; s.w = W; s.h = H; s.fps = 24; s.tenBit = ten; pm::Display d; d.hdr = d.hdrRead = true;
        const auto c = pm::CurveFor(pm::Settings{}, s, d, screenPeak, 0); if (!c) return;
        peak = c->Peak(); const uint8_t* in[3]; uint8_t* to[3]; ptrdiff_t st[3];
        for (int i = 0; i < 3; ++i) in[i] = reinterpret_cast<const uint8_t*>(own[i].data()), to[i] = reinterpret_cast<uint8_t*>(p[i].data()), st[i] = ptrdiff_t(i ? W / 2 : W) * 2;
        pm::hdr::SdrToHdr10(*c, { t.matrix, pm::YuvColour::kLimited }, t.primaries == 9, 10, 2)(in, st, W, H, to, st);   // limited range: 8 bit are the same light at four times the code
    }
    int Off(const Pic& got) const { int off = 0; for (int i = 0; i < 3; ++i) { const int w = i ? W / 2 : W, h = i ? H / 2 : H; for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) off = std::max(off, std::abs(At(got, i, x, y) - int(p[i][size_t(y) * w + x]))); } return off; }
};

}  // namespace mpv_hdr

// d: how pictures go in and out (Door); deep: frames on the card, whose pool takes 10 bits for a film of 8
static void TestHdr(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* what, uint32_t fmt, bool allowCpu, const std::function<Door(uint32_t in, uint32_t out)>& door, bool card)
{
    using namespace mpv_hdr;
    const bool ten = fmt == PMENG_FMT_P010 || fmt == PMENG_FMT_YUV420P10; const uint32_t deep = pme::yuv::Deep(fmt);
    static int file = 8200;
    const auto play = [&](const std::string& film, const std::string& more, const Tags& tags, bool hdr, const char* row, const std::function<bool(void*)>& after = {}, float screenPeak = kPeakNits) {
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = fmt; st.fps_num = 24; st.fps_den = 1; st.range = 1; st.matrix = tags.matrix; char err[512] = {};
        std::string opts = std::string("backend=") + (card ? "auto" : "portable-vulkan") + "\nsmoother=2\ntakes_hdr10=1\ndisplay_fps=48\ndisplay_fs=1\ntest_pair_ms=0.01\ntest_picture_ms=0.01\nfile=" + film + "\n" + more + (allowCpu ? "vulkan_allow_cpu=1\n" : "");
        Door d = door(fmt, fmt); bool asked = false;
        if (!card && !ten) {   // as the filter does: its output is made for 10 bits where the module says that the film leaves in HDR
            pmeng_output none = pmSized<pmeng_output>(); void* const opened = api->open(&d.dev, &st, ("ask=hdr10\n" + opts).c_str(), &none, err, sizeof(err)); asked = std::strstr(err, "leaves as HDR10") != nullptr;
            CHECK_MSG(!opened && (asked || std::strstr(err, "stays as it is")), "%s, %s: asked: %s", what, row, err); if (opened) api->close(opened);
            if (asked) opts += "out_depth=10\n";
        }
        pmeng_output out = pmSized<pmeng_output>(); void* const h = api->open(&d.dev, &st, opts.c_str(), &out, err, sizeof(err));
        if (!h || std::strcmp(out.engine, "portable-vulkan")) { CHECK_MSG(false, "%s, %s: open: %s %s", what, row, h ? out.engine : "", err); if (h) api->close(h); return pmSized<pmeng_output>(); }
        d = door(fmt, out.fmt); pmeng_output now = out; Pic src(W, H, fmt); Fill(src); const Want want(src, tags, hdr, screenPeak); int shown = 0, off = 0; bool told = true; std::string wrong;
        const auto drain = [&] {
            for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) {
                pmeng_output is = pmSized<pmeng_output>(); if (api->describe(h, &is) == 1) now = is;
                Pic got(W, H, out.fmt); const pmeng_image to = d.out(got); if (api->write(h, &to) != PMENG_OK) { wrong = api->last_error(h); return; } d.got(got);
                off = std::max(off, want.Off(got)); ++shown;
            } };
        constexpr int kPictures = 6;
        for (int s = 0; s < kPictures && wrong.empty(); ++s) {
            pmeng_image im = d.in(src); im.range = tags.range; im.matrix = tags.matrix; im.primaries = tags.primaries; im.transfer = tags.transfer;
            if (api->submit(h, &im, int64_t(s) * 41667, 0) != PMENG_OK) wrong = api->last_error(h); d.sent(); drain();
        }
        api->finish(h); drain();
        // a picture made HDR is told whole; any other keeps what the film says of itself (0, or the stream's own words)
        const bool pq = now.hdr_output == 1 && now.range == 1 && now.matrix == 9 && now.primaries == 9 && now.transfer == 16 && !now.keep_dynamic_hdr && now.replace_static_hdr && std::fabs(now.mastering_peak_nits - want.peak) < 0.5f && now.max_cll_nits == now.mastering_peak_nits && now.mastering_min_nits > 0;
        const bool own = now.transfer != 16 && now.keep_dynamic_hdr && !now.replace_static_hdr && now.mastering_peak_nits == 0 && (now.matrix == 0 || now.matrix == tags.matrix);
        told = hdr ? pq : own;
        CHECK_MSG(wrong.empty() && shown == 2 * kPictures - 1 && told && off <= 1 && out.fmt == (hdr || asked ? deep : fmt), "%s, %s: %d pictures, off by %d codes of 10 bit; told %d/%d/%d/%d, HDR %d, up to %.0f cd/m2 (want %.0f), format %d; %s",
                  what, row, shown, off, now.range, now.matrix, now.primaries, now.transfer, int(now.hdr_output), double(now.mastering_peak_nits), double(want.peak), int(out.fmt), wrong.c_str());
        if (after) { CHECK_MSG(after(h), "%s, %s: afterwards", what, row); now = pmSized<pmeng_output>(); api->describe(h, &now); }
        api->close(h); return now;
    };
    const std::string yes = "display_hdr=1\ndisplay_peak=" + std::to_string(kPeakNits) + "\n", no = "display_hdr=0\n"; const auto next = [&] { return std::to_string(++file); };
    play(next(), yes, kSdr, true, "an ordinary film on an HDR screen");
    play(next(), no, kSdr, false, "no HDR on the screen");
    play(next(), yes + "sdr_to_hdr=off\n", kSdr, false, "switched off");
    play(next(), yes + "takes_hdr10=0\n", kSdr, false, "a host that does not tell its player the colour");
    if (!card || ten) play(next(), yes, kHdrFilm, false, "an HDR film");
    if (ten) { play(next(), yes, kSdr2020, true, "an ordinary film of BT.2020, taken for an HDR one at the open"); }
    // the screen's word over films: a film goes by what the player said last, HDR goes once and never comes back in it
    const auto says = [&](const char* words, bool reopen) { return [&, words, reopen](void* h) { pmeng_output o = pmSized<pmeng_output>(); return api->set(h, words) == 1 && (api->describe(h, &o) == 1 && o.reopen == 1) == reopen; }; };
    const std::string a = next(), b = next(), c = next();
    play(a, yes, kSdr, true, "the player says HDR");
    play(b, "", kSdr, true, "the next film knows it from the start", says("display_hdr=0", true));
    play(b, "", kSdr, false, "HDR went off: opened again", says("display_hdr=1\ndisplay_peak=1000", false));
    play(b, "", kSdr, false, "it is on again: not in this film, a seek too");
    play(c, "", kSdr, true, "the film after that has it");
    play(next(), "display_hdr=-1\n", kSdr, false, "nobody can tell");
    play(next(), "display_hdr=-1\nsdr_to_hdr=on\n", kSdr, true, "nobody can tell, and the user says On", {}, 0);
    play(next(), no + "sdr_to_hdr=on\n", kSdr, false, "the user says On, and the screen is known to have none");
}

// HDR and the film's time: left out at the open, or gone in a film that fell behind, it is none of Auto's any more in this film, whatever time there is after a seek; the user's own On has it.
// A film of a rate that no card has time for, and one that plays so much faster than its rate says
static void TestHdrTime(logic_test::Counts& lt_counts_, const pmeng_api* api, bool allowCpu)
{
    using namespace mpv_hdr; constexpr int kFilm = 24, kNoTime = 100000, kPictures = 120; int file = 8400;
    struct Is { bool open = false, hdr = false, again = false; std::string lacks; };   // again: the engine asks to be opened again
    const auto opts = [&](int film, const char* more) { return "backend=portable-vulkan\nsmoother=off\ntakes_hdr10=1\ndisplay_hdr=1\ndisplay_peak=1000\ndisplay_fps=48\ntest_pair_ms=0.01\ntest_picture_ms=0.01\nfile=" + std::to_string(film) + "\n" + more + (allowCpu ? "vulkan_allow_cpu=1\n" : ""); };
    const auto stream = [](int fps) { pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P10; st.fps_num = uint32_t(fps); st.fps_den = 1; st.range = st.matrix = 1; return st; };
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU; char err[512] = {};
    const auto play = [&](int film, int fps, const char* more, double seconds = 0) {   // so many pictures; seconds: at most so long, until it asks
        Is is; const pmeng_stream st = stream(fps); pmeng_output out = pmSized<pmeng_output>(); void* const h = api->open(&dev, &st, opts(film, more).c_str(), &out, err, sizeof(err)); if (!h) return is;
        is.open = !std::strcmp(out.engine, "portable-vulkan"); Pic src(W, H, st.fmt); Fill(src); const double from = pm::MonoS();
        for (int s = 0; is.open && !is.again && (seconds > 0 ? pm::MonoS() - from < seconds : s < kPictures); ++s) {
            pmeng_image im = src.Img(); im.range = im.matrix = im.primaries = im.transfer = 1; is.open = api->submit(h, &im, int64_t(s) * 1000000 / fps, 0) == PMENG_OK;
            for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) { Pic got(W, H, out.fmt); const pmeng_image to = got.Img(); if (api->write(h, &to) != PMENG_OK) { is.open = false; break; } }
            pmeng_output now = pmSized<pmeng_output>(); if (api->describe(h, &now) == 1) is.hdr = now.transfer == 16, is.again = now.reopen == 1, is.lacks = now.lacks;
        }
        api->close(h); return is;
    };
    const auto want = [&](const char* row, const Is& is, bool hdr, bool again = false) { CHECK_MSG(is.open && is.hdr == hdr && is.again == again, "HDR and time, %s: open %d, HDR %d, opens again %d, '%s'; %s", row, is.open, is.hdr, is.again, is.lacks.c_str(), err); };
    want("a film with time (what HDR takes here is known behind it: its first two seconds do not count)", play(++file, kFilm, "", 4), true);
    const int none = ++file; want("no time at the open", play(none, kNoTime, ""), false); want("... time at the next open of this film: out all the same", play(none, kFilm, ""), false); want("... and the user says On", play(none, kFilm, "sdr_to_hdr=on\n"), true);
    const int late = ++file; const Is gone = play(late, kFilm, "speed=1000\n", 60); want("a late film", gone, true, true); CHECK_MSG(gone.lacks.rfind("SdrToHdr slow ", 0) == 0, "HDR and time, a late film: the app hears '%s'", gone.lacks.c_str());
    { const pmeng_stream st = stream(kFilm); pmeng_output out = pmSized<pmeng_output>(); void* const h = api->open(&dev, &st, ("ask=hdr10\n" + opts(late, "")).c_str(), &out, err, sizeof(err)); CHECK_MSG(!h && std::strstr(err, "stays as it is"), "HDR and time, the question behind a late film: %s", err); if (h) api->close(h); }
    want("... opened again", play(late, kFilm, ""), false); want("... and the user says On: it stays, late or not", play(late, kFilm, "sdr_to_hdr=on\nspeed=1000\n", 3), true);
    want("the next film", play(++file, kFilm, ""), true);
}

// frames in host memory
static void TestHdrHost(logic_test::Counts& lt_counts_, const pmeng_api* api, bool allowCpu)
{
    const auto door = [](uint32_t in, uint32_t) { Door d; d.fmt = in; return d; };
    for (const uint32_t f : { PMENG_FMT_YUV420P10, PMENG_FMT_P010, PMENG_FMT_YUV420P, PMENG_FMT_NV12 }) TestHdr(lt_counts_, api, f == PMENG_FMT_YUV420P10 ? "host, yuv420p10" : f == PMENG_FMT_P010 ? "host, P010" : f == PMENG_FMT_NV12 ? "host, NV12" : "host, yuv420p", f, allowCpu, door, false);
    // an engine without HDR behind an output that was made for 10 bits: its pictures, sample for sample
    for (const uint32_t f : { PMENG_FMT_YUV420P, PMENG_FMT_NV12 }) {
        using namespace mpv_hdr; pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU; pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = f; st.fps_num = 24; st.fps_den = 1; char err[512] = {};
        pmeng_output out = pmSized<pmeng_output>(); void* const h = api->open(&dev, &st, "backend=portable-cpu\nsmoother=2\nout_depth=10\nportable_threads=2\n", &out, err, sizeof(err));
        CHECK_MSG(h && out.fmt == pme::yuv::Deep(f), "the processor's engine, an output of 10 bits: %s", err); if (!h) continue;
        Pic src(W, H, f); Fill(src); const Want want(src, kSdr, false, 0); int shown = 0, off = 0;
        for (int s = 0; s < 4; ++s) {
            const pmeng_image im = src.Img(); CHECK(api->submit(h, &im, int64_t(s) * 41667, 0) == PMENG_OK); if (s == 3) api->finish(h);
            for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) { Pic got(W, H, out.fmt); const pmeng_image to = got.Img(); if (api->write(h, &to) != PMENG_OK) break; off = std::max(off, want.Off(got)); ++shown; }
        }
        api->close(h); CHECK_MSG(shown == 7 && !off, "the processor's engine, an output of 10 bits: %d pictures, off by %d", shown, off);
    }
}
