// cadence_test: the add-on's picture schedule (cadence.h) and the engine glue it drives (pm_engine.h), with no Kodi
// and no FFmpeg. It replays what CPushVideoCodec does: frames at 23.976 fps, k pictures per frame, a seek gap, a step
// back, and checks every timestamp Kodi would receive, then the engine output contract through the real engine.
#include "../../routes/kodi/src/cadence.h"
#include "../../routes/kodi/src/hls_list.h"
#include "../../engines/portable/pm_engine.h"
#include "../../routes/kodi/src/engine/kodi_engine.h"
#include "engine_output.h"
#include "../row_table.h"
#include <string>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void Lists()   // data/hls.txt
{
    using namespace pmkodi;
    const int read = rows::ForEach(rows::Table("hls.txt"), "", [](const rows::Row& row) {
        std::string a, b, got; row.in >> a >> b;
        if (row.rule == "address") got = hls::Absolute(a, b);
        else if (row.rule == "opens") got = hls::Address(a);
        else {
            std::string text = "#EXTM3U\r\n", one; int w = 0, h = 0; std::sscanf(a.c_str(), "%dx%d", &w, &h);
            while (row.in.Next(one)) { const size_t at = one.find('@'); text += "#EXT-X-STREAM-INF:NAME=\"a,BANDWIDTH=7\",BANDWIDTH=" + std::to_string(int(std::atof(one.c_str() + at + 1) * 1e6)) + ",CODECS=\"" + (one.ends_with(":no") ? "no" : "yes") + "\"" + (one[0] == '0' ? "" : ",RESOLUTION=" + one.substr(0, at)) + "\r\n" + one.substr(0, one.find(':')) + "\r\n"; }
            const auto best = hls::BestFirst(hls::Qualities(text), w, h, [](const std::string& c) { return c != "no"; }); const std::string lines = best.empty() ? "" : best[hls::Carried(best, std::atof(b.c_str()) * 1e6)].lines;
            got = lines.empty() ? lines : lines.substr(lines.find('\n') + 1, lines.size() - lines.find('\n') - 2);
        }
        if (got != row.want) { std::printf("FAIL hls.txt:%d %s: got '%s', want '%s'\n", row.line, row.id.c_str(), got.c_str(), row.want.c_str()); ++g_fail; }
    });
    CHECK(read > 0);
    const std::string whole = "#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",URI=\"en.m3u8\"\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"b\",URI=\"no.m3u8\"\n#EXT-X-STREAM-INF:BANDWIDTH=1,AUDIO=\"a\"\nv.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=2,AUDIO=\"b\"\nw.m3u8\n";
    CHECK(hls::InFull(hls::Alone(whole, hls::Qualities(whole)[0]), "http://h/x/l.m3u8") == "#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",URI=\"http://h/x/en.m3u8\"\n#EXT-X-STREAM-INF:BANDWIDTH=1,AUDIO=\"a\"\nhttp://h/x/v.m3u8\n");   // with its own sound alone
    { std::string many = "#EXTM3U\n"; for (int i = 0; i < 100000; ++i) many += "a\n"; const std::string base = "http://h/" + std::string(200, 'b') + "/"; CHECK(hls::InFull(many, "http://h/").size() > many.size() && hls::InFull(many, base).empty()); }   // short lines, and a long way to each
    CHECK(hls::Address("http://h/a b\r\n\x7f") == "http://h/a%20b%0D%0A%7F");
    CHECK(hls::Encrypted("#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\"\n") && !hls::Encrypted("#EXTM3U\n#EXT-X-KEY:METHOD=NONE\n") && !hls::Encrypted(whole));
}

