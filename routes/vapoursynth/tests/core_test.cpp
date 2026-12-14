// The plugin's D3D11 host (corehost.cpp) and pipeline against the stub pushcore, on WARP (no GPU, no VapourSynth):
// NV12/P010 upload, submit2 with streamNow = INT64_MIN, fence wait, 4:4:4 readback and the 4:2:0 compute shader,
// pts -> output index, the warm-core reuse (flush / reload / reopen) and the missing-generated fallback.
// Fast start: the quick graph, the full graph on the worker and the handover (QuickTests).
//   core_test.exe <folder with the stub pushcore.dll>
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include "corehost.h"
#include "eof_text.h"
#include "player_file.h"
#include "vslog.h"

using namespace pmvs;

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct Img { uint32_t w, h; int bytes; std::vector<uint8_t> p[3]; int64_t pts = 0; bool gen = false; };

// a source frame: flat luma (16 + 4 s, in 8-bit terms) and neutral chroma
struct Src {
    uint32_t w, h; int bits; std::vector<uint8_t> y, u, v;
    void Fill(int64_t s)
    {
        const int bpp = bits > 8 ? 2 : 1;
        y.assign(size_t(w) * h * bpp, 0); u.assign(size_t(w / 2) * (h / 2) * bpp, 0); v = u;
        const uint32_t luma = uint32_t(16 + 4 * (s % 50)), chroma = 128;
        auto put = [&](std::vector<uint8_t>& p, uint32_t val8) {
            if (bpp == 1) std::fill(p.begin(), p.end(), uint8_t(val8));
            else { auto* q = reinterpret_cast<uint16_t*>(p.data()); for (size_t i = 0; i < p.size() / 2; ++i) q[i] = uint16_t(val8 << (bits - 8)); }
        };
        put(y, luma); put(u, chroma); put(v, chroma);
    }
};

