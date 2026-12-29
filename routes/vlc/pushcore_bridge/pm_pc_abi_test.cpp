// pm_pc_abi_test: pm_pushcore.dll's configuration ABI on WARP with the stub pushcore (PUSHCORE_STUB_SR=1: the stub honours
// pushcore's upscaler; every settings change is logged).
//   1. an ABI 2 caller (its smaller struct) still opens, at the source size, the real frames left to it;
//   2. ABI 3 with sr: the output is the source fitted into pushcore's target box, every picture (real ones too) comes
//      out at that size through the planes and through the zero-copy path, with the stub's blend in the generated one;
//   3. pm_pc_update: drawn animation measured -> the anime upscaler (PUSHCORE_SR_METHOD_PMML) at the same output size,
//      warm (setSettings + reload); the same values again change nothing; another output size is refused;
//   4. Auto's drawn treatment: held-frame re-timing only for a caller that waits for it; on drawn CG no line art or
//      sign hold; deband only where the real frames are pushcore's.
//   pm_pc_abi_test <pm_pushcore.dll> <folder with the stub pushcore.dll> <scratch folder for the stub's log>
#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include "pm_pushcore.h"
#include "pushmpc/pushcore_abi.h"   // PUSHCORE_SR_METHOD_*, PUSHCORE_HOLD_*, PUSHCORE_DEBAND_*
#include "pushmpc/pushcore_outinfo.h"   // SyncOutputInfo: the hosts' one re-read
#include "pm_pc_test_start.h"
#include "../../../base/clock.h"
#include "../../../platform/core/open_gate.h"
#include "../../../platform/store/film_cost_seed.h"
#include "../../../platform/core/loader.h"   // the stub core loaded as the hosts load a core
#include "../../../platform/store/setting_seed.h"
#include "../../../logic/hdr/sdr_curve.h"   // the curve's own numbers
#include "../../../logic/settings/settings.h"   // BoostTimes
#include "../../../logic/auto/policy_builtin.h"   // S26: the built-in preset files, for the user-copy fixture

using Microsoft::WRL::ComPtr;
static int fails = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

// the ABI 2 layout, as a caller built before ABI 3 has it
struct CfgV2 {
    uint32_t abi; uint32_t width, height; int bits; int fps_num, fps_den; int matrix, transfer, primaries, range;
    int smoother; double display_hz; int warp; const wchar_t* core_dir; int fullscreen;
};
static_assert(offsetof(CfgV2, fullscreen) == offsetof(pm_pc_cfg, fullscreen), "ABI 2 prefix moved");
static_assert(sizeof(CfgV2) <= sizeof(pm_pc_cfg), "ABI 3 must only append");

static const uint32_t W = 1280, H = 720;
static const uint32_t kDatesW = 320, kDatesH = 180;   // a film judged by its dates and counts alone (1c, 3f): software Direct3D draws a sixteenth
static pm_status_fn status_;
static pm_pc_open_fn open_; static pm_pc_push_fn push_; static pm_pc_poll_fn poll_; static pm_pc_close_fn close_;
static pm_pc_describe_fn describe_; static pm_pc_abi_fn abi_; static pm_pc_update_fn update_; static pm_pc_flush_fn flush_; static pm_pc_output_fn output_; static pm_pc_decide_fn decide_; static pm_pc_lack_fn lack_; static pm_pc_pair_fn pair_; static pm_pc_plan_fn plan_; static pm_pc_work_fn work_; static pm_pc_came_fn came_; static pm_pc_hdr_fn hdr_;
static pm_pc_open_d3d11_fn openD_; static pm_pc_push_d3d11_fn pushD_; static pm_pc_poll_d3d11_fn pollD_;

static pm_pc_cfg Base(int k)
{
    pm_pc_cfg c = {};
    c.abi = PM_PC_ABI; c.struct_size = sizeof(c);
    c.width = W; c.height = H; c.bits = 8; c.fps_num = 24; c.fps_den = 1;
    c.matrix = 1; c.transfer = 1; c.primaries = 1; c.range = 1; c.smoother = k; c.warp = 1; c.core_dir = g_stub.c_str();
    c.display_hz = 240;
    c.anime_model = PM_PC_ANIME_NONE; c.held_frames = 0; c.deband = 0;
    return c;
}
static pm_pc_info Info(pm_pc* pc)
{
    pm_pc_info i = {}; i.struct_size = sizeof(i);
    CHECK(output_(pc, &i) == 0, "pm_pc_output");
    return i;
}
static std::string StubLog()
{
    std::ifstream f(g_log, std::ios::binary);
    std::stringstream ss; ss << f.rdbuf();
    return ss.str();
}
static std::string LastSettings()
{
    const std::string s = StubLog();
    const size_t p = s.rfind("settings ");
    return p == std::string::npos ? std::string() : s.substr(p, s.find('\r', p) - p);
}

// planes: two flat frames (luma 60, 180), out buffers at the output size
struct Planes { std::vector<uint8_t> b; pm_pc_planes p{}; };
static Planes Flat(uint32_t w, uint32_t h, int luma)
{
    Planes f; f.b.assign(size_t(w) * h * 3 / 2, 128);
    memset(f.b.data(), luma, size_t(w) * h);
    f.p.data[0] = f.b.data(); f.p.data[1] = f.b.data() + size_t(w) * h; f.p.data[2] = f.p.data[1] + size_t(w / 2) * (h / 2);
    f.p.stride[0] = w; f.p.stride[1] = f.p.stride[2] = w / 2;
    return f;
}
struct Sink {
    uint32_t w = 0, h = 0;
    std::vector<std::vector<uint8_t>> bufs; std::vector<int64_t> pts; pm_pc_out o{}; int done = 0;
};
static const pm_pc_out* SinkDest(void* u, int64_t pts)
{
    auto* s = static_cast<Sink*>(u);
    s->bufs.emplace_back(size_t(s->w) * s->h * 3 / 2, 0);
    s->pts.push_back(pts);
    uint8_t* b = s->bufs.back().data();
    s->o.data[0] = b; s->o.data[1] = b + size_t(s->w) * s->h; s->o.data[2] = s->o.data[1] + size_t(s->w / 2) * (s->h / 2);
    s->o.stride[0] = s->w; s->o.stride[1] = s->o.stride[2] = s->w / 2;
    return &s->o;
}
static void SinkDone(void* u, int64_t) { static_cast<Sink*>(u)->done++; }
static double MeanY(const std::vector<uint8_t>& b, uint32_t w, uint32_t h)
{
    double s = 0; for (size_t i = 0; i < size_t(w) * h; ++i) s += b[i];
    return s / (double(w) * h);
}
static int Pump(pm_pc* pc, Sink& s, int want)
{
    char err[256] = "";
    for (int i = 0; i < 40 && s.done < want; ++i) if (poll_(pc, 50, SinkDest, SinkDone, &s, err, sizeof(err)) < 0) { std::printf("poll: %s\n", err); break; }
    return s.done;
}

static void TestAbi2()
{
    std::printf("== 1. an ABI 2 caller\n");
    CfgV2 c = {};
    c.abi = 2; c.width = W; c.height = H; c.bits = 8; c.fps_num = 24; c.fps_den = 1; c.matrix = 1; c.transfer = 1; c.primaries = 1; c.range = 1;
    c.smoother = 2; c.display_hz = 240; c.warp = 1; c.core_dir = g_stub.c_str();
    int k = 0; char err[256] = "";
    pm_pc* pc = open_(reinterpret_cast<const pm_pc_cfg*>(&c), &k, err, sizeof(err));
    CHECK(pc != nullptr, "ABI 2 open: %s", err);
    if (!pc) return;
    const pm_pc_info i = Info(pc);
    std::printf("  %s\n  out %ux%u k %d sr %d real_out %d held %d deband %d\n", describe_(pc), i.width, i.height, i.k, i.sr, i.real_out, i.held_frames, i.deband);
    CHECK(i.width == W && i.height == H && i.sr == 0 && i.real_out == 0 && i.held_frames == 0 && i.deband == 0 && k == 2, "ABI 2 runs as before");
    Planes a = Flat(W, H, 60), b = Flat(W, H, 180);
    CHECK(push_(pc, &a.p, 0, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 417083, 0, err, sizeof(err)) == 0, "push: %s", err);
    Sink s; s.w = W; s.h = H;
    Pump(pc, s, 1);
    for (int g = 0; g < 4; ++g) poll_(pc, 20, SinkDest, SinkDone, &s, err, sizeof(err));
    CHECK(s.done == 1, "ABI 2: only the generated frame goes out (%d)", s.done);
    if (s.done >= 1) CHECK(std::fabs(MeanY(s.bufs[0], W, H) - 120) < 3, "ABI 2 generated luma %.1f", MeanY(s.bufs[0], W, H));
    // a newer ABI with a struct too small for ABI 3 is refused
    pm_pc_cfg bad = Base(2); bad.struct_size = 16;
    CHECK(open_(&bad, &k, err, sizeof(err)) == nullptr, "a short ABI 3 struct must be refused");
    std::printf("  short struct: %s\n", err);
    close_(pc);
    // the appended HDR10 static metadata reaches pushcore only for a caller whose struct has it (an HDR10 key no row above opens,
    // so each row is a fresh pushcore_open whose stub "open" line carries the meta)
    const struct { size_t size; const char* meta; } rows[] = { { offsetof(pm_pc_cfg, mastering_peak_nits), "meta 0/0/0" }, { sizeof(pm_pc_cfg), "meta 1000/984/302" } };
    for (const auto& r : rows) {
        pm_pc_cfg h = Base(2); h.struct_size = decltype(h.struct_size)(r.size); h.bits = 10; h.matrix = 9; h.transfer = 16; h.primaries = 9;
        h.mastering_peak_nits = 1000; h.max_cll_nits = 984; h.max_fall_nits = 302;
        const size_t logBefore = StubLog().size();
        pm_pc* p = open_(&h, &k, err, sizeof(err));
        CHECK(p != nullptr, "static meta open (struct %zu): %s", r.size, err);
        const std::string t = "\n" + StubLog().substr(logBefore);   // the stub's own "open ..." line (not "settings open ...")
        const size_t o = t.rfind("\nopen ");
        const std::string line = o == std::string::npos ? std::string() : t.substr(o + 1, t.find_first_of("\r\n", o + 1) - o - 1);
        std::printf("  struct %zu: %s\n", r.size, line.c_str());
        CHECK(line.find(r.meta) != std::string::npos, "struct %zu: the core opens with %s (%s)", r.size, r.meta, line.c_str());
        if (p) close_(p);
    }
}

// this process's log, whole: the bridge's lines of every stream so far
static std::string BridgeLog()
{
    std::string s; std::error_code ec;
    for (const auto& f : std::filesystem::directory_iterator(pm_env_wstr(L"PUSHMPC_DATA_DIR") + L"\\logs", ec)) { std::ifstream in(f.path(), std::ios::binary); std::stringstream ss; ss << in.rdbuf(); s += ss.str(); }
    return s;
}
static int Told(const char* line) { const std::string s = BridgeLog(); int n = 0; for (size_t at = 0; (at = s.find(line, at)) != std::string::npos; ++at) ++n; return n; }

// a film of either player leaves what its pictures cost in the one store, where the next plan of every player reads it
static void TestFilmCost()
{
    std::printf("== 1c. what a film costs is kept\n");
    // the first is said when a film's times first became its costs: the look at the card's other programs takes its time on a full PC, and no figure counts without it
    const FilmCost cost; constexpr char kTaught[] = "frame generation times ran at another count", kRefused[] = "the store could not be written"; constexpr double kMostS = 90; constexpr int kLook = 50;
    for (int player : { PM_PC_PLAYER_VLC, PM_PC_PLAYER_KODI }) {
        FilmCost::Forget();
        pm_pc_cfg c = Base(2); c.player = player; int k = 0; char err[256] = "";
        pm_pc* pc = open_(&c, &k, err, sizeof(err)); CHECK(pc != nullptr, "player %d: %s", player, err); if (!pc) return;
        Planes a = Flat(W, H, 60); int64_t s = 0; const int taught = Told(kTaught), refused = Told(kRefused); bool figure = false; double at = 0;
        for (const double from = pm::MonoS(); !figure && at < kMostS; Sleep(5), ++s, at = pm::MonoS() - from) {
            Sink out; out.w = W; out.h = H;
            if (push_(pc, &a.p, s * 417083, s == 0, err, sizeof(err)) != 0) { CHECK(false, "player %d, picture %lld: %s", player, (long long)s, err); break; }
            for (int polls = 0; polls < 4 && poll_(pc, 0, SinkDest, SinkDone, &out, err, sizeof(err)) > 0; ++polls) {}
            if (s % kLook == 0) figure = Told(kTaught) > taught;
        }
        close_(pc); const bool no = Told(kRefused) > refused;
        std::printf("  player %d: %lld pictures in %.1f s, a figure %d, refused by the store %d\n", player, (long long)s, at, figure, no);
        CHECK(FilmCost::Stored() && !no, "player %d: no cost in the store: %lld pictures in %.1f s, %s, %s", player, (long long)s, at, figure ? "a figure was made" : "no figure was good enough", no ? "the store refused it" : "the store refused nothing");
    }
    FilmCost::Forget();
}

// a multiplier pinned above what the method makes: both log lines of the plan say why it is lower, in the plan's own sentence
static void TestPinnedReason()
{
    std::printf("== 1d. a pinned multiplier above the method's most\n");
    pm_pc_cfg c = Base(8); int k = 0, dk = 8; char err[256] = "", said[256] = "";
    for (const wchar_t* word : { L"DLSSG", L"FSR", L"NVOF" }) {   // a method with fewer than 8 that this PC's card may run
        if (dk != 8) break;
        CHECK(pm::test::SeedSetting(pm::settings::kRow_fgMethod, word), "store %ls", word);
        decide_(&c, &dk, said, sizeof(said));
    }
    if (dk == 8 || dk < 2) std::printf("  NOT EXERCISED: no method here stops below 8x (x%d)\n", dk);
    else if (pm_pc* pc = open_(&c, &k, err, sizeof(err))) {
        const std::string log = describe_(pc);
        std::printf("  decided x%d: %s\n  opened x%d: %s\n", dk, said, k, log.c_str());
        CHECK(std::strstr(said, "stopped at: 8x asked; "), "a pin above the method's most: the decision says why (%s)", said);
        CHECK(k < 8 && log.find("stopped at: 8x asked; ") != std::string::npos, "a pin above the method's most: the log says why (%s)", log.c_str());
        close_(pc);
    } else CHECK(false, "a pin above the method's most: open: %s", err);
    CHECK(pm::test::SeedSetting(pm::settings::kRow_fgMethod, L"Auto"), "store Auto again");
}

