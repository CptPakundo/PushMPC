// Module "plan": the golden decision table of Auto's plan (architecture 3.2) and the invariants of the rules at the top of
// routes/dshow/src/PushMpcAuto.h, over one fixed scenario grid (GPU class x source x display x preset x content class x core
// ceilings, plus a settings sub-grid). Pure: Decide only (no registry, no GPU, no window).
//   - The table: decisions only (method, multiplier, quality, upscaler and level, style, output size, NR, deband, SDR to
//     HDR, tone map, cut guard flow), never costs or times. Golden (logic_test.h) compares it with the committed
//     plan_grid.ref.txt. A change of the plan shows as a diff; the brief names the rows it expects to change, and the new
//     table (plan_grid.out.txt next to logic_test.exe) is copied over the reference by hand.
//   - The invariants: each is one aggregate check over the whole grid (violations counted, the first row printed). Their
//     numbers come from the rule text (1.02, 0.85), not from the header's constants, so a changed constant trips them.
#include "logic_test.h"
#include "../../routes/dshow/src/PushMpcAuto.h"
#include "../../routes/dshow/src/PushMpcNrWire.h"
#include "../../logic/settings/to_core.h"
#pragma comment(lib, "user32.lib")     // the Auto header's windows.h users (as CI's auto_test link line)
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#include <map>
#include <vector>

using namespace pm;