static int Run(CoreHost& h, OutFmt fmt, uint32_t w, uint32_t hh, int bits, int transfer, uint32_t displayHdr, int k, int frames, Reuse expect, int skipExpect = -1, uint32_t curvePeak = 0)
{
    std::string err;
    PushCoreStreamInfo si = {}; si.structSize = sizeof(si); si.width = w; si.height = hh; si.format = bits > 8 ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
    si.fpsNum = 24000; si.fpsDen = 1001; si.range = 1; si.matrix = transfer == 16 ? 9 : 1; si.primaries = transfer == 16 ? 9 : 1; si.transfer = transfer; si.displayHdr = displayHdr;
    PushCoreSettings ps; memset(&ps, 0, sizeof(ps)); ps.structSize = sizeof(ps); ps.multiplier = uint32_t(k);
    if (curvePeak) { ps.extMask |= PUSHCORE_EXT_HDR_CURVE; std::snprintf(ps.hdrCurve, sizeof(ps.hdrCurve), "darkRoom"); ps.hdrCurvePeakNits = curvePeak; }   // HDRC-2d7: Veyra's HDR curve alone
    CoreKey key; key.width = w; key.height = hh; key.format = si.format; key.fpsNum = si.fpsNum; key.fpsDen = si.fpsDen; key.range = si.range; key.matrix = si.matrix;
    key.primaries = si.primaries; key.transfer = si.transfer; key.displayHdr = displayHdr; key.adapterLuid = h.DeviceLuid();
    key.settings.assign(reinterpret_cast<uint8_t*>(&ps), reinterpret_cast<uint8_t*>(&ps) + sizeof(ps));
    Reuse how; double ms;
    const uint64_t token = h.Acquire(key, si, ps, how, ms, err);
    CHECK(token != 0);
    if (!token) { std::printf("  acquire: %s\n", err.c_str()); return 0; }
    CHECK(how == expect);
    if (how != expect) std::printf("  reuse %s, expected %s\n", ReuseName(how), ReuseName(expect));
    CHECK(h.OutInfo().multiplier == uint32_t(k));
    CHECK(h.ConfigureEgress(fmt, transfer == 16, err));

    Pipeline<void*> pipe; pipe.Init(k, frames, SrcDur100ns(24000, 1001)); pipe.Reset();
    Src src{ w, hh, bits };
    h.source = [&](int64_t s, PlaneView& v) {
        src.Fill(s);
        const int bpp = bits > 8 ? 2 : 1;
        v.data[0] = src.y.data(); v.data[1] = src.u.data(); v.data[2] = src.v.data();
        v.stride[0] = ptrdiff_t(w) * bpp; v.stride[1] = v.stride[2] = ptrdiff_t(w / 2) * bpp; v.width = w; v.height = hh; v.bits = bits;
        return true;
    };
    const bool yuv = OutIs420(fmt), deep = fmt == OutFmt::Rgb30 || fmt == OutFmt::Yuv420P10;
    h.alloc = [&](uint32_t ow, uint32_t oh, OutImage& img) {
        auto* m = new Img{ ow, oh, deep ? 2 : 1 };
        for (int i = 0; i < 3; ++i) {
            const uint32_t pw = yuv && i ? ow / 2 : ow, ph = yuv && i ? oh / 2 : oh;
            m->p[i].assign(size_t(pw) * ph * m->bytes, 0xCD);
            img.data[i] = m->p[i].data(); img.stride[i] = ptrdiff_t(pw) * m->bytes;
        }
        img.handle = m; return true;
    };
    int live = 0;
    h.release = [&](void* f) { delete static_cast<Img*>(f); --live; };
    h.tag = [&](int64_t pts, bool gen, void* f) { auto* m = static_cast<Img*>(f); m->pts = pts; m->gen = gen; ++live; };

    int ok = 0, monotone = 0, realExact = 0, reals = 0, repeats = 0;
    double last = -1;
    for (int64_t n = 0; n < int64_t(frames) * k; ++n) {
        int64_t from, to; pipe.Requests(n, from, to);
        auto r = pipe.Produce(n, from, h, 5000);
        if (!r.ok) { std::printf("  frame %lld: %s\n", (long long)n, r.err.c_str()); break; }
        ++ok;
        if (r.repeated) { ++repeats; continue; }
        const Img* m = static_cast<const Img*>(r.frame);
        // the first sample of plane 0 (R for RGB, Y for YUV), in 8-bit terms
        const double v = m->bytes == 2 ? *reinterpret_cast<const uint16_t*>(m->p[0].data()) / 4.0 : m->p[0][0];
        const int64_t s = n / k;
        if (n % k == 0) {
            ++reals;
            // RGB: (16 + 4 s - 16) * 255 / 219; Y'CbCr after the 4:2:0 shader: 16 + 4 s again
            const double expectV = yuv ? 16 + 4 * (s % 50) : (4.0 * (s % 50)) * 255.0 / 219.0;
            if (std::fabs(v - expectV) <= 1.5) ++realExact; else if (reals < 4) std::printf("  real %lld: %.1f, expected %.1f\n", (long long)n, v, expectV);
        }
        if (s % 50 != 49 && v >= last - 0.01) ++monotone;
        last = v;
        if (s % 50 == 49) last = -1;
    }
    CHECK(ok == frames * k);
    CHECK(realExact == reals);
    CHECK(skipExpect < 0 ? repeats == k - 1 : repeats == skipExpect);
    CHECK(pipe.Count().offGrid == 0);
    std::printf("  %s %ux%u %d-bit transfer %d k %d: %d frames, %d real exact of %d, %d repeated, %llu generated, monotone %d, %s\n", OutFmtName(fmt), w, hh, bits, transfer, k, ok,
        realExact, reals, repeats, (unsigned long long)pipe.Count().generated, monotone, ReuseName(how));
    pipe.ClearWith([&](void* f) { delete static_cast<Img*>(f); --live; });
    CHECK(live == 0);
    h.Release(token);
    CHECK(!h.Owns(token));
    return ok;
}