// the caller's player names its route (the log, the settings it takes); what the core is asked for stays the same, with an output size and without
static void TestPlayer()
{
    std::printf("== 1e. the caller's player\n");
    CHECK(pm::test::SeedSetting(pm::settings::kRow_frameLog, L"On"), "store a setting no bridge route takes");
    for (int sr : { 0, 1 }) {
        std::string asked[2]; pm_pc_info got[2] = {};
        for (int player : { PM_PC_PLAYER_VLC, PM_PC_PLAYER_KODI }) {
            pm_pc_cfg c = Base(1); int k = 0; char err[256] = "";
            c.sr = sr; c.out_width = 1920; c.out_height = 1080; c.player = player;
            pm_pc_cfg other = c; other.smoother = 4; if (pm_pc* o = open_(&other, &k, err, sizeof(err))) close_(o);   // so the next open sends its settings
            const size_t was = StubLog().size(), said = BridgeLog().size();
            pm_pc* pc = open_(&c, &k, err, sizeof(err)); CHECK(pc != nullptr, "player %d, sr %d: %s", player, sr, err); if (!pc) continue;
            CHECK(StubLog().size() > was, "player %d, sr %d: nothing was asked of the core", player, sr);
            asked[player] = LastSettings(); got[player] = Info(pc); close_(pc);
            const std::string log = BridgeLog().substr(said);
            const char* name = pm::kRoutes[player == PM_PC_PLAYER_KODI ? pm::kRoutePcKodi : sr ? pm::kRoutePcBridgeSr : pm::kRoutePcBridgeFg].label;
            CHECK(log.find(std::string("settings this player does not take (") + name + "): ") != std::string::npos && log.find(std::string(name) + ": ") != std::string::npos, "player %d, sr %d: the log does not name %s:\n%s", player, sr, name, log.c_str());
            CHECK(player == PM_PC_PLAYER_VLC || log.find("VLC") == std::string::npos, "sr %d: Kodi's log names VLC:\n%s", sr, log.c_str());
        }
        CHECK(!asked[0].empty() && asked[0] == asked[1] && !memcmp(&got[0], &got[1], sizeof(got[0])), "sr %d: Kodi asks the core for something else:\n  %s\n  %s", sr, asked[0].c_str(), asked[1].c_str());
    }
    CHECK(pm::test::SeedSetting(pm::settings::kRow_frameLog, L"Off"), "store Off again");
}

// the status text: asked for without an instance, made for the size asked for, Off and on again while the film plays, and the core hears nothing of it
static void TestStatus()
{
    std::printf("== 1f. the status text\n");
    using Parts = std::vector<pm_status_part>;
    struct Got { Parts parts; std::vector<uint8_t> px; bool ink = false; };
    int hdr = 0, scaler = 0; uint32_t size = sizeof(pm_status_ask);   // what the module says of VLC's output; an older module's struct
    const auto ask = [&](int w, int h, Got& g) {
        g = {};
        pm_status_ask a{ size, w, h, PM_STATUS_FILM, 48, hdr, scaler };
        return status_(&a, [](void* u, int, const pm_status_part* p, ptrdiff_t* stride) -> uint8_t* {
            Got& g = *static_cast<Got*>(u); g.parts.push_back(*p); g.px.assign(size_t(p->w) * p->h * 4, 0); *stride = ptrdiff_t(p->w) * 4; return g.px.data(); }, &g);
    };
    Got g; CHECK(ask(W, H, g) == -1 && g.parts.empty(), "nobody plays: an answer all the same");
    const auto store = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_osd, word), "store %ls", word); };
    store(L"Always");
    pm_pc_cfg c = Base(2); int k = 0; char err[256] = "";
    pm_pc* pc = open_(&c, &k, err, sizeof(err)); CHECK(pc != nullptr, "%s", err); if (!pc) return;
    Planes f = Flat(W, H, 60); int64_t n = 0;
    const auto until = [&](bool on, int w, int h) {   // a film that plays on, until the box is there or gone: 5 s at most
        for (int i = 0; i < 250; ++i) {
            Sink s; s.w = W; s.h = H;
            if (push_(pc, &f.p, n * 416667, n == 0, err, sizeof(err)) < 0) { CHECK(false, "push: %s", err); break; }
            ++n; (void)poll_(pc, 20, SinkDest, SinkDone, &s, err, sizeof(err));
            if ((ask(w, h, g) > 0) == on) return true;
            Sleep(20);
        }
        return false;
    };
    const auto lies = [&](int w, int h) { bool in = !g.parts.empty(); for (const auto& p : g.parts) in = in && p.x >= 0 && p.y >= 0 && p.x + p.w <= w && p.y + p.h <= h && p.serial; return in; };
    CHECK(until(true, 3840, 2160) && lies(3840, 2160), "Always: no box at 3840x2160");
    const int big = g.parts.empty() ? 0 : g.parts[0].h; size_t ink = 0; for (size_t i = 3; i < g.px.size(); i += 4) ink += g.px[i] == 255;
    CHECK(ink > 200, "the box has no letters: %zu full pixels", ink);
    CHECK(until(true, int(W), int(H)) && lies(int(W), int(H)) && big > g.parts[0].h, "the box is not made for the size asked for: %d rows at 2160, %d at 720", big, g.parts.empty() ? 0 : g.parts[0].h);
    const std::string was = LastSettings(), says = describe_(pc);
    store(L"Off"); CHECK(until(false, int(W), int(H)), "Off: the box stays");
    store(L"Always"); CHECK(until(true, int(W), int(H)), "on again: no box");
    const auto other = [&](const std::vector<uint8_t>& than) { for (int i = 0; i < 100; ++i, Sleep(20)) if (ask(int(W), int(H), g) > 0 && g.px != than) return true; return false; };
    std::vector<uint8_t> sdr = g.px; hdr = 1; CHECK(other(sdr), "the output shows it in HDR: the box says nothing of it");
    size = offsetof(pm_status_ask, hdr); sdr = g.px; CHECK(other(sdr), "an older module's question: the box still says HDR");
    size = offsetof(pm_status_ask, scaler); sdr = g.px; CHECK(other(sdr), "a module that knows no scaler yet: the box forgets the HDR");
    size = sizeof(pm_status_ask); hdr = 0; scaler = PM_STATUS_SCALER_NIS; sdr = g.px; CHECK(other(sdr), "the output enlarges it: the box says nothing of it"); scaler = 0;
    CHECK(LastSettings() == was && says == describe_(pc), "the status text opened something again: %s", describe_(pc));
    close_(pc);
    CHECK(ask(W, H, g) == -1, "the film ended: an answer all the same");
    pm_status_ask bare{}; CHECK(status_(&bare, nullptr, nullptr) == -1, "an ask without its size");
    store(L"Brief");
}

// SDR to HDR for a player whose own output draws it: what the bridge decides for a source, a screen and the user's settings
static void TestHdr()
{
    std::printf("== 1f. SDR to HDR for the player's own output\n");
    const struct { const char* name; int player, sr, transfer; const wchar_t *screen, *stored; int method; const char* says; int rtx = -1; int shows = 0, real = 1; double bits = 0; pm::HdrBoost boost = pm::HdrBoost::Medium; } rows[] = {   // rtx: RTX Video HDR asked for, and the caller can (1) or cannot (0) draw it; shows: the caller shows HDR10 pictures of the core
        { "a screen without HDR", PM_PC_PLAYER_VLC, 1, 1, L"SDR", L"Auto", PM_PC_HDR_OFF, "off, " },
        { "an HDR film", PM_PC_PLAYER_VLC, 1, 16, L"HDR", L"Auto", PM_PC_HDR_OFF, "off, " },
        { "VLC's filter", PM_PC_PLAYER_VLC, 0, 1, L"HDR", L"Auto", PM_PC_HDR_OFF, "PushMPC's video output for VLC does it" },
        { "Kodi", PM_PC_PLAYER_KODI, 1, 1, L"HDR", L"Auto", PM_PC_HDR_OFF, "Kodi 21 shows every picture" },
        { "VLC's output on an HDR screen", PM_PC_PLAYER_VLC, 1, 1, L"HDR", L"Auto", PM_PC_HDR_CURVE, "on, Windows HDR is on" },
        { "VLC's output, a high bit rate", PM_PC_PLAYER_VLC, 1, 1, L"HDR", L"Auto", PM_PC_HDR_CURVE, "on, Windows HDR is on", -1, 0, 1, 1e9, pm::HdrBoost::High },
        { "RTX Video HDR", PM_PC_PLAYER_VLC, 1, 1, L"HDR", L"Auto", PM_PC_HDR_RTX, "RTX Video HDR, peak", 1 },
        { "RTX Video HDR, software pictures", PM_PC_PLAYER_VLC, 1, 1, L"HDR", L"Auto", PM_PC_HDR_CURVE, "this player cannot run it for these pictures", 0 },
        { "Off by the user", PM_PC_PLAYER_VLC, 1, 1, L"HDR", L"Off", PM_PC_HDR_OFF, "off" },
        { "Kodi 22", PM_PC_PLAYER_KODI, 1, 1, L"HDR", L"Auto", PM_PC_HDR_CURVE, "on, Windows HDR is on", -1, 1 },
        { "Kodi 22 at the source size, SDR to HDR its only work", PM_PC_PLAYER_KODI, 0, 1, L"HDR", L"Auto", PM_PC_HDR_CURVE, "on, Windows HDR is on", -1, 1, PM_PC_AUTO },
        { "Kodi 22, real pictures its own", PM_PC_PLAYER_KODI, 0, 1, L"HDR", L"Auto", PM_PC_HDR_OFF, "off, ", -1, 1, 0 },
        { "Kodi 22, a screen without HDR", PM_PC_PLAYER_KODI, 0, 1, L"SDR", L"Auto", PM_PC_HDR_OFF, "off, ", -1, 1, PM_PC_AUTO },
        { "Kodi 22, Off by the user", PM_PC_PLAYER_KODI, 0, 1, L"HDR", L"Off", PM_PC_HDR_OFF, "off", -1, 1, PM_PC_AUTO },
    };
    for (const auto& r : rows) {
        CHECK(pm::test::SeedSetting(pm::settings::kRow_sdrToHdr, r.stored), "store %ls", r.stored);
        CHECK(pm::test::SeedSetting(pm::settings::kRow_hdrMethod, r.rtx < 0 ? L"Auto" : L"RTX"), "store the method");
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_SCREEN", r.screen);
        pm_pc_cfg c = Base(1); c.player = r.player; c.sr = r.sr; c.out_width = 1920; c.out_height = 1080; c.transfer = r.transfer; c.rtx_hdr = r.rtx > 0; c.shows_hdr10 = r.shows; c.real_out = r.real; c.h264_bits = r.bits;
        pm_pc_hdr_info i = { sizeof(i), -1 }; char err[256] = "";
        const size_t was = StubLog().size();
        CHECK(hdr_(&c, &i, err, sizeof(err)) == 0, "%s: %s", r.name, err);
        std::printf("  %s: method %d, power %.1f, white %.0f, gain %.3f, average %.0f (%s)\n", r.name, i.method, i.gamma, i.white, i.gain, i.average, err);
        CHECK(i.method == r.method && std::strstr(err, r.says), "%s: method %d, want %d (%s)", r.name, i.method, r.method, err);
        CHECK(StubLog().size() == was, "%s: the core was asked for something", r.name);
        if (r.shows) {   // what the caller gets: the core's own HDR10 pictures, every one of them, with these numbers; else as without the word
            if (!r.sr) c.smoother = r.method ? 1 : 2;
            int outputs = 0; pm_pc* pc = open_(&c, &outputs, err, sizeof(err)); CHECK(pc != nullptr, "%s: open: %s", r.name, err);
            if (!pc) continue;
            const pm_pc_info o = Info(pc);
            CHECK((std::string(describe_(pc)).find("HDR10") != std::string::npos) == (r.method != 0) && o.hdr.method == r.method && (!r.method || (o.real_out == 1 && o.hdr.white == i.white && o.hdr.gain == i.gain && o.hdr.average == i.average)), "%s: method %d, real %d: %s", r.name, o.hdr.method, o.real_out, describe_(pc));
            pm_pc_info old = {}; old.struct_size = offsetof(pm_pc_info, hdr); old.hdr.method = -1;
            CHECK(output_(pc, &old) == 0 && old.width == o.width && old.hdr.method == -1, "%s: an older caller's pm_pc_info", r.name);
            close_(pc);
        }
        if (i.method != PM_PC_HDR_CURVE || r.shows) continue;
        const pm::hdr::SdrCurve k = pm::hdr::SdrCurveFor(pm::BoostTimes(r.boost), 1000, 400, false);   // the policy's "hdr.boost" rows: 8 bit, the bit rate unknown or high
        CHECK(i.gamma == k.gamma && i.white == k.white && i.gain == k.gain && i.average == k.average, "%s: not the curve's own numbers", r.name);
        int outputs = 0; pm_pc* pc = open_(&c, &outputs, err, sizeof(err)); CHECK(pc != nullptr, "%s: open: %s", r.name, err);   // the upscaler beside it: the core stays SDR, the output draws
        if (pc) { CHECK(std::string(describe_(pc)).find("HDR10") == std::string::npos && Info(pc).sr == 1, "%s: the core makes HDR too: %s", r.name, describe_(pc)); close_(pc); }
    }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_SCREEN", nullptr);
    CHECK(pm::test::SeedSetting(pm::settings::kRow_hdrMethod, L"Auto"), "store the method again");
    CHECK(pm::test::SeedSetting(pm::settings::kRow_sdrToHdr, L"Auto"), "store Auto again");
    pm_pc_hdr_info brief = { 8 }; pm_pc_cfg c = Base(1); char err[256] = "";
    CHECK(hdr_(&c, &brief, err, sizeof(err)) < 0, "a short answer struct must be refused");
}

