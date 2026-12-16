// logic/auto/caps.h - what the GPU and the loaded core can do, as Decide is given it (Gpu, with the core's Caps in it), and the ONE
// table of what differs per GPU family and per frame generation method (capability, multiplier ceiling, cost priors).
// Pure code: no OS, no GPU, no I/O, no process-wide state. A host asks the core once and makes its Gpu with GpuOf.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include "row_cost.h"
#include "sizes.h"   // Extent

namespace pm {

enum class FgMethod;   // PushMpcSettings.h: Auto 0, else PUSHCORE_FG_* + 1
// The GPU (pushcore_capabilities): family and what it can run with the installed files. Bit numbers = PUSHCORE_CAP_*.
enum GpuFamily : uint32_t { kFamUnknown = 0, kRtx50, kRtx40, kRtx30, kRtx20, kGtx, kRdna4, kRdna3, kRdna2, kRdna1, kAmdOther, kIntel, kOtherGpu };
enum Cap : uint32_t { kCapVfg = 0, kCapDlssg, kCapPushFlow, kCapFsrFg, kCapFsr4Fg, kCapFrc, kCapRtxVsr, kCapVsrFamilies, kCapFsrSr, kCapNis, kCapRtxHdr, kCapNr, kCapDlssgLite, kCapNvofFg,
                     kCapXefg = 14, kCapVplFi = 15, kCapXessSr = 16, kCapIvsr = 17, kCapZludaVsr = 18, kCapHelixFg = 19, kCapHlxFsr4 = 20, kCapAnimeSr = 21, kCapDlssSr = 22,
                     kCapCount };   // = PUSHCORE_CAP_* (PUSHCORE_CAP_COUNT 23)

// Per family: name and flags, and factors on a prior (an RTX 5090 cost x the card factor) until the running graph has measured it:
//   vsr, dlssg  GTX 16 (RTX VSR: unlock Gtx16Vsr) has no tensor cores: the work runs on the FP16 units at a fraction of the rate.
//           DLSS-G on RTX 20: NVIDIA's Ada kernels re-targeted to Turing by the community port (SM75 images, FP16 tensor cores, no FP8).
//   fsrSr   RX 7000 / 6000: FSR 4.1 INT8 where the driver offers it, ~4.1 ms to 4K on an RX 7800 XT, about twice FSR 3.1's prior with
//           that card's factor (RX 6000: upscaler 4.1.2, Adrenalin 26.10.1; an older driver runs FSR 3.1). RX 9000: FP8, matrix units.
//   hlxSr   where kCapHlxFsr4 is on: HelixSR's HLX FSR 4 (AMD's network as compute shaders; its BC-250 figures: 8 ms to 4K).
//   nr, nrMs  Neural Rendering: a factor on Costs.nrMs, or (nrMs > 0) this family's own ms (RX 9000 lmxxf, RX 7000 worker).
struct FamilyFacts {
    double card;                 // CardFactor of a card its name table does not know
    double vsr = 1, dlssg = 1, fsrSr = 1, hlxSr = 1, nr = 4, nrMs = 0;
    bool nrMeasured = false;     // NRS6: the NR prior is a measurement (RTX 50: 4.0 ms at 1080p, x3.0 at 4K = 12.0 >= the 11.59 ms measured, NRS4)
    bool turing = false;         // Costs.nvofTuring
};
inline constexpr FamilyFacts kRx5000 = { .card = 5.0, .hlxSr = 4 };
inline constexpr FamilyFacts kFamilies[] = {   // index = GpuFamily (names: gpu_table.h)
    { .card = 5.0 },   // unknown
    { .card = 2.0, .nr = 1, .nrMeasured = true },   // RTX 50
    { .card = 2.0, .nr = 1.5 },   // RTX 40
    { .card = 3.5 },   // RTX 30
    { .card = 5.0, .dlssg = 1.5, .turing = true },   // RTX 20
    { .card = 5.0, .vsr = 4, .dlssg = 4, .hlxSr = 4, .turing = true },   // GTX
    { .card = 5.0, .nrMs = 6.0 * 1.2 },   // RX 9000
    { .card = 5.0, .fsrSr = 2, .nrMs = 30.0 },   // RX 7000
    { .card = 5.0, .fsrSr = 2 },   // RX 6000
    kRx5000,
    kRx5000,   // Radeon (RX 500 / 640, Vega...): tried as RX 5000, with its prior
    { .card = 5.0 },   // Intel
    { .card = 5.0 },   // other
};
static_assert(std::size(kFamilies) == kOtherGpu + 1);
inline constexpr const FamilyFacts& FactsOf(uint32_t family) { return kFamilies[family < std::size(kFamilies) ? family : uint32_t(kFamUnknown)]; }
#include "gpu_table.h"   // the one GPU family table (schema/gpu.json, generated): shown names, HLX FSR 4 network, XeSS, the name rule
static_assert(std::size(gpu::kFamilies) == std::size(kFamilies));
inline constexpr const gpu::Family& FamilyRow(uint32_t f) { return gpu::kFamilies[&FactsOf(f) - kFamilies]; }   // Setup reads the same row
inline const wchar_t* FamilyName(uint32_t f) { return FamilyRow(f).name; }
inline constexpr int HlxFsr4Of(uint32_t f) { return FamilyRow(f).hlxFsr4; }   // what its self-test tries: 2 Full, 1 Lite, 0 never
inline constexpr const gpu::Chip* ChipOf(uint32_t vendorId, uint32_t device)   // the chip row of a PCI device id (GTX 16 Turing), else none
{
    for (const gpu::Chip& c : gpu::kChips) if (c.vendor == vendorId && device >= c.first && device <= c.last) return &c;
    return nullptr;
}
// a card name holds key (upper case), whatever the name's case
inline bool NameHas(std::wstring name, const wchar_t* key)
{
    for (auto& c : name) c = wchar_t(towupper(c));
    return name.find(key) != std::wstring::npos;
}
// GPU time relative to the RTX 5090 for the priors, before anything was measured (estimates): the first row whose key the name holds
struct CardRow { const wchar_t* key; double factor; };
inline constexpr CardRow kCards[] = { { L"5090", 1.0 }, { L"4090", 1.0 }, { L"5080", 1.6 }, { L"4080", 1.7 }, { L"5070 TI", 2.0 }, { L"5070", 2.5 }, { L"4070 TI", 2.3 },
    { L"4070", 2.8 }, { L"5060", 3.5 }, { L"4060", 4.5 }, { L"3090", 2.7 }, { L"3080", 3.0 }, { L"3070", 4.0 }, { L"3060", 5.5 }, { L"2080", 4.0 },
    { L"2070", 5.5 }, { L"2060", 8.0 }, { L"9070 XT", 2.2 }, { L"9070", 2.6 }, { L"9060", 4.0 }, { L"7900", 2.4 }, { L"7800", 3.5 }, { L"7700", 4.0 },
    { L"7600", 6.0 }, { L"6900", 3.5 }, { L"6800", 4.0 }, { L"6700", 5.5 }, { L"6600", 7.5 }, { L"5700", 8.0 } };
// The table's fill: vendor id + name -> family by gpu_table.h's rows (NVIDIA families iff 0x10DE, AMD iff 0x1002, kIntel iff 0x8086), the one
// such rule; Setup runs the same rows (pm_gpu.ps1), mpv's engine reads it (assumed_gpu.h). Not yet the only vendor-id reader: core_library,
// osd, corehost, vrr policy, dmlVfgDecide move to it next.
inline uint32_t FamilyOf(uint32_t vendorId, const std::wstring& name)
{
    for (const auto& r : gpu::kNames)
        if (r.vendor == vendorId) for (auto k : r.keys) if (k && NameHas(name, k)) return r.family;
    if (vendorId == gpu::kRxVendor)
        for (size_t i = 0; i + 3 < name.size(); ++i) {   // "RX" + the model number's digits
            if (towlower(name[i]) != L'r' || towlower(name[i + 1]) != L'x') continue;
            size_t n = i + 2;
            while (n < name.size() && (name[n] == L' ' || name[n] == L'\t')) ++n;
            if (wcsspn(name.c_str() + n, L"0123456789") == gpu::kRxDigits && gpu::kRxFirst[name[n] - L'0']) return gpu::kRxFirst[name[n] - L'0'];
        }
    for (const auto& v : gpu::kVendors) if (v.vendor == vendorId) return v.family;
    return gpu::kOther;
}
// A GPU known by its compute architecture (CUDA's compute capability: the Linux / Windows on Arm NVIDIA engine): its gpu_table.h kArchs row,
// the first whose vendor, major, minor and name key match (a major below 0 reads as 0: no GPU); the last row takes the rest
inline gpu::Arch ArchOf(uint32_t vendorId, int major, int minor, const std::wstring& name)
{
    major = std::max(major, 0);
    for (const gpu::Arch& a : gpu::kArchs)
        if (a.vendor == vendorId && (a.major < 0 || a.major == major) && (a.minor < 0 || a.minor == minor) && (!*a.key || NameHas(name, a.key))) return a;
    return gpu::kArchs[std::size(gpu::kArchs) - 1];
}
inline constexpr bool HardwareGpu(uint32_t vendorId) { return gpu::Hardware(vendorId); }   // 0x1414: WARP, Windows' software adapter
// Which driver's runtimes a family loads (NVIDIA: NGX, VFX, CUDA, optical flow; AMD: AMF, HIP / ZLUDA, its NR runtimes; Intel: VPL, its VSR)
inline constexpr bool NvidiaRuntimes(uint32_t f) { return f >= kRtx50 && f <= kGtx; }
inline constexpr bool AmdRuntimes(uint32_t f) { return f >= kRdna4 && f <= kAmdOther; }
inline constexpr bool IntelRuntimes(uint32_t f) { return f == kIntel; }
inline constexpr bool NativeVfg(uint32_t f) { return FamilyRow(f).nativeVfg == 1; }      // gpu.json nativeVfg: NVIDIA's own VFG
inline constexpr bool DmlVfgFamily(uint32_t f) { return FamilyRow(f).nativeVfg == 0; }   // known without it: VFG through DirectML
inline constexpr bool Rtx(uint32_t f) { return f >= kRtx50 && f <= kRtx20; }
// fallback > 0: a kArchs row's card for a card the name table does not know (else the family's)
inline double CardFactor(const std::wstring& name, uint32_t family, double fallback = 0)
{
    for (const auto& c : kCards) if (NameHas(name, c.key)) return c.factor;
    return fallback > 0 ? fallback : FactsOf(family).card;
}
// A GPU where PushFlow (RIFE) often cannot keep up and FSR 3.1 frame generation is the cold-start default (T5b item 2); Intel: integrated
// graphics only ("Intel(R) Arc(TM) B580" is discrete-class). Once PushFlow's speed test has run on the card (Costs.pfBenched), the measured
// costs decide between the two like everywhere else.
inline bool IsWeakGpu(uint32_t family, const std::wstring& name)   // gpu.json weak: an adapter's own row (Intel Arc) first, else its family's
{
    for (const gpu::AdapterFact& a : gpu::kAdapterFacts)
        if (a.key == std::string_view("weak") && NameHas(name, a.nameKey))
            for (const gpu::VendorRow& v : gpu::kVendors) if (v.vendor == a.vendor && v.family == family) return a.value == std::string_view("true");
    return FamilyRow(family).weak;
}
// The loaded core's multiplier ceilings. Default: today's core, 16x: NVIDIA VFG (above 8x in the SDK's timestep mode) and PushFlow (above
// 4x "flow once": one network run per pair at the half-way time, every frame rebuilt from its grids at its own time, PushFPS patch pushflow16)
inline constexpr int kPushFlowOnceAbove = 4;   // from where pushcore uses flow once; an older core stops there
inline constexpr int kDmlVfgMax = 8;           // DirectML VFG (the engine's limit), and VFG of an older core
struct Caps {
    int vfg = int(PUSHCORE_MAX_MULTIPLIER), pushFlow = int(PUSHCORE_MAX_MULTIPLIER);
    int Max() const { return std::max(vfg, pushFlow); }   // the largest any method of this core makes (the clamp on what goes to pushcore)
};
inline Caps CapsOf(uint32_t features)   // the core's pushcore_features()
{
    constexpr int kMax = int(PUSHCORE_MAX_MULTIPLIER);
    return { features & PUSHCORE_FEATURE_VFG16 ? kMax : kDmlVfgMax, features & PUSHCORE_FEATURE_PUSHFLOW16 ? kMax : kPushFlowOnceAbove };
}
// What each method's learned cost is kept under
enum FgKey : int { kKeyVfgLow = 0, kKeyVfgMed, kKeyVfgHigh, kKeyDlssg, kKeyPfFast, kKeyPfBal, kKeyPfQual, kKeyFsr, kKeyFrc, kKeyNvof,
                   kKeyVpl = 10, kKeyXefg = 11, kKeyDlssgLite = 12, kKeyHelixFg = 13, kFgKeys };
inline constexpr int kDlssgLiteQ = 1;   // DLSS-G's quality: 0 standard, 1 FG Lite (RTX 50 performance mode, RTX 30 port preset C; kCapDlssgLite)
// Per method (index = FgMethod; Auto 0 = none): the capability it needs, the multiplier it stops at, its cost key, and the loaded core's own
// ceiling where that differs per core (these two methods also have a key per quality: Low / Medium / High, Fast / Balanced / Quality)
struct FgFacts { Cap cap; int max, key; int Caps::* core = nullptr; };
inline constexpr FgFacts kFgFacts[] = { { kCapFrc, 2, kKeyVfgMed }, { kCapVfg, 0, kKeyVfgLow, &Caps::vfg }, { kCapDlssg, 6, kKeyDlssg }, { kCapPushFlow, 0, kKeyPfFast, &Caps::pushFlow },
    { kCapFsrFg, 2, kKeyFsr }, { kCapFrc, 2, kKeyFrc }, { kCapNvofFg, 2, kKeyNvof }, { kCapXefg, 4, kKeyXefg }, { kCapVplFi, 4, kKeyVpl }, { kCapHelixFg, 6, kKeyHelixFg } };
inline const FgFacts& FactsOf(FgMethod m) { return kFgFacts[int(m)]; }
inline uint32_t CapOf(FgMethod m) { return FactsOf(m).cap; }
inline int MaxMultiplier(FgMethod m, const Caps& c) { const FgFacts& f = FactsOf(m); return f.core ? c.*f.core : f.max; }
// The one sentence for the most a method makes. asked: the multiplier a user pinned or a host handed to the core, 0 = none. Read by the plan (decide.h
// Choice.stoppedAt) and by the core (its settings line and PushCoreStats.fgNote)
inline std::wstring MostOf(const std::wstring& method, int makes, int asked = 0)
{
    return (asked > makes ? std::to_wstring(asked) + L"x asked; " : std::wstring()) + std::to_wstring(makes) + L"x, the most " + method + L" makes";
}
inline int FgKeyOf(FgMethod m, int quality)
{
    const FgFacts& f = FactsOf(m);   // a core ceiling = one of the two with a key per quality
    return f.core ? f.key + std::clamp(quality, 0, 2) : f.key == kKeyDlssg && quality == kDlssgLiteQ ? int(kKeyDlssgLite) : f.key;
}
// a row the host's engine offers: an fg.method provider id; cost: its measured cost (row_cost.h), or from: its measured candidates, which
// the plan sizes and picks from (candidates.h: the cost and autoMax are the pick's); autoMax: the most Auto takes from it (0: max; a pin is the user's); anyPhase: the engine
// renders any timestep for each refresh (Choice.everyRefresh)
struct EngineRow { std::string provider; int max = 1, liveMax = 0; RowCost cost; int autoMax = 0; bool anyPhase = false; std::vector<Candidate> from; };
struct Gpu {
    uint32_t family = kRtx50;          // default for the headless test: this machine
    uint32_t available = 0xFFFFFFFFu;  // bit per Cap
    uint32_t hardware = 0xFFFFFFFFu;   // bit per Cap: the GPU could run it (with its files); 0 = a GPU limit
    Caps core;                         // the loaded core's multiplier ceilings
    unsigned stages = ~0u;             // settings::kStage_*: the graph stages the host runs (the route row's; every stage = a pushcore host)
    std::vector<EngineRow> engineRows; // f03: the rows the host's own engine offers, as facts (none: a pushcore host)
    Extent target{};                   // f04: the host's own output box (its route names the size); 0: the UpscaleTarget setting's
    double shownMs4k = 0;              // f04 H3: another engine's host: its cost per shown output frame at 4K, ms (0: none known)
    std::wstring name;
    std::wstring reason[kCapCount];    // why not available
    // Intel video methods: the self-tests' measured numbers (pushcore_capabilities reason[] of an available cap)
    double ivsrMs4k = -1;              // Intel VSR, 1080p -> 4K blit, ms
    double vplMs1080 = -1;             // Intel VPL FI, ms per source frame at 1080p 2x
    bool vplGate = false;              // VPL passed the default-on gate (discrete Arc, quality and speed margins)
    double xessMs4k = -1;              // Intel XeSS SR, ms per frame for a 4K output (its self-test)
    double xefgMs4k = -1;              // Intel XeSS FG, ms per generated frame for a 4K output (its self-test)
    // W3d: the loaded core takes Neural Rendering Auto's preset dials (pushcore_features2 PUSHCORE_FEATURE2_NR_DIALS); false =
    // an older core: an Auto preset runs with the engine's default look and says so (Choice.nrCoreDials, NrFillCore)
    bool nrDials = true;
    bool implPick = false;   // the loaded core takes PushCoreSettings.implPick (pushcore_features2 IMPL_PICK): a settings page greys engine source picks without it
    bool has(uint32_t cap) const { return (available >> cap) & 1u; }
    bool hw(uint32_t cap) const { return (hardware >> cap) & 1u; }
    bool nvidia() const { return NvidiaRuntimes(family); }
    // P832: native (NVIDIA) VFG: RTX 30 / 40 / 50; RTX 20 and GTX take VFG through DirectML (Experimental) like AMD / Intel
    bool nativeVfg() const { return NativeVfg(family); }
    bool rtx() const { return Rtx(family); }
};
// The Intel methods' self-test numbers, which pushcore_capabilities puts in reason[] of an AVAILABLE capability ("ms4k="
// Intel VSR / XeSS, "gate passed ... ms=" VPL FI)
inline void ReadMeasured(Gpu& g)
{
    auto num = [&](uint32_t cap, const wchar_t* key) {
        const size_t p = g.has(cap) ? g.reason[cap].find(key) : std::wstring::npos;
        return p == std::wstring::npos ? -1.0 : std::wcstod(g.reason[cap].c_str() + p + std::wcslen(key), nullptr);
    };
    g.ivsrMs4k = num(kCapIvsr, L"ms4k=");
    g.xessMs4k = num(kCapXessSr, L"ms4k=");
    g.xefgMs4k = num(kCapXefg, L"ms4k=");
    g.vplMs1080 = num(kCapVplFi, L"ms=");
    g.vplGate = g.has(kCapVplFi) && g.reason[kCapVplFi].rfind(L"gate passed", 0) == 0;
}
// The Gpu of a host whose core is loaded: its capabilities answer (null = none: nothing available, family unknown) and its feature
// words; stages: its route's (the generated route table, kRoutes[..].stages). widen: the host's UTF-8 to wide conversion.
template <class W> inline Gpu GpuOf(const PushCoreCaps* c, uint32_t features, uint32_t features2, unsigned stages, W&& widen)
{
    Gpu g; g.family = kFamUnknown; g.available = g.hardware = 0; g.stages = stages;
    g.core = CapsOf(features);
    g.nrDials = (features2 & PUSHCORE_FEATURE2_NR_DIALS) != 0;
    g.implPick = (features2 & PUSHCORE_FEATURE2_IMPL_PICK) != 0;
    if (!c) return g;
    g.family = c->family; g.available = c->available; g.hardware = c->hardware; g.name = widen(c->adapter);
    for (uint32_t i = 0; i < kCapCount && i < PUSHCORE_CAP_COUNT; ++i) g.reason[i] = widen(c->reason[i]);
    ReadMeasured(g);
    return g;
}

}  // namespace pm
