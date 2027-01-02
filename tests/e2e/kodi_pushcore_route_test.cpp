// pushcore_route_test (Windows): the Kodi add-on's pushcore route (routes/kodi/src/engine/pushcore_route.*) on WARP, the
// stub pushcore (generated frame j of k blends the two source frames at j/k) and pm_pushcore.dll next to this program; its
// readings are the kodi-pushcore rows of tests/data/route_output.txt (tests/row_table.h, data/ beside this program).
// Flat frames (luma 60, then 180) go in as planes, as software-decoded frames do (Kodi's NV12 / P010, planar in Kodi 21).
// With the bridge's ABI 3 (the stub's PUSHCORE_STUB_SR mode: its "upscaler" is the nearest pixel):
//   - pushcore's upscaler to a fixed size: every picture, real ones too, comes from pushcore at that size; a decoded
//     frame kept at the source size reads back enlarged (it stands in for a missing picture); the anime model is
//     switched mid-stream through the settings update and back, the output size unchanged;
//   - the drawn treatment: held-frame re-timing reported, the pictures collected as they come (CollectInto);
//   - ContentDetect's GPU pass on a texture of the route's device runs (WARP), and the image model is asked with it
//     (PMML_RUNTIME names a runtime that has the model; else that part says it did not run).
//   pushcore_route_test <folder with the stub pushcore.dll>
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>
#include "../../logic/picture/recode.h"
#include "pushcore_route.h"
#include "../row_table.h"
#include "../../platform/store/setting_seed.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static const int W = 640, H = 360;
static std::mutex saidMx;
static std::string saidRange;   // the route's last line about the range it measures in (the image model's thread writes lines too)

// ONNX Runtime comes into the process when the image model is asked for the first picture's thumbnail
static void AskModel(pmk::PushcoreRoute& r, ID3D11Texture2D* tex)
{
    const char* rt = std::getenv("PMML_RUNTIME");
    if (!rt || GetFileAttributesA((std::string(rt) + "/content-model/vision_model_fp16.onnx").c_str()) == INVALID_FILE_ATTRIBUTES) { std::printf("  the image model on card textures: NOT EXERCISED (PMML_RUNTIME names no runtime with it)\n"); return; }
    constexpr int kFrameMs = 40; constexpr ULONGLONG kThereMs = 30000; int n = 0, cls = 0; bool cg = false; const ULONGLONG t0 = GetTickCount64();
    const auto in = [] { return GetModuleHandleW(L"onnxruntime.dll") != nullptr; };
    for (; tex && !in() && GetTickCount64() - t0 < kThereMs; ++n) { r.MeasureTexture(tex, 0, int64_t(n) * kFrameMs * 1000, n == 0, cls, cg); Sleep(kFrameMs); }
    std::printf("  the image model on card textures: ONNX Runtime %s after %d pictures more\n", in() ? "loaded" : "not loaded", n);
    CHECK(in(), "card textures are measured without the image model");
}

struct Frame {
    std::vector<uint8_t> b;
    pm_yuv v{};
    Frame(int bits, int luma)
    {
        const int bps = bits > 8 ? 2 : 1, cw = W / 2, ch = H / 2;
        b.resize(size_t(W) * H * bps + 2 * size_t(cw) * ch * bps);
        uint8_t* p[3] = { b.data(), b.data() + size_t(W) * H * bps, b.data() + size_t(W) * H * bps + size_t(cw) * ch * bps };
        for (int i = 0; i < 3; ++i) {
            const int n = i ? cw * ch : W * H, val = i ? (bits > 8 ? 512 : 128) : (bits > 8 ? luma * 4 : luma);
            for (int x = 0; x < n; ++x) {
                if (bps == 2) reinterpret_cast<uint16_t*>(p[i])[x] = uint16_t(val);
                else p[i][x] = uint8_t(val);
            }
            v.data[i] = p[i];
            v.stride[i] = (i ? cw : W) * bps;
        }
    }
};