// Neural Rendering changes every picture, so it runs only where the real ones are pushcore's too: the caller says whether it can take them
static void TestNr()
{
    std::printf("== 1b. Neural Rendering\n");
    const auto store = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_cleanUp, word), "store %ls", word); };
    const struct { const wchar_t* word; int smoother, realOut, k, real, nr; const char* note; int sr = 0; } rows[] = {
        { L"Off",    2, PM_PC_AUTO, 2, 0, 0, "" },                                    // the default: the player's own real pictures, as before
        { L"Custom", 2, 0,          2, 0, 0, "Neural Rendering off, this player" },   // a caller that cannot take them
        { L"Custom", 2, PM_PC_AUTO, 2, 1, 1, "Neural Rendering on" },
        { L"Custom", 1, PM_PC_AUTO, 1, 1, 1, "Neural Rendering on" },                 // one picture per source frame: pushcore is still wanted
        { L"Custom", 2, 1,          2, 1, 1, "Neural Rendering on", 1 },              // with pushcore's upscaler
        { L"Custom", 1, 1,          1, 1, 1, "Neural Rendering on", 1 },
        { L"Off",    1, 1,          1, 1, 0, "", 1 } };                               // the upscaler alone is no such work
    for (const auto& r : rows) {
        store(r.word);
        pm_pc_cfg c = Base(r.smoother); c.real_out = r.realOut;
        if (r.sr) { c.sr = 1; c.out_width = 2560; c.out_height = 1440; }
        int k = 0, dk = 0; char err[256] = "";
        const int wanted = decide_(&c, &dk, err, sizeof(err));
        CHECK(dk == r.k && wanted == (r.k == 1 && r.nr ? 1 : 0), "%ls: decided x%d, %d (%s)", r.word, dk, wanted, err);
        pm_pc* pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "%ls: open: %s", r.word, err);
        if (!pc) continue;
        const pm_pc_info i = Info(pc); const std::string said = describe_(pc), core = LastSettings();
        std::printf("  %ls, real_out %d: %s\n", r.word, r.realOut, said.c_str());
        CHECK(k == r.k && i.real_out == r.real && core.find(std::format(" nr {}", r.nr)) != std::string::npos, "%ls: x%d real_out %d, core: %s", r.word, k, i.real_out, core.c_str());
        CHECK(*r.note ? said.find(r.note) != std::string::npos : said.find("Neural Rendering") == std::string::npos, "%ls: the log says %s", r.word, said.c_str());
        Planes a = Flat(W, H, 60), b = Flat(W, H, 180);
        CHECK(push_(pc, &a.p, 0, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 417083, 0, err, sizeof(err)) == 0, "push: %s", err);
        const int want = r.real ? r.k + 1 : r.k - 1;
        Sink s; s.w = i.width; s.h = i.height; Pump(pc, s, want);
        for (int g = 0; g < 4; ++g) poll_(pc, 20, SinkDest, SinkDone, &s, err, sizeof(err));
        CHECK(s.done == want, "%ls: %d pictures, want %d", r.word, s.done, want);
        close_(pc);
    }
    // switched while the stream plays (Auto: on while measuring, off for a hand-drawn picture, on for film): real_out follows, and the caller reads it back
    store(L"Auto");
    pm_pc_cfg c = Base(2); c.real_out = PM_PC_AUTO; int k = 0; char err[256] = "";
    pm_pc* pc = open_(&c, &k, err, sizeof(err)); CHECK(pc != nullptr, "Auto open: %s", err);
    if (pc) {
        for (int cls : { 0, 1, 3 }) {
            c.content_class = cls; if (cls) CHECK(update_(pc, &c, err, sizeof(err)) == 0, "Auto, class %d: %s", cls, err);
            const int on = cls != 1;
            CHECK(Info(pc).real_out == on && LastSettings().find(std::format(" nr {}", on)) != std::string::npos, "Auto, class %d: real_out %d, core: %s", cls, Info(pc).real_out, LastSettings().c_str());
        }
        close_(pc);
    }
    store(L"Off");
}

// A file whose cadence changes: once both cadences are sustained (3 x 32 pictures each) the pictures are 1 / 120 s apart whatever plays, every one is
// delivered, and 30p first takes one new setup (24p needs the larger count); pure files and a caller's speed of 1.5 keep their one count.
// 120 Hz: 24 x 5 = 30 x 4 (the stub makes at most 8). The caller is VLC's: the count first (pm_pc_pair), then its own picture times, then the push
static void TestPair()
{
    std::printf("== 1c. a file of two cadences\n");
    struct Part { double fps; int n; };
    const struct { const char* name; int tag, sr; double speed; std::vector<Part> parts; int from, setups, k; } rows[] = {
        { "24p, 30p, 24p, 30p", 24, 0, 1, { { 24, 110 }, { 30, 120 }, { 24, 60 }, { 30, 60 } }, 205, 0, 0 },
        { "30p, 24p, 30p", 30, 0, 1, { { 30, 110 }, { 24, 130 }, { 30, 60 } }, 205, 1, 0 },
        { "24p, 30p, 24p with the upscaler", 24, 1, 1, { { 24, 110 }, { 30, 110 }, { 24, 20 } }, 205, 0, 0 },
        { "pure 24p", 24, 0, 1, { { 24, 220 } }, 1, 0, 5 },
        { "pure 30p", 30, 0, 1, { { 30, 220 } }, 1, 0, 4 },
        { "pure 24p, then at 1.5 x speed", 24, 0, 1.5, { { 24, 110 }, { 24, -220 } }, 1, 0, 5 } };   // n < 0: at the row's speed
    for (const auto& r : rows) {
        pm_pc_cfg c = Base(0); c.width = kDatesW; c.height = kDatesH; c.fps_num = r.tag; c.display_hz = 120;
        if (r.sr) { c.sr = 1; c.out_width = 2 * kDatesW; c.out_height = 2 * kDatesH; }
        int k = 0; char err[256] = "";
        pm_pc* pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "%s: open: %s", r.name, err);
        if (!pc) continue;
        const pm_pc_info info = Info(pc);
        Planes a = Flat(kDatesW, kDatesH, 60), b = Flat(kDatesW, kDatesH, 180);
        double t = 0, worst = 0; int64_t prev = 0; int s = 0, setups = 0, from = r.setups ? INT_MAX : r.from, missing = 0, worstAt = 0, counts = 0;
        for (const Part& p : r.parts) for (int i = 0; i < std::abs(p.n); ++i, ++s) {
            const double speed = p.n < 0 ? r.speed : 1;
            if (s) t += 1000.0 / p.fps / speed;
            const int64_t pts = int64_t(std::llround(t)) * 10000;   // whole ms, as Matroska
            int pk = info.k, most = info.k, again = 0;
            if (pair_) again = pair_(pc, pts, s == 0, speed, &pk, &most, err, sizeof(err));
            CHECK(again >= 0 && pk <= most, "%s: picture %d: pair %d (%s)", r.name, s, again, err);
            if (again == 1) ++setups, from = s - 1;   // the new graph runs from the picture before
            CHECK(push_(pc, s % 2 ? &a.p : &b.p, pts, s == 0, err, sizeof(err)) == 0, "%s: push %d: %s", r.name, s, err);
            counts += r.k && pk != r.k;
            if (s) {
                const double step = double(pts - prev) / 1e4 / pk * speed;
                if (s > from && !r.k && std::fabs(step - 1000.0 / 120) > worst) worst = std::fabs(step - 1000.0 / 120), worstAt = s;
                Sink out; out.w = info.width; out.h = info.height;
                const int want = info.real_out ? pk : pk - 1;
                Pump(pc, out, want);
                for (int j = 1; j < pk; ++j) {   // each picture the caller laid out is delivered at its time (half a step)
                    const int64_t at = prev + (pts - prev) * j / pk;
                    missing += std::none_of(out.pts.begin(), out.pts.end(), [&](int64_t o) { return std::llabs(o - at) <= (pts - prev) / pk / 2; });
                }
            }
            prev = pts;
        }
        std::printf("  %s: %d pictures, the farthest step %.2f ms off 1/120 s (picture %d), %d setups, %d not delivered\n", r.name, s, worst, worstAt, setups, missing);
        CHECK(worst < 0.5, "%s: a step %.2f ms off the one on-screen rate at picture %d", r.name, worst, worstAt);
        CHECK(setups == r.setups && missing == 0 && counts == 0, "%s: %d setups (want %d), %d pictures not delivered, %d pairs at another count", r.name, setups, r.setups, missing, counts);
        close_(pc);
    }
}

static void TestSrPlanes()
{
    std::printf("== 2. ABI 3, sr to 2560x1440 (planes)\n");
    pm_pc_cfg c = Base(2);
    c.sr = 1; c.out_width = 2560; c.out_height = 1440;
    int k = 0; char err[256] = "";
    pm_pc* pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "sr open: %s", err);
    if (!pc) return;
    pm_pc_info i = Info(pc);
    std::printf("  %s\n  out %ux%u sr %d method %u anime %d real_out %d\n", describe_(pc), i.width, i.height, i.sr, i.sr_method, i.anime_model, i.real_out);
    CHECK(i.width == 2560 && i.height == 1440 && i.sr == 1 && i.real_out == 1 && i.anime_model == -1, "sr output");
    CHECK(i.sr_method == PUSHCORE_SR_METHOD_RTX, "the default upscaler on an RTX-class core (%u)", i.sr_method);
    CHECK(LastSettings().find("sr 1 target 0") != std::string::npos, "stub got sr with the 1440p target: %s", LastSettings().c_str());
    Planes a = Flat(W, H, 60), b = Flat(W, H, 180);
    CHECK(push_(pc, &a.p, 0, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 417083, 0, err, sizeof(err)) == 0, "push: %s", err);
    Sink s; s.w = i.width; s.h = i.height;
    Pump(pc, s, 3);
    for (int g = 0; g < 4; ++g) poll_(pc, 20, SinkDest, SinkDone, &s, err, sizeof(err));
    if (work_) CHECK(work_(pc, PM_PC_WORK_COPY, 1.5) == 0 && work_(pc, PM_PC_WORK_LOOK, 0.5) == 0 && work_(pc, 1, 1) == -1 && work_(pc, PM_PC_WORK_LOOK, 0) == -1 && work_(nullptr, PM_PC_WORK_LOOK, 1) == -1,
                     "the caller's own work is taken, what is none is not");
    std::printf("  %d pictures out:", s.done);
    for (int j = 0; j < s.done; ++j) std::printf(" %lld:%.1f", (long long)s.pts[size_t(j)], MeanY(s.bufs[size_t(j)], s.w, s.h));
    std::printf("\n");
    CHECK(s.done == 3, "real, generated, real at the output size (%d)", s.done);
    if (s.done == 3) {
        CHECK(s.pts[0] == 0 && s.pts[2] == 417083, "the real frames keep their times");
        CHECK(std::fabs(MeanY(s.bufs[0], s.w, s.h) - 60) < 1.5 && std::fabs(MeanY(s.bufs[1], s.w, s.h) - 120) < 3 && std::fabs(MeanY(s.bufs[2], s.w, s.h) - 180) < 1.5,
              "pictures 60 / 120 / 180");
    }

    std::printf("== 3. pm_pc_update\n");
    CHECK(flush_(pc) == 0, "a seek: nothing plays, an update goes in place");
    pm_pc_cfg u = c;
    u.content_class = 1; u.anime_model = 0;   // drawn: the caller's switch runs ArtCNN C4F16
    int r = update_(pc, &u, err, sizeof(err));
    i = Info(pc);
    std::printf("  update -> %d (%s); %s\n", r, err, describe_(pc));
    CHECK(r == 0 && i.sr_method == PUSHCORE_SR_METHOD_PMML && i.anime_model == 0 && i.width == 2560 && i.height == 1440 && i.updates == 1, "anime upscaler at the same size");
    CHECK(LastSettings().find("settings reload sr 1 target 0 method 6 model 0") != std::string::npos, "stub reloaded with PMML: %s", LastSettings().c_str());
    CHECK(StubLog().find("setSettings") != std::string::npos, "warm: setSettings + reload");
    err[0] = 0;
    CHECK(update_(pc, &u, err, sizeof(err)) == 1, "the same values: nothing to do");
    u.anime_model = PM_PC_ANIME_NONE; u.content_class = 3;
    CHECK(update_(pc, &u, err, sizeof(err)) == 0 && Info(pc).sr_method == PUSHCORE_SR_METHOD_RTX && Info(pc).anime_model == -1, "back to Video Super Resolution: %s", err);
    u.anime_model = 1;   // a _DS model asked for: the caller's choice is honoured (its switch keeps _DS to hand-drawn)
    CHECK(update_(pc, &u, err, sizeof(err)) == 0 && Info(pc).anime_model == 1, "a _DS model when asked");
    pm_pc_cfg bad = u; bad.out_width = 3840; bad.out_height = 2160;
    CHECK(update_(pc, &bad, err, sizeof(err)) < 0, "another output size must be refused");
    std::printf("  refused: %s\n", err);
    CHECK(Info(pc).k == k && k == 2, "the multiplier stays the open's");
    // still running after the updates
    Sink s2; s2.w = i.width; s2.h = i.height;
    CHECK(push_(pc, &a.p, 834166, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 1251249, 0, err, sizeof(err)) == 0, "push after update: %s", err);
    Pump(pc, s2, 3);
    CHECK(s2.done == 3, "pictures after the update (%d)", s2.done);
    close_(pc);
}

// VLC's software decoding: black and white come back as the codes of the file's own range (the real pictures between them are the player's own)
static void TestRange()
{
    const struct { const char* name; int range, black, white; } rows[] = { { "limited", 1, 16, 235 }, { "full", 2, 0, 255 } };
    for (const auto& r : rows) {
        pm_pc_cfg c = Base(2); c.range = r.range; c.real_out = 1;
        int k = 0; char err[256] = "";
        pm_pc* pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "%s range: open: %s", r.name, err);
        if (!pc) continue;
        Planes a = Flat(W, H, r.black), b = Flat(W, H, r.white);
        CHECK(push_(pc, &a.p, 0, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 417083, 0, err, sizeof(err)) == 0, "%s range: push: %s", r.name, err);
        Sink s; s.w = W; s.h = H;
        Pump(pc, s, 3);
        CHECK(s.done == 3, "%s range: %d pictures of 3", r.name, s.done);
        if (s.done == 3) {
            const double black = MeanY(s.bufs[0], W, H), white = MeanY(s.bufs[2], W, H);
            std::printf("  %s range: black %.1f, white %.1f\n", r.name, black, white);
            CHECK(std::fabs(black - r.black) < 1 && std::fabs(white - r.white) < 1, "%s range: black %.1f, white %.1f, want %d and %d", r.name, black, white, r.black, r.white);
        }
        close_(pc);
    }
}

