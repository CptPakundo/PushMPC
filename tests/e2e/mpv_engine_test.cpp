// engine_test: the engine module through its C table (as vf_pushmpc drives it), no FFmpeg.
//   CPU, every OS: a moving box at 24 fps, smoother=4 -> 1 + 47 x 4 outputs in pushcore order (generated 1..3, then
//   the real frame); real frames byte-identical; the box of a generated frame sits between its neighbours; a hard cut
//   makes no blend (every generated frame equals a real one); a discontinuity makes no pair; NV12 / P010 / 10-bit
//   planar round trips.
//   Spacing, every OS: a 32 px box moving 4 px a frame at x4 and x8: even steps, no repeated positions.
//   Both run the CPU engine by name (backend=portable-cpu): they must not test whatever Auto picks on the machine.
//   The GPU is never used unless asked: without PUSHMPC_TEST_GPU=1 this test hides every Vulkan driver from the process
//   (VK_DRIVER_FILES / VK_ICD_FILENAMES), so Auto's portable-vulkan cannot pick a real GPU on a developer's PC.
//   Vulkan zero copy (same switches; engine_test_vkzc.h): NV12 frames on a Vulkan device of its own, the same box with a
//   discontinuity: every output (Dedup's held-back ones before the gap included), real frames exact, nothing across the cut.
//   Portable Vulkan, frames in host memory (PUSHMPC_TEST_GPU=1, or PUSHMPC_TEST_VULKAN=1 for a CPU Vulkan device such
//   as lavapipe in CI): the same moving box with Dedup's lookahead, so outputs may come up to that many source frames
//   late; every output is checked against the source it names (real frames byte-identical, the box in place).
//   D3D11, Windows: WARP device, NV12 textures, the stub pushcore (CPU blend) -> BGRA textures with the right pixels,
//   x2 order, pending() drains to 0. Every write runs with a host pipeline state bound as mpv's renderer leaves it (a
//   scissor rectangle, a blend state): every output, real and generated, must be whole and the host's state untouched.
//   Fast start (Windows, WARP + stub): quick graph, full graph on the worker, handover with no frame lost or doubled, a
//   seek in the quick phase and after the handover, a close while the full graph opens (read from the engine's log: without
//   PUSHMPC_ENGINE_LOG, which scripts/run-tests.py sets, skipped and said so).
// Modules assumed_gpu, contract, core_out_map, cpu, d3d11 (Windows), forwarded, vulkan, without on the one runner (tests/contract/logic_test.h).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <deque>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "pmeng.h"
#include "engine_output.h"   // the one engine output contract (scene, judge, rows per route)
#include "../../logic/auto/pair_rate.h"   // SourcePace
#include "../../routes/vapoursynth/src/player_file.h"   // the mpv scripts' side file (the player's file number)
#ifdef _WIN32
#include <windows.h>
#include <share.h>
#include <d3d11_4.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#endif

#include "../contract/logic_test.h"   // the one runner: modules, CHECK_MSG, the verdict line
#include "../support/grain_film.h"
#include "../support/grain_slow.h"
#include "../../engines/portable/portable_grain.h"   // kGrainRows
#include "../support/live_seen.h"

#ifdef _WIN32   // the D3D11 backend's piece, built with it
#include "../../routes/mpv/engine/assumed_gpu.h"
#include "../../platform/core/open_gate.h"
#include "../../platform/gpu/adapter.h"
#include "../pin_seed.h"
#include "../../platform/store/film_cost_seed.h"
// mpv's adapter judged when pushcore_capabilities does not answer, through the one adapter read (its DXGI description -> family):
// the same family as the filter's (caps.h FamilyOf), so older Radeons (RX 580, RX 640) are Radeon, not RX 5000 / RX 6000; RX 5700 XT stays RX 5000
LOGIC_MODULE(assumed_gpu)
{
    const struct { const wchar_t* name; uint32_t want; } rows[] = { { L"AMD Radeon RX 580", pm::kAmdOther }, { L"AMD Radeon RX 640", pm::kAmdOther }, { L"AMD Radeon RX 5700 XT", pm::kRdna1 } };
    for (const auto& r : rows) {
        DXGI_ADAPTER_DESC1 d{}; d.VendorId = pm::gpu::kRxVendor; wcsncpy_s(d.Description, r.name, _TRUNCATE);
        const uint32_t got = pme::AssumeGpu(pm::GpuAdapterOf(d).family).family;
        CHECK_MSG(got == r.want, "assumed GPU %ls: family %ls, want %ls", r.name, pm::FamilyName(got), pm::FamilyName(r.want));
    }
    // the adapter read's two entry points name the same adapter: a WARP device's (software) is in DXGI's list, every fact equal
    ComPtr<ID3D11Device> dev; pm::GpuAdapter a;
    const bool made = SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr));
    CHECK_MSG(made && pm::AdapterOfDevice(dev.Get(), a) && a.software, "adapter read: WARP device's adapter not read as software");
    const std::vector<pm::GpuAdapter> all = pm::GpuAdapters();
    CHECK_MSG(std::any_of(all.begin(), all.end(), [&](const pm::GpuAdapter& x) { return x.luid == a.luid && x.vendor == a.vendor && x.device == a.device &&
              x.name == a.name && x.family == a.family && x.software; }), "adapter read: the WARP device's adapter (%ls) is not among the %zu DXGI lists", a.name.c_str(), all.size());
}
#endif

#include "../../routes/mpv/engine/core_out_map.h"
#include "../../routes/mpv/engine/forward_backend.h"
// d3d11_backend's output mapping (core_out_map.h): plain pairs as before; a held-frame span pushcore re-timed whole (twos
// at x4, threes at x5 with 5 outputs over the span) lands every output on its own source and phase; pending reaches 0
LOGIC_MODULE(core_out_map)
{
    const int64_t step = 417083;   // 23.976 fps, 100 ns
    pmeng_core::OutMap m;
    int bad = 0;
    auto expect = [&](int64_t pts, uint32_t k, uint64_t src, uint32_t sub) {
        uint64_t s = 0; uint32_t f = 0, mul = 0;
        if (!m.Map(pts, k, s, f, mul) || s != src || f != sub || mul != k) { ++bad; std::printf("  map %lld x%u: got %llu/%u/%u, want %llu/%u\n", (long long)pts, k, (unsigned long long)s, f, mul, (unsigned long long)src, sub); }
    };
    for (uint64_t s = 0; s < 10; ++s) m.Submitted(s, int64_t(s) * step);
    for (uint64_t s = 0; s < 10; ++s) {
        if (s > 0) for (uint32_t i = 1; i < 4; ++i) expect(int64_t(s - 1) * step + int64_t(std::llround(double(step) * i / 4)), 4, s, i);
        expect(int64_t(s) * step, 4, s, 0);
    }
    CHECK_MSG(bad == 0 && m.Done() == 10, "out map: plain pairs at x4 (%d wrong, done %llu)", bad, (unsigned long long)m.Done());
    // twos: 11 held, one pair 10 -> 12 with 7 generated frames on the x4 grid
    for (uint64_t s = 10; s < 13; ++s) m.Submitted(s, int64_t(s) * step);
    bad = 0;
    for (int j = 1; j < 8; ++j) { const int64_t p = 10 * step + int64_t(std::llround(double(2 * step) * j / 8)); if (j < 4) expect(p, 4, 11, uint32_t(j)); else if (j == 4) expect(p, 4, 11, 0); else expect(p, 4, 12, uint32_t(j - 4)); }
    expect(12 * step, 4, 12, 0);
    CHECK_MSG(bad == 0 && m.Done() == 13, "out map: a twos span re-timed whole (%d wrong, done %llu)", bad, (unsigned long long)m.Done());
    // threes at x5: 14 and 15 held, 5 outputs over 13 -> 16 (phases 0.6, 1.2, 1.8, 2.4 intervals)
    for (uint64_t s = 13; s < 17; ++s) m.Submitted(s, int64_t(s) * step);
    bad = 0;
    const uint64_t want[4][2] = { { 14, 3 }, { 15, 1 }, { 15, 4 }, { 16, 2 } };
    for (int j = 1; j < 5; ++j) expect(13 * step + int64_t(std::llround(double(3 * step) * j / 5)), 5, want[j - 1][0], uint32_t(want[j - 1][1]));
    expect(16 * step, 5, 16, 0);
    CHECK_MSG(bad == 0 && m.Done() == 17, "out map: a threes span at x5 (%d wrong, done %llu)", bad, (unsigned long long)m.Done());
    // a file of two cadences: a pair submitted with its own count maps by it, the next one by the stream's again
    pmeng_core::OutMap v; uint64_t vs = 0; uint32_t vf = 0, vm = 0;
    v.Submitted(0, 0); v.Submitted(1, 400000, 4); v.Submitted(2, 900000);
    CHECK_MSG(v.Map(100000, 5, vs, vf, vm) && vs == 1 && vf == 1 && vm == 4 && v.Map(500000, 5, vs, vf, vm) && vs == 2 && vf == 1 && vm == 5, "out map: a pair's own count (%llu: %u of %u)", (unsigned long long)vs, vf, vm);
    m.Reset(20);
    uint64_t s = 0; uint32_t f = 0, mul = 0;
    CHECK_MSG(m.Done() == 20 && !m.Map(5, 4, s, f, mul), "out map: after a flush nothing maps until the next submit");
    // the sources inside pushcore: 12 submitted, the first 6 have their own output
    pmeng_core::OutMap q;
    for (uint64_t i = 0; i < 12; ++i) q.Submitted(i, int64_t(i) * step);
    for (uint64_t i = 0; i < 6; ++i) (void)q.Map(int64_t(i) * step, 4, s, f, mul);
    CHECK_MSG(q.Done() == 6, "out map: 6 of 12 sources are out (done %llu)", (unsigned long long)q.Done());
}

struct Pic {
    int w, h; uint32_t fmt; int bps;
    std::vector<uint8_t> p[3]; ptrdiff_t ls[3];
    Pic(int W, int H, uint32_t f) : w(W), h(H), fmt(f)
    {
        bps = (f == PMENG_FMT_YUV420P10 || f == PMENG_FMT_P010) ? 2 : 1;
        const bool semi = f == PMENG_FMT_NV12 || f == PMENG_FMT_P010;
        ls[0] = ptrdiff_t(w) * bps; p[0].assign(size_t(ls[0]) * h, 0);
        if (semi) { ls[1] = ptrdiff_t(w) * bps; p[1].assign(size_t(ls[1]) * (h / 2), 0); ls[2] = 0; }
        else { ls[1] = ls[2] = ptrdiff_t(w / 2) * bps; p[1].assign(size_t(ls[1]) * (h / 2), 0); p[2].assign(size_t(ls[2]) * (h / 2), 0); }
    }
    // luma value at (x, y) in 8-bit terms
    int Y(int x, int y) const
    {
        if (bps == 1) return p[0][size_t(y) * ls[0] + x];
        const uint16_t v = reinterpret_cast<const uint16_t*>(&p[0][size_t(y) * ls[0]])[x];
        return fmt == PMENG_FMT_P010 ? (v >> 8) : (v >> 2);
    }
    void SetY(int x, int y, int v8)
    {
        if (bps == 1) { p[0][size_t(y) * ls[0] + x] = uint8_t(v8); return; }
        uint16_t* r = reinterpret_cast<uint16_t*>(&p[0][size_t(y) * ls[0]]);
        r[x] = fmt == PMENG_FMT_P010 ? uint16_t((v8 << 2) << 6) : uint16_t(v8 << 2);
    }
    void FillChroma(int v8)
    {
        for (int i = 1; i < 3; ++i) {
            if (p[i].empty()) continue;
            if (bps == 1) std::memset(p[i].data(), v8, p[i].size());
            else { auto* q = reinterpret_cast<uint16_t*>(p[i].data()); for (size_t k = 0; k < p[i].size() / 2; ++k) q[k] = fmt == PMENG_FMT_P010 ? uint16_t((v8 << 2) << 6) : uint16_t(v8 << 2); }
        }
    }
    pmeng_image Img()
    {
        pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_CPU; im.fmt = fmt; im.width = w; im.height = h;
        for (int i = 0; i < 3; ++i) { im.data[i] = p[i].empty() ? nullptr : p[i].data(); im.linesize[i] = ls[i]; }
        im.range = 1; im.matrix = 1; im.primaries = 1; im.transfer = 1;
        return im;
    }
};

// background 40, a 32x32 box of 200 at x = bx
static void Box(Pic& pic, int bx)
{
    for (int y = 0; y < pic.h; ++y) for (int x = 0; x < pic.w; ++x) pic.SetY(x, y, (x >= bx && x < bx + 32 && y >= 64 && y < 96) ? 200 : 40);
    pic.FillChroma(128);
}