// " <a read-back picture's mean luma (8-bit scale) to the nearest 5>" (" -": none): the stub's blends read within 0.8 of j/k
// on WARP (10-bit planar x4: 89.8, 149.2; notes-rc07b6/stageA.out), the rows' lumas are multiples of 30
static double Level(pmk::PushcoreRoute& r, int slot, int bits, bool semi, int W = ::W, int H = ::H)   // < 0: none
{
    const int bps = bits > 8 ? 2 : 1, cw = W / 2, ch = H / 2;
    std::vector<uint8_t> y(size_t(W) * H * bps), u(size_t(cw) * ch * bps * 2), v(size_t(cw) * ch * bps);
    uint8_t* const d[3] = { y.data(), u.data(), semi ? nullptr : v.data() };
    const int s[3] = { W * bps, semi ? cw * 2 * bps : cw * bps, cw * bps };
    std::string err;
    if (slot < 0 || !r.Read(slot, d, s, semi, err)) return -1;
    double sum = 0;
    for (int i = 0; i < W * H; ++i) {
        if (bps == 1) sum += y[i];
        else {
            const uint16_t w = reinterpret_cast<const uint16_t*>(y.data())[i];
            sum += semi ? (w >> 6) / 4.0 : w / 4.0;   // P010 high bits, planar low bits
        }
    }
    return sum / (W * H);
}
static std::string Luma(pmk::PushcoreRoute& r, int slot, int bits, bool semi, int W = ::W, int H = ::H)
{
    const double v = Level(r, slot, bits, semi, W, H);
    return v < 0 ? " -" : " " + std::to_string(5 * std::lround(v / 5));
}

// a decoded texture on the route's device
static Microsoft::WRL::ComPtr<ID3D11Texture2D> Decoded(pmk::PushcoreRoute& r, int bits)
{
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    r.WithDevice([&](void* dev, void*) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = bits > 8 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12; d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        static_cast<ID3D11Device*>(dev)->CreateTexture2D(&d, nullptr, &tex);
    });
    CHECK(tex != nullptr, "a texture on the route's device");
    return tex;
}

static std::string Run(int bits, int k, bool semi)
{
    pmk::PushcoreRoute r;
    pmk::PcConfig c;
    c.width = W; c.height = H; c.bits = bits; c.smoother = k; c.displayHz = 240; c.warp = true;
    std::string why;
    if (!r.Open(c, why)) return "open: " + why;
    std::printf("open %d-bit x%d: k=%d, %s\n", bits, k, r.K(), r.Describe().c_str());
    CHECK(r.K() == k, "k %d, wanted %d", r.K(), k);
    const int64_t fus = 41708;
    Frame a(bits, 60), b(bits, 180);
    std::string err;
    const int s0 = r.PushPlanes(a.v, 0, false, err);
    CHECK(s0 >= 0, "push 0: %s", err.c_str());
    const int s1 = r.PushPlanes(b.v, fus, true, err);
    CHECK(s1 >= 0, "push 1: %s", err.c_str());
    std::vector<int64_t> want;
    for (int j = 1; j < r.K(); ++j) want.push_back(fus * j / r.K());
    std::vector<int> got;
    r.Collect(want, double(fus), got);
    std::string out = Luma(r, s0, bits, semi) + Luma(r, s1, bits, semi);
    for (int g : got) out += Luma(r, g, bits, semi);
    // a third frame keeps the pipeline going (the ring wraps; nothing stale)
    const int s2 = r.PushPlanes(a.v, 2 * fus, true, err);
    CHECK(s2 >= 0 && s2 != s0 && s2 != s1, "push 2: slot %d (%s)", s2, err.c_str());
    for (auto& w : want) w += fus;
    r.Collect(want, double(fus), got);
    for (size_t j = 0; j < got.size(); ++j) CHECK(got[j] >= 0, "second pair: generated frame %zu not delivered", j + 1);
    std::printf("  delivered %llu, missing %llu\n", static_cast<unsigned long long>(r.Delivered()), static_cast<unsigned long long>(r.Missed()));
    return out.substr(1);
}