// ------------------------------------------------------------------------------------------------ fast start
// The host's quick start against the stub (PUSHCORE_STUB_FAST_START=1, PUSHMPC_TEST_QUICK_ANY_GPU=1): the quick graph opens
// at once, the full graph on the host's worker after PUSHCORE_STUB_FULL_OPEN_MS; the handover, retirement and the
// late-open cleanup are read back from the host log.
static int LogCount(const char* needle)
{
    std::ifstream f(LogPath(), std::ios::binary);
    std::stringstream ss; ss << f.rdbuf();
    const std::string t = ss.str();
    int n = 0;
    for (size_t at = t.find(needle); at != std::string::npos; at = t.find(needle, at + 1)) ++n;
    return n;
}
static void WaitLog(const char* needle, int count, int ms)
{
    for (int t = 0; t < ms && LogCount(needle) < count; t += 20) Sleep(20);
}
static void WaitHeld(int ms)   // until a full graph's open waits in the stub (PUSHCORE_STUB_FULL_HOLD): before that its worker may not have begun
{
    auto held = reinterpret_cast<uint32_t (*)()>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_held"));
    CHECK(held != nullptr);
    for (int t = 0; held && !held() && t < ms; t += 20) Sleep(20);
    CHECK(held && held());
}
struct Quick {
    CoreHost& h; uint32_t w, hh; int k; int fpsNum;
    PushCoreSettings ps{}; CoreKey key; PushCoreStreamInfo si{};
    uint64_t token = 0;
    Pipeline<void*> pipe; int frames = 0;
    Src src; int live = 0;
    std::function<void(int64_t)> onSource;
    int ok = 0, reals = 0, realExact = 0, repeats = 0, genBad = 0;
    bool anyReuse = false;   // EndTests: the reuse is not what that test checks
    Quick(CoreHost& host, uint32_t w_, uint32_t h_, int k_, int fps) : h(host), w(w_), hh(h_), k(k_), fpsNum(fps), src{ w_, h_, 8 }
    {
        si.structSize = sizeof(si); si.width = w; si.height = hh; si.format = PUSHCORE_INPUT_NV12; si.fpsNum = fpsNum; si.fpsDen = 1001;
        si.range = 1; si.matrix = 1; si.primaries = 1; si.transfer = 1;
        memset(&ps, 0, sizeof(ps)); ps.structSize = sizeof(ps); ps.multiplier = uint32_t(k);
        ps.sr = 1; ps.srMethod = PUSHCORE_SR_METHOD_RTX; ps.fgBackend = PUSHCORE_FG_VFG;   // an NGX stage: quick start wanted
        key.width = w; key.height = hh; key.format = si.format; key.fpsNum = si.fpsNum; key.fpsDen = si.fpsDen; key.range = si.range; key.matrix = si.matrix;
        key.primaries = si.primaries; key.transfer = si.transfer; key.adapterLuid = h.DeviceLuid();
        key.settings.assign(reinterpret_cast<uint8_t*>(&ps), reinterpret_cast<uint8_t*>(&ps) + sizeof(ps));
    }
    bool Acquire(Reuse expect, int frameCount)
    {
        std::string err; Reuse how; double ms;
        token = h.Acquire(key, si, ps, how, ms, err);
        CHECK(token != 0);
        if (!token) { std::printf("  acquire: %s\n", err.c_str()); return false; }
        if (!anyReuse) {
            CHECK(how == expect);
            if (how != expect) std::printf("  reuse %s, expected %s\n", ReuseName(how), ReuseName(expect));
        }
        CHECK(h.OutInfo().multiplier == uint32_t(k));
        CHECK(h.ConfigureEgress(OutFmt::Rgb24, false, err));
        frames = frameCount;
        pipe.Init(k, frames, SrcDur100ns(fpsNum, 1001)); pipe.Reset();
        h.source = [this](int64_t s, PlaneView& v) {
            if (onSource) onSource(s);
            src.Fill(s);
            v.data[0] = src.y.data(); v.data[1] = src.u.data(); v.data[2] = src.v.data();
            v.stride[0] = ptrdiff_t(w); v.stride[1] = v.stride[2] = ptrdiff_t(w / 2); v.width = w; v.height = hh; v.bits = 8;
            return true;
        };
        h.alloc = [this](uint32_t ow, uint32_t oh, OutImage& img) {
            auto* m = new Img{ ow, oh, 1 };
            for (int i = 0; i < 3; ++i) { m->p[i].assign(size_t(ow) * oh, 0xCD); img.data[i] = m->p[i].data(); img.stride[i] = ptrdiff_t(ow); }
            img.handle = m; return true;
        };
        h.release = [this](void* f) { delete static_cast<Img*>(f); --live; };
        h.tag = [this](int64_t pts, bool gen, void* f) { auto* m = static_cast<Img*>(f); m->pts = pts; m->gen = gen; ++live; };
        return true;
    }
    // outputs [from, to) in order; false at the first failure
    bool Produce(int64_t from, int64_t to)
    {
        for (int64_t n = from; n < to; ++n) {
            int64_t a, b; pipe.Requests(n, a, b);
            auto r = pipe.Produce(n, a, h, 5000);
            if (!r.ok) { std::printf("  frame %lld: %s\n", (long long)n, r.err.c_str()); return false; }
            ++ok;
            if (r.repeated) { ++repeats; continue; }
            const Img* m = static_cast<const Img*>(r.frame);
            const int64_t s = n / k;
            const double here = (4.0 * (s % 50)) * 255.0 / 219.0, next = (4.0 * ((s + 1) % 50)) * 255.0 / 219.0;
            if (n % k == 0) {
                ++reals;
                if (std::fabs(m->p[0][0] - here) <= 1.5) ++realExact;
                else std::printf("  real %lld: %u, expected %.1f\n", (long long)n, m->p[0][0], here);
            } else if (s % 50 != 49 && (m->p[0][0] + 1.5 < here || m->p[0][0] - 1.5 > next)) {
                // a generated frame lies between its two real neighbours (the stub blends them)
                ++genBad;
                std::printf("  generated %lld: %u outside %.1f..%.1f\n", (long long)n, m->p[0][0], here, next);
            }
        }
        return true;
    }
    void Done()
    {
        CHECK(realExact == reals);
        CHECK(genBad == 0);
        CHECK(pipe.Count().offGrid == 0);
        pipe.ClearWith([this](void* f) { delete static_cast<Img*>(f); --live; });
        CHECK(live == 0);
        h.Release(token);
        CHECK(!h.Owns(token));
    }
};