// The engine output contract (tests/e2e/engine_output.h) on this route's engine through its C table, one row per backend
// and format: portable-cpu (every OS; named, so Auto's pick on the machine is never what is tested; no lookahead, so every
// output names the source submitted last) and portable-vulkan with frames in host memory (vulkan_host_backend.cpp: Dedup's
// lookahead delays outputs, so they are drained after every submit and at finish()). allowCpu: a CPU Vulkan device
// (lavapipe) is fine (CI). Each output is judged against the source it names.
static const std::pair<uint32_t, const char*> kFormats[] = { { PMENG_FMT_YUV420P, "yuv420p" }, { PMENG_FMT_YUV420P10, "yuv420p10" }, { PMENG_FMT_NV12, "nv12" }, { PMENG_FMT_P010, "p010" } };
#ifdef _WIN32
// the user's GrainRemoval in the run's own root while one of these lives (never the user's own)
struct GrainSet {
    static inline bool on = false;
    struct Back { explicit Back(bool goes) { const DWORD v = goes; RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"GrainRestore", REG_DWORD, &v, sizeof v); } ~Back() { RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"GrainRestore"); } };   // ... and his GrainRestore
    explicit GrainSet(logic_test::Counts& lt_counts_) { const bool own = pm::Root() != pm::names::kRegRoot; CHECK(own); on = own && !RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"GrainRemoval", REG_SZ, L"On", sizeof(L"On")); CHECK(on); }
    ~GrainSet() { if (std::exchange(on, false)) RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"GrainRemoval"); }
};
#else
struct GrainSet { static constexpr bool on = false; };
#endif
// what the open says of it, in every row of a Vulkan engine: the setting reached the route
#define CHECK_GRAIN(row, text) CHECK_MSG(std::strstr(text, GrainSet::on ? "grain removal: on, strength 0.50" : "grain removal: off"), "%s: grain removal set %d: %s", row, int(GrainSet::on), text)
static void TestBox(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* backend, uint32_t fmt, const char* name, bool allowCpu = false)
{
    const eo::Scene c;
    const bool cpu = std::strcmp(backend, "portable-cpu") == 0;
    char row[64]; std::snprintf(row, sizeof(row), "%s/%s%s", backend, name, GrainSet::on ? "+grain" : "");
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = c.w; st.height = c.h; st.fmt = fmt; st.fps_num = 24000; st.fps_den = 1001;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    const std::string opts = "smoother=4\nbackend=" + std::string(backend) + (cpu ? "\nportable_threads=2\n" : allowCpu ? "\nvulkan_allow_cpu=1\n" : "\n");
    void* h = api->open(&dev, &st, opts.c_str(), &out, err, sizeof(err));
    if (!cpu && (!h || std::strcmp(out.engine, backend) != 0)) { logic_test::Skip(lt_counts_, std::string(row) + ": " + (h ? out.engine : err)); if (h) api->close(h); return; }
    CHECK_MSG(h, "mpv %s: open: %s", row, err);
    if (!h) return;
    std::printf("mpv %s: %s | %s\n", row, out.engine, out.description);
    if (!cpu) CHECK_GRAIN(row, out.description);
    if (cpu) {
        CHECK_MSG(std::strcmp(out.engine, "portable-cpu") == 0, "mpv %s: the CPU test runs on %s, not the CPU engine", row, out.engine);
        CHECK_MSG(std::strstr(out.description, "quality balanced"), "mpv %s: Auto's CPU quality is not balanced (wire::CpuLevel)", row);
        CHECK_MSG(out.multiplier == 4 && out.mem == PMENG_MEM_CPU && out.fmt == fmt && out.width == uint32_t(c.w), "mpv %s: output x%u mem %u fmt %u", row, out.multiplier, out.mem, out.fmt);
    }
    { const std::string seen = LiveSeen(); CHECK_MSG(seen.rfind("4x ", 0) == 0 && seen.find("24 \u2192 96 fps / ") != seen.npos, "mpv %s: live: the app sees '%s'", row, seen.c_str()); }
    eo::Judge j("mpv", row, c, cpu);
    std::vector<Pic> srcs;
    auto drain = [&]() {
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        while (api->peek(h, &oi, 0) == 1) {
            Pic dst(c.w, c.h, fmt);
            pmeng_image di = dst.Img();
            CHECK_MSG(api->write(h, &di) == PMENG_OK, "mpv %s: write: %s", row, api->last_error(h));
            bool same = oi.source < srcs.size();
            for (int i = 0; same && i < 3; ++i) same = srcs[size_t(oi.source)].p[i] == dst.p[i];
            j.Out(oi.source, oi.subframe, same, [&](int x, int y) { return dst.Y(x, y); });
        }
    };
    for (int s = 0; s < c.n; ++s) {
        srcs.emplace_back(c.w, c.h, fmt);
        Pic& src = srcs.back();
        for (int y = 0; y < c.h; ++y) for (int x = 0; x < c.w; ++x) src.SetY(x, y, eo::Luma(c, s, x, y));
        src.FillChroma(128);
        pmeng_image im = src.Img();
        j.Submitted(uint64_t(s));
        const int r = api->submit(h, &im, int64_t(s) * 41708, s == c.discAt ? PMENG_SUBMIT_DISCONTINUITY : 0u);
        CHECK_MSG(r == PMENG_OK, "mpv %s: submit %d -> %d %s", row, s, r, api->last_error(h));
        drain();
    }
    if (!cpu && api->finish) CHECK_MSG(api->finish(h) == PMENG_OK, "mpv %s: finish", row);
    drain();
    lt_counts_.failed += j.Verdict(api->pending(h));   // the contract's rows print their own FAIL lines
    char sbuf[512]; api->stats(h, sbuf, sizeof(sbuf));
    std::printf("mpv %s: %s\n", row, sbuf);
    api->close(h);
    CHECK_MSG(LiveSeen().empty(), "mpv %s: live: still shown after the end: %s", row, LiveSeen().c_str());
}

// Even spacing of generated frames (the VLC null decoder's picture: a 32 px box of 235 on 16 moving 4 px a frame).
// The box's x centroid two ways: intensity-weighted (sub-pixel) and over pixels above 128 (as the VLC CI's hwcheck
// measures it; a cross-faded edge instead of a moved one makes it jump). Every step between consecutive outputs must
// be within 0.5x..1.6x of the ideal 4/k px, and no output may repeat the previous position. Before the boundary-vector
// fix the CPU engine measured x4 steps of 0.50..2.16 px and 34 of 311 repeats at x8.
static void TestSpacing(logic_test::Counts& lt_counts_, const pmeng_api* api, int k)
{
    const int W = 640, H = 360, y0 = H / 2 - 16;   // the null decoder's geometry (box centred vertically)
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    const std::string opts = "smoother=" + std::to_string(k) + "\nportable_threads=2\nbackend=portable-cpu\n";
    void* h = api->open(&dev, &st, opts.c_str(), &out, err, sizeof(err));
    CHECK_MSG(h, "spacing x%d: open: %s", k, err);
    if (!h) return;
    CHECK_MSG(int(out.multiplier) == k, "spacing x%d: the engine runs x%u", k, out.multiplier);
    std::vector<double> wc, tc;
    for (int s = 0; s < 40; ++s) {
        Pic src(W, H, PMENG_FMT_YUV420P);
        const int bx = 16 + 4 * s;
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) src.SetY(x, y, (x >= bx && x < bx + 32 && y >= y0 && y < y0 + 32) ? 235 : 16);
        src.FillChroma(128);
        pmeng_image im = src.Img();
        CHECK_MSG(api->submit(h, &im, int64_t(s) * 41667, 0) == PMENG_OK, "spacing x%d: submit %d", k, s);
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        while (api->peek(h, &oi, 0) == 1) {
            Pic dst(W, H, PMENG_FMT_YUV420P);
            pmeng_image di = dst.Img();
            api->write(h, &di);
            double sw = 0, sx = 0, ts = 0, tn = 0;
            for (int y = y0 - 8; y < y0 + 40; ++y) for (int x = 0; x < W; ++x) {
                const int v = dst.Y(x, y);
                sw += v - 16; sx += double(v - 16) * x;
                if (v > 128) { ts += x; tn += 1; }
            }
            if (sw > 0 && tn > 0) { wc.push_back(sx / sw); tc.push_back(ts / tn); }
        }
    }
    const double ideal = 4.0 / k;
    for (int m = 0; m < 2; ++m) {
        const std::vector<double>& p = m ? tc : wc;
        double lo = 1e9, hi = -1e9; int repeats = 0, bad = 0;
        for (size_t i = 1; i < p.size(); ++i) {
            const double d = p[i] - p[i - 1];
            lo = std::min(lo, d); hi = std::max(hi, d);
            if (std::fabs(d) < 0.05) ++repeats;
            if (d < 0.5 * ideal || d > 1.6 * ideal) ++bad;
        }
        std::printf("spacing x%d %s: %zu outputs, steps %.3f..%.3f px (ideal %.3f), %d repeats, %d steps out of range\n", k,
                    m ? "threshold" : "weighted", p.size(), lo, hi, ideal, repeats, bad);
        CHECK_MSG(p.size() >= size_t(30 * k), "spacing x%d: only %zu outputs", k, p.size());
        if (m == 0) { char sb[512]; api->stats(h, sb, sizeof(sb)); std::printf("spacing x%d: %s\n", k, sb); }
        CHECK_MSG(repeats == 0 && bad == 0, "spacing x%d (%s): %d repeats, %d steps outside %.2f..%.2f px", k, m ? "threshold" : "weighted",
              repeats, bad, 0.5 * ideal, 1.6 * ideal);
    }
    api->close(h);
}

#include "mpv_engine_test_cadences.h"   // Refused, CadenceRun, TestCadences: files that switch between 24p and 30p

static bool EnvOn(const char* n) { const char* v = std::getenv(n); return v && *v == '1'; }

#ifdef _WIN32
// a decoder's device on the software adapter; false: none here, reported
static bool Warp(logic_test::Counts& lt_counts_, const char* what, ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx)
{
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1;
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    CHECK_MSG(SUCCEEDED(hr), "%s: WARP device: 0x%08lx", what, hr);
    ComPtr<ID3D10Multithread> mt; if (ctx && SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
    return SUCCEEDED(hr);
}
// The D3D11 tests' input: an NV12 texture as FFmpeg's hwupload pool makes it (no bind flags: WARP refuses NV12 arrays with
// shader binding); an array of `slices` when the adapter allows, else one slice. Returns the slice count, 0 = no NV12 here.
static UINT NewNV12(ID3D11Device* dev, UINT W, UINT H, UINT slices, ComPtr<ID3D11Texture2D>& in)
{
    D3D11_TEXTURE2D_DESC td = {}; td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = slices; td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &in))) return slices;
    td.ArraySize = 1;   // some drivers: no NV12 arrays
    return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &in)) ? 1 : 0;
}
static void TestD3D11(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1 };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    CHECK_MSG(SUCCEEDED(hr), "WARP device: 0x%08lx", hr);
    if (FAILED(hr)) return;
    ComPtr<ID3D10Multithread> mt; if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
    const UINT W = 256, H = 144;
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1;
    st.range = 1; st.matrix = 1; st.primaries = 1; st.transfer = 1;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsmoother=2\nsharper=off\ndisplay_fps=48\nforce_multiplier=2\n";
    SetEnvironmentVariableW(L"PUSHMPC_ENGINE_VERIFY", L"1");   // the engine's own output check (the GPU harness's NF4 judges it)
    void* h = api->open(&pd, &st, opts.c_str(), &out, err, sizeof(err));
    SetEnvironmentVariableW(L"PUSHMPC_ENGINE_VERIFY", nullptr);
    CHECK_MSG(h, "d3d11: open: %s", err);
    if (!h) return;
    std::printf("d3d11: %s | %s | x%u %ux%u fmt %u\n", out.engine, out.description, out.multiplier, out.width, out.height, out.fmt);
    CHECK_MSG(out.mem == PMENG_MEM_D3D11 && out.fmt == PMENG_FMT_BGRA, "d3d11: output mem %u fmt %u", out.mem, out.fmt);
    const uint32_t k = out.multiplier;
    CHECK_MSG(k == 2, "d3d11: multiplier %u, expected 2 (force_multiplier)", k);
    { const std::string seen = LiveSeen(); CHECK_MSG(seen.find("24 \u2192 48 fps") != seen.npos, "d3d11: live: the app sees '%s'", seen.c_str()); std::printf("d3d11: live: %s\n", seen.c_str()); }

    ComPtr<ID3D11Texture2D> in;
    const UINT slices = NewNV12(dev.Get(), W, H, 4, in);
    if (!slices) {
        UINT fs = 0; dev->CheckFormatSupport(DXGI_FORMAT_NV12, &fs);
        logic_test::Skip(lt_counts_, logic_test::Fmt("d3d11: this adapter cannot create NV12 textures (format support 0x%x)", fs));
        api->close(h); return;
    }
    D3D11_TEXTURE2D_DESC od = {}; od.Width = out.width; od.Height = out.height; od.MipLevels = 1; od.ArraySize = 1; od.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    od.SampleDesc.Count = 1; od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_TEXTURE2D_DESC sd = od; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stage; dev->CreateTexture2D(&sd, nullptr, &stage);

    // mpv's renderer (libplacebo) shares this immediate context and leaves its own pipeline state bound between the
    // filter's calls; seen on an RTX 5090: a rasterizer state with the scissor test on and a scissor rectangle of the
    // window's size, so a copy pass that inherited it wrote only that corner of each output (the rest stale or black).
    // Every write here runs with such a state bound (a 16 x 16 scissor at the origin, a blend state that writes no
    // channel), each output is read where that state would have kept the pass out, and the state must be ours after.
    D3D11_RASTERIZER_DESC rsd = {}; rsd.FillMode = D3D11_FILL_SOLID; rsd.CullMode = D3D11_CULL_NONE; rsd.ScissorEnable = TRUE; rsd.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> hostRs; dev->CreateRasterizerState(&rsd, &hostRs);
    D3D11_BLEND_DESC bld = {}; bld.RenderTarget[0].RenderTargetWriteMask = 0;
    ComPtr<ID3D11BlendState> hostBlend; dev->CreateBlendState(&bld, &hostBlend);
    const D3D11_RECT hostScissor = { 0, 0, 16, 16 };
    auto bindHostState = [&] { ctx->RSSetState(hostRs.Get()); ctx->RSSetScissorRects(1, &hostScissor); ctx->OMSetBlendState(hostBlend.Get(), nullptr, 0xffffffff); };
    // source frame s has luma 32 + 16 s (limited range): its RGB is close to (Y - 16) * 255 / 219, never 0 (an output
    // texture the pass did not write stays 0)
    auto want = [](int64_t s) { return int(std::lround((16.0 + 16.0 * double(s)) * 255.0 / 219.0)); };
    std::vector<uint8_t> nv12(size_t(W) * H * 3 / 2);
    int outputs = 0, reals = 0, wrong = 0, stateLost = 0;
    const int N = 12;
    auto take = [&](uint32_t timeout) {
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        while (api->peek(h, &oi, timeout) == 1) {
            ComPtr<ID3D11Texture2D> o; dev->CreateTexture2D(&od, nullptr, &o);
            pmeng_image di = pmSized<pmeng_image>(); di.mem = PMENG_MEM_D3D11; di.fmt = PMENG_FMT_BGRA; di.width = out.width; di.height = out.height; di.d3d11_texture = o.Get();
            bindHostState();
            CHECK_MSG(api->write(h, &di) == PMENG_OK, "d3d11: write: %s", api->last_error(h));
            ComPtr<ID3D11RasterizerState> rsNow; ComPtr<ID3D11BlendState> blNow; D3D11_RECT scNow[2] = {}; UINT nsc = 2;
            ctx->RSGetState(&rsNow); ctx->OMGetBlendState(&blNow, nullptr, nullptr); ctx->RSGetScissorRects(&nsc, scNow);
            if (rsNow.Get() != hostRs.Get() || blNow.Get() != hostBlend.Get() || nsc != 1 || scNow[0].right != 16 || scNow[0].bottom != 16) ++stateLost;
            ++outputs; if (oi.subframe == 0) ++reals;
            // every output, real and generated, at its centre and its bottom right corner (both outside the scissor):
            // a real frame its own grey, a generated one (the stub's blend of a pair) between its neighbours' greys
            ctx->CopyResource(stage.Get(), o.Get());
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                const int64_t src = int64_t(oi.source);
                const int lo = oi.subframe == 0 ? want(src) : want(std::max<int64_t>(0, src - 1)), hi = oi.subframe == 0 ? want(src) : want(src + 1);
                for (const auto& at : { std::pair<UINT, UINT>(W / 2, H / 2), std::pair<UINT, UINT>(out.width - 4, out.height - 4) }) {
                    const uint8_t* px = static_cast<const uint8_t*>(m.pData) + size_t(at.second) * m.RowPitch + size_t(at.first) * 4;
                    if (int(px[1]) < lo - 6 || int(px[1]) > hi + 6) {
                        ++wrong;
                        std::printf("d3d11: %s output of source %lld (subframe %u) at %u,%u: G %d, expected %d..%d\n", oi.subframe == 0 ? "real" : "generated", (long long)src, oi.subframe, at.first, at.second, px[1], lo, hi);
                    }
                }
                ctx->Unmap(stage.Get(), 0);
            }
            timeout = 0;
        }
    };
    for (int s = 0; s < N; ++s) {
        std::memset(nv12.data(), 32 + 16 * s, size_t(W) * H);
        std::memset(nv12.data() + size_t(W) * H, 128, size_t(W) * H / 2);
        const UINT slice = UINT(s) % slices;
        ctx->UpdateSubresource(in.Get(), D3D11CalcSubresource(0, slice, 1), nullptr, nv12.data(), W, W * H);
        pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get(); im.d3d11_slice = slice;
        im.range = 1; im.matrix = 1; im.primaries = 1; im.transfer = 1;
        int r, tries = 0;
        while ((r = api->submit(h, &im, int64_t(s) * 41667, 0)) == PMENG_BUSY && tries++ < 500) take(20);
        CHECK_MSG(r == PMENG_OK, "d3d11: submit %d -> %d %s", s, r, api->last_error(h));
        take(0);
    }
    for (int i = 0; i < 200 && api->pending(h) > 0; ++i) take(20);
    CHECK_MSG(api->pending(h) == 0, "d3d11: pending %u", api->pending(h));
    CHECK_MSG(reals == N, "d3d11: %d real frames, expected %d", reals, N);
    CHECK_MSG(outputs == N + (N - 1) * int(k - 1), "d3d11: %d outputs, expected %d (x%u)", outputs, N + (N - 1) * int(k - 1), k);
    CHECK_MSG(wrong == 0, "d3d11: %d output pixels wrong (the copy pass inherited the host's pipeline state?)", wrong);
    CHECK_MSG(stateLost == 0, "d3d11: %d writes left the host's pipeline state changed", stateLost);
    char sbuf[512]; api->stats(h, sbuf, sizeof(sbuf));
    const std::string verifyWant = "verify: 0 of " + std::to_string(outputs) + " written frames differ from pushcore's frame (0 not compared)";
    CHECK_MSG(std::strstr(sbuf, verifyWant.c_str()) != nullptr, "d3d11: the engine's own check (PUSHMPC_ENGINE_VERIFY) does not say '%s': %s", verifyWant.c_str(), sbuf);
    std::printf("d3d11: %d outputs (%d real), each checked outside a host scissor rectangle; %s\n", outputs, reals, sbuf);
    api->close(h);
    CHECK_MSG(LiveSeen().empty(), "d3d11: live: still shown after the end: %s", LiveSeen().c_str());
}