// ABI 3: pushcore's upscaler to a fixed size (sr), every picture from pushcore
static std::string RunSr(int bits, bool semi)
{
    pmk::PushcoreRoute r;
    pmk::PcConfig c;
    c.width = W; c.height = H; c.bits = bits; c.smoother = 2; c.displayHz = 240; c.warp = true;
    c.sr = true; c.outW = 1920; c.outH = 1080;   // the screen: pushcore's 1440p box holds it
    std::string why;
    if (!r.Open(c, why)) return "open: " + why;
    std::printf("open sr %d-bit: %s\n", bits, r.Describe().c_str());
    const int ow = r.OutWidth(), oh = r.OutHeight();
    CHECK(r.Upscales() && r.AllOut(), "sr: every picture from pushcore's upscaler");
    std::string out = std::to_string(ow) + "x" + std::to_string(oh) + " " + std::to_string(r.AnimeModel());
    const int64_t fus = 41708;
    Frame a(bits, 60), b(bits, 180);
    std::string err;
    const int s0 = r.PushPlanes(a.v, 0, false, err);
    const int s1 = r.PushPlanes(b.v, fus, true, err);
    CHECK(s0 >= 0 && s1 >= 0, "push: %s", err.c_str());
    std::vector<int64_t> want = { 0, fus / 2, fus };
    std::vector<int> got(3, -1);
    r.CollectInto(want, fus / 4, 250, got);
    for (int g : got) out += Luma(r, g, bits, semi, ow, oh);
    // the decoded frame kept at the source size reads back at the output size (it stands in for a missing picture)
    out += Luma(r, s1, bits, semi, ow, oh);
    // drawn animation measured: the anime upscaler at the same size, then Video Super Resolution again
    out += r.Update(1, false, 0, false, why) ? " " + std::to_string(r.AnimeModel()) : " refused";
    CHECK(r.OutWidth() == ow && r.OutHeight() == oh, "the output size stays");
    std::printf("  after the update: %s\n", r.Describe().c_str());
    out += r.Update(3, false, -1, false, why) ? " " + std::to_string(r.AnimeModel()) : " refused";
    // still running
    const int s2 = r.PushPlanes(a.v, 2 * fus, false, err);
    const int s3 = r.PushPlanes(b.v, 3 * fus, true, err);
    CHECK(s2 >= 0 && s3 >= 0, "push after update: %s", err.c_str());
    want = { 2 * fus, 2 * fus + fus / 2, 3 * fus };
    got.assign(3, -1);
    r.CollectInto(want, fus / 4, 250, got);
    for (int j = 0; j < 3; ++j) CHECK(got[j] >= 0, "after the update: picture %d not delivered", j);
    return out;
}

// pushcore's own pictures of black and white (the upscaler: every picture is its), then the decoded white that stands in: the codes of the file's range,
// which is what Kodi is told; and the range the content measurement reads the decoder's pictures in (its line)
static std::string RunRange(int bits, int range)
{
    { std::lock_guard<std::mutex> lk(saidMx); saidRange.clear(); }   // its own word, never the last row's
    pmk::PushcoreRoute r;
    pmk::PcConfig c;
    c.width = W; c.height = H; c.bits = bits; c.range = range; c.smoother = 2; c.displayHz = 240; c.warp = true;
    c.sr = true; c.outW = 1920; c.outH = 1080;
    std::string why, err;
    if (!r.Open(c, why)) return "open: " + why;
    const bool full = range == 2;
    CHECK(r.OutColour() == (pm::YuvColour{ pm::YuvColour::kBt709, range }), "Kodi is told matrix %d, range %d", r.OutColour().matrix, r.OutColour().range);
    const int64_t fus = 41708;
    Frame a(bits, full ? 0 : 16), b(bits, full ? 255 : 235);
    const int s0 = r.PushPlanes(a.v, 0, false, err), s1 = r.PushPlanes(b.v, fus, true, err);
    CHECK(s0 >= 0 && s1 >= 0, "push: %s", err.c_str());
    std::vector<int> got(2, -1);
    r.CollectInto({ 0, fus }, fus / 4, 250, got);
    const std::string codes = Luma(r, got[0], bits, true, r.OutWidth(), r.OutHeight()) + Luma(r, got[1], bits, true, r.OutWidth(), r.OutHeight()) + Luma(r, s1, bits, true, r.OutWidth(), r.OutHeight());
    int cls = 0; bool cg = false;
    CHECK(r.MeasureTexture(Decoded(r, bits).Get(), 0, 0, true, cls, cg), "the content is measured");
    std::lock_guard<std::mutex> lk(saidMx);
    return codes.substr(1) + (saidRange.find("limited range") != std::string::npos ? " limited" : saidRange.find("full range") != std::string::npos ? " full" : " -");
}