static void QuickTests(CoreHost& h)
{
    const int k = 3;
    const int handsBase = LogCount("quick start: handover at"), gateBase = LogCount("route's gate goes from the quick graph to the full graph"), gateErrBase = LogCount("pushcore_routeHandover ->");
    // 1) continuous frames across the handover: the full graph becomes ready while source 10 is fetched
    {
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_OPEN_MS", L"300");
        const int hand0 = LogCount("quick start: handover at"), ret0 = LogCount("the quick graph retired (after its last frame)");
        Quick q(h, 160, 90, k, 24001);
        q.onSource = [](int64_t s) { if (s == 10) Sleep(500); };
        if (q.Acquire(Reuse::Reopen, 40)) {
            CHECK(q.Produce(0, 40 * k));
            CHECK(q.ok == 40 * k);
            CHECK(q.repeats == k - 1);   // only the end of the stream: no gap or repeated frame at the handover
            CHECK(LogCount("quick start: handover at") == hand0 + 1);
            CHECK(LogCount("the quick graph retired (after its last frame)") == ret0 + 1);
            std::printf("  quick start, continuous: %d frames, %d real exact of %d, %d repeated, %llu generated\n", q.ok, q.realExact, q.reals,
                q.repeats, (unsigned long long)q.pipe.Count().generated);
            q.Done();
        }
    }
    // 2) a seek during the quick phase (the pipeline flushes the quick graph), the handover, a seek right after it
    {
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_OPEN_MS", L"800");
        const int hand0 = LogCount("quick start: handover at");
        Quick q(h, 160, 90, k, 24002);
        if (q.Acquire(Reuse::Reopen, 120)) {
            CHECK(q.Produce(0, 8 * k));
            CHECK(LogCount("quick start: handover at") == hand0);   // still the quick graph
            CHECK(q.Produce(30 * k, 36 * k));                          // seek during the quick phase
            Sleep(1100);                                               // the full graph is ready now
            CHECK(q.Produce(36 * k, 44 * k));
            CHECK(LogCount("quick start: handover at") == hand0 + 1);
            CHECK(q.Produce(80 * k, 90 * k));                          // seek right after the handover
            CHECK(q.Produce(10 * k, 14 * k));                          // and back
            CHECK(q.ok == (8 + 6 + 8 + 10 + 4) * k);
            std::printf("  quick start, seeks: %d frames, %d real exact of %d, %d repeated\n", q.ok, q.realExact, q.reals, q.repeats);
            q.Done();
        }
    }
    // 3) mpv's script reload after a seek while the quick graph runs: the same stream is a flush (the quick phase goes on,
    //    the handover follows); other settings during the quick phase are a reopen, not a reload of the quick graph
    {
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_OPEN_MS", L"600");
        const int hand0 = LogCount("quick start: handover at");
        {
            Quick a(h, 160, 90, k, 24003);
            if (a.Acquire(Reuse::Reopen, 60)) { CHECK(a.Produce(0, 5 * k)); a.Done(); }
        }
        {
            Quick b(h, 160, 90, k, 24003);
            if (b.Acquire(Reuse::Flush, 60)) {
                CHECK(b.Produce(20 * k, 24 * k));
                Sleep(800);
                CHECK(b.Produce(24 * k, 30 * k));
                CHECK(LogCount("quick start: handover at") == hand0 + 1);
                b.Done();
            }
        }
        {
            Quick c(h, 160, 90, k, 24004);
            if (c.Acquire(Reuse::Reopen, 60)) { CHECK(c.Produce(0, 4 * k)); c.Done(); }
        }
        {
            Quick d(h, 160, 90, 2, 24004);   // x2: other settings, same stream, the quick graph still running
            if (d.Acquire(Reuse::Reopen, 60)) {
                Sleep(800);
                CHECK(d.Produce(0, 12 * 2));
                CHECK(LogCount("quick start: handover at") == hand0 + 2);
                d.Done();
            }
        }
    }
    // 4) end of stream right after the handover: every frame arrives and the quick graph is retired
    {
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_OPEN_MS", L"200");
        const int ret0 = LogCount("quick start: the quick graph retired");
        Quick q(h, 160, 90, k, 24005);
        q.onSource = [](int64_t s) { if (s == 6) Sleep(400); };
        if (q.Acquire(Reuse::Reopen, 9)) {
            CHECK(q.Produce(0, 9 * k));
            CHECK(q.ok == 9 * k);
            CHECK(q.repeats == k - 1);
            CHECK(LogCount("quick start: the quick graph retired") == ret0 + 1);
            q.Done();
        }
    }
    // 5) teardown while the full graph is still opening: the stream changes (reopen); the late full graph is closed by its
    //    worker and never handed over to the new stream
    {
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_OPEN_MS", nullptr);
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_HOLD", L"1");   // no full graph opens before the second stream has, however long that takes
        const int late0 = LogCount("the full graph (no longer wanted) closed"), hand0 = LogCount("quick start: handover at"), open0 = LogCount("quick start: the full graph opened in");
        {
            Quick a(h, 160, 90, k, 24006);
            if (a.Acquire(Reuse::Reopen, 30)) { CHECK(a.Produce(0, 3 * k)); WaitHeld(60000); a.Done(); }
        }
        Quick b(h, 128, 72, k, 24006);
        const bool opened = b.Acquire(Reuse::Reopen, 40);
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_HOLD", nullptr);
        if (opened) {
            WaitLog("the full graph (no longer wanted) closed", late0 + 1, 30000);
            WaitLog("quick start: the full graph opened in", open0 + 2, 30000);
            CHECK(LogCount("the full graph (no longer wanted) closed") == late0 + 1);
            CHECK(b.Produce(0, 30 * k));
            CHECK(LogCount("quick start: handover at") == hand0 + 1);   // b's own full graph only
            b.Done();
        }
    }
    // 6) round 8: the full graph does not open (PUSHCORE_STUB_FULL_FAIL): the quick graph stays and is told so
    //    (pushcore_routeHandover(quick, NULL): its route arms by its own evidence from there); every frame still arrives
    {
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_OPEN_MS", L"100");
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_FAIL", L"1");
        const int stay0 = LogCount("the quick graph stays");
        Quick q(h, 96, 54, k, 24007);
        if (q.Acquire(Reuse::Reopen, 20)) {
            Sleep(300);
            CHECK(q.Produce(0, 20 * k));
            CHECK(q.ok == 20 * k);
            CHECK(LogCount("the quick graph stays") == stay0 + 1);
            q.Done();
        }
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_FAIL", nullptr);
    }
    SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_OPEN_MS", nullptr);
    // round 8: the host's calls as the core saw them. A core with PUSHCORE_FEATURE_QUICK_GRAPH (PUSHCORE_STUB_QUICK_GRAPH=1,
    // main's default): every quick graph opened with PUSHCORE_FLAG_QUICK_GRAPH, one gate handover per handover, before the
    // full graph's first frame, one "stays" for test 6, nothing refused. An older core (PUSHCORE_STUB_QUICK_GRAPH=0): no
    // flag and no call, the handovers as before.
    using QuickFn = void (*)(uint32_t*);
    auto qfn = reinterpret_cast<QuickFn>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_quick"));
    CHECK(qfn != nullptr);
    if (qfn) {
        uint32_t c[4] = {};
        qfn(c);
        const int hands = LogCount("quick start: handover at") - handsBase;
        const int gates = LogCount("route's gate goes from the quick graph to the full graph") - gateBase, gateErrs = LogCount("pushcore_routeHandover ->") - gateErrBase;
        const bool newCore = (h.Features() & PUSHCORE_FEATURE_QUICK_GRAPH) != 0;
        CHECK(hands >= 6);
        if (newCore) {
            CHECK(c[0] >= 7 && int(c[1]) == hands && c[2] == 1 && c[3] == 0);
            CHECK(gates == hands && gateErrs == 0);
        } else {
            CHECK(c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 0);
            CHECK(gates == 0 && gateErrs == 0);
        }
        std::printf("  quick start, the route's handover (%s core): %u flagged quick graphs, %u carried of %d handovers, %u stayed, %u refused\n",
            newCore ? "a round 8" : "an older", c[0], c[1], hands, c[2], c[3]);
    }
}