// R-MN1: Auto alone (no force_multiplier) must turn frame generation on. The stub pushcore answers
// pushcore_capabilities like the real one (an RTX 50 class GPU with every capability) only when the caller fills in
// structSize; a failed query must still leave frame generation on (judged by the adapter). 24 fps on a 48 Hz display:
// Auto's only fitting multiplier is x2.
static void TestD3D11Auto(logic_test::Counts& lt_counts_, const pmeng_api* api, bool capsFail)
{
    const char* name = capsFail ? "d3d11 auto (capabilities fail)" : "d3d11 auto";
    _putenv_s("PUSHCORE_STUB_CAPS_FAIL", capsFail ? "1" : "0");
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!Warp(lt_counts_, name, dev, ctx)) return;
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = 320; st.height = 180; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1;
    st.range = 1; st.matrix = 1; st.primaries = 1; st.transfer = 1;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsharper=off\ndisplay_fps=48\n";
    void* h = api->open(&pd, &st, opts.c_str(), &out, err, sizeof(err));
    CHECK_MSG(h, "%s: open: %s", name, err);
    if (h) {
        std::printf("%s: %s | x%u\n", name, out.description, out.multiplier);
        CHECK_MSG(out.multiplier == 2, "%s: multiplier %u, expected 2 (Auto must generate frames)", name, out.multiplier);
        api->close(h);
    }
    _putenv_s("PUSHCORE_STUB_CAPS_FAIL", "0");
}

#include "mpv_engine_test_assist.h"   // TestD3D11Assist