// a full range file where Kodi takes every picture for limited range (Kodi 21): the decoded pictures written anew as the add-on does, then black, grey and white
// of a real picture and of pushcore's own at the same time, in codes of 8 bits: "<real> <made>" three times, within 1 of each other
static std::string RunNarrowed(int bits)
{
    pmk::PushcoreRoute r;
    pmk::PcConfig c;
    c.width = W; c.height = H; c.bits = bits; c.smoother = 2; c.displayHz = 240; c.warp = true;
    c.sr = true; c.outW = 1920; c.outH = 1080;
    std::string why, err, out;
    if (!r.Open(c, why)) return "open: " + why;
    CHECK(r.OutColour().range == pm::YuvColour::kLimited, "Kodi is told range %d", r.OutColour().range);
    const pm::Recode narrow({ 1, pm::YuvColour::kFull }, { 1, pm::YuvColour::kLimited }, bits);
    const int64_t fus = 41708;
    std::vector<int> real;
    for (const int luma : { 0, 128, 255 }) {
        Frame f(bits, luma);
        if (bits > 8 && luma == 255) for (int i = 0; i < W * H; ++i) reinterpret_cast<uint16_t*>(f.b.data())[i] = 1023;
        uint8_t* const p[] = { const_cast<uint8_t*>(f.v.data[0]), const_cast<uint8_t*>(f.v.data[1]), const_cast<uint8_t*>(f.v.data[2]) };
        narrow.Run(p, f.v.stride, W, H);
        real.push_back(r.PushPlanes(f.v, fus * int64_t(real.size()), !real.empty(), err));
    }
    std::vector<int> got(real.size(), -1);
    r.CollectInto({ 0, fus, 2 * fus }, fus / 4, 250, got);
    for (size_t i = 0; i < real.size(); ++i) {
        const double a = Level(r, real[i], bits, true, r.OutWidth(), r.OutHeight()), b = Level(r, got[i], bits, true, r.OutWidth(), r.OutHeight());
        CHECK(std::fabs(a - b) <= 1, "real %.2f, made %.2f", a, b);
        out += " " + std::to_string(std::lround(a));
    }
    return out.substr(1);
}

// an ordinary video on an HDR screen: a Kodi that shows HDR10 pictures (host 1) gets all of them from pushcore, 10 bit, and a decoded frame that stands in has
// the curve; one that cannot (host 0) gets what it gets on any screen. "<bits out> <real> <generated> <real> <the second decoded frame>"
static std::string RunHdr(int bits, bool host)
{
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_SCREEN", L"HDR");
    pmk::PushcoreRoute r;
    pmk::PcConfig c;
    c.width = W; c.height = H; c.bits = bits; c.smoother = 2; c.displayHz = 240; c.warp = true; c.showsHdr10 = host;
    std::string why, err;
    const bool open = r.Open(c, why);
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_SCREEN", nullptr);
    if (!open) return "open: " + why;
    std::printf("open HDR screen, %d-bit, host %d: %s\n", bits, host, r.Describe().c_str());
    CHECK(r.Hdr() == host && r.AllOut() == host && r.Works(), "HDR %d, every picture pushcore's %d", r.Hdr(), r.AllOut());
    const int64_t fus = 41708;
    Frame a(bits, 60), b(bits, 180);
    const int s0 = r.PushPlanes(a.v, 0, false, err), s1 = r.PushPlanes(b.v, fus, true, err);
    CHECK(s0 >= 0 && s1 >= 0, "push: %s", err.c_str());
    std::vector<int> got(3, -1);
    if (r.AllOut()) r.CollectInto({ 0, fus / 2, fus }, fus / 4, 250, got);
    else { r.Collect({ fus / 2 }, double(fus), got); got = { s0, got[0], s1 }; }
    const int out = r.OutTenBit() ? 10 : 8;
    std::string s = std::to_string(out);
    for (const int g : got) s += Luma(r, g, out, true);
    s += Luma(r, s1, out, true);
    if (!host) return s;
    // a frame pushcore did not take at all: the same picture from its planes
    std::vector<uint16_t> y(size_t(W) * H), uv(size_t(W) * H / 2), y2 = y, uv2 = uv;
    uint8_t* const d[3] = { reinterpret_cast<uint8_t*>(y.data()), reinterpret_cast<uint8_t*>(uv.data()), nullptr }, * const d2[3] = { reinterpret_cast<uint8_t*>(y2.data()), reinterpret_cast<uint8_t*>(uv2.data()), nullptr };
    const int stride[3] = { W * 2, W * 2, 0 };
    CHECK(r.Stand(b.v, d, stride, true, err) && r.Read(s1, d2, stride, true, err) && y == y2 && uv == uv2 && std::abs((uv[0] >> 6) - 512) <= 1, "the stand-in from planes is another picture");
    return s;
}

