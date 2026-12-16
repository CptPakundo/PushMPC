// Module "plan": the golden decision table of Auto's plan (architecture 3.2) and the invariants of the rules at the top of
// routes/dshow/src/PushMpcAuto.h, over one fixed scenario grid (GPU class x source x display x preset x content class x core
// ceilings, plus a settings sub-grid). Decide only (no GPU, no window); the registry only for the DLSS-G store rows, on a scratch root.
//   - The table: decisions only (method, multiplier, quality, upscaler and level, style, output size, NR, deband, SDR to
//     HDR, tone map), never costs or times. Golden (logic_test.h) compares it with the committed
//     plan_grid.ref.txt. A change of the plan shows as a diff; the brief names the rows it expects to change, and the new
//     table (plan_grid.out.txt next to logic_test.exe) is copied over the reference by hand.
//   - The invariants: each is one aggregate check over the whole grid (violations counted, the first row printed). Their
//     numbers come from the rule text (1.02, 0.85), not from the header's constants, so a changed constant trips them.
#include "logic_test.h"
#include "platform/store/own_root.h"
#include "../../logic/auto/step/plan.h"   // Decide and the Auto tick's plan step
#include "../../logic/auto/candidates.h"   // f04 H2b: an engine's row from its candidates
#include "../../logic/measure/step.h"
#include "../../routes/dshow/src/PushMpcPacing.h"   // SeenFps
#include "../../routes/dshow/src/PushMpcNrWire.h"
#include "gpu_cards.h"
#include "../../logic/settings/to_core.h"
#include "../../logic/settings/stored.h"   // a17a: the scenario rows' settings through the stored-value reader
#include "../../routes/dshow/src/PushMpcLearned.h"   // a17c: the rows' learned values by the store's own slot names
#include "../../engine/include/pushmpc/dlssg_route.h"   // c02: the DLSS-G backend chooser's own section
#include <fstream>
#include <filesystem>
#pragma comment(lib, "user32.lib")     // the Auto header's windows.h users
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#include <map>
#include <vector>

using namespace pm;