namespace {
std::string Narrow(const wchar_t* w) { std::string s; for (; *w; ++w) s += *w < 128 ? char(*w) : '?'; return s; }

// the inputs a card runs over (places in kSrcs, kDisps, the content classes, kCeils); a card with fewer is there for the upscaler rule alone (kUpRanks, GivesWay): the smallest product
// of inputs that still takes every path through it that no other card takes (TESTS-1, 12-10: 60 and 18 of 588 rows each)
struct Inputs { std::vector<int> srcs{ 0, 1, 2, 3, 4, 5, 6 }, disps{ 0, 1, 2, 3, 4, 5, 6 }, classes{ 0, 1, 3 }, ceils{ 0, 1 }; };
struct GpuRow { const char* id; uint32_t family; const wchar_t* name; uint32_t more = 0; Inputs in{}; };   // more: capabilities beyond the family's below
const GpuRow kGpus[] = { { "rtx50", kRtx50, L"RTX 5090" }, { "rtx40", kRtx40, L"RTX 4070" }, { "rtx30", kRtx30, L"RTX 3060" },
    { "rtx20", kRtx20, L"RTX 2080" }, { "gtx16", kGtx, L"GTX 1660 Ti" }, { "rx9070", kRdna4, L"RX 9070 XT" }, { "rx7800", kRdna3, L"RX 7800 XT" },
    { "rx6800", kRdna2, L"RX 6800" }, { "rx5700", kRdna1, L"RX 5700" }, { "arc770", kIntel, L"Intel Arc A770" }, { "irisxe", kIntel, L"Intel Iris Xe" },
    { "arcb580", kIntel, L"Intel(R) Arc(TM) B580", 1u << kCapXessSr | 1u << kCapIvsr | 1u << kCapAnimeSr, { { 0, 1, 2, 4, 5 }, { 1, 3, 6 }, { 0, 1 }, { 0 } } },
    { "rx6800anime", kRdna2, L"RX 6800", 1u << kCapAnimeSr, { { 4, 5, 6 }, { 1, 3, 6 }, { 1 }, { 0 } } } };
// the capabilities per family as auto_test's Family() gives them (the cases Decide is already fed)
Gpu MakeGpu(const GpuRow& r)
{
    Gpu g; g.family = r.family; g.name = r.name; g.available = r.more;
    auto on = [&](uint32_t c) { g.available |= 1u << c; };
    const uint32_t f = r.family;
    const bool rtx = f >= kRtx50 && f <= kRtx20, nv = f >= kRtx50 && f <= kGtx;
    if (f == kRtx50 || f == kRtx40 || f == kRtx30) on(kCapVfg);
    if (rtx) on(kCapDlssg);
    if (f == kGtx) { on(kCapXessSr); on(kCapHlxFsr4); }   // both upscalers Auto weighs there, with their family factors
    on(kCapPushFlow); on(kCapFsrFg); on(kCapFsrSr); on(kCapNis);
    if (f == kRdna4) on(kCapFsr4Fg);
    if (!nv && f != kIntel) on(kCapFrc);
    if (rtx) { on(kCapRtxVsr); on(kCapVsrFamilies); on(kCapRtxHdr); on(kCapNr); }
    if (f == kRdna4 || f == kRdna3) on(kCapNr);
    for (auto& s : g.reason) s = L"not on this GPU";
    return g;
}
struct SrcRow { const char* id; Source s; };
Source Src(UINT w, UINT h, double fps, bool hdr, double bpp, bool ten) { Source s; s.w = w; s.h = h; s.fps = fps; s.hdr = hdr; s.bppEq = bpp; s.tenBit = ten; return s; }
const SrcRow kSrcs[] = { { "bd1080", Src(1920, 1040, 23.976, false, 0.5, false) }, { "web1080", Src(1920, 1080, 23.976, false, 0.12, false) },
    { "p60", Src(1920, 1080, 59.94, false, 0.3, false) }, { "uhd", Src(3840, 1608, 23.976, false, 0.45, false) },
    { "hdr4k", Src(3840, 2160, 23.976, true, 0.4, true) }, { "sd480", Src(720, 480, 29.97, false, 0.3, false) },
    { "ten1080", Src(1920, 1080, 23.976, false, 0.3, true) } };
struct DispRow { const char* id; Display d; };
Display Disp(double hz, UINT w, UINT h, bool hdr, bool vrr, bool battery)
{
    Display d; d.name = L"grid"; d.refreshHz = hz; d.width = w; d.height = h; d.hdr = hdr; d.vrr = vrr; d.fullscreen = vrr; d.battery = battery; return d;
}
const DispRow kDisps[] = { { "4k240", Disp(239.96, 3840, 2160, false, false, false) }, { "4k240vrr", Disp(239.96, 3840, 2160, false, true, false) },
    { "4k240hdr", Disp(239.96, 3840, 2160, true, false, false) }, { "1440p144", Disp(144.0, 2560, 1440, false, false, false) },
    { "1080p60", Disp(60.0, 1920, 1080, false, false, false) }, { "4k120", Disp(119.88, 3840, 2160, false, false, false) },
    { "4k240bat", Disp(239.96, 3840, 2160, false, false, true) } };
struct CeilRow { const char* id; Caps core; };
const CeilRow kCeils[] = { { "c16", {} }, { "c8", CapsOf(0) } };   // today's core; an older core (no VFG16 / PUSHFLOW16)
struct VarRow { const char* id; void (*apply)(Settings&); };
const VarRow kVars[] = {
    { "nrLegacyAuto", [](Settings& s) { s.cleanUp = kAuto; } }, { "nrAuto", [](Settings& s) { s.cleanUp = kNrAuto; } },
    { "nrCustom", [](Settings& s) { s.cleanUp = kNrCustom; } }, { "debandOn", [](Settings& s) { s.deband = 1; } },
    { "debandOff", [](Settings& s) { s.deband = kOff; } }, { "sharperOff", [](Settings& s) { s.sharper = kOff; } },
    { "sharper2", [](Settings& s) { s.sharper = 2; } }, { "fgHigh", [](Settings& s) { s.fgQuality = FgQuality::High; } },
    { "smoother4", [](Settings& s) { s.smoother = 4; } }, { "hdrOff", [](Settings& s) { s.sdrToHdr = kOff; } },
    { "hdrRtx", [](Settings& s) { s.hdrMethod = HdrMethod::Rtx; } }, { "batterySame", [](Settings& s) { s.onBattery = BatteryMode::Same; } },
    { "styleStream", [](Settings& s) { s.vsrStyle = VsrStyle::Streaming; } } };

std::string Line(const std::string& id, const Choice& r)
{
    char fg[64] = "off", sr[64] = "off", db[16] = "0", hdr[16] = "0", am[16] = "", nr[16] = "";
    if (r.nr && r.nrAuto) std::snprintf(nr, sizeof nr, " z%d", r.nrDials.size);   // NR Auto's work size (the NR size rung)
    if (r.multiplier >= 2) std::snprintf(fg, sizeof fg, "%s x%d q%d", Narrow(FgMethodLabel(r.fgMethod)).c_str(), r.multiplier, r.fgQuality);
    if (r.animeModel >= 0) std::snprintf(am, sizeof am, " m%d", r.animeModel);
    if (r.sr) std::snprintf(sr, sizeof sr, "%s L%d%s s%d%s", Narrow(UpscalerStr(r.srMethod)).c_str(), r.srLevel, r.artifactReduction ? " AR" : "", r.srFamily, am);
    if (r.deband) std::snprintf(db, sizeof db, "1 s%d", r.debandStrength);
    if (r.hdr) std::snprintf(hdr, sizeof hdr, "1 %s", r.hdrItm ? "itm" : "rtx");
    char b[400];
    std::snprintf(b, sizeof b, "%s | %s | %s %ux%u | NR %d%s | DB %s | HDR %s | TM %d | GF %d\n", id.c_str(), fg, sr, r.outW, r.outH, int(r.nr), nr, db, hdr,
        int(r.coreToneMap), int(r.guardFlow));
    return b;
}

// one invariant: violations over the grid, the first violating row
struct Inv { const char* rule; int rows = 0; std::vector<std::string> bad; };
// Known violations, each a finding reported to the orchestrator (never a rule bent to fit): the check wants exactly these
// rows, so a new violation fails and so does a fix (then the row leaves this list). Empty since A2b: the two r7.noStep
// rows (RTX 40, 59.94 fps drawn content, 4K 240 Hz HDR, Prefer visuals) came from Decide's deband and hold guards testing
// the FG choice at RTX VSR level 4 while the Visuals VSR / VFG-tier step-down set the final plan; both now test PlanFg.
const std::map<std::string, std::vector<std::string>> kKnown = {};
// wire.def: a pin at a shared-bit target's def compares as Auto (core_wire.h Slice), right only while Auto never resolves such a
// row off its def (rows whose def is a legal pin word: an impl row's def 0 is no pin, so a policy value there is no violation); the first row Decide moved off its def under Auto, else -1. If it fires, Slice needs the hosts' per-row pins.
int AutoOffDef(const Settings& s, const wire::Values& got)
{
    int pin[wire::kRowCount];
    wire::Resolve(s, pin);
    for (int i = 0; i < wire::kRowCount; ++i)
        for (int k = 0; pin[i] == wire::kUnset && k < wire::kRows[i].nTargets; ++k)
            if (wire::Legal(wire::kRows[i], int(wire::kRows[i].targets[k].def)) && got.v[i] != wire::kUnset && got.v[i] != wire::kRows[i].targets[k].def) return i;
    return -1;
}
struct Grid {
    std::map<std::string, Inv> inv;
    std::string text;
    void Expect(const char* key, const char* rule, bool applies, bool ok, const std::string& id)
    {
        Inv& v = inv[key]; v.rule = rule;
        if (!applies) return;
        ++v.rows;
        if (!ok) v.bad.push_back(id);
    }
    void Row(const std::string& id, const Settings& s, const Source& src, const Display& d, Gpu g, const Caps& core)
    {
        g.core = core;
        Costs c; c.card = CardFactor(g.name, g.family);
        const Choice r = Decide(s, src, d, c, g);
        text += Line(id, r);
        const bool fg = r.multiplier >= 2, autoM = s.smoother == kAuto, light = d.battery && s.onBattery == BatteryMode::Light;
        const double fps = src.fps;
        // rule 1: output fits the display (fps x M <= refresh x 1.02); the budget is the source interval x 0.85; the plan's
        // predicted cost fits it; M within the method's ceiling, the method available on this GPU
        Expect("r1.fit", "rule 1: Auto multiplier: fps x M <= refresh x 1.02", autoM && fg, fps * r.multiplier <= d.refreshHz * 1.02 + 1e-9, id);
        Expect("r1.budget", "rule 1: budget = source interval x 0.85", true, std::fabs(r.budgetMs - 1000.0 / fps * 0.85) < 1e-6, id);
        Expect("r1.cost", "rule 1: an Auto plan with frame generation fits its budget", autoM && fg && !light, r.predictedMs <= r.budgetMs + 1e-6, id);
        const int ceilM = r.fgMethod == FgMethod::Vfg ? (g.nativeVfg() ? core.vfg : std::min(core.vfg, 8)) : r.fgMethod == FgMethod::PushFlow ? core.pushFlow : 6;
        Expect("r1.ceiling", "rule 1: M within the method's ceiling (the row's core)", fg, r.multiplier <= ceilM, id);
        Expect("r1.avail", "rule 1: the method is available on this GPU", fg, g.has(CapOf(r.fgMethod)), id);
        // rule 2: the High upgrade never gives up a multiplier step (Prefer smoothness: the ladder the rule was written for;
        // Prefer visuals trades multiplier for VFG High by the user's 12-02 choice, PushMpcAuto.h Decide)
        if (autoM && s.fgQuality == FgQuality::Auto && s.preset == "smoothness" && fg) {
            Settings m = s; m.fgQuality = FgQuality::Medium;
            const int m0 = Decide(m, src, d, c, g).multiplier;
            Expect("r2.noStep", "rule 2 (Smoothness): Auto quality never a lower M than the base quality pinned", true, r.multiplier >= m0, id + " M " + std::to_string(r.multiplier) + " vs " + std::to_string(m0));
        }
        // rule 3: frame generation is never lowered to raise VSR (Smoothness): Auto's VSR level gives the M of VSR pinned at 1
        if (autoM && s.sharper == kAuto && s.preset == "smoothness" && r.sr && !r.artifactReduction) {
            Settings m = s; m.sharper = 1;
            const int m0 = Decide(m, src, d, c, g).multiplier;
            Expect("r3.vsrLast", "rule 3 (Smoothness): Auto VSR level never lowers M against VSR level 1", true, r.multiplier >= m0, id + " M " + std::to_string(r.multiplier) + " vs " + std::to_string(m0));
        }
        // what runs makes a plan cheaper or steadier: it never takes a multiplier away (RTX VSR's takeover from the anime upscaler, cost code 1, is dearer: not a row)
        if (autoM) for (const Running& run : { Running{ -1, int(FgMethod::Vfg), 2, 2 }, Running{ -1, int(FgMethod::Vfg), 1, 2, true }, Running{ -1, int(FgMethod::Dlssg), 0, 2 }, Running{ -1, int(FgMethod::PushFlow), 1, 2 }, Running{ -1, 0, -1, 0, false, 0, 2 } })
            for (double load : { 1.0, 1.3, 1.8 }) {
                Costs l = c; l.card *= load; const int with = Decide(s, src, d, l, g, run).multiplier, without = Decide(s, src, d, l, g).multiplier;
                Expect("run.keeps", "what runs never lowers Auto's multiplier", true, with >= without, id + " M " + std::to_string(with) + " vs " + std::to_string(without) + " running " + std::to_string(run.fgRunningMethod) + " q" + std::to_string(run.fgRunningQ) + " load " + std::to_string(load));
            }
        // ruling S8c-1: the FG ladder's half (word cap = the next lower k, no latch), its first tick through the real step, keeps the running tiers
        CoreIn hin; hin.display = &d; hin.visW = src.w; hin.visH = src.h;
        // S10 (DR-L2): also with the cost grown since the plan (x1.6, the S8c probe's mixed view): the NR size neither rises nor falls
        if (const PushCoreSettings cur = ToCore<PushCoreSettings>(s, r, hin); autoM && fg && LadderNextLowerMult(int(cur.multiplier), int(PlanOf(r))) >= 2) for (double load : { 1.0, 1.6 }) {
            step::PlanState st; const step::PlanFacts f{ 1000, 1000.0, LadderPos{ 0, false, true }, LadderNextLowerMult(int(cur.multiplier), int(PlanOf(r))), 0, false, 0, false, false, false, 0, true, cur.fgBackend, false, cur };
            Costs l = c; l.card *= load; const Choice o = step::PlanTick(st, f, { s, src, d, l, g, WalkPolicy(policy::Resolve(s.preset)) }).choice;
            Settings h = s; h.autoCap = st.capRead.resolved; const PushCoreSettings n = ToCore<PushCoreSettings>(h, o, hin);
            const std::string what = id + (load > 1.0 ? " x1.6" : "") + " k" + std::to_string(cur.multiplier) + "->" + std::to_string(n.multiplier) + " fg " + std::to_string(cur.fgBackend) + "->" + std::to_string(n.fgBackend) + " nr " + std::to_string(cur.nrSize) + "->" + std::to_string(n.nrSize);
            Expect("half.method", "the FG ladder's half re-plans at the running FG method", load == 1.0, n.fgBackend == cur.fgBackend, what);
            Expect("half.nrSize", "the FG ladder's half re-plans at the running NR size", cur.nr && n.nr, n.nrSize == cur.nrSize, what);
        }
        // CAD-6 (0 -> 1 seen cadence): one seen cadence (it is the stream's fps: StepTracker::Plan = min(seen)) asks the core what none asks
        // (ToCore's multiplier and plan by AskMultOf; built too), so a new stream's first sustained cadence is no swap
        { Source one = src; one.cad[0] = fps; one.nCad = 1; const Choice o = Decide(s, one, d, c, g); struct { uint32_t multiplier, plan; } a{}, b{}; AskMultOf(a, r, core.Max()); AskMultOf(b, o, core.Max());
          Expect("cad.sameAsk", "CAD-6: one seen cadence (= fps) asks what no seen cadence asks", true, SameAsk(a, b) && r.built == o.built,
                 id + " " + Narrow(FgMethodLabel(r.fgMethod)) + " x" + std::to_string(r.multiplier) + " b" + std::to_string(r.built) + " vs " + Narrow(FgMethodLabel(o.fgMethod)) + " x" + std::to_string(o.multiplier) + " b" + std::to_string(o.built)); }
        // rule 4: a source already at the output size gets no artifact reduction from Auto
        const bool atScreen = std::min(double(d.width) / src.w, double(d.height) / src.h) <= 1.05;
        Expect("r4.noAR", "rule 4: Auto: a source at the screen size gets no VSR / artifact reduction", s.sharper == kAuto && s.target == UpscaleTarget::Screen && atScreen, !r.sr, id);
        // rule 5: Neural Rendering never chosen by the general Auto (on only with NR's own drop-down: Custom or NR Auto)
        Expect("r5.nr", "rule 5: NR on only when the user picked Custom or NR's own Auto", true, r.nr ? s.cleanUp == kNrCustom || s.cleanUp == kNrAuto : true, id);
        // rule 6: SDR to HDR Auto on exactly when Windows HDR is on and the source is SDR
        Expect("r6.hdr", "rule 6: SDR to HDR Auto on iff Windows HDR on and SDR source", s.sdrToHdr == kAuto, r.hdr == (d.hdr && !src.hdr), id);
        // rule 7: deband never on 10-bit or HDR; Auto's deband never costs a frame generation step
        Expect("r7.bits", "rule 7: no deband on 10-bit or HDR", src.hdr || src.tenBit, !r.deband, id);
        Expect("wire.def", "Auto never resolves a shared-bit row off its def (else Slice's at-def = Auto is wrong)", true, AutoOffDef(s, r.wire) < 0, id);
        if (r.deband && s.deband == kAuto) {
            Settings m = s; m.deband = kOff;
            const int m0 = Decide(m, src, d, c, g).multiplier;
            Expect("r7.noStep", "rule 7: Auto deband never lowers M against deband Off", true, r.multiplier >= m0, id + " M " + std::to_string(r.multiplier) + " vs " + std::to_string(m0));
        }
        // upscaler against frame generation, one rule (methods.h GivesWay): a better upscaler gives way only where that buys frame generation (Visuals: to have
        // any; Smoothness: any step), and then it does; a late plan gives way to one that fits, else to a cheaper one. Reach: the multiplier that fits; 0 = the upscaler alone is too slow. Auto's anime upscaler stays in Visuals
        if (s.upscaler == Upscaler::Auto && r.sr) {
            const int most = s.preset == "visuals" ? 2 : 99;
            auto reach = [&](const Choice& p) { return std::min(most, p.predictedMs <= p.budgetMs + 1e-6 ? p.multiplier : p.multiplier >= 2 ? 1 : 0); };
            const int now = reach(r); bool before = r.animeModel < 0;
            for (const UpRank& k : kUpRanks) {   // Auto's own list, after the anime upscaler; one that gives way by its levels ends it. Its order and content: the table
                const Upscaler u = k.v;
                if (u == Upscaler::Anime || !g.has(UpRowOf(u).cap) || (k.only && !(FamilyRow(g.family).*k.only))) continue;
                Settings m = s; m.upscaler = u; before = before && u != r.srMethod;
                const Choice o = Decide(m, src, d, c, g); const int other = reach(o); const std::string what = id + " " + std::to_string(now) + " vs " + std::to_string(other) + " with " + Narrow(UpscalerStr(u));
                const bool isLate = r.predictedMs > r.budgetMs + 1e-6, late = isLate && o.predictedMs > o.budgetMs + 1e-6;
                Expect("up.fits", "an upscaler whose plan is late never runs where another one's fits", isLate, late || o.multiplier < r.multiplier, what);
                Expect("up.late", "where neither plan fits the budget, the cheaper upscaler runs", late && now == other, r.predictedMs <= o.predictedMs + 1e-9, what);
                Expect("up.first", "the upscaler gives way before frame generation (Visuals: to have any; Smoothness: any step)", most > 2 || r.animeModel < 0, now >= other, what);
                Expect("up.only", "a better upscaler gives way only where that buys frame generation", before && !late, now > other, what);
                if (k.levels) break;
            }
        }
        {   // Auto's NIS reaches the core unsharpened, a pinned sharpness as pinned (the hosts' one translation, the core's own reading of it)
            auto sent = [&](const Settings& q) {
                CoreIn in; in.display = &d; in.visW = src.w; in.visH = src.h; const PushCoreSettings p = ToCore<PushCoreSettings>(q, Decide(q, src, d, c, g), in);
                return p.srMethod == PUSHCORE_SR_METHOD_NIS ? int(pushmpc::eabi::Resolve(p, pushmpc::eabi::MayOf(p), false, true).nisSharpness) : -1; };
            Settings m = s; m.upscalerSharpness = 40;
            const bool nis = s.upscaler == Upscaler::Auto && r.sr && r.srMethod == Upscaler::Nis;
            Expect("up.plain", "Auto runs NIS without sharpening; a pinned sharpness wins", nis, !nis || (sent(s) == 0 && sent(m) == 40), id);
        }
        // rule 8: VSR style Auto: High bitrate where its files are there, else Standard; never Streaming
        Expect("r8.style", "rule 8: Auto VSR style = High bitrate with the files, else Standard; never Streaming",
               s.vsrStyle == VsrStyle::Auto && r.sr && !r.artifactReduction && r.srMethod == Upscaler::Rtx,
               r.srFamily == int(g.has(kCapVsrFamilies) ? VsrStyle::HighBitrate : VsrStyle::Standard), id);
        Expect("r8.noStream", "rule 8: Auto never runs the Streaming style", s.vsrStyle == VsrStyle::Auto, r.srFamily != int(VsrStyle::Streaming), id);
        // battery Light (Decide's battery block): 2x, VSR level 2 at most, no NR / deband, no optical-flow guard
        Expect("bat.light", "battery Light: M <= 2, VSR level <= 2, no NR, no deband, no guard flow", light,
               r.multiplier <= 2 && r.srLevel <= 2 && !r.nr && !r.deband && !r.guardFlow, id);
        // NR priority (user 12-07, user-nr-preset / user-avoid-fg-stepdowns): Visuals never lowers NR Auto's work size;
        // Performance lowers it before any frame generation multiplier step (never a lower M than NR at its smallest size,
        // i.e. the engine-default Realtime size that NR Custom runs) and only to keep a step (else the Visuals size)
        const bool nrAutoOn = r.nr && r.nrAuto && s.cleanUp == kNrAuto;
        Expect("nr.visKeep", "NR priority Visuals: Auto never lowers NR's work size", nrAutoOn && s.nrPriority == NrPriority::Visuals,
               r.nrDials.size == NrPresetDials(s.nrPreset).size, id);
        if (nrAutoOn && s.nrPriority == NrPriority::Performance && autoM) {
            Settings m = s; m.cleanUp = kNrCustom;
            const Choice o = Decide(m, src, d, c, g);
            const int m0 = o.multiplier;
            Expect("nr.perfFirst", "NR priority Performance: NR size steps down before FG quality or multiplier (LAD1 order)", true,
                   r.multiplier > m0 || (r.multiplier == m0 && (m0 < 2 || (r.fgMethod == o.fgMethod && r.fgQuality == o.fgQuality))),
                   id + " M " + std::to_string(r.multiplier) + " q" + std::to_string(r.fgQuality) + " vs " + std::to_string(m0) + " q" + std::to_string(o.fgQuality) + " at the smallest NR size");
        }
        // nr.perfMin (directional, LAD-NR2; pinned multipliers too): Performance's size is below the Visuals-priority (preset) size
        // only where that buys what the Visuals plan lacks: a higher M, or the same M (2x+) with a better FG by the code's one
        // order (method: earlier in FgOrder; quality: TiersOf's upgrade > base > fallback), final values. Then r differs from v, so
        // "the largest size that does it" holds where the step above is the preset size; the 1440p -> 1080p box step is not
        // reachable (no Decide input pins NR at 1440p): rows at the box are counted (nr.perfMin.box); auto_test's "takes the
        // largest size" row is that step's end-to-end check
        if (nrAutoOn && s.nrPriority == NrPriority::Performance && r.nrDials.size != NrPresetDials(s.nrPreset).size) {
            Settings m = s; m.nrPriority = NrPriority::Visuals;
            const Choice v = Decide(m, src, d, c, g);
            const auto order = FgOrder(g, c);
            auto rank = [&](const Choice& x) {
                const Tiers t = TiersOf(x.fgMethod, FgQuality::Auto, g);
                return int(order.end() - std::find(order.begin(), order.end(), x.fgMethod)) * 4 + (x.fgQuality == t.upgrade ? 3 : x.fgQuality == t.base ? 2 : x.fgQuality == t.fallback ? 1 : 0);
            };
            Expect("nr.perfMin", "NR priority Performance: NR size lowered only for a higher M or, at the same M, a better FG (FgOrder, TiersOf)", true,
                   r.multiplier > v.multiplier || (r.multiplier == v.multiplier && r.multiplier >= 2 && rank(r) > rank(v)),
                   id + " z" + std::to_string(r.nrDials.size) + " " + Narrow(FgMethodLabel(r.fgMethod)) + " x" + std::to_string(r.multiplier) + " q" + std::to_string(r.fgQuality) +
                   " vs " + Narrow(FgMethodLabel(v.fgMethod)) + " x" + std::to_string(v.multiplier) + " q" + std::to_string(v.fgQuality) + " at the preset size");
            Expect("nr.perfMin.box", "(count only) NR Performance at the 1080p box: the step above (1440p) is not checkable here", r.nrDials.size == kNrSizeRealtime, true, id);
        }
        // battery Light drops NR, so NR must not shape the FG plan there (B2M finding 1): the FG method / multiplier / quality
        // of the same plan with NR Off
        if (light && (s.cleanUp == kNrCustom || s.cleanUp == kNrAuto)) {
            Settings m = s; m.cleanUp = kOff;
            const Choice o = Decide(m, src, d, c, g);
            Expect("nr.batFg", "battery Light: NR (dropped) does not change the FG plan", true,
                   r.multiplier == o.multiplier && (r.multiplier < 2 || (r.fgMethod == o.fgMethod && r.fgQuality == o.fgQuality)), id);
        }
    }
};
}  // namespace