// Fast start in mpv's own route against the stub (PUSHMPC_TEST_QUICK_ANY_GPU=1
// lets the quick start run on WARP): the quick graph opens, the full graph opens on the backend's worker when the test
// lets it (PUSHCORE_STUB_FULL_HOLD) and takes over at a submit. Checked: every output in order, real frames right, no frame
// missing or doubled at the handover, a flush (seek) right after it, and a close while the full graph is still opening.
static std::string ReadFile(const char* path)
{
    std::string t; FILE* f = _fsopen(path, "rb", _SH_DENYNO);   // fopen_s shuts the engine out while the test reads, and the engine drops that log line
    if (!f) return t;
    char b[4096]; size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) t.append(b, n);
    fclose(f);
    return t;
}
static int Count(const std::string& t, const char* needle)
{
    int n = 0;
    for (size_t at = t.find(needle); at != std::string::npos; at = t.find(needle, at + 1)) ++n;
    return n;
}
// the frame's HDR10 static metadata reaches pushcore's stream info through the first-frame correction
// (d3d11_backend.cpp): one reopen when it differs from the open; mpv's per-seek re-creation reuses the cache (no reopen);
// a stream without it is 0, never the cached stream's. Read from the stub's open log; one table, one open per row.
static void TestD3D11StaticMeta(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    char logPath[MAX_PATH] = {}, tmp[MAX_PATH] = {};
    GetTempPathA(MAX_PATH, tmp); GetTempFileNameA(tmp, "pms", 0, logPath);
    _putenv_s("PUSHCORE_STUB_LOG", logPath);
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!Warp(lt_counts_, "static meta", dev, ctx)) return;
    const UINT W = 192, H = 108;
    ComPtr<ID3D11Texture2D> in;
    if (!NewNV12(dev.Get(), W, H, 1, in)) { logic_test::Skip(lt_counts_, "static meta: no NV12 textures on this adapter"); return; }
    // the stub's pushcore_open lines: "open <n> ..." at a line start (routeState/routeAdopt/routeReset lines also contain "open ")
    auto opens = [](const std::string& t, size_t* last) {
        int n = 0;
        for (size_t at = 0; at < t.size(); at = t.find('\n', at) + 1) {
            if (t.compare(at, 5, "open ") == 0 && at + 5 < t.size() && t[at + 5] >= '0' && t[at + 5] <= '9') { ++n; if (last) *last = at; }
            if (t.find('\n', at) == std::string::npos) break;
        }
        return n;
    };
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
    const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsharper=off\ndisplay_fps=48\nforce_multiplier=2\n";
    struct Row { const char* what; float m[3]; int reopens; const char* want; } rows[] = {
        { "HDR10 frame", { 1000, 1000, 774 }, 1, "meta 1000/1000/774" },
        { "same stream re-created (seek)", { 1000, 1000, 774 }, 0, "meta 1000/1000/774" },
        { "frame without", { 0, 0, 0 }, 1, "meta 0/0/0" },
    };
    for (const Row& r : rows) {
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1;
        st.range = 1; st.matrix = 1; st.primaries = 1; st.transfer = 1;
        pmeng_output out = pmSized<pmeng_output>();
        char err[512] = {};
        DeleteFileA(logPath);
        void* h = api->open(&pd, &st, opts.c_str(), &out, err, sizeof(err));
        CHECK_MSG(h, "static meta (%s): open: %s", r.what, err);
        if (!h) continue;
        const int atOpen = opens(ReadFile(logPath), nullptr);
        pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get();
        im.range = 1; im.matrix = 1; im.primaries = 1; im.transfer = 1;
        im.mastering_peak_nits = r.m[0]; im.max_cll_nits = r.m[1]; im.max_fall_nits = r.m[2];
        CHECK_MSG(api->submit(h, &im, 0, PMENG_SUBMIT_DISCONTINUITY) == PMENG_OK, "static meta (%s): submit: %s", r.what, api->last_error(h));
        api->close(h);
        const std::string t = ReadFile(logPath);
        size_t last = std::string::npos;
        const int reopens = opens(t, &last) - atOpen;
        CHECK_MSG(reopens == r.reopens, "static meta (%s): %d reopens, expected %d", r.what, reopens, r.reopens);
        CHECK_MSG(last == std::string::npos || t.find(r.want, last) < t.find('\n', last), "static meta (%s): the stream info does not carry '%s': %s", r.what, r.want, t.c_str());
    }
    _putenv_s("PUSHCORE_STUB_LOG", "");
    DeleteFileA(logPath);
}
// SDR shown on an HDR screen with nothing set: HDR10 out (PushMPC's curve, a stage of the core); switched off, or on an SDR screen: sRGB
static void TestD3D11SdrToHdr(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!Warp(lt_counts_, "SDR to HDR", dev, ctx)) return;
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = 320; st.height = 180; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1;
    st.range = 1; st.matrix = 1; st.primaries = 1; st.transfer = 1;
    struct Row { const char* opts; bool hdr; };
    for (const Row& r : { Row{ "display_hdr=1", true }, Row{ "display_hdr=1 sdr_to_hdr=off", false }, Row{ "display_hdr=0", false } }) {
        std::string o = std::string("core_dir=") + PME_STUB_DIR + "\ndisplay_fps=48\n" + r.opts + "\n";
        std::replace(o.begin() + std::ptrdiff_t(o.size() - std::strlen(r.opts) - 1), o.end(), ' ', '\n');
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        void* h = api->open(&pd, &st, o.c_str(), &out, err, sizeof(err));
        CHECK_MSG(h, "SDR to HDR (%s): open: %s", r.opts, err);
        if (!h) continue;
        CHECK_MSG(out.hdr_output == (r.hdr ? 1u : 0u) && out.transfer == (r.hdr ? 16 : 13) && out.primaries == (r.hdr ? 9 : 1), "SDR to HDR (%s): HDR %d, transfer %d, primaries %d",
                  r.opts, int(out.hdr_output), int(out.transfer), int(out.primaries));
        api->close(h);
    }
}
static void TestD3D11Quick(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    Refused refused;
    const char* logPath = std::getenv("PUSHMPC_ENGINE_LOG");   // the handover is read from the engine's log
    if (!logPath || !*logPath) { logic_test::Skip(lt_counts_, "quick start: PUSHMPC_ENGINE_LOG not set"); return; }
    _putenv_s("PUSHMPC_TEST_QUICK_ANY_GPU", "1");
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!Warp(lt_counts_, "quick", dev, ctx)) return;
    const UINT W = 160, H = 90;
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
    // sharper=on with upscaler=RTX asks for RTX VSR (the stub reports an RTX 50 class GPU): an NGX stage, so the quick start is
    // wanted (round 20: Auto's own upscaler steps aside at this enlargement, so the test names the upscaler)
    const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsmoother=2\nsharper=on\nupscaler=RTX\ndisplay_fps=48\nforce_multiplier=2\n";
    ComPtr<ID3D11Texture2D> in;
    if (!NewNV12(dev.Get(), W, H, 1, in)) { logic_test::Skip(lt_counts_, "quick: no NV12 textures on this adapter"); return; }
    std::vector<uint8_t> nv12(size_t(W) * H * 3 / 2);

    struct Run {
        void* h = nullptr; pmeng_output out{}; int outputs = 0, reals = 0, wrong = 0, order = 0; int64_t lastSrc = -1; uint32_t lastSub = 0, k = 0; int fps = 0;   // fps: what the stream was opened with; its pictures keep that rate
        std::deque<int> sources;   // the submitted source numbers whose real frame has not come out yet (pixel check)
        Run After() const { Run n; n.h = h; n.out = out; n.fps = fps; return n; }   // the same stream behind a seek, counted anew
    };
    auto open = [&](Run& r, int fps, const char* more = "") {
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = fps; st.fps_den = 1;
        st.range = 1; st.matrix = 1; st.primaries = 1; st.transfer = 1;
        r.out.structSize = sizeof(r.out); r.fps = fps;
        char err[512] = {};
        r.h = api->open(&pd, &st, (opts + more).c_str(), &r.out, err, sizeof(err));
        CHECK_MSG(r.h, "quick: open (%d a second, '%s'): %s", fps, more, err);
        return r.h != nullptr;
    };
    D3D11_TEXTURE2D_DESC od = {}; od.Width = W; od.Height = H; od.MipLevels = 1; od.ArraySize = 1; od.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    od.SampleDesc.Count = 1; od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_TEXTURE2D_DESC sd = od; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stage; dev->CreateTexture2D(&sd, nullptr, &stage);
    using pm::test::OpenGate; OpenGate gate; const auto hold = OpenGate::Hold;   // every call of a player's goes through the gate, by name
    auto take = [&](Run& r, uint32_t timeout) {
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        while (gate.Call("peek", [&] { return api->peek(r.h, &oi, timeout); }) == 1) {
            ComPtr<ID3D11Texture2D> o; dev->CreateTexture2D(&od, nullptr, &o);
            pmeng_image di = pmSized<pmeng_image>(); di.mem = PMENG_MEM_D3D11; di.fmt = PMENG_FMT_BGRA; di.width = r.out.width; di.height = r.out.height; di.d3d11_texture = o.Get();
            const int wrote = gate.Call("write", [&] { return api->write(r.h, &di); });
            refused.Take(wrote == PMENG_OK, "write", (long long)oi.source, wrote, api->last_error(r.h));
            ++r.outputs; r.k = oi.multiplier;
            // presentation order: (source s, subframe 1) before (s, 0)? pushcore order is generated 1..k-1 then the real frame
            if (oi.subframe == 0) {
                ++r.reals;
                if (int64_t(oi.source) != r.lastSrc + 1 && r.lastSrc >= 0) ++r.order;
                r.lastSrc = int64_t(oi.source);
                ctx->CopyResource(stage.Get(), o.Get());
                D3D11_MAPPED_SUBRESOURCE m{};
                if (SUCCEEDED(ctx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                    const uint8_t* px = static_cast<const uint8_t*>(m.pData) + size_t(H / 2) * m.RowPitch + (W / 2) * 4;
                    const int sn = r.sources.empty() ? -1 : r.sources.front();
                    if (!r.sources.empty()) r.sources.pop_front();
                    const int want = int(std::lround(4.0 * (sn % 50) * 255.0 / 219.0));
                    if (std::abs(int(px[1]) - want) > 6) { ++r.wrong; std::printf("quick: real %llu: G %d, expected ~%d\n", (unsigned long long)oi.source, px[1], want); }
                    ctx->Unmap(stage.Get(), 0);
                }
            }
            timeout = 0;
        }
    };
    auto submit = [&](Run& r, int s, uint32_t flags, int64_t us = -1) {   // us: the picture's time, -1 = at the stream's own rate
        std::memset(nv12.data(), 16 + 4 * (s % 50), size_t(W) * H);
        std::memset(nv12.data() + size_t(W) * H, 128, size_t(W) * H / 2);
        ctx->UpdateSubresource(in.Get(), 0, nullptr, nv12.data(), W, W * H);
        r.sources.push_back(s);
        pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get(); im.d3d11_slice = 0;
        im.range = 1; im.matrix = 1; im.primaries = 1; im.transfer = 1;
        int rc, tries = 0;
        while ((rc = gate.Call("submit", [&] { return api->submit(r.h, &im, us < 0 ? int64_t(s) * 1000000 / r.fps : us, flags); })) == PMENG_BUSY && tries++ < 500) take(r, 20);
        refused.Take(rc == PMENG_OK, "submit", s, rc, api->last_error(r.h));
        take(r, 0);
    };
    auto drain = [&](Run& r) { for (int i = 0; i < 200 && api->pending(r.h) > 0; ++i) take(r, 20); CHECK_MSG(api->pending(r.h) == 0, "quick: pending %u", api->pending(r.h));
                              CHECK_MSG(refused.n == 0, "quick: %d calls refused, the first: %s", refused.n, refused.first.c_str()); refused = {};
                              const char* const call = gate.Waited(); CHECK_MSG(!call, "quick: a call waited for a graph's open: %s", call); };

    // the order of events is set here, never by a clock: the stub holds the full graph's open until it is let go; then one source
    // after another from s on until the engine's log holds `want` handovers (the engine acts on a submit); the next source
    auto hands = [&] { return Count(ReadFile(logPath), "quick start: handover at"); };
    auto untilHand = [&](Run& r, int s, int want) {
        for (const ULONGLONG t0 = GetTickCount64(); hands() < want && GetTickCount64() - t0 < 60000; Sleep(5)) submit(r, s++, 0);
        CHECK_MSG(hands() == want, "quick: %d handovers, expected %d", hands(), want);
        return s;
    };
    // a change that needs a new graph, then ten pictures more; the next source
    auto beside = [&](Run& r, int s, const char* what, auto&& change, auto&& over) {
        const std::string wrong = gate.Beside(change, over, [&] {
            submit(r, s++, 0);
            gate.Call("pending", [&] { return int(api->pending(r.h)); });
            gate.Call("describe", [&] { pmeng_output now = pmSized<pmeng_output>(); return api->describe(r.h, &now); });
        });
        CHECK_MSG(wrong.empty(), "quick: %s: %s", what, wrong.c_str());
        for (const int at = s + 10; s < at; ++s) submit(r, s, 0);
        return s;
    };
    // 1) continuous across the handover, then a seek (flush) right after it
    const int hand0 = hands();
    hold(true);
    {
        Run r;
        if (open(r, 24)) {
            CHECK_MSG(Count(ReadFile(logPath), "open (cold): quick graph, the full graph follows") >= 1, "quick: the quick start did not run (see the engine log: 'quick start not used')");
            for (int s = 0; s < 8; ++s) submit(r, s, 0);
            const uint32_t opening = api->patience(r.h); hold(false);   // pictures come, but another graph is being made: how long it is busy is nobody's to say
            const int at = untilHand(r, 8, hand0 + 1), N = at + 10;
            for (int s = at; s < N; ++s) submit(r, s, 0);
            drain(r);
            const uint32_t k = r.out.multiplier;
            const uint32_t runs = api->patience(r.h); CHECK_MSG(opening == 0 && runs >= 4000, "quick: how long it may be busy: %u ms while the full graph opens, %u behind the handover", opening, runs);
            CHECK_MSG(r.reals == N, "quick: %d real frames, expected %d", r.reals, N);
            CHECK_MSG(r.outputs == N + (N - 1) * int(k - 1), "quick: %d outputs, expected %d (x%u): a frame missing or doubled at the handover", r.outputs, N + (N - 1) * int(k - 1), k);
            CHECK_MSG(r.order == 0 && r.wrong == 0, "quick: %d out-of-order, %d wrong real frames", r.order, r.wrong);
            std::printf("quick: continuous %d outputs (%d real), x%u\n", r.outputs, r.reals, k);
            // a seek right after the handover
            CHECK_MSG(api->flush(r.h) == PMENG_OK, "quick: flush: %s", api->last_error(r.h));
            Run s2 = r.After();
            for (int s = N + 30; s < N + 40; ++s) submit(s2, s, s == N + 30 ? PMENG_SUBMIT_DISCONTINUITY : 0);
            drain(s2);
            CHECK_MSG(s2.reals == 10 && s2.outputs == 10 + 9 * int(k - 1) && s2.wrong == 0, "quick: after the seek %d outputs (%d real, %d wrong)", s2.outputs, s2.reals, s2.wrong);
            api->close(r.h);
        }
    }
    // 2) a seek during the quick phase, then the handover
    hold(true);
    {
        Run r;
        if (open(r, 25)) {
            for (int s = 0; s < 5; ++s) submit(r, s, 0);
            CHECK_MSG(api->flush(r.h) == PMENG_OK, "quick: flush in the quick phase: %s", api->last_error(r.h));
            Run s2 = r.After();
            for (int s = 40; s < 45; ++s) submit(s2, s, s == 40 ? PMENG_SUBMIT_DISCONTINUITY : 0);
            hold(false);
            const int at = untilHand(s2, 45, hand0 + 2), n = at + 5 - 40;
            for (int s = at; s < at + 5; ++s) submit(s2, s, 0);
            drain(s2);
            const uint32_t k = r.out.multiplier;
            CHECK_MSG(s2.reals == n && s2.outputs == n + (n - 1) * int(k - 1) && s2.wrong == 0 && s2.order == 0, "quick: seek in the quick phase: %d outputs (%d real, %d wrong, %d order)", s2.outputs, s2.reals, s2.wrong, s2.order);
            api->close(r.h);
        }
    }
    // 2b) the full graph's RTX VSR stops while the file plays (PUSHCORE_STUB_SR_LOST): the next choice in its place, once, every source frame out in
    // order; the next instance of the same file (mpv makes one at every seek) plans without it from its start
    hold(true);
    _putenv_s("PUSHCORE_STUB_SR_LOST", "0");   // PUSHCORE_SR_METHOD_RTX
    const char* const lostLine = "the next choice takes its place";
    const int lost0 = Count(ReadFile(logPath), lostLine);
    for (int pass = 0; pass < 2; ++pass) {
        Run r;
        if (!open(r, 23, "file=77\n")) break;   // a rate of its own: no other section gets this warm graph
        CHECK_MSG(Count(r.out.description, "; RTX VSR: stopped while this file played") == pass, "quick: a lost upscaler (instance %d): the status says it once, from the instance after the loss: %s", pass, r.out.description);
        int s = 0;
        if (pass == 0) { for (; s < 8; ++s) submit(r, s, 0); hold(false); s = untilHand(r, s, hands() + 1); }   // the second instance gets the warm full graph
        const int at = s, N = at + 52;
        for (; s < N; ++s) { if (s == at + 12 || s == at + 32) Sleep(1100); submit(r, s, 0); }   // the state is read once a second
        drain(r);
        CHECK_MSG(r.reals == N && r.order == 0 && r.wrong == 0, "quick: a lost upscaler (instance %d): %d real frames of %d, %d out of order, %d wrong", pass, r.reals, N, r.order, r.wrong);
        CHECK_MSG(Count(ReadFile(logPath), lostLine) == lost0 + 1, "quick: a lost upscaler (instance %d): %d replacements said, 1 expected", pass, Count(ReadFile(logPath), lostLine) - lost0);
        api->close(r.h);
    }
    _putenv_s("PUSHCORE_STUB_SR_LOST", "");
    // 2c) the loss and a second cadence (23p, then 30p) in one submit, no one rate for both (the multiplier is fixed): the next choice still comes.
    // Counted: the loss's own line, with a new choice behind it. The content meter decides at a time of its own, and its new choice is not this row's
    if (Run r; open(r, 23, "file=78\n")) {
        const int said0 = Count(ReadFile(logPath), lostLine);
        pm::SourcePace pace;   // fed as the engine's own: says at which picture the second cadence is sustained
        int s = 0, after = 0; int64_t us = 0;
        for (; after < 10 && s < 400; ++s) {
            if (s) us += s < 130 ? 43478 : 33333;
            pace.Feed(us * 10, false, 23);
            if (!after && pace.Moved()) { _putenv_s("PUSHCORE_STUB_SR_LOST", "0"); Sleep(1100); }   // the loss is read once a second: at this submit
            submit(r, s, 0, us);
            after += pace.Moved();
        }
        drain(r);
        const std::string log = ReadFile(logPath);
        const int said = Count(log, lostLine) - said0;
        const bool came = log.find("-> Auto again:", log.rfind(lostLine)) != std::string::npos;
        CHECK_MSG(after == 10 && said == 1 && came && r.reals == s && r.order == 0 && r.wrong == 0, "quick: the loss and a second cadence in one submit: the loss said %d times, 1 expected, a new choice after it: %s; %d real frames of %d, %d out of order, %d wrong", said, came ? "yes" : "no", r.reals, s, r.order, r.wrong);
        api->close(r.h);
    }
    _putenv_s("PUSHCORE_STUB_SR_LOST", "");
    // 2d) the next choice for a lost upscaler, its graph's open held (beside): every picture comes out
    if (Run r; open(r, 22, "file=79\n")) {
        const int from = untilHand(r, 0, hands() + 1), said0 = Count(ReadFile(logPath), lostLine);
        const auto came = [&] { const std::string log = ReadFile(logPath); return Count(log, lostLine) > said0 && log.find("-> Auto again:", log.rfind(lostLine)) != std::string::npos; };
        const int s = beside(r, from, "a lost upscaler's next choice", [] { _putenv_s("PUSHCORE_STUB_SR_LOST", "0"); }, came);
        drain(r);
        std::printf("quick: a change during play: %d of %d pictures out\n", r.reals, s);
        CHECK_MSG(came(), "quick: a change during play: the new choice never came");
        CHECK_MSG(r.reals == s && r.outputs == s + (s - 1) * int(r.out.multiplier - 1) && r.order == 0 && r.wrong == 0, "quick: a change during play: %d real pictures of %d, %d outputs, %d out of order, %d wrong", r.reals, s, r.outputs, r.order, r.wrong);
        _putenv_s("PUSHCORE_STUB_SR_LOST", "");
        api->close(r.h);
    }
    // 2e) a setting the user changes while the file plays (another program writes the store): the same way, no new filter and no seek. One that asks
    // for another output size, or PushMPC off, is a new open's: the engine tells the player once, and nothing of it runs before
    CHECK(pm::Root() != pm::names::kRegRoot);   // the run's own root, never the user's
    if (Run r; pm::Root() != pm::names::kRegRoot && open(r, 21, "file=80\n")) {
        int s = untilHand(r, 0, hands() + 1);
        const auto set = [](const wchar_t* name, const std::wstring& v) {
            if (v.empty()) RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), name);
            else RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), name, REG_SZ, v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t)));
        };
        const auto overs = [&] { return Count(ReadFile(logPath), "change over at"); };
        const int over0 = overs();
        s = beside(r, s, "a setting changed", [&] { set(L"HudLock", L"On"); }, [&] { return overs() > over0; });
        CHECK_MSG(overs() == over0 + 1, "quick: a setting changed during play: %d graphs took over, 1 expected", overs() - over0);
        const auto asks = [&] { pmeng_output now{}; now.structSize = sizeof(now); return api->describe(r.h, &now) == 1 && now.reopen == 1; };
        const bool early = asks();
        const int again0 = Count(ReadFile(logPath), "the filter is opened again now");
        set(L"Enable", L"0");
        for (const ULONGLONG t0 = GetTickCount64(); Count(ReadFile(logPath), "the filter is opened again now") == again0 && GetTickCount64() - t0 < 20000; Sleep(20)) submit(r, s++, 0);
        CHECK_MSG(!early && asks() && overs() == over0 + 1, "quick: PushMPC switched off during play: a new open asked for %d (before it: %d), %d graphs took over, 1 expected", int(asks()), int(early), overs() - over0);
        for (const wchar_t* n : { L"HudLock", L"Enable" }) set(n, L"");
        for (const int at = s + 10; s < at; ++s) submit(r, s, 0);
        drain(r);
        CHECK_MSG(r.reals == s && r.order == 0 && r.wrong == 0, "quick: a setting changed during play: %d real pictures of %d, %d out of order, %d wrong", r.reals, s, r.order, r.wrong);
        api->close(r.h);
    }
    // 2f) the player says that its screen runs at another rate (pmeng.h set): the same way; an open whose words are older takes what was said, one whose
    // words are newer does not
    const char* const rated = "file=81\nsmoother=auto\nforce_multiplier=0\n";   // over the 48 Hz of opts: x2 of 20p
    if (Run r; open(r, 20, rated)) {
        int s = untilHand(r, 0, hands() + 1);
        const auto overs = [&] { return Count(ReadFile(logPath), "change over at"); };
        const int over0 = overs(); const uint32_t was = r.k; int said = 0;
        s = beside(r, s, "another screen rate", [&] { said = gate.Call("set", [&] { return api->set ? api->set(r.h, "display_fps=120\nsay=1\n") : 0; }); }, [&] { return overs() > over0; });
        for (const int at = 120; s < at; ++s) submit(r, s, 0);   // 120: past the 104 pictures after which the measured rate counts
        drain(r);
        std::printf("quick: another screen rate during play: x%u, then x%u, %d of %d pictures out\n", was, r.k, r.reals, s);
        CHECK_MSG(said == 1 && overs() == over0 + 1 && was == 2 && r.k > was, "quick: another screen rate during play: taken %d, %d graphs took over, 1 expected; x%u, then x%u", said, overs() - over0, was, r.k);
        CHECK_MSG(r.reals == s && r.order == 0 && r.wrong == 0, "quick: another screen rate during play: %d real pictures of %d, %d out of order, %d wrong", r.reals, s, r.order, r.wrong);
        api->close(r.h);
        uint32_t k[2] = {};
        for (int i = 0; i < 2; ++i) if (Run n; open(n, 20, (std::string(rated) + (i ? "say=2\n" : "")).c_str())) {
            k[i] = n.out.multiplier;
            if (i && api->set) api->set(n.h, "say=0\n");   // nothing of it reaches the rows below
            api->close(n.h);
        }
        CHECK_MSG(k[0] == r.k && k[1] == was, "quick: the next open with the old words runs x%u, want x%u; with newer ones x%u, want x%u", k[0], r.k, k[1], was);
    }
    // 3) close while the full graph is still opening: its worker closes it later, nothing is left open
    hold(true);   // no full graph opens before the second stream has, however long that takes
    {
        Run r;
        if (open(r, 26)) {
            for (int s = 0; s < 3; ++s) submit(r, s, 0);
            drain(r);
            // its worker is inside the open before the stream closes: one that has not begun opens nothing, so nothing would be closed
            CHECK_MSG(OpenGate::AwaitHeld(), "quick: the full graph's open did not begin");
            api->close(r.h);
        }
        // the next open drops the quick state (a reopen) and the late full graph is closed by its worker
        Run r2;
        const bool opened = open(r2, 27);
        hold(false);
        if (opened) {
            for (int i = 0; i < 1500 && Count(ReadFile(logPath), "no longer wanted) closed") < 1; ++i) Sleep(20);
            CHECK_MSG(Count(ReadFile(logPath), "no longer wanted) closed") >= 1, "quick: the late full graph was not closed");
            for (int s = 0; s < 10; ++s) submit(r2, s, 0);
            drain(r2);
            CHECK_MSG(r2.reals == 10 && r2.wrong == 0, "quick: after the late open %d real, %d wrong", r2.reals, r2.wrong);
            api->close(r2.h);
        }
    }
    // 4) round 8b: the player's file number (extra file=N; mpv re-creates the filter on every seek with the same one). The
    //    same number again (a seek) keeps the route's gate; a new number resets it on the reused core; other settings in
    //    the same file while the quick graph runs reopen it, and the gate goes from the closed quick graph to the new one
    //    (pushcore_routeState / routeAdopt: one core alive at a time). Read from the stub (pushcore_stub_route).
    {
        using RouteFn = void (*)(uint32_t*);
        auto rfn = reinterpret_cast<RouteFn>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_route"));
        CHECK_MSG(rfn != nullptr, "quick: the stub has no pushcore_stub_route");
        const bool newCore8 = !EnvOn("PUSHCORE_STUB_OLDER");
        hold(true);   // the quick graph stays the core for these opens, however long they take
        uint32_t c[14][4] = {};
        auto step = [&](int i, const char* file, int force) {
            Run r;
            if (open(r, 28, ("force_multiplier=" + std::to_string(force) + "\nfile=" + file + "\n").c_str())) { for (int s = 0; s < 3; ++s) submit(r, s, 0); drain(r); api->close(r.h); }
            if (rfn) rfn(c[i]);
        };
        // the scripts' side file (player_file.h: <temp>/pushmpc-file-<pid>.txt, this process): none for steps 1-8
        const std::string side = pmvs::PlayerFilePath();
        auto sideSet = [&](const char* v) { if (FILE* f = std::fopen(side.c_str(), "wb")) { std::fputs(v, f); std::fclose(f); } };
        if (!side.empty()) std::remove(side.c_str());
        const int sideLines0 = Count(ReadFile(logPath), "(the scripts' side file)");
        if (rfn) rfn(c[0]);
        step(1, "7", 2);   // file 7 (another stream than before: an open)
        step(2, "7", 2);   // file 7 again: a seek's re-created filter, the warm quick graph flushed
        step(3, "8", 2);   // file 8: a new file on the warm core
        step(4, "8", 3);   // file 8, other settings: the quick graph reopened, its gate handed on
        step(5, "9", 3);   // file 9: a new file again
        // no file number (no side file and no file= option: an older script, a user's own --vf without PushMPC's
        // scripts): as before, nothing is reset (the gate crosses files and seeks alike); a reopen of the same stream
        // still hands the gate on, nothing is refused
        step(6, "", 3);
        step(7, "", 3);
        step(8, "", 2);    // other settings while the quick graph runs: reopened, the gate handed on
        // the side file the mpv scripts write in on_preloaded (no file= in the options): the same rules; a file= option wins
        const bool haveSide = !side.empty();
        CHECK_MSG(haveSide, "quick: no temp folder for the side file (TMP / TEMP)");
        if (haveSide) {
            sideSet("41\n"); step(9, "", 2);    // file 41 from the side file
            step(10, "", 2);                    // file 41 again: a seek
            sideSet("42\n"); step(11, "", 2);   // file 42: a new file on the warm core
            step(12, "50", 2);                  // the option (50) wins over the side file (42): a new file
            sideSet("43\n"); step(13, "50", 2); // the option again (the side file says 43): the same file
            std::remove(side.c_str());
        }
        const int sideLines = Count(ReadFile(logPath), "(the scripts' side file)") - sideLines0;
        hold(false);
        if (haveSide) CHECK_MSG(sideLines == 3, "quick: %d engine log lines name the side file (want 3: steps 9-11)", sideLines);
        if (rfn && newCore8 && haveSide) {
            CHECK_MSG(c[10][2] == c[9][2], "quick: a seek (the same side-file number) reset the gate");
            CHECK_MSG(c[11][2] == c[10][2] + 1, "quick: a new side-file number did not reset the gate (%u -> %u)", c[10][2], c[11][2]);
            CHECK_MSG(c[12][2] == c[11][2] + 1, "quick: the file option did not win over the side file (resets %u -> %u)", c[11][2], c[12][2]);
            CHECK_MSG(c[13][2] == c[12][2] && c[13][3] == 0, "quick: the side file changed under a file option reset the gate (%u -> %u), refused %u", c[12][2], c[13][2], c[13][3]);
        } else if (rfn && haveSide) {
            CHECK_MSG(c[13][0] == 0 && c[13][1] == 0 && c[13][2] == 0 && c[13][3] == 0, "quick: an older core got route state calls with the side file (%u %u %u %u)", c[13][0], c[13][1], c[13][2], c[13][3]);
        }
        if (rfn && newCore8) {
            CHECK_MSG(c[2][2] == c[1][2], "quick: a seek (the same file number) reset the gate");
            CHECK_MSG(c[3][2] == c[2][2] + 1, "quick: a new file number did not reset the gate (%u -> %u)", c[2][2], c[3][2]);
            CHECK_MSG(c[4][0] == c[3][0] + 1 && c[4][1] == c[3][1] + 1 && c[4][2] == c[3][2], "quick: the reopen in the same file did not hand the gate on (states %u -> %u, adopted %u -> %u)", c[3][0], c[4][0], c[3][1], c[4][1]);
            CHECK_MSG(c[5][2] == c[4][2] + 1 && c[5][1] == c[4][1] && c[5][3] == 0, "quick: file 9 reset %u -> %u, adopted %u -> %u, refused %u", c[4][2], c[5][2], c[4][1], c[5][1], c[5][3]);
            CHECK_MSG(c[8][2] == c[5][2] && c[8][1] == c[5][1] + 1 && c[8][3] == 0, "quick: without a file number: resets %u -> %u (want none), adopted %u -> %u (want one, the reopen), refused %u", c[5][2], c[8][2], c[5][1], c[8][1], c[8][3]);
        } else if (rfn) {
            CHECK_MSG(c[8][0] == 0 && c[8][1] == 0 && c[8][2] == 0 && c[8][3] == 0, "quick: an older core got route state calls (%u %u %u %u)", c[8][0], c[8][1], c[8][2], c[8][3]);
        }
        std::printf("quick: the route's gate per file (%s core): %u states out, %u adopted, %u new-file resets, %u refused\n", newCore8 ? "a newer" : "an older", c[8][0], c[8][1], c[8][2], c[8][3]);
    }
    _putenv_s("PUSHMPC_TEST_QUICK_ANY_GPU", "");
    // round 8: the route's handover as the stub saw it (pushcore_stub_quick: quick graphs opened with
    // PUSHCORE_FLAG_QUICK_GRAPH, gate handovers before the full graph's first frame, refused calls). With
    // the stub one step newer than the engine: every quick graph flagged, one handover of the gate per handover; one step older
    // (PUSHCORE_STUB_OLDER=1): no flag, no call.
    using QuickFn = void (*)(uint32_t*);
    if (auto qfn = reinterpret_cast<QuickFn>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_quick"))) {
        uint32_t c[4] = {};
        qfn(c);
        const bool newCore = !EnvOn("PUSHCORE_STUB_OLDER");
        const int handed = hands() - hand0, gates = Count(ReadFile(logPath), "route's gate goes from the quick graph to the full graph");
        CHECK_MSG(c[3] == 0, "quick: %u route handovers refused by the core (out of order or an unflagged quick graph)", c[3]);
        if (newCore) CHECK_MSG(c[0] >= 3 && c[1] >= 2 && int(c[1]) == handed && gates >= handed, "quick: route handover with a newer core: %u flagged, %u carried, %d handovers", c[0], c[1], handed);
        else CHECK_MSG(c[0] == 0 && c[1] == 0 && c[2] == 0 && gates == 0, "quick: an older core got %u flagged opens, %u handovers", c[0], c[1]);
        std::printf("quick: the route's handover (%s core): %u flagged quick graphs, %u carried, %u stayed, %u refused\n", newCore ? "a newer" : "an older", c[0], c[1], c[2], c[3]);
    } else CHECK_MSG(false, "quick: the stub has no pushcore_stub_quick");
}
#endif