// an upscaler that stops while the file plays (PUSHCORE_STUB_SR_LOST, its word for it): the next choice goes in at a push, once; when that stops too, nothing more
static void TestLost()
{
    std::printf("== 3b. a lost upscaler\n");
    pm_pc_cfg c = Base(2);
    c.sr = 1; c.out_width = 2560; c.out_height = 1440;
    int k = 0; char err[256] = "";
    const auto loses = [](uint32_t method) { SetEnvironmentVariableA("PUSHCORE_STUB_SR_LOST", std::to_string(method).c_str()); };
    loses(PUSHCORE_SR_METHOD_RTX);
    pm_pc* pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "open: %s", err);
    if (!pc) { SetEnvironmentVariableA("PUSHCORE_STUB_SR_LOST", nullptr); return; }
    Planes a = Flat(W, H, 60), b = Flat(W, H, 180);
    Sink s; s.w = 2560; s.h = 1440; int64_t pts = 0;
    const auto play = [&] {   // the bridge asks the core once a second
        Sleep(1100);
        for (int i = 0; i < 4; ++i, pts += 417083) { CHECK(push_(pc, i & 1 ? &b.p : &a.p, pts, pts == 0, err, sizeof(err)) == 0, "push: %s", err); for (int g = 0; g < 4; ++g) poll_(pc, 20, SinkDest, SinkDone, &s, err, sizeof(err)); }
        return Info(pc);
    };
    play(); pm_pc_info i = play();
    std::printf("  %s\n", describe_(pc));
    const unsigned next = i.sr_method;   // Auto's choice without the lost one (the stub core offers every upscaler)
    CHECK(next != PUSHCORE_SR_METHOD_RTX && next < PUSHCORE_SR_METHOD_PLAIN && i.width == 2560 && i.height == 1440 && i.k == k && i.updates == 1, "the next choice runs at the same size and rate (method %u, %d updates)", i.sr_method, i.updates);
    const std::string one = describe_(pc);
    CHECK(one.ends_with("; RTX VSR: stopped while this file played"), "the status says what stopped: %s", one.c_str());
    const int before = s.done;
    loses(next);
    play(); i = play();
    CHECK(i.sr_method == PUSHCORE_SR_METHOD_PLAIN && i.updates == 1 && s.done == before + 8 * k, "the next choice stops too: the plain resize stays, no rebuild, every picture comes (method %u, %d updates, %d of %d)", i.sr_method, i.updates, s.done - before, 8 * k);
    const std::string both = describe_(pc);
    CHECK(both.ends_with("; upscaler: plain resize (the next choice stopped too)") && both.find("while this file played") == std::string::npos, "the status says that the plain resize stays, once: %s", both.c_str());
    SetEnvironmentVariableA("PUSHCORE_STUB_SR_LOST", nullptr);
    close_(pc);
}

// a change while pictures play and a graph whose open the test holds: no call waits for it, every picture of every pair comes, and the caller's next pair is told when
// the new graph runs. Planes, the measured class as the caller hands it over
static void TestBeside()
{
    std::printf("== 3c. a change while pictures play\n");
    pm_pc_cfg c = Base(2);
    c.sr = 1; c.out_width = 2560; c.out_height = 1440; c.range = 2;   // a full range file: its black and white stay 0 and 255 behind the change
    int k = 0; char err[256] = "";
    pm_pc* pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "open: %s", err);
    if (!pc) return;
    Planes a = Flat(W, H, 0), b = Flat(W, H, 255);
    Sink s; s.w = 2560; s.h = 1440; int pushed = 0, told = 0, toldAt = -1; double black = 255, white = 0;
    pm::test::OpenGate gate;
    const auto play = [&] {
        const int64_t pts = pushed * 417083ll; int pk = k, most = k;
        const int again = gate.Call("pair", [&] { return pair_(pc, pts, pushed == 0, 1.0, &pk, &most, err, sizeof(err)); });
        CHECK(again >= 0 && pk == k && most == k, "pair %d: %d, %d of %d (%s)", pushed, again, pk, most, err);
        if (again == 1) ++told, toldAt = pushed;
        CHECK(gate.Call("push", [&] { return push_(pc, pushed & 1 ? &b.p : &a.p, pts, pushed == 0, err, sizeof(err)); }) == 0, "push %d: %s", pushed, err);
        ++pushed;
        for (int g = 0; g < 400 && s.done < (pushed - 1) * k + 1; ++g) gate.Call("poll", [&] { return poll_(pc, 5, SinkDest, SinkDone, &s, err, sizeof(err)); });
        for (const auto& p : s.bufs) { const double y = MeanY(p, s.w, s.h); black = std::min(black, y); white = std::max(white, y); }
        s.bufs.clear(); s.pts.clear();
    };
    while (pushed < 6) play();
    black = 255; white = 0;
    pm_pc_cfg u = c; u.content_class = 1; u.anime_model = 0;
    const int from = pushed;
    const std::string wrong = gate.Beside([&] {
        const int r = gate.Call("update", [&] { return update_(pc, &u, err, sizeof(err)); });
        const pm_pc_info asked = Info(pc);
        CHECK(r == 0 && asked.sr_method == PUSHCORE_SR_METHOD_PMML && asked.anime_model == 0, "update -> %d (%s): the answer tells what is on its way (method %u)", r, err, asked.sr_method);
        CHECK(gate.Call("update", [&] { return update_(pc, &u, err, sizeof(err)); }) == 1, "the same values while it is on its way: nothing to do");
    }, [&] { return told > 0; }, play);
    CHECK(wrong.empty(), "%s", wrong.c_str());
    for (int i = 0; i < 6; ++i) play();
    CHECK(black < 1 && white > 254, "full range behind the change: black %.1f, white %.1f, want 0 and 255", black, white);
    const pm_pc_info i = Info(pc);
    std::printf("  %d pictures until the new graph ran, %d of %d pictures out\n  %s\n", toldAt - from, s.done, (pushed - 1) * k + 1, describe_(pc));
    CHECK(told == 1 && toldAt > from, "the next pair is told once when the new graph runs (%d times, at %d)", told, toldAt);
    CHECK(s.done == (pushed - 1) * k + 1, "every picture of every pair: %d of %d", s.done, (pushed - 1) * k + 1);
    CHECK(i.sr_method == PUSHCORE_SR_METHOD_PMML && i.anime_model == 0 && i.updates == 1 && i.k == k, "the new settings run (method %u, %d updates, x%d)", i.sr_method, i.updates, i.k);
    // two more, the second while the first still opens: it follows it, and the answer tells of the last one asked for
    pm_pc_cfg v = c, w = u; v.content_class = 3; v.anime_model = PM_PC_ANIME_NONE; w.anime_model = 1;
    told = 0;
    const std::string wrong2 = gate.Beside([&] {
        for (const pm_pc_cfg* n : { &v, &w }) CHECK(gate.Call("update", [&] { return update_(pc, n, err, sizeof(err)); }) == 0, "asked for while one is under way: %s", err);
        CHECK(Info(pc).anime_model == 1 && Info(pc).updates == 1, "the answer is the last one asked for (model %d, %d updates)", Info(pc).anime_model, Info(pc).updates);
    }, [&] { return told > 1; }, play);
    CHECK(wrong2.empty(), "two changes in a row: %s", wrong2.c_str());
    for (int j = 0; j < 6; ++j) play();
    const pm_pc_info last = Info(pc);
    std::printf("  two changes in a row: told %d times, %d of %d pictures out\n", told, s.done, (pushed - 1) * k + 1);
    CHECK(told == 2 && last.updates == 3 && last.sr_method == PUSHCORE_SR_METHOD_PMML && last.anime_model == 1, "both ran, the last one stays (told %d, %d updates, model %d)", told, last.updates, last.anime_model);
    CHECK(s.done == (pushed - 1) * k + 1, "no picture lost: %d of %d", s.done, (pushed - 1) * k + 1);
    close_(pc);
}

#include "pm_pc_late_rows.h"   // TestMost, TestCame: a film that falls behind

// the user changes a PushMPC setting while a film plays: the bridge reads it by itself, the new graph takes over and no picture is missing
static void TestUserSet()
{
    std::printf("== 3d. the user's own setting while pictures play\n");
    const auto store = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_cleanUp, word), "store %ls", word); };
    store(L"Off");
    pm_pc_cfg c = Base(2); c.real_out = 1;
    int k = 0; char err[256] = "";
    pm_pc* pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "open: %s", err);
    if (!pc) return;
    const std::string before = LastSettings();
    store(L"Custom");
    Planes a = Flat(W, H, 60), b = Flat(W, H, 180);
    Sink s; s.w = W; s.h = H; int pushed = 0, after = 0;
    const auto play = [&](auto&& until) {
        for (const ULONGLONG t0 = GetTickCount64(); !until() && GetTickCount64() - t0 < 15000; Sleep(20)) {
            CHECK(push_(pc, pushed & 1 ? &b.p : &a.p, pushed * 417083ll, pushed == 0, err, sizeof(err)) == 0, "push %d: %s", pushed, err);
            ++pushed;
            for (int g = 0; g < 400 && s.done < (pushed - 1) * k + 1; ++g) poll_(pc, 5, SinkDest, SinkDone, &s, err, sizeof(err));
        }
    };
    play([&] { return (after += Info(pc).updates > 0) > 6; });
    const pm_pc_info i = Info(pc); const std::string core = LastSettings();
    std::printf("  %d pictures pushed, %d out, %d updates; %s\n", pushed, s.done, i.updates, core.c_str());
    CHECK(before.find(" nr 0") != std::string::npos && core.find(" nr 1") != std::string::npos && i.updates == 1 && i.k == k, "the setting runs: %d updates, x%d; the core had %s, has %s", i.updates, i.k, before.c_str(), core.c_str());
    CHECK(s.done == (pushed - 1) * k + 1, "every picture: %d of %d", s.done, (pushed - 1) * k + 1);
    close_(pc);
    store(L"Off");
    // switched off as a whole, and on again: within the film, at the size the player was told, every picture of every pair; also where no second graph opens
    c = Base(2); c.sr = 1; c.out_width = 2560; c.out_height = 1440;
    pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "open: %s", err);
    if (!pc) return;
    Sink q; q.w = c.out_width; q.h = c.out_height; int given = 0, want = 0, wrong = 0;
    const auto pair = [&] {
        const int64_t pts = given * 417083ll; int pk = 0, most = 0;
        CHECK(pair_(pc, pts, given == 0, 1.0, &pk, &most, err, sizeof(err)) >= 0 && push_(pc, given & 1 ? &b.p : &a.p, pts, given == 0, err, sizeof(err)) == 0, "pair %d: %s", given, err);
        want += given++ ? pk : 1;
        for (int g = 0; g < 400 && q.done < want; ++g) poll_(pc, 5, SinkDest, SinkDone, &q, err, sizeof(err));
        wrong += !q.pts.size() || q.pts.back() != pts || std::fabs(MeanY(q.bufs.back(), q.w, q.h) - (given & 1 ? 60 : 180)) > 1.5;   // the film's own picture, whole
        q.bufs.clear(); q.pts.clear();
    };
    const auto runs = [&](bool stored, int id, int on, int count, const char* what) {
        const char* const row = pm::settings::kTable[id].key;
        const int was = Info(pc).updates, from = given;
        CHECK(stored, "store %s %d", row, on);
        for (const ULONGLONG t0 = GetTickCount64(); Info(pc).updates == was && GetTickCount64() - t0 < 20000; Sleep(20)) pair();
        const int after = given;
        for (int n = 0; n < 4; ++n) pair();
        const pm_pc_info now = Info(pc);
        std::printf("  %s %d, %s: %d pictures until it ran; sr %d, x%d, %ux%u; %d of %d out, %d wrong\n", row, on, what, after - from, now.sr, now.k, now.width, now.height, q.done, want, wrong);
        CHECK(now.updates == was + 1 && now.sr == on && now.k == count && now.width == 2560 && now.height == 1440 && q.done == want && !wrong, "%s %d during play, %s: %d updates, sr %d, x%d, %ux%u, %d of %d pictures, %d wrong",
              row, on, what, now.updates - was, now.sr, now.k, now.width, now.height, q.done, want, wrong);
    };
    const auto switched = [&](int on, const char* what) { runs(pm::test::SeedSwitch(pm::settings::kRow_enable, DWORD(on)), pm::settings::kRow_enable, on, on ? 2 : 1, what); };
    const auto sharper = [&](const wchar_t* word, int on) { runs(pm::test::SeedSetting(pm::settings::kRow_sharper, word), pm::settings::kRow_sharper, on, 2, "a second graph"); };
    for (int n = 0; n < 4; ++n) pair();
    switched(0, "a second graph"); switched(1, "a second graph");
    sharper(L"Off", 0); sharper(L"Auto", 1);   // the upscaler alone: the plain resize to the player's size, the added pictures go on
    SetEnvironmentVariableA("PUSHCORE_STUB_FULL_FAIL", "1");
    switched(0, "in its place"); switched(1, "in its place");
    SetEnvironmentVariableA("PUSHCORE_STUB_FULL_FAIL", nullptr);
    CHECK(pm::test::SeedSwitch(pm::settings::kRow_enable, 1), "store Enable 1");
    close_(pc);
}