// ABI 3: the drawn treatment (held-frame re-timing; every picture from pushcore, collected as it comes)
static std::string RunDrawn()
{
    pmk::PushcoreRoute r;
    pmk::PcConfig c;
    c.width = W; c.height = H; c.bits = 8; c.smoother = 2; c.displayHz = 240; c.warp = true; c.drawn = true;
    std::string why;
    if (!r.Open(c, why)) return "open: " + why;
    std::printf("open drawn: %s; held %d, lag %d\n", r.Describe().c_str(), r.Held() ? 1 : 0, r.Lag());
    CHECK(r.AllOut() && !r.Upscales() && r.OutWidth() == W, "drawn: every picture from pushcore at the source size");
    CHECK(r.Held() == (r.Lag() > 0), "lag follows held frames");
    const int64_t fus = 41708;
    Frame a(8, 60), b(8, 180);
    std::string err;
    r.PushPlanes(a.v, 0, false, err);
    r.PushPlanes(b.v, fus, true, err);
    std::vector<int64_t> want = { 0, fus / 2 };
    std::vector<int> got(2, -1);
    r.CollectInto(want, fus / 4, 0, got);   // only what is finished
    for (int i = 0; i < 20 && (got[0] < 0 || got[1] < 0); ++i) r.CollectInto(want, fus / 4, 20, got);
    CHECK(got[0] >= 0 && got[1] >= 0, "drawn: pictures delivered");
    const std::string out = Luma(r, got[1], 8, true).substr(1);
    CHECK(r.Update(1, false, -1, true, why), "drawn: the measured class goes in: %s", why.c_str());
    std::printf("  drawn measured: %s\n", r.Describe().c_str());
    // ContentDetect's GPU pass on a decoded texture of the route's device
    const auto tex = Decoded(r, 8);
    int measured = 0, cls = -1; bool cg = false;
    for (int i = 0; tex && i < 40; ++i) measured += r.MeasureTexture(tex.Get(), 0, i * fus, i == 0, cls, cg) ? 1 : 0;
    AskModel(r, tex.Get());
    return out + " " + std::to_string(measured) + (cls >= 0 ? " 1" : " 0");
}

// held frames follow the measured class: the route opens without them (pair by pair, the small ring); drawn measured ->
// the settings update turns them on (every picture pushcore's, the ring grows, the slots handed out before stay valid);
// measured as something else -> off again (every picture stays pushcore's)
static std::string RunDrawnLate()
{
    pmk::PushcoreRoute r;
    pmk::PcConfig c;
    c.width = W; c.height = H; c.bits = 8; c.smoother = 2; c.displayHz = 240; c.warp = true;
    std::string why;
    if (!r.Open(c, why)) return "open: " + why;
    const size_t ring0 = r.RingSize();
    std::printf("open, not drawn: %s; ring %zu\n", r.Describe().c_str(), ring0);
    CHECK(!r.AllOut() && !r.Held() && !r.Drawn() && r.Lag() == 0, "no held frames before the picture is measured as drawn");
    CHECK(ring0 == size_t(2 * (r.K() + 1) + 4), "the small ring at the open (%zu)", ring0);
    const int64_t fus = 41708;
    Frame a(8, 60), b(8, 180);
    std::string err;
    const int s0 = r.PushPlanes(a.v, 0, false, err);
    const int s1 = r.PushPlanes(b.v, fus, true, err);
    CHECK(s0 >= 0 && s1 >= 0, "push: %s", err.c_str());
    std::vector<int> got;
    r.Collect({ fus / 2 }, double(fus), got);
    CHECK(got.size() == 1 && got[0] >= 0, "pair by pair: the generated picture");
    CHECK(r.Update(1, false, -1, true, why), "drawn measured: %s", why.c_str());
    std::printf("  drawn: %s; held %d, lag %d, ring %zu\n", r.Describe().c_str(), r.Held() ? 1 : 0, r.Lag(), r.RingSize());
    CHECK(r.Drawn() && r.AllOut(), "drawn: every picture from pushcore");
    CHECK(r.Held() == (r.Lag() > 0), "lag follows held frames");
    if (r.Held()) CHECK(r.RingSize() >= size_t(7 * (r.K() + 1) + 4 + r.Lag() + 6), "the ring grew for the held pictures (%zu)", r.RingSize());
    // the pictures handed out before the switch still read back
    std::string out = Luma(r, s1, 8, true) + Luma(r, got.empty() ? -1 : got[0], 8, true);
    // pictures come as they are finished (CollectInto), the decoded frames now in the source ring
    const int s2 = r.PushPlanes(a.v, 2 * fus, false, err);
    const int s3 = r.PushPlanes(b.v, 3 * fus, true, err);
    CHECK(s2 >= 0 && s3 >= 0 && s2 != s0 && s3 != s1, "push after the switch: %s", err.c_str());
    std::vector<int64_t> want = { 2 * fus, 2 * fus + fus / 2 };
    std::vector<int> got2(2, -1);
    for (int i = 0; i < 20 && (got2[0] < 0 || got2[1] < 0); ++i) r.CollectInto(want, fus / 4, 20, got2);
    CHECK(got2[0] >= 0 && got2[1] >= 0, "drawn: pictures delivered after the switch");
    out += Luma(r, got2[1], 8, true) + Luma(r, s3, 8, true);
    // live action measured: held frames off, every picture stays pushcore's, the ring stays
    const size_t ring1 = r.RingSize();
    CHECK(r.Update(3, false, -1, false, why), "not drawn: %s", why.c_str());
    CHECK(!r.Drawn() && r.AllOut() && r.RingSize() == ring1, "not drawn again, AllOut kept");
    // the graph that holds them plays on until the next one is there: so long its pictures still come late
    int k = 0; for (int i = 4; i < 200 && r.Lag(); ++i, Sleep(5)) { r.Pair(i * fus, true, k, err); r.PushPlanes(a.v, i * fus, true, err); got2.assign(1, -1); r.CollectInto({ i * fus }, fus / 4, 5, got2); }
    CHECK(r.Lag() == 0 && !r.Held(), "held frames off again: a pair's pictures come late no more (%d)", r.Lag());   // asked here: the change before it may still have been under way
    return out.substr(1);
}