static void SetEnv(const char* n, const char* v)
{
#ifdef _WIN32
    _putenv_s(n, v);
#else
    setenv(n, v, 1);
#endif
}

#ifdef _WIN32
// A file whose cadence changes (eo::Cadences): once both cadences are sustained two outputs are 1 / 120 s apart throughout, whatever plays; a seek (mpv
// builds the filter again, the same file number) keeps it from its first pictures; 30p first needs a larger graph: one reload, no picture lost; a pure
// 24p and a pure 30p file run as before
static void TestD3D11Cadences(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!Warp(lt_counts_, "cadences", dev, ctx)) return;
    const UINT W = 160, H = 90;
    ComPtr<ID3D11Texture2D> in;
    if (!NewNV12(dev.Get(), W, H, 1, in)) { std::printf("cadences: SKIP (no NV12 textures on this adapter)\n"); return; }
    std::vector<uint8_t> nv12(size_t(W) * H * 3 / 2, 128);
    for (const auto& row : eo::Cadences()) {
        pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = row.tag; st.fps_den = 1;
        st.range = 1; st.matrix = 1; st.primaries = 1; st.transfer = 1;
        pmeng_output out = pmSized<pmeng_output>();
        char err[512] = {};
        const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsharper=off\ndisplay_fps=120\ndisplay_hdr=0\nfile=" + row.file + "\n";
        void* h = api->open(&pd, &st, opts.c_str(), &out, err, sizeof(err));
        CHECK_MSG(h, "cadences, %s: open: %s", row.name, err);
        if (!h) continue;
        D3D11_TEXTURE2D_DESC od = {}; od.Width = out.width; od.Height = out.height; od.MipLevels = 1; od.ArraySize = 1; od.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        od.SampleDesc.Count = 1; od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> o; dev->CreateTexture2D(&od, nullptr, &o);
        CadenceRun run(row);
        const auto take = [&](uint32_t timeout) {
            pmeng_out_info oi = pmSized<pmeng_out_info>();
            while (api->peek(h, &oi, timeout) == 1) {
                pmeng_image di = pmSized<pmeng_image>(); di.mem = PMENG_MEM_D3D11; di.fmt = PMENG_FMT_BGRA; di.width = out.width; di.height = out.height; di.d3d11_texture = o.Get();
                const int wrote = api->write(h, &di);
                run.refused.Take(wrote == PMENG_OK, "write", (long long)oi.source, wrote, api->last_error(h));
                run.Out(oi); timeout = 0;
            }
        };
        for (int s = 0; s < int(run.at.size()); ++s) {
            std::memset(nv12.data(), 16 + (s * 4) % 200, size_t(W) * H);
            ctx->UpdateSubresource(in.Get(), 0, nullptr, nv12.data(), W, W * H);
            pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get();
            im.range = 1; im.matrix = 1; im.primaries = 1; im.transfer = 1;
            int r, tries = 0;
            while ((r = api->submit(h, &im, int64_t(run.at[size_t(s)]) * 1000, 0)) == PMENG_BUSY && tries++ < 500) take(20);
            run.refused.Take(r == PMENG_OK, "submit", s, r, api->last_error(h));
            take(0);
        }
        for (int i = 0; i < 200 && api->pending(h) > 0; ++i) take(20);
        api->close(h);
        run.Verdict(lt_counts_, "pushcore", out.multiplier, out.description);
    }
}

