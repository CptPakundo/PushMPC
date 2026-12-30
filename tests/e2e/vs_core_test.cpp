// The plugin's D3D11 host (corehost.cpp) and pipeline against the stub pushcore, on WARP (no GPU, no VapourSynth):
// NV12/P010 upload, submit2 with streamNow = INT64_MIN, fence wait, 4:4:4 readback and the 4:2:0 compute shader,
// pts -> output index, the warm-core reuse (flush / reload / reopen) and the missing-generated fallback.
// Fast start: the quick graph, the full graph on the worker and the handover (QuickTests).
//   core_test.exe --core <folder with the stub pushcore.dll>
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include "corehost.h"
#include "eof_text.h"
#include "player_file.h"
#include "vslog.h"
#include "../pin_seed.h"
#include "../../platform/store/film_cost_seed.h"
#include "../support/live_seen.h"
#include "../../platform/core/open_gate.h"
#include "../contract/logic_test.h"   // the one runner: the module, CHECK, the verdict line

using namespace pmvs;
using logic_test::Counts;
using pm::test::OpenGate;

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

static int Run(Counts& lt_counts_, CoreHost& h, OutFmt fmt, uint32_t w, uint32_t hh, int bits, int transfer, uint32_t displayHdr, int k, int frames, Reuse expect, int skipExpect = -1, uint32_t curvePeak = 0)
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
    { const std::string seen = LiveSeen(), want = std::format("24 \u2192 {:.0f} fps", 24000.0 / 1001 * k); CHECK_MSG(seen.find(want) != seen.npos, "live: the app sees '%s', not %s", seen.c_str(), want.c_str()); }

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
    CHECK_MSG(LiveSeen().empty(), "live: still shown after the end: %s", LiveSeen().c_str());
    return ok;
}