// Neural Rendering changes every picture: all of them are pushcore's from the open on, at one picture per source frame too
static void CheckNr()
{
    constexpr ULONGLONG kFirstMs = 30000;   // a software card's first picture on a full PC; it is there or it never comes
    const auto store = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_cleanUp, word), "store"); };
    const struct { const wchar_t* word; int smoother; bool sr, opens, works; } rows[] = {   // x2, then frame generation off
        { L"Custom", 2, false, true, true }, { L"Custom", 1, false, true, true }, { L"Custom", 1, true, true, true },
        { L"Off", 1, false, false, false }, { L"Off", 1, true, true, false } };   // nothing to do: not opened; the upscaler alone
    for (const auto& w : rows) {
        store(w.word);
        pmk::PushcoreRoute r; pmk::PcConfig c; std::string why;
        c.width = W; c.height = H; c.bits = 8; c.smoother = w.smoother; c.displayHz = 240; c.warp = true;
        c.sr = w.sr; c.outW = 1920; c.outH = 1080;
        const bool open = r.Open(c, why);
        store(L"Off");
        CHECK(open == w.opens && r.Works() == w.works && (!open || (r.AllOut() && r.K() == w.smoother)), "Neural Rendering %ls, Smoother %d, upscaler %d: %s", w.word, w.smoother, w.sr, open ? r.Describe().c_str() : why.c_str());
        if (!open) continue;
        Frame a(8, 60), b(8, 180); const int64_t fus = 41708; std::string err;
        CHECK(r.PushPlanes(a.v, 0, false, err) >= 0 && r.PushPlanes(b.v, fus, true, err) >= 0, "push: %s", err.c_str());
        std::vector<int64_t> want = { 0 }; std::vector<int> got(1, -1);
        const ULONGLONG t0 = GetTickCount64(); while (got[0] < 0 && GetTickCount64() - t0 < kFirstMs) r.CollectInto(want, fus / 4, 20, got);
        CHECK(Luma(r, got[0], 8, true, r.OutWidth(), r.OutHeight()) == " 60", "the real picture comes from pushcore (waited %d ms)", int(GetTickCount64() - t0));
    }
}