static void TestDrawn()
{
    std::printf("== 4. Auto's drawn treatment\n");
    char err[256] = ""; int k = 0;
    // held frames: Auto runs them only for a caller that waits; hand-drawn gets the sign hold where Auto keeps it (line art: off in Auto, P27)
    pm_pc_cfg c = Base(2);
    c.real_out = 1; c.held_wait = 1; c.held_frames = PM_PC_AUTO; c.deband = PM_PC_AUTO; c.content_class = 1;
    pm_pc* pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "open: %s", err);
    if (!pc) return;
    pm_pc_info i = Info(pc);
    std::printf("  hand-drawn, waits: %s\n", describe_(pc));
    CHECK(i.held_frames >= 1 && i.width == W && i.real_out == 1, "held-frame re-timing on (%d)", i.held_frames);
    const uint32_t handFlags = i.hold_flags;
    if (i.deband) CHECK(i.deband_strength == PUSHCORE_DEBAND_ANIME, "drawn: the anime deband preset (%u)", i.deband_strength);
    // drawn CG: no line art, no sign hold (PolicyFor(kDrawn, cg))
    pm_pc_cfg u = c; u.content_cg = 1;
    const int r = update_(pc, &u, err, sizeof(err));
    i = Info(pc);
    std::printf("  drawn CG -> %d: %s\n", r, describe_(pc));
    CHECK((i.hold_flags & (PUSHCORE_HOLD_LINE_ART | PUSHCORE_HOLD_SIGNS)) == 0, "drawn CG: no line art / sign hold (0x%X)", i.hold_flags);
    if (i.deband) CHECK(i.deband_strength != PUSHCORE_DEBAND_ANIME, "drawn CG: not the anime deband preset");
    CHECK(handFlags == i.hold_flags || r == 0, "a change in the holds was applied");
    // a caller that does not wait: no re-timing whatever Auto would do
    u = c; u.held_wait = 0;
    update_(pc, &u, err, sizeof(err));
    CHECK(Info(pc).held_frames == 0 && Info(pc).hold_flags == 0, "no held frames for a caller that cannot wait");
    close_(pc);
    // film grain removal On takes its room from the added pictures, but only for a caller that can wait for the picture after: another one's plan is the one without it
    {
        c = Base(0); c.width = 3840; c.height = 2160; c.fps_num = 60; int count[3] = {};
        const struct { DWORD on; int waits; } rows[] = { { 0, 0 }, { 1, 0 }, { 1, 1 } }; std::string plans[3];
        for (int n = 0; n < 3; ++n) {
            CHECK(pm::test::SeedSwitch(pm::settings::kRow_grainRemoval, rows[n].on), "store GrainRemoval");
            c.waits = rows[n].waits; c.real_out = rows[n].waits;
            pc = open_(&c, &count[n], err, sizeof(err)); CHECK(pc != nullptr, "open: %s", err); if (!pc) return;
            plans[n] = describe_(pc); plans[n] = plans[n].substr(std::min(plans[n].size(), plans[n].find("Auto: "))); plans[n].resize(std::min(plans[n].size(), plans[n].find(']'))); close_(pc);   // Auto's own words: the count, and what the next one would take
        }
        CHECK(pm::test::SeedSwitch(pm::settings::kRow_grainRemoval, 0), "store GrainRemoval 0");
        std::printf("  grain removal: off x%d, on for a caller that cannot wait x%d, for one that can x%d\n    %s\n    %s\n", count[0], count[1], count[2], plans[0].c_str(), plans[2].c_str());
        CHECK(count[0] == count[1] && plans[0] == plans[1], "a caller that cannot wait: x%d %s; removal Off: x%d %s", count[1], plans[1].c_str(), count[0], plans[0].c_str());
        // a caller that cannot wait is told why the grain stays, once in each film; Auto, which leaves it, and a caller that waits have nothing to say
        const auto kept = [&](const wchar_t* word, int waits, int next = 0) {   // next: the film after it goes on in what runs
            CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, word), "store GrainRemoval"); c.waits = c.real_out = waits; const size_t was = BridgeLog().size();
            pc = open_(&c, &k, err, sizeof(err)); CHECK(pc != nullptr, "open: %s", err); if (!pc) return -1;
            const Planes f = Flat(c.width, c.height, 90); Sink s; s.w = c.width; s.h = c.height;
            for (int n = 0; n < (next ? 6 : 3); ++n) {
                if (n == 3) { const pm_pc_cfg was = c; c.film = next; CHECK(update_(pc, &c, err, sizeof(err)) >= 0, "the next film: %s", err); c = was; }
                CHECK(push_(pc, &f.p, n * 166667, n == 0, err, sizeof(err)) == 0, "push: %s", err); for (int g = 0; g < 3; ++g) poll_(pc, 20, SinkDest, SinkDone, &s, err, sizeof(err)); Sleep(1100);   // it looks once a second
            }
            close_(pc); const std::string log = BridgeLog().substr(was); int said = 0; for (size_t at = 0; (at = log.find("grain removal: off, this player shows every picture at once", at)) != std::string::npos; ++at) ++said; return said; };
        c.film = 7; const int opened = kept(L"On", 0), again = kept(L"On", 0); c.film = 0; CHECK(opened == 1 && !again, "one film whose caller opens the core twice: said %d times, then %d", opened, again);
        c.film = 8; const int both = kept(L"On", 0, 9); c.film = 0; CHECK(both == 2, "two films in one open: said %d times", both);
        const int first = kept(L"On", 0), second = kept(L"On", 0), left = kept(L"Auto", 0), runs = kept(L"On", 1);
        CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, L"Off"), "store GrainRemoval Off");
        CHECK(first == 1 && second == 1 && !left && !runs, "why the grain stays: said %d and %d times in two films, on Auto %d, where it runs %d", first, second, left, runs);
        CHECK(count[2] <= count[0] && plans[2] != plans[0] && plans[0].find(" ms") != std::string::npos, "a caller that waits makes room for it: %s, without it %s", plans[2].c_str(), plans[0].c_str());
    }
    // real frames the player's own: no deband, whatever is asked
    c = Base(2); c.deband = 1; c.content_class = 1;
    pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "open: %s", err);
    if (!pc) return;
    CHECK(Info(pc).deband == 0 && Info(pc).real_out == 0, "deband stays off while the real frames are the player's");
    close_(pc);
    // a caller that turns held frames on once the picture is measured as drawn: open without them (the real frames its
    // own), then the update switches the real frames to pushcore's and Auto re-times held frames; and back off
    c = Base(2); c.content_class = 3;
    pc = open_(&c, &k, err, sizeof(err));
    CHECK(pc != nullptr, "open: %s", err);
    if (!pc) return;
    CHECK(Info(pc).real_out == 0 && Info(pc).held_frames == 0, "live action at the open: no held frames, the real frames the caller's");
    u = c; u.content_class = 1; u.real_out = 1; u.held_wait = 1; u.held_frames = PM_PC_AUTO; u.deband = PM_PC_AUTO;
    const int r2 = update_(pc, &u, err, sizeof(err));
    std::printf("  drawn measured later -> %d: %s\n", r2, describe_(pc));
    CHECK(r2 >= 0 && Info(pc).real_out == 1 && Info(pc).held_frames >= 1, "the update turns real_out and held frames on (%d: %s)", r2, err);
    u.content_class = 3; u.held_wait = 0; u.held_frames = 0; u.deband = 0;
    CHECK(update_(pc, &u, err, sizeof(err)) >= 0 && Info(pc).held_frames == 0 && Info(pc).real_out == 1, "held frames off again, real_out as asked: %s", err);
    close_(pc);
}

static void TestSrZeroCopy()
{
    std::printf("== 5. ABI 3, sr through the zero-copy path\n");
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        CHECK(false, "no WARP device"); return;
    }
    HANDLE mutex = CreateMutexExW(nullptr, nullptr, 0, SYNCHRONIZE);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 2; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint8_t> f0(size_t(W) * H * 3 / 2, 128), f1(f0.size(), 128);
    memset(f0.data(), 60, size_t(W) * H); memset(f1.data(), 180, size_t(W) * H);
    D3D11_SUBRESOURCE_DATA init[2] = { { f0.data(), W, 0 }, { f1.data(), W, 0 } };
    ComPtr<ID3D11Texture2D> src;
    CHECK(SUCCEEDED(dev->CreateTexture2D(&td, init, &src)), "source");
    pm_pc_cfg c = Base(2);
    c.sr = 1; c.out_width = 3840; c.out_height = 2160;
    c.measure = 1;   // ContentDetect on the pushed textures, on the GPU (VLC's zero-copy route)
    int k = 0; char err[256] = "";
    pm_pc* pc = openD_(&c, dev.Get(), mutex, &k, err, sizeof(err));
    CHECK(pc != nullptr, "zero-copy sr open: %s", err);
    if (!pc) { CloseHandle(mutex); return; }
    const pm_pc_info i = Info(pc);
    std::printf("  %s\n", describe_(pc));
    CHECK(i.width == 3840 && i.height == 2160, "4K output (%ux%u)", i.width, i.height);
    struct D { std::vector<ComPtr<ID3D11Texture2D>> t; std::vector<int64_t> pts; pm_pc_tex x{}; int done = 0; ID3D11Device* dev; uint32_t w, h; } d;
    d.dev = dev.Get(); d.w = i.width; d.h = i.height;
    auto dest = [](void* u, int64_t pts) -> const pm_pc_tex* {
        auto* d = static_cast<D*>(u);
        D3D11_TEXTURE2D_DESC o = {};
        o.Width = d->w; o.Height = d->h; o.MipLevels = 1; o.ArraySize = 1; o.Format = DXGI_FORMAT_NV12; o.SampleDesc.Count = 1;
        o.Usage = D3D11_USAGE_DEFAULT; o.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> t;
        if (FAILED(d->dev->CreateTexture2D(&o, nullptr, &t))) return nullptr;
        d->t.push_back(t); d->pts.push_back(pts);
        d->x = { t.Get(), 0 };
        return &d->x;
    };
    auto done = [](void* u, int64_t) { static_cast<D*>(u)->done++; };
    CHECK(pushD_(pc, src.Get(), 0, 0, 1, err, sizeof(err)) == 0 && pushD_(pc, src.Get(), 1, 417083, 0, err, sizeof(err)) == 0, "push: %s", err);
    for (int n = 0; n < 40 && d.done < 3; ++n) if (pollD_(pc, 50, dest, done, &d, err, sizeof(err)) < 0) break;
    CHECK(d.done == 3, "real, generated, real into 4K textures (%d)", d.done);
    for (int j = 0; j < d.done; ++j) {
        D3D11_TEXTURE2D_DESC sd = {}; d.t[size_t(j)]->GetDesc(&sd);
        sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st; dev->CreateTexture2D(&sd, nullptr, &st);
        ctx->CopyResource(st.Get(), d.t[size_t(j)].Get());
        D3D11_MAPPED_SUBRESOURCE m = {};
        double sum = 0;
        if (SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) {
            for (uint32_t r = 0; r < d.h; r += 4) for (uint32_t x = 0; x < d.w; x += 4) sum += static_cast<const uint8_t*>(m.pData)[size_t(r) * m.RowPitch + x];
            ctx->Unmap(st.Get(), 0);
        }
        const double y = sum / (double(d.h / 4) * (d.w / 4)), want = j == 0 ? 60 : j == 1 ? 120 : 180;
        std::printf("  picture %d at %lld: luma %.1f (want %.0f)\n", j, (long long)d.pts[size_t(j)], y, want);
        CHECK(std::fabs(y - want) < 3, "picture %d luma %.1f", j, y);
    }
    // the GPU content pass keeps up with more frames (the class itself needs seconds of real pictures: not judged here)
    for (int n = 0; n < 30; ++n) {
        CHECK(pushD_(pc, src.Get(), unsigned(n & 1), 834166 + int64_t(n) * 417083, 0, err, sizeof(err)) == 0, "push %d: %s", n, err);
        d.done = 0; d.t.clear(); d.pts.clear();
        for (int m = 0; m < 10 && d.done < 2; ++m) if (pollD_(pc, 20, dest, done, &d, err, sizeof(err)) < 0) break;
    }
    const pm_pc_info im = Info(pc);
    std::printf("  measured on the GPU: class %d, cg %d\n", im.measured_class, im.measured_cg);
    CHECK(im.measured_class >= 0 && im.measured_class <= 4, "a measured class (%d)", im.measured_class);
    // an update keeps the open's measuring
    pm_pc_cfg u = c; u.content_class = im.measured_class ? im.measured_class : 3;
    CHECK(update_(pc, &u, err, sizeof(err)) >= 0, "update with the measured class: %s", err);
    close_(pc);
    CloseHandle(mutex);
}

