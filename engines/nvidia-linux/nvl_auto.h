// pushmpc.Enhance, backend "nvidia" on Linux: what the GPU can run, and Auto through the one plan (logic/auto/decide.h): this file
// hands it this engine's facts and reads its answer back. No rule of its own. Pure C++: nvl_test.cpp checks it.
//
// GPU rows (schema/gpu.json archs: compute capability + name, from the CUDA driver):
//   RTX 50 (12.x), RTX 40 (8.9), Hopper (9.0), Blackwell data centre (10.x): RTX VSR, RTX Video HDR, VFG native.
//   RTX 30 (8.6): RTX VSR, RTX Video HDR; VFG through the Linux port of VfgAmpereCompat, only after its self-test passed.
//   RTX 20 (7.5, not GTX 16): RTX VSR, RTX Video HDR; no VFG (SASS-only for SM89+): interpolation from rife / portable.
//   GTX 16 (7.5 "GTX"), A100 (8.0 has no VFG either): VSR where it loads; else nothing from this backend.
#pragma once
#include <algorithm>
#include <cstdio>
#include <optional>
#include <sstream>
#include <string>
#include "../../logic/auto/decide.h"          // the one plan (Decide, NoText)
#include "../../logic/auto/learned_costs.h"   // what this PC measured, as the plan counts it
#include "../../logic/measure/live_cost.h"    // FilmRows
#include "../../logic/auto/policy_set.h"      // the user's preset: its order (data)
#include "../../logic/picture/areas.h"
#include "../../logic/picture/colour_vision.h"
#include "../../logic/settings/settings_abi.h"   // PM_SMOOTHER_AUTO / _OFF
#include "../../logic/settings/core_wire.h"   // pm::wire::Values (path-independent, like hud_lock.h)
#include "nvl_colour.h"

