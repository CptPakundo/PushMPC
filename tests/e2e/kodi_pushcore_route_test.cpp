// pushcore_route_test (Windows): the Kodi add-on's pushcore route (routes/kodi/src/engine/pushcore_route.*) on WARP, the
// stub pushcore (generated frame j of k blends the two source frames at j/k) and pm_pushcore.dll next to this program; its
// readings are the kodi-pushcore rows of tests/data/route_output.txt (tests/row_table.h, data/ beside this program).
// Flat frames (luma 60, then 180) go in as planes, as software-decoded frames do (Kodi's NV12 / P010, planar in Kodi 21).
// With the bridge's ABI 3 (the stub's PUSHCORE_STUB_SR mode: its "upscaler" is the nearest pixel):
//   - pushcore's upscaler to a fixed size: every picture, real ones too, comes from pushcore at that size; a decoded
//     frame kept at the source size reads back enlarged (it stands in for a missing picture); the anime model is
//     switched mid-stream through the settings update and back, the output size unchanged;
//   - the drawn treatment: held-frame re-timing reported, the pictures collected as they come (CollectInto);
//   - ContentDetect's GPU pass on a texture of the route's device runs (WARP).
//   pushcore_route_test <folder with the stub pushcore.dll>
#include <windows.h>
#include <d3d11.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "pushcore_route.h"
#include "../row_table.h"
#include "../../platform/store/setting_seed.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static const int W = 640, H = 360;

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
static std::string Luma(pmk::PushcoreRoute& r, int slot, int bits, bool semi, int W = ::W, int H = ::H)
{
    const int bps = bits > 8 ? 2 : 1, cw = W / 2, ch = H / 2;
    std::vector<uint8_t> y(size_t(W) * H * bps), u(size_t(cw) * ch * bps * 2), v(size_t(cw) * ch * bps);
    uint8_t* const d[3] = { y.data(), u.data(), semi ? nullptr : v.data() };
    const int s[3] = { W * bps, semi ? cw * 2 * bps : cw * bps, cw * bps };
    std::string err;
    if (slot < 0 || !r.Read(slot, d, s, semi, err)) return " -";
    double sum = 0;
    for (int i = 0; i < W * H; ++i) {
        if (bps == 1) sum += y[i];
        else {
            const uint16_t w = reinterpret_cast<const uint16_t*>(y.data())[i];
            sum += semi ? (w >> 6) / 4.0 : w / 4.0;   // P010 high bits, planar low bits
        }
    }
    return " " + std::to_string(5 * std::lround(sum / (W * H) / 5));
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
    ID3D11Texture2D* tex = nullptr;
    r.WithDevice([&](void* dev, void*) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_NV12; d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        static_cast<ID3D11Device*>(dev)->CreateTexture2D(&d, nullptr, &tex);
    });
    CHECK(tex != nullptr, "a texture on the route's device");
    int measured = 0, cls = -1; bool cg = false;
    for (int i = 0; tex && i < 40; ++i) measured += r.MeasureTexture(tex, 0, i * fus, i == 0, true, cls, cg) ? 1 : 0;
    if (tex) tex->Release();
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
    CHECK(!r.Held() && !r.Drawn() && r.AllOut() && r.Lag() == 0 && r.RingSize() == ring1, "held frames off again, AllOut kept");
    return out.substr(1);
}

// Neural Rendering changes every picture: all of them are pushcore's from the open on, at one picture per source frame too
static void CheckNr()
{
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
        for (int i = 0; i < 20 && got[0] < 0; ++i) r.CollectInto(want, fus / 4, 20, got);
        CHECK(Luma(r, got[0], 8, true, r.OutWidth(), r.OutHeight()) == " 60", "the real picture comes from pushcore");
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
        double t = 0, worst = 0; int64_t prev = 0; int s = 0, setups = 0, missing = 0, worstAt = 0, counts = 0;
        for (const Part& p : r.parts) for (int i = 0; i < p.n; ++i, ++s) {
            if (s) t += 1e6 / p.fps;
            const int64_t pts = std::llround(t / 1000) * 1000;   // whole ms, as Matroska
            std::string err;
            int k = route.K();
            const bool again = route.Pair(pts, s != 0, k, err);
            setups += again;
            CHECK(err.empty() && route.PushPlanes(s % 2 ? a.v : b.v, pts, s && !again, err) >= 0, "%s: picture %d: %s", r.name, s, err.c_str());
            counts += r.k && k != r.k;
            if (s && !again) {
                const double off = std::fabs(double(pts - prev) / 1000 / k - 1000.0 / 120);
                if (s > r.from && !r.k && off > worst) worst = off, worstAt = s;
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

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: pushcore_route_test <stub core folder>\n"); return 2; }
    SetEnvironmentVariableA("PUSHMPC_CORE_DIR", argv[1]);
    SetEnvironmentVariableA("PUSHCORE_STUB_SR", "1");   // the stub honours the upscaler (and reports the anime features)
    pmk::PushcoreRoute::SetLog([](const std::string& l) { std::printf("  [route] %s\n", l.c_str()); });
    CheckNr();
    CheckPair();
    fails += rows::Check(rows::Table("route_output.txt"), "kodi-pushcore/", [](rows::Row& r) -> std::string {
        int bits = 0, k = 0;
        std::string layout;
        if (r.rule == "blend" || r.rule == "sr") r.in >> bits >> layout;
        if (r.rule == "blend") r.in >> k;
        if (r.rule == "drawn" || r.rule == "late") return r.rule == "drawn" ? RunDrawn() : RunDrawnLate();
        return r.rule == "sr" ? RunSr(bits, layout == "semi") : r.rule == "blend" ? Run(bits, k, layout == "semi") : "no rule";
    });
    std::printf(fails ? "pushcore route: %d FAILED\n" : "pushcore route: all passed\n", fails);
    return fails ? 1 : 0;
}