// Round 12 (mpcfix F2: the route counted at 2.1 ms kept 10x; it measured 4.1 ms later and 10x could not be delivered):
// the held-frame route's measured work grows after it was counted. The stub reports the route armed with a set cost
// (PUSHCORE_STUB_ROUTE); the backend reads it once a second (one share window, 3 s, before it counts). Auto on a 240 Hz
// display: counted at a small cost; while the film keeps up without a break no growth moves the multiplier (its quality gives way); at a seek it
// goes down to what fits; a lower reading after it changes nothing (the term is a sticky maximum).
static void TestD3D11RouteGrowth(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (!Warp(lt_counts_, "route", dev, ctx)) return;
    const UINT W = 160, H = 90;
    ComPtr<ID3D11Texture2D> in;
    if (!NewNV12(dev.Get(), W, H, 1, in)) { logic_test::Skip(lt_counts_, "route: no NV12 textures on this adapter"); return; }
    SetEnv("PUSHCORE_STUB_ROUTE", "0.3 1.0 1.0 0 0");   // 1.3 ms per source frame
    const FilmCost cost;
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1;
    st.range = 1; st.matrix = 1; st.primaries = 1; st.transfer = 1;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    // the display given whole (240 Hz, SDR): the plan does not depend on this PC's display or Windows HDR state
    const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsharper=off\ndisplay_fps=240\ndisplay_hdr=0\nfile=";   // the player's number of the film
    void* h = api->open(&pd, &st, (opts + "1\n").c_str(), &out, err, sizeof(err));
    CHECK_MSG(h, "route: open: %s", err);
    if (!h) { SetEnv("PUSHCORE_STUB_ROUTE", ""); return; }
    D3D11_TEXTURE2D_DESC od = {}; od.Width = out.width; od.Height = out.height; od.MipLevels = 1; od.ArraySize = 1; od.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    od.SampleDesc.Count = 1; od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint8_t> nv12(size_t(W) * H * 3 / 2);
    uint32_t kNow = out.multiplier; Refused refused;
    std::vector<uint32_t> seen = { kNow };   // every multiplier the outputs showed, in order
    int s = 0;
    auto take = [&](uint32_t timeout) {
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        while (api->peek(h, &oi, timeout) == 1) {
            ComPtr<ID3D11Texture2D> o; dev->CreateTexture2D(&od, nullptr, &o);
            pmeng_image di = pmSized<pmeng_image>(); di.mem = PMENG_MEM_D3D11; di.fmt = PMENG_FMT_BGRA; di.width = out.width; di.height = out.height; di.d3d11_texture = o.Get();
            const int wrote = api->write(h, &di);
            refused.Take(wrote == PMENG_OK, "write", (long long)oi.source, wrote, api->last_error(h));
            kNow = oi.multiplier;
            if (kNow != seen.back()) seen.push_back(kNow);
            timeout = 0;
        }
    };
    auto play = [&](ULONGLONG ms, DWORD each = 15) {   // each: the clock's time a source picture of 41.7 ms takes at least
        const ULONGLONG t0 = GetTickCount64();
        while (GetTickCount64() - t0 < ms) {
            std::memset(nv12.data(), 16 + (s * 4) % 200, size_t(W) * H);
            std::memset(nv12.data() + size_t(W) * H, 128, size_t(W) * H / 2);
            ctx->UpdateSubresource(in.Get(), 0, nullptr, nv12.data(), W, W * H);
            pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get();
            im.range = 1; im.matrix = 1; im.primaries = 1; im.transfer = 1;
            int r, tries = 0;
            while ((r = api->submit(h, &im, int64_t(s) * 41667, 0)) == PMENG_BUSY && tries++ < 500) take(20);
            refused.Take(r == PMENG_OK, "submit", s, r, api->last_error(h));
            ++s;
            take(0);
            Sleep(each);
        }
        take(20);
    };
    play(4600);   // armed for one share window and read once more: counted at 1.3 ms
    const uint32_t kCounted = kNow;
    std::printf("route: Auto x%u at open, x%u with the route counted at 1.3 ms\n", out.multiplier, kCounted);
    CHECK_MSG(kCounted >= 3, "route: x%u with the route counted: no room to test a step-down", kCounted);
    // a film that falls behind (step/film.h): with work that fits nothing is given up; over the frame's time the count gives way, and a seek brings it back
    SetEnv("PUSHCORE_STUB_GROUP_MS", "20"); play(6000, 60);
    CHECK_MSG(kNow == kCounted, "late: 20 of 41.7 ms measured, x%u -> x%u", kCounted, kNow);
    // the rule wants its pictures in the clock's time: on a full PC that is more than seven seconds. The first look is where it was, then until the count has moved
    constexpr ULONGLONG kMostMs = 90000; const auto until = [&](auto&& moved, DWORD each) { play(7000, each); for (const ULONGLONG t0 = GetTickCount64(); !moved() && GetTickCount64() - t0 < kMostMs;) play(500, each); };
    SetEnv("PUSHCORE_STUB_GROUP_MS", "50"); until([&] { return kNow < kCounted; }, 60); const uint32_t kLate = kNow;
    CHECK_MSG(kLate < kCounted && kLate >= 1, "late: 50 of 41.7 ms measured and the film behind: still x%u", kLate);
    SetEnv("PUSHCORE_STUB_GROUP_MS", "");
    CHECK_MSG(api->flush(h) == PMENG_OK, "late: the seek: %s", api->last_error(h));
    play(1500);
    std::printf("late: x%u, behind x%u, after a seek x%u\n", kCounted, kLate, kNow);
    CHECK_MSG(kNow == kCounted, "late: after a seek x%u, before x%u", kNow, kCounted);
    seen = { kNow };
    SetEnv("PUSHCORE_STUB_ROUTE", "0.3 1.01 1.0 0 0");   // 1.31 ms: grew, the same multiplier fits
    play(4400);
    CHECK_MSG(kNow == kCounted, "route: a growth to 1.31 ms changed the multiplier x%u -> x%u", kCounted, kNow);
    // a creeping cost, to where a plan made anew takes fewer pictures: the film keeps up, so its count stays
    double grownMs = 0;
    for (const double repair : { 6.0, 14.0, 22.0 }) {
        char b[96]; std::snprintf(b, sizeof(b), "0.3 %.1f 1.0 0 0", repair);
        SetEnv("PUSHCORE_STUB_ROUTE", b);
        play(2200);
        grownMs = 0.3 + repair;
    }
    const uint32_t kStays = kNow; const size_t shown = seen.size();
    CHECK_MSG(api->flush(h) == PMENG_OK, "route: the seek: %s", api->last_error(h));
    play(1500); const uint32_t kStepped = kNow;
    std::string trail; for (uint32_t k : seen) trail += " x" + std::to_string(k);
    std::printf("route: grown to %.1f ms: x%u stays x%u, after a seek x%u (outputs showed:%s)\n", grownMs, kCounted, kStays, kStepped, trail.c_str());
    CHECK_MSG(kStays == kCounted && shown == 1, "route: the route grew to %.1f ms and the count moved without a break (%s)", grownMs, trail.c_str());
    CHECK_MSG(kStepped < kCounted, "route: the route grew to %.1f ms and at a seek frame generation did not step down (x%u)", grownMs, kStepped);
    bool down = true; for (size_t i = 1; i < seen.size(); ++i) down = down && seen[i] < seen[i - 1];
    CHECK_MSG(down, "route: the multiplier went up while the route's cost only grew (%s)", trail.c_str());
    SetEnv("PUSHCORE_STUB_ROUTE", "0.3 1.0 1.0 0 0");   // measures less again: the term stays (a sticky maximum while armed)
    play(2200);
    CHECK_MSG(kNow == kStepped, "route: a lower reading after the step-down changed the multiplier x%u -> x%u", kStepped, kNow);
    for (int i = 0; i < 200 && api->pending(h) > 0; ++i) take(20);
    CHECK_MSG(refused.n == 0, "route: %d calls refused, the first: %s", refused.n, refused.first.c_str());
    api->close(h);
    CHECK_MSG(FilmCost::Stored(), "route: the film's costs are not in the store");
    SetEnv("PUSHCORE_STUB_ROUTE", "");
    const char* logEnv = std::getenv("PUSHMPC_ENGINE_LOG");
    // the next film plans with what the store holds; its pictures take far longer: the late rule gives the count up, and a seek brings back what the film's costs say fits, no more
    SetEnvironmentVariableW(L"PUSHCORE_STUB_COST", L"45,0,1");
    h = api->open(&pd, &st, (opts + "2\n").c_str(), &out, err, sizeof(err));
    CHECK_MSG(h, "late: the next film: %s", err);
    if (h) {
        const uint32_t kStored = kNow = out.multiplier; seen = { kNow };
        const auto timed = [&] { return logEnv && *logEnv ? Count(ReadFile(logEnv), "frame generation times ran at another count") : 0; };   // said when a film's times first became its costs
        const int was = timed();
        SetEnv("PUSHCORE_STUB_GROUP_MS", "20"); play(6000);
        for (const ULONGLONG t0 = GetTickCount64(); logEnv && *logEnv && timed() == was && GetTickCount64() - t0 < kMostMs;) play(500);
        SetEnv("PUSHCORE_STUB_GROUP_MS", "200"); until([&] { return kNow + 2 <= kStored; }, 60); const uint32_t kGiven = kNow;   // two lower: the count behind the seek has to lie between
        SetEnv("PUSHCORE_STUB_GROUP_MS", "");
        CHECK_MSG(api->flush(h) == PMENG_OK, "late: the seek: %s", api->last_error(h));
        play(1500);
        std::printf("late: the stored costs give x%u, behind x%u, after a seek x%u\n", kStored, kGiven, kNow);
        CHECK_MSG(kGiven < kNow && kNow < kStored, "late: stored x%u, behind x%u, after a seek x%u", kStored, kGiven, kNow);
        for (int i = 0; i < 200 && api->pending(h) > 0; ++i) take(20);
        api->close(h);
    }
    FilmCost::Forget();
    if (!logEnv || !*logEnv) logic_test::Skip(lt_counts_, "the route's log lines: PUSHMPC_ENGINE_LOG not set");
    else {
        const std::string log = ReadFile(logEnv);
        const int grew = Count(log, "held-frame route's measured work grew to"), steps = Count(log, "frame generation steps down to");
        CHECK_MSG(steps >= 1 && grew >= 2, "route: the log shows %d growth line(s) and %d step-down(s)", grew, steps);
        std::printf("route: the log: %d growth line(s), %d step-down(s)\n", grew, steps);
    }
}
#endif

#ifdef PME_TEST_VULKAN_ZC
#include "mpv_engine_test_hdr.h"    // TestHdr: an ordinary film shown in HDR
#include "mpv_engine_test_seen.h"   // TestSeen: Colour vision assist on the engines of our own
#include "mpv_engine_test_vkzc.h"   // TestVulkanZeroCopy: Vulkan frames on a device of its own, a discontinuity, the cadence rows
#endif