// a file whose cadence changes (24p, 30p, 24p at 120 Hz), as the decoder plays it (pushcore_path.cpp PcFrame): the pair's count, the push, its
// pictures. Once both cadences are sustained (3 x 32 pictures each) the pictures are 1 / 120 s apart; a pure file keeps its one count
static void CheckPair()
{
    struct Part { double fps; int n; };
    const struct { const char* name; int tag; std::vector<Part> parts; int from, setups, k; } rows[] = {
        { "24p, 30p, 24p", 24, { { 24, 110 }, { 30, 120 }, { 24, 60 } }, 205, 0, 0 },
        { "30p, 24p, 30p", 30, { { 30, 110 }, { 24, 120 }, { 30, 60 } }, 205, 1, 0 },
        { "pure 24p", 24, { { 24, 110 } }, 1, 0, 5 },
        { "pure 30p", 30, { { 30, 110 } }, 1, 0, 4 } };
    for (const auto& r : rows) {
        pmk::PushcoreRoute route; pmk::PcConfig c; std::string why;
        c.width = W; c.height = H; c.bits = 8; c.fpsNum = r.tag; c.fpsDen = 1; c.displayHz = 120; c.warp = true;
        const bool open = route.Open(c, why);
        CHECK(open, "%s: open: %s", r.name, why.c_str());
        if (!open) continue;
        Frame a(8, 60), b(8, 180);
        double t = 0, worst = 0; int64_t prev = 0; int s = 0, setups = 0, from = r.setups ? INT_MAX : r.from, missing = 0, worstAt = 0, counts = 0;
        for (const Part& p : r.parts) for (int i = 0; i < p.n; ++i, ++s) {
            if (s) t += 1e6 / p.fps;
            const int64_t pts = std::llround(t / 1000) * 1000;   // whole ms, as Matroska
            std::string err;
            int k = route.K();
            const bool again = route.Pair(pts, s != 0, k, err);
            if (again) ++setups, from = s - 1;   // the new graph runs from the picture before; nothing was dropped
            CHECK(err.empty() && route.PushPlanes(s % 2 ? a.v : b.v, pts, s != 0, err) >= 0, "%s: picture %d: %s", r.name, s, err.c_str());
            counts += r.k && k != r.k;
            if (s) {
                const double off = std::fabs(double(pts - prev) / 1000 / k - 1000.0 / 120);
                if (s > from && !r.k && off > worst) worst = off, worstAt = s;
                std::vector<int64_t> want; std::vector<int> got;
                for (int j = 1; j < k; ++j) want.push_back(prev + (pts - prev) * j / k);
                route.Collect(want, double(pts - prev), got);
                for (const int g : got) missing += g < 0;
            }
            prev = pts;
        }
        std::printf("  %s: %d pictures, the farthest step %.2f ms off 1/120 s (picture %d), %d setups, %d not delivered\n", r.name, s, worst, worstAt, setups, missing);
        CHECK(worst < 0.5, "%s: a step %.2f ms off the one on-screen rate at picture %d", r.name, worst, worstAt);
        CHECK(setups == r.setups && missing == 0 && counts == 0, "%s: %d setups (want %d), %d pictures not delivered, %d pairs at another count", r.name, setups, r.setups, missing, counts);
    }
}