// ------------------------------------------------------------------------------------------------ fast start
// The host's quick start against the stub (PUSHMPC_TEST_QUICK_ANY_GPU=1): the quick graph opens
// at once, the full graph on the host's worker, held by PUSHCORE_STUB_FULL_HOLD until the test lets it open; the handover,
// retirement and the late-open cleanup are read back from the host log.
// the stub is one step older than this host: without the calls of step 2 (else one step newer)
static bool OlderCore() { wchar_t v[4] = {}; return GetEnvironmentVariableW(L"PUSHCORE_STUB_OLDER", v, 4) && v[0] == L'1'; }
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
struct Quick {
    Counts& lt_counts_; CoreHost& h; uint32_t w, hh; int k; int fpsNum;
    PushCoreSettings ps{}; CoreKey key; PushCoreStreamInfo si{};
    uint64_t token = 0;
    Pipeline<void*> pipe; int frames = 0;
    Src src; int live = 0;
    int ok = 0, reals = 0, realExact = 0, repeats = 0, genBad = 0;
    bool anyReuse = false;   // EndTests: the reuse is not what that test checks
    Quick(Counts& c, CoreHost& host, uint32_t w_, uint32_t h_, int k_, int fps) : lt_counts_(c), h(host), w(w_), hh(h_), k(k_), fpsNum(fps), src{ w_, h_, 8 }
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
    // one source after another from `from` until the host's log holds `line` `count` times (the host acts on a submit): the
    // order of events, no clock; the next source
    int64_t Until(const char* line, int count, int64_t from)
    {
        for (const uint64_t t0 = GetTickCount64(); LogCount(line) < count && GetTickCount64() - t0 < 60000; Sleep(5)) if (!Produce(from * k, (from + 1) * k)) break; else ++from;
        CHECK(LogCount(line) == count);
        return from;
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

static const char* const kHand = "quick start: handover at";
static void QuickTests(Counts& lt_counts_, CoreHost& h)
{
    const int k = 3, kOpenEnd = 1 << 20;   // a stream whose end a test sets (SetEnd) or never reaches
    const char *kOpened = "quick start: the full graph opened in", *kRetired = "quick start: the quick graph retired";
    const char* kDropped = "the full graph (no";   // "(no longer wanted)" or "(not taken over)": a full graph closed and never shown
    const auto hold = OpenGate::Hold;   // the order of events is set here, never by a clock
    const int handsBase = LogCount(kHand), gateBase = LogCount("route's gate goes from the quick graph to the full graph"), gateErrBase = LogCount("pushcore_routeHandover ->");
    using CountsFn = void (*)(uint32_t*);   // the host's calls as the core saw them
    auto rfn = reinterpret_cast<CountsFn>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_route"));
    auto qfn = reinterpret_cast<CountsFn>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_quick"));
    CHECK(rfn && qfn);
    if (!rfn || !qfn) return;
    const bool newCore = !OlderCore(), gateCore = newCore;
    // 1) continuous frames across the handover: the full graph opens after source 9
    {
        hold(true);
        const int hand0 = LogCount(kHand), ret0 = LogCount("the quick graph retired (after its last frame)");
        Quick q(lt_counts_, h, 160, 90, k, 24001);
        if (q.Acquire(Reuse::Reopen, kOpenEnd)) {
            CHECK(q.Produce(0, 10 * k));
            CHECK(LogCount(kHand) == hand0);   // still the quick graph
            CHECK_MSG(LiveSeen().empty(), "live: the quick graph is told: %s", LiveSeen().c_str());
            hold(false);
            const int64_t s = q.Until(kHand, hand0 + 1, 10), end = s + 10;
            q.pipe.SetEnd(end);
            CHECK(q.Produce(s * k, end * k));
            CHECK(q.ok == end * k);
            CHECK(q.repeats == k - 1);   // only the end of the stream: no gap or repeated frame at the handover
            CHECK(LogCount(kHand) == hand0 + 1);
            { const std::string seen = LiveSeen(); CHECK_MSG(seen.find("24 \u2192 72 fps") != seen.npos, "live: after the quick start the app sees '%s'", seen.c_str()); }
            CHECK(LogCount("the quick graph retired (after its last frame)") == ret0 + 1);
            std::printf("  quick start, continuous: %d frames, %d real exact of %d, %d repeated, %llu generated\n", q.ok, q.realExact, q.reals,
                q.repeats, (unsigned long long)q.pipe.Count().generated);
            q.Done();
        }
    }
    // 2) a seek during the quick phase (the pipeline flushes the quick graph), the handover, a seek right after it
    {
        hold(true);
        const int hand0 = LogCount(kHand);
        Quick q(lt_counts_, h, 160, 90, k, 24002);
        if (q.Acquire(Reuse::Reopen, kOpenEnd)) {
            CHECK(q.Produce(0, 8 * k));
            CHECK(q.Produce(30 * k, 36 * k));                          // seek during the quick phase
            CHECK(LogCount(kHand) == hand0);                           // still the quick graph
            hold(false);
            const int64_t s = q.Until(kHand, hand0 + 1, 36);
            CHECK(q.Produce((s + 40) * k, (s + 50) * k));              // seek right after the handover
            CHECK(q.Produce(10 * k, 14 * k));                          // and back
            CHECK(q.ok == (8 + 6 + (s - 36) + 10 + 4) * k);
            std::printf("  quick start, seeks: %d frames, %d real exact of %d, %d repeated\n", q.ok, q.realExact, q.reals, q.repeats);
            q.Done();
        }
    }
    // 3) mpv's script reload after a seek while the quick graph runs: the same stream is a flush (the quick phase goes on,
    //    the handover follows)
    {
        hold(true);
        const int hand0 = LogCount(kHand);
        {
            Quick a(lt_counts_, h, 160, 90, k, 24003);
            if (a.Acquire(Reuse::Reopen, kOpenEnd)) { CHECK(a.Produce(0, 5 * k)); a.Done(); }
        }
        Quick b(lt_counts_, h, 160, 90, k, 24003);
        const bool flushed = b.Acquire(Reuse::Flush, kOpenEnd);
        if (flushed) CHECK(b.Produce(20 * k, 24 * k));
        hold(false);
        if (flushed) { const int64_t s = b.Until(kHand, hand0 + 1, 24); CHECK(b.Produce(s * k, (s + 4) * k)); b.Done(); }
    }
    //    other settings of the same stream (x2 for x3), in every order the full graph can come: while the quick graph is the
    //    core it is reopened and its route gate handed on (round 8b); a full graph that has taken over inside the first
    //    instance has the gate from that handover and reloads
    struct Order { const char* what; bool opens, taken; Reuse reuse; int dropped; };
    int fps = 24010;
    for (const Order& o : { Order{ "still opening", false, false, Reuse::Reopen, 1 }, Order{ "open, not taken over", true, false, Reuse::Reopen, 1 },
                            Order{ "taken over", true, true, Reuse::Reload, 0 } }) {
        const int hand0 = LogCount(kHand), open0 = LogCount(kOpened), drop0 = LogCount(kDropped), bad0 = lt_counts_.failed;
        uint32_t r0[4] = {}, r1[4] = {}; rfn(r0);
        hold(true);
        Quick c(lt_counts_, h, 160, 90, k, ++fps), d(lt_counts_, h, 160, 90, 2, fps);
        if (c.Acquire(Reuse::Reopen, kOpenEnd)) {
            CHECK(c.Produce(0, 4 * k));
            CHECK(OpenGate::AwaitHeld());
            if (o.opens) hold(false);
            if (o.taken) c.Until(kHand, hand0 + 1, 4); else if (o.opens) WaitLog(kOpened, open0 + 1, 60000);
            c.Done();
        }
        const bool got = d.Acquire(o.reuse, kOpenEnd);
        hold(false);
        rfn(r1);
        if (got) {
            const int64_t s = d.Until(kHand, hand0 + 1, 0);   // one handover in every order: d's, or c's before it
            CHECK(d.Produce(s * 2, (s + 12) * 2));
            CHECK(d.repeats == 0);
            d.Done();
        }
        const uint32_t handed = gateCore && !o.taken;
        CHECK(r1[0] - r0[0] == handed && r1[1] - r0[1] == handed);   // state out, adopted
        WaitLog(kDropped, drop0 + o.dropped, 60000);
        CHECK(LogCount(kDropped) == drop0 + o.dropped);
        std::printf("  other settings, the full graph %s: %s, gate %s%s\n", o.what, ReuseName(o.reuse), o.taken ? "in the full graph" : "handed on", lt_counts_.failed == bad0 ? "" : " (RED)");
    }
    // 4) end of stream right after the handover: every frame arrives and the quick graph is retired
    {
        hold(true);
        const int hand0 = LogCount(kHand), ret0 = LogCount(kRetired);
        Quick q(lt_counts_, h, 160, 90, k, 24005);
        if (q.Acquire(Reuse::Reopen, kOpenEnd)) {
            CHECK(q.Produce(0, 6 * k));
            hold(false);
            const int64_t s = q.Until(kHand, hand0 + 1, 6), end = s + 2;
            q.pipe.SetEnd(end);
            CHECK(q.Produce(s * k, end * k));
            CHECK(q.ok == end * k);
            CHECK(q.repeats == k - 1);
            CHECK(LogCount(kRetired) == ret0 + 1);
            q.Done();
        }
    }
    // 5) teardown while the full graph is still opening: the stream changes (reopen); the late full graph is closed by its
    //    worker and never handed over to the new stream
    {
        hold(true);   // no full graph opens before the second stream has, however long that takes
        const int late0 = LogCount("the full graph (no longer wanted) closed"), hand0 = LogCount(kHand);
        {
            Quick a(lt_counts_, h, 160, 90, k, 24006);
            if (a.Acquire(Reuse::Reopen, kOpenEnd)) { CHECK(a.Produce(0, 3 * k)); CHECK(OpenGate::AwaitHeld()); a.Done(); }
        }
        Quick b(lt_counts_, h, 128, 72, k, 24006);
        const bool opened = b.Acquire(Reuse::Reopen, kOpenEnd);
        hold(false);
        if (opened) {
            WaitLog("the full graph (no longer wanted) closed", late0 + 1, 60000);
            CHECK(LogCount("the full graph (no longer wanted) closed") == late0 + 1);
            const int64_t s = b.Until(kHand, hand0 + 1, 0);
            CHECK(b.Produce(s * k, (s + 10) * k));
            CHECK(LogCount(kHand) == hand0 + 1);   // b's own full graph only
            b.Done();
        }
    }
    // 6) round 8: the full graph does not open (PUSHCORE_STUB_FULL_FAIL): the quick graph stays and is told so
    //    (pushcore_routeHandover(quick, NULL): its route arms by its own evidence from there); every frame still arrives
    {
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_FAIL", L"1");
        const int stay0 = LogCount("the quick graph stays");
        Quick q(lt_counts_, h, 96, 54, k, 24007);
        if (q.Acquire(Reuse::Reopen, kOpenEnd)) {
            const int64_t s = q.Until("the quick graph stays", stay0 + 1, 0);
            CHECK(q.Produce(s * k, (s + 10) * k));
            CHECK(q.ok == (s + 10) * k);
            q.Done();
        }
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_FAIL", nullptr);
    }
    // round 8: a core with the route's handover: every quick graph
    // opened with PUSHCORE_FLAG_QUICK_GRAPH, one gate handover per handover, before the full graph's first frame, one
    // "stays" for test 6, nothing refused. An older core (PUSHCORE_STUB_OLDER=1): no flag and no call, the handovers as before.
    uint32_t c[4] = {};
    qfn(c);
    const int hands = LogCount(kHand) - handsBase;
    const int gates = LogCount("route's gate goes from the quick graph to the full graph") - gateBase, gateErrs = LogCount("pushcore_routeHandover ->") - gateErrBase;
    CHECK(hands == 8);
    if (newCore) {
        CHECK(c[0] == 12 && int(c[1]) == hands && c[2] == 1 && c[3] == 0);
        CHECK(gates == hands && gateErrs == 0);
    } else {
        CHECK(c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 0);
        CHECK(gates == 0 && gateErrs == 0);
    }
    std::printf("  quick start, the route's handover (%s core): %u flagged quick graphs, %u carried of %d handovers, %u stayed, %u refused\n",
        newCore ? "a newer" : "an older", c[0], c[1], hands, c[2], c[3]);
}

// Round 8b: the route's gate across a reopen of the same file (one core alive at a time) and a new file's reset. QuickTests 3
// covers a stream without a file number; here: the same file number
// again (mpv's script reload after a seek: flush) keeps the gate, a new number resets it, a reopen for other settings in
// the same file hands it on. An older core: none of these calls.
static void FileTests(Counts& lt_counts_, CoreHost& h)
{
    using RouteFn = void (*)(uint32_t*);
    auto rfn = reinterpret_cast<RouteFn>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_route"));
    CHECK(rfn != nullptr);
    if (!rfn) return;
    const bool newCore = !OlderCore();
    const int k = 3;
    OpenGate::Hold(true);   // the quick graph stays the core for these opens, however long they take
    const int reset0 = LogCount("a new file: the route's gate starts from zero"), adopt0 = LogCount("handed to the reopened core");
    auto one = [&](int64_t file, int kk, Reuse expect) {
        h.SetFile(file);
        Quick q(lt_counts_, h, 112, 64, kk, 24009);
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
    OpenGate::Hold(false);
    const int resets = LogCount("a new file: the route's gate starts from zero") - reset0, adopts = LogCount("handed to the reopened core") - adopt0;
    if (newCore) {
        CHECK(c2[2] == c1[2]);                       // the seek: no reset
        CHECK(c3[2] == c2[2] + 1);                   // the new file: one reset
        CHECK(c4[1] == c3[1] + 1 && c4[0] == c3[0] + 1 && c4[2] == c3[2]);   // the reopen in the same file: state out, adopted, no reset
        CHECK(c5[2] == c4[2] + 1 && c5[1] == c4[1]);
        CHECK(c6[2] == c5[2] && c6[1] == c5[1] + 1 && c6[3] == 0);   // no number: no reset, the reopen handed on, nothing refused
        CHECK(c6[3] == 0 && resets == 2 && adopts == 2);   // the host's own lines for this test's two resets and two hand-ons
    } else {
        CHECK(c5[0] == 0 && c5[1] == 0 && c5[2] == 0 && c5[3] == 0 && resets == 0 && adopts == 0);
    }
    std::printf("  the route's gate per file (%s core): %u states out, %u adopted, %u new-file resets, %u refused%s\n",
        newCore ? "a newer" : "an older", c6[0], c6[1], c6[2], c6[3], newCore ? " (seek kept, new file reset, same-file reopen handed on; no number: no reset)" : " (no calls, as before)");
}

// Round 8b's script half: the player's file number in the side file the mpv scripts write (player_file.h), which
// pushmpc.Enhance reads when no file argument is given: <TMP>\pushmpc-file-<pid>.txt, a plain number or nothing.
static void PlayerFileTests(Counts& lt_counts_)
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

// an upscaler that stops while the file plays (PUSHCORE_STUB_SR_LOST): the host says one replacement and takes the method out of what Auto may pick; a later look says nothing more
static void LostTests(Counts& lt_counts_, CoreHost& h)
{
    const char* const line = "the next choice takes its place"; const int said = LogCount(line), hand0 = LogCount(kHand);
    pm::Gpu g;                                                    // offers every method
    Quick q(lt_counts_, h, 320, 180, 2, 23000); q.anyReuse = true;   // a rate of its own: no other test's warm graph
    if (q.Acquire(Reuse::Open, 1 << 20)) {
        int64_t s = q.Until(kHand, hand0 + 1, 0);                  // the full graph runs: the host looks away while the quick start's does
        const auto look = [&] { CHECK(q.Produce(s * 2, (s + 4) * 2)); s += 4; Sleep(1100); return h.EachSecond(g, {}, {}, {}, {}); };   // the state is read once a second
        CHECK(!look() && g.has(pm::kCapRtxVsr));
        SetEnvironmentVariableW(L"PUSHCORE_STUB_SR_LOST", L"0");   // PUSHCORE_SR_METHOD_RTX
        CHECK(look() && LogCount(line) == said + 1 && !g.has(pm::kCapRtxVsr));
        CHECK(!look() && LogCount(line) == said + 1);
        SetEnvironmentVariableW(L"PUSHCORE_STUB_SR_LOST", nullptr); q.Done();
    }
}

// what a film's pictures cost goes into the one store when its instance ends, and the next film's plan counts with it; a seek is no other film
static void CostTests(Counts& lt_counts_, CoreHost& h)
{
    const FilmCost cost; const int hand0 = LogCount(kHand); const char* const kTaught = "frame generation times ran at another count"; constexpr uint64_t kMostMs = 90000;   // said when a film's times first became its costs
    pm::Gpu g; g.name = L"a made-up card"; const pm::Costs first = h.CostsOf(g); CHECK(!first.learnedBase);
    pm::Source film{ 320, 180, 25000 / 1001.0 }; pm::Display d; d.fullscreen = true; pm::Choice c; c.multiplier = 2; c.sr = true;
    for (int seek = 0; seek < 2; ++seek) {
        Quick q(lt_counts_, h, 320, 180, 2, 25000); q.anyReuse = true;
        if (!q.Acquire(Reuse::Open, 1 << 20)) return;
        h.Film(h.CostsOf(g), g, "7");
        int64_t s = seek ? 0 : q.Until(kHand, hand0 + 1, 0);
        const int taught = LogCount(kTaught);   // not a number of seconds: the look at the card's other programs takes its time on a full PC
        for (const uint64_t t0 = GetTickCount64(); LogCount(kTaught) == taught && GetTickCount64() - t0 < kMostMs; Sleep(10), ++s) { CHECK(q.Produce(s * 2, (s + 1) * 2)); h.EachSecond(g, film, d, c, "visuals"); }
        q.Done();
        CHECK(FilmCost::Stored() && h.CostsOf(g).learnedBase);
    }
    pm::cost_file::Load().each([&](const pm::measure::CostKey&, const pm::measure::Known& x) { CHECK(x.ran.size() == 1); });
    FilmCost::Forget();
}

// A change that needs a new graph while the file plays, and a graph whose open the test holds (the calls pushmpc_vs.cpp makes for a lost upscaler:
// ChangeTo): no call waits for it, every output comes. A graph of another count stays out: the running one plays on
static void ChangeTests(Counts& lt_counts_, CoreHost& h)
{
    constexpr int k = 2, kPictures = 20;
    const int hand0 = LogCount(kHand);
    Quick q(lt_counts_, h, 160, 90, k, 22000); q.anyReuse = true;   // a rate of its own: no other test's warm graph
    if (!q.Acquire(Reuse::Open, 1 << 20)) return;
    int64_t s = q.Until(kHand, hand0 + 1, 0);
    OpenGate gate;
    const int repeats = q.repeats, reals = q.reals; const int64_t first = s;
    std::string said;
    const auto change = [&](const PushCoreSettings& ps, bool user = false) { said = "-"; gate.Call("change", [&] { h.ChangeTo(ps, { .size = true, .count = true }, user, [&](const std::string& why, bool) { said = why; }); return true; }); };
    const auto play = [&](int pictures) { for (const int64_t end = s + pictures; s < end; ++s) for (int i = 0; i < k; ++i) CHECK(gate.Call("picture", [&] { return q.Produce(s * k + i, s * k + i + 1); })); };
    const auto over = [&] { return said != "-" && !h.Changing(); };
    const auto ended = [&] { for (const uint64_t t0 = GetTickCount64(); !over() && GetTickCount64() - t0 < 60000; Sleep(5)) play(1); };
    q.ps.srMethod = PUSHCORE_SR_METHOD_FSR;
    const std::string wrong = gate.Beside([&] { change(q.ps); }, over, [&] { play(1); }, kPictures / 2);
    CHECK_MSG(wrong.empty(), "a change during play: %s", wrong.c_str());
    play(kPictures / 2);
    CHECK_MSG(said.empty(), "a change during play: not made: %s", said.c_str());
    PushCoreStats st; CHECK(h.Stats(st) && st.srMethod == PUSHCORE_SR_METHOD_FSR);
    { PushCoreSettings other = q.ps; other.multiplier = k + 1; change(other); ended(); play(2); }
    CHECK_MSG(said.find("another shape") != said.npos && h.OutInfo().multiplier == uint32_t(k), "a change to another count: '%s'", said.c_str());
    // no second graph opens beside the running one: what Auto changed waits, the user's own change plays out, closes and opens in its place (change_over.h WayOf)
    SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_FAIL", L"1");
    PushCoreSettings asked = q.ps; asked.srMethod = PUSHCORE_SR_METHOD_RTX;
    change(asked); ended(); play(2);
    CHECK_MSG(said.find("did not open") != said.npos && h.Stats(st) && st.srMethod == PUSHCORE_SR_METHOD_FSR, "Auto's change with no room: '%s'", said.c_str());
    change(asked, true); play(1); ended(); play(kPictures / 2);
    CHECK_MSG(said.empty() && h.Stats(st) && st.srMethod == PUSHCORE_SR_METHOD_RTX, "the user's change with no room: '%s'", said.c_str());
    SetEnvironmentVariableW(L"PUSHCORE_STUB_FULL_FAIL", nullptr);
    const int pictures = int(s - first);
    std::printf("  a change during play: %d of %d pictures out, %d repeated\n", q.reals - reals, pictures, q.repeats - repeats);
    CHECK(q.reals - reals == pictures && q.repeats == repeats);
    q.Done();
}

// Round 9: the end guard's decision (eof_text.h) in the order of the VS seek-lua failure (run 20261130-042744): after a
// seek the script instance reopened the core and took 7 source frames; the script's content re-decide then removed and
// re-added the filter (mpv: "returning error on reset/uninit") while a request for source frame 7 was in flight. That
// failure is no end: no SetEnd, so no "the stream ends after source frame 6 (35 outputs)" for an instance mpv closed after
// 2 outputs. The re-added instance plays on to mpv's real end ("EOF or filter EOF/reinit" for source frame 19): K x 19
// outputs.
static void EndTests(Counts& lt_counts_, CoreHost& h)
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
        Quick a(lt_counts_, h, 96, 64, k, 24000); single(a);
        if (a.Acquire(Reuse::Open, unknown)) {
            CHECK(a.Produce(0, 2));                     // mpv took 2 outputs
            fail(a, 7, "EOF or filter reset/uninit");   // then tore the filter down with source frame 7 requested
            CHECK(a.pipe.SrcFrames() == unknown);       // no end claimed
            a.Done();
        }
    }
    {
        Quick b(lt_counts_, h, 96, 64, k, 24000); single(b);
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

// the core refuses a picture although it said it had room, until what it has finished is fetched (grain removal lets go of the picture it held back): the same picture goes in after that, in the
// film's run and behind a seek, and the player gets every one of its pictures
static void RefusedTests(Counts& lt_counts_, CoreHost& h)
{
    constexpr int k = 2, kRun = 12, kAt = 6, kSought = 30; const auto refuse = [](uint64_t n) { SetEnvironmentVariableW(L"PUSHCORE_STUB_REFUSE_AT", n ? std::to_wstring(n).c_str() : nullptr); };
    for (const bool sought : { false, true }) {
        Quick q(lt_counts_, h, sought ? 112 : 128, 64, k, 24000); q.ps.sr = q.ps.srMethod = q.ps.fgBackend = 0; q.anyReuse = true;
        q.key.settings.assign(reinterpret_cast<uint8_t*>(&q.ps), reinterpret_cast<uint8_t*>(&q.ps) + sizeof(q.ps));
        if (!q.Acquire(Reuse::Reopen, 2 * kSought)) continue;
        PushCoreStats st = pmSized<PushCoreStats>(); if (!sought) refuse(kAt);
        bool all = q.Produce(0, kRun * k); if (sought) { CHECK(h.Stats(st)); refuse(st.submitted + 1); all = all && q.Produce(kSought * k, (kSought + kRun) * k); }
        CHECK(h.Stats(st)); refuse(0); const char* const where = sought ? "behind a seek" : "in the run";
        std::printf("  refused though there was room, %s: %d pictures, %d of them repeated, %llu times busy\n", where, q.ok, q.repeats, (unsigned long long)st.busy);
        CHECK_MSG(all && !q.repeats && st.busy == 1, "refused though there was room, %s: every picture comes %d, %d repeated, busy %llu times", where, all, q.repeats, (unsigned long long)st.busy);
        q.Done();
    }
}

LOGIC_MODULE(core)   // one module: every step below works on the one host the steps before it left
{
    const std::string dir = logic_test::Option("core");
    if (dir.empty()) { CHECK_MSG(false, "needs --core <folder with the stub pushcore.dll>"); return; }
    // the tests before QuickTests ask for no NGX stage, so they keep the single-graph path. PUSHMPC_TEST_QUICK_ANY_GPU: quick start on WARP and after a full graph opened.
    SetEnvironmentVariableW(L"PUSHMPC_TEST_QUICK_ANY_GPU", L"1");
    CoreHost& h = CoreHost::Get();
    std::string err;
    HostPaths p; p.coreDir = Widen(dir.c_str()); p.runtimeDir = p.coreDir;
    CHECK(h.Load(p, err));
    if (!h.Loaded()) { std::printf("load: %s\n", err.c_str()); return; }
    CHECK(h.EnsureDevice(0, AdapterPick::Warp, err));
    PushCoreCaps caps; CHECK(h.Caps(caps) && caps.family == PUSHCORE_FAMILY_RTX50);
    auto opens = reinterpret_cast<uint32_t (*)(void)>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_opens"));
    CHECK(opens != nullptr);

    // a stored calibration pick (a made-up screen; the mode that never writes to Windows): the first open starts the pin, later ones do not
    CHECK(SeedPick(L"PushMPC", [] { pm::hdr::ScreenId s; s.maker = "AAA"; s.product = 7; s.serial = 42; return s; }(), "none.icc"));
    const int pins = LogCount("HDR calibration pin:");
    const auto titles = [] { return std::array<int, 3>{ LogCount("screens: a title plays: SDR"), LogCount("screens: a title plays: HDR10"), LogCount("screens: the title ends:") }; };
    const auto was = titles();
    // SDR 1080p-class (small), x4, 4:4:4: cold open
    Run(lt_counts_, h, OutFmt::Rgb24, 320, 180, 8, 1, 0, 4, 30, Reuse::Open);
    // the same stream again (mpv's reload after a seek): flush, no open
    Run(lt_counts_, h, OutFmt::Rgb24, 320, 180, 8, 1, 0, 4, 30, Reuse::Flush);
    CHECK(opens && opens() == 1);
    // other settings, same stream: setSettings + reload
    Run(lt_counts_, h, OutFmt::Rgb24, 320, 180, 8, 1, 0, 2, 20, Reuse::Reload);
    CHECK(opens && opens() == 1);
    // 4:2:0 on the GPU (the compute shader), 8-bit
    Run(lt_counts_, h, OutFmt::Yuv420P8, 320, 180, 8, 1, 0, 2, 20, Reuse::Flush);
    // HDRC-2d7: a change of Veyra's HDR curve alone (the live-only class, pm::GraphPart equal): flush + setSettings, no reload, no open
    Run(lt_counts_, h, OutFmt::Yuv420P8, 320, 180, 8, 1, 0, 2, 20, Reuse::Live, -1, 600);
    // HDR: P010 PQ source on an HDR display -> R10G10B10A2 -> RGB30, then 4:2:0 10-bit: another stream, reopen
    Run(lt_counts_, h, OutFmt::Rgb30, 256, 144, 10, 16, 1, 3, 20, Reuse::Reopen);
    Run(lt_counts_, h, OutFmt::Yuv420P10, 256, 144, 10, 16, 1, 3, 20, Reuse::Flush);
    CHECK(opens && opens() == 2);
    WaitLog("HDR calibration pin:", pins + 1, 5000);
    CHECK_MSG(LogCount("HDR calibration pin:") == pins + 1, "the calibration pin started %d times in seven opens", LogCount("HDR calibration pin:") - pins);
    DropPick();
    const auto told = titles();   // the screen host is told what plays, and each script instance lets its title go
    CHECK_MSG(told[0] - was[0] == 5 && told[1] - was[1] == 2 && told[2] - was[2] == 7, "titles in seven opens: %d SDR, %d HDR10, %d ended", told[0] - was[0], told[1] - was[1], told[2] - was[2]);
    // skipped generated frames (every 4th pair): repeats of the nearest real frame
    SetEnvironmentVariableW(L"PUSHCORE_STUB_SKIP_EVERY", L"4");
    Run(lt_counts_, h, OutFmt::Rgb24, 160, 90, 8, 1, 0, 3, 21, Reuse::Reopen, 5 * 2 + 2);
    SetEnvironmentVariableW(L"PUSHCORE_STUB_SKIP_EVERY", nullptr);
    CHECK(LogCount("quick start: not used (no NGX stage") >= 1);   // the tests above: the single-graph path
    QuickTests(lt_counts_, h);
    FileTests(lt_counts_, h);
    PlayerFileTests(lt_counts_);
    LostTests(lt_counts_, h);
    CostTests(lt_counts_, h);
    ChangeTests(lt_counts_, h);
    EndTests(lt_counts_, h);
    RefusedTests(lt_counts_, h);
    {   // an open that fails leaves no title playing: nobody holds a token to let it go
        PushCoreStreamInfo si = {}; si.structSize = sizeof(si); si.width = si.height = 64; si.format = PUSHCORE_INPUT_P010; si.fpsNum = 24; si.fpsDen = 1; si.transfer = 16;
        PushCoreSettings ps; memset(&ps, 0, sizeof(ps)); ps.structSize = sizeof(ps); ps.multiplier = 2;
        CoreKey key; key.width = key.height = 64; key.format = si.format; key.transfer = si.transfer;
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FAIL", L"2");
        Reuse how; double ms; CHECK(h.Acquire(key, si, ps, how, ms, err) == 0);
        SetEnvironmentVariableW(L"PUSHCORE_STUB_FAIL", nullptr);
        const auto end = titles();
        CHECK_MSG(end[0] + end[1] == end[2], "after a failed open: %d titles told, %d ended", end[0] + end[1], end[2]);
    }
    std::printf("  log %s\n", Narrow(LogPath()).c_str());
}

// a player's film (HostPaths film: its calls are bounded), a process of its own, as the host is loaded once. A call stands in the quick graph, right behind the handover with its last pictures still to
// come (stage old), or in its last word at the handover itself: it goes, and the full graph's pictures come from that call on, whole and in their places. (Behind a changed setting: kodi_path_test.cpp)
static void QuickStands(Counts& lt_counts_, const char* stage)
{
    const std::string dir = logic_test::Option("core"); CoreHost& h = CoreHost::Get();
    if (dir.empty() || h.Loaded()) { logic_test::Skip(lt_counts_, "the quick graph stands: needs --core and a process of its own (--module film, handover)"); return; }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_QUICK_ANY_GPU", L"1"); std::string err; HostPaths p; p.coreDir = Widen(dir.c_str()); p.runtimeDir = p.coreDir; p.film = true;
    CHECK(h.Load(p, err) && h.EnsureDevice(0, AdapterPick::Warp, err)); if (!h.Loaded()) return;
    constexpr int k = 3, kFrom = 10, kMore = 10; const char* const gone = "the graph that stood closed in";
    OpenGate::Hold(true); Quick q(lt_counts_, h, 160, 90, k, 24000); if (!q.Acquire(Reuse::Open, 1 << 20)) return;
    CHECK(q.Produce(0, kFrom * k)); OpenGate::Hold(false); SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", stage);
    const int64_t s = q.Until(kHand, 1, kFrom), end = s + kMore; q.pipe.SetEnd(end); CHECK(q.Produce(s * k, end * k));
    const int most = 3 * (k - 1);   // the end of the stream, and the pairs whose made pictures the quick graph still had
    CHECK_MSG(q.ok == end * k && q.repeats <= most && LogCount("the graph before does not come back from a call") == 1 && !LogCount("the film goes on without pushcore") && LiveSeen().find("does not answer") == std::string::npos,
              "the quick graph stands (%s): %d of %d frames, %d repeated (at most %d); the app sees '%s'", stage, q.ok, int(end * k), q.repeats, most, LiveSeen().c_str());
    std::printf("  the quick graph stands (%s): %d frames, %d real exact of %d, %d repeated, %llu generated\n", stage, q.ok, q.realExact, q.reals, q.repeats, (unsigned long long)q.pipe.Count().generated);
    const bool word = !std::strcmp(stage, "handover"); if (word) {   // the next film closes the full graph while the quick one's last word is still in it: it stays until that is out
        q.Done(); const Quick next(lt_counts_, h, 320, 180, k, 25000); Reuse how; double ms; CHECK(h.Acquire(next.key, next.si, next.ps, how, ms, err) == 0); CHECK_MSG(err.find("has not come back yet") != std::string::npos, "the next film while the word stands: '%s'", err.c_str());
    }
    SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", nullptr); WaitLog(gone, 1, 20000); CHECK(LogCount(gone) == 1); if (!word) return q.Done();
    for (int i = 0; i < 4000 && pm::EnginesAway::Any(); ++i) Sleep(5); uint32_t of[4] = {}; const HMODULE stub = GetModuleHandleW(L"pushcore.dll"); const auto words = reinterpret_cast<void (*)(uint32_t*)>(GetProcAddress(stub, "pushcore_stub_quick")); CHECK(words); if (words) words(of);
    CHECK_MSG(of[1] == 1 && !of[3] && !pm::EnginesAway::Any(), "the last word, behind the full graph's close: %u reached it, %u found it closed; away %d", of[1], of[3], int(pm::EnginesAway::Any()));
}
LOGIC_MODULE(film) { QuickStands(lt_counts_, "old"); }
LOGIC_MODULE(handover) { QuickStands(lt_counts_, "handover"); }
