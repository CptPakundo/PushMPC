// Module "caps": what a GPU family can do and how the rules read it: the weak cards, the self-test numbers pushcore puts in an available
// capability's text (ReadMeasured), and VFG per family (P639, P832): native on RTX 30 / 40 / 50, through DirectML everywhere else, with its
// place in the shipped order, ceiling, quality, tiers and name. The cards: gpu_cards.h (schema/gpu.json "caps"). The engine's own DirectML
// decision per adapter: dmlvfg.cpp. Plans over these cards: plan_scenarios.json. Moved out of routes/dshow/tools/auto_test.cpp (C04-5).
#include "logic_test.h"
#include "gpu_cards.h"
#include "../../logic/auto/step/plan.h"   // AutoOrder, OrderFacts, the tiers
#include "../../logic/auto/step/gates.h"  // LostUpscalers
#include "../../engine/include/pushmpc/worker_life.h"   // GraphLosses: the core's word for it
#include "../../engine/src/start_rule.h"   // a start that fails
#include "veyra/ngx/DlssgLite.h"   // the engine's own rule of its movement
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

using namespace pm;
using pm::step::LostUpscalers;
using pm::test::Family;

namespace {
Gpu With(Gpu g, uint32_t cap, const wchar_t* reason = L"") { g.available |= 1u << cap; g.reason[cap] = reason; ReadMeasured(g); return g; }
// A start whose pieces fail, as the core walks it: broken = what never starts (n NGX, h RTX Video HDR, r Neural Rendering, f the optical flow, w frame generation while one is
// asked for, e the engine itself, m the memory for the optional way to enlarge; an upscaler by its core number), gone = the upscalers whose part or files are missing. Out: every upscaler tried, + what runs beside it
struct StartRow { const char* id; uint32_t sr; bool nr, hdr, nvidia; uint32_t fg; const char* broken; const char* gone; const char* want; uint32_t way = 0; };   // way: PUSHCORE_SRLOST_*; fg: how many methods the chain has; the first is DLSS-G
bool RunStartRow(const StartRow& w)
{
    using namespace pushmpc::start;
    const auto in = [](const char* list, uint32_t m) { return strchr(list, char('0' + m)) != nullptr; };
    const uint32_t ngx = w.nvidia ? Bit(kCapRtxVsr) | Bit(kCapDlssSr) | Bit(kCapNr) | Bit(kCapRtxHdr) : 0u;
    uint32_t lost = 0, fg = 0; std::string out;
    for (int starts = 0; starts < 12; ++starts) {
        const uint32_t sr = pushmpc::start::Upscaler(w.sr, lost, w.nvidia, [&](uint32_t m) { return std::string(in(w.gone, m) ? "its files are missing" : ""); }, [](uint32_t, const std::string&) {});
        const bool nr = w.nr && !(lost & Bit(kCapNr)), hdr = w.hdr && !(lost & Bit(kCapRtxHdr)), makes = fg + 1 < w.fg, dlssg = makes && fg == 0;
        const uint32_t way = w.way & ~lost;
        out += (out.empty() ? "" : " > ") + NameOf(sr) + (way ? " +" + NamesOf({}, way) : "");
        const auto bad = [&](char c) { return strchr(w.broken, c) != nullptr; };
        const Failed f = bad('e') || (bad('m') && way) ? Failed::Other : bad('n') && ((ngx & (BitsOf(sr) | (nr ? Bit(kCapNr) : 0u) | (hdr ? Bit(kCapRtxHdr) : 0u))) || dlssg) ? Failed::Ngx : bad('f') && (NeedsMotion(sr) || makes) ? Failed::Flow : bad('w') && makes ? Failed::Fg
            : sr != PUSHCORE_SR_METHOD_NONE && in(w.broken, sr) ? Failed::Sr : bad('r') && nr ? Failed::Nr : bad('h') && hdr ? Failed::Hdr : Failed(-1);
        if (f == Failed(-1)) { out += std::string(nr ? " +NR" : "") + (hdr ? " +HDR" : "") + (makes ? " +FG" + std::to_string(fg) : ""); return out == w.want; }
        const Next n = After(f, {sr, ngx, nr, hdr, dlssg, makes, way}, lost);
        if (n.act == Next::Stop) { out += " stops"; return out == w.want; }
        if (n.act == Next::OtherFg) ++fg; else lost |= n.lost;
    }
    return false;
}
bool Near(double a, double b) { return std::fabs(a - b) < 1e-9; }
bool Same(const Tiers& a, const Tiers& b) { return a.base == b.base && a.upgrade == b.upgrade && a.fallback == b.fallback; }

// An upscaler that fails while a file plays, from the core's word to the plan: one event per frame: . a frame, c its scene cut was counted, x the running
// upscaler is lost, s a seek or the end of a pause (a reset; mpv and VapourSynth plan again there), f the next file. Out: what runs, " > " a replacement
struct LossRow { const char* id; uint32_t family; uint32_t more, less; Upscaler asked; bool counted; const char* events; const wchar_t* want; int plans; };
bool RunLossRow(const LossRow& w)
{
    Gpu card = Family(w.family, L"x", w.more); card.available &= ~w.less;
    Gpu g = card; pmz::GraphLosses core; LostUpscalers host; uint64_t cuts = 0; int plans = 0;
    Upscaler runs = UpscalerThatRuns(g, w.asked); std::wstring out = UpRowOf(runs).name;
    for (const char* e = w.events; *e; ++e) {
        if (*e == 'c') ++cuts;
        if (*e == 'x') core.bits |= runs == Upscaler::Rtx && !card.nvidia() ? pmz::kWorkerCaps : 1u << UpRowOf(runs).cap;
        if (*e == 'f') { core = {}; host = {}; g = card; runs = UpscalerThatRuns(g, w.asked); out += std::wstring(L" | ") + UpRowOf(runs).name; }
        const LostUpscalers::Say say = host.Take(core.Step(*e == 's', w.counted, cuts));
        if (say == LostUpscalers::Say::Stays) out += L" > plain resize";
        if (say != LostUpscalers::Say::Replace && *e != 's') continue;
        Gpu now = card; host.Strike(now);
        const Upscaler next = UpscalerThatRuns(now, w.asked);
        if (say == LostUpscalers::Say::Replace ? !host.Has(uint32_t(runs) - 1) : next != runs) out += L" ?";   // the host's test of its running graph; a plan that moved at a seek
        if (next == runs) continue;
        ++plans; runs = next; core.Built(); out += std::wstring(L" > ") + UpRowOf(runs).name;
    }
    return out == w.want && plans == w.plans;
}
}