// a drawn film whose pictures come too late, with Auto's count and the anime upscaler: what gives way, in the preset's own order, and what a seek brings back.
// As the decoder does it (pushcore_path.cpp): Came for each picture expected, Pair before the next one; the bridge judges
static void CheckLate()
{
    for (const bool frames : { true, false }) {
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", frames ? L"visuals" : L"smoothness");
        pmk::PushcoreRoute r; pmk::PcConfig c; std::string why, got, want;
        c.width = W; c.height = H; c.displayHz = 240; c.warp = true; c.sr = true; c.outW = 1920; c.outH = 1080;
        const bool open = r.Open(c, why) && r.Update(1, false, 0, false, why);
        CHECK(open && r.K() >= 4 && r.AnimeModel() == 0, "late film: x%d, model %d: %s", r.K(), r.AnimeModel(), why.c_str());
        if (!open) continue;
        const int k0 = r.K(); const int64_t fus = 41708, film1 = 250000;   // a source picture stands for a quarter of a second of the film the rule judges
        if (frames) for (int k = k0 / 2; k; k /= 2) want += "x" + std::to_string(k) + " ";
        want += "model";
        Frame a(8, 60), b(8, 180); int s = 0; std::string err;
        const auto next = [&](bool first, bool comes) {   // one source picture; true: other settings run from here
            const ULONGLONG from = GetTickCount64(); int k = 0; const bool moved = r.Pair(s * fus, !first, k, err);
            CHECK(err.empty() && r.PushPlanes(s % 2 ? a.v : b.v, s * fus, !first, err) >= 0, "late film: picture %d: %s", s, err.c_str());
            std::vector<int> slots(1, -1); r.CollectInto({ s * fus }, 1000, 5, slots);
            for (int i = 0; i < r.K(); ++i) r.Came(comes, s * film1 + i * film1 / r.K(), std::max(100.0, double(GetTickCount64() - from)));
            ++s; return moved;
        };
        const auto until = [&](int seconds, bool comes, auto&& done) { for (const ULONGLONG t0 = GetTickCount64(); !done() && GetTickCount64() - t0 < ULONGLONG(seconds) * 1000; Sleep(2)) next(false, comes); };
        next(true, true);
        int k = k0; std::string when; const int first = s; const ULONGLONG t0 = GetTickCount64(); const auto at = [&] { when += " " + std::to_string((GetTickCount64() - t0) / 1000) + " s"; };
        // the rule wants windows of the clock (three seconds) and pictures in them: it ends when both have been plenty, so a full PC only makes it later
        for (; !r.AnimeWaits() && (GetTickCount64() - t0 < 90000 || s - first < 400); Sleep(2)) { next(false, false); if (r.K() != k) { got += "x" + std::to_string(k = r.K()) + " "; at(); } }
        at(); const int fed = s - first;
        got += r.AnimeWaits() ? "model" : "nothing"; until(10, true, [&] { return r.AnimeModel() < 0; });
        std::printf("  late film, %s: x%d: %s (%s; %d pictures)\n", frames ? "Prefer visuals" : "Prefer smoothness", k0, got.c_str(), when.c_str(), fed);
        CHECK(got == want && r.AnimeModel() < 0, "late film: %s, wanted %s (model %d)", got.c_str(), want.c_str(), r.AnimeModel());
        // a pause Kodi tells of, then a seek: what the list names behind the pictures comes back first
        r.Broke("a pause"); until(15, true, [&] { return !r.AnimeWaits() && r.AnimeModel() == 0; }); const bool model = r.AnimeModel() == 0; r.Flush(); next(true, true); until(15, true, [&] { return r.K() == k0; });
        std::printf("  late film, back: the model %d after a pause, x%d after a seek\n", int(model), r.K());
        CHECK(model && r.K() == k0 && !r.AnimeWaits(), "late film: after a pause the model %d, after a seek x%d, at the open x%d", int(model), r.K(), k0);
        // late again, and the user takes another preset: told once, and the film has everything back, without a break
        const auto given = [&] { return r.K() < k0 || r.AnimeWaits(); };
        until(60, false, given); const bool gave = given();
        CHECK(!r.UserChanged(), "late film: a change of the user's told that was none");
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", frames ? L"smoothness" : L"visuals");
        bool told = false; until(20, true, [&] { return told = r.UserChanged(); }); until(20, true, [&] { return !r.AnimeWaits() && r.K() >= 4; });
        std::printf("  late film, the user's change: given up %d, told %d, then x%d, the model waits %d\n", int(gave), int(told), r.K(), int(r.AnimeWaits()));
        CHECK(gave && told && !r.UserChanged() && r.K() >= 4 && !r.AnimeWaits(), "late film, the user's change: given up %d, told %d, then x%d, the model waits %d", int(gave), int(told), r.K(), int(r.AnimeWaits()));
    }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: pushcore_route_test <stub core folder>\n"); return 2; }
    SetEnvironmentVariableA("PUSHMPC_CORE_DIR", argv[1]);
    SetEnvironmentVariableA("PUSHCORE_STUB_SR", "1");   // the stub honours the upscaler (and reports the anime features)
    pmk::PushcoreRoute::SetLog([](const std::string& l) { std::lock_guard<std::mutex> lk(saidMx); if (l.starts_with("content measured on the GPU")) saidRange = l; std::printf("  [route] %s\n", l.c_str()); });
    CheckNr();
    CheckPair();
    CheckLate();
    fails += rows::Check(rows::Table("route_output.txt"), "kodi-pushcore/", [](rows::Row& r) -> std::string {
        int bits = 0, k = 0;
        std::string layout;
        if (r.rule == "blend" || r.rule == "sr") r.in >> bits >> layout;
        if (r.rule == "range") { r.in >> bits >> k; return RunRange(bits, k); }
        if (r.rule == "narrowed") { r.in >> bits; return RunNarrowed(bits); }
        if (r.rule == "hdr") { r.in >> bits >> k; return RunHdr(bits, k != 0); }
        if (r.rule == "blend") r.in >> k;
        if (r.rule == "drawn" || r.rule == "late") return r.rule == "drawn" ? RunDrawn() : RunDrawnLate();
        return r.rule == "sr" ? RunSr(bits, layout == "semi") : r.rule == "blend" ? Run(bits, k, layout == "semi") : "no rule";
    });
    std::printf(fails ? "pushcore route: %d FAILED\n" : "pushcore route: all passed\n", fails);
    return fails ? 1 : 0;
}