// A still with Dedup on (the CPU engine's held frames): a moving box, a 12-frame freeze mid-stream, motion again, and a
// freeze at the end of the stream. A still must keep the output going at k pictures per source frame (never collapse to
// one picture for its length), the timestamps rising, and nothing withheld at the end beyond the lookahead.
static void TestStill(logic_test::Counts& lt_counts_, const pmeng_api* api, int k)
{
    const int W = 320, H = 160;
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    const std::string opts = "smoother=" + std::to_string(k) + "\nportable_threads=2\nbackend=portable-cpu\ndedup=yes\n";
    void* h = api->open(&dev, &st, opts.c_str(), &out, err, sizeof(err));
    CHECK_MSG(h, "still x%d: open: %s", k, err);
    if (!h) return;
    // source frame s: the box's x (a freeze repeats the last position)
    std::vector<int> pos;
    for (int s = 0; s < 16; ++s) pos.push_back(4 * s);                 // motion
    for (int s = 0; s < 12; ++s) pos.push_back(pos.back());            // a still mid-stream (12 repeats > the lookahead)
    for (int s = 0; s < 12; ++s) pos.push_back(pos.back() + 4);        // motion
    for (int s = 0; s < 10; ++s) pos.push_back(pos.back());            // a still at the end of the stream
    const int N = int(pos.size());
    int outputs = 0, back = 0, longest = 0, run = 0;
    int64_t lastPts = -1;
    for (int s = 0; s < N; ++s) {
        Pic src(W, H, PMENG_FMT_YUV420P);
        Box(src, 8 + pos[size_t(s)]);
        pmeng_image im = src.Img();
        CHECK_MSG(api->submit(h, &im, int64_t(s) * 41667, 0) == PMENG_OK, "still x%d: submit %d", k, s);
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        int here = 0;
        while (api->peek(h, &oi, 0) == 1) {
            Pic dst(W, H, PMENG_FMT_YUV420P);
            pmeng_image di = dst.Img();
            api->write(h, &di);
            ++outputs; ++here;
            // the output's place on the k grid: subframe j > 0 lies between source - 1 and source, 0 is the source itself
            const int64_t t = oi.subframe ? (int64_t(oi.source) - 1) * k + oi.subframe : int64_t(oi.source) * k;
            if (t <= lastPts) ++back;
            lastPts = t;
        }
        run = here ? 0 : run + 1;                                     // source frames in a row that gave no output
        longest = std::max(longest, run);
    }
    const int look = 3;   // Dedup's lookahead (cadence.h / held_dedup.h)
    std::printf("still x%d: %d sources, %d outputs (ideal %d), at most %d source frames in a row without an output, %d steps back\n",
                k, N, outputs, 1 + (N - 1) * k, longest, back);
    CHECK_MSG(back == 0, "still x%d: %d outputs out of order", k, back);
    CHECK_MSG(longest <= look + 1, "still x%d: %d source frames in a row without an output (a still collapsed)", k, longest);
    CHECK_MSG(outputs >= 1 + (N - 1 - look) * k, "still x%d: %d outputs, at least %d expected (k per source frame, the lookahead's tail aside)",
          k, outputs, 1 + (N - 1 - look) * k);
    api->close(h);
}

// The Mac self-test's stream through the host-memory Vulkan engine, driven as vf_pushmpc drives it (submit, BUSY ->
// take what is ready with a 20 ms wait and submit again, at the end finish() then take until nothing is pending):
// libmpv_host's 48-frame moving ramp (320x180, wrapping every 256 px) at x2 must play to its end, every output
// delivered, well within the host's 120 s. On a software Vulkan device (lavapipe) here; on the Mac VMs this is the
// path that never reached the end of the clip.
static void TestVulkanHostToEof(logic_test::Counts& lt_counts_, const pmeng_api* api, bool allowCpu)
{
    const int W = 320, H = 180, N = 48, k = 2;
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    const std::string opts = std::string("smoother=2\nbackend=portable-vulkan\n") + (allowCpu ? "vulkan_allow_cpu=1\n" : "");
    void* h = api->open(&dev, &st, opts.c_str(), &out, err, sizeof(err));
    if (!h || std::strcmp(out.engine, "portable-vulkan") != 0) {
        logic_test::Skip(lt_counts_, std::string("vulkan host to EOF: ") + (h ? out.engine : err));
        if (h) api->close(h);
        return;
    }
    std::printf("vulkan host to EOF: %s\n", out.description);
    const auto t0 = std::chrono::steady_clock::now();
    auto secs = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    int outputs = 0, busy = 0, errors = 0;
    auto take = [&](uint32_t timeoutMs, bool untilEmpty) {   // vf_pushmpc.c drain()
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        for (int n = 0;; ++n) {
            const int r = api->peek(h, &oi, n == 0 || untilEmpty ? timeoutMs : 0);
            if (r < 0) { ++errors; return; }
            if (r == 0) return;
            Pic dst(W, H, PMENG_FMT_YUV420P);
            pmeng_image di = dst.Img();
            if (api->write(h, &di) != PMENG_OK) { ++errors; return; }
            ++outputs;
        }
    };
    for (int s = 0; s < N && secs() < 60; ++s) {
        Pic src(W, H, PMENG_FMT_YUV420P);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) src.SetY(x, y, (x + y / 2 + s * 4) & 255);   // libmpv_host.c write_y4m
        src.FillChroma(128);
        pmeng_image im = src.Img();
        int r;
        for (int tries = 0; (r = api->submit(h, &im, int64_t(s) * 41667, 0)) == PMENG_BUSY && tries * 20 <= 10000; ++tries) { ++busy; take(20, false); }
        if (r != PMENG_OK) { ++errors; std::printf("vulkan host to EOF: submit %d -> %d %s\n", s, r, api->last_error(h)); break; }
        take(0, false);
    }
    if (api->finish) api->finish(h);
    take(10000, true);
    const double t = secs();
    std::printf("vulkan host to EOF: %d outputs of %d in %.1f s (%d busy retries), pending %u, %d errors\n", outputs, 1 + (N - 1) * k, t,
                busy, api->pending(h), errors);
    CHECK_MSG(errors == 0 && api->pending(h) == 0, "vulkan host to EOF: %d errors, %u pending at the end", errors, api->pending(h));
    CHECK_MSG(outputs == 1 + (N - 1) * k, "vulkan host to EOF: %d outputs, expected %d", outputs, 1 + (N - 1) * k);
    CHECK_MSG(t < 60, "vulkan host to EOF: %.1f s for a 2 s clip", t);
    api->close(h);
}

#include "mpv_engine_test_comb.h"   // TestComb: interlaced input, told from its pictures

// The module's C table, fetched once before any module opens it. CPU / WARP test runs never pick a GPU on their own: every
// Vulkan driver hidden unless PUSHMPC_TEST_GPU=1 or PUSHMPC_TEST_VULKAN=1 (before the module loads the Vulkan loader).
static const bool gpuAsked = EnvOn("PUSHMPC_TEST_GPU"), vulkanAsked = EnvOn("PUSHMPC_TEST_VULKAN");
static const pmeng_api* Api(logic_test::Counts& lt_counts_)
{
    static bool first = true;
    static const pmeng_api* api = nullptr;
    static pmeng_api table;
    if (!first) return api;
    first = false;
    if (!gpuAsked && !vulkanAsked) {
        SetEnv("VK_DRIVER_FILES", "pushmpc-engine-test-no-driver.json");
        SetEnv("VK_ICD_FILENAMES", "pushmpc-engine-test-no-driver.json");
    }
    char why[256] = {};
    if (pmeng_take_api(&table, pmeng_get_api(PMENG_NOW), PMENG_NOW, PMENG_OLDEST, why, sizeof(why))) api = &table;
    CHECK_MSG(api, "pmeng_get_api: %s", why);
    if (api) std::printf("%s\n", api->version());
    return api;
}

// ---- two ages of the interface (pmeng.h): the numbers, the table, and the structs on the real module
// a caller's struct that states `by` bytes less or more than this build's: what it does not state, and what the module cannot know, keeps its mark
template <class T> struct Aged {
    alignas(T) uint8_t b[sizeof(T) + 32];
    size_t known;
    explicit Aged(int by) : known(sizeof(T) + std::min(by, 0))
    {
        const uint32_t size = uint32_t(int(sizeof(T)) + by);
        std::memset(b, 0xA5, sizeof(b)); std::memset(b, 0, known); std::memcpy(b, &size, sizeof(size));
    }
    T* operator->() { return reinterpret_cast<T*>(b); }
    T* get() { return operator->(); }
    bool Kept() const { return std::all_of(b + known, b + sizeof(b), [](uint8_t v) { return v == 0xA5; }); }
};
LOGIC_MODULE(contract)
{
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    const struct { const char* what; uint16_t now, oldest; uint32_t myNow, myOldest; const char* refused; } ages[] = {   // refused: null = used
        { "module one newer", 2, 1, 1, 1, nullptr }, { "caller one newer", 1, 1, 2, 1, nullptr },
        { "module dropped the caller's", 2, 2, 1, 1, "update the older one" }, { "caller dropped the module's", 1, 1, 2, 2, "update the older one" },
        { "broken range", 1, 2, 2, 1, "broken" }, { "no range", 0, 0, 1, 1, "broken" } };
    for (const auto& a : ages) {
        pmeng_api theirs = *api, mine; char why[256] = {};
        theirs.now = a.now; theirs.oldest = a.oldest;
        const int used = pmeng_take_api(&mine, &theirs, a.myNow, a.myOldest, why, sizeof(why));
        CHECK_MSG(a.refused ? !used && std::strstr(why, a.refused) : used && !why[0], "%s: %s, '%s'", a.what, used ? "used" : "refused", why);
    }
    const struct { const char* what; const pmeng_api* table; uint32_t size; const char* refused; bool comb, finish; } tables[] = {
        { "no table", nullptr, 0, "no PushMPC engine interface", false, false }, { "table without its required calls", api, uint32_t(offsetof(pmeng_api, stats)), "incomplete", false, false },
        { "shortest table", api, PMENG_API_1_0, nullptr, false, false }, { "table that ends inside the meter", api, uint32_t(offsetof(pmeng_api, comb_flag)), nullptr, false, true },
        { "longer table", api, uint32_t(sizeof(pmeng_api)) + 8, nullptr, true, true } };
    for (const auto& t : tables) {
        struct { pmeng_api a; void* later; } theirs{ t.table ? *t.table : pmeng_api{}, nullptr }; pmeng_api mine{}; char why[256] = {};
        theirs.a.structSize = t.size;
        const int used = pmeng_take_api(&mine, t.table ? &theirs.a : nullptr, PMENG_NOW, PMENG_OLDEST, why, sizeof(why));
        CHECK_MSG(t.refused ? !used && std::strstr(why, t.refused) : used && !why[0], "%s: %s, '%s'", t.what, used ? "used" : "refused", why);
        if (used) CHECK_MSG(bool(mine.comb_new) == t.comb && bool(mine.finish) == t.finish, "%s: meter %d, finish %d", t.what, mine.comb_new != nullptr, mine.finish != nullptr);
    }
    // a step older: the structs the module fills end before their last field; a step newer: every struct is longer than the module's
    const struct { const char* what; int out, info, read; } steps[] = { { "caller one older", -4, -8, 0 }, { "caller one newer", 16, 16, 16 } };
    for (const auto& s : steps) {
        const uint32_t w = 64, h = 48;
        std::vector<uint8_t> px(w * h * 3 / 2, 90), to(px.size());
        const auto image = [&](std::vector<uint8_t>& p) {
            Aged<pmeng_image> im(s.read);
            im->mem = PMENG_MEM_CPU; im->fmt = PMENG_FMT_YUV420P; im->width = w; im->height = h;
            im->data[0] = p.data(); im->data[1] = p.data() + w * h; im->data[2] = p.data() + w * h * 5 / 4;
            im->linesize[0] = w; im->linesize[1] = im->linesize[2] = w / 2;
            return im;
        };
        Aged<pmeng_device> dev(s.read); dev->mem = PMENG_MEM_CPU;
        Aged<pmeng_stream> st(s.read); st->width = w; st->height = h; st->fmt = PMENG_FMT_YUV420P; st->fps_num = 24; st->fps_den = 1;
        Aged<pmeng_output> out(s.out); char err[256] = {};
        void* e = api->open(dev.get(), st.get(), "smoother=2\nbackend=portable-cpu\ndedup=0\n", out.get(), err, sizeof(err));
        CHECK_MSG(e && out->multiplier == 2, "%s: open x%u %s", s.what, out->multiplier, err);
        CHECK_MSG(out.Kept(), "%s: the module wrote past the caller's pmeng_output", s.what);
        if (!e) continue;
        int real = 0, generated = 0; bool kept = true, right = true;
        for (int f = 0; f < 3; ++f) {
            Aged<pmeng_image> im = image(px);
            right = right && api->submit(e, im.get(), f * 41667, f ? 0u : PMENG_SUBMIT_DISCONTINUITY) == PMENG_OK;
            for (;;) {
                Aged<pmeng_out_info> oi(s.info);
                if (api->peek(e, oi.get(), 2000 * (api->pending(e) > 0)) != 1) break;
                ++(oi->generated ? generated : real); kept = kept && oi.Kept(); right = right && oi->multiplier == 2 && (s.info < 0 || oi->source == uint64_t(f));
                Aged<pmeng_image> di = image(to);
                right = right && api->write(e, di.get()) == PMENG_OK && to == px;
            }
        }
        CHECK_MSG(right && real == 3 && generated == 2, "%s: %d real and %d generated pictures, right %d %s", s.what, real, generated, right, api->last_error(e));
        CHECK_MSG(kept, "%s: the module wrote past the caller's pmeng_out_info", s.what);
        Aged<pmeng_image> im = image(px); im->structSize = 0;
        CHECK_MSG(api->submit(e, im.get(), 0, 0) == PMENG_ERROR && std::strstr(api->last_error(e), "does not state its size"), "%s: an image without its size: '%s'", s.what, api->last_error(e));
        api->close(e);
    }
    {
        pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st{}; pmeng_output out = pmSized<pmeng_output>(); char err[256] = {};
        CHECK_MSG(!api->open(&dev, &st, "", &out, err, sizeof(err)) && std::strstr(err, "pmeng_stream does not state its size"), "a stream without its size: '%s'", err);
    }
}

#include "mpv_engine_test_module.h"
#include "mpv_engine_test_nvl.h"