// Round 8b: the route's gate across a reopen of the same file (one core alive at a time) and a new file's reset. Test 3's
// quick graph reopened with other settings (same stream, no file number) handed its gate on; here: the same file number
// again (mpv's script reload after a seek: flush) keeps the gate, a new number resets it, a reopen for other settings in
// the same file hands it on. An older core: none of these calls.
static void FileTests(CoreHost& h)
{
    using RouteFn = void (*)(uint32_t*);
    auto rfn = reinterpret_cast<RouteFn>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_route"));
    CHECK(rfn != nullptr);
    if (!rfn) return;
    const bool newCore = (h.Features() & PUSHCORE_FEATURE_ROUTE_STATE) != 0;
    uint32_t c0[4] = {}; rfn(c0);
    const int k = 3;
    SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_HOLD", L"1");   // the quick graph stays the core for these opens, however long they take
    const int reset0 = LogCount("a new file: the route's gate starts from zero"), adopt0 = LogCount("handed to the reopened core");
    auto one = [&](int64_t file, int kk, Reuse expect) {
        h.SetFile(file);
        Quick q(h, 112, 64, kk, 24009);
        if (q.Acquire(expect, 6)) { CHECK(q.Produce(0, 3 * kk)); q.Done(); }
    };
    one(100, k, Reuse::Reopen);   // file 100 opens (another stream than the tests before)
    uint32_t c1[4] = {}; rfn(c1);
    one(100, k, Reuse::Flush);    // file 100 again: a seek's script reload
    uint32_t c2[4] = {}; rfn(c2);
    one(101, k, Reuse::Flush);    // file 101: a new file on the warm core
    uint32_t c3[4] = {}; rfn(c3);
    one(101, 2, Reuse::Reopen);   // file 101, other settings while the quick graph runs: reopened, the gate handed on
    uint32_t c4[4] = {}; rfn(c4);
    one(102, 2, Reuse::Flush);    // file 102: a new file again
    uint32_t c5[4] = {}; rfn(c5);
    // no file number (an older script, another player: no file argument and no side file): as before nothing is reset; a
    // reopen of the same stream still hands the gate on, nothing is refused
    one(-1, 2, Reuse::Flush);
    one(-1, 2, Reuse::Flush);
    one(-1, k, Reuse::Reopen);
    uint32_t c6[4] = {}; rfn(c6);
    h.SetFile(-1);
    SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_HOLD", nullptr);
    const int resets = LogCount("a new file: the route's gate starts from zero") - reset0, adopts = LogCount("handed to the reopened core") - adopt0;
    if (newCore) {
        CHECK(c2[2] == c1[2]);                       // the seek: no reset
        CHECK(c3[2] == c2[2] + 1);                   // the new file: one reset
        CHECK(c4[1] == c3[1] + 1 && c4[0] == c3[0] + 1 && c4[2] == c3[2]);   // the reopen in the same file: state out, adopted, no reset
        CHECK(c5[2] == c4[2] + 1 && c5[1] == c4[1]);
        CHECK(c6[2] == c5[2] && c6[1] == c5[1] + 1 && c6[3] == 0);   // no number: no reset, the reopen handed on, nothing refused
        CHECK(c0[1] >= 1);                           // test 3's quick graph reopen (same stream, no file number) handed its gate on
        CHECK(c6[3] == 0 && resets == 2 && adopts == 2);   // the host's own lines for this test's two resets and two hand-ons
    } else {
        CHECK(c5[0] == 0 && c5[1] == 0 && c5[2] == 0 && c5[3] == 0 && resets == 0 && adopts == 0);
    }
    std::printf("  the route's gate per file (%s core): %u states out, %u adopted, %u new-file resets, %u refused%s\n",
        newCore ? "a round 8" : "an older", c6[0], c6[1], c6[2], c6[3], newCore ? " (seek kept, new file reset, same-file reopen handed on; no number: no reset)" : " (no calls, as before)");
}