namespace pmvs::nvl {

// The GPU's row of the one GPU table (schema/gpu.json archs through caps.h ArchOf: compute capability + name -> family, the card
// factor of a card the name table does not know, the words the engine logs). RTX VSR, RTX Video HDR and NVOFA need an RTX family
// (pm::Rtx: tensor cores, Turing RTX and newer, data centre rows included); GTX 16 is tried anyway (the load says no) only when asked.
inline pm::gpu::Arch ArchOf(int major, int minor, const std::string& name) { return pm::ArchOf(pm::gpu::kCudaVendor, major, minor, std::wstring(name.begin(), name.end())); }

// What this route adds to the plan's own costs (logic/auto/costs.h): the upload, the two conversions and the readback of every output
// frame (CUDA copies over PCIe, overlapped; overheadPerOutput4k is the GPU-side share at 4K), and the optical-flow tier.
struct Costs {
    double overheadPerOutput4k = 0.35;              // conversion + copy engine share per output frame at 4K; NEEDS MEASUREMENT (F04-3/F04-4; the host's caps.h Gpu::shownMs4k)
    double card = 1.0;
    // NVIDIA optical flow + our warp (the fast tier on GPUs without VFG): both directions of NVOFA at a 1080p source per
    // source frame, one warped frame at a 4K output. Priors (NVOFA is fixed-function: per class, not per card factor);
    // the engine measures both with CUDA events and Auto then uses the measurement (flowMeasured / warpMeasured > 0).
    double nvofPair1080 = 3.0, warp4k = 0.35;
    double flowMeasured = 0, warpMeasured = 0;      // ms at the measured source / output size (as is)
    // the player's work per SHOWN frame at 4K on the same GPU (plan_costs.h ShowCost, RTX 5090 priors): a window's
    // desktop composition, and mpv's HDR to SDR tone map (this route hands HDR sources on as HDR; mpv maps them for an SDR
    // display)
    double compose4k = pm::costs::prior<pm::costs::Id::Compose4k>(), rendererTm4k = pm::costs::prior<pm::costs::Id::RendererToneMap4k>();
    pm::first::Base first = pm::first::Current().base;   // what every other method costs on this card, before a measurement (CardCosts)
    pm::measure::StoredCosts here; pm::learned::Who who;   // what films and trials measured here (HereCosts); who without a card: nothing is read
};
inline constexpr const char* kEngine = "nvidia-linux";   // CostKey.engine, of a film of 8 bits
// ten bits are other work for each of its stages (the conversions, RTX VSR, the made pictures): figures of their own
inline std::string EngineOf(bool tenBit) { return std::string(kEngine) + (tenBit ? ".10bit" : ""); }
// The driver's own number, out of what its kernel module says of itself ("NVRM version: NVIDIA UNIX x86_64 Kernel Module  595.71.05  <date>", the open one "... Open Kernel Module for x86_64
// 595.71.05 ..."): the first word that is numbers with dots between them; "" where there is none
inline std::string DriverIn(const std::string& text)
{
    std::istringstream words(text.substr(0, text.find('\n'))); std::string w;
    while (words >> w) if (w.find('.') != w.npos && w.find_first_not_of("0123456789.") == w.npos && w.front() != '.' && w.back() != '.') return w;
    return {};
}
// where the optical flow's costs are in the one store: ms per pair at the source's size ("flow"), per made picture at the output's ("warp"). targetH: the height asked
// for, as a reader knows it before a plan
struct FlowAt {
    std::string card, driver; bool tenBit = false; int w = 0, h = 0, outH = 0;
    pm::measure::CostKey key(const char* part) const { return { card, EngineOf(tenBit), "nvidia.nvof", part, 2, w, h, 0, outH }; }
};
// ... and where the last step's are once Colour vision assist is laid over each picture in it ("vision"): ms per picture that leaves, at its size. The whole step, the pictures' way into 4:2:0 with it: the card does both in one
inline pm::measure::CostKey SeenKey(const std::string& card, bool tenBit, int w, int h) { return { card, EngineOf(tenBit), "push.vision", "", 0, w, h, w, h }; }
// the costs of the card the driver names
inline Costs CardCosts(const std::string& name, const pm::gpu::Arch& a) { Costs c; c.first = pm::FirstCostsOf(std::wstring(name.begin(), name.end()), a.family, a.card); c.card = c.first.card; return c; }
// the optical-flow tier as this engine's candidate (logic/auto/candidates.h; its class: the types data's "fg.candidate" rank row): the
// flow once per source frame (src = source pixels / 1080p), one warp per generated frame, per output pixel; measured (as is), else the priors
inline pm::Candidate NvofCandidate(const Costs& c, double srcPix1080)
{
    return { { { "tier", "nvofa" }, { "once", "false" } }, true,
             { c.flowMeasured > 0 ? c.flowMeasured : c.nvofPair1080 * srcPix1080, c.warpMeasured > 0 ? c.warpMeasured : 0, 0, false, c.warpMeasured > 0 ? 0 : c.warp4k * c.card } };
}
inline constexpr int kFlowMaxK = 8;   // the optical-flow tier's most
// the VFX VideoSuperRes QualityLevel for a style and tier (PushFPS videoSrQualityFor)
inline int VsrQualityLevel(int style, int tier)
{
    tier = std::clamp(tier, 1, 4);
    return style == 1 ? 15 + tier : style == 2 ? (tier <= 2 ? 21 : 23) : tier;
}

struct Caps {
    uint32_t family = pm::kFamUnknown;   // the GPU table's family (ArchOf)
    bool vsr = false;     // VideoSuperRes loaded
    bool hdr = false;     // TrueHDR loaded
    bool vfg = false;     // VideoFrameGeneration usable (native, or the Ampere compat with its self-test passed)
    std::string vfgWhy;   // why not
    std::string netsWhy;  // why neither vsr nor hdr, where the driver lacks the name their networks ask for (os::DriverByName)
    bool nvof = false;    // NVIDIA optical-flow hardware through the driver's library (the fast tier)
};
inline constexpr double kHdrPeakLeast = 400, kHdrPeakMost = 2000;   // RTX Video HDR's limits, cd/m2
struct Settings {
    bool enable = true;
    std::string preset = pm::Settings{}.preset;   // the Auto preset's id (policy_set.h), the user's own included
    int smoother = PM_SMOOTHER_AUTO;   // Auto, Off or 2..16 (VFG; the optical-flow tier stops at 8)
    int sharper = 0;        // 0 Auto, 1..4 fixed VSR level, -1 off
    int fgQuality = -1;     // -1 Auto, 0 Low, 1 Medium, 2 High
    int fgMethod = -1;      // -1 Auto (VFG where it runs, else optical flow), 0 VFG, 1 optical flow (NVOF + warp)
    int sdrToHdr = 0;       // 0 Auto (on when the output is HDR), 1 on, -1 off
    int vsrStyle = -1;      // -1 Auto, 0 standard, 1 high bitrate, 2 streaming
    int targetH = 2160;     // the upscale target height (Screen = the display's when known, else 2160)
    int targetW = 0;        // the host's own output width with it (Kodi); 0: the 16:9 width of targetH
    bool targetScreen = true;   // UpscaleTarget Screen: the display's size decides (TargetForDisplay)
    double hdrPeak = 1000;  // RTX Video HDR peak (cd/m2)
    bool hdrPeakSet = false;    // the user chose it (else the display's peak when mpv reports one)
    bool twoSteps = false, above = false;   // the optional ways to enlarge (methods.h PickSrWay)
    pm::areas::Wish areas;  // "Areas left alone"
    pm::vision::Wish seen;  // Colour vision assist over every picture that leaves: for the host to set, where the film is one to lay it over and nothing behind this engine does it (ToNvl leaves it off)
    pm::GrainMs grain;      // what film grain removal takes in front of this engine, on the same card (grain_front.h GrainBeside)
    int hudLock = 2;        // HUD Lock (pushmpc::hud::Mode): 0 off, 1 on, 2 Auto (the default)
    pm::wire::Values wire;  // the wire rows (pushcore's E-ABI settings, logic/settings/core_wire.h), read as every host reads them;
                            // this engine is not a pushcore host, so none of them has a consumer here yet (Auto = kUnset)
};
struct Source { int w = 1920, h = 1080; double fps = 23.976; bool hdr = false; bool tenBit = false; };
// refreshHz <= 0: unknown. vrr: not detectable on Linux (fixed refresh assumed). fullscreen: mpv's fullscreen property
// (display_fs from pushmpc-display.lua); unknown = a window
struct Display {
    double refreshHz = 0; bool vrr = false, hdr = false, hdrRead = false, fullscreen = false;   // hdrRead: the host was told whether the output is HDR
    void ReadHdr(int displayHdr) { hdr = displayHdr > 0; hdrRead = displayHdr >= 0; }   // a host's display_hdr: 1 / 0; -1: it cannot tell
};

struct Plan {
    int k = 1, vfgQuality = 1;
    bool vsr = false; int vsrLevel = 0, vsrStyle = 0, vsrQuality = 0;
    pm::SrWay way = pm::SrWay::Once; pm::Extent via{};   // the optional way VSR enlarges by, and the size it goes through
    int outW = 0, outH = 0;
    bool hdr = false;            // RTX Video HDR (SDR source, HDR output)
    bool interpElsewhere = false;   // this backend upscales only: interpolation by ml / rife / portable before it
    bool nvof = false;              // frames generated by NVIDIA optical flow + our warp (no VFG on this GPU, or asked for)
    int hudLock = 0;                // HUD Lock (pushmpc::hud::Mode: 0 off, 1 on, 2 Auto); Decide: the setting when frames are generated
    pm::areas::Wish areas;          // the areas left alone, when frames are generated
    pm::vision::Wish seen; bool seenFits = true;   // Colour vision assist, as it runs: the user's own, so it stays on where not even the film's own pictures keep up with it, and the app says so
    double seenMs = 0, seenLeftMs = 0;   // what it takes of each picture, and what there is for it: for the app, where the film does not keep up
    double predictedMs = 0, budgetMs = 0;
    std::string why;
    bool Works() const { return k > 1 || vsr || hdr; }   // the engine changes something of the film; else its host leaves it closed. The assist alone is no reason to load NVIDIA's parts: our Vulkan engine does that
};

// UpscaleTarget Screen (sizes.h ScreenTarget); an unknown display height: 4K
inline int TargetForDisplay(int displayHeight) { return int(pm::kTargets[displayHeight <= 0 ? pm::kTarget4k : pm::ScreenTarget(uint32_t(displayHeight))].h); }

// the box the picture is enlarged into, and the size it has then where Auto or the user enlarges: what is known of the finished picture before the plan
inline pm::Extent TargetOf(const Settings& s) { return { uint32_t(s.targetW > 0 ? s.targetW : (s.targetH * 16 + 8) / 9), uint32_t(s.targetH) }; }
inline pm::Extent FinishedSize(const Settings& s, const Source& src, const Caps& caps) { const pm::Extent film{ uint32_t(src.w), uint32_t(src.h) }; return caps.vsr && s.sharper >= 0 ? pm::Enlarged(film, TargetOf(s)) : film; }

inline pm::Costs CardCosts(const Costs& c) { pm::Costs pc(c.first); pc.card = c.card; if (!c.who.card.empty()) pm::learned::Load(c.here, c.who, pc); return pc; }

// Colour vision assist as the kernel reads it (nvl_colour.h SeenBlock); how: how the pictures that leave hold light
inline Seen SeenFor(const pm::vision::Wish& wish, pm::Light how)
{
    const pm::vision::Numbers n = pm::vision::NumbersOf(wish, how); Seen s{};
    for (int y = 0; y < kRgb; ++y) for (int x = 0; x < kRgb; ++x) s.row[y][x] = n.row[y][x];
    s.power = how == pm::Light::Pq ? 0.f : float(pm::hdr::SdrCurve::kPower);
    return s;
}
// ... and for the plan: what it took here over pictures of the finished size, else the card's first estimate
inline pm::ShownMs SeenMs(const Settings& s, const Source& src, const Caps& caps, const Costs& c, const pm::Costs& pc)
{
    if (!s.seen.On()) return {};
    const pm::Extent out = FinishedSize(s, src, caps); pm::ShownMs is;
    if (const auto here = c.here.of(SeenKey(c.who.card, src.tenBit, int(out.w), int(out.h)), c.who.driver, {})) { is.ms = here.ms; is.here = true; }
    else { is.ms = pc.vision4k * pc.card * pm::Pix(out.w, out.h); is.off = pc.off[size_t(pm::first::Id::Vision4k)]; is.guess = true; }
    return is;
}

// Auto: the facts of this engine in (its route's stages, what loaded, the optical-flow tier as its engine row, its cost per shown frame, the
// output box), the plan's answer in this engine's words out
inline Plan Decide(const Settings& s, const Source& src, const Display& d, const Caps& caps, const Costs& c)
{
    const pm::LadderOrder& ord = pm::policy::OrderOf(s.preset);
    pm::Settings ps = pm::ForRoute(pm::Settings{}, pm::kRouteNvl);
    ps.smoother = s.smoother == PM_SMOOTHER_AUTO ? pm::kAuto : s.smoother == PM_SMOOTHER_OFF ? pm::kOff : s.smoother;
    ps.sharper = s.sharper == 0 ? pm::kAuto : s.sharper < 0 ? pm::kOff : s.sharper;
    ps.fgQuality = s.fgQuality < 0 ? pm::FgQuality::Auto : pm::FgQuality(s.fgQuality);
    ps.fgMethod = s.fgMethod == 0 ? pm::FgMethod::Vfg : s.fgMethod == 1 ? pm::FgMethod::Nvof : pm::FgMethod::Auto;
    ps.sdrToHdr = s.sdrToHdr == 0 ? pm::kAuto : s.sdrToHdr < 0 ? pm::kOff : 1;
    ps.twoSteps = s.twoSteps ? 1 : pm::kAuto; ps.supersampling = s.above ? 1 : pm::kAuto;
    ps.vsrStyle = s.vsrStyle < 0 ? pm::VsrStyle::Auto : pm::VsrStyle(s.vsrStyle);
    pm::Source pv; pv.w = uint32_t(src.w); pv.h = uint32_t(src.h); pv.fps = src.fps > 1 ? src.fps : pm::kFilmFps; pv.hdr = src.hdr; pv.tenBit = src.tenBit;
    pm::Display pd; pd.refreshHz = d.refreshHz > 1 ? d.refreshHz : pm::kDesktopHz; pd.vrr = d.vrr; pd.hdr = d.hdr; pd.hdrRead = d.hdrRead; pd.fullscreen = d.fullscreen;
    pm::Gpu g; g.family = caps.family; g.stages = pm::kRoutes[pm::kRouteNvl].stages;
    g.available = g.hardware = (caps.vsr ? 1u << pm::kCapRtxVsr | 1u << pm::kCapVsrFamilies : 0u) | (caps.hdr ? 1u << pm::kCapRtxHdr : 0u) | (caps.vfg ? 1u << pm::kCapVfg : 0u);
    g.target = TargetOf(s);
    // per shown frame: this route's conversion and readback, a window's desktop composition, mpv's tone map of an HDR source on an SDR display
    g.shownMs4k = c.overheadPerOutput4k + (d.fullscreen ? 0.0 : c.compose4k) + (src.hdr && !d.hdr ? c.rendererTm4k : 0.0);
    pm::Costs pc = CardCosts(c);
    pm::TakeGrain(s.grain, ps, pc, pv.w, pv.h, FinishedSize(s, src, caps));
    if (caps.nvof) g.engineRows = { { "nvidia.nvof", kFlowMaxK, 0, {}, 0, false, { NvofCandidate(c, double(src.w) * src.h / (double(pm::kFullHdW) * pm::kFullHdH)) } } };
    if (const pm::ShownMs seen = SeenMs(s, src, caps, c, pc); seen.ms > 0) { pm::EngineRow all; all.provider = kEngine; all.each.vision = seen; g.engineRows.push_back(std::move(all)); }   // no way to make pictures: what every picture gets, whoever made it
    const pm::Choice p = pm::Decide<pm::NoText>(ord, ps, pv, pd, pc, g);
    Plan r;
    r.k = std::max(1, p.multiplier); r.nvof = r.k >= 2 && p.fgProvider == "nvidia.nvof"; r.vfgQuality = r.nvof ? 1 : p.fgQuality;   // the flow tier has no quality steps
    r.vsr = p.sr;
    r.vsrLevel = r.vsr ? p.srLevel : 0; r.vsrStyle = p.srFamily; r.vsrQuality = r.vsr ? VsrQualityLevel(r.vsrStyle, r.vsrLevel) : 0;
    r.outW = r.vsr ? int(p.outW) : src.w; r.outH = r.vsr ? int(p.outH) : src.h;
    const pm::SrWayPick path = r.vsr ? pm::PickSrWay(pm::UpRowOf(p.srMethod), { s.twoSteps, s.above }, { pv.w, pv.h }, { p.outW, p.outH }) : pm::SrWayPick{};
    r.way = p.srWay; if (r.way != pm::SrWay::Once) r.via = path.via;
    r.hdr = p.hdr; r.hudLock = r.k >= 2 ? s.hudLock : 0; if (r.k >= 2) r.areas = s.areas;
    const pm::ShownStep& eyes = p.each.vision; if (s.seen.On() && eyes.on) { r.seen = s.seen; r.seenFits = eyes.fits; }
    if (s.seen.On()) { r.seenMs = SeenMs(s, src, caps, c, pc).ms; r.seenLeftMs = eyes.leftMs; }
    r.interpElsewhere = s.smoother != PM_SMOOTHER_OFF && !caps.vfg && !caps.nvof;
    r.predictedMs = p.predictedMs; r.budgetMs = p.budgetMs;
    const pm::FgSearch& m = p.fgSearch; const std::string at = "x" + std::to_string(m.stopAt);
    const std::string stop = s.smoother == PM_SMOOTHER_OFF ? "Frame generation is off" : r.interpElsewhere ? "no VFG on this GPU (" + caps.vfgWhy + ") and no optical-flow hardware: interpolation by ml / rife / portable, this backend upscales"
        : s.smoother >= 2 ? r.k < s.smoother ? pm::stored::Bytes(p.stoppedAt) : "your setting" : m.overRefresh ? at + " is over the display's refresh" : m.stopAt ? at + " does not fit the GPU budget" : "the most this backend makes";
    char b[512];
    snprintf(b, sizeof(b), "x%d%s, VSR %s, RTX Video HDR %s, %dx%d, predicted %.2f of %.2f ms; stopped at: %s%s",
             r.k, r.k < 2 ? "" : r.nvof ? " optical flow (NVOFA + warp)" : r.vfgQuality >= 2 ? " VFG High" : r.vfgQuality <= 0 ? " VFG Low" : " VFG Medium",
             r.vsr ? ("level " + std::to_string(r.vsrLevel) + (r.vsrStyle == 1 ? " high bitrate" : r.vsrStyle == 2 ? " streaming" : "")).c_str() : caps.vsr ? "off" : caps.netsWhy.empty() ? "not available" : ("not available (" + caps.netsWhy + ")").c_str(),
             r.hdr ? "on" : "off", r.outW, r.outH, r.predictedMs, r.budgetMs, stop.c_str(), m.lastFit > r.k ? (" (x" + std::to_string(m.lastFit) + " would not show frames shorter)").c_str() : "");
    r.why = b;
    if (!path.note.empty()) r.why += "; " + pm::stored::Bytes(path.note);
    if (!r.seenFits) r.why += pm::Printed("; Colour vision assist stays on, too slow here: %.2f ms a picture, %.2f ms are left for it", r.seenMs, r.seenLeftMs);
    return r;
}

// What RTX Video HDR will take of the card for each picture, where this film is to be shown in it: asked before the plan, for whoever takes grain out in front (engines/grain/wish.h ShownAs). None: the film keeps its light
inline std::optional<double> HdrMs(const Settings& s, const Source& src, const Display& d, const Caps& caps, const Costs& c)
{
    Settings alone = s; alone.grain = {}; const Plan p = Decide(alone, src, d, caps, c); if (!p.hdr) return {};
    const pm::Costs pc = CardCosts(c); return pc.hdr4k * pc.card * pm::Pix(uint32_t(p.outW), uint32_t(p.outH));
}

// The plan with film grain removal in front of this engine, every host's one way to it. asks(the finished picture's size, hdrMs): what that removal takes beside a film shown so (engines/gpu/grain_front.h);
// it stays in s.grain. hdrMs: what RTX Video HDR takes where the plan has it, else none: the light the finished pictures are shown in. Removal by hand goes before Auto's HDR: where that
// gives way the removal is asked once more, for a film that keeps its light, over which the grain can go back
template <class Asks> Plan DecideBehindGrain(Settings& s, const Source& src, const Display& d, const Caps& caps, const Costs& c, std::optional<double>& hdrMs, Asks&& asks)
{
    const pm::Extent shown = FinishedSize(s, src, caps);
    hdrMs = HdrMs(s, src, d, caps, c); s.grain = asks(shown, hdrMs);
    Plan p = Decide(s, src, d, caps, c);
    if (!hdrMs || p.hdr) return p;
    const std::string note = pm::Printed("; RTX Video HDR (%.1f ms a picture) has no time beside film grain removal, which you switched on", *hdrMs);
    hdrMs.reset(); s.grain = asks(shown, hdrMs);
    Settings without = s; without.sdrToHdr = -1; p = Decide(without, src, d, caps, c); p.why += note;
    return p;
}

// what a film with that plan writes into the one store, under the names the plan reads (learned_costs.h; the optical flow: FlowAt)
inline std::vector<pm::measure::FilmRows::Row> RowsOf(const std::string& card, const std::string& driver, const Plan& p, const Source& src, int targetH)
{
    namespace el = pm::measure::element; namespace ln = pm::learned;
    const int w = p.vsr ? p.outW : src.w, h = p.vsr ? p.outH : src.h;
    const auto row = [&](el::Element e, const std::string& method, const std::string& level, int times, double runs) { return pm::measure::FilmRows::Row{ { e }, { card, EngineOf(src.tenBit), method, level, times, src.w, src.h, w, h }, runs }; };
    std::vector<pm::measure::FilmRows::Row> rows;
    if (p.vsr) rows.push_back(p.way == pm::SrWay::Once ? row(el::Sr, ln::VsrMethod(p.vsrStyle), ln::VsrLevel(p.vsrLevel, false), 0, 1)
                                                                 : row(el::Sr, ln::WayMethod(pm::Upscaler::Rtx, p.vsrStyle), ln::WayLevel(p.vsrLevel, p.way), 0, 1));
    if (p.hdr) rows.push_back(row(el::VideoHdr, ln::kHdr, "", 0, 1));
    if (p.seen.On()) rows.push_back({ { el::Vision }, SeenKey(card, src.tenBit, w, h) });
    const ln::FgName& vfg = ln::kFgNames[pm::FgKeyOf(pm::FgMethod::Vfg, p.vfgQuality)];
    if (p.k >= 2 && p.nvof) { const FlowAt at{ card, driver, src.tenBit, src.w, src.h, targetH }; rows.push_back({ { el::Flow }, at.key("flow") }); rows.push_back({ { el::FgNext }, at.key("warp") }); }
    else if (p.k >= 2) rows.push_back(row(el::FgNext, vfg.method, vfg.level, p.k, p.k - 1));   // the network runs for each made picture
    return rows;
}

} // namespace pmvs::nvl