static void Schedule()
{
    const double fu = 1e6 * 1001.0 / 24000.0;   // 41708.33 us
    for (int k : {1, 2, 3, 4, 5, 10, 12, 16}) {
        std::vector<pmk::Slot> all;
        int64_t prev = 0;
        for (int i = 1; i <= 48; ++i) {
            const int64_t cur = int64_t(std::llround(i * fu / 1000.0)) * 1000;   // mkv: millisecond timestamps
            const bool c = pmk::Contiguous(prev, cur, fu);
            CHECK(c);
            for (auto& s : pmk::SlotsForPair(prev, cur, k, c, true)) all.push_back(s);
            prev = cur;
        }
        CHECK(int(all.size()) == 48 * k);
        int real = 0;
        for (size_t i = 1; i < all.size(); ++i) {
            CHECK(all[i].pts > all[i - 1].pts);                         // strictly increasing
            const double d = double(all[i].pts - all[i - 1].pts);
            CHECK(std::fabs(d - fu / k) <= 1000.0 / k + 1.0);           // on the k-grid within the 1 ms source rounding
            CHECK(d >= 2500.0 || k > 10);                               // Kodi's PTS tracker resolves >= 2.5 ms steps
        }
        for (auto& s : all) real += s.real ? 1 : 0;
        CHECK(real == 48);
        int r = 0, sc = 0;
        pmk::ReportedRate(24000, 1001, k, r, sc);
        CHECK(r == 24000 * k && sc == 1001);
    }
    // a seek (gap of 10 s) and a step back: the previous frame goes out alone
    CHECK(!pmk::Contiguous(0, 10000000, 41708.0));
    CHECK(!pmk::Contiguous(500000, 400000, 41708.0));
    CHECK(pmk::SlotsForPair(0, 10000000, 4, false, true).size() == 1);
    CHECK(pmk::SlotsForPair(0, 41708, 4, true, false).size() == 1);     // engine has no pair yet
    CHECK(pmk::Contiguous(0, 83416, 41708.0));                           // one dropped frame still interpolates
    CHECK(pmk::Contiguous(0, 200000, 0.0) && !pmk::Contiguous(0, 300000, 0.0));
}

#include "box_scene.h"

// the C glue (pm_engine.h): the contract (eo::Pull: both doors only generate, the add-on hands the real frame through), and D-R1 (a quality / HUD Lock code the wire does not hold runs as Auto, named once)
static void Engine()
{
    const eo::Scene sc;
    char err[256] = {};
    const pm_engine_cfg cfg{sc.w, sc.h, 8, 2, 1, PM_ENGINE_AUTO, 0};
    pm_engine* e = pm_engine_open(&cfg, err, sizeof(err));
    CHECK(e != nullptr);
    if (!e) return;
    for (const pm_engine_cfg bad : { pm_engine_cfg{W, H, 8, 2, 7, PM_ENGINE_AUTO, 0}, pm_engine_cfg{W, H, 8, 2, 1, PM_ENGINE_AUTO, 99} }) {
        err[0] = 0; pm_engine* b = pm_engine_open(&bad, err, sizeof(err));
        CHECK(b && (bad.quality == 7) == (std::strstr(err, "quality 7 not known: Auto") != nullptr)); if (b) pm_engine_close(b); }
    eo::Planes<pm_yuv, pm_yuv_out> pl;
    g_fail += eo::Pull("kodi", "pm_engine (real frames: the add-on's own)", [&](const uint8_t* y, bool contig) { const pm_yuv s = pl.in(y); return pm_engine_push(e, &s, contig, err, sizeof(err)) == 0 && contig && pm_engine_have_pair(e); },
                       [&](float t, uint8_t* y) { const pm_yuv_out o = pl.out(y); pm_engine_generate(e, t, &o); return true; }, [&] { return pm_engine_pair_is_cut(e) != 0; });
    pm_engine_close(e);
}