// Round 8b's script half: the player's file number in the side file the mpv scripts write (player_file.h), which
// pushmpc.Enhance reads when no file argument is given: <TMP>\pushmpc-file-<pid>.txt, a plain number or nothing.
static void PlayerFileTests()
{
    CHECK(ParsePlayerFile("0\n") == 0 && ParsePlayerFile("17") == 17 && ParsePlayerFile("42 \r\n") == 42);
    CHECK(ParsePlayerFile("") == -1 && ParsePlayerFile("\n") == -1 && ParsePlayerFile("-3") == -1 && ParsePlayerFile("4x") == -1
          && ParsePlayerFile("x4") == -1 && ParsePlayerFile("1 2") == -1 && ParsePlayerFile("1234567890123456") == -1 && ParsePlayerFile(nullptr) == -1);
    char was[1024] = {}; size_t wasLen = 0;
    const bool hadTmp = getenv_s(&wasLen, was, sizeof(was), "TMP") == 0 && wasLen > 1;
    char tmp[MAX_PATH] = {}; GetTempPathA(MAX_PATH, tmp);
    const std::string dir = std::string(tmp) + "pushmpc-core-test-" + std::to_string(GetCurrentProcessId());
    CreateDirectoryA(dir.c_str(), nullptr);
    _putenv_s("TMP", dir.c_str());
    const std::string p = PlayerFilePath();
    CHECK(p == dir + "\\pushmpc-file-" + std::to_string(GetCurrentProcessId()) + ".txt");
    auto put = [&](const char* v) { std::ofstream(p, std::ios::binary) << v; };
    std::remove(p.c_str());
    CHECK(PlayerFileNumber() == -1);   // no side file: not given
    put("3\n");
    CHECK(PlayerFileNumber() == 3);
    put("garbage");
    CHECK(PlayerFileNumber() == -1);
    std::remove(p.c_str());
    RemoveDirectoryA(dir.c_str());
    _putenv_s("TMP", hadTmp ? was : "");
    std::printf("  the player's side file: a number, else not given (%s)\n", "pushmpc-file-<pid>.txt");
}