// ---- P416: the guard, the preset test hook and the one reopen at the first drawn verdict (pm_pc_reopen_drawn)
static pm_pc_reopen_drawn_fn reopen_; static pm_pc_anime_step_fn animeStep_;
#include "pm_pc_away_rows.h"   // TestAway
static const uint32_t W2 = 1920, H2 = 1080;
// a 1080p stream at 24 fps on a 240 Hz display with the multiplier left to Auto (smoother 0): where the anime upscaler to
// 4K can cost a frame generation step (P305: 10x -> 9x by the cost estimate on an RTX 5090 class card)
static pm_pc_cfg Base1080()
{
    pm_pc_cfg c = Base(0);
    c.width = W2; c.height = H2;
    return c;
}
static pm_pc_cfg DrawnSr(pm_pc_cfg c)
{
    c.sr = 1; c.out_width = 3840; c.out_height = 2160; c.anime_model = PM_PC_ANIME_AUTO;
    c.content_class = 1; c.real_out = 1; c.held_wait = 1; c.held_frames = PM_PC_AUTO; c.deband = PM_PC_AUTO;
    return c;
}
static void Preset(const wchar_t* p) { SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", p); }
struct Opened { int k = 0; pm_pc_info i{}; std::string d; bool ok = false; };
static Opened OpenInfo(const pm_pc_cfg& c, const char* what)
{
    Opened o; char err[256] = "";
    pm_pc* pc = open_(&c, &o.k, err, sizeof(err));
    CHECK(pc != nullptr, "%s: open: %s", what, err);
    if (!pc) return o;
    o.i = Info(pc); o.d = describe_(pc); o.ok = true;
    std::printf("  %s: k %d sr %d method %u anime %d out %ux%u\n    %s\n", what, o.k, o.i.sr, o.i.sr_method, o.i.anime_model, o.i.width, o.i.height, o.d.c_str());
    close_(pc);
    return o;
}

static void TestP416()
{
    std::printf("== 6. P416: preset hook, guard, reopen at the drawn verdict\n");
    char err[512] = "";
    // (a) the hook: both presets on the same drawn 1080p -> 4K stream with Auto's anime upscaler (the reference)
    Preset(L"Visuals");
    const Opened v = OpenInfo(DrawnSr(Base1080()), "Prefer visuals, sr 1 anime Auto, drawn");
    Preset(L"Smoothness");
    const Opened s = OpenInfo(DrawnSr(Base1080()), "Prefer smoothness, sr 1 anime Auto, drawn");
    if (!v.ok || !s.ok) return;
    CHECK(v.i.sr_method == PUSHCORE_SR_METHOD_PMML, "Prefer visuals runs the anime upscaler (%u)", v.i.sr_method);
    // Prefer smoothness drops the anime upscaler when it costs a step or a level of the frame generation; the presets also differ in
    // other ways (Prefer visuals plans the upscaler's top level and the higher frame generation quality first), so the
    // multipliers alone do not say whether it was dropped: the upscaler under Prefer smoothness does
    const bool dropped = s.i.sr_method != PUSHCORE_SR_METHOD_PMML;
    std::printf("  the anime upscaler dropped for frame generation here: %s (x%d visuals, x%d smoothness)\n", dropped ? "yes" : "no (the Prefer-smoothness refusal row is not exercised)", v.k, s.k);
    if (dropped) CHECK(s.k > v.k, "Prefer smoothness keeps the higher step with Video Super Resolution (x%d vs x%d)", s.k, v.k);
    CHECK(s.k >= v.k, "Prefer smoothness never below Prefer visuals (x%d vs x%d)", s.k, v.k);
    // pm_pc_anime_step (P399's export) through the hook: under Prefer smoothness it says no exactly when a step is lost
    if (animeStep_) {
        pm_pc_cfg c0 = Base1080(); int k = 0;
        pm_pc* pc = open_(&c0, &k, err, sizeof(err));
        CHECK(pc != nullptr, "open: %s", err);
        if (pc) {
            const int r = animeStep_(pc, err, sizeof(err));
            std::printf("  pm_pc_anime_step under Prefer smoothness -> %d (%s)\n", r, err);
            close_(pc);
            Preset(L"Visuals");
            pc = open_(&c0, &k, err, sizeof(err));
            const int rv = pc ? animeStep_(pc, err, sizeof(err)) : -9;
            if (pc) close_(pc);
            std::printf("  pm_pc_anime_step under Prefer visuals -> %d\n", rv);
            CHECK(rv == 1, "Prefer visuals always arms (%d)", rv);
            (void)r;   // sr 0 instance: P399's export decides at the 4K default target, not at this test's output: reported only
        }
    }

    // (b) the guard: without pushcore's upscaler (sr 0) the drawn picture never costs the step under Prefer visuals
    Preset(L"Visuals");
    pm_pc_cfg g0 = Base1080(); g0.content_class = 1;
    const Opened gv = OpenInfo(g0, "sr 0, drawn, Prefer visuals");
    Preset(L"Smoothness");
    const Opened gs = OpenInfo(g0, "sr 0, drawn, Prefer smoothness");
    if (gv.ok && gs.ok) CHECK(gv.i.sr == 0 && gv.i.sr_method != PUSHCORE_SR_METHOD_PMML, "sr 0: no upscaler");
    // the guard's row: on drawn video without pushcore's upscaler, each preset's multiplier equals the one Auto gives on a
    // GPU without the anime upscaler (PUSHMPC_TEST_PC_NO_ANIME_SR hook), on several streams
    {
        const uint32_t srcs[][2] = { { 1920, 1080 }, { 1280, 720 }, { 960, 540 } };
        const int fpss[] = { 24, 60 };
        int differs = 0, rows = 0;
        for (const wchar_t* pr : { L"Visuals", L"Smoothness" }) for (auto& sz : srcs) for (int fps : fpss) {
            pm_pc_cfg c = Base1080(); c.width = sz[0]; c.height = sz[1]; c.fps_num = fps; c.content_class = 1;
            Preset(pr);
            int ka = 0, kn = 0;
            pm_pc* p = open_(&c, &ka, err, sizeof(err));
            if (p) close_(p);
            SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_NO_ANIME_SR", L"1");
            p = open_(&c, &kn, err, sizeof(err));
            if (p) close_(p);
            SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_NO_ANIME_SR", nullptr);
            ++rows; if (ka != kn) ++differs;
            CHECK(ka == kn, "guard: sr 0 drawn %ux%u %d fps %ls: x%d, without the anime upscaler x%d", sz[0], sz[1], fps, pr, ka, kn);
        }
        std::printf("  guard rows: %d streams x presets, %d differ from the no-anime decision\n", rows, differs);
    }

    // (c) the reopen under Prefer visuals: opened as VLC does today (sr 0, nothing measured), then the drawn verdict;
    // through the planes and through the zero-copy path (its conversion target is made again at the new size)
    for (int zc = 0; zc < 2; ++zc) {
        Preset(L"Visuals");
        pm_pc_cfg c = Base1080();
        int k = 0; pm_pc* pc = nullptr;
        ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; HANDLE mutex = nullptr;
        if (zc) {
            const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { CHECK(false, "no WARP device"); return; }
            mutex = CreateMutexExW(nullptr, nullptr, 0, SYNCHRONIZE);
            pc = openD_(&c, dev.Get(), mutex, &k, err, sizeof(err));
        } else {
            pc = open_(&c, &k, err, sizeof(err));
        }
        const char* path = zc ? "zero copy" : "planes";
        CHECK(pc != nullptr, "open (%s): %s", path, err);
        if (!pc) { if (mutex) CloseHandle(mutex); return; }
        const pm_pc_info i0 = Info(pc);
        std::printf("  [%s] open: x%d %ux%u sr %d\n", path, k, i0.width, i0.height, i0.sr);
        CHECK(i0.sr == 0 && i0.width == W2 && i0.height == H2, "the open runs at the source size, no upscaler");
        pm_pc_cfg bad = DrawnSr(c); bad.sr = 0;
        CHECK(reopen_(pc, &bad, &k, err, sizeof(err)) < 0, "a reopen without sr is refused");
        bad = DrawnSr(c); bad.width = 1280; bad.height = 720;
        CHECK(reopen_(pc, &bad, &k, err, sizeof(err)) < 0, "a reopen with another source is refused");
        CHECK(Info(pc).sr == 0 && Info(pc).k == i0.k, "refusals leave the open running");
        const size_t logBefore = StubLog().size();
        int k2 = 0;
        const pm_pc_cfg u = DrawnSr(c);
        const int r = reopen_(pc, &u, &k2, err, sizeof(err));
        const pm_pc_info i1 = Info(pc);
        std::printf("  [%s] reopen -> %d, x%d -> x%d (%s)\n    %s\n", path, r, i0.k, k2, err, describe_(pc));
        CHECK(r == 0, "the reopen under Prefer visuals runs (%d: %s)", r, err);
        CHECK(i1.sr == 1 && i1.sr_method == PUSHCORE_SR_METHOD_PMML && i1.width == 3840 && i1.height == 2160 && i1.real_out == 1,
              "after the reopen: the anime upscaler to 3840x2160, every picture from pushcore (sr %d method %u %ux%u)", i1.sr, i1.sr_method, i1.width, i1.height);
        CHECK(k2 == i1.k && k2 <= i0.k, "lower-only: x%d after x%d", k2, i0.k);
        if (v.k < i0.k) CHECK(k2 == v.k, "the preset's lower step is taken (x%d, Prefer visuals' x%d)", k2, v.k);
        else std::printf("  (the open's x%d is not above Prefer visuals' x%d: no lowering to see)\n", i0.k, v.k);
        const std::string after = StubLog().substr(logBefore);
        CHECK(after.find("settings reload sr 1") != std::string::npos && after.find("method 6") != std::string::npos,
              "the stub core was reloaded warm with the anime upscaler (setSettings + reload)");
        CHECK(std::string(err).find("warm") != std::string::npos, "the summary says warm: %s", err);
        CHECK(reopen_(pc, &u, &k2, err, sizeof(err)) == 1, "a second reopen does nothing");
        if (!zc) {
            Planes a = Flat(W2, H2, 60), b = Flat(W2, H2, 180);
            CHECK(push_(pc, &a.p, 0, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 417083, 0, err, sizeof(err)) == 0, "push after the reopen: %s", err);
            Sink sk; sk.w = i1.width; sk.h = i1.height;
            Pump(pc, sk, 2);
            for (int g = 0; g < 4; ++g) poll_(pc, 20, SinkDest, SinkDone, &sk, err, sizeof(err));
            CHECK(sk.done >= 2, "pictures at 3840x2160 after the reopen (%d)", sk.done);
            if (sk.done >= 2) CHECK(std::fabs(MeanY(sk.bufs[0], sk.w, sk.h) - 60) < 1.5, "the first real picture (luma %.1f)", MeanY(sk.bufs[0], sk.w, sk.h));
        } else {
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = W2; td.Height = H2; td.MipLevels = 1; td.ArraySize = 2; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            std::vector<uint8_t> f0(size_t(W2) * H2 * 3 / 2, 128), f1(f0.size(), 128);
            memset(f0.data(), 60, size_t(W2) * H2); memset(f1.data(), 180, size_t(W2) * H2);
            D3D11_SUBRESOURCE_DATA init[2] = { { f0.data(), W2, 0 }, { f1.data(), W2, 0 } };
            ComPtr<ID3D11Texture2D> src;
            CHECK(SUCCEEDED(dev->CreateTexture2D(&td, init, &src)), "source");
            struct D { std::vector<ComPtr<ID3D11Texture2D>> t; pm_pc_tex x{}; int done = 0; ID3D11Device* dev; uint32_t w, h; } d;
            d.dev = dev.Get(); d.w = i1.width; d.h = i1.height;
            auto dest = [](void* ud, int64_t) -> const pm_pc_tex* {
                auto* dd = static_cast<D*>(ud);
                D3D11_TEXTURE2D_DESC o = {};
                o.Width = dd->w; o.Height = dd->h; o.MipLevels = 1; o.ArraySize = 1; o.Format = DXGI_FORMAT_NV12; o.SampleDesc.Count = 1;
                o.Usage = D3D11_USAGE_DEFAULT; o.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                ComPtr<ID3D11Texture2D> t;
                if (FAILED(dd->dev->CreateTexture2D(&o, nullptr, &t))) return nullptr;
                dd->t.push_back(t); dd->x = { t.Get(), 0 };
                return &dd->x;
            };
            auto done = [](void* ud, int64_t) { static_cast<D*>(ud)->done++; };
            CHECK(pushD_(pc, src.Get(), 0, 0, 1, err, sizeof(err)) == 0 && pushD_(pc, src.Get(), 1, 417083, 0, err, sizeof(err)) == 0, "push after the reopen: %s", err);
            for (int n = 0; n < 40 && d.done < 2; ++n) if (pollD_(pc, 50, dest, done, &d, err, sizeof(err)) < 0) { std::printf("poll: %s\n", err); break; }
            CHECK(d.done >= 2, "zero copy: pictures into 3840x2160 textures after the reopen (%d)", d.done);
            if (d.done >= 1) {
                D3D11_TEXTURE2D_DESC sd = {}; d.t[0]->GetDesc(&sd);
                sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ComPtr<ID3D11Texture2D> st; dev->CreateTexture2D(&sd, nullptr, &st);
                ctx->CopyResource(st.Get(), d.t[0].Get());
                D3D11_MAPPED_SUBRESOURCE m = {}; double sum = 0;
                if (SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                    for (uint32_t rr = 0; rr < d.h; rr += 4) for (uint32_t x = 0; x < d.w; x += 4) sum += static_cast<const uint8_t*>(m.pData)[size_t(rr) * m.RowPitch + x];
                    ctx->Unmap(st.Get(), 0);
                }
                const double y = sum / (double(d.h / 4) * (d.w / 4));
                CHECK(std::fabs(y - 60) < 3, "zero copy: the first real picture at 4K (luma %.1f)", y);
            }
        }
        pm_pc_cfg u2 = u; u2.content_cg = 1;
        CHECK(update_(pc, &u2, err, sizeof(err)) >= 0 && Info(pc).width == 3840 && Info(pc).k == k2, "an update after the reopen keeps size and step: %s", err);
        close_(pc);
        if (mutex) CloseHandle(mutex);
    }

    // (d) the reopen under Prefer smoothness: when the anime upscaler would cost a step, nothing is touched. A stream where
    // it does is searched for (source, rate, display, output size): the rows below say which one, or that none was found.
    // The bridge says whether it is a step (pm_pc_anime_step): fewer pictures, or as many at a lower level
    pm_pc_cfg lost = Base1080(); bool found = false;
    {
        const uint32_t srcs[][2] = { { 1920, 1080 }, { 1280, 720 }, { 1440, 1080 } };
        const int fpss[] = { 24, 30, 60 };
        const double hzs[] = { 240, 165, 144, 120 };
        const uint32_t outs[][2] = { { 3840, 2160 }, { 5120, 2880 }, { 2560, 1440 } };
        for (auto& sz : srcs) for (int fps : fpss) for (double hz : hzs) for (auto& o : outs) {
            if (found) break;
            pm_pc_cfg c = Base1080(); c.width = sz[0]; c.height = sz[1]; c.fps_num = fps; c.display_hz = hz;
            pm_pc_cfg d = DrawnSr(c); d.out_width = o[0]; d.out_height = o[1];
            int kk = 0;
            Preset(L"Smoothness");
            pm_pc* p = open_(&d, &kk, err, sizeof(err));
            if (!p) continue;
            const pm_pc_info is = Info(p); const bool step = !animeStep_ || animeStep_(p, err, sizeof(err)) == 0; close_(p);
            if (is.sr_method == PUSHCORE_SR_METHOD_PMML || !step) continue;
            Preset(L"Visuals");
            int kv = 0;
            p = open_(&d, &kv, err, sizeof(err));
            if (!p) continue;
            const pm_pc_info iv = Info(p); close_(p);
            if (iv.sr_method != PUSHCORE_SR_METHOD_PMML) continue;
            std::printf("  a stream where the anime upscaler costs a step: %ux%u at %d fps, %.0f Hz, to %ux%u: x%d visuals (anime) vs x%d smoothness (method %u)\n",
                        sz[0], sz[1], fps, hz, o[0], o[1], kv, kk, is.sr_method);
            CHECK(kk > kv, "the step lost is real (x%d vs x%d)", kk, kv);
            lost = c; lost.sr = 0; lost.out_width = o[0]; lost.out_height = o[1]; found = true;
        }
        CHECK(found, "no searched stream loses a step for the anime upscaler: Prefer smoothness is not seen refusing one");
    }
    // S26: pm_pc_anime_step's TEXT on that stream, read exactly: Prefer visuals says nothing; Prefer smoothness and a user's copy of it
    // (its own file and name in a fresh data folder: the name comes from the data) say "<name> keeps <frames> with <upscaler> (the anime
    // upscaler would lower frame generation to <frames>)": frames = Nx, with the method and its level where the level alone gives way. The first N = that
    // preset's own open, which the stub core ends at 8; both frames equal for the two presets
    if (found && animeStep_) {
        wchar_t was[1024] = L""; const DWORD had = GetEnvironmentVariableW(L"PUSHMPC_DATA_DIR", was, 1024);
        const std::wstring root = g_log.substr(0, g_log.rfind(L'\\')) + L"\\s26-data";
        for (const wchar_t* d : { L"", L"\\policy", L"\\policy\\user" }) CreateDirectoryW((root + d).c_str(), nullptr);
        std::string f;
        for (const auto& b : pm::policy::builtin::kFiles) if (std::string(b.id) == "smoothness") f = b.bytes;
        for (const auto& [a, z] : { std::pair<std::string, std::string>{ "\"id\": \"smoothness\"", "\"id\": \"s26\"" }, { "\"name\": \"Prefer smoothness\"", "\"name\": \"S26 smooth copy\"" }, { "\"readOnly\": true", "\"readOnly\": false" } })
            if (const size_t at = f.find(a); at != std::string::npos) f.replace(at, a.size(), z);
        std::ofstream(root + L"\\policy\\user\\s26.json", std::ios::binary) << f;
        SetEnvironmentVariableW(L"PUSHMPC_DATA_DIR", root.c_str());
        pm_pc_cfg u = DrawnSr(lost); u.out_width = lost.out_width; u.out_height = lost.out_height;
        const auto ask = [&](const wchar_t* pr, int& k) {
            Preset(pr); char e[512] = ""; pm_pc* p = open_(&u, &k, e, sizeof(e));
            if (!p) return std::pair<int, std::string>{ -9, std::string(e) };
            e[0] = 0; const int r = animeStep_(p, e, sizeof(e)); close_(p);
            std::printf("  S26 pm_pc_anime_step %ls (x%d) -> %d \"%s\"\n", pr, k, r, e);
            return std::pair<int, std::string>{ r, std::string(e) }; };
        int kv = 0, ks = 0, kc = 0;
        const auto v = ask(L"Visuals", kv), s = ask(L"Smoothness", ks), c = ask(L"s26", kc);
        const std::string mid = " (the anime upscaler would lower frame generation to ";
        const auto frames = [&](const std::string& t, const std::string& name, int k) {
            constexpr int kStubMost = 8; const std::string h = name + " keeps "; const size_t with = t.find(" with "), low = t.find(mid);
            if (t.rfind(h, 0) != 0 || with == t.npos || low == t.npos || low < with || t.back() != ')') return std::pair<std::string, std::string>();
            const std::string own = t.substr(h.size(), with - h.size()), left = t.substr(low + mid.size(), t.size() - 1 - low - mid.size());
            const int n = std::atoi(own.c_str()), l = std::atoi(left.c_str());
            return std::min(n, kStubMost) == k && own != left && l >= 1 && l <= n ? std::pair{ own, left } : std::pair<std::string, std::string>(); };
        const auto rs = frames(s.second, "Prefer smoothness", ks), rc = frames(c.second, "S26 smooth copy", kc);
        CHECK(v.first == 1 && v.second.empty() && s.first == 0 && c.first == 0 && !rs.first.empty() && rs == rc, "S26: the answer text in each preset's own name (visuals %d \"%s\"; smoothness \"%s\"; copy \"%s\")",
              v.first, v.second.c_str(), s.second.c_str(), c.second.c_str());
        SetEnvironmentVariableW(L"PUSHMPC_DATA_DIR", had ? was : nullptr);
    }
    for (int pass = 0; pass < 2; ++pass) {
        // pass 0: the 1080p stream (above); pass 1: the stream that loses a step (when one was found)
        if (pass == 1 && !found) break;
        Preset(L"Smoothness");
        pm_pc_cfg c = pass ? lost : Base1080();
        const bool lose = pass ? true : dropped;
        int k = 0;
        pm_pc* pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "open: %s", err);
        if (pc) {
            const pm_pc_info i0 = Info(pc);
            const size_t logBefore = StubLog().size();
            int k2 = 0;
            pm_pc_cfg u = DrawnSr(c);
            if (pass) { u.out_width = lost.out_width; u.out_height = lost.out_height; }
            const int r = reopen_(pc, &u, &k2, err, sizeof(err));
            const pm_pc_info i1 = Info(pc);
            std::printf("  Prefer smoothness (%ux%u): reopen -> %d, x%d -> x%d (%s)\n", c.width, c.height, r, i0.k, k2, err);
            if (lose) {
                CHECK(r == 1 && i1.sr == 0 && i1.k == i0.k && i1.width == c.width && k2 == i0.k, "Prefer smoothness: not reopened, the open keeps running");
                CHECK(StubLog().size() == logBefore, "Prefer smoothness: the core is not touched");
            } else {
                CHECK(r == 0 && i1.sr_method == PUSHCORE_SR_METHOD_PMML && k2 <= i0.k, "no step lost: the reopen runs under Prefer smoothness too");
            }
            close_(pc);
        }
        if (pass == 1) {   // report only (not guarded in P416): sr 1 with anime_model NONE on drawn video (Kodi's open)
            Preset(L"Visuals");
            pm_pc_cfg n = DrawnSr(c); n.out_width = lost.out_width; n.out_height = lost.out_height; n.anime_model = PM_PC_ANIME_NONE;
            int kn = 0;
            pm_pc* pn = open_(&n, &kn, err, sizeof(err));
            if (pn) { std::printf("  REPORT sr 1, anime_model NONE, drawn, Prefer visuals: x%d method %u (Prefer smoothness above: x%d)\n", kn, Info(pn).sr_method, k); close_(pn); }
        }
        if (pass == 1) {   // the same stream under Prefer visuals: reopened, the anime upscaler at the lower step
            Preset(L"Visuals");
            int kv = 0;
            pm_pc* pv = open_(&c, &kv, err, sizeof(err));
            if (pv) {
                int k2 = 0;
                pm_pc_cfg u = DrawnSr(c); u.out_width = lost.out_width; u.out_height = lost.out_height;
                const int r = reopen_(pv, &u, &k2, err, sizeof(err));
                std::printf("  Prefer visuals on that stream: reopen -> %d, x%d -> x%d (%s)\n", r, kv, k2, err);
                CHECK(r == 0 && Info(pv).sr_method == PUSHCORE_SR_METHOD_PMML && k2 <= kv, "Prefer visuals: reopened with the anime upscaler, lower-only");
                close_(pv);
            }
        }
    }

    // (e) a pinned multiplier (x2) stays x2 through the reopen, with the anime upscaler
    {
        Preset(L"Visuals");
        pm_pc_cfg c = Base1080(); c.smoother = 2;
        int k = 0;
        pm_pc* pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "open: %s", err);
        if (pc) {
            int k2 = 0;
            const pm_pc_cfg u = DrawnSr(c);
            const int r = reopen_(pc, &u, &k2, err, sizeof(err));
            std::printf("  x2 pinned: reopen -> %d, x%d -> x%d (%s)\n", r, k, k2, err);
            CHECK(r == 0 && k2 == 2 && k == 2, "x2 pinned stays x2 with the anime upscaler (%d)", r);
            close_(pc);
        }
    }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);
}