// the add-on's engine interface: the GPU engine when there is a Vulkan device (CI: lavapipe with PUSHMPC_VK_ALLOW_CPU=1;
// PM_REQUIRE_GPU=1 makes its absence a failure), else the CPU fallback; the contract at the source size, the upscaler's
// output size and real frames when upscaling
static void KodiEngine(int upscale)
{
    const eo::Scene sc;
    pmk::EngineCfg c;
    c.width = sc.w; c.height = sc.h; c.bits = 8; c.threads = 2; c.quality = 1;
    if (upscale) { c.upscaler = 1; c.outWidth = sc.w * 2; c.outHeight = sc.h * 2; }
    std::string why, err;
    auto e = pmk::OpenEngine(c, [](const std::string&, bool) {}, why);
    CHECK(e != nullptr);
    if (!e) return;
    std::printf("kodi engine: %s [%s]\n", e->Describe().c_str(), why.c_str());
    const char* req = std::getenv("PM_REQUIRE_GPU");
    if (req && req[0] == '1') CHECK(e->IsGpu());
    const int ow = e->OutWidth(), oh = e->OutHeight();
    if (upscale && e->IsGpu()) {
        CHECK(ow == sc.w * 2 && oh == sc.h * 2);
        std::vector<uint8_t> y(size_t(ow) * oh), u(size_t(ow / 2) * (oh / 2)), v(u.size()), src(size_t(sc.w) * sc.h, 40), uv(u.size() / 4, 128);
        const pm_yuv_out o{{y.data(), u.data(), v.data()}, {ow, ow / 2, ow / 2}};
        const pm_yuv in{{src.data(), uv.data(), uv.data()}, {sc.w, sc.w / 2, sc.w / 2}};
        for (int s = 0; s < 3; ++s) {   // the moving scene: generated and real frames at the upscaled size
            for (int r = 0; r < sc.h; ++r) for (int x = 0; x < sc.w; ++x) src[size_t(r) * sc.w + x] = uint8_t(eo::Luma(sc, s, x, r));
            CHECK(e->Push(in, s > 0, true, err)); if (s > 0) CHECK(e->HavePair() && e->Generate(0.5f, o, err) && e->Real(false, o, err)); }
    } else if (eo::Planes<pm_yuv, pm_yuv_out> pl; ow == sc.w)
        g_fail += eo::Pull("kodi", upscale ? "engine (no upscaler on the CPU; real frames: the add-on's own)" : "engine (real frames: the add-on's own)",
                           [&](const uint8_t* y, bool contig) { return e->Push(pl.in(y), contig, true, err) && contig && e->HavePair(); },
                           [&](float t, uint8_t* y) { return e->Generate(t, pl.out(y), err); }, [&] { return e->PairIsCut(); });
    std::string kwhy;
    const int k = e->DecideK(pm::wire::kUnset, 23.976, 120.0, kwhy);
    std::printf("kodi engine: Auto on 120 Hz: x%d (%s)\n", k, kwhy.c_str());
    CHECK(k >= 1 && k <= 5);
    g_fail += eo::OneRate("kodi", [&](int tag, std::string& said) {   // the engine's own ask, its measured cost replaced by the rows'
        e->DecideK(pm::wire::kUnset, tag, 120.0, said); pm::PortableAsk ask = *e->pace.ask; ask.facts.pairMs = eo::kRateCost.pairMs; ask.facts.genMs = eo::kRateCost.genMs; ask.facts.guess = false;
        const int told = e->pace.Open(ask); said = e->pace.plan.why; return told; }, [&](int64_t us, bool first) { return e->pace.Pair(us * 10, first).k; });
}

// the plan of both engines asks whether the screen follows the pictures with Kodi's full screen state: 1, 0, -1 = not known
static void Refresh()
{
    for (const int fs : { 1, 0, -1 }) for (const bool gpu : { false, true }) {
        pmk::EngineCfg c; c.width = 1920; c.height = 1080; c.fullscreen = fs;
        int asked = -9;
        pmk::PlanAsk(c, pm::wire::kUnset, 23.976, 240, gpu, [] { return pm::PortableCosts{ 2, 1 }; }, [&](int f) { asked = f; return 0; });
        if (asked != fs) { std::printf("FAIL the refresh question is asked with Kodi's full screen state: %s engine, state %d, asked with %d\n", gpu ? "GPU" : "CPU", fs, asked); ++g_fail; }
    }
}