// Round 9: the end guard's decision (eof_text.h) in the order of the VS seek-lua failure (run 20261130-042744): after a
// seek the script instance reopened the core and took 7 source frames; the script's content re-decide then removed and
// re-added the filter (mpv: "returning error on reset/uninit") while a request for source frame 7 was in flight. That
// failure is no end: no SetEnd, so no "the stream ends after source frame 6 (35 outputs)" for an instance mpv closed after
// 2 outputs. The re-added instance plays on to mpv's real end ("EOF or filter EOF/reinit" for source frame 19): K x 19
// outputs.
static void EndTests(CoreHost& h)
{
    CHECK(IsSourceEnd("EOF or filter EOF/reinit"));
    CHECK(!IsSourceEnd("EOF or filter reset/uninit"));
    CHECK(!IsSourceEnd("a decoder error"));
    CHECK(!IsSourceEnd("") && !IsSourceEnd(nullptr));
    CHECK(GuardOnFailure(true, 19, "EOF or filter EOF/reinit") == GuardFail::EndFrame);
    CHECK(GuardOnFailure(true, 7, "EOF or filter reset/uninit") == GuardFail::PassError);
    CHECK(GuardOnFailure(false, 19, "EOF or filter EOF/reinit") == GuardFail::PassError);   // the measuring guard alone
    CHECK(GuardOnFailure(true, 0, "EOF or filter EOF/reinit") == GuardFail::PassError);    // nothing decoded at all
    const int k = 5, unknown = 134217727;   // mpv's INT_MAX / 16 (eof_guard.h kUnknownLengthFrames)
    // the guard's answer for source frame s failing with text: its end frame makes the backend set its end (ScanEnd, SetEnd)
    auto fail = [](Quick& q, int64_t s, const char* text) { if (GuardOnFailure(true, int(s), text) == GuardFail::EndFrame) q.pipe.SetEnd(s); };
    auto single = [](Quick& q) {   // one graph (no NGX stage)
        memset(&q.ps, 0, sizeof(q.ps)); q.ps.structSize = sizeof(q.ps); q.ps.multiplier = uint32_t(q.k);
        q.key.settings.assign(reinterpret_cast<uint8_t*>(&q.ps), reinterpret_cast<uint8_t*>(&q.ps) + sizeof(q.ps));
        q.anyReuse = true;
    };
    {
        Quick a(h, 96, 64, k, 24000); single(a);
        if (a.Acquire(Reuse::Open, unknown)) {
            CHECK(a.Produce(0, 2));                     // mpv took 2 outputs
            fail(a, 7, "EOF or filter reset/uninit");   // then tore the filter down with source frame 7 requested
            CHECK(a.pipe.SrcFrames() == unknown);       // no end claimed
            a.Done();
        }
    }
    {
        Quick b(h, 96, 64, k, 24000); single(b);
        if (b.Acquire(Reuse::Flush, unknown)) {
            CHECK(b.Produce(0, 18 * k));
            fail(b, 19, "EOF or filter EOF/reinit");    // mpv's end after source frame 18
            CHECK(b.pipe.SrcFrames() == 19);
            CHECK(b.Produce(18 * k, 19 * k));           // the last frame's outputs: K x 19 in all
            CHECK(b.ok == 19 * k);
            b.Done();
        }
    }
    std::printf("  end guard: mpv's teardown (reset/uninit) is no end, its EOF/reinit is (%d x 19 outputs)\n", k);
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: core_test <stub pushcore folder>\n"); return 2; }
    // the stub reports fast start (the host reads it once, at Load); the tests before QuickTests ask for no NGX stage, so
    // they keep the single-graph path. PUSHMPC_TEST_QUICK_ANY_GPU: quick start on WARP and after a full graph opened.
    SetEnvironmentVariableW(L"PUSHCORE_STUB_FAST_START", L"1");
    SetEnvironmentVariableW(L"PUSHMPC_TEST_QUICK_ANY_GPU", L"1");
    // round 8: the stub reports PUSHCORE_FEATURE_QUICK_GRAPH unless the caller set PUSHCORE_STUB_QUICK_GRAPH (=0: an older core)
    { wchar_t qg[8] = {}; if (!GetEnvironmentVariableW(L"PUSHCORE_STUB_QUICK_GRAPH", qg, 8)) SetEnvironmentVariableW(L"PUSHCORE_STUB_QUICK_GRAPH", L"1"); }
    CoreHost& h = CoreHost::Get();
    std::string err;
    HostPaths p; p.coreDir = Widen(argv[1]); p.runtimeDir = p.coreDir;
    CHECK(h.Load(p, err));
    if (!h.Loaded()) { std::printf("load: %s\n", err.c_str()); return 1; }
    CHECK(h.EnsureDevice(0, AdapterPick::Warp, err));
    PushCoreCaps caps; CHECK(h.Caps(caps) && caps.family == PUSHCORE_FAMILY_RTX50);
    auto opens = reinterpret_cast<uint32_t (*)(void)>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_opens"));
    CHECK(opens != nullptr);

    // SDR 1080p-class (small), x4, 4:4:4: cold open
    Run(h, OutFmt::Rgb24, 320, 180, 8, 1, 0, 4, 30, Reuse::Open);
    // the same stream again (mpv's reload after a seek): flush, no open
    Run(h, OutFmt::Rgb24, 320, 180, 8, 1, 0, 4, 30, Reuse::Flush);
    CHECK(opens && opens() == 1);
    // other settings, same stream: setSettings + reload
    Run(h, OutFmt::Rgb24, 320, 180, 8, 1, 0, 2, 20, Reuse::Reload);
    CHECK(opens && opens() == 1);
    // 4:2:0 on the GPU (the compute shader), 8-bit
    Run(h, OutFmt::Yuv420P8, 320, 180, 8, 1, 0, 2, 20, Reuse::Flush);
    // HDRC-2d7: a change of Veyra's HDR curve alone (the live-only class, pm::GraphPart equal): flush + setSettings, no reload, no open
    Run(h, OutFmt::Yuv420P8, 320, 180, 8, 1, 0, 2, 20, Reuse::Live, -1, 600);
    // HDR: P010 PQ source on an HDR display -> R10G10B10A2 -> RGB30, then 4:2:0 10-bit: another stream, reopen
    Run(h, OutFmt::Rgb30, 256, 144, 10, 16, 1, 3, 20, Reuse::Reopen);
    Run(h, OutFmt::Yuv420P10, 256, 144, 10, 16, 1, 3, 20, Reuse::Flush);
    CHECK(opens && opens() == 2);
    // skipped generated frames (every 4th pair): repeats of the nearest real frame
    SetEnvironmentVariableW(L"PUSHCORE_STUB_SKIP_EVERY", L"4");
    Run(h, OutFmt::Rgb24, 160, 90, 8, 1, 0, 3, 21, Reuse::Reopen, 5 * 2 + 2);
    SetEnvironmentVariableW(L"PUSHCORE_STUB_SKIP_EVERY", nullptr);
    CHECK(LogCount("quick start: not used (no NGX stage") >= 1);   // the tests above: the single-graph path
    QuickTests(h);
    FileTests(h);
    PlayerFileTests();
    EndTests(h);
    std::printf("core_test: %d passed, %d failed (log %s)\n", g_pass, g_fail, Narrow(LogPath()).c_str());
    return g_fail ? 1 : 0;
}