// ---- P427: sr 1 with anime_model NONE (how Kodi opens), the lower-only rule keeping the open's step, the two failure
// paths of the reopen after the release
static void TestP427()
{
    std::printf("== 7. P427: anime NONE guard, lower-only keep, reopen failures\n");
    char err[512] = "";
    // (a) sr 1 + anime NONE on drawn video, 720p60 -> 5120x2880 at 240 Hz (P416's stream where the anime upscaler costs a
    // step): each preset's open equals the decision on a GPU without the anime upscaler (PUSHMPC_TEST_PC_NO_ANIME_SR)
    for (const wchar_t* pr : { L"Visuals", L"Smoothness" }) {
        pm_pc_cfg c = Base1080(); c.width = 1280; c.height = 720; c.fps_num = 60; c.display_hz = 240;
        pm_pc_cfg d = DrawnSr(c); d.out_width = 5120; d.out_height = 2880; d.anime_model = PM_PC_ANIME_NONE;
        Preset(pr);
        int kn = 0, kr = 0, ka = 0;
        pm_pc* p = open_(&d, &kn, err, sizeof(err));
        CHECK(p != nullptr, "open: %s", err);
        if (!p) continue;
        const pm_pc_info in = Info(p); close_(p);
        pm_pc_cfg da = d; da.anime_model = PM_PC_ANIME_AUTO;
        p = open_(&da, &ka, err, sizeof(err));
        const pm_pc_info ia = p ? Info(p) : pm_pc_info{};
        if (p) close_(p);
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_NO_ANIME_SR", L"1");
        p = open_(&d, &kr, err, sizeof(err));
        const pm_pc_info ir = p ? Info(p) : pm_pc_info{};
        if (p) close_(p);
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_NO_ANIME_SR", nullptr);
        std::printf("  %ls: sr 1 anime NONE x%d method %u; without the anime upscaler x%d method %u; anime Auto x%d method %u\n",
                    pr, kn, in.sr_method, kr, ir.sr_method, ka, ia.sr_method);
        CHECK(in.sr == 1 && in.sr_method != PUSHCORE_SR_METHOD_PMML, "%ls: anime NONE runs no anime upscaler (%u)", pr, in.sr_method);
        CHECK(kn == kr, "%ls: sr 1 anime NONE x%d equals the no-anime decision x%d (no anime-lowered step without the anime upscaler)", pr, kn, kr);
        CHECK(kn >= ka, "%ls: anime NONE never below anime Auto (x%d vs x%d)", pr, kn, ka);
    }
    // the same over many streams (source, rate, display, output size, preset): sr 1 + anime NONE == the no-anime decision
    {
        const uint32_t srcs[][2] = { { 1920, 1080 }, { 1280, 720 }, { 1440, 1080 }, { 960, 540 } };
        const int fpss[] = { 24, 30, 60 };
        const double hzs[] = { 240, 165, 144, 120 };
        const uint32_t outs[][2] = { { 3840, 2160 }, { 5120, 2880 }, { 2560, 1440 } };
        int rows = 0, differs = 0, autoLower = 0;
        for (const wchar_t* pr : { L"Visuals", L"Smoothness" }) for (auto& sz : srcs) for (int fps : fpss) for (double hz : hzs) for (auto& o : outs) {
            pm_pc_cfg c = Base1080(); c.width = sz[0]; c.height = sz[1]; c.fps_num = fps; c.display_hz = hz;
            pm_pc_cfg d = DrawnSr(c); d.out_width = o[0]; d.out_height = o[1]; d.anime_model = PM_PC_ANIME_NONE;
            Preset(pr);
            int kn = 0, kr = 0, ka = 0;
            pm_pc* p = open_(&d, &kn, err, sizeof(err)); if (p) close_(p);
            pm_pc_cfg da = d; da.anime_model = PM_PC_ANIME_AUTO;
            p = open_(&da, &ka, err, sizeof(err)); if (p) close_(p);
            SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_NO_ANIME_SR", L"1");
            p = open_(&d, &kr, err, sizeof(err)); if (p) close_(p);
            SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_NO_ANIME_SR", nullptr);
            ++rows; if (kn != kr) ++differs; if (ka < kr) ++autoLower;
            CHECK(kn == kr, "anime NONE %ux%u %d fps %.0f Hz -> %ux%u %ls: x%d, without the anime upscaler x%d", sz[0], sz[1], fps, hz, o[0], o[1], pr, kn, kr);
        }
        std::printf("  anime NONE rows: %d, %d differ from the no-anime decision; anime Auto below it on %d (the step the anime upscaler costs)\n", rows, differs, autoLower);
    }

    // (b) the lower-only rule keeps the open's step when the new decision asks for more: the open's multiplier capped at
    // x2 (test hook, at the open only), the reopen under Prefer visuals on 1080p24 -> 4K decides above it
    {
        Preset(L"Visuals");
        int kf = 0;
        const pm_pc_cfg fd = DrawnSr(Base1080());
        pm_pc* f = open_(&fd, &kf, err, sizeof(err));
        if (f) close_(f);
        pm_pc_cfg c = Base1080();
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_OPEN_MAX_K", L"2");
        int k = 0;
        pm_pc* pc = open_(&c, &k, err, sizeof(err));
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_OPEN_MAX_K", nullptr);
        CHECK(pc != nullptr, "open: %s", err);
        if (pc) {
            int k2 = 0;
            const size_t logBefore = StubLog().size();
            const pm_pc_cfg u = DrawnSr(c);
            const int r = reopen_(pc, &u, &k2, err, sizeof(err));
            const pm_pc_info i1 = Info(pc);
            std::printf("  open capped at x%d, the drawn decision alone x%d: reopen -> %d, x%d -> x%d (%s)\n", k, kf, r, k, k2, err);
            CHECK(k == 2 && kf > 2, "the new decision asks for more than the open's step (x%d > x%d)", kf, k);
            CHECK(r == 0 && k2 == 2 && i1.k == 2 && i1.sr_method == PUSHCORE_SR_METHOD_PMML && i1.width == 3840,
                  "lower-only: the open's x2 is kept, with the anime upscaler to 4K (r %d x%d method %u)", r, k2, i1.sr_method);
            CHECK(StubLog().substr(logBefore).find("reload k 2") != std::string::npos, "the core runs x2 after the reopen");
            close_(pc);
        }
    }

    // (c) the two failure paths after the release: the core refuses the new settings (rolled back, the open runs again,
    // -1), and the core refuses everything (-2, the open's settings kept as the instance's)
    {
        Preset(L"Visuals");
        pm_pc_cfg c = Base1080();
        int k = 0;
        pm_pc* pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "open: %s", err);
        if (pc) {
            const pm_pc_info i0 = Info(pc);
            const std::string d0 = describe_(pc);
            SetEnvironmentVariableW(L"PUSHCORE_STUB_FAIL", L"1");
            int k2 = 0;
            const pm_pc_cfg u = DrawnSr(c);
            const int r = reopen_(pc, &u, &k2, err, sizeof(err));
            SetEnvironmentVariableW(L"PUSHCORE_STUB_FAIL", nullptr);
            const pm_pc_info i1 = Info(pc);
            std::printf("  the core refuses sr 1: reopen -> %d, x%d (%s)\n", r, k2, err);
            CHECK(r == -1 && k2 == i0.k, "a failed reopen returns -1 with the open's step (r %d x%d)", r, k2);
            CHECK(i1.sr == 0 && i1.k == i0.k && i1.width == W2 && i1.height == H2 && i1.real_out == i0.real_out && i1.sr_method == i0.sr_method &&
                  i1.content_class == i0.content_class, "rolled back fully: sr %d x%d %ux%u", i1.sr, i1.k, i1.width, i1.height);
            CHECK(std::string(describe_(pc)) == d0, "the description is the open's again");
            Planes a = Flat(W2, H2, 60), b = Flat(W2, H2, 180);
            CHECK(push_(pc, &a.p, 0, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 417083, 0, err, sizeof(err)) == 0, "push after the rollback: %s", err);
            Sink sk; sk.w = W2; sk.h = H2;
            Pump(pc, sk, 2);
            for (int g = 0; g < 4; ++g) poll_(pc, 20, SinkDest, SinkDone, &sk, err, sizeof(err));
            CHECK(sk.done >= 2, "pictures at the source size after the rollback (%d)", sk.done);
            const int r2 = reopen_(pc, &u, &k2, err, sizeof(err));
            CHECK(r2 == 0 && Info(pc).sr_method == PUSHCORE_SR_METHOD_PMML, "the reopen runs once the core takes it (%d: %s)", r2, err);
            close_(pc);
        }
        pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "open: %s", err);
        if (pc) {
            const pm_pc_info i0 = Info(pc);
            SetEnvironmentVariableW(L"PUSHCORE_STUB_FAIL", L"2");
            int k2 = 0;
            const pm_pc_cfg u = DrawnSr(c);
            const int r = reopen_(pc, &u, &k2, err, sizeof(err));
            SetEnvironmentVariableW(L"PUSHCORE_STUB_FAIL", nullptr);
            const pm_pc_info i1 = Info(pc);
            std::printf("  the core refuses everything: reopen -> %d (%s)\n", r, err);
            CHECK(r == -2 && std::string(err).find("did not come back") != std::string::npos, "both failing: -2 (r %d)", r);
            CHECK(i1.sr == 0 && i1.k == i0.k && i1.width == W2 && i1.height == H2 && i1.real_out == i0.real_out,
                  "-2 keeps the open's settings as the instance's (sr %d x%d %ux%u)", i1.sr, i1.k, i1.width, i1.height);
            close_(pc);
        }
        pc = open_(&c, &k, err, sizeof(err));
        CHECK(pc != nullptr, "an open after -2 works: %s", err);
        if (pc) close_(pc);
    }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);
}