// held frames (cadence.h HeldCadence; anime on twos / threes, a still, a gap, the end, no engine pair): the kodi-cadence rows
// of tests/data/route_output.txt (rule + input -> the pictures as text)
static std::string CadenceRow(rows::Row& r)
{
    if (r.rule != "held") return "no rule '" + r.rule + "'";
    int k = 0;
    r.in >> k;
    pmk::HeldCadence h;
    std::string out;
    auto put = [&out](const std::string& x) { out += (out.empty() ? "" : " ") + x; };
    for (std::string op; r.in.Next(op);) {
        if (op == "c") { put("R" + std::to_string(h.Repeats()) + "S" + std::to_string(h.Stills())); continue; }
        if (op == "h") { put(h.Have() ? "1" : "0"); continue; }
        const std::string o = op[0] == '_' ? op.substr(1) : op;
        auto has = [&o](char c) { return o.find(c) != std::string::npos; };
        const std::vector<pmk::Slot> v = o == "D" ? h.Drain() : h.Next(std::stoll(o), has('r'), !has('g'), k, !has('x'));
        std::ostringstream s;
        for (const pmk::Slot& x : v) s << (s.tellp() > 0 ? "," : "") << x.pts << ':' << x.t << (x.real ? "r" : "") << (x.newest ? "n" : "");
        if (op[0] != '_') put(v.empty() ? "-" : s.str());
    }
    return out;
}

// without repeats HeldCadence is SlotsForPair (the 23.976 fps clip of Schedule, x5)
static void HeldSchedule()
{
    using V = std::vector<pmk::Slot>;
    const double fu = 1e6 * 1001.0 / 24000.0;
    pmk::HeldCadence h;
    int64_t prev = 0;
    h.Next(0, false, false, 5, false);
    for (int i = 1; i <= 24; ++i) {
        const int64_t cur = int64_t(std::llround(i * fu / 1000.0)) * 1000;
        const V a = h.Next(cur, false, true, 5, true), b = pmk::SlotsForPair(prev, cur, 5, true, true);
        CHECK(a.size() == b.size());
        for (size_t j = 0; j < a.size() && j < b.size(); ++j) CHECK(a[j].pts == b[j].pts && a[j].t == b[j].t && a[j].real == b[j].real);
        prev = cur;
    }
}