LOGIC_MODULE(plan) {
    {   // the wire.def instrument: Auto's own Values pass; the first def row moved off its def under Auto is named
        int at = 0;
        while (at < wire::kRowCount && (wire::kRows[at].nTargets == 0 || !wire::Legal(wire::kRows[at], int(wire::kRows[at].targets[0].def)))) ++at;
        wire::Values off;
        if (at < wire::kRowCount) off.v[at] = int(wire::kRows[at].targets[0].def) + 1;
        CHECK(AutoOffDef(Settings{}, wire::Values{}) == -1 && at < wire::kRowCount && AutoOffDef(Settings{}, off) == at);
    }
    {   // a low-bitrate source takes a ranked model's DS variant (the table's "<label> DS" row), else the model itself, at the pick and the lightest
        int withDs = 0;
        for (const int b : kAnimeSrRank) {
            double learned[kAnimeSrModels]; std::fill(learned, learned + kAnimeSrModels, 1e3); learned[b] = 0.01;   // only b fits; DVD size: all allowed
            int want = b; for (int j = 0; j < kAnimeSrModels; ++j) if (std::wstring(AnimeSrModel(j).label) == std::wstring(AnimeSrModel(b).label) + L" DS") want = j, ++withDs;
            CHECK(PickAnimeSr(720, 480, 1440, 960, 24.0, true, 1.0, learned, -1).model == want && LightestAnimeSr(720, 480, 1440, 960, 24.0, true, 1.0, learned).model == want);
        }
        CHECK(withDs == 2);   // C4F16 and C4F32
    }
    {   // DLSS SR counts its own cost, not RTX VSR's; from NIS to a better upscaler is an upgrade, the way back and RTX VSR's own steps are not
        Costs c; const double own = VsrCost(c, 1, false, 1.0, 0, Upscaler::Dlss, 0); c.vsrScale = 3;
        CHECK(own > 0 && VsrCost(c, 1, false, 1.0, 0, Upscaler::Dlss, 0) == own && own != VsrCost(c, 1, false, 1.0, 0, Upscaler::Rtx, 0) / 3);
        const uint32_t fsr = CoreSrMethod(Upscaler::Fsr), nis = CoreSrMethod(Upscaler::Nis);
        CHECK(LeavesLastResort(nis, fsr) && !LeavesLastResort(fsr, nis) && !LeavesLastResort(nis, nis) && !LeavesLastResort(0, fsr));
        // a kept upscaler (the filter's holds) takes its own sharpness along: Auto's NIS 0, any other and a picked NIS the engine's, a pinned one everywhere
        auto sharp = [](int pin, Upscaler asked, Upscaler runs) {
            Settings s; s.upscalerSharpness = pin; s.upscaler = asked; Choice x; x.sr = true; x.srMethod = runs == Upscaler::Nis ? Upscaler::Fsr : Upscaler::Nis; ChooseSharpness(s, x);
            x.srMethod = runs; ChooseSharpness(s, x); PushCoreSettings p{}; wire::Fill(p, x.wire.v); return p.extMask & PUSHCORE_EXT_NIS_SHARP ? int(p.nisSharpness) : -1; };
        CHECK(sharp(kAuto, Upscaler::Auto, Upscaler::Nis) == 0 && sharp(kAuto, Upscaler::Auto, Upscaler::Fsr) == -1 && sharp(kAuto, Upscaler::Nis, Upscaler::Nis) == -1 && sharp(40, Upscaler::Auto, Upscaler::Nis) == 40);
    }
    Grid grid;
    for (const auto& gr : kGpus) {
        const Gpu g = MakeGpu(gr);
        for (int si : gr.in.srcs) for (int di : gr.in.disps) for (int p = 0; p < 2; ++p) for (int cls : gr.in.classes) for (int ci : gr.in.ceils) {
            const auto& sr = kSrcs[si]; const auto& dr = kDisps[di]; const auto& cr = kCeils[ci];
            Settings s; s.preset = p ? "smoothness" : "visuals";
            Source src = sr.s; src.contentClass = cls; src.contentConf = cls ? 0.9f : 0.0f;
            grid.Row(std::string(gr.id) + "/" + sr.id + "/" + dr.id + (p ? "/smo/" : "/vis/") + std::to_string(cls) + "/" + cr.id, s, src, dr.d, g, cr.core);
        }
    }
    // S13 (P1's rest, AUDIT-21 F2): a Visuals user on a broken policy file gets exactly built-in Visuals' picks: a Prefer visuals copy with a
    // limit on a choice type (rejected), installed as a user file, plans every main-grid Visuals row as "visuals" does (Line text)
    {
        std::string bad; for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == "visuals") bad = f.bytes;
        for (const auto& [a, z] : { std::pair<std::string, std::string>{ "\"id\": \"visuals\"", "\"id\": \"s13v\"" }, { "\"readOnly\": true", "\"readOnly\": false" }, { "\"limits\": []", "\"limits\": [{\"type\": \"fg.method\", \"ceiling\": 0, \"floor\": 1}]" } }) bad.replace(bad.rfind(a), a.size(), z);
        policy::Install(policy::Build({ { "s13v", bad } }));
        int rows = 0, differ = 0;
        for (const auto& gr : kGpus) for (int si : gr.in.srcs) for (int di : gr.in.disps) for (int cls : gr.in.classes) for (int ci : gr.in.ceils) {
            Settings s; Source src = kSrcs[si].s; src.contentClass = cls; src.contentConf = cls ? 0.9f : 0.0f;
            Gpu g = MakeGpu(gr); g.core = kCeils[ci].core; Costs c; c.card = CardFactor(g.name, g.family);
            s.preset = "visuals"; const std::string want = Line("", Decide(s, src, kDisps[di].d, c, g));
            s.preset = "s13v"; ++rows; differ += Line("", Decide(s, src, kDisps[di].d, c, g)) != want;
        }
        policy::Install(policy::Build({}));
        if (differ || !rows) std::printf("  plan S13 broken Visuals file: %d of %d rows differ\n", differ, rows);
        CHECK(rows > 0 && differ == 0);
    }
    // S24 (P5): the anime-vs-frame-generation answer and the kept-upscaler note name the preset from its data: user copies of both built-ins
    // under their own names say so on every drawn grid row the built-ins do; prints the bridge's old answer (Visuals compare) vs the new
    {
        auto copy = [](const char* id, const char* name, const char* to, const char* toName) {
            std::string b; for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == id) b = f.bytes;
            for (const auto& [a, z] : { std::pair<std::string, std::string>{ std::format("\"id\": \"{}\"", id), std::format("\"id\": \"{}\"", to) },
                 { std::format("\"name\": \"{}\"", name), std::format("\"name\": \"{}\"", toName) }, { "\"readOnly\": true", "\"readOnly\": false" } }) b.replace(b.rfind(a), a.size(), z);
            return policy::File{ to, b }; };
        policy::Install(policy::Build({ copy("smoothness", "Prefer smoothness", "s24s", "S24 smooth"), copy("visuals", "Prefer visuals", "s24v", "S24 vis") }));
        const auto renamed = [](std::wstring t, std::wstring_view from, std::wstring_view to) { if (size_t at = t.find(from); at != std::wstring::npos) t.replace(at, from.size(), to); return t; };
        int rows = 0, kept = 0, notes = 0, bad = 0, moved[2] = {};
        std::wstring firstBad;
        const auto same = [&](const std::wstring& got, const std::wstring& want) { if (got != want && firstBad.empty()) firstBad = got; return int(got != want); };
        for (const auto& gr : kGpus) for (int si : gr.in.srcs) for (int di : gr.in.disps) for (int ci : gr.in.ceils) {
            Settings s; Source src = kSrcs[si].s; src.contentClass = 1; src.contentConf = 1.0f;
            Gpu g = MakeGpu(gr); g.core = kCeils[ci].core; Costs c; c.card = CardFactor(g.name, g.family); const Display& d = kDisps[di].d; ++rows;
            const auto plan = [&](const char* p) { s.preset = p; return Decide(s, src, d, c, g); };
            const auto step = [&](const char* p) { s.preset = p; return AnimeStepKept(s, src, d, c, g); };
            const std::wstring ks = step("smoothness"), ks2 = step("s24s");
            kept += !ks.empty(); bad += same(ks2, renamed(ks, L"Prefer smoothness keeps", L"S24 smooth keeps"));
            const Choice v = plan("visuals"), v2 = plan("s24v");
            const std::wstring nv = v.animeSrNote + v.sharperNote, nv2 = v2.animeSrNote + v2.sharperNote;
            notes += nv.find(L": Prefer visuals keeps ") != std::wstring::npos; bad += same(nv2, renamed(nv, L": Prefer visuals keeps ", L": S24 vis keeps "));
            for (int p = 0; p < 2; ++p) {   // the bridge before S24: an order query, then the user's plan against built-in Visuals'
                const char* id = p ? "smoothness" : "visuals";
                const Choice own = plan(id);
                const bool oldNo = !StartsBefore(policy::OrderOf(id), "upscale.anime", "fg.multiplier") && v.srMethod == Upscaler::Anime && own.srMethod != Upscaler::Anime && own.multiplier > v.multiplier;
                moved[p] += oldNo != !step(id).empty();
            }
        }
        policy::Install(policy::Build({}));
        std::printf("  plan S24 preset names: %d rows, %d anime steps kept, %d kept-upscaler notes, %d wrong; bridge answer moved vs the Visuals compare: visuals %d, smoothness %d\n",
                    rows, kept, notes, bad, moved[0], moved[1]);
        if (bad) std::printf("  plan S24 first wrong text: %ls\n", firstBad.c_str());
        CHECK(kept > 0 && notes > 0 && bad == 0);
    }
    // the settings sub-grid: each user setting a rule names, on a few GPUs, sources and displays (drawn content, today's core)
    const int subGpus[] = { 0, 2, 3, 4, 5, 9 };
    const int subSrcs[] = { 1, 4, 6 };
    const int subDisps[] = { 0, 2, 4, 6 };
    for (const auto& vr : kVars) for (int gi : subGpus) for (int si : subSrcs) for (int di : subDisps) {
        Settings s; vr.apply(s);
        Source src = kSrcs[si].s; src.contentClass = 1; src.contentConf = 0.9f;
        grid.Row(std::string(kGpus[gi].id) + "/" + kSrcs[si].id + "/" + kDisps[di].id + "/vis/1/c16/" + vr.id, s, src, kDisps[di].d, MakeGpu(kGpus[gi]), {});
    }
    // an upscaler picked on a card without it (DLSS SR: RTX VSR runs on an RTX card, FSR on a GTX): planned as what runs
    for (int gi : { 2, 4 }) { Settings s; s.upscaler = Upscaler::Dlss; grid.Row(std::string(kGpus[gi].id) + "/bd1080/4k240/vis/0/c16/upDlss", s, kSrcs[0].s, kDisps[0].d, MakeGpu(kGpus[gi]), {}); }
    // Prefer visuals' anime upscaler late where the next upscaler fits: by itself beside NR, and with a pinned 2x (up.fits)
    const GpuRow lateAnime = { "rx7800anime", kRdna3, L"RX 7800 XT", 1u << kCapAnimeSr }; Source drawn = kSrcs[0].s; drawn.contentClass = 1; drawn.contentConf = 0.9f;
    { Settings s; s.cleanUp = kNrCustom; grid.Row("rx7800anime/bd1080/1440p144/vis/1/c16/nrCustom", s, drawn, kDisps[3].d, MakeGpu(lateAnime), {}); }
    { Settings s; s.smoother = 2; grid.Row("rx7800anime/bd1080/4k240/vis/1/c16/smoother2", s, drawn, kDisps[0].d, MakeGpu(lateAnime), {}); }
    // the NR sub-grid (LAD-NR1): NR's own drop-down (Auto at each priority, Custom) on the GPUs with an NR runtime, live action
    // (NR Auto's presets run on it), both general presets, incl. the battery display
    // (LAD-NR2: + NR Auto Performance with a pinned 2x, the multiplier the size rung never moves)
    struct NrVar { const char* id; int mode; NrPriority pri; int smoother = kAuto; };
    const NrVar nrVars[] = { { "nrAutoVis", kNrAuto, NrPriority::Visuals }, { "nrAutoPerf", kNrAuto, NrPriority::Performance }, { "nrCustom", kNrCustom, NrPriority::Visuals },
                             { "nrAutoPerfM2", kNrAuto, NrPriority::Performance, 2 } };
    for (const auto& nv : nrVars) for (int gi : { 0, 1, 2, 3, 5, 6 }) for (int si : { 0, 2, 4 }) for (int di : { 0, 5, 3, 6 }) for (int p = 0; p < 2; ++p) {
        Settings s; s.preset = p ? "smoothness" : "visuals"; s.cleanUp = nv.mode; s.nrPriority = nv.pri; s.smoother = nv.smoother;
        Source src = kSrcs[si].s; src.contentClass = 3; src.contentConf = 0.9f;
        grid.Row(std::string(kGpus[gi].id) + "/" + kSrcs[si].id + "/" + kDisps[di].id + (p ? "/smo/3/c16/" : "/vis/3/c16/") + nv.id, s, src, kDisps[di].d, MakeGpu(kGpus[gi]), {});
    }
    // S10 (DR-L2): the NR size rung on the real Decide: Auto's tick at full, the cost grown x1.6 over the plan, taken code 5 (past deband):
    // NR Auto + Performance publishes an nr.size code (> 5) on some rows of this sub-grid, NR Auto + Visuals on none
    {
        int perf = 0, vis = 0;
        for (int pri = 0; pri < 2; ++pri) for (int gi : { 0, 1, 2, 3, 5, 6 }) for (int si : { 0, 2, 4 }) for (int di : { 0, 5, 3, 6 }) for (int p = 0; p < 2; ++p) {
            Settings s; s.preset = p ? "smoothness" : "visuals"; s.cleanUp = kNrAuto; s.nrPriority = pri ? NrPriority::Performance : NrPriority::Visuals;
            Source src = kSrcs[si].s; src.contentClass = 3; src.contentConf = 0.9f;
            const Display& d = kDisps[di].d; Gpu g = MakeGpu(kGpus[gi]); g.core = {};
            Costs c0; c0.card = CardFactor(g.name, g.family); Costs c = c0; c.card *= 1.6;
            const Choice run = Decide(s, src, d, c0, g);
            if (run.multiplier < 2 || !run.nr) continue;
            CoreIn in; in.display = &d; in.visW = src.w; in.visH = src.h; const PushCoreSettings cur = ToCore<PushCoreSettings>(s, run, in);
            step::PlanState st; const step::PlanFacts f{ 1000, 1000.0, LadderPos{ 0, false, false }, 0, 5, false, 0, false, false, false, 0, true, cur.fgBackend, false, cur };
            (pri ? perf : vis) += step::PlanTick(st, f, { s, src, d, c, g, WalkPolicy(policy::Resolve(s.preset)) }).costNext > 5;
        }
        if (perf == 0 || vis != 0) std::printf("  plan S10 nr.size rung on the real Decide: Performance rows publishing > 5: %d (want > 0), Visuals: %d (want 0)\n", perf, vis);
        CHECK(perf > 0 && vis == 0);
    }
    // S11: Decide's NR size steps are the data's nr.size levels (one parser): a types file whose second level is 720p (native "3"), read at
    // run time by the same parser, moves NR to 720p at code 6 (nr.size tier 1) on the real Decide; a level the parser cannot read fails
    // the parse with its reason (no silent clamp)
    {
        auto bytes = [](std::string_view id) { for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == id) return std::string(f.bytes); return std::string(); };
        auto withLevel = [&](const std::string& native) {
            std::string t = bytes("types"); const std::string a = "{\"id\": \"5\", \"native\": \"5\"}"; const size_t at = t.find(a);
            if (at != std::string::npos) t.replace(at, a.size(), "{\"id\": \"5\", \"native\": \"" + native + "\"}");
            return t; };
        int moved = 0, other = 0;
        for (int p = 0; p < 2; ++p) {
            const LadderOrder t720 = LadderOrderParse(withLevel("3"), bytes(p ? "smoothness" : "visuals"), policy::builtin::kBinaryVersion);
            for (int gi : { 0, 1, 2, 3, 5, 6 }) for (int si : { 0, 2, 4 }) for (int di : { 0, 5, 3, 6 }) {
                Settings s; s.preset = p ? "smoothness" : "visuals"; s.cleanUp = kNrAuto; s.nrPriority = NrPriority::Performance;
                Source src = kSrcs[si].s; src.contentClass = 3; src.contentConf = 0.9f;
                Gpu g = MakeGpu(kGpus[gi]); g.core = {}; Costs c; c.card = CardFactor(g.name, g.family); Running run; run.ladderUpCap = 6;
                const Choice a = Decide(s, src, kDisps[di].d, c, g, run), b = Decide(t720, s, src, kDisps[di].d, c, g, run);
                if (a.nrDials.size != b.nrDials.size) ++(b.nrDials.size == kNrSize720 ? moved : other);
            }
        }
        const LadderOrder bogus = LadderOrderParse(withLevel("bogus"), bytes("visuals"), policy::builtin::kBinaryVersion);
        const bool named = !bogus.ok && bogus.err.find("nr.size") != std::string::npos;
        if (moved == 0 || other || !named) std::printf("  plan S11 nr.size data: moved %d (want > 0), other %d (want 0), bogus ok %d (%s)\n", moved, other, int(bogus.ok), bogus.err.c_str());
        CHECK(moved > 0 && other == 0 && named);
    }
    // S11 walk rule: at the half only the order's half type moves. A test policy (data only) whose half is fg.method (its type made a live
    // frame-rate type, its block before fg.multiplier) lets the real Decide move the method at the half; the built-in holds the running one
    {
        auto bytes = [](std::string_view id) { for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == id) return std::string(f.bytes); return std::string(); };
        auto swap1 = [](std::string t, const std::string& a, const std::string& b, bool last = false) { const size_t at = last ? t.rfind(a) : t.find(a); if (at != std::string::npos) t.replace(at, a.size(), b); return t; };
        const std::string types = swap1(bytes("types"), "\"id\": \"fg.method\", \"kind\": \"choice\", \"onScreen\": \"picture\", \"reach\": \"swap\"", "\"id\": \"fg.method\", \"kind\": \"choice\", \"onScreen\": \"frameRate\", \"reach\": \"live\"");
        const std::string fm = "    {\"block\": \"fg.multiplier\"},\n";
        const LadderOrder half = LadderOrderParse(types, swap1(bytes("visuals"), fm, "    {\"block\": \"fg.method\"},\n" + fm, true), policy::builtin::kBinaryVersion);
        int moved = 0, rows = 0;
        for (int gi : { 0, 1, 2, 3, 5, 6 }) for (int si : { 0, 2, 4 }) for (int di : { 0, 5, 3, 6 }) {
            Settings s; Source src = kSrcs[si].s; Gpu g = MakeGpu(kGpus[gi]); Costs c; c.card = CardFactor(g.name, g.family);
            Running run; run.fgRunningMethod = int(FgMethod::PushFlow); run.fgRunningMult = 2; run.halfHold = true;
            const Choice a = Decide(s, src, kDisps[di].d, c, g, run), b = Decide(half, s, src, kDisps[di].d, c, g, run);
            rows += a.multiplier >= 2; moved += a.multiplier >= 2 && b.multiplier >= 2 && a.fgMethod != b.fgMethod;
        }
        if (!half.ok || half.half != "fg.method" || moved == 0) std::printf("  plan S11 walk rule: half policy ok %d half \"%s\" (%s); method moved at the half on %d of %d rows (want > 0)\n", int(half.ok), half.half.c_str(), half.err.c_str(), moved, rows);
        CHECK(half.ok && half.half == "fg.method" && moved > 0);
    }
    // CAD-4e: part B's outcome gate (LiveMax at the final method) through Decide: 24p + 30p seen, source as the filter feeds it (CAD-4f:
    // fps = StepTracker::Plan, cad = SeenFps), 4K 165 Hz fixed, VFG asked. Only native NVIDIA VFG keeps part B (the playing cadence: pacing.cpp's plan rows); every
    // other arm differs by one input, reaches its route and gets part A: built 0, and the multiplier of the same
    // input without seen cadences (at 165 Hz part B takes 4x, whole for both, and part A 5x). FSR FG (2x at most): pacing's LiveMax(Fsr) == 0
    struct GateArm { const char* id; uint32_t family; FgMethod method; Upscaler upscaler; int smoother; bool battery; bool partB; };
    const GateArm gateArms[] = {
        { "native VFG (RTX 50)", kRtx50, FgMethod::Vfg, Upscaler::Auto, kAuto, false, true },
        { "DirectML VFG (RTX 20)", kRtx20, FgMethod::Vfg, Upscaler::Auto, kAuto, false, false },
        { "Intel VSR route", kRtx50, FgMethod::Vfg, Upscaler::IntelVsr, kAuto, false, false },
        { "battery Light", kRtx50, FgMethod::Vfg, Upscaler::Auto, kAuto, true, false },
        { "pinned Smoother 8x", kRtx50, FgMethod::Vfg, Upscaler::Auto, 8, false, false },
    };
    for (const GateArm& arm : gateArms) {
        Gpu gpu = MakeGpu({ arm.id, arm.family, L"gate arm" });
        gpu.available |= 1u << kCapVfg;
        gpu.available |= 1u << kCapIvsr;
        Settings settings;
        settings.fgMethod = arm.method;
        settings.upscaler = arm.upscaler;
        settings.smoother = arm.smoother;
        Display display{ L"4K 165", 164.9, 3840, 2160, false };
        display.battery = arm.battery;
        StepTracker tracker;
        tracker.seen = { 41.7083, 1000.0 / 29.97 };
        Source source{ 1920, 1080, 1000.0 / tracker.Plan(1.0), false, 0.5 };
        source.nCad = SeenFps(tracker.seen.data(), tracker.seen.size(), 1.0, source.cad, 4);
        Costs fastCard;   // a card factor of 0.2: 5x at 30p fits the budget, so the method rule decides, not the budget
        fastCard.card = 0.2;
        const Choice r = Decide(settings, source, display, fastCard, gpu);
        const bool intelVsr = r.sr && r.srMethod == Upscaler::IntelVsr;
        const bool reached = r.fgMethod == arm.method && r.multiplier >= 2 && intelVsr == (arm.upscaler == Upscaler::IntelVsr);
        std::printf("  plan gate %-22s method %d %dx built %d, Intel VSR %d\n", arm.id, int(r.fgMethod), r.multiplier, r.built, int(intelVsr));
        CHECK(reached);
        CHECK((r.built > r.multiplier) == arm.partB);
        source.nCad = 0;
        CHECK((r.multiplier != Decide(settings, source, display, fastCard, gpu).multiplier) == arm.partB);
    }
    for (auto& [key, v] : grid.inv) {
        std::printf("  plan %-11s %5d rows, %zu violations  (%s)\n", key.c_str(), v.rows, v.bad.size(), v.rule);
        for (size_t i = 0; i < v.bad.size() && i < 5; ++i) std::printf("    %s %s\n", key.c_str(), v.bad[i].c_str());
        CHECK(v.rows > 0);   // an invariant no row exercises proves nothing
        const auto known = kKnown.find(key);
        CHECK(v.bad == (known == kKnown.end() ? std::vector<std::string>{} : known->second));
    }
    logic_test::Golden(lt_counts_, grid.text, __FILE__, "plan_grid", "PLAN_GRID_REF", __LINE__);
}