LOGIC_MODULE(caps)
{
    // weak cards (FSR FG on the cold start, then the speed test decides)
    CHECK(IsWeakGpu(kGtx, L"GTX 1060") && IsWeakGpu(kRdna1, L"RX 5700") && IsWeakGpu(kIntel, L"Intel(R) Iris(R) Xe Graphics") && IsWeakGpu(kOtherGpu, L"Qualcomm(R) Adreno(TM) X1-85 GPU"));
    CHECK(!IsWeakGpu(kIntel, L"Intel(R) Arc(TM) B580 Graphics") && !IsWeakGpu(kRdna3, L"RX 7600") && !IsWeakGpu(kRtx20, L"RTX 2060"));
    // the self-test numbers: read from an available capability's text, -1 without the capability
    const Gpu arc = Family(kIntel, L"Intel(R) Arc(TM) A770 Graphics"), vpl = With(arc, kCapVplFi, L"gate passed ms=9.50 psnr=31.0 maxM=4");
    CHECK(Near(With(arc, kCapXessSr, L"ms4k=2.50").xessMs4k, 2.5) && Near(With(arc, kCapXefg, L"ms4k=6.00").xefgMs4k, 6.0));
    CHECK(Near(vpl.vplMs1080, 9.5));
    Gpu none = arc; none.reason[kCapXessSr] = L"ms4k=2.50"; none.reason[kCapVplFi] = L"gate passed ms=9.50"; ReadMeasured(none);
    CHECK(none.xessMs4k == -1 && none.vplMs1080 == -1);
    // the one upscaler name map, by pushcore's number (core_wire.cpp): full names, RTX VSR with its level, ZLUDA's is RTX VSR, nothing when none runs
    const auto name = [](uint32_t core, int level = 0, int model = -1) { return UpscalerName(UpscalerOfCore(core), level, model); };
    CHECK(name(PUSHCORE_SR_METHOD_ZLUDA_VSR) == L"RTX VSR" && name(PUSHCORE_SR_METHOD_RTX, 4) == L"RTX VSR 4" && name(PUSHCORE_SR_METHOD_XESS) == L"XeSS SR" && name(PUSHCORE_SR_METHOD_DLSS) == L"DLSS SR"
        && name(PUSHCORE_SR_METHOD_PMML, 0, 0) == AnimeSrModel(0).label && name(PUSHCORE_SR_METHOD_PMML).empty() && name(7).empty() && name(255).empty());

    CHECK(Caps{}.vfg > 8);
    for (uint32_t f = kRtx50; f < std::size(gpu::kFamilies); ++f) {
        const bool native = f == kRtx50 || f == kRtx40 || f == kRtx30;
        Gpu off = Family(f, L"x"); off.available &= ~(1u << kCapVfg);
        const Gpu on = With(off, kCapVfg);
        CHECK_MSG(on.nativeVfg() == native && DmlVfg(FgMethod::Vfg, on) == !native && MaxMultiplier(FgMethod::Vfg, on) == (native ? Caps{}.vfg : 8), "native or DirectML, and its ceiling: %s", gpu::kFamilies[f].id);
        CHECK_MSG(RunQuality(FgMethod::Vfg, 0, on) == (native ? 0 : 1) && RunQuality(FgMethod::Vfg, 5, on) == (native ? 5 : 2), "the quality that runs: %s", gpu::kFamilies[f].id);
        CHECK_MSG(std::wstring(FgMethodLabel(FgMethod::Vfg, on)) == (native ? L"NVIDIA VFG" : L"DirectML VFG (Experimental)") && std::wstring(FgMethodLabel(FgMethod::PushFlow, on)) == L"PushFlow",
                  "the shown name: %s", gpu::kFamilies[f].id);
        const Tiers a = TiersOf(FgMethod::Vfg, FgQuality::Auto, on), low = TiersOf(FgMethod::Vfg, FgQuality::Low, on);
        CHECK_MSG(native ? Same(a, TiersOf(FgMethod::Vfg, FgQuality::Auto, false)) : Same(a, { 1, 2, 1 }) && low.base == 1, "the VFG tiers: %s", gpu::kFamilies[f].id);
    }
    CHECK(TiersOf(FgMethod::Vfg, FgQuality::Auto, false).fallback == 0 && std::wstring(FgMethodLabel(FgMethod::Vfg, Family(kFamUnknown, L"x"))) == L"NVIDIA VFG");
    int bad = 0;   // every other method's tiers and quality, and native / unknown VFG's: the same with the GPU as without it
    for (uint32_t f : { kFamUnknown, kRtx50, kRtx40, kRtx30, kRtx20, kGtx }) for (uint32_t lite : { 0u, 1u << kCapDlssgLite })
        for (FgMethod m : { FgMethod::Vfg, FgMethod::Dlssg, FgMethod::PushFlow, FgMethod::Fsr }) for (FgQuality q : { FgQuality::Auto, FgQuality::Low, FgQuality::Medium, FgQuality::High }) {
            const Gpu g = Family(f, L"x", lite);
            if (!(m == FgMethod::Vfg && (f == kRtx20 || f == kGtx))) bad += !Same(TiersOf(m, q, g), TiersOf(m, q, g.has(kCapDlssgLite))) || RunQuality(m, 0, g) != 0;
        }
    CHECK_EQ(bad, 0);
    CHECK_EQ(TiersOf(FgMethod::PushFlow, FgQuality::Auto, Family(kRdna2, L"x")).fallback, 0);

    // R-fix1b: an upscaler lost while the file plays
    constexpr uint32_t kWorker = 1u << kCapRtxVsr | 1u << kCapZludaVsr, kAnime = 1u << kCapAnimeSr, kFsr = 1u << kCapFsrSr;
    const LossRow losses[] = {
        { "nothing is lost: nothing moves", kRdna3, kWorker, 0, Upscaler::Auto, true, "..c.s..c.", L"RTX VSR", 0 },
        { "the worker never starts: FSR at the first cut", kRdna3, kWorker, 0, Upscaler::Auto, true, "x..c..", L"RTX VSR > FSR", 1 },
        { "the worker dies in the middle: not before the next cut", kRdna3, kWorker, 0, Upscaler::Auto, true, ".c..x...", L"RTX VSR", 0 },
        { "the worker dies in the middle: FSR at the cut", kRdna4, kWorker, 0, Upscaler::Rtx, true, ".c..x..c.c.", L"RTX VSR > FSR", 1 },
        { "nothing counts cuts (no frame generation): at once", kRdna3, kWorker, 0, Upscaler::Auto, false, "..x.", L"RTX VSR > FSR", 1 },
        { "a seek or the end of a pause is as good as a cut, and the lost one is not tried again after it", kRdna3, kWorker, 0, Upscaler::Auto, true, "..x.s..s.c.s", L"RTX VSR > FSR", 1 },
        { "no FSR on this card: NIS", kRdna3, kWorker, kFsr, Upscaler::Auto, true, "x.c", L"RTX VSR > NIS", 1 },
        { "the anime upscaler: RTX VSR", kRtx50, kAnime, 0, Upscaler::Anime, true, "..x.c.", L"anime upscaler > RTX VSR", 1 },
        { "the next choice fails too: the plain resize stays, no second rebuild", kRtx50, kAnime, 0, Upscaler::Anime, true, "x.c..x.c.c.s.", L"anime upscaler > RTX VSR > plain resize", 1 },
        { "RTX VSR on its own card: FSR", kRtx40, 0, 0, Upscaler::Rtx, true, ".x.c", L"RTX VSR > FSR", 1 },
        { "the next file tries it again", kRdna3, kWorker, 0, Upscaler::Auto, true, "x.c.f..c", L"RTX VSR > FSR | RTX VSR", 1 },
    };
    for (const LossRow& w : losses) CHECK_MSG(RunLossRow(w), "lost while it plays: %s", w.id);
    CHECK(!RunLossRow({ "planted: a wrong name is seen", kRdna3, kWorker, 0, Upscaler::Auto, true, "x.c", L"RTX VSR > NIS", 1 }));
    // L9: a missing part or file never stops the engine
    constexpr uint32_t kRtx = PUSHCORE_SR_METHOD_RTX, kFsrM = PUSHCORE_SR_METHOD_FSR;
    const StartRow starts[] = {
        { "everything starts", kRtx, true, true, true, 3, "", "", "RTX VSR +NR +HDR +FG0" },
        { "ngx-local.json is missing: the upscaler goes, the frames stay", kRtx, false, false, true, 1, "n", "", "RTX VSR > FSR" },
        { "... with all that runs on NGX, after DLSS-G", kRtx, true, true, true, 3, "n", "", "RTX VSR > RTX VSR > FSR +FG1" },
        { "... DLSS SR does not try RTX VSR on the way", PUSHCORE_SR_METHOD_DLSS, false, false, true, 1, "n", "", "DLSS SR > FSR" },
        { "... and AMD's Neural Rendering does not need it", kFsrM, true, false, false, 1, "n", "", "FSR +NR" },
        { "FSR refuses: NIS", kFsrM, false, false, false, 1, "1", "5", "FSR > NIS" },
        { "FSR's part is missing: NIS at once", kFsrM, false, false, false, 1, "", "15", "NIS" },
        { "XeSS refuses: FSR, on an RTX card RTX VSR", PUSHCORE_SR_METHOD_XESS, false, false, false, 1, "3", "5", "XeSS SR > FSR" },
        { "... RTX VSR there", PUSHCORE_SR_METHOD_XESS, false, false, true, 1, "3", "", "XeSS SR > RTX VSR" },
        { "ZLUDA's worker does not start: FSR", PUSHCORE_SR_METHOD_ZLUDA_VSR, false, false, false, 1, "5", "", "RTX VSR > FSR" },
        { "no upscaler starts: the plain picture plays", kRtx, true, false, true, 2, "012", "", "RTX VSR > FSR > NIS > none +NR +FG0" },
        { "Neural Rendering does not start", kRtx, true, true, true, 2, "r", "", "RTX VSR > RTX VSR +HDR +FG0" },
        { "RTX Video HDR does not start", kRtx, true, true, true, 2, "h", "", "RTX VSR > RTX VSR +NR +FG0" },
        { "no optical flow: no frame generation, then no temporal upscaler", kFsrM, false, false, false, 2, "f", "5", "FSR > FSR > NIS" },
        { "no frame generation method starts", kRtx, false, false, true, 3, "w", "", "RTX VSR > RTX VSR > RTX VSR" },
        { "the engine itself: an error, once", kRtx, true, true, true, 3, "e", "", "RTX VSR stops" },
        { "PO-B no memory for supersampling: the same start without it", kRtx, true, false, true, 2, "m", "", "RTX VSR +supersampling > RTX VSR +NR +FG0", PUSHCORE_SRLOST_ABOVE },
        { "PO-B the upscaler refuses: its two steps go first", kRtx, false, false, true, 1, "0", "", "RTX VSR +two steps > RTX VSR > FSR", PUSHCORE_SRLOST_TWO_STEPS },
    };
    for (const StartRow& w : starts) CHECK_MSG(RunStartRow(w), "a start that fails: %s", w.id);
    // what is booked against DLSS-G's backend: its own piece and NGX under it, never an install without NGX's file
    { using enum pushmpc::start::Failed; using pushmpc::start::FgAtFault; CHECK(FgAtFault(Fg, false, false) && FgAtFault(Ngx, true, true) && !FgAtFault(Ngx, true, false) && !FgAtFault(Ngx, false, true) && !FgAtFault(Sr, true, true)); }
    CHECK(!RunStartRow({ "planted: a wrong end is seen", kFsrM, false, false, false, 1, "1", "5", "FSR > none" }));
    // no measured grain levels: said from the core's word, once as a log line, as a status while it holds; a core before the word says nothing
    // ... nor where the plan took it off, too slow here: said once too, whatever the core says
    { pm::step::GrainKept g; pm::Choice c; PushCoreStats st{}; st.structSize = sizeof(st); const bool quiet = !g.Take(st, true, c) && g.Status().empty(); st.grainNoLevels = 1;
      const bool first = g.Take(st, true, c), again = g.Take(st, true, c); const std::wstring on = g.Status(); const bool old = g.Take(st, false, c); const bool none = g.Status().empty();
      c.grainKept = true; c.grainNote = L"off, too slow here"; const bool late = g.Take(st, false, c), twice = g.Take(st, true, c); CHECK(none && late && !twice && g.Line() == "grain removal: off, too slow here"); c.grainKept = false; g.Take(st, false, c);
      // once in each film: the next one hears it, the same one opened again does not
      c.grainKept = true; g.Film("1"); const bool one = g.Take(st, true, c); g.Film("1"); const bool seek = g.Take(st, true, c); g.Film("2"); const bool two = g.Take(st, true, c); CHECK(one && !seek && two); c.grainKept = false; g.Take(st, false, c);
      CHECK(quiet && first && !again && on == L"; grain removal: no grain levels measured, the grain stays" && !old && g.Status().empty()); }
    // ... and Auto's whole plan: the same plan without it
    Gpu amd = Family(kRdna3, L"RX 7900 XTX", kWorker), struck = amd; LostUpscalers lost; lost.Take(pmz::kWorkerCaps); lost.Strike(struck);
    Source film; film.w = 1920; film.h = 1080; film.fps = 23.976; Display tv; tv.width = 3840; tv.height = 2160; tv.refreshHz = 120;
    const Choice with = Decide(Settings{}, film, tv, Costs{}, amd), without = Decide(Settings{}, film, tv, Costs{}, struck);
    CHECK(with.sr && with.srMethod == Upscaler::Rtx && without.sr && without.srMethod == Upscaler::Fsr && with.outW == without.outW && with.outH == without.outH);

    // the optional ways to enlarge: which one runs, its sizes or why not (PickSrWay), for the plan and the core alike
    const Extent dvd{ 854, 480 }, dvd4k{ 3840, 2158 }, hd{ 1280, 720 }, full{ 1920, 1080 }, uhd{ 3840, 2160 };
    const struct { Upscaler u; SrWayAsk ask; Extent src, out; SrWay way; const wchar_t* note; } ways[] = {
        { Upscaler::Rtx, { true }, dvd, dvd4k, SrWay::TwoSteps, L"two steps: 1810x1018, then 3840x2158" }, { Upscaler::Dlss, { true }, hd, uhd, SrWay::TwoSteps, L"two steps: 2216x1246, then 3840x2160" },
        { Upscaler::Fsr, { true }, hd, uhd, SrWay::TwoSteps, L"two steps: 2216x1246, then 3840x2160" }, { Upscaler::Nis, { true }, hd, uhd, SrWay::TwoSteps, L"two steps: 2216x1246, then 3840x2160" },
        { Upscaler::Rtx, { true }, full, uhd, SrWay::Once, L"two steps: not needed, 2.0x" }, { Upscaler::Rtx, { false, true }, full, uhd, SrWay::Above, L"supersampling: 7680x4320, then 3840x2160" },
        { Upscaler::Rtx, { true, true }, hd, uhd, SrWay::TwoSteps, L"two steps: 2216x1246, then 3840x2160" }, { Upscaler::Rtx, { true, true }, full, uhd, SrWay::Above, L"supersampling: 7680x4320, then 3840x2160" },
        { Upscaler::Fsr, { true, true }, full, uhd, SrWay::Once, L"supersampling: not with FSR" }, { Upscaler::Xess, { true }, hd, uhd, SrWay::Once, L"two steps: not with XeSS SR" },
        { Upscaler::IntelVsr, { true }, hd, uhd, SrWay::Once, L"two steps: not with Intel VSR" }, { Upscaler::Anime, { true }, hd, uhd, SrWay::Once, L"two steps: not with anime upscaler" },
        { Upscaler::Rtx, { true, false, true }, hd, uhd, SrWay::Once, L"two steps: not with Smart upscaling" }, { Upscaler::Rtx, { false, true, false, SrOutside(Upscaler::Rtx, false, kRdna3) }, full, uhd, SrWay::Once, L"supersampling: not with RTX VSR" },
        { Upscaler::Rtx, { true, false, false, false, PUSHCORE_SRLOST_TWO_STEPS }, hd, uhd, SrWay::Once, L"" }, { Upscaler::Rtx, {}, hd, uhd, SrWay::Once, L"" } };
    for (const auto& r : ways) { const SrWayPick p = PickSrWay(UpRowOf(r.u), r.ask, r.src, r.out); CHECK_MSG(p.way == r.way && p.note == r.note, "PO-B the way: %s", stored::Bytes(r.note).c_str()); }
    // ... and the plan: it names the frames the option costs, and one that did not start here costs nothing any more (the core's word, the same road as a lost upscaler)
    Gpu rtx = Family(kRtx50, L"RTX 5070"), tried = rtx; LostUpscalers way;
    const bool said = way.Take(PUSHCORE_SRLOST_ABOVE) == LostUpscalers::Say::Replace && way.Take(PUSHCORE_SRLOST_ABOVE) == LostUpscalers::Say::Nothing; way.Strike(tried);
    CHECK_MSG(said && way.Status().empty() && way.Take(PUSHCORE_SRLOST_ABOVE | 1u << kCapRtxVsr) == LostUpscalers::Say::Replace && way.Take(PUSHCORE_SRLOST_ABOVE | 1u << kCapRtxVsr | kFsr) == LostUpscalers::Say::Stays, "PO-B a lost way is no lost upscaler");
    Settings plain; plain.sharper = 4; Settings over = plain; over.supersampling = 1; int named = 0;
    for (double card = 1; card < 4; card += 0.1) {
        Costs c; c.card = card;
        const Choice p = Decide(plain, film, tv, c, rtx), o = Decide(over, film, tv, c, rtx), gone = Decide(over, film, tv, c, tried);
        const std::wstring words = L"; supersampling: " + std::to_wstring(o.multiplier) + L"x instead of " + std::to_wstring(p.multiplier) + L"x"; const bool fewer = o.multiplier < p.multiplier;
        CHECK_MSG(o.srWay == SrWay::Above && p.srWay == SrWay::Once && (o.sharperNote.find(words) != std::wstring::npos) == fewer, "PO-B the plan names the frames lost: card %.1f, %dx and %dx", card, o.multiplier, p.multiplier);
        CHECK_MSG(gone.srWay == SrWay::Once && gone.multiplier == p.multiplier && Near(gone.predictedMs, p.predictedMs), "PO-B a way that did not start is not paid: card %.1f", card);
        named += fewer;
    }
    CHECK_MSG(named > 0, "PO-B the plan names the frames lost: no card where it costs any");
    const Costs c1; const double pass = VsrCost(c1, 4, false, 1, 0, Upscaler::Rtx, 0), between = Pix(2216, 1246); Costs given = c1; given.srcPix = between;   // the second step is given the picture between
    CHECK_MSG(Near(SrCost(c1, SrWay::Once, between, 4, false, 1, 0, Upscaler::Rtx, 0), pass) && Near(SrCost(c1, SrWay::TwoSteps, between, 4, false, 1, 0, Upscaler::Rtx, 0), VsrCost(given, 4, false, 1, 0, Upscaler::Rtx, 0) + VsrCost(c1, 4, false, between, 0, Upscaler::Rtx, 0))
              && Near(SrCost(c1, SrWay::Above, 0, 4, false, 1, 0, Upscaler::Rtx, 0), pass * 1.2), "PO-B the price of a way");
    // DLSS-G's performance mode reads its movement in pixels, started by the graph or pinned by a port (RTX 30); refused, it is the standard mode
    struct Reads { uint32_t state; bool port, pixels; };
    for (const Reads& r : { Reads{ veyra::ngx::kDlssgLiteNotRequested, false, false }, Reads{ veyra::ngx::kDlssgLiteNotRequested, true, true }, Reads{ veyra::ngx::kDlssgLiteActive, false, true },
                            Reads{ veyra::ngx::kDlssgLiteRuntimeMissing, false, false }, Reads{ veyra::ngx::kDlssgLiteUnlockKeepsStock, false, false }, Reads{ veyra::ngx::kDlssgLiteRejectedUseStock, false, false } })
        CHECK_MSG(veyra::ngx::dlssgMotionInPixels(r.state, r.port) == r.pixels, "DLSS-G's movement in pixels: state %s, the port in its performance mode: %d", veyra::ngx::dlssgLiteStateName(r.state), int(r.port));
    // the status text's part, every host's: nothing, the one that stopped (once, though both of the worker's bits went), then that the plain resize stays
    const std::wstring one = lost.Status(); lost.Take(kAnime);
    CHECK(LostUpscalers{}.Status().empty() && one == L"; RTX VSR: stopped while this file played" && lost.Status() == L"; upscaler: plain resize (the next choice stopped too)");
}