// the CPU engine's duplicate test (pm_engine_set_dedup): a repeat leaves the pair as it is. The box moves 16 px per
// drawing (A at 40, B at 56, C at 72; its centre is x0 + 24)
static void EngineDedup()
{
    pm_engine_cfg cfg{};
    cfg.width = W; cfg.height = H; cfg.bits = 8; cfg.threads = 2; cfg.quality = 1;
    char err[256] = {};
    pm_engine* e = pm_engine_open(&cfg, err, sizeof(err));
    CHECK(e != nullptr);
    if (!e) return;
    pm_engine_set_dedup(e, 1);
    pm_yuv_out o{{OY, OU, OV}, {W, W / 2, W / 2}};
    pm_yuv s0{{Y[0], U[0], V[0]}, {W, W / 2, W / 2}}, s1{{Y[1], U[1], V[1]}, {W, W / 2, W / 2}};
    Frame(0, 40, 220);                                                       // A
    CHECK(pm_engine_push(e, &s0, 0, err, sizeof(err)) == 0 && !pm_engine_last_dup(e));
    CHECK(pm_engine_push(e, &s0, 1, err, sizeof(err)) == 0 && pm_engine_last_dup(e) && !pm_engine_have_pair(e));   // A again: a repeat, no pair yet
    Frame(1, 56, 220);                                                       // B
    CHECK(pm_engine_push(e, &s1, 1, err, sizeof(err)) == 0 && !pm_engine_last_dup(e) && pm_engine_have_pair(e));
    pm_engine_generate(e, 0.5f, &o);
    CHECK(std::fabs(BoxCentre(OY) - 72.0) <= 3.0);                          // (A, B) at 0.5: 48 + 24 = 72
    CHECK(pm_engine_check_dup(e, &s1, 1, err, sizeof(err)) == 1);            // B again: the test alone says repeat
    CHECK(pm_engine_push(e, &s1, 1, err, sizeof(err)) == 0 && pm_engine_last_dup(e));
    pm_engine_generate(e, 0.25f, &o);
    const double c = BoxCentre(OY);
    CHECK(std::fabs(c - 68.0) <= 3.0);                                       // still the pair (A, B): 44 + 24 = 68
    std::printf("engine dedup: a repeat kept the pair, box at t=0.25 %.2f (expected 68.00)\n", c);
    Frame(0, 72, 220);                                                       // C
    CHECK(pm_engine_check_dup(e, &s0, 1, err, sizeof(err)) == 0);            // a new drawing; the push takes the test
    CHECK(pm_engine_push(e, &s0, 1, err, sizeof(err)) == 0 && !pm_engine_last_dup(e));
    pm_engine_generate(e, 0.5f, &o);
    CHECK(std::fabs(BoxCentre(OY) - 88.0) <= 3.0);                          // (B, C) at 0.5: 64 + 24 = 88
    CHECK(pm_engine_push(e, &s0, 0, err, sizeof(err)) == 0 && !pm_engine_last_dup(e));   // not contiguous: never a repeat
    pm_engine_close(e);
}

#include "kodi_zero_copy_test.inc"

// Auto's anime upscaler switch keeps the output size in both directions (no mid-stream picture size change in Kodi)
static void AnimeAutoSwitch()
{
    pmk::EngineCfg c; c.width = 1280; c.height = 720; c.animeAutoModel = "artcnn-c4f16"; c.animeAutoOutW = 2560; c.animeAutoOutH = 1440;
    c.upscaler = 1; c.outWidth = 2560; c.outHeight = 1440;   // the plain route as DecideUpscale prepares it
    const pmk::EngineCfg on = pmk::AnimeAutoConfig(c, true), off = pmk::AnimeAutoConfig(on, false);
    CHECK(on.animeModel == "artcnn-c4f16" && off.animeModel.empty());
    CHECK(on.outWidth == c.outWidth && on.outHeight == c.outHeight && off.outWidth == c.outWidth && off.outHeight == c.outHeight);
    pmk::EngineCfg kodis = c; pmk::NotEnlarged(kodis);   // Kodi's scaler does it, since the film has no time for NIS or the processor has none: a picture measured as drawn opens nothing of another size
    const pmk::EngineCfg drawn = pmk::AnimeAutoConfig(kodis, true);
    CHECK(drawn.animeModel.empty() && !drawn.upscaler && !drawn.outWidth && !drawn.outHeight);
    pmk::EngineCfg none; none.outWidth = 0;
    CHECK(pmk::AnimeAutoConfig(none, true).animeModel.empty() && pmk::AnimeAutoConfig(none, true).outWidth == 0);
}

int main()
{
    AnimeAutoSwitch();
    Lists();
    Schedule();
    HeldSchedule();
    Refresh();
    g_fail += rows::Check(rows::Table("route_output.txt"), "kodi-cadence/", CadenceRow);
    Engine();
    EngineDedup();
    KodiEngine(0);
    KodiEngine(1);
    ZeroCopy();
    ZeroCopyP010();
    HostImport();
    SemiPlanar(8);
    SemiPlanar(10);
    ToneMap();
    PlatformChecks();
    std::printf(g_fail ? "cadence_test: %d failure(s)\n" : "cadence_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