LOGIC_MODULE(vulkan)
{
    if (!gpuAsked && !vulkanAsked) { logic_test::Skip(lt_counts_, "Vulkan drivers hidden (PUSHMPC_TEST_GPU=1 runs the GPU cases)"); return; }
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    for (const auto& f : kFormats) TestBox(lt_counts_, api, "portable-vulkan", f.first, f.second, vulkanAsked);
    TestVulkanHostToEof(lt_counts_, api, vulkanAsked);
    TestCadences(lt_counts_, api, "portable-vulkan", vulkanAsked);
    TestTwosAtOne(lt_counts_, api, "portable-vulkan", vulkanAsked);
    TestLateFilm(lt_counts_, api, "portable-vulkan", vulkanAsked);
#ifdef PME_TEST_VULKAN_ZC
    TestVulkanZeroCopy(lt_counts_, api, vulkanAsked);
#endif
#ifdef _WIN32
    const GrainSet grain(lt_counts_);   // the same rows with grain removal on: a clean film keeps its order, its count, its dates and its bytes
    for (const auto& f : kFormats) TestBox(lt_counts_, api, "portable-vulkan", f.first, f.second, vulkanAsked);
    TestVulkanHostToEof(lt_counts_, api, vulkanAsked);
    TestGrainFilm(lt_counts_, api, vulkanAsked);
    TestGrainFilm(lt_counts_, api, vulkanAsked, {}, "portable-vulkan", "smoother=2\n", true);
    TestGrainFilm(lt_counts_, api, vulkanAsked, {}, "portable-cpu");   // a card is there: the processor's engine leaves it alone
#ifdef PME_TEST_VULKAN_ZC
    TestVulkanZeroCopy(lt_counts_, api, vulkanAsked);
#endif
#endif
}

// Colour vision assist by the Vulkan engine, its pictures in host memory (those on the card: with the other Vulkan rows)
LOGIC_MODULE(seen) { if (!gpuAsked && !vulkanAsked) logic_test::Skip(lt_counts_, "Vulkan drivers hidden (PUSHMPC_TEST_GPU=1 runs the GPU cases)"); else if (const pmeng_api* const api = Api(lt_counts_)) TestSeenHost(lt_counts_, api, "portable-vulkan", vulkanAsked ? "vulkan_allow_cpu=1\n" : ""); }

// an ordinary film in HDR, its pictures in host memory (those on the card: with the other Vulkan rows)
LOGIC_MODULE(hdr)
{
    if (!gpuAsked && !vulkanAsked) { logic_test::Skip(lt_counts_, "Vulkan drivers hidden (PUSHMPC_TEST_GPU=1 runs the GPU cases)"); return; }
    if (const pmeng_api* const api = Api(lt_counts_)) TestHdrHost(lt_counts_, api, vulkanAsked), TestHdrTime(lt_counts_, api, vulkanAsked);
}

#ifdef _WIN32
// PushFlow through pmml with its real network, where a runtime folder is named (PMML_RUNTIME: pmml's graphs, ONNX Runtime and PushFlow's models): grain removal in front
// of it on the machine's own Vulkan device. The order and the dates with a made-up engine: tests/contract/grain_stage.cpp
LOGIC_MODULE(ml)
{
    if (!gpuAsked && !vulkanAsked) { logic_test::Skip(lt_counts_, "Vulkan drivers hidden (PUSHMPC_TEST_GPU=1 runs the GPU cases)"); return; }
    const char* const rt = std::getenv("PMML_RUNTIME"); FILE* f = nullptr;
    if (!rt || fopen_s(&f, (std::string(rt) + "/graphs/addt.onnx").c_str(), "rb") || !f) { logic_test::Skip(lt_counts_, "PushFlow: no pmml runtime (PMML_RUNTIME)"); return; }
    std::fclose(f);
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    TestNumbers(lt_counts_, api, "ml"); TestStill(lt_counts_, api, "ml"); TestSeenHost(lt_counts_, api, "ml", vulkanAsked ? "vulkan_allow_cpu=1\n" : "");
    const GrainSet grain(lt_counts_);
    for (const uint32_t fmt : { PMENG_FMT_YUV420P, PMENG_FMT_P010 }) { Door d; d.fmt = fmt; TestGrainFilm(lt_counts_, api, vulkanAsked, d, "ml", "smoother=2\n"); TestGrainFilm(lt_counts_, api, vulkanAsked, d, "ml", "smoother=2\n", true); }
}
// --tool film <backend> [<option=value>...]: a drawn film with grain through the engine; one line with the number and the hash of its outputs, to hold two builds side by side
LOGIC_TOOL(film)
{
    if (argc < 1) { std::printf("engine_test --tool film <backend> [<option=value>...]\n"); return 2; }
    const pmeng_api* api = pmeng_get_api(PMENG_NOW); std::string opts = "backend=" + std::string(argv[0]) + "\n"; for (int i = 1; i < argc; ++i) opts += std::string(argv[i]) + "\n";
    constexpr int W = grain_film::kW, H = grain_film::kH, kFilm = 12, kSeek = 6; Door d; std::mt19937 rng(3); std::normal_distribution<double> noise(0, grain_film::kGrain);
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = d.fmt; st.fps_num = 24; st.fps_den = 1; pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
    void* h = api->open(&d.dev, &st, opts.c_str(), &out, err, sizeof(err)); if (!h) { std::printf("open: %s\n", err); return 1; }
    uint64_t hash = 14695981039346656037ull; int n = 0; const auto mix = [&](const void* p, size_t size) { for (size_t i = 0; i < size; ++i) hash = (hash ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull; };
    const auto take = [&] { for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1; ++n) { Pic dst(W, H, d.fmt); pmeng_image di = dst.Img(); if (api->write(h, &di) != PMENG_OK) return; for (const auto& p : dst.p) mix(p.data(), p.size()); mix(&oi.source, sizeof(oi.source)); mix(&oi.subframe, sizeof(oi.subframe)); } };
    for (int s = 0; s < kFilm; ++s) { Pic p(W, H, d.fmt); p.FillChroma(100 + s); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) p.SetY(x, y, int(grain_film::Luma(s, x, y) + noise(rng) + 0.5));
        pmeng_image im = p.Img(); if (api->submit(h, &im, int64_t(s) * 41667, s == kSeek ? PMENG_SUBMIT_DISCONTINUITY : 0u) != PMENG_OK) { std::printf("submit %d: %s\n", s, api->last_error(h)); break; } take(); }
    if (api->finish) api->finish(h);
    take(); api->close(h); std::printf("%s | %s\nfilm: %d outputs %016llx\n", out.engine, out.description, n, (unsigned long long)hash); return 0;
}
// a stored calibration pick (a made-up screen; the mode that never writes to Windows): the first open of the engine starts the pin, later ones do not
static void TestD3D11Pin(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    const auto runs = [&] { TestD3D11(lt_counts_, api); TestD3D11Auto(lt_counts_, api, false); TestD3D11Auto(lt_counts_, api, true); TestD3D11Assist(lt_counts_, api); };
    const char* log = std::getenv("PUSHMPC_ENGINE_LOG");   // set before the program starts (run-tests.py, tests/support/own_world.cpp)
    if (!log || !*log) { logic_test::Skip(lt_counts_, "the calibration pin and the titles told: PUSHMPC_ENGINE_LOG not set"); runs(); return; }
    CHECK(SeedPick(L"PushMPC", [] { pm::hdr::ScreenId s; s.maker = "AAA"; s.product = 7; s.serial = 42; return s; }(), "none.icc"));
    const auto pins = [&] { return Count(ReadFile(log), "HDR calibration pin:"); };
    const int before = pins();
    runs();
    for (int t = 0; t < 60000 && pins() == before; t += 20) Sleep(20);   // only a red run waits it out
    CHECK_MSG(pins() == before + 1, "the calibration pin started %d times in the opens of three tests", pins() - before);
    const std::string said = ReadFile(log);   // the screen host is told what plays, and each engine lets its title go
    CHECK_MSG(Count(said, "screens: a title plays:") > 0 && Count(said, "screens: a title plays:") == Count(said, "screens: the title ends:"), "titles told %d, ended %d",
              Count(said, "screens: a title plays:"), Count(said, "screens: the title ends:"));
    DropPick();
}
LOGIC_MODULE(d3d11)
{
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    TestD3D11Pin(lt_counts_, api);   // first: the opens of the two tests in it start the process's pin
    TestD3D11StaticMeta(lt_counts_, api);
    TestD3D11SdrToHdr(lt_counts_, api);
    TestD3D11Quick(lt_counts_, api);
    TestD3D11Cadences(lt_counts_, api);
    TestD3D11RouteGrowth(lt_counts_, api);   // last: the backend's route watch lives for the process
}
#endif

#ifdef _WIN32
#include "mpv_engine_test_lock.h"   // the decoder's lock beside a call that stands
#include "mpv_engine_test_told.h"   // TestUserSet, TestTold
// the player's number of the film reaches removal's verdict: three films that found it far too slow change the next film's, not the one that plays and is opened again at a seek
LOGIC_MODULE(film_name)
{
    const pmeng_api* api = Api(lt_counts_); if (!api) return;
    const GrainSet grain(lt_counts_);
    const auto on = [&](const char* file) { Door d; pmeng_stream st = pmSized<pmeng_stream>(); st.width = 720; st.height = 400; st.fmt = d.fmt; st.fps_num = 4; st.fps_den = 1; pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        void* h = api->open(&d.dev, &st, (std::string("smoother=off\nupscaler=off\nbackend=portable-cpu\nfile=") + file + "\n").c_str(), &out, err, sizeof(err)); if (h) api->close(h); std::printf("film %s: %s\n", file, h ? out.description : err);
        return std::string(out.description).find("grain removal: on") != std::string::npos; };   // 212 ms a picture: time enough on any machine; a size no other row has, since the figures stay in the store
    const bool first = on("920"), slow = pm::test::GrainFilmsHere(pmvs::portable::kGrainRows, 0, 720, 400, 300), seek = on("920"), next = on("921");
    CHECK_MSG(first && slow && seek && !next, "grain removal over a film's opens: on %d, slow films stored %d, on again at a seek %d, in the next film %d", first, slow, seek, next);
}
#endif
LOGIC_MODULE(cpu)
{
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    for (const auto& f : kFormats) TestBox(lt_counts_, api, "portable-cpu", f.first, f.second);
    TestSpacing(lt_counts_, api, 4);
    TestSpacing(lt_counts_, api, 8);
    TestCadences(lt_counts_, api, "portable-cpu");
    TestLateFilm(lt_counts_, api, "portable-cpu");
    TestStill(lt_counts_, api, 2);
    TestStill(lt_counts_, api, 4);
    TestComb(lt_counts_, api);
#ifdef _WIN32
    TestTold(lt_counts_, api); TestSeenHost(lt_counts_, api, "portable-cpu", "portable_threads=2\n");
    const GrainSet grain(lt_counts_);   // grain removal in front of it, on the processor too, alone and with an added picture
    for (const uint32_t fmt : { PMENG_FMT_YUV420P, PMENG_FMT_P010 }) { Door d; d.fmt = fmt; TestGrainFilm(lt_counts_, api, false, d, "portable-cpu", fmt == PMENG_FMT_P010 ? "smoother=2\n" : "smoother=off\n"); }
    { Door d; d.fmt = PMENG_FMT_P010; TestGrainFilm(lt_counts_, api, false, d, "portable-cpu", "smoother=2\n", true); } TestOwnPictures(lt_counts_, api);
#endif
    // Enable = 0, every memory kind: the module's one gate refuses before any backend is picked (no seed, no probe); the
    // filter then passes the video through
    struct OffRow { uint32_t mem; const char* name; };
    for (const OffRow& r : { OffRow{ PMENG_MEM_CPU, "cpu" }, OffRow{ PMENG_MEM_VULKAN, "vulkan" }, OffRow{ PMENG_MEM_CUDA, "cuda" } }) {
        const char* name = r.name;
        pmeng_device dev = pmSized<pmeng_device>(); dev.mem = r.mem;
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = 96; st.height = 54; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1;
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        void* h = api->open(&dev, &st, "enable=0\n", &out, err, sizeof(err));
        CHECK_MSG(!h && std::strstr(err, "PushMPC is off"), "Enable = 0 on %s frames: open %s, err '%s'", name, h ? out.engine : "refused", err);
        if (h) api->close(h);
        for (const bool on : { false, true }) {   // the filter that passes the video through asks again while the film plays
            h = api->open(&dev, &st, on ? "ask=enabled\n" : "ask=enabled\nenable=0\n", &out, err, sizeof(err));
            CHECK_MSG(!h && !std::strcmp(err, on ? "PushMPC is on" : "PushMPC is off"), "asked on %s frames whether PushMPC is on (%d): %s, '%s'", name, int(on), h ? "an engine opened" : "nothing opened", err);
            if (h) api->close(h);
        }
    }
#ifdef _WIN32
    TestUserSet(lt_counts_, api);
#endif
    {   // a Vulkan open without a device must fail with a reason (the filter then takes the copy fallback)
        pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_VULKAN;
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = 64; st.height = 64; st.fmt = PMENG_FMT_NV12;
        pmeng_output out = pmSized<pmeng_output>(); char err[256] = {};
        CHECK_MSG(api->open(&dev, &st, "", &out, err, sizeof(err)) == nullptr && err[0], "vulkan open should fail with a reason");
        std::printf("vulkan: %s\n", err);
    }
    {   // CUDA frames with no NVIDIA engine here (or no driver): fail with a reason -> the filter's copy fallback
        pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CUDA;
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = 64; st.height = 64; st.fmt = PMENG_FMT_NV12;
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        void* h = api->open(&dev, &st, "smoother=2\n", &out, err, sizeof(err));
        CHECK_MSG(h == nullptr && err[0], "cuda open without a context should fail with a reason");
        if (h) api->close(h);
        std::printf("cuda: %s\n", err);
    }
}