namespace {
std::string Narrow(const wchar_t* w) { std::string s; for (; *w; ++w) s += *w < 128 ? char(*w) : '?'; return s; }

// the inputs a card runs over (places in kSrcs, kDisps, the content classes, kCeils); a card with fewer is there for the upscaler rule alone (the upscale.method order, GivesWay): the smallest product
// of inputs that still takes every path through it that no other card takes (TESTS-1, 12-10: 60 and 18 of 588 rows each)
struct Inputs { std::vector<int> srcs{ 0, 1, 2, 3, 4, 5, 6 }, disps{ 0, 1, 2, 3, 4, 5, 6 }, classes{ 0, 1, 3 }, ceils{ 0, 1 }; };
struct GpuRow { const char* id; uint32_t family; const wchar_t* name; uint32_t more = 0; Inputs in{}; };   // more: capabilities beyond the family's below
const GpuRow kGpus[] = { { "rtx50", kRtx50, L"RTX 5090" }, { "rtx40", kRtx40, L"RTX 4070" }, { "rtx30", kRtx30, L"RTX 3060" },
    { "rtx20", kRtx20, L"RTX 2080", 1u << kCapDlssg }, { "gtx16", kGtx, L"GTX 1660 Ti", 1u << kCapXessSr | 1u << kCapHlxFsr4 },   // the DLSS-G port; both upscalers Auto weighs there
    { "rx9070", kRdna4, L"RX 9070 XT" }, { "rx7800", kRdna3, L"RX 7800 XT" },
    { "rx6800", kRdna2, L"RX 6800" }, { "rx5700", kRdna1, L"RX 5700" }, { "arc770", kIntel, L"Intel Arc A770" }, { "irisxe", kIntel, L"Intel Iris Xe" },
    { "arcb580", kIntel, L"Intel(R) Arc(TM) B580", 1u << kCapXessSr | 1u << kCapIvsr | 1u << kCapAnimeSr, { { 0, 1, 2, 4, 5 }, { 1, 3, 6 }, { 0, 1 }, { 0 } } },
    { "rx6800anime", kRdna2, L"RX 6800", 1u << kCapAnimeSr, { { 4, 5, 6 }, { 1, 3, 6 }, { 1 }, { 0 } } } };
Gpu MakeGpu(const GpuRow& r) { return test::Family(r.family, r.name, r.more); }   // the capabilities per family: schema/gpu.json "caps"
struct SrcRow { const char* id; Source s; };
Source Src(uint32_t w, uint32_t h, double fps, bool hdr, double bpp, bool ten) { Source s; s.w = w; s.h = h; s.fps = fps; s.hdr = hdr; s.bppEq = bpp; s.tenBit = ten; return s; }
const SrcRow kSrcs[] = { { "bd1080", Src(1920, 1040, 23.976, false, 0.5, false) }, { "web1080", Src(1920, 1080, 23.976, false, 0.12, false) },
    { "p60", Src(1920, 1080, 59.94, false, 0.3, false) }, { "uhd", Src(3840, 1608, 23.976, false, 0.45, false) },
    { "hdr4k", Src(3840, 2160, 23.976, true, 0.4, true) }, { "sd480", Src(720, 480, 29.97, false, 0.3, false) },
    { "ten1080", Src(1920, 1080, 23.976, false, 0.3, true) } };
struct DispRow { const char* id; Display d; };
Display Disp(double hz, uint32_t w, uint32_t h, bool hdr, bool vrr, bool battery)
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

// a17a (RULING A17-1): Decide scenarios as data, plan_scenarios.json beside the reference: one field table per input type (name -> setter),
// settings by their row name through the stored-value reader; a name or word no table takes counts as bad (the run fails)
// c02b: a word field names its words (count, name of index n): the reader hands the setter the word's index; an unknown word is not taken
template <class T> struct Field { const char* name; void (*set)(T&, const JValue&); int words = 0; std::string (*word)(int) = nullptr; };
const Field<Source> kSrcFields[] = { { "w", [](Source& s, const JValue& v) { s.w = uint32_t(v.n); } }, { "h", [](Source& s, const JValue& v) { s.h = uint32_t(v.n); } },
    { "fps", [](Source& s, const JValue& v) { s.fps = v.n; } }, { "hdr", [](Source& s, const JValue& v) { s.hdr = v.b; } }, { "bppEq", [](Source& s, const JValue& v) { s.bppEq = v.n; } },
    { "tenBit", [](Source& s, const JValue& v) { s.tenBit = v.b; } }, { "contentClass", [](Source& s, const JValue& v) { s.contentClass = int(v.n); } },
    { "contentConf", [](Source& s, const JValue& v) { s.contentConf = float(v.n); } }, { "repairMs", [](Source& s, const JValue& v) { s.route.repairMs = v.n; } },
    { "repairShare", [](Source& s, const JValue& v) { s.route.repairShare = v.n; } }, { "testMs", [](Source& s, const JValue& v) { s.route.testMs = v.n; } },
    { "composeMs", [](Source& s, const JValue& v) { s.route.composeMs = v.n; } }, { "composeShare", [](Source& s, const JValue& v) { s.route.composeShare = v.n; } },
    { "showChoice", [](Source& s, const JValue& v) { s.showChoice = int(v.n); } },   // c05q: the user's own mode for this show
    { "nrCut", [](Source& s, const JValue& v) { s.nrCut = int(v.n); } },   // c05q: the NR cut hold's state (NrCutHold)
    { "cad", [](Source& s, const JValue& v) { for (auto& c : v.a) if (s.nCad < std::size(s.cad)) s.cad[s.nCad++] = c.n; } },   // the seen cadences (a mixed-speed file), fps their fastest
    { "contentCg", [](Source& s, const JValue& v) { s.contentCg = v.b; } }, { "lineInCompose", [](Source& s, const JValue& v) { s.route.lineInCompose = v.b; } } };   // c05q: drawn as rendered 3D CG; the compose carried line art
const Field<Display> kDispFields[] = { { "refreshHz", [](Display& d, const JValue& v) { d.refreshHz = v.n; } }, { "width", [](Display& d, const JValue& v) { d.width = uint32_t(v.n); } },
    { "height", [](Display& d, const JValue& v) { d.height = uint32_t(v.n); } }, { "vrr", [](Display& d, const JValue& v) { d.vrr = v.b; } },
    { "fullscreen", [](Display& d, const JValue& v) { d.fullscreen = v.b; } }, { "hdr", [](Display& d, const JValue& v) { d.hdr = v.b; } },   // c05p (C05-8): Windows HDR decides the tone map
    { "battery", [](Display& d, const JValue& v) { d.battery = v.b; } } };   // c05p3 (C05-16): battery Light turns NR off
const Field<Costs> kCostFields[] = { { "card", [](Costs& c, const JValue& v) { c.card = v.n; } }, { "base4k", [](Costs& c, const JValue& v) { c.base4k = v.n; } }, { "pfBenched", [](Costs& c, const JValue& v) { c.pfBenched = v.b; } },
    { "pfFirst", [](Costs& c, const JValue& v) { for (size_t t = 0; t < v.a.size() && t < std::size(c.pfFirst); ++t) c.pfFirst[t] = v.a[t].n; } },
    { "pfNext", [](Costs& c, const JValue& v) { for (size_t t = 0; t < v.a.size() && t < std::size(c.pfNext); ++t) c.pfNext[t] = v.a[t].n; } },
    { "vfgMedium", [](Costs& c, const JValue& v) { for (size_t t = 0; t < v.a.size() && t < std::size(c.vfgMedium); ++t) c.vfgMedium[t] = v.a[t].n; } },   // c05p7: VFG's cost by multiplier
    { "vfgHigh", [](Costs& c, const JValue& v) { for (size_t t = 0; t < v.a.size() && t < std::size(c.vfgHigh); ++t) c.vfgHigh[t] = v.a[t].n; } },
    { "measuredCard", [](Costs& c, const JValue& v) { c.cardMeasured = v.b; } } };   // c04: asks for the speed test's card factor, applied after all cost fields (MeasuredCard)
// c04: the card factor from the speed test (ApplyMeasuredCard, as learned.cpp applies it before the learned values); asked for but not measured = not taken
int MeasuredCard(Costs& c) { if (!c.cardMeasured) return 0; c.cardMeasured = false; return !ApplyMeasuredCard(c); }
// a17b: Auto's runtime inputs (never stored); c02c (C02-2): one target for the Settings-side one (autoCap) and the Running ones (the ladder's upscaler cap)
struct RunIn { Settings s; Running r; };
const Field<RunIn> kRunFields[] = { { "autoCap", [](RunIn& x, const JValue& v) { x.s.autoCap = int(v.n); } }, { "ladderUpCap", [](RunIn& x, const JValue& v) { x.r.ladderUpCap = int(v.n); } },
    { "fgRunningMethod", [](RunIn& x, const JValue& v) { x.r.fgRunningMethod = int(v.n); } }, { "fgRunningQ", [](RunIn& x, const JValue& v) { x.r.fgRunningQ = int(v.n); } },
    { "fgRunningMult", [](RunIn& x, const JValue& v) { x.r.fgRunningMult = int(v.n); } }, { "rung2Loaded", [](RunIn& x, const JValue& v) { x.r.rung2Loaded = v.b; } },
    { "nrRunningSize", [](RunIn& x, const JValue& v) { x.r.nrRunningSize = int(v.n); } }, { "ladderFloor", [](RunIn& x, const JValue& v) { x.r.ladderFloor = int(v.n); } } };   // the running FG tier (P597), rung 2, cut guard and NR size
// a17b (RULING A17-4): the plan contract's result fields Line() does not print, one getter each (c02: an enum result also by its name)
template <class R> struct Out { const char* name; double (*get)(const R&); const wchar_t* (*word)(const R&) = nullptr; };
const Out<Choice> kOutFields[] = { { "grainRemoval", [](const Choice& r) { return double(r.grainRemoval); } },
    { "grainStrength", [](const Choice& r) { return double(r.grainStrength); } }, { "grainNote", [](const Choice& r) { return double(!r.grainNote.empty()); } },
    { "animation", [](const Choice& r) { return double(r.animation); } },
    { "cleanNote", [](const Choice& r) { return double(!r.cleanNote.empty()); }, [](const Choice& r) { return r.cleanNote.c_str(); } },   // c05q: Neural Rendering's note, by its words
    { "holdFlags", [](const Choice& r) { return double(r.holdFlags); } },   // c05q: the hold switches' flags word as pushcore gets it
    { "animMode", [](const Choice& r) { return double(r.animMode); } },   // c05q: the animation mode (0 Full, 1 Camera only, 2 Off)
    { "drawnCg", [](const Choice& r) { return double(r.drawnCg); } }, { "debandStrength", [](const Choice& r) { return double(r.debandStrength); } },
    { "toneMapNote", [](const Choice& r) { return double(!r.toneMapNote.empty()); }, [](const Choice& r) { return r.toneMapNote.c_str(); } }, { "stoppedAt", [](const Choice& r) { return double(!r.stoppedAt.empty()); }, [](const Choice& r) { return r.stoppedAt.c_str(); } },
    { "qualityNote", [](const Choice& r) { return double(!r.qualityNote.empty()); }, [](const Choice& r) { return r.qualityNote.c_str(); } },
    { "nrAuto", [](const Choice& r) { return double(r.nrAuto); } },
    // c02c (C02-1): the cost / budget and upscaler fields a contract row relates; fits = r1.cost's rule (predicted within the budget, 1e-6)
    { "fits", [](const Choice& r) { return double(r.predictedMs <= r.budgetMs + 1e-6); } }, { "predictedMs", [](const Choice& r) { return r.predictedMs; } },
    { "budgetMs", [](const Choice& r) { return r.budgetMs; } }, { "routeMs", [](const Choice& r) { return r.routeMs; } }, { "multiplier", [](const Choice& r) { return double(r.multiplier); } },
    { "fgMethod", [](const Choice& r) { return double(int(r.fgMethod)); } }, { "fgQuality", [](const Choice& r) { return double(r.fgQuality); } }, { "nr", [](const Choice& r) { return double(r.nr); } },
    { "coreToneMap", [](const Choice& r) { return double(r.coreToneMap); } }, { "sr", [](const Choice& r) { return double(r.sr); } }, { "srLevel", [](const Choice& r) { return double(r.srLevel); } },
    { "srMethod", [](const Choice& r) { return double(int(r.srMethod)); }, [](const Choice& r) { return UpscalerStr(r.srMethod); } }, { "animeModel", [](const Choice& r) { return double(r.animeModel); } },
    { "srFamily", [](const Choice& r) { return double(r.srFamily); } },   // c05p: the RTX VSR style (VsrStyle)
    { "note", [](const Choice& r) { return double(!r.animeSrNote.empty()); }, [](const Choice& r) { return r.animeSrNote.c_str(); } },   // c05p (C05-4): the anime upscaler's note
    { "deband", [](const Choice& r) { return double(r.deband); } }, { "debandNote", [](const Choice& r) { return double(!r.debandNote.empty()); }, [](const Choice& r) { return r.debandNote.c_str(); } }, { "graphMult", [](const Choice& r) { return double(GraphMultOf(r)); } },   // c05p (C05-9)
    // c05p3 (C05-16): Neural Rendering's plan: the preset whose dials pushcore gets (size apart; "none" unless NR runs an
    // Auto preset, since Choice.nrDials is set when off too; number: an Auto preset runs); the work size (the size rung / NR priority move it)
    { "nrDials", [](const Choice& r) { return double(r.nr && r.nrAuto); }, [](const Choice& r) -> const wchar_t* {
        for (int p = 0; r.nr && r.nrAuto && p < 4; ++p) if (NrDials d = NrPresetDials(NrPreset(p)); d.size = r.nrDials.size, d == r.nrDials) return NrPresetStr(NrPreset(p));
        return r.nr && r.nrAuto ? L"other" : L"none"; } },
    { "nrSize", [](const Choice& r) { return double(r.nrDials.size); } },
    { "nrCountedMs", [](const Choice& r) { return r.nrCountedMs; } }, { "outH", [](const Choice& r) { return double(r.outH); } },   // c05p3 (W4f): NR's counted cost, the size it works on
    // c05p4 (C05-22): the preset whose dials Choice.nrDials holds (size apart), on or off: Decide keeps NrAutoPick's dials on an off cell too
    { "nrDialsHeld", [](const Choice&) { return 1.0; }, [](const Choice& r) -> const wchar_t* {
        for (int p = 0; p < 4; ++p) if (NrDials d = NrPresetDials(NrPreset(p)); d.size = r.nrDials.size, d == r.nrDials) return NrPresetStr(NrPreset(p));
        return L"other"; } },
    { "nrCoreDials", [](const Choice& r) { return double(r.nrCoreDials); } },   // c05p6 (W3d): the core takes the preset's dials
    { "rung2Carried", [](const Choice& r) { return double(r.rung2Carried); } } };
// the Auto tick's plan step (pm::step::PlanTick) on the graph the row plans: the next cost code it publishes (P676, 0 = none)
const Out<step::PlanOut> kTickOut[] = { { "costNext", [](const step::PlanOut& r) { return double(r.costNext); } } };
// c02 (RULING A17-4, C02-4): the DLSS-G backend chooser's own table file dlssg_route.json: pmu::ChooseDlssgRoute is not part of Decide (the engine picks the
// backend per open from the stored per-backend records, core_graph.cpp), so Decide's inputs cannot express it. Inputs by flat field name.
using RouteIn = pmu::DlssgRouteInputs; using RouteOut = pmu::DlssgRouteChoice;
const Field<RouteIn> kRouteFields[] = { { "transfusionUsable", [](RouteIn& i, const JValue& v) { i.transfusionUsable = v.b; } }, { "portUsable", [](RouteIn& i, const JValue& v) { i.portUsable = v.b; } },
    { "portPassed", [](RouteIn& i, const JValue& v) { i.portPassed = v.b; } }, { "wantLite", [](RouteIn& i, const JValue& v) { i.wantLite = v.b; } },
    { "latch", [](RouteIn& i, const JValue& v) { i.latch = pmu::DlssgRoute(int(v.n)); }, 3, [](int r) { return Narrow(pmu::DlssgRouteName(pmu::DlssgRoute(r))); } },
    { "transfusion.runs", [](RouteIn& i, const JValue& v) { i.transfusion.runs = uint32_t(v.n); } }, { "transfusion.crashes", [](RouteIn& i, const JValue& v) { i.transfusion.crashes = uint32_t(v.n); } },
    { "transfusion.msPerGen", [](RouteIn& i, const JValue& v) { i.transfusion.msPerGen = v.n; } }, { "port.runs", [](RouteIn& i, const JValue& v) { i.port.runs = uint32_t(v.n); } },
    { "port.crashes", [](RouteIn& i, const JValue& v) { i.port.crashes = uint32_t(v.n); } }, { "port.msPerGen", [](RouteIn& i, const JValue& v) { i.port.msPerGen = v.n; } } };
const Out<RouteOut> kRouteOut[] = { { "route", [](const RouteOut& c) { return double(c.route); }, [](const RouteOut& c) { return pmu::DlssgRouteName(c.route); } },
    { "lite", [](const RouteOut& c) { return double(c.lite); } } };
const Field<Gpu> kGpuFields[] = { { "family", [](Gpu& g, const JValue& v) { g = MakeGpu({ "", uint32_t(v.n), g.name.c_str() }); }, int(std::size(gpu::kFamilies)), [](int f) { return std::string(gpu::kFamilies[f].id); } },
    { "name", [](Gpu& g, const JValue& v) { g.name.assign(v.s.begin(), v.s.end()); } }, { "oldCore", [](Gpu& g, const JValue& v) { if (v.b) g.core = CapsOf(0); } },
    { "nrDials", [](Gpu& g, const JValue& v) { g.nrDials = v.b; } },   // c05p6 (W3d): false = a core that takes no NR preset dials
    { "add", [](Gpu&, const JValue&) {} }, { "remove", [](Gpu&, const JValue&) {} }, { "reason", [](Gpu&, const JValue&) {} } };   // read after all gpu fields (GpuCaps)
// the row's capabilities by name (caps.h Cap, gpu_cards.h kCapNames; RULING A17-3): added, removed, and (c04) the self-test numbers pushcore puts in an
// available one's reason, read as GpuOf reads them (ReadMeasured); an unknown name or a reason for a capability the row's GPU does not have is not taken
int GpuCaps(Gpu& g, const JValue* gpu)
{
    if (!gpu) return 0;
    int bad = 0;
    const auto cap = [](const std::string& n) { for (auto& c : pm::test::kCapNames) if (n == c.name) return c.cap; return uint32_t(kCapCount); };
    const auto bits = [&](const char* k) { uint32_t m = 0; if (const JValue* v = gpu->get(k)) for (auto& n : v->a) if (const uint32_t c = cap(n.s); c < kCapCount) m |= 1u << c; else ++bad; return m; };
    g.available = (g.available | bits("add")) & ~bits("remove");
    if (const JValue* rs = gpu->get("reason")) {
        for (auto& [k, v] : rs->o) { const uint32_t c = cap(k); if (c >= kCapCount || !g.has(c)) ++bad; else g.reason[c].assign(v.s.begin(), v.s.end()); }
        ReadMeasured(g);
    }
    return bad;
}
template <class T, size_t N> int Fill(T& t, const JValue* o, const Field<T> (&fs)[N])
{
    int bad = 0;
    if (o) for (auto& [k, v] : o->o) {
        const auto f = std::find_if(std::begin(fs), std::end(fs), [&](const Field<T>& x) { return k == x.name; });
        int w = 0; while (f != std::end(fs) && w < f->words && f->word(w) != v.s) ++w;
        JValue n; n.n = w;
        if (f == std::end(fs) || (f->words && w == f->words)) ++bad; else f->set(t, f->words ? n : v);
    }
    return bad;
}
int FillSettings(Settings& s, const JValue* o)
{
    int bad = 0;
    if (o) for (auto& [k, v] : o->o) {
        int i = 0; while (i < settings::kCount && k != settings::kTable[i].field) ++i;
        const settings::Desc* d = i < settings::kCount ? &settings::kTable[i] : nullptr; const std::wstring w(v.s.begin(), v.s.end());
        if (!d || !(wire::FindWord(d->words, d->nWords, std::wstring_view(w)) || d->ranged || std::string_view(d->ctype) == "string")) { ++bad; continue; }
        settings::Visit(s, i, [&](auto& m) { stored::ReadValue(*d, stored::Value{ stored::Plain(*d, w) }, m, stored::kIni); });
    }
    return bad;
}
// c05q (RULING C05-32): a row's "vars": the grid's own setting variants (kVars) by id, over its settings; an empty list or an unknown id is not taken
int FillVars(Settings& s, const JValue* o)
{
    int bad = o && o->a.empty();
    if (o) for (const JValue& v : o->a) { const auto k = std::find_if(std::begin(kVars), std::end(kVars), [&](const VarRow& x) { return v.s == x.id; }); if (k == std::end(kVars)) ++bad; else k->apply(s); }
    return bad;
}
// a17c (RULING A17-7): learned values by the learned-cost store's own slot names (FgScale<key>, VsrScale, ...): the value and its learned flag
int FillLearned(Costs& c, const JValue* o)
{
    int bad = 0;
    if (o) for (auto& [k, v] : o->o) { int hit = 0; for (auto& s : learned::Slots(c)) if (s.name == std::wstring(k.begin(), k.end())) { *s.v = v.n; hit = 1; if (s.flag) *s.flag = true; } bad += !hit; }
    return bad;
}
// a17b / c02: one contract row's expect, each named result field against its number (an enum result: its name against a word); a row
// that expects nothing proves nothing; a top-level key the section does not take counts as not taken (a misspelled one never runs on defaults)
int UnknownKeys(const JValue& row, std::initializer_list<std::string_view> keys) { int n = 0; for (auto& [k, v] : row.o) n += std::find(keys.begin(), keys.end(), k) == keys.end(); return n; }
// c02c (RULING C02-7): the one operator table of the relation form: name, value count (0 = one or more), words (0 takes numbers, 1 either, 2 words only), the test over
// one condition (c05q C05-26: c = each value's comparison -1 / 0 / 1: got below / within 1e-9 of / above it, a word: 0 equal, 1 not;
// g / n the got and wanted numbers; got / s the got and wanted words, a number as printed)
struct Cond { std::vector<int> c; double g; std::vector<double> n; std::string got; std::vector<std::string> s; };
struct Op { const char* name; int n, words; bool (*test)(const Cond& v); };
const Op kOps[] = { { "==", 1, 1, [](const Cond& v) { return v.c[0] == 0; } }, { "!=", 1, 1, [](const Cond& v) { return v.c[0] != 0; } },
    { "<", 1, 0, [](const Cond& v) { return v.c[0] < 0; } }, { "<=", 1, 0, [](const Cond& v) { return v.c[0] <= 0; } },
    { ">", 1, 0, [](const Cond& v) { return v.c[0] > 0; } }, { ">=", 1, 0, [](const Cond& v) { return v.c[0] >= 0; } },
    { "in", 0, 1, [](const Cond& v) { return std::count(v.c.begin(), v.c.end(), 0) > 0; } }, { "between", 2, 0, [](const Cond& v) { return v.c[0] >= 0 && v.c[1] <= 0; } },
    // c05q (C05-26): mask [m, w] = the bits under m equal w's; starts / has / lacks = the word begins with / holds / does not hold the value
    { "mask", 2, 0, [](const Cond& v) { const uint32_t m = uint32_t(v.n[0]); return (uint32_t(v.g) & m) == (uint32_t(v.n[1]) & m); } },
    { "starts", 1, 2, [](const Cond& v) { return v.got.starts_with(v.s[0]); } },
    { "has", 1, 2, [](const Cond& v) { return v.got.find(v.s[0]) != std::string::npos; } }, { "lacks", 1, 2, [](const Cond& v) { return v.got.find(v.s[0]) == std::string::npos; } } };
// a17b / c02 / c02c: one contract row's expect, each named result field against its condition: a number or word (==), {op, value} or
// {op, row [, field] [, times] [, plus] [, value]} (another row's result by id, the same field unless named, times a factor, plus an
// offset; c05q: after any values), or a list of them (all hold).
// A row that expects nothing proves nothing; an unknown op / row / field / key, a value of another kind or count counts as not taken.
// c02d (C02-9): an empty list is one condition without a value (not taken); a field read by its words (the key's or the referenced one) takes no order op (not taken)
template <class R, size_t N> int Expect(const JValue& row, const R& x, const Out<R> (&gs)[N], int& bad, const std::map<std::string, R>& all = {})
{
    int failed = 0; const JValue* e = row.get("expect"); bad += !e || e->o.empty();
    const auto out = [&](const std::string& k) { const auto o = std::find_if(std::begin(gs), std::end(gs), [&](const Out<R>& y) { return k == y.name; }); return o == std::end(gs) ? nullptr : &*o; };
    if (e) for (auto& [k, v] : e->o) for (const JValue& c : v.type == JValue::Array && !v.a.empty() ? v.a : std::vector<JValue>{ v }) {
        const bool obj = c.type == JValue::Object; const std::string on = obj ? c.str("op") : "==";
        const JValue *ref = obj ? c.get("row") : nullptr, *val = obj ? c.get("value") : &c, *times = obj ? c.get("times") : nullptr, *plus = obj ? c.get("plus") : nullptr;
        const auto op = std::find_if(std::begin(kOps), std::end(kOps), [&](const Op& p) { return on == p.name; });
        const auto at = ref ? all.find(ref->s) : all.end(); const Out<R> *o = out(k), *f = ref ? out(c.str("field", k)) : o;
        std::vector<JValue> want = val ? (val->type == JValue::Array ? val->a : std::vector<JValue>{ *val }) : std::vector<JValue>{};
        if (at != all.end() && f) { want.push_back(JValue{}); want.back().type = JValue::Number; want.back().n = f->get(at->second) * (times ? times->n : 1.0) + (plus ? plus->n : 0.0); }   // c05q: after the values
        const bool word = !want.empty() && want[0].type == JValue::String;
        const bool kinds = std::all_of(want.begin(), want.end(), [&](const JValue& w) { return w.type == (word ? JValue::String : JValue::Number); });
        if (!o || op == std::end(kOps) || (obj && UnknownKeys(c, { "op", "value", "row", "field", "times", "plus" })) || (!ref && !val) || (ref && (at == all.end() || !f)) || (times && (!ref || times->type != JValue::Number)) || (plus && (!ref || plus->type != JValue::Number))
            || want.empty() || !kinds || (op->n && int(want.size()) != op->n) || (word && !o->word) || ((o->word || f->word) && !op->words) || (!word && op->words == 2)) { ++bad; continue; }
        const double g = o->get(x); Cond v{ {}, g, {}, word ? Narrow(o->word(x)) : std::format("{:g}", g), {} }; std::string wants;
        for (const JValue& w : want) v.s.push_back(word ? w.s : std::format("{:g}", w.n)), v.n.push_back(w.n), v.c.push_back(word ? int(v.got != w.s) : g < w.n - 1e-9 ? -1 : g > w.n + 1e-9 ? 1 : 0), wants += " " + v.s.back();
        if (!op->test(v)) ++failed, std::printf("  plan contract %s: %s = %s, want %s%s\n", row.str("id", "?").c_str(), k.c_str(), v.got.c_str(), on.c_str(), wants.c_str());
    }
    return failed;
}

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
    std::snprintf(b, sizeof b, "%s | %s | %s %ux%u | NR %d%s | DB %s | HDR %s | TM %d\n", id.c_str(), fg, sr, r.outW, r.outH, int(r.nr), nr, db, hdr,
        int(r.coreToneMap));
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
// a frame generation plan's rank: its method's place in Auto's order, then its quality (TiersOf: upgrade > base > fallback)
int FgRank(const LadderOrder& o, const Gpu& g, const Costs& c, const Choice& x)
{
    const auto order = AutoOrder<FgMethod>(o.types, o.policy, "fg.method", settings::kWords_fgMethod, OrderFacts(g, c, x.animation)); const Tiers t = TiersOf(x.fgMethod, FgQuality::Auto, g);
    return int(order.end() - std::find_if(order.begin(), order.end(), [&](const auto& m) { return m.first == x.fgMethod; })) * 4 + (x.fgQuality == t.upgrade ? 3 : x.fgQuality == t.base ? 2 : x.fgQuality == t.fallback ? 1 : 0);
}
// A cheaper cost never lowers what the preset ranks first: the first type of the preset's own start order in which plan b (cheaper) differs from a, when b's
// value is the lower one ("": it rose, or nothing ranked differs). The rows that break it stand in plan_cheaper.ref.txt, one line each: a new one and a
// repaired one are both red. Their causes: the level walk lowers RTX VSR for any method, so a later method gets in at a higher level (RTX 20, F04-28); the upscaler
// pick (GivesWay) counts frames only, so a better one may cost the sign hold or the method; the pin walk sheds a level, the deband or NR's size once a
// pinned multiplier fits (F04-19); NR priority Performance lowers NR's size for more frames
std::string FirstLowered(const LadderOrder& o, const Gpu& g, const Costs& c, const Choice& a, const Choice& b)
{
    const auto ups = AutoOrder<Upscaler>(o.types, o.policy, "upscale.method", settings::kWords_upscaler, OrderFacts(g, c));
    const auto value = [&](const std::string& t, const Choice& r) -> double {
        return t == "fg.on" ? r.multiplier >= 2 : t == "fg.multiplier" ? r.multiplier : t == "fg.quality" ? (r.multiplier >= 2 ? FgRank(o, g, c, r) : 0) : t == "lineart.hold" ? (r.holdFlags & 6u) != 0
             : t == "upscale.anime" ? r.sr && r.srMethod == Upscaler::Anime : t == "nr.size" ? (r.nr ? NrWorkMpx(r.outW, r.outH, r.nrDials.size) : 0) : t == "deband" ? r.deband
             : t == "upscale.level" && r.sr ? double(ups.end() - std::find_if(ups.begin(), ups.end(), [&](const auto& u) { return u.first == r.srMethod; })) * 8 + r.srLevel : 0; };
    for (const policy::Segment& at : o.policy.start) if (const double x = value(at.type, a), y = value(at.type, b); x != y) return y < x ? at.type : std::string();
    return {};
}
struct Cheaper { const char* name; double card, base4k; };   // base4k 0: as it was
constexpr Cheaper kCheaper[] = { { "rest0.2", 1.0, kBase4kMin }, { "card0.9", 0.9, 0 }, { "card0.75", 0.75, 0 }, { "card0.5", 0.5, 0 } };
struct Grid {
    std::map<std::string, Inv> inv;
    std::string text, cheaper;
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
        for (const Cheaper& k : kCheaper) {
            Costs less = c; less.card *= k.card; if (k.base4k > 0) less.base4k = k.base4k; const auto& o = policy::OrderOf(s.preset);
            if (const std::string low = FirstLowered(o, g, c, r, Decide(s, src, d, less, g)); !low.empty()) cheaper += std::string(k.name) + " " + low + " " + id + "\n";
        }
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
        if (autoM) for (const Running& run : { Running{ int(FgMethod::Vfg), 2, 2 }, Running{ int(FgMethod::Vfg), 1, 2, true }, Running{ int(FgMethod::Dlssg), 0, 2 }, Running{ int(FgMethod::PushFlow), 1, 2 }, Running{ 0, -1, 0, false, 0, 2 } })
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
            const auto& po = policy::OrderOf(s.preset);   // a16: Auto's own list (the policy data), after the anime upscaler; one that gives way by its levels ends it
            const bool upFirst = StartsBefore(po, "upscale.level", "fg.multiplier"); bool before = r.animeModel < 0;
            for (const auto& [u, k] : AutoOrder<Upscaler>(po.types, po.policy, "upscale.method", settings::kWords_upscaler, OrderFacts(g, c))) {
                if (u == Upscaler::Anime || !g.has(UpRowOf(u).cap)) continue;
                const int most = upFirst ? k->field("visuals") : PUSHCORE_MAX_MULTIPLIER;   // the entry's limit where the preset protects the upscaler first (GivesWay)
                auto reach = [&](const Choice& p) { return std::min(most, p.predictedMs <= p.budgetMs + 1e-6 ? p.multiplier : p.multiplier >= 2 ? 1 : 0); };
                const int now = reach(r);
                Settings m = s; m.upscaler = u; before = before && u != r.srMethod;
                const Choice o = Decide(m, src, d, c, g); const int other = reach(o); const std::string what = id + " " + std::to_string(now) + " vs " + std::to_string(other) + " with " + Narrow(UpscalerStr(u));
                const bool isLate = r.predictedMs > r.budgetMs + 1e-6, late = isLate && o.predictedMs > o.budgetMs + 1e-6;
                Expect("up.fits", "an upscaler whose plan is late never runs where another one's fits", isLate, late || o.multiplier < r.multiplier, what);
                Expect("up.late", "where neither plan fits the budget, the cheaper upscaler runs", late && now == other, r.predictedMs <= o.predictedMs + 1e-9, what);
                Expect("up.first", "the upscaler gives way before frame generation (Visuals: to have any; Smoothness: any step)", most > 2 || r.animeModel < 0, now >= other, what);
                Expect("up.only", "a better upscaler gives way only where that buys frame generation", before && !late, now > other, what);
                if (k->field("levels")) break;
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
               r.multiplier <= 2 && r.srLevel <= 2 && !r.nr && !r.deband, id);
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
        // only where that buys what the Visuals plan lacks: a higher delivered M (Reach: a pin that fits), or the same M (2x+) with a better FG by the code's one
        // order (method: earlier in the policy's fg.method order, AutoOrder; quality: TiersOf's upgrade > base > fallback), final values. Then r differs from v, so
        // "the largest size that does it" holds where the step above is the preset size; the 1440p -> 1080p box step is not
        // reachable (no Decide input pins NR at 1440p): rows at the box are counted (nr.perfMin.box); auto_test's "takes the
        // largest size" row is that step's end-to-end check
        if (nrAutoOn && s.nrPriority == NrPriority::Performance && r.nrDials.size != NrPresetDials(s.nrPreset).size) {
            Settings m = s; m.nrPriority = NrPriority::Visuals;
            const Choice v = Decide(m, src, d, c, g);
            const auto rank = [&](const Choice& x) { return FgRank(policy::OrderOf(s.preset), g, c, x); };
            Expect("nr.perfMin", "NR priority Performance: NR size lowered only for a higher M or, at the same M, a better FG (the fg.method order, TiersOf)", true,
                   Reach({}, r) > Reach({}, v) || (Reach({}, r) == Reach({}, v) && r.multiplier >= 2 && rank(r) > rank(v)),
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
// a row's GPU by its id for the other modules (learned): the one capability table is schema/gpu.json
pm::Gpu PlanGpu(const char* id) { for (const GpuRow& r : kGpus) if (std::string(r.id) == id) return MakeGpu(r); return {}; }

LOGIC_MODULE(plan) {
    {   // the wire.def instrument: Auto's own Values pass; the first def row moved off its def under Auto is named
        int at = 0;
        while (at < wire::kRowCount && (wire::kRows[at].nTargets == 0 || !wire::Legal(wire::kRows[at], int(wire::kRows[at].targets[0].def)))) ++at;
        wire::Values off;
        if (at < wire::kRowCount) off.v[at] = int(wire::kRows[at].targets[0].def) + 1;
        CHECK(AutoOffDef(Settings{}, wire::Values{}) == -1 && at < wire::kRowCount && AutoOffDef(Settings{}, off) == at);
    }
    {   // c05q: the claims over all card speeds, a plan per step (out of auto_test). FG Lite: never without its capability, with it only for a higher multiplier
        Settings smo, lineOn, noLine; smo.preset = "smoothness"; lineOn.lineArt = 1; noLine.lineArt = kOff;
        Display d144, d240; d144.refreshHz = 144; d144.width = 2560; d144.height = 1440; d240.refreshHz = 240;
        Gpu g30 = MakeGpu({ "", kRtx30, L"NVIDIA GeForce RTX 3060" }), g40 = MakeGpu({ "", kRtx40, L"NVIDIA GeForce RTX 4090" });
        g30.available &= ~(1u << kCapVfg); g40.available &= ~(1u << kCapVfg); Gpu g30lite = g30; g30lite.available |= 1u << kCapDlssgLite;
        int lite = 0, liteBad = 0;
        for (double card = 1.0; card <= 40.0; card += 0.5) {
            Costs c; c.card = card; const Source film = Src(1920, 1080, 23.976, false, 0.5, false);
            const Choice a = Decide(smo, film, d144, c, g30), b = Decide(smo, film, d144, c, g30lite);
            liteBad += a.fgMethod == FgMethod::Dlssg && a.fgQuality == kDlssgLiteQ;
            if (b.fgMethod == FgMethod::Dlssg && b.fgQuality == kDlssgLiteQ) ++lite, liteBad += b.multiplier <= (a.fgMethod == FgMethod::Dlssg ? a.multiplier : 1);
        }
        CHECK(lite > 0 && liteBad == 0);
        // drawn animation: line art (pinned on) and the sign hold stay and the multiplier drops to what fits with them; they go only where with them no frame
        // generation fits. The default never takes line art, fits, and has frame generation wherever it fits without the holds
        int kept = 0, gone = 0, holdBad = 0, dfltBad = 0;
        for (double card = 1.0; card < 40.0; card += 0.05) {
            Costs c; c.card = card; Source tv; tv.fps = 23.976; tv.contentClass = 1; tv.contentConf = 0.8f;
            const Choice with = Decide(lineOn, tv, d240, c, g40), bare = Decide(noLine, tv, d240, c, g40), dflt = Decide({}, tv, d240, c, g40);
            const bool on = (with.holdFlags & 6u) == 6u; const auto note = [&](const wchar_t* w) { return with.animModeNote.find(w) != std::wstring::npos; };
            if (note(L"line art and sign hold kept at")) ++kept, holdBad += !(on && with.multiplier >= 2 && with.multiplier < bare.multiplier && with.predictedMs <= with.budgetMs);
            if (note(L"no frame generation would fit")) ++gone, holdBad += (with.holdFlags & 6u) || with.multiplier < 2 || with.multiplier != bare.multiplier;
            holdBad += with.multiplier < bare.multiplier && !on;
            dfltBad += (dflt.holdFlags & 2u) || (dflt.multiplier >= 2 && dflt.predictedMs > dflt.budgetMs) || (bare.multiplier >= 2 && dflt.multiplier < 2);
        }
        CHECK(kept > 0 && gone > 0 && holdBad == 0);
        CHECK(dfltBad == 0);
        std::printf("  plan over all speeds: FG Lite %d (%d wrong); holds kept %d, gone %d (%d wrong), default %d wrong\n",
            lite, liteBad, kept, gone, holdBad, dfltBad);
        // RULING C05-51: DirectML VFG over the families without NVIDIA's own x 120 / 240 Hz x 1080p / 4K x a tenth of the card's cold prior, it and twice it x both presets:
        // never without the capability, never above 8x, always at a quality pushcore runs (1..2)
        int dml = 0, dmlBad = 0;
        for (uint32_t f = kRtx50; f < std::size(gpu::kFamilies); ++f) for (const double hz : { 120.0, 240.0 }) for (const bool big : { false, true }) for (const double prior : { 0.1, 1.0, 2.0 }) for (const Settings& s : { smo, Settings{} }) for (const bool cap : { false, true }) {
            Gpu g = MakeGpu({ "", f, L"x" }); if (g.nativeVfg()) continue;
            g.available = (g.available & ~(1u << kCapVfg)) | uint32_t(cap) << kCapVfg; Costs c; c.card = CardFactor(g.name, f) * prior; Display d = d240; d.refreshHz = hz; d.width = 3840; d.height = 2160;
            const Choice p = Decide(s, Src(big ? 3840 : 1920, big ? 2160 : 1080, 23.976, false, 0.5, false), d, c, g); if (p.fgMethod != FgMethod::Vfg || p.multiplier < 2) continue;
            ++dml; dmlBad += !cap || p.multiplier > 8 || p.fgQuality < 1 || p.fgQuality > 2;
        }
        std::printf("  plan DirectML VFG over the cards: %d plans with it, %d wrong\n", dml, dmlBad);
        CHECK(dml > 0 && dmlBad == 0);
        // the label of VFG off NVIDIA; on NVIDIA, an unknown GPU and for another method as ever
        const auto label = [](FgMethod m, uint32_t family) { Gpu g; g.family = family; return std::wstring(FgMethodLabel(m, g)); };
        CHECK(label(FgMethod::Vfg, kRdna4) == L"DirectML VFG (Experimental)" && label(FgMethod::Vfg, kIntel) == L"DirectML VFG (Experimental)" && label(FgMethod::Vfg, kRtx50) == L"NVIDIA VFG"
            && label(FgMethod::Vfg, kFamUnknown) == L"NVIDIA VFG" && label(FgMethod::PushFlow, kRdna4) == L"PushFlow");
        // bits per pixel at 1080p quality: 4K HEVC at 16.5 Mbit/s is not low, 1080p H.264 at 6 Mbit/s is, a UHD Blu-ray is high
        const auto cc = [](const char* s) { return uint32_t(s[0] | s[1] << 8 | s[2] << 16 | s[3] << 24); };
        const double low = policy::NumberOf("visuals", policy::Num::LowBitrate);
        CHECK(BitsPerPixel(16.55e6, 3840, 2160, 24.0, cc("HVC1")) > low && BitsPerPixel(6e6, 1920, 1080, 23.976, cc("H264")) <= low && BitsPerPixel(60e6, 3840, 2160, 23.976, cc("HVC1")) >= 0.40);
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
    {   // c05p (C05-7, P145): the helper the Kodi / VLC / vsplugin pin paths call (card 1.0, no learned costs): pinned with nothing in budget
        // the lightest model, over budget; Auto none; pinned with a fit PickAnimeSr's pick. The model table; another model is another graph
        const auto pin = PickAnimeSrOrLightest(1920, 1080, 3840, 2160, 120.0, false, 1.0, nullptr, -1, true), light = LightestAnimeSr(1920, 1080, 3840, 2160, 120.0, false, 1.0, nullptr);
        const auto au = PickAnimeSrOrLightest(1920, 1080, 3840, 2160, 120.0, false, 1.0, nullptr, -1, false);
        const auto fits = PickAnimeSrOrLightest(1920, 1080, 3840, 2160, 24.0, false, 1.0, nullptr, -1, true), pick = PickAnimeSr(1920, 1080, 3840, 2160, 24.0, false, 1.0, nullptr, -1);
        CHECK(pin.model == 7 && pin.model == light.model && pin.note == light.note && pin.note.find(L"over budget") != std::wstring::npos);
        CHECK(au.model < 0 && au.note.find(L"no anime upscaler fits") == 0);
        CHECK(fits.model >= 0 && fits.model == pick.model && fits.note == pick.note);
        CHECK(AnimeSrModelIndex(L"ARTCNN-C4F32") == 3 && AnimeSrModelIndex(L"apisr") == -1 && AnimeSrModel(10).scale == 4);
        Choice a; a.sr = true; a.srMethod = Upscaler::Anime; a.animeModel = 3; Choice b = a; b.animeModel = 6;
        CHECK(a.sameGraph(a) && !a.sameGraph(b));
    }
    {   // c05p3 (W4f): NR's size scale (1080p..4K r^(ln3/ln4), linear above 4K, never below 1) and Realtime's work size at 4K; the plans: c05p.nr.w4f.* rows
        CHECK(std::abs(NrWorkMpx(3840, 2160, kNrSizeRealtime) - 2.0736) < 1e-9 && std::abs(NrSizeScale(2560.0 * 1440 / 1e6) - std::pow(16.0 / 9.0, 0.7924812503605781)) < 1e-9 && std::abs(NrSizeScale(8.2944) - 3.0) < 1e-9 &&
              std::abs(NrSizeScale(5120.0 * 2880 / 1e6) - 3.0 * (64.0 / 9.0) / 4.0) < 1e-9 && std::abs(NrSizeScale(7680.0 * 4320 / 1e6) - 12.0) < 1e-9 && NrSizeScale(0.9216) == 1.0);
    }
    {   // c05p7: a route share that is not a number, a cost below 0 or not finite count as not measured (JSON has no such number; the sums: c05p.route.* rows)
        RouteCost odd; odd.repairMs = 3.0; odd.repairShare = std::nan(""); odd.composeMs = -1; odd.composeShare = 1; odd.testMs = std::numeric_limits<double>::infinity();
        CHECK(RouteMeanMs(odd) == 0.0);
    }
    {   // DLSS SR counts its own cost, not RTX VSR's; from NIS to a better upscaler is an upgrade, the way back and RTX VSR's own steps are not
        Costs c; const double own = VsrCost(c, 1, false, 1.0, 0, Upscaler::Dlss, 0); c.vsrScale = 3;
        const uint32_t fsr = CoreSrMethod(Upscaler::Fsr), nis = CoreSrMethod(Upscaler::Nis);
        CHECK(own > 0 && VsrCost(c, 1, false, 1.0, 0, Upscaler::Dlss, 0) == own && own != VsrCost(c, 1, false, 1.0, 0, Upscaler::Rtx, 0) / 3 && LeavesLastResort(nis, fsr) && !LeavesLastResort(fsr, nis) && !LeavesLastResort(nis, nis) && !LeavesLastResort(0, fsr));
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
    {   // battery Light is data (types.json "limits"): a preset file that names one of its five limits moves that one and keeps the other four; "pins" holds the user's own
        // values too, a limit without it (here also without a "when") only what Auto picks
        std::string vis; for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == "visuals") vis = f.bytes;
        const auto file = [&](const std::string& id, const std::string& limit) { std::string b = vis; for (const auto& [x, y] : { std::pair<std::string, std::string>{ "\"id\": \"visuals\"", "\"id\": \"" + id + "\"" }, { "\"readOnly\": true", "\"readOnly\": false" }, { "\"limits\": []", "\"limits\": [" + limit + "]" } }) b.replace(b.find(x), x.size(), y); return policy::File{ id, b }; };
        const auto row = [](const char* type, const char* top, const char* low, const char* more) { return std::format("{{\"type\": \"{}\", \"ceiling\": \"{}\", \"floor\": \"{}\"{}}}", type, top, low, more); };
        const char* bat = ", \"when\": {\"battery\": \"Light\"}, \"pins\": true";
        const std::string report = policy::Install(policy::Build({ file("b-mult", row("fg.multiplier", "3x", "2x", bat)), file("b-level", row("upscale.level", "4", "1", bat)), file("b-deband", row("deband", "on", "off", bat)), file("b-nr", row("nr.on", "on", "off", bat)),
            file("b-boost", row("hdr.boost", "high", "off", bat)), file("level3", row("upscale.level", "3", "1", "")) })).report;
        Settings s; s.smoother = 4; s.sharper = 4; s.deband = 1; s.cleanUp = kNrCustom; s.sdrToHdr = 1; s.hdrBoost = HdrBoost::High;
        Display on = kDisps[6].d, mains = kDisps[2].d; on.hdr = true; const Gpu g = MakeGpu(kGpus[0]); Costs c; c.card = CardFactor(g.name, g.family);
        const auto plan = [&](const char* preset, const Display& d, const Settings& q) { Settings x = q; x.preset = preset; const Choice r = Decide(x, kSrcs[1].s, d, c, g); return std::format("{}x L{} DB{} NR{} {}", r.multiplier, r.srLevel, int(r.deband), int(r.nr), Narrow(HdrBoostStr(r.hdrBoost))); };
        const struct { const char *preset, *want; } held[] = { { "visuals", "2x L2 DB0 NR0 Low" }, { "b-mult", "3x L2 DB0 NR0 Low" }, { "b-level", "2x L4 DB0 NR0 Low" }, { "b-deband", "2x L2 DB1 NR0 Low" }, { "b-nr", "2x L2 DB0 NR1 Low" }, { "b-boost", "2x L2 DB0 NR0 High" } };
        for (const auto& h : held) { const std::string got = plan(h.preset, on, s); logic_test::Report(lt_counts_, got == h.want && plan(h.preset, mains, s) == "4x L4 DB1 NR1 High", "battery Light's limits are the preset's data", __FILE__, __LINE__, std::string(h.preset) + ": " + got + ", want " + h.want + "; " + report); }
        { Settings x = s; x.preset = "b-mult"; const std::string why = Narrow(Decide(x, kSrcs[1].s, on, c, g).stoppedAt.c_str()); logic_test::Report(lt_counts_, why == "3x: the preset's limit", "a preset's limit on a pinned multiplier is named", __FILE__, __LINE__, why); }
        Settings autoL = s; autoL.sharper = kAuto; autoL.cleanUp = kOff; const std::string own = plan("level3", mains, autoL), pin = plan("level3", mains, s), bl = plan("level3", on, autoL);
        logic_test::Report(lt_counts_, report == "ok" && own == "4x L3 DB1 NR0 High" && pin == "4x L4 DB1 NR1 High" && bl == "2x L2 DB0 NR0 Low", "a limit without \"pins\" holds Auto's value only, and the battery's stays beside it", __FILE__, __LINE__, own + " | " + pin + " | " + bl + "; " + report);
        policy::Install(policy::Build({}));
    }
    // a16 #8 / #10: the deband guard and the quality upgrade's spare follow the data: Visuals copies with the deband started ahead of the
    // multiplier ("a16d") and a numeric fg.quality hold of 0 ms ("a16h") keep the deband / take the upgrade where built-in Visuals does not
    {
        std::string vis; for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == "visuals") vis = f.bytes;
        auto mine = [&](const char* id, std::string a, std::string z) { std::string b = vis; for (const auto& [x, y] : { std::pair<std::string, std::string>{ "\"id\": \"visuals\"", std::format("\"id\": \"{}\"", id) }, { "\"readOnly\": true", "\"readOnly\": false" }, { a, z } }) b.replace(b.find(x), x.size(), y); return policy::File{ id, b }; };
        // a16m: the multiplier as an auto stretch, still ahead of the deband block: the guard stays (StartsBefore reads stretch members)
        const policy::Set& set = policy::Install(policy::Build({ mine("a16d", "    {\"block\": \"fg.multiplier\"},\n    {\"block\": \"deband\"},", "    {\"block\": \"deband\"},\n    {\"block\": \"fg.multiplier\"},"), mine("a16h", "\"holds\": []", "\"holds\": [{\"type\": \"fg.quality\", \"spareMs\": 0}]"),
                                                                 mine("a16m", "{\"block\": \"fg.multiplier\"},\n    {\"block\": \"deband\"},", "{\"auto\": [\"fg.multiplier\"]},\n    {\"block\": \"deband\"},"),
                                                                 mine("a17p", "    {\"block\": \"fg.multiplier\"},\n    {\"block\": \"deband\"},", "    {\"block\": \"deband\"},") }));   // A17-2: the multiplier not listed: the shipped place, the guard stays
        const bool parsed = set.report == "ok";
        int guarded = 0, kept = 0, short3 = 0, took = 0, keptAuto = 0, keptOmit = 0;
        for (const auto& gr : kGpus) for (int si : gr.in.srcs) for (int di : gr.in.disps) for (int ci : gr.in.ceils) for (double load = 1.0; load <= 4.0; load += 0.25) {
            if (load > 1.0 && (kSrcs[si].s.hdr || kSrcs[si].s.tenBit)) continue;   // the loads only where the deband runs (8-bit SDR)
            Settings s; Gpu g = MakeGpu(gr); g.core = kCeils[ci].core; Costs c; c.card = CardFactor(g.name, g.family) * load;
            const auto plan = [&](const char* p) { s.preset = p; return Decide(s, kSrcs[si].s, kDisps[di].d, c, g); };
            const Choice v = plan("visuals");
            if (v.debandNote == L"off, it would cost a frame generation step" && !kDisps[di].d.battery) { ++guarded; kept += plan("a16d").deband; keptAuto += plan("a16m").deband; keptOmit += plan("a17p").deband; }   // battery Light drops it anyway
            if (v.qualityNote.find(L"it needs 3 ms spare") != std::wstring::npos) { ++short3; took += plan("a16h").fgQuality != v.fgQuality; }
        }
        policy::Install(policy::Build({}));
        std::printf("  plan a16: deband guard %d rows, kept by the order %d; 3 ms spare short %d rows, taken at 0 ms %d\n", guarded, kept, short3, took);
        CHECK(guarded > 0 && kept == guarded);
        CHECK(short3 > 0 && took > 0);
        CHECK(parsed && keptAuto == 0);
        CHECK(keptOmit == 0);
    }
    // the RX 9000's order and its "givesWay" are data: a copy of Prefer smoothness that names FSR FG first without the field keeps it at 2x where the
    // shipped preset takes PushFlow for more frames
    {
        std::string b; for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == "smoothness") b = f.bytes;
        for (const auto& [x, y] : { std::pair<std::string, std::string>{ "\"id\": \"smoothness\"", "\"id\": \"mine\"" }, { "\"readOnly\": true", "\"readOnly\": false" },
                                    { "\n}\n", ",\n  \"orders\": [{\"type\": \"fg.method\", \"when\": {\"family\": \"kRdna4\"}, \"order\": [\"amd.fsrfg\"]}]\n}\n" } }) b.replace(b.find(x), x.size(), y);
        const bool parsed = policy::Install(policy::Build({ { "mine", b } })).report == "ok"; int more = 0, kept = 0;
        for (const auto& sr : kSrcs) for (const auto& dr : kDisps) {
            Settings s; const Gpu g = MakeGpu({ "", kRdna4, L"RX 9070 XT" }); Costs c; c.card = CardFactor(g.name, g.family);
            const auto plan = [&](const char* id) { s.preset = id; return Decide(s, sr.s, dr.d, c, g); };
            if (const Choice a = plan("smoothness"); a.fgMethod == FgMethod::PushFlow && a.multiplier > 2) { const Choice z = plan("mine"); ++more; kept += z.fgMethod == FgMethod::Fsr && z.multiplier == 2; }
        }
        policy::Install(policy::Build({}));
        std::printf("  plan order data: %d plans take PushFlow for more frames, %d keep FSR FG under a preset without givesWay\n", more, kept);
        CHECK(parsed && more > 0 && kept > 0);
    }
    // S24 (P5): the anime-vs-frame-generation answer and the kept-upscaler note name the preset from its data: user copies of both built-ins
    // under their own names say so on every drawn grid row the built-ins do; prints the bridge's old answer (Visuals compare) vs the new
    {
        auto copy = [](const char* id, const char* name, const char* to, const char* toName) {
            std::string b; for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == id) b = f.bytes;
            for (const auto& [a, z] : { std::pair<std::string, std::string>{ std::format("\"id\": \"{}\"", id), std::format("\"id\": \"{}\"", to) },
                 { std::format("\"name\": \"{}\"", name), std::format("\"name\": \"{}\"", toName) }, { "\"readOnly\": true", "\"readOnly\": false" } }) b.replace(b.rfind(a), a.size(), z);
            return policy::File{ to, b }; };
        // F30 (ruling F21-2, omission never removes): a copy naming no Auto row (every older user preset) keeps the shipped Auto set;
        // only "autoOff" turns a row's Auto off
        const auto strip = [](policy::File f) { if (size_t a = f.bytes.find(",\n  \"autoOn\""); a != std::string::npos) f.bytes.erase(a, f.bytes.find('\n', a + 2) - a); return f; };
        policy::File off = strip(copy("visuals", "Prefer visuals", "s30x", "S30 off")); off.bytes.insert(off.bytes.find("\"format\""), "\"autoOff\": [\"holdUnexplained\", \"signHold\"], ");   // F30-1: signHold, the name of an older file (types.json "was")
        policy::Install(policy::Build({ copy("smoothness", "Prefer smoothness", "s24s", "S24 smooth"), copy("visuals", "Prefer visuals", "s24v", "S24 vis"), strip(copy("visuals", "Prefer visuals", "s30o", "S30 old")), off }));
        int shippedLost = 0; for (const policy::AutoName& n : policy::OrderOf("visuals").types.autoOn) { policy::Facts f; for (const auto& [k, vs] : n.when) f[k] = vs[0]; shippedLost += !policy::AutoOn(policy::OrderOf("s30o").policy, n.name, f); }
        const auto renamed = [](std::wstring t, std::wstring_view from, std::wstring_view to) { if (size_t at = t.find(from); at != std::wstring::npos) t.replace(at, from.size(), to); return t; };
        int rows = 0, kept = 0, notes = 0, bad = 0, moved[2] = {}, popIn = 0, signs = 0, oldMoved = 0, offMoved = 0;
        std::wstring firstBad;
        const auto same = [&](const std::wstring& got, const std::wstring& want) { if (got != want && firstBad.empty()) firstBad = got; return int(got != want); };
        for (const auto& gr : kGpus) for (int si : gr.in.srcs) for (int di : gr.in.disps) for (int ci : gr.in.ceils) {
            Settings s; Source src = kSrcs[si].s; src.contentClass = 1; src.contentConf = 1.0f;
            Gpu g = MakeGpu(gr); g.core = kCeils[ci].core; Costs c; c.card = CardFactor(g.name, g.family); const Display& d = kDisps[di].d; ++rows;
            const auto plan = [&](const char* p) { s.preset = p; return Decide(s, src, d, c, g); };
            const auto step = [&](const char* p) { s.preset = p; return AnimeStepText(s, AnimeStepKept(s, src, d, c, g)); };
            const std::wstring ks = step("smoothness"), ks2 = step("s24s");
            kept += !ks.empty(); bad += same(ks2, renamed(ks, L"Prefer smoothness keeps", L"S24 smooth keeps"));
            const Choice v = plan("visuals"), v2 = plan("s24v");
            const std::wstring nv = v.animeSrNote + v.sharperNote, nv2 = v2.animeSrNote + v2.sharperNote;
            notes += nv.find(L": Prefer visuals keeps ") != std::wstring::npos; bad += same(nv2, renamed(nv, L": Prefer visuals keeps ", L": S24 vis keeps "));
            popIn += (v.holdFlags & 64u) != 0; signs += (v.holdFlags & 4u) != 0; oldMoved += plan("s30o").holdFlags != v.holdFlags; offMoved += plan("s30x").holdFlags != (v.holdFlags & ~(64u | 4u | 32u));   // pop-in; the sign hold and its text gate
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
        std::printf("  plan F30 Auto rows: %d rows with pop-in protection; no-autoOn copy: %d rows moved, %d shipped names off; autoOff copy: %d rows moved\n", popIn, oldMoved, shippedLost, offMoved);
        CHECK(popIn > 0 && oldMoved == 0 && shippedLost == 0);   // A: omission keeps the shipped Auto set
        CHECK(signs > 0 && offMoved == 0);                         // B: an explicit autoOff turns only its rows off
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
    const auto bytes = [](std::string_view id) { for (auto& f : policy::builtin::kFiles) if (std::string_view(f.id) == id) return std::string(f.bytes); return std::string(); };
    {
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
    {   // the preset's numbers and its drawn motion: each shipped value at a source beside it, then a preset file that moves that one alone
        const auto number = [](const char* n, const char* v) { return std::format(", \"numbers\": [{{\"name\": \"{}\", \"value\": {}}}]\n", n, v); };
        const struct { std::string own; double bpp; bool drawn; const char *want, *moved; } rows[] = {
            { number("lowBitrate", "0.14"), 0.16, false, "DB1.1 Low 500 m0", "DB1.1 Medium 700 m0" }, { number("highBitrate", "0.35"), 0.3, false, "DB0.1 High 1000 m0", "DB1.1 Medium 700 m0" },
            { number("debandAnimeLow", "0.25"), 0.3, true, "DB1.3 High 1000 m0", "DB1.0 High 1000 m0" }, { number("debandAnimeLow", "0.6"), 0.5, true, "DB1.0 High 1000 m0", "DB1.3 High 1000 m0" },
            { number("rtxHdrPeakLow", "450"), 0.16, false, "DB1.1 Low 500 m0", "DB1.1 Low 450 m0" }, { number("rtxHdrPeakMedium", "650"), 0.2, false, "DB1.1 Medium 700 m0", "DB1.1 Medium 650 m0" },
            { number("rtxHdrPeakHigh", "900"), 0.3, false, "DB0.1 High 1000 m0", "DB0.1 High 900 m0" },
            { ", \"limits\": [{\"type\": \"hdr.boost\", \"when\": {\"bitrate\": \"low\"}, \"ceiling\": \"medium\", \"floor\": \"off\"}]\n", 0.16, false, "DB1.1 Low 500 m0", "DB1.1 Medium 700 m0" },
            { ", \"autoOn\": [{\"name\": \"deband\", \"when\": {\"bitrate\": \"low\"}}]\n", 0.2, false, "DB1.1 Medium 700 m0", "DB0.1 Medium 700 m0" },
            { ", \"autoOff\": [{\"name\": \"deband\", \"when\": {\"drawn\": \"hand\"}}]\n", 0.3, true, "DB1.3 High 1000 m0", "DB0.1 High 1000 m0" },
            { ", \"orders\": [{\"type\": \"animation.mode\", \"order\": [\"push.motion-camera\"]}]\n", 0.3, true, "DB1.3 High 1000 m0", "DB1.3 High 1000 m1" } };
        const Gpu g = MakeGpu(kGpus[0]); Costs c; c.card = CardFactor(g.name, g.family);
        for (const auto& r : rows) {
            std::string b = bytes("visuals"); if (const std::string none = "  \"limits\": [],\n"; r.own.find("limits") != std::string::npos) b.erase(b.find(none), none.size());
            b.insert(b.rfind('}'), r.own); const LadderOrder o = LadderOrderParse(bytes("types"), b, policy::builtin::kBinaryVersion);
            Source src = kSrcs[1].s; src.bppEq = r.bpp; if (r.drawn) { src.contentClass = 1; src.contentConf = 0.9f; }
            const auto say = [&](const Choice& p) { return std::format("DB{}.{} {} {} m{}", int(p.deband), p.debandStrength, Narrow(HdrBoostStr(p.hdrBoost)), p.rtxHdrPeak, p.animMode); };
            const std::string got = say(Decide(Settings{}, src, kDisps[2].d, c, g)), own = o.err + say(Decide(o, Settings{}, src, kDisps[2].d, c, g));
            logic_test::Report(lt_counts_, got == r.want && own == r.moved, "a number, a limit or an Auto switch of the preset moves the plan", __FILE__, __LINE__, got + " -> " + own + r.own);
        }
    }
    {   // RTX VSR's Auto style is the preset's order: the first style this card loads; the user's own style wins
        std::string b = bytes("visuals"); b.insert(b.rfind('}'), ", \"orders\": [{\"type\": \"upscale.style\", \"order\": [\"nvidia.vsr.streaming\", \"nvidia.vsr.standard\"]}]\n"); const LadderOrder o = LadderOrderParse(bytes("types"), b, policy::builtin::kBinaryVersion); std::string got = o.err;
        for (int gi : { 0, 3 }) for (VsrStyle v : { VsrStyle::Auto, VsrStyle::HighBitrate }) { Settings s; s.vsrStyle = v; const Gpu g = MakeGpu(kGpus[gi]); Costs c; c.card = CardFactor(g.name, g.family); got += std::format("{}{}{} ", Decide(o, s, kSrcs[1].s, kDisps[0].d, c, g).srFamily, Decide(s, kSrcs[1].s, kDisps[0].d, c, g).srFamily, int(FamilyRow(g.family).vsrStreaming)); }
        logic_test::Report(lt_counts_, got == "211 111 010 110 ", "RTX VSR's Auto style is the preset's order", __FILE__, __LINE__, got);
    }
    {   // film grain: Auto's answer is the preset's autoOn (pushcore's Auto, 2), off as shipped; the user's own Off and On win
        std::string on = bytes("visuals"); on.insert(on.rfind('}'), ", \"autoOn\": [\"grainRemoval\"]\n"); const LadderOrder o = LadderOrderParse(bytes("types"), on, policy::builtin::kBinaryVersion); std::string got = o.err + o.unread;
        for (int v : { kAuto, kOff, 1 }) { Settings s; s.grainRemoval = v; got += std::format("{}{} ", Decide(o, s, kSrcs[0].s, kDisps[0].d, {}).grainRemoval, Decide(s, kSrcs[0].s, kDisps[0].d, {}).grainRemoval); }
        logic_test::Report(lt_counts_, got == "20 00 11 ", "Auto's film grain answer is the preset's autoOn", __FILE__, __LINE__, got);
    }
    {   // the upscaler level's top is the data's: a types file without level 4 plans level 3, one ladder step down from there is 2
        std::string t = bytes("types"); const std::string top = "{\"id\": \"4\", \"native\": \"4\"}, {\"id\": \"3\""; const size_t at = t.find(top); if (at != std::string::npos) t.replace(at, top.size(), "{\"id\": \"3\"");
        const Gpu g = MakeGpu(kGpus[0]); Costs c; c.card = CardFactor(g.name, g.family); std::string got;
        for (const char* preset : { "visuals", "smoothness" }) for (int code : { 0, 2 }) { const LadderOrder o = LadderOrderParse(t, bytes(preset), policy::builtin::kBinaryVersion); Running run; run.ladderUpCap = code; got += std::format("{}{} ", o.ok ? "" : o.err, Decide(o, {}, kSrcs[1].s, kDisps[0].d, c, g, run).srLevel); }
        logic_test::Report(lt_counts_, got == "3 2 3 2 ", "the upscaler level's top comes from the types data", __FILE__, __LINE__, got);
    }
    // S11 walk rule: at the half only the order's half type moves. A test policy (data only) whose half is fg.method (its type made a live
    // frame-rate type, its block before fg.multiplier) lets the real Decide move the method at the half; the built-in holds the running one
    {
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
        // B9b: an upscaler order that offers nothing this GPU runs still plans: the usual upscaler's plan (PlanBest) with its note, never an empty Choice; the input that reaches it (F8-2 merges the shipped providers a policy leaves out): a policy whose own row names every upscaler under a "when" that fails here. f03 (h, z): a host without pushcore's graph (stages 0) counts no base work, no cut guard and no composition (its engine row carries its own per-shown cost), as the full graph with those costs at 0; (e) a row the host's engine offers (CPU) plans by its own cost
        std::string v = bytes("visuals"), vr = v, vv = v; vv.insert(vv.rfind('}'), ", \"orders\": [{\"type\": \"fg.method\", \"order\": [\"nvidia.vfg\"]}]\n"); const LadderOrder vfg = LadderOrderParse(bytes("types"), vv, policy::builtin::kBinaryVersion); std::string off; for (const auto& i : vfg.types.find("upscale.method")->impls) off += (off.empty() ? "" : ", ") + ("{\"provider\": \"" + i.provider + "\", \"when\": {\"xess\": true}}"); v.insert(v.rfind('}'), ", \"orders\": [{\"type\": \"upscale.method\", \"order\": [" + off + "]}]\n"); const LadderOrder none =LadderOrderParse(bytes("types"), v, policy::builtin::kBinaryVersion); const Gpu g = MakeGpu(kGpus[0]); Costs c; c.card = CardFactor(g.name, g.family);
        vr.insert(vr.rfind('}'), ", \"orders\": [{\"type\": \"fg.method\", \"order\": [\"veyra.rife\"]}]\n"); const LadderOrder rife = LadderOrderParse(bytes("types"), vr, policy::builtin::kBinaryVersion); Gpu g0 = g; g0.stages = 0; Gpu ge = g0; ge.engineRows = { { "veyra.rife", 16, 0, { 2, 1, 0, true } } }; Costs c0 = c; c0.base4k = c0.guardScore = c0.compose4k = c0.coreTm4k = c0.rendererTm4k = 0;
        const Choice a = Decide(none, {}, kSrcs[0].s, kDisps[0].d, c, g), w = PlanWith<PlanText>(none, {}, kSrcs[0].s, kDisps[0].d, c, g, {}, UpscalerThatRuns(g, Upscaler::Auto)), h = Decide(vfg, {}, kSrcs[0].s, kDisps[0].d, c, g0), z = Decide(vfg, {}, kSrcs[0].s, kDisps[0].d, c0, g), e = Decide(rife, {}, kSrcs[0].s, kDisps[0].d, c, ge);
        CHECK(none.ok && a.budgetMs > 0 && a.srMethod == w.srMethod && a.multiplier == w.multiplier && a.predictedMs == w.predictedMs && a.sharperNote.find(L"offers none") != std::wstring::npos);
        CHECK(vfg.ok && h.multiplier == z.multiplier && h.predictedMs == z.predictedMs && h.multiplier >= 2 && rife.ok && e.fgProvider == "veyra.rife" && e.multiplier >= 2);
        const Choice nh = Decide({}, kSrcs[0].s, kDisps[0].d, c, g0); CHECK(nh.fgProvider == "nvidia.vfg" && nh.multiplier == h.multiplier);   // f04 H1: the shipped order offers a host without pushcore's graph the GPU's own VFG
        // f04 H2a: a host's engine row for a provider that also has a stored method is that method's row (Auto and a pin both reach it)
        Gpu gn = g0; gn.available = gn.hardware = g0.available & ~(1u << kCapVfg | 1u << kCapNvofFg); gn.engineRows = { { "nvidia.nvof", 8, 0, { 2, 1, 0, false } } }; Settings sn; sn.fgMethod = FgMethod::Nvof;
        const Choice na = Decide({}, kSrcs[0].s, kDisps[0].d, c, gn), np = Decide(sn, kSrcs[0].s, kDisps[0].d, c, gn); CHECK(na.fgProvider == "nvidia.nvof" && na.multiplier >= 2 && np.fgProvider == "nvidia.nvof" && np.multiplier == na.multiplier);
        { const auto one = [&](double pair, double pix = 1, bool runs = true) { auto r = EngineRowsOn({ { "nvidia.nvof", 8, 0, {}, 0, false, { Candidate{ { { "once", "false" } }, runs, { pair, 0, 0, false, 5 } } } } }, vfg.policy, 24, pix); r.resize(runs ? 1 : r.size() + 1); return r[0]; }; const EngineRow er = one(10), ov = one(40), half = one(10, 0.5), no = one(10, 1, false); CHECK(er.provider == "nvidia.nvof" && er.max == 8 && er.autoMax == 5 && er.cost.pairMs == 10 && ov.max == 8 && ov.autoMax == 1 && ov.cost.pairMs == 40 && half.autoMax == 8 && half.cost.perFrameMs == 2.5 && no.provider.empty()); }   // f04 H2b / F04-9: an engine's row from its candidates: max the engine's (a pin's bound), autoMax the most the share takes (0.8 of 41.7 ms: 10 + 4 x 5; past it 1), the pick's cost; 5 ms a frame per 4K output: half of it at half the size; a candidate that does not run: no row
        { Gpu ga = MakeGpu(kGpus[0]); Settings sp; sp.sharper = 2; const Choice a = Decide(sp, kSrcs[3].s, kDisps[0].d, c, ga); ga.stages &= ~settings::kStage_sr; const Choice b = Decide(sp, kSrcs[3].s, kDisps[0].d, c, ga), up = Decide(sp, kSrcs[0].s, kDisps[0].d, c, ga); CHECK(a.artifactReduction && !b.sr && up.sr && up.srLevel == 2); }   // f04: the same-size pass (artifact reduction) is pushcore's sr stage: another engine's host only enlarges
        { const LadderOrder sh = LadderOrderParse(bytes("types"), bytes("visuals"), policy::builtin::kBinaryVersion); Gpu gv = g0; gv.engineRows = gn.engineRows; bool nv = false; for (const FgRow& r : FgRows(sh.types, sh.policy, OrderFacts(gv, c), gv, FgQuality::Auto)) nv = nv || r.provider == "nvidia.nvof"; CHECK(sh.ok && gv.has(kCapVfg) && !nv); }   // f04 H2c: a host without pushcore's graph offers NVIDIA optical flow only where VFG does not run (the engine's own rule, as order data)
        { Gpu gh = g0; gh.stages = 0; gh.available = gh.hardware = 0; Gpu gc = gh; gc.stages = ~0u; const Choice ch = Decide({}, kSrcs[0].s, kDisps[2].d, c, gh), cc = Decide({}, kSrcs[0].s, kDisps[2].d, c, gc); CHECK(UpscalerThatRuns(gh, Upscaler::Auto) == Upscaler::Off && !ch.sr && !ch.hdr && cc.sr && cc.srMethod == Upscaler::Nis && cc.hdr && cc.hdrItm); }   // f04 H5: pushcore's shaders (NIS, PushMPC's curve) only where the host runs their stages
        { Gpu gr = g0; gr.available = gr.hardware = 1u << kCapRtxHdr; const Choice rh = Decide({}, kSrcs[0].s, kDisps[2].d, c, gr); CHECK(rh.hdr && !rh.hdrItm); }   // F04-16: a host without our curve but with RTX Video HDR plans RTX Video HDR
        { const Gpu g30 = MakeGpu(kGpus[2]), g20 = MakeGpu(kGpus[3]); Settings sp; sp.vsrStyle = VsrStyle::Streaming; const Choice a = Decide(sp, kSrcs[0].s, kDisps[0].d, c, g30), b = Decide(sp, kSrcs[0].s, kDisps[0].d, c, g20), au = Decide({}, kSrcs[0].s, kDisps[0].d, c, g20);
          CHECK(a.srFamily == int(VsrStyle::Streaming) && b.srFamily == int(VsrStyle::Standard) && au.srFamily == int(VsrStyle::HighBitrate)); }   // F04-32: RTX 20 loads the high bitrate style only: a pinned streaming style is the standard one there
        { Settings on, au; on.sdrToHdr = 1; Display sdr = kDisps[0].d; sdr.hdrRead = true; const Display& un = kDisps[0].d; const Gpu g5 = MakeGpu(kGpus[0]);
          CHECK(!Decide(on, kSrcs[0].s, sdr, c, g5).hdr && Decide(on, kSrcs[0].s, un, c, g5).hdr && !Decide(au, kSrcs[0].s, un, c, g5).hdr && !(sdr == un)); }   // F04-31: a pinned SDR to HDR goes off only on a display known to be SDR; Auto needs one known to be in HDR
        { Gpu gt = MakeGpu(kGpus[0]); const Choice a = Decide({}, kSrcs[1].s, kDisps[0].d, c, gt); gt.target = { 2560, 1440 }; const Choice b = Decide({}, kSrcs[1].s, kDisps[0].d, c, gt);
          CHECK(a.outW == 3840 && a.outH == 2160 && b.outW == 2560 && b.outH == 1440); }   // f04: a host that names its own output box is planned for it, not for the display
        { Gpu gn0 = MakeGpu(kGpus[0]); gn0.stages = 0; gn0.available = gn0.hardware = 1u << kCapVfg; gn0.shownMs4k = 1; Settings so; so.sharper = kOff; const Choice a = Decide({}, kSrcs[1].s, kDisps[0].d, c, gn0), b = Decide(so, kSrcs[1].s, kDisps[0].d, c, gn0);
          CHECK(!a.sr && a.multiplier >= 2 && a.multiplier == b.multiplier && a.predictedMs == b.predictedMs); }   // f04: a host without any upscaler costs the source's size
        { Gpu gs = g0; gs.stages = 0; Settings sp; sp.smoother = 2; const Choice a = Decide(sp, kSrcs[0].s, kDisps[0].d, c, gs); gs.shownMs4k = 1; const Choice b = Decide(sp, kSrcs[0].s, kDisps[0].d, c, gs); CHECK(a.multiplier == 2 && b.multiplier == 2 && b.predictedMs > a.predictedMs); }   // f04 H3: another engine's host's per-shown cost is its fact
        { Gpu gp = MakeGpu(kGpus[1]); gp.stages = kRoutes[kRouteNvl].stages; gp.available = gp.hardware = 1u << kCapRtxVsr | 1u << kCapVsrFamilies | 1u << kCapRtxHdr | 1u << kCapVfg; gp.shownMs4k = 1; Costs cp; cp.card = CardFactor(gp.name, gp.family); Settings sp; sp.fgMethod = FgMethod::Nvof; sp.deband = kOff; Settings s1 = sp; s1.sharper = 1; int lost = 0, walked = 0; for (double ms = 1; ms <= 16; ms += 0.5) { gp.engineRows = { { "nvidia.nvof", 8, 0, { ms, 0.5, 0, false } } }; const Choice a = Decide(sp, kSrcs[2].s, kDisps[0].d, cp, gp), b = Decide(s1, kSrcs[2].s, kDisps[0].d, cp, gp); lost += b.multiplier >= 2 && a.multiplier < 2; walked += a.multiplier >= 2 && a.fgMethod == FgMethod::Nvof && a.sr && a.srLevel < 4; } CHECK(lost == 0 && walked > 0); }   // F04-15: a pinned method that fits at a lower upscaler level is planned there (pinned values win; the frame rate is the last rung)
        { const auto at0 = [](const Settings& s, const Source& src, const Display& d, const Costs& c, const Gpu& g) { return PlanBest<PlanText>(policy::OrderOf(s.preset), s, src, d, c, g, {}); };   // F04-19: the pin walk (Decide) against the plan at code 0
          Gpu g5 = MakeGpu(kGpus[0]), g3 = MakeGpu(kGpus[2]); Costs c5, c3; c5.card = CardFactor(g5.name, g5.family); c3.card = CardFactor(g3.name, g3.family);
          Settings sn; sn.cleanUp = kNrAuto; sn.nrPriority = NrPriority::Performance; sn.smoother = 2; Source sp = kSrcs[2].s; sp.contentClass = 3; sp.contentConf = 0.9f;
          const Choice w = Decide(sn, sp, kDisps[5].d, c5, g5), z = at0(sn, sp, kDisps[5].d, c5, g5);
          CHECK(Reach({}, w) == 2 && Reach({}, z) < 2 && w.nrDials.size != z.nrDials.size);   // a pinned 2x delivered by shedding the NR size rung
          Settings s4; s4.smoother = 4; Source sw = kSrcs[1].s; sw.contentClass = 1; sw.contentConf = 0.9f;
          const Choice b = Decide(s4, sw, kDisps[6].d, c3, g3), b0 = at0(s4, sw, kDisps[6].d, c3, g3);
          CHECK(b.multiplier == 2 && b.srLevel == 2 && b.srLevel == b0.srLevel && b.predictedMs == b0.predictedMs); }   // F04-18: battery Light cuts the pin; its clamped plan at code 0 is kept (nothing shed)
        {   // F04-26: a walked plan carries the code it was made at, and the published next step starts there (the running code is still 0)
            Settings s; s.smoother = 4; Source src = kSrcs[2].s; src.contentClass = 1; src.contentConf = 0.9f; const Display& d = kDisps[0].d; const Gpu g5 = MakeGpu(kGpus[0]); Costs c5; c5.card = CardFactor(g5.name, g5.family) * 1.6;
            CoreIn in; in.display = &d; in.visW = src.w; in.visH = src.h; const PushCoreSettings cur = ToCore<PushCoreSettings>(s, Decide(s, src, d, c5, g5), in);
            step::PlanState st; const step::PlanFacts f{ 1000, 1000.0, LadderPos{ 0, false, false }, 0, 0, false, 0, false, false, false, 0, true, cur.fgBackend, false, cur };
            const step::PlanOut po = step::PlanTick(st, f, { s, src, d, c5, g5, WalkPolicy(policy::Resolve(s.preset)) });
            if (po.choice.costCode != 3 || po.costNext != 4) std::printf("  plan F04-26 walked base: plan's code %d (want 3), published %d (want 4)\n", po.choice.costCode, po.costNext);
            CHECK(po.choice.costCode == 3 && po.costNext == 4); }
        {   // F04-30: a pinned plan asked at a code the pin does not fit at is planned AT that code (the walk starts there), never at the next one; a pinned multiplier beside
            // NR, where the upscaler's level comes down only in the walk (a pinned method's comes down in StartPick, F04-28)
            Settings s; s.smoother = 2; s.cleanUp = kNrAuto; s.nrPriority = NrPriority::Performance; const Gpu g5 = MakeGpu(kGpus[0]); Costs c5; c5.card = CardFactor(g5.name, g5.family);
            Running r4, r5; r4.ladderUpCap = 4; r5.ladderUpCap = 5; const Choice a4 = Decide(s, kSrcs[2].s, kDisps[0].d, c5, g5, r4), a5 = Decide(s, kSrcs[2].s, kDisps[0].d, c5, g5, r5);
            CHECK(a4.costCode == 4 && a5.costCode == 5 && a4.multiplier == 2 && a5.multiplier == 2); }
        {   // F04-19 on the anime-capable cards, pinned methods (no pinned multiplier reaches the anime rung: 74088 inputs, R-f04j): (1) the walk invents no give-way:
            // AnimeStepKept's answer on a walked plan is the code-0 plan's (a walk only starts where that plan gave none); (2) a pinned method delivered only after shedding the anime
            // upscaler is planned at the anime code: upscale level, deband and NR size as at code 0
            int walked = 0, leak = 0, shed = 0, other = 0;
            for (const GpuRow& gr : { kGpus[11], lateAnime }) for (const auto& sr : kSrcs) for (const auto& dr : kDisps) for (int p = 0; p < 2; ++p) for (int m = 1; m < int(std::size(kFgFacts)); ++m) {
                Settings s; s.preset = p ? "smoothness" : "visuals"; s.fgMethod = FgMethod(m); Source src = sr.s; src.contentClass = 1; src.contentConf = 0.9f;
                const Gpu g = MakeGpu(gr); Costs c; c.card = CardFactor(g.name, g.family); const Display& d = dr.d; const auto hon = [&](const Choice& t) { return t.fgMethod == s.fgMethod && Reach({}, t) >= 2; };
                const Choice w = Decide(s, src, d, c, g), z = PlanBest<PlanText>(policy::OrderOf(s.preset), s, src, d, c, g, {});
                if (hon(z) || !hon(w)) continue;
                ++walked; leak += AnimeStepKept(s, src, d, c, g).gaveWayAt != (z.srMethod == Upscaler::Anime ? 0 : z.animeGaveWayAt);
                if (z.srMethod == Upscaler::Anime && w.srMethod != Upscaler::Anime) ++(w.srLevel == z.srLevel && w.deband == z.deband && w.nrDials.size == z.nrDials.size ? shed : other);   // other: planned at the anime code too, with another deband (R-f04j M3)
            } if (!walked || leak || !shed) std::printf("  plan F04-19 anime cards: walked %d, leak %d, shed at the anime code %d, with another deband %d\n", walked, leak, shed, other);
            CHECK(walked > 0 && leak == 0);
            CHECK(shed > 0); }
        // F33: the plan's intake (decide.h PlanIntake): an FG method outside kFgFacts, asked and running, plans as Auto with a note (Decide runs on
        // it only once the intake maps it); a valid pair passes unchanged
        const Choice want = Decide({}, kSrcs[0].s, kDisps[0].d, c, g);
        for (const int m : { -1, int(std::size(kFgFacts)), int(std::size(kFgFacts)) + 1 }) {
            Settings s; s.fgMethod = FgMethod(m); Running run; run.fgRunningMethod = m; const PlanIn in = PlanIntake<PlanText>(s, run);
            const bool mapped = in.s.fgMethod == FgMethod::Auto && in.run.fgRunningMethod == 0 && !in.note.empty();
            logic_test::Report(lt_counts_, mapped, "plan intake maps an FG method outside kFgFacts to Auto", __FILE__, __LINE__, std::to_string(m));
            const Choice r = mapped ? Decide(s, kSrcs[0].s, kDisps[0].d, c, g, run) : want;
            logic_test::Report(lt_counts_, !mapped || (r.fgMethod == want.fgMethod && r.multiplier == want.multiplier && r.smootherNote == in.note + want.smootherNote), "plan intake: Decide plans it as Auto with the note", __FILE__, __LINE__, std::to_string(m));
        }
        Settings ks; ks.fgMethod = FgMethod::Dlssg; Running kr; kr.fgRunningMethod = int(FgMethod::PushFlow); const PlanIn ki = PlanIntake<PlanText>(ks, kr);
        CHECK(ki.s.fgMethod == FgMethod::Dlssg && ki.run.fgRunningMethod == int(FgMethod::PushFlow) && ki.note.empty());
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
    {   // a17a: the scenario rows (plan_scenarios.json), each row's Line() after the grid's own; c02b: a table file beside it by name
        const std::string here = __FILE__; std::string err; int rows = 0, bad = 0, contracts = 0, failed = 0;
        const auto load = [&](const char* name, JValue& doc) {
            std::ifstream f(here.substr(0, here.find_last_of("\\/") + 1) + name, std::ios::binary); std::string e;
            const bool ok = f && JsonParse(std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()), doc, e);
            if (!ok) err += std::string(" ") + name + " " + e; return ok; };
        // c05q (RULING C05-10): every plan_scenarios*.json beside this file, by name, read the same way: all files' rows, then all contracts
        std::vector<std::pair<std::string, JValue>> docs; JValue routes; bool read = load("dlssg_route.json", routes);
        for (const auto& e : std::filesystem::directory_iterator(here.substr(0, here.find_last_of("\\/") + 1))) if (const std::string n = e.path().filename().string(); n.starts_with("plan_scenarios") && n.ends_with(".json")) docs.emplace_back(n, JValue{});
        std::sort(docs.begin(), docs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (auto& [n, d] : docs) read = load(n.c_str(), d) & read;
        const auto with = [&](const JValue& r, auto use) {   // the row's inputs, read once for every kind of row
            RunIn run; Source src1; Display d; Costs c; Gpu g;
            bad += UnknownKeys(r, { "id", "of", "settings", "vars", "run", "source", "display", "costs", "learned", "gpu", "expect" }) + FillSettings(run.s, r.get("settings")) + Fill(run, r.get("run"), kRunFields) + Fill(src1, r.get("source"), kSrcFields) + Fill(d, r.get("display"), kDispFields) + Fill(c, r.get("costs"), kCostFields);
            bad += MeasuredCard(c); bad += FillVars(run.s, r.get("vars")) + FillLearned(c, r.get("learned")) + Fill(g, r.get("gpu"), kGpuFields); bad += GpuCaps(g, r.get("gpu"));
            return use(run, src1, d, c, g); };
        const auto plan = [&](const JValue& r) { return with(r, [](const RunIn& run, const Source& src1, const Display& d, const Costs& c, const Gpu& g) { return Decide(run.s, src1, d, c, g, run.r); }); };
        const auto tick = [&](const JValue& r) { return with(r, [](const RunIn& run, const Source& src1, const Display& d, const Costs& c, const Gpu& g) {
            CoreIn in; in.display = &d; in.visW = src1.w; in.visH = src1.h; const PushCoreSettings cur = ToCore<PushCoreSettings>(run.s, Decide(run.s, src1, d, c, g, run.r), in);
            step::PlanState st; return step::PlanTick(st, { 1000, 1000.0, {}, 0, run.r.ladderUpCap, false, 0, false, false, false, 0, true, cur.fgBackend, false, cur }, { run.s, src1, d, c, g, WalkPolicy(policy::Resolve(run.s.preset)) }); }); };
        const auto row = [&](std::string_view id) { const JValue* p = nullptr; for (auto& [n, d] : docs) if (const JValue* a = d.get("contracts")) for (const JValue& r : a->a) if (r.str("id") == id) p = &r; return p; };
        // c02c: every row's plan by its id first (unique over rows and contracts), so a contract row may relate to any row
        std::map<std::string, Choice> all; const auto keep = [&](const JValue& r) { const Choice p = plan(r); bad += !all.emplace(r.str("id", "?"), p).second; return p; };
        // c05q: each file's rows of one section in file order; a row with anything not taken names itself and its file; a file with none counts
        const auto each = [&](const char* key, auto fn) { if (read) for (auto& [n, d] : docs) if (const JValue* a = d.get(key)) for (const JValue& r : a->a) {
            const int b = bad; fn(r); if (bad > b) std::printf("  plan row %s (%s): %d not taken\n", r.str("id", "?").c_str(), n.c_str(), bad - b); } };
        for (auto& [n, d] : docs) if (const JValue *rs = d.get("rows"), *cs = d.get("contracts"); read && (rs ? rs->a.size() : 0) + (cs ? cs->a.size() : 0) == 0) ++bad, std::printf("  plan file %s: no rows\n", n.c_str());
        each("rows", [&](const JValue& r) { grid.text += Line(r.str("id", "?"), keep(r)); ++rows; });
        // a17b: the plan contract rows: the same inputs, then each named result field against its condition
        each("contracts", [&](const JValue& r) { keep(r); });
        each("contracts", [&](const JValue& r) { failed += Expect(r, all.at(r.str("id", "?")), kOutFields, bad, all); ++contracts; });
        each("ticks", [&](const JValue& r) { failed += Expect(r, tick(r), kTickOut, bad); ++contracts; });
        // c02: the DLSS-G backend chooser's own rows (kRouteFields says why they are not Decide's), c02b: in its own table file
        if (const JValue* cs = read ? routes.get("rows") : nullptr) for (const JValue& r : cs->a) {
            RouteIn in; bad += UnknownKeys(r, { "id", "of", "route", "expect" }) + Fill(in, r.get("route"), kRouteFields); failed += Expect(r, pmu::ChooseDlssgRoute(in), kRouteOut, bad); ++contracts; }
        std::printf("  plan scenarios: %d rows, %d contract rows (%d failed), %d fields or words not taken%s%s\n", rows, contracts, failed, bad, read ? "" : ", not read: ", err.c_str());
        CHECK(read && rows > 0 && contracts > 0 && failed == 0 && bad == 0);
        // c05q (RULING C05-14): the q.p597 rows sit 2 ms over the Medium edge (past the 1.5 ms tier hold): the edge found
        // by bisection over the same plan (q.p597.withR2's inputs without a running tier), ms per scale unit on q.p597.ref; a moved edge fails here
        const JValue *base = row("q.p597.withR2"), *pin = row("q.p597.ref");
        const auto at = [&](const JValue* r, double sc, int runQ = -1, int runM = 0) { JValue x = *r, tier; std::erase_if(x.o, [](const auto& kv) { return kv.first == "run"; });
            if (std::string e; runQ >= 0 && JsonParse(std::format("{{\"fgRunningMethod\": 1, \"fgRunningQ\": {}, \"fgRunningMult\": {}}}", runQ, runM), tier, e)) x.o.emplace_back("run", tier);
            for (auto& [k, v] : x.o) if (k == "learned") for (auto& [s, f] : v.o) if (s == "FgScale1") f.n = sc; return plan(x); };
        double lo = 0.2, hi = 4.0, msPer = 0; int M = 0; bool found = base && pin, inRows = true;
        if (found) { const Choice clo = at(base, lo), chi = at(base, hi); M = clo.multiplier; found = clo.fgMethod == FgMethod::Vfg && clo.fgQuality == 1 && !(chi.fgQuality == 1 && chi.multiplier == M);
            for (int i = 0; i < 40 && found; ++i) { const double mid = 0.5 * (lo + hi); const Choice m = at(base, mid); (m.fgQuality == 1 && m.multiplier == M ? lo : hi) = mid; }
            msPer = (at(pin, lo * 1.1).predictedMs - at(pin, lo).predictedMs) / (lo * 0.1); found = found && all.at("q.p597.ref").multiplier == M; }
        const double sc2 = lo + 2.0 / std::max(1e-9, msPer);   // the old check's input: the true Medium plan 2 ms over the edge
        for (auto& [n, d] : docs) if (const JValue* a = d.get("contracts")) for (const JValue& r : a->a) if (r.str("id").starts_with("q.p597.")) {
            const JValue *l = r.get("learned"), *f = l ? l->get("FgScale1") : nullptr; inRows = inRows && f && std::fabs(f->n - sc2) <= 5e-5; }   // the literal's 4 decimals
        std::printf("  plan p597 edge: %dx edge %.5f, %.3f ms per unit, the rows' FgScale1 want %.5f (%s)\n", M, lo, msPer, sc2, inRows ? "all q.p597 rows there" : "a q.p597 row is not");
        CHECK(found && msPer > 0 && inRows);
        // c05t (RULING C05-50): P583's knife edge as a relation over -2..2 ms around that edge: with no running tier or Low running Medium wins up to the
        // edge alone (a raise gets no slack); Medium running stays at its multiplier up to kTierHoldMs over it (no swing inside the hold flips the tier), then Low.
        // ms = the product's Medium cost at that multiplier (FgCost); msPer above is a whole plan's, whose VSR level and guard flow give way (fewer ms per unit)
        std::string wrong; const double fgPer = !base ? 0.0 : with(*base, [&](const RunIn&, const Source&, const Display& d, const Costs& c, const Gpu&) { return FgCost(c, FgMethod::Vfg, 1, M, Pix(d.width, d.height)) / c.fgScale[kKeyVfgMed]; });
        std::printf("  plan P583 edge: %.3f ms per unit of frame generation\n", fgPer); found = found && fgPer > 0;
        for (int i = -40; i < 40 && found; ++i) for (int runQ : { -1, 0, 1 }) {
            const double over = (i + 0.5) * 0.05; const Choice p = at(base, lo + over / fgPer, runQ, M); const bool medium = over < (runQ == 1 ? kTierHoldMs : 0.0);
            if (p.fgMethod != FgMethod::Vfg || p.fgQuality != int(medium) || (medium && p.multiplier != M)) wrong += std::format(" {:+.3f} ms from q{}: q{} {}x;", over, runQ, p.fgQuality, p.multiplier);
        }
        if (!wrong.empty()) std::printf("  plan P583 knife edge:%s\n", wrong.c_str());
        CHECK(found && wrong.empty());
    }
    {   // c05 (C05-5a): the stored records ChooseDlssgRoute reads (dlssg_route.h Read / WriteDlssgRoute; the self-test cache beside them: unlock.cpp), each
        // row on a fresh scratch registry root (own_root.h; never the user's settings): a Port record written by one port version, read by an open of another
        using pmu::DlssgRoute; const std::wstring card = pmu::SelfTestKey(0x10DE, 0x1E07, L"32.0.15.6094"), p43 = pmu::PortSelfTestKey(card, L"0.4.3");
        struct StoreRow { const char* id; bool wrote43, open43; uint32_t runs, crashes; DlssgRoute route; std::vector<const wchar_t*> note; };   // note: words the drop note names (none: no note)
        const StoreRow kStore[] = { { "P348.port042.open042", false, false, 4, 1, DlssgRoute::Transfusion, {} },
            { "P348.port042.open043", false, true, 0, 0, DlssgRoute::Port, { L"older port version", L"0.4.3", L"measured again" } }, { "P348.port043.open043", true, true, 4, 1, DlssgRoute::Transfusion, {} } };
        for (const StoreRow& r : kStore) {   // each also: the Transfusion record stays per card + driver (4 runs, 2.0 ms), whatever the port wrote
            pm::test::OwnRoot s(L"route"); std::wstring stored; const std::wstring open = r.open43 ? p43 : card;
            pmu::WriteDlssgRoute(DlssgRoute::Transfusion, card, { 4, 0, 0, 2.0 }); pmu::WriteDlssgRoute(DlssgRoute::Port, r.wrote43 ? p43 : card, { 4, 0, 1, 1.0 });
            RouteIn in; in.portUsable = in.portPassed = true; in.transfusion = pmu::ReadDlssgRoute(DlssgRoute::Transfusion, card); in.port = pmu::ReadDlssgRoute(DlssgRoute::Port, open, nullptr, &stored);
            const std::wstring note = pmu::PortRouteDropWhy(stored, open, card, L"0.4.3"); const RouteOut c = pmu::ChooseDlssgRoute(in);
            bool ok = in.port.runs == r.runs && in.port.crashes == r.crashes && c.route == r.route && r.note.empty() == note.empty() && in.transfusion.runs == 4 && in.transfusion.msPerGen == 2.0;
            for (const wchar_t* w : r.note) ok = ok && note.find(w) != std::wstring::npos;
            if (!ok) std::printf("  dlssg store %s: port runs %u crashes %u, route %ls, note \"%ls\"\n", r.id, in.port.runs, in.port.crashes, pmu::DlssgRouteName(c.route), note.c_str());
            CHECK(ok);
        }
    }
    logic_test::Golden(lt_counts_, grid.text, __FILE__, "plan_grid", "PLAN_GRID_REF", __LINE__);
    logic_test::Golden(lt_counts_, grid.cheaper, __FILE__, "plan_cheaper", "PLAN_CHEAPER_REF", __LINE__);
}