// ---- P431: Kodi's sequence. Kodi opens pushcore's upscaler at the screen size with anime_model NONE (the driver's Video
// Super Resolution, nothing measured yet), and at the first drawn verdict reopens once (pm_pc_reopen_drawn: anime Auto,
// the drawn switches). The step after the reopen is never above the open's and equals Auto's own budget with the anime
// upscaler (a fresh anime-Auto open of the same drawn stream), capped at the open's.
static pm_pc_cfg KodiOpen(pm_pc_cfg c, uint32_t ow, uint32_t oh)
{
    c.sr = 1; c.out_width = ow; c.out_height = oh; c.anime_model = PM_PC_ANIME_NONE;
    c.content_class = 0; c.real_out = 1; c.held_wait = 0; c.held_frames = 0; c.deband = 0;
    return c;
}
static void TestP431()
{
    std::printf("== 8. P431: Kodi's open (sr 1, anime NONE) -> drawn verdict -> one reopen\n");
    char err[512] = "";
    // (a) the stream where Prefer visuals' anime step is below the no-anime step (P427: 1080p24 240 Hz -> 4K), both presets
    for (const wchar_t* pr : { L"Visuals", L"Smoothness" }) {
        Preset(pr);
        const pm_pc_cfg c = Base1080();
        int ka = 0;
        const pm_pc_cfg da = DrawnSr(c);
        pm_pc* f = open_(&da, &ka, err, sizeof(err));
        const pm_pc_info ia = f ? Info(f) : pm_pc_info{};
        if (f) close_(f);
        int kn = 0;
        const pm_pc_cfg ko = KodiOpen(c, 3840, 2160);
        pm_pc* pc = open_(&ko, &kn, err, sizeof(err));
        CHECK(pc != nullptr, "%ls: Kodi's open: %s", pr, err);
        if (!pc) continue;
        const pm_pc_info i0 = Info(pc);
        CHECK(i0.sr == 1 && i0.sr_method != PUSHCORE_SR_METHOD_PMML && i0.width == 3840, "%ls: Kodi's open runs no anime upscaler (method %u)", pr, i0.sr_method);
        int k2 = 0;
        const pm_pc_cfg u = DrawnSr(c);
        const int r = reopen_(pc, &u, &k2, err, sizeof(err));
        const pm_pc_info i1 = Info(pc);
        std::printf("  %ls: open x%d method %u; anime-Auto open x%d method %u; reopen -> %d, x%d method %u %ux%u (%s)\n", pr, kn, i0.sr_method,
                    ka, ia.sr_method, r, k2, i1.sr_method, i1.width, i1.height, err);
        if (ia.sr_method == PUSHCORE_SR_METHOD_PMML) {
            CHECK(r == 0 && i1.sr_method == PUSHCORE_SR_METHOD_PMML && i1.width == 3840 && i1.height == 2160, "%ls: reopened with the anime upscaler (r %d)", pr, r);
            CHECK(k2 == i1.k && k2 <= kn, "%ls: never above the open's step (x%d after x%d)", pr, k2, kn);
            CHECK(k2 == std::min(kn, ka), "%ls: the step equals Auto's budget with the anime upscaler (x%d, expected x%d)", pr, k2, std::min(kn, ka));
            // the later switches stay on pm_pc_update and keep the reopened step: back to VSR, the anime model again
            pm_pc_cfg v = u; v.anime_model = PM_PC_ANIME_NONE;
            CHECK(update_(pc, &v, err, sizeof(err)) >= 0 && Info(pc).k == k2 && Info(pc).sr_method != PUSHCORE_SR_METHOD_PMML,
                  "%ls: an update back to VSR keeps x%d (%s)", pr, k2, err);
            pm_pc_cfg m = u; m.anime_model = i1.anime_model;
            CHECK(update_(pc, &m, err, sizeof(err)) >= 0 && Info(pc).k == k2 && Info(pc).sr_method == PUSHCORE_SR_METHOD_PMML,
                  "%ls: an update to the anime model again keeps x%d (%s)", pr, k2, err);
            CHECK(reopen_(pc, &u, &k2, err, sizeof(err)) == 1, "%ls: a second reopen does nothing (%s)", pr, err);
            Planes a = Flat(W2, H2, 60), b = Flat(W2, H2, 180);
            CHECK(push_(pc, &a.p, 0, 1, err, sizeof(err)) == 0 && push_(pc, &b.p, 417083, 0, err, sizeof(err)) == 0, "%ls: push after the reopen: %s", pr, err);
            Sink sk; sk.w = 3840; sk.h = 2160;
            Pump(pc, sk, 2);
            for (int g = 0; g < 4; ++g) poll_(pc, 20, SinkDest, SinkDone, &sk, err, sizeof(err));
            CHECK(sk.done >= 2, "%ls: pictures at 3840x2160 after the reopen (%d)", pr, sk.done);
        } else {
            CHECK(r == 1 && i1.k == kn && i1.sr_method == i0.sr_method, "%ls: Auto picks no anime upscaler: nothing changes (r %d)", pr, r);
        }
        close_(pc);
    }
    // (b) the same over P427's streams: reopen 0 -> x == min(open, anime Auto) with the anime upscaler; 1 -> the anime-Auto
    // open runs no anime upscaler and the open is untouched; never above the open's
    {
        const uint32_t srcs[][2] = { { 1920, 1080 }, { 1280, 720 }, { 1440, 1080 }, { 960, 540 } };
        const int fpss[] = { 24, 30, 60 };
        const double hzs[] = { 240, 165, 144, 120 };
        const uint32_t outs[][2] = { { 3840, 2160 }, { 5120, 2880 }, { 2560, 1440 } };
        int rows = 0, reopened = 0, lowered = 0, kept = 0;
        for (const wchar_t* pr : { L"Visuals", L"Smoothness" }) for (auto& sz : srcs) for (int fps : fpss) for (double hz : hzs) for (auto& o : outs) {
            pm_pc_cfg c = Base1080(); c.width = sz[0]; c.height = sz[1]; c.fps_num = fps; c.display_hz = hz;
            Preset(pr);
            pm_pc_cfg da = DrawnSr(c); da.out_width = o[0]; da.out_height = o[1];
            int ka = 0, kn = 0, k2 = 0;
            pm_pc* f = open_(&da, &ka, err, sizeof(err));
            const pm_pc_info ia = f ? Info(f) : pm_pc_info{};
            if (f) close_(f);
            const pm_pc_cfg ko = KodiOpen(c, o[0], o[1]);
            pm_pc* pc = open_(&ko, &kn, err, sizeof(err));
            if (!pc) { CHECK(false, "Kodi's open %ux%u: %s", sz[0], sz[1], err); continue; }
            const pm_pc_info i0 = Info(pc);
            const int r = reopen_(pc, &da, &k2, err, sizeof(err));
            const pm_pc_info i1 = Info(pc);
            close_(pc);
            ++rows;
            CHECK(i1.k <= i0.k, "%ux%u %d fps %.0f Hz -> %ux%u %ls: x%d above the open's x%d", sz[0], sz[1], fps, hz, o[0], o[1], pr, i1.k, i0.k);
            if (r == 0) {
                ++reopened; if (i1.k < i0.k) ++lowered;
                CHECK(i1.sr_method == PUSHCORE_SR_METHOD_PMML && i1.k == std::min(kn, ka), "%ux%u %d fps %.0f Hz -> %ux%u %ls: reopen x%d method %u, expected x%d (open x%d, anime Auto x%d)",
                      sz[0], sz[1], fps, hz, o[0], o[1], pr, i1.k, i1.sr_method, std::min(kn, ka), kn, ka);
            } else {
                ++kept;
                CHECK(r == 1 && ia.sr_method != PUSHCORE_SR_METHOD_PMML && i1.k == i0.k && i1.sr_method == i0.sr_method,
                      "%ux%u %d fps %.0f Hz -> %ux%u %ls: not reopened (r %d) although anime Auto runs method %u", sz[0], sz[1], fps, hz, o[0], o[1], pr, r, ia.sr_method);
            }
        }
        std::printf("  Kodi sequence rows: %d; reopened %d (step lowered on %d), kept the open %d\n", rows, reopened, lowered, kept);
        CHECK(lowered > 0, "no row lowered the step: the rule that only lowers it is not shown");
    }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);
}

// 9. the output info's generation (pushcore_abi.h), the stub core called directly: an HDR open with the rewritten block
// (PUSHCORE_STUB_HDR_META); a live multiplier change is a new generation that the hosts' SyncOutputInfo takes with the new
// multiplier; an apply with nothing changed is none
static void TestOutputInfo()
{
    std::printf("== 9. output info generation (stub core direct)\n");
    const pm::Core core = pm::LoadCore(pm::CoreFile(g_stub), L"");
    const PushCoreApi* api = &core.api;
    ComPtr<ID3D11Device> dev;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    if (!core || FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 2, D3D11_SDK_VERSION, &dev, nullptr, nullptr))) {
        CHECK(false, "stub api / WARP device %s", core.why.c_str()); return;
    }
    SetEnvironmentVariableW(L"PUSHCORE_STUB_HDR_META", L"360,50,420,180");
    auto ps = pmSized<PushCoreSettings>(); ps.multiplier = 4;
    auto cfg = pmSized<PushCoreConfig>(); cfg.callerNow = PUSHCORE_NOW; cfg.settings = &ps;
    PushCoreStreamInfo si = {}; si.structSize = sizeof(si); si.width = W; si.height = H; si.format = PUSHCORE_INPUT_P010;
    si.range = 1; si.matrix = 9; si.primaries = 9; si.transfer = 16; si.displayHdr = 1;
    char err[256] = {};
    PushCore* c = api->open(&cfg, &si, dev.Get(), err, sizeof(err));
    SetEnvironmentVariableW(L"PUSHCORE_STUB_HDR_META", nullptr);
    if (!c) { CHECK(false, "stub open: %s", err); return; }
    PushCoreOutputInfo cur = {}; auto oi = pmSized<PushCoreOutputInfo>();
    auto noLog = [](const std::string&) {};
    CHECK(SyncOutputInfo(api, c, cur, noLog) && cur.generation >= 1 && cur.multiplier == 4, "open: generation %u multiplier %u", cur.generation, cur.multiplier);
    CHECK(cur.hdrMetaRewritten == 1 && cur.hdr10Metadata.maxMasteringLuminance == 360 && cur.hdr10Metadata.maxContentLightLevel == 420, "open: the rewritten block");
    const uint32_t g0 = cur.generation;
    ps.multiplier = 2;
    CHECK(api->setSettings(c, &ps) == PUSHCORE_OK && api->applySettings(c) == PUSHCORE_OK, "live multiplier 4 -> 2");
    CHECK(SyncOutputInfo(api, c, cur, noLog) && cur.generation == g0 + 1 && cur.multiplier == 2 && cur.hdrMetaRewritten == 1,
          "live multiplier: generation %u (open %u), multiplier %u", cur.generation, g0, cur.multiplier);
    CHECK(api->applySettings(c) == PUSHCORE_OK && api->outputInfo(c, &oi) == PUSHCORE_OK && oi.generation == g0 + 1, "nothing changed: no new generation (%u)", oi.generation);
    std::printf("  generation %u -> %u, multiplier 4 -> %u\n", g0, cur.generation, cur.multiplier);
    api->close(c);
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4) { std::printf("usage: pm_pc_abi_test <pm_pushcore.dll> <stub core folder> <scratch folder>\n"); return 2; }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);   // rows 1-5 as every caller before P416 (no hook)
    const BridgeStart start(L"abi", argv); const HMODULE b = start.bridge;
    if (!b) return 1;
#define GET(v, t, n) v = reinterpret_cast<t>(GetProcAddress(b, n))
    GET(open_, pm_pc_open_fn, "pm_pc_open"); GET(push_, pm_pc_push_fn, "pm_pc_push"); GET(poll_, pm_pc_poll_fn, "pm_pc_poll");
    GET(close_, pm_pc_close_fn, "pm_pc_close"); GET(describe_, pm_pc_describe_fn, "pm_pc_describe"); GET(abi_, pm_pc_abi_fn, "pm_pc_abi");
    GET(update_, pm_pc_update_fn, "pm_pc_update"); GET(flush_, pm_pc_flush_fn, "pm_pc_flush"); GET(output_, pm_pc_output_fn, "pm_pc_output");
    GET(openD_, pm_pc_open_d3d11_fn, "pm_pc_open_d3d11"); GET(pushD_, pm_pc_push_d3d11_fn, "pm_pc_push_d3d11"); GET(pollD_, pm_pc_poll_d3d11_fn, "pm_pc_poll_d3d11");
    if (!open_ || !push_ || !poll_ || !close_ || !describe_ || !abi_ || !update_ || !flush_ || !output_ || !openD_ || !pushD_ || !pollD_) { std::printf("FAIL: exports missing\n"); return 1; }
    CHECK(abi_() == PM_PC_ABI, "pm_pc_abi %u", abi_());
    GET(decide_, pm_pc_decide_fn, "pm_pc_decide"); CHECK(decide_ != nullptr, "pm_pc_decide exported");
    TestAbi2();
    if (decide_) TestNr(), TestPinnedReason(), TestPlayer();
    TestFilmCost();
    GET(pair_, pm_pc_pair_fn, "pm_pc_pair"); GET(plan_, pm_pc_plan_fn, "pm_pc_plan"); GET(work_, pm_pc_work_fn, "pm_pc_work"); CHECK(work_ != nullptr, "pm_pc_work exported");
    GET(status_, pm_status_fn, "pm_pc_status"); CHECK(status_ != nullptr, "pm_pc_status exported");
    if (status_) TestStatus();
    GET(hdr_, pm_pc_hdr_fn, "pm_pc_hdr"); CHECK(hdr_ != nullptr, "pm_pc_hdr exported");
    if (hdr_) TestHdr();
    TestPair();
    TestSrPlanes();
    TestRange();
    TestLost();
    TestBeside();
    TestMost();
    GET(came_, pm_pc_came_fn, "pm_pc_came"); TestCame();
    TestUserSet();
    TestDrawn();
    TestSrZeroCopy();
    GET(reopen_, pm_pc_reopen_drawn_fn, "pm_pc_reopen_drawn"); GET(animeStep_, pm_pc_anime_step_fn, "pm_pc_anime_step");
    CHECK(reopen_ != nullptr, "pm_pc_reopen_drawn exported");
    GET(lack_, pm_pc_lack_fn, "pm_pc_lack"); CHECK(lack_ != nullptr, "pm_pc_lack exported");
    if (reopen_ && lack_) TestAway();
    if (reopen_) TestP416();
    if (reopen_) TestP427();
    if (reopen_) TestP431();
    TestOutputInfo();
    std::printf(fails ? "pm_pc_abi_test: %d of %d checks FAILED\n" : "pm_pc_abi_test: %d checks passed\n", fails ? fails : checks, checks);
    return fails ? 1 : 0;
}
