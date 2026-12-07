// pushmpc.Enhance: which engine runs, and how far the CPU engine goes. Pure C++ (no VapourSynth, no OS headers):
// portable_test checks every rule.
//
//   nvidia    pushcore (Windows, any DirectX 12 GPU; the name is historical, "pushcore" is accepted too): on NVIDIA RTX
//             RTX VSR + NVIDIA VFG; on AMD / Intel / Snapdragon / GTX the methods pushcore has for that GPU (PushFlow,
//             FSR 3.1 / FSR 4 frame generation, AMD FRC, FSR / NIS upscaling) with Auto's benchmark; the scene-cut guard.
//             On Linux (and Windows on Arm) the Video Effects runtime through CUDA (engines/nvidia-linux): RTX VSR, VFG.
//   portable  PushFPS's portable core on the CPU (engines/portable): any GPU, Windows, Linux, macOS.
//   apple     Apple's VideoToolbox ML frame interpolation and super resolution (macOS on Apple silicon; engines/apple),
//             when this Mac offers an interpolator; else portable.
//   ml        PushFlow (RIFE) on the GPU through pmml (ONNX Runtime with the card's EP, or ncnn-Vulkan): any GPU, every
//             OS, when the pmml runtime is installed (ml_vs.cpp).
//   rife      a script preset: pushmpc.vpy chains vs-rife-ncnn-vulkan (core.rife) when the user has it installed. The
//             plugin never downloads it; it only reports whether the script found it.
//
// Auto: pushcore present and the GPU an NVIDIA RTX -> nvidia; pushcore present on any other DirectX 12 hardware GPU
// with at least one GPU frame generation method installed (PushFlow, FSR FG, AMD FRC) -> nvidia (pushcore) as well;
// otherwise, on a Mac, ml with VFG-EMA when this Mac's measurement shows it fits at x2 or more (BackendProbe.mlVfgK);
// otherwise apple when this Mac offers it; otherwise ml when the pmml runtime is installed;
// otherwise rife when available; otherwise portable. Off switch for the
// non-RTX part: PUSHMPC_DISABLE_ANYGPUCORE=1 (BackendProbe.anyGpuDisabled), then such GPUs go on down the list.
// Off switch for VFG-EMA (every OS): VfgEmaSwitchedOff (BackendProbe.mlVfgOff; ml_vs.cpp drops its candidates).
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "vrr_probe.h"   // LinuxVrrActive: VRR for Auto's cadence (DecidePortableK callers)

namespace pmvs {

// The largest multiplier of the portable engines (CPU, Vulkan; mpv, VapourSynth, Kodi, VLC, the hook) and of pmml:
// PushMPC's ceiling PUSHCORE_MAX_MULTIPLIER (pushmpc/include/pushmpc/pushcore_abi.h, VFG16's), which this pure header
// cannot include on every platform; pushmpc_vs.cpp and the mpv engine static_assert that the two agree. The engines
// place generated frames at t = j / k for any k.
inline constexpr int kPortableMaxK = 16;

enum class BackendKind { Nvidia, Portable, Rife, Apple, Ml };
inline const char* BackendName(BackendKind k) { return k == BackendKind::Nvidia ? "nvidia" : k == BackendKind::Rife ? "rife" : k == BackendKind::Apple ? "apple" : k == BackendKind::Ml ? "ml" : "portable"; }

// what the probe found. gpuFamily: pushcore_capabilities' family (PushMpcAuto.h GpuFamily: 1 RTX 50, 2 RTX 40,
// 3 RTX 30, 4 RTX 20, 5 GTX, 6.. AMD / Intel / other; 0 unknown)
struct BackendProbe {
    bool nvidiaBuilt = false;     // this build has the nvidia backend (Windows: pushcore; Linux: engines/nvidia-linux)
    bool pushcoreLoaded = false;  // Windows: pushcore.dll answered; Linux: the CUDA driver and the Video Effects runtime load
    uint32_t gpuFamily = 0;
    bool rifeAvailable = false;   // the script found core.rife
    bool appleBuilt = false;      // this build has the VideoToolbox backend (macOS)
    bool appleAvailable = false;  // ... and this Mac offers a VideoToolbox interpolator (apple::Probe)
    std::string appleWhy;         // what the probe found
    bool mlBuilt = false;         // this build has the ml backend (pmml)
    bool mlAvailable = false;     // the pmml runtime is installed (ml_vs.cpp MlRuntimePresent)
    std::string gpuName;
    bool nvidiaNoFg = false;      // the nvidia backend has no VFG here (Linux: RTX 20, or RTX 30 before its self-test): the
                                  // interpolator is picked by PickInterp (ml, its own optical-flow tier, rife, portable)
    bool nvidiaNvof = false;      // ... but NVIDIA optical-flow hardware for its own fast tier (NVOFA + warp)
    int nvofK = 0;                // the multiplier that tier reaches here (its measured / prior cost; 0 = unknown or none)
    int mlK = -1;                 // pmml's measured multiplier for this clip (autobench cache; 0 = none fits, -1 = not measured)
    int mlVfgK = -1;              // ... of VFG-EMA alone (the autobench cache's vfg* tiers; macOS Auto: ahead of VideoToolbox when >= 2; 1 = x1 at this rate)
    bool mlVfgOff = false;        // VFG-EMA switched off (VfgEmaSwitchedOff): never picked, whatever mlVfgK says
    int srcHeight = 0;            // the clip (SelectBackend's optional width / height), 0 = unknown
    uint32_t capsAvailable = 0;   // pushcore_capabilities' available bits (PUSHCORE_CAP_*)
    bool anyGpuDisabled = false;  // PUSHMPC_DISABLE_ANYGPUCORE=1: pushcore on RTX only (the old rule)
    bool mlVfgPinned = false;     // fg_method is a VFG word (IsVfgEmaMethod) and VFG-EMA is not switched off: the user's
                                  // setting wins (Linux PickInterp: over the optical-flow tier; Mac text: no "fits")
    bool mlVfgFits = false;       // a measured VFG-EMA row runs this clip in real time (mlVfgK is a real fit, not the pinned
                                  // x2 below real time): the Mac's pinned text says "measured", else "may not keep up"
};
inline bool IsRtxFamily(uint32_t f) { return f >= 1 && f <= 4; }
// VFG-EMA's off switch (P60's name for the same network, every OS): environment PUSHMPC_DISABLE_DMLVFG=1, or the setting
// DmlVfg = 0 (Windows: HKCU\Software\PushMPC\Unlocks DWORD DmlVfg; elsewhere settings.ini DmlVfg). Only 0 switches it
// off: 1 does not skip anything here (pmml's correctness gate still decides), absent = Auto. env / setting: the raw values.
inline bool VfgEmaSwitchedOff(const std::string& env, const std::string& setting)
{
    auto trim = [](std::string s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        size_t i = 0;
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        return s.substr(i);
    };
    return trim(env) == "1" || trim(setting) == "0";
}
// VFG-EMA's name in logs and on the settings page, and its fg_method words: DmlVfg (P60's, accepted on every OS) and the
// aliases VFG-EMA, VfgEma, VfgPort (any case)
inline constexpr const char* kVfgEmaName = "VFG High model (community port)";
inline bool IsVfgEmaMethod(const std::string& v)
{
    std::string l;
    for (char ch : v) if (!std::isspace(static_cast<unsigned char>(ch))) l += char(std::tolower(static_cast<unsigned char>(ch)));
    return l == "dmlvfg" || l == "vfg-ema" || l == "vfgema" || l == "vfgport";
}
// the "Experimental" mark (P64 design 6.3), per EP (P746, critic P730 item 5): unmarked only for the EPs whose VFG-EMA
// graphs ran and passed the correctness gate here (Rule A, per EP build): cpu, dml (DirectML) and trt-rtx (TensorRT-RTX,
// P725). Caveats (critic P730): the CPU gate compares the EP with itself (no second reference), and DirectML was measured
// on an NVIDIA GPU only (Rule B, per GPU class, is not met for AMD / Intel); every PC still runs the gate before a row is
// trusted (VfgGatePassed). Marked: webgpu, openvino, coreml, migraphx, qnn (no gate numbers yet: the CI pass before
// release), "" (the Mac's selection text, no EP known there) and any other EP. ep is the pmml EP ("trt-rtx", "webgpu", ...).
inline bool VfgEmaExperimental(const std::string& ep) { return !(ep == "cpu" || ep == "dml" || ep == "trt-rtx"); }
inline std::string VfgEmaLabel(const std::string& ep) { return std::string(kVfgEmaName) + " on " + ep + (VfgEmaExperimental(ep) ? " (Experimental)" : ""); }
// fg_method and VFG-EMA's measured candidates (tiers vfg*), the native mpv ml engines' rule (the same as vsplugin ml_vs.cpp
// MlCreate): the off switch wins (vfg* dropped; a VFG word only logs a note); fg_method PushFlow drops vfg*; a VFG word
// (IsVfgEmaMethod) without ml_backend pins VFG-EMA: only its candidates stay, none measured at this size = error.
// R: any type with .candidate.tier (pmml::ProbeResult; the tests use their own)
// Auto policy (P665): VFG-EMA's measured candidates take part in Auto only when this is true AND the candidate passed pmml's
// per-PC correctness gate (VfgGatePassed: ok + variant; cache rows need the current rule stamp kVfgGateRule, else they read
// back pre-gate and never count). On since P725 (orchestrator decision 12-06): every PC runs the split gate before any row
// is trusted, so an EP that misbehaves on that PC is never picked. What holds of P680's conditions: the scorecard (P670 /
// P670c: rank above PushFlow, the three sizes tied); the mask limit (0.012 dB mean, 0.11 dB worst frame) and the noise limit
// (0.05 dB mean at vfg448) on anime at 1080p (P703 / P711; no 2160p clip). Only PARTLY met: at the bias limit (0.06 full-res
// px) the signed mean is 0.13 dB, but mean |drop| and the worst frame exceed 0.2 dB (P703 / P711). Passed on this PC by DirectML on
// the RTX 5090 (P722) and by TRT-RTX (P725, vfg384 at 2160p; earlier P696 / P704 under the single-rms rule). What does NOT hold yet: WebGPU,
// OpenVINO, CoreML and MIGraphX have no gate numbers (the CI pass before release). Held drawings keep the original ahead of
// the generator on every route (HeldPair: the mpv-native engines and, since P750, the VapourSynth ml route and the Mac through
// it); the VapourSynth route's held-drawing repair is off for VFG-EMA tiers (RegionRepairForTier: it would composite generator
// output into held parts, not shown for VFG-EMA). EPs without gate numbers stay marked Experimental (VfgEmaExperimental).
inline constexpr bool kVfgEmaAutoEligible = true;
// the VapourSynth ml route's held-drawing repair (HeldRepair.h) for the tier actually created: off for VFG-EMA (vfg*)
inline bool RegionRepairForTier(const std::string& tier) { return tier.rfind("vfg", 0) != 0; }
// gate passed: .ok AND a recorded variant (pmml_cli writes the variant from the correctness gate, "default" at least);
// a cache row from before the gate existed (ok, empty variant) never counts. R: .ok + .candidate.variant
template <class R> bool VfgGatePassed(const R& x) { return x.ok && !x.candidate.variant.empty(); }
// fg_method PushFlow (any case, spaces ignored): keeps VFG-EMA out
inline bool IsPushFlowMethod(const std::string& v)
{
    std::string l;
    for (char ch : v) if (!std::isspace(static_cast<unsigned char>(ch))) l += char(std::tolower(static_cast<unsigned char>(ch)));
    return l == "pushflow";
}
// does Auto (no explicit backend) keep VFG-EMA's candidates for this fg_method: a VFG word pin, or the policy unless
// fg_method is PushFlow
inline bool VfgEmaInAuto(const std::string& method, bool autoEligible = kVfgEmaAutoEligible) { return IsVfgEmaMethod(method) || (autoEligible && !IsPushFlowMethod(method)); }
// a pinned VFG-EMA never runs a pre-gate cache row (ok, no gate variant: measured before the gate existed), fit or not
// (P691; the not-fit side is BestGatePassed). Rows that failed their gate (ok false) stay: choose / BestGatePassed skip them
template <class R> void DropVfgPreGate(std::vector<R>* r)
{
    r->erase(std::remove_if(r->begin(), r->end(), [](const R& x) { return x.candidate.tier.rfind("vfg", 0) == 0 && x.ok && x.candidate.variant.empty(); }), r->end());
}
inline std::string VfgPinPreGateMessage(const std::string& method)
{
    return "fg_method " + method + ": " + kVfgEmaName + " is measured here only from before its correctness gate existed (pmml_cli auto measures it again)";
}
struct VfgMethodPick { bool pinned = false; std::string error, note; };
template <class R>
VfgMethodPick ApplyVfgMethod(std::vector<R>* r, const std::string& method, bool switchedOff, bool backendAsked, int w, int h, bool autoEligible = kVfgEmaAutoEligible)
{
    VfgMethodPick p;
    auto isVfg = [](const R& x) { return x.candidate.tier.rfind("vfg", 0) == 0; };
    if (switchedOff || IsPushFlowMethod(method)) r->erase(std::remove_if(r->begin(), r->end(), isVfg), r->end());
    // not pinned: vfg* stay only under the Auto policy and only when their correctness gate passed
    if (!IsVfgEmaMethod(method) || backendAsked || switchedOff)
        r->erase(std::remove_if(r->begin(), r->end(), [&](const R& x) { return isVfg(x) && !(autoEligible && VfgGatePassed(x)); }), r->end());
    if (!IsVfgEmaMethod(method) || backendAsked) return p;
    if (switchedOff) { p.note = "fg_method " + method + ": VFG-EMA is switched off (PUSHMPC_DISABLE_DMLVFG / DmlVfg = 0): Auto without it"; return p; }
    r->erase(std::remove_if(r->begin(), r->end(), [&](const R& x) { return !isVfg(x); }), r->end());
    p.pinned = true;
    const bool measured = !r->empty();
    DropVfgPreGate(r);
    if (measured && r->empty()) p.error = VfgPinPreGateMessage(method);
    else if (r->empty()) p.error = "fg_method " + method + ": " + kVfgEmaName + " is not measured at " + std::to_string(w) + "x" + std::to_string(h) + " (pmml_cli auto with the weights installed)";
    return p;
}
// pinned VFG-EMA that does not keep up at the measured cost: the best-ranked candidate that passed its correctness gate
// (VfgGatePassed: a pre-gate cache row never counts), the cheaper one on an equal rank (the three VFG-EMA sizes share
// one rank); nullptr when none passed (then VfgPinNoGateMessage). rank: pmml::qualityRank on .candidate; cost: on the
// row (pmml::ProbeResult::costMs at the multiplier the pinned path runs)
template <class R, class Rank, class Cost>
const R* BestGatePassed(const std::vector<R>& r, Rank rank, Cost cost)
{
    const R* best = nullptr;
    for (const auto& x : r) {
        if (!VfgGatePassed(x)) continue;
        if (!best || rank(x.candidate) > rank(best->candidate) || (rank(x.candidate) == rank(best->candidate) && cost(x) < cost(*best))) best = &x;
    }
    return best;
}
inline std::string VfgPinNoGateMessage(const std::string& method, const std::string& chooseWhy)
{
    return "fg_method " + method + ": no measurement of " + kVfgEmaName + " passed its correctness gate (" + chooseWhy + ")";
}
// which VFG-EMA rows count (P734: one rule for the VapourSynth route's multiplier, MlMeasuredMultiplier, and MlCreate, from
// the same fg_method: argument, else the setting): None = drop every vfg* row (the off switch, fg_method PushFlow, the
// policy off, or no VFG-EMA weights found: Auto would pick a row that cannot start); GatePassed = Auto, only rows that
// passed the correctness gate; Pinned = a VFG word (only vfg* rows, never a pre-gate row; with ml_backend: on that backend)
enum class VfgRows { None, GatePassed, Pinned };
inline VfgRows VfgRowsFor(const std::string& method, bool switchedOff, bool weightsFound, bool autoEligible = kVfgEmaAutoEligible)
{
    if (switchedOff) return VfgRows::None;
    if (IsVfgEmaMethod(method)) return VfgRows::Pinned;
    if (IsPushFlowMethod(method) || !autoEligible || !weightsFound) return VfgRows::None;
    return VfgRows::GatePassed;
}
// MlCreate (P734): Auto picked a VFG-EMA row and it did not start: drop VFG-EMA and choose again (PushFlow), log once;
// asked for (fg_method VFG word, ml_tier vfg*, or ml_backend + a VFG word) = pinned values win: the error names the cause
inline bool VfgRetryWithoutIt(const std::string& pickedTier, bool vfgAsked, const std::string& reqTier)
{
    return pickedTier.rfind("vfg", 0) == 0 && !vfgAsked && reqTier.rfind("vfg", 0) != 0;
}
// ml_backend set + a VFG word (P734): the pin wins on that backend (its best gate-passed vfg* row); an explicit ml_tier
// that is not vfg* wins over it (that tier on that backend)
inline bool VfgPinOnBackend(const std::string& method, const std::string& reqBackend, const std::string& reqTier, bool switchedOff)
{
    return !switchedOff && IsVfgEmaMethod(method) && !reqBackend.empty() && (reqTier.empty() || reqTier.rfind("vfg", 0) == 0);
}
// P739: a pinned VFG-EMA (a VFG word) that no measured row runs in real time still runs at x2 when a row passed its
// correctness gate (MlCreate's pin path: pinned values win, logged "may not keep up"); the VapourSynth route's multiplier
// (MlMeasuredMultiplier) says 2 too, so the script routes to ml as MlCreate runs it. No gate-passed row: unchanged (MlCreate fails)
// (P770: pinK = MlCreate's pin multiplier, x2 or the asked one: fixedK >= 2 ? MlWantK(fixedK, ...) : 2)
inline int VfgPinnedMultiplier(int measuredK, bool chooseOk, bool pinned, bool gatePassedRow, int pinK = 2)
{
    return !chooseOk && pinned && gatePassedRow ? pinK : measuredK;
}
// P770: the rows VFG-EMA alone counts (the Mac's MlMeasuredMultiplier with vfgOnly), the ones MlCreate keeps for the same
// clip, so the printed xK is the one that runs: vfg* only; pinned: never a pre-gate row (DropVfgPreGate, as MlCreate's pin
// path; failed-gate rows stay, choose / BestGatePassed skip them); not pinned: gate-passed rows only (VfgGatePassed)
template <class R> void VfgOnlyRows(std::vector<R>* r, bool pinned)
{
    r->erase(std::remove_if(r->begin(), r->end(), [pinned](const R& x) { return x.candidate.tier.rfind("vfg", 0) != 0 || (!pinned && !VfgGatePassed(x)); }), r->end());
    if (pinned) DropVfgPreGate(r);
}
// P830: VFG-EMA alone through the mpv-native ml engine (option ml_vfg_only: the Mac's module Auto and the IINA bridge try it
// ahead of VideoToolbox, SelectBackend's rule on the VapourSynth route). Why it may not run ("" = it may): switched off, the
// Auto policy keeps it out (VfgEmaInAuto: fg_method PushFlow), an ml_backend without a VFG word (PushFlow would run there)
inline std::string VfgOnlyBlock(const std::string& method, bool switchedOff, bool reqBackendSet, bool vfgBackendPin)
{
    if (switchedOff) return "VFG-EMA is switched off (PUSHMPC_DISABLE_DMLVFG / DmlVfg = 0)";
    if (!VfgEmaInAuto(method)) return "fg_method " + method + " keeps VFG-EMA out";
    if (reqBackendSet && !vfgBackendPin) return "ml_backend without a VFG word runs PushFlow, not VFG-EMA";
    return {};
}
// ... and what opened counts only when it is a vfg* tier at x2 or more (else the next engine, VideoToolbox, runs)
inline bool VfgOnlyAccepts(const std::string& tier, int k) { return tier.rfind("vfg", 0) == 0 && k >= 2; }
// the IINA bridge tries it first when the file asks for x2 or more and no engine is forced (PUSHMPC_IINA_BACKEND, tests)
inline bool BridgeTriesVfgFirst(int k, const std::string& forcedBackend) { return k >= 2 && forcedBackend.empty(); }
// P739: the rows an ml_backend pin matches. With a device number ("ort:directml:dml:1") that device only; without one
// ("dml", "ort:directml:dml": parse gives device 0) the rows measured on the adapter in use (inUseDevice), never a
// silently parsed 0. B: pmml::Backend (runtime, flavor, ep, device)
template <class B> bool PinBackendMatches(const std::string& asked, const B& parsed, const B& row, int inUseDevice)
{
    if (row.runtime != parsed.runtime || row.flavor != parsed.flavor || row.ep != parsed.ep) return false;
    const bool hasDevice = std::count(asked.begin(), asked.end(), ':') >= 3;
    return row.device == (hasDevice ? parsed.device : inUseDevice);
}
// held-pair bypass (P691 on the mpv-native ML engines, since P750 on every route; every generator): a contiguous, non-cut pair whose three planes
// differ by at most kHeldPairMaxCodes codes on EVERY sample (source bit depth: 1/255 at 8 bits, 1/1023 at 10) is a held
// drawing: the frames between them are the nearer real frame (the cut branch), never the generator. Strict on purpose:
// a lossy re-encode of a held drawing rarely stays within 1 code (the engines' Stats count the hits); a fade slower than
// 1 code per source frame repeats frames (bounded at 1 code). a / b: plane pointers, n: samples per plane.
inline constexpr unsigned kHeldPairMaxCodes = 1;
inline bool HeldPair(const uint16_t* const a[3], const uint16_t* const b[3], const size_t n[3], unsigned maxCodes = kHeldPairMaxCodes)
{
    for (int i = 0; i < 3; ++i)
        for (size_t x = 0; x < n[i]; ++x) {
            const unsigned d = a[i][x] > b[i][x] ? unsigned(a[i][x] - b[i][x]) : unsigned(b[i][x] - a[i][x]);
            if (d > maxCodes) return false;
        }
    return true;
}
// a DirectX 12 hardware GPU pushcore knows (families 1..12; 0 = unknown / no hardware adapter)
inline bool IsD3d12Family(uint32_t f) { return f >= 1 && f <= 12; }
// PUSHCORE_CAP_PUSHFLOW 2, PUSHCORE_CAP_FSR_FG 3, PUSHCORE_CAP_AMDFRC 5 (pushcore_abi.h; this header has no OS includes)
inline constexpr uint32_t kGpuFgCaps = (1u << 2) | (1u << 3) | (1u << 5);
inline bool PushcoreUsable(const BackendProbe& p)
{
    if (!p.nvidiaBuilt || !p.pushcoreLoaded) return false;
    if (IsRtxFamily(p.gpuFamily)) return true;
    return !p.anyGpuDisabled && IsD3d12Family(p.gpuFamily) && (p.capsAvailable & kGpuFgCaps) != 0;
}

// Without VFG on an NVIDIA GPU (Linux): who interpolates before the nvidia backend upscales. Quality first, by measured
// cost: RIFE through pmml (TensorRT-RTX, else CUDA / CPU EPs) when its measured multiplier is at least the optical-flow
// tier's; the optical-flow tier (NVOFA + warp, empty interp: the nvidia backend generates) when it reaches more; with no
// measurement yet, pmml for sources up to 1080p (RIFE fits there) and the optical-flow tier above; then rife, portable.
inline std::string PickInterp(const BackendProbe& p, std::string* why)
{
    const bool ml = p.mlBuilt && p.mlAvailable;
    const int kNv = p.nvidiaNvof ? p.nvofK : 0;
    int kMl = 0;
    if (ml) kMl = p.mlK >= 0 ? p.mlK : (p.srcHeight > 0 && p.srcHeight > 1080 ? 1 : 2);
    std::string w;
    std::string out;
    // a pinned VFG-EMA (fg_method a VFG word) wins over the optical-flow tier at any multiplier (pinned values win); MlCreate
    // runs it at x2 when it is below real time and errors out when nothing is measured at this size (the pin's own rule)
    if (ml && p.mlVfgPinned) {
        out = "ml";
        w = std::string(kVfgEmaName) + " through pmml (your setting" + (p.mlK < 0 ? ", not measured yet" : p.mlK >= 2 ? ", x" + std::to_string(p.mlK) : p.mlK == 1 ? ", x1 at this rate: passes through" : ", no measured fit here") + ")";
    }
    else if (ml && kMl >= 2 && kMl >= kNv) { out = "ml"; w = "RIFE through pmml (x" + std::to_string(kMl) + (p.mlK >= 0 ? ", measured" : ", not measured yet") + ")"; }
    else if (kNv >= 2) { out = ""; w = "NVIDIA optical flow + warp (x" + std::to_string(kNv) + (ml ? ", pmml reaches x" + std::to_string(kMl) : std::string()) + ")"; }
    else if (ml && kMl >= 1) { out = "ml"; w = "RIFE through pmml"; }
    else if (p.rifeAvailable) { out = "rife"; w = "vs-rife-ncnn-vulkan"; }
    else { out = "portable"; w = "the portable engine"; }
    if (why) *why = w;
    return out;
}

// interp: with kind nvidia, the interpolator the script chains before it ("rife" or "portable"; empty = nvidia does it)
// mlVfg: with kind ml, VFG-EMA only (its measured candidates); interp is then "vfg" (pushmpc.SelectBackend's answer)
struct BackendChoice { BackendKind kind = BackendKind::Portable; bool ok = true; std::string why; std::string interp; bool mlVfg = false; };

// requested: "auto" (or empty), "nvidia", "portable", "rife" (case-insensitive; anything else is an error)
inline BackendChoice SelectBackend(std::string requested, const BackendProbe& p)
{
    for (auto& c : requested) c = char(std::tolower(static_cast<unsigned char>(c)));
    BackendChoice r;
    const bool nvidiaOk = PushcoreUsable(p);
    const std::string gpu = p.gpuName.empty() ? std::string("the GPU") : p.gpuName;
    if (requested == "pushcore") requested = "nvidia";
    if (requested == "nvidia") {
        r.kind = BackendKind::Nvidia;   // as asked; when pushcore cannot run, its own error says why (the R1 behaviour)
        r.ok = p.nvidiaBuilt;
        r.why = p.nvidiaBuilt ? "nvidia (your setting)" : "nvidia: this build has no pushcore backend (Windows only)";
        if (p.nvidiaBuilt && p.nvidiaNoFg) { std::string w; r.interp = PickInterp(p, &w); r.why += "; frame generation by " + w; }
        return r;
    }
    if (requested == "portable") { r.kind = BackendKind::Portable; r.why = "portable (your setting)"; return r; }
    if (requested == "apple") {
        if (p.appleAvailable) { r.kind = BackendKind::Apple; r.why = "apple (your setting)"; }
        else { r.kind = BackendKind::Portable; r.why = std::string("apple asked for, but ") + (p.appleBuilt ? "this Mac offers no VideoToolbox interpolator (" + p.appleWhy + ")" : "this build has no VideoToolbox backend (macOS only)") + ": portable"; }
        return r;
    }
    if (requested == "ml") {
        if (p.mlBuilt && p.mlAvailable) { r.kind = BackendKind::Ml; r.why = "ml (your setting)"; }
        else { r.kind = BackendKind::Portable; r.why = std::string("ml asked for, but ") + (p.mlBuilt ? "the pmml runtime is not installed" : "this build has no ml backend") + ": portable"; }
        return r;
    }
    if (requested == "rife") {
        if (p.rifeAvailable) { r.kind = BackendKind::Rife; r.why = "rife (your setting)"; }
        else { r.kind = BackendKind::Portable; r.why = "rife asked for, but vs-rife-ncnn-vulkan (core.rife) is not installed: portable"; }
        return r;
    }
    if (!requested.empty() && requested != "auto") { r.ok = false; r.why = "backend must be auto, nvidia (pushcore), apple, ml, portable or rife (got '" + requested + "')"; return r; }
    if (nvidiaOk) {
        r.kind = BackendKind::Nvidia;
        r.why = IsRtxFamily(p.gpuFamily) ? "Auto: " + gpu + " is an NVIDIA RTX GPU and pushcore is present: nvidia"
                                         : "Auto: pushcore is present and runs GPU frame generation on " + gpu + " (DirectX 12): nvidia (pushcore)";
        if (p.nvidiaNoFg) { std::string w; r.interp = PickInterp(p, &w); r.why += " (no VFG on this GPU; frame generation by " + w + ")"; }
        return r;
    }
    std::string not_nv = !p.nvidiaBuilt ? "no pushcore backend in this build" : !p.pushcoreLoaded ? "pushcore is not present"
                       : !IsD3d12Family(p.gpuFamily) ? gpu + " is not a DirectX 12 hardware GPU pushcore knows"
                       : p.anyGpuDisabled ? gpu + " is not an NVIDIA RTX GPU (pushcore on other GPUs is switched off: PUSHMPC_DISABLE_ANYGPUCORE)"
                       : gpu + " has no GPU frame generation method installed for pushcore (PushFlow, FSR FG, AMD FRC)";
    // a Mac: VFG-EMA through pmml first when this Mac's measurement shows it fits (x2 or more), VideoToolbox otherwise
    if (p.appleBuilt && p.mlBuilt && p.mlAvailable && !p.mlVfgOff && p.mlVfgK >= 2) {
        r.kind = BackendKind::Ml;
        r.mlVfg = true;
        r.interp = "vfg";   // pushmpc.vpy: Enhance with backend auto makes the same choice on the clip
        // pinned: "measured" only when the measured row keeps up (mlVfgFits), "may not keep up" for the x2 below real time
        r.why = "Auto: " + not_nv + (p.mlVfgPinned ? "; VFG-EMA is your setting (x" + std::to_string(p.mlVfgK) + (p.mlVfgFits ? ", measured)" : ", may not keep up on this Mac)")
                                                   : "; VFG-EMA fits on this Mac at x" + std::to_string(p.mlVfgK) + " (measured)") + ": ml (" + kVfgEmaName +
                (VfgEmaExperimental("") ? ", Experimental" : "") + (p.appleAvailable ? ", ahead of VideoToolbox)" : ")");
        return r;
    }
    if (p.appleAvailable) {
        r.kind = BackendKind::Apple;
        r.why = "Auto: " + not_nv + "; this Mac offers " + p.appleWhy + ": apple";
        if (p.mlBuilt && p.mlAvailable)
            r.why += p.mlVfgOff ? " (VFG-EMA switched off: PUSHMPC_DISABLE_DMLVFG / DmlVfg = 0)" : p.mlVfgK < 0 ? " (VFG-EMA not measured yet)"
                     : p.mlVfgK == 1 ? " (VFG-EMA: x1 at this rate, it would only pass the clip through)" : " (VFG-EMA does not fit at x2)";
        return r;
    }
    if (p.mlBuilt && p.mlAvailable) { r.kind = BackendKind::Ml; r.why = "Auto: " + not_nv + "; the pmml runtime is installed: ml (pmml)"; return r; }
    if (p.rifeAvailable) { r.kind = BackendKind::Rife; r.why = "Auto: " + not_nv + "; vs-rife-ncnn-vulkan is installed: rife"; return r; }
    r.kind = BackendKind::Portable;
    r.why = "Auto: " + not_nv + "; vs-rife-ncnn-vulkan is not installed: portable (the GPU engine on a Vulkan device, else the CPU)";
    return r;
}

// ------------------------------------------------------------------------------------------------ the CPU budget
// The portable engine runs in VapourSynth's getFrame, one source frame at a time: per source frame it costs one motion
// estimation (both ways) and k - 1 generated frames. That must fit in kCpuShare of the source frame interval (the
// decoder, mpv's own work and the copies need the rest). Auto also caps the multiplier at 2 above 1080p.
inline constexpr double kCpuShare = 0.6;
inline constexpr int kAutoMaxHeightFull = 1080;
struct PortableK { int k = 1; double costMs = 0, budgetMs = 0; std::string why; };
// The player's own work per shown frame on the GPU (its scaling and presentation, a window's desktop composition):
// PushMpcAuto.h measured 0.33 ms per shown 4K frame for the composition on an RTX 5090; the GPUs these engines run on
// are taken as about 3x slower (prior). It counts against the GPU engine's budget only (the CPU engine's budget is CPU time).
inline constexpr double kPortableShowMs4k = 1.0;
// One new frame on every refresh of a fixed refresh rate (refresh / output fps < 1.5) has no slack for a late frame
// (PushMpcAuto.h kFixedRefreshSpareMs)
inline constexpr double kPortableSpareMs = 1.0;
// The multiplier up to maxK (all of which fit) that shows frames shortest at a fixed refresh (PushMpcAuto.h's rule: the
// shortest longest hold, a tie going to the even cadence, then to the larger); displayHz <= 0: maxK as it is
inline int CadenceK(int maxK, double srcFps, double displayHz)
{
    if (maxK <= 1 || displayHz <= 0 || srcFps <= 0) return maxK;
    int best = 1; double bestHold = 1e9; bool bestEven = true;
    for (int k = 1; k <= maxK; ++k) {
        const double q = displayHz / (srcFps * k), n = std::round(q);
        const bool even = n >= 1 && std::fabs(q - n) / n <= 0.02;
        const double hold = std::max(1.0, even ? n : std::ceil(q)) * 1000.0 / displayHz;
        if (k == 1 || hold < bestHold - 0.05 || (std::fabs(hold - bestHold) <= 0.05 && (even || !bestEven))) { best = k; bestHold = hold; bestEven = even; }
    }
    return best;
}
// PushFlow (pmml) on every route (vsplugin ml_vs.cpp, the engine module's ml_backend / ml_pme_backend): the multiplier
// asked of pmml's measured candidates (pmml::choose keeps it within the measured frame budget). fixedK >= 2: the
// setting, up to kPortableMaxK; Auto: the display rate over the source rate, up to kPortableMaxK (x2 when the display
// is unknown). pmml renders any timestep, so the ceiling is the other engines' one; what the card can do comes from
// the measurement, never from a fixed cap.
inline int MlWantK(int fixedK, double srcFps, double displayHz)
{
    if (fixedK >= 2) return std::min(fixedK, kPortableMaxK);
    if (srcFps <= 1) srcFps = 23.976;
    return displayHz > 0 ? std::clamp(int(std::floor(displayHz / srcFps + 0.02)), 1, kPortableMaxK) : 2;
}
// P791: MlCreate's "x1: the clip passes through" (wantK <= 1, before any row; fps <= 1: its 23.976), for both estimates
// (VfgOnlyEstimate, the Mac; MlMeasuredMultiplier's non-VFG path, Linux: then mlK 1, PickInterp's last pmml rung, which
// passes the clip through)
inline bool MlPassesThrough(int fixedK, double srcFps, double displayHz)
{
    return MlWantK(fixedK, srcFps > 1 ? srcFps : 23.976, displayHz) <= 1;
}
// Auto's multiplier from the measured one (pmml::choose's c.multiplier): the even cadence at a fixed refresh, as
// MlMeasuredMultiplier; a fixed setting stays as it is
inline int MlAutoK(int fixedK, int measuredK, double srcFps, double displayHz)
{
    return fixedK >= 2 ? std::min(fixedK, kPortableMaxK) : CadenceK(std::min(measuredK, kPortableMaxK), srcFps, displayHz);
}
// P783: the Mac's VFG-EMA multiplier (MlMeasuredMultiplier with vfgOnly) as MlCreate's vfgOnly path runs it, step by step,
// so the printed xK is the one that runs. rows: the measured rows at this size (off switch applied); choose(rows, fps,
// wantK) -> .ok / .multiplier (pmml::choose); onBackend(row): the row is on the asked ml_backend (PinBackendMatches);
// rank(candidate) / costAt(row, k): pmml::qualityRank / ProbeResult::costMs. Returns -1 not measured, 0 VFG-EMA does not
// run, 1 the clip passes through, else the multiplier. Known limits (not mirrored): ml_backend + an ml_tier vfg* without a
// VFG word (MlCreate runs that tier: here 0), a non-vfg ml_tier without ml_backend (it overrides the picked tier), the
// anime upscaler at x1 (MlCreate upscales), an ml_backend that does not parse (MlCreate errors: here 0)
struct VfgOnlyAsk {
    int fixedK = 0;                   // Enhance's smoother argument as MlCreate reads it (atoi; 0 = Auto)
    double fps = 0, displayHz = 0;    // fps <= 1: 23.976 (MlCreate's default); displayHz <= 0: unknown
    bool pinned = false;              // fg_method (argument, else setting) is a VFG word
    bool weightsFound = true;         // ml_vfg_weights, else pmml::vfgEmaFindWeights
    bool switchedOff = false;
    std::string method, reqBackend, reqTier;   // fg_method, ml_backend, ml_tier
};
template <class R, class Choose, class OnBackend, class Rank, class CostAt>
int VfgOnlyEstimate(std::vector<R> rows, const VfgOnlyAsk& q, Choose choose, OnBackend onBackend, Rank rank, CostAt costAt, bool* fits = nullptr)
{
    if (fits) *fits = false;
    const double fps = q.fps > 1 ? q.fps : 23.976;
    if (MlPassesThrough(q.fixedK, fps, q.displayHz)) return 1;   // MlCreate: "x1: the clip passes through", before any row is read
    const int wantK = MlWantK(q.fixedK, fps, q.displayHz);
    const int pinK = q.fixedK >= 2 ? wantK : 2;   // MlCreate's pin multiplier (x2 or the asked one)
    auto isVfg = [](const R& x) { return x.candidate.tier.rfind("vfg", 0) == 0; };
    if (!q.reqBackend.empty()) {
        // ml_backend set: MlCreate skips choose; a VFG word runs its best gate-passed row on that backend at pinK, else
        // PushFlow runs there (not VFG-EMA: the Mac takes VideoToolbox)
        if (!VfgPinOnBackend(q.method, q.reqBackend, q.reqTier, q.switchedOff)) return 0;
        std::vector<R> on;
        for (const auto& x : rows) if (isVfg(x) && VfgGatePassed(x) && onBackend(x)) on.push_back(x);
        if (!BestGatePassed(on, rank, [&](const R& x) { return costAt(x, pinK); })) return 0;
        if (fits) *fits = choose(on, fps, wantK).ok;
        return pinK;
    }
    VfgOnlyRows(&rows, q.pinned);
    if (!q.pinned && !q.weightsFound) rows.clear();   // MlCreate: Auto without VFG-EMA's weights keeps it out (then declines)
    if (rows.empty()) return -1;
    const auto c = choose(rows, fps, wantK);
    const bool gatePassed = q.pinned && BestGatePassed(rows, rank, [&](const R& x) { return costAt(x, pinK); }) != nullptr;
    if (fits) *fits = c.ok;
    return VfgPinnedMultiplier(c.ok ? MlAutoK(q.fixedK, c.multiplier, fps, q.displayHz) : 0, c.ok, q.pinned, gatePassed, pinK);
}
// smoother: 0 Auto, 1 off, 2..kPortableMaxK fixed (the same words as the registry's Smoother); displayHz <= 0: unknown (Auto then
// aims at x2)
// gpu: the GPU engine (no cap at 2 above 1080p: its costs are measured the same way, the cap was the CPU's)
// showMs: the player's GPU work per shown frame (< 0: the prior kPortableShowMs4k at a 16:9 picture of this height)
// showMs 0: the player is full screen (no composition). vrr: 1 = variable refresh runs (vrr_probe.h; any multiplier that
// fits, the larger), 0 / -1 = a fixed refresh (known / assumed): Auto takes the multiplier with the shortest longest hold
// on screen, a tie going to the even cadence, then to the larger (PushMpcAuto.h's rule; 240 Hz: 5x rather than an
// uneven 6x-9x), and one new frame per refresh needs kPortableSpareMs more.
inline PortableK DecidePortableK(int smoother, double srcFps, double displayHz, int height, double meMs, double genMs, bool gpu = false, double showMs = -1, int vrr = -1)
{
    PortableK r;
    if (srcFps <= 0) srcFps = 23.976;
    r.budgetMs = 1000.0 / srcFps * kCpuShare;
    if (showMs < 0) showMs = kPortableShowMs4k * (double(height) * double(height) * 16.0 / 9.0) / (3840.0 * 2160.0);
    auto cost = [&](int k) { return k <= 1 ? 0.0 : meMs + (k - 1) * genMs + (gpu ? k * showMs : 0.0); };
    auto hold = [&](int k) {
        const double out = srcFps * k;
        if (displayHz <= 0 || vrr == 1) return 1000.0 / out;
        const double q = displayHz / out, n = std::round(q);
        const bool even = n >= 1 && std::fabs(q - n) / n <= 0.02;
        return std::max(1.0, even ? n : std::ceil(q)) * 1000.0 / displayHz;
    };
    auto evenAt = [&](int k) { const double q = displayHz / (srcFps * k), n = std::round(q); return vrr == 1 || (displayHz > 0 && n >= 1 && std::fabs(q - n) / n <= 0.02); };
    auto spare = [&](int k) { return vrr != 1 && displayHz > 0 && displayHz / (srcFps * k) < 1.5 ? kPortableSpareMs : 0.0; };
    char b[256];
    if (smoother == 1) { r.k = 1; r.why = "Smoother off: no frame generation"; return r; }
    if (smoother >= 2) {
        r.k = std::min(smoother, kPortableMaxK); r.costMs = cost(r.k);
        snprintf(b, sizeof(b), "x%d (your setting); measured %.1f ms per source frame of %.1f ms%s", r.k, r.costMs, r.budgetMs,
                 r.costMs > r.budgetMs ? (gpu ? ": over the budget, expect dropped frames" : ": over the CPU budget, expect dropped frames") : "");
        r.why = b;
        return r;
    }
    const int displayK = displayHz > 0 ? std::clamp(int(std::floor(displayHz / srcFps + 0.02)), 1, kPortableMaxK) : 2;
    const int cap = !gpu && height > kAutoMaxHeightFull ? 2 : kPortableMaxK;
    const int want = std::min(displayK, cap);
    int k = 1, lastFit = 1;
    double bestHold = hold(1);
    bool bestEven = true;
    for (int c = 2; c <= want; ++c) {
        if (cost(c) + spare(c) > r.budgetMs) break;
        lastFit = c;
        const double h = hold(c);
        const bool ev = evenAt(c);
        if (k == 1 || h < bestHold - 0.05 || (std::fabs(h - bestHold) <= 0.05 && (ev || !bestEven))) { k = c; bestHold = h; bestEven = ev; }
    }
    r.k = k; r.costMs = cost(k);
    if (want <= 1) snprintf(b, sizeof(b), "Auto: the display (%.2f Hz) is not faster than the source (%.3f fps): x1", displayHz, srcFps);
    else if (k == 1) snprintf(b, sizeof(b), gpu ? "Auto: the GPU path is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms): x1" : "Auto: the CPU is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms): x1", cost(2), r.budgetMs);
    else snprintf(b, sizeof(b), "Auto: x%d (display x%d%s%s; %.1f ms per source frame of %.1f ms; motion %.1f ms, each generated frame %.1f ms%s)", k, displayK,
                  cap < displayK ? ", capped at x2 above 1080p" : "", lastFit > k ? (vrr == 0 ? ", the even cadence at a fixed refresh" : ", the even cadence at a fixed refresh (assumed)") : vrr == 1 ? ", VRR" : "", r.costMs, r.budgetMs, meMs, genMs,
                  gpu ? ", the player's share per shown frame included" : "");
    r.why = b;
    return r;
}

// ------------------------------------------------------------------------------------------------ GPU upscaling
// The GPU engine upscales luma with NIS or FSR1 (EASU + RCAS) and chroma bicubic, to the target: the screen (mpv's
// display resolution, when the script passes it), 1440p, 4K or 5K, keeping the aspect ratio, even sizes. Nothing is
// upscaled when the target is not more than 5 % larger than the source (mpv scales the rest) or unknown.
// upscaler: auto | nis | fsr | off (rtx / vsr mean auto: there is no RTX VSR outside pushcore). Auto picks kAutoUpscaler,
// the better of the two on the CI benchmark (2x from half size, vsplugin.yml (gpu-* jobs)): NIS at sharpness 0.1 led on PSNR on
// both clips (28.48 / 40.08 dB vs FSR1's best 28.34 / 39.84, bilinear 27.45 / 38.06). kDefaultSharpness* are the
// defaults when no sharpness is given.
enum class GpuUpscaler { None = 0, Nis = 1, Fsr = 2 };
inline constexpr GpuUpscaler kAutoUpscaler = GpuUpscaler::Nis;
inline constexpr double kDefaultSharpnessNis = 0.1, kDefaultSharpnessFsr = 0.5;
struct UpscaleChoice { GpuUpscaler kind = GpuUpscaler::None; int w = 0, h = 0; std::string why; };
inline UpscaleChoice DecideUpscale(std::string upscaler, std::string target, int displayW, int displayH, int srcW, int srcH)
{
    for (auto& c : upscaler) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (auto& c : target) c = char(std::tolower(static_cast<unsigned char>(c)));
    UpscaleChoice r;
    r.w = srcW; r.h = srcH;
    if (upscaler == "off" || upscaler == "none" || upscaler == "0") { r.why = "upscaling off (your setting)"; return r; }
    const GpuUpscaler kind = upscaler == "nis" ? GpuUpscaler::Nis : upscaler == "fsr" || upscaler == "fsr1" ? GpuUpscaler::Fsr : kAutoUpscaler;
    int tw = 0, th = 0;
    if (target == "1440p") { tw = 2560; th = 1440; }
    else if (target == "4k" || target == "2160p") { tw = 3840; th = 2160; }
    else if (target == "5k") { tw = 5120; th = 2880; }
    else { tw = displayW; th = displayH; }
    if (tw <= 0 || th <= 0) { r.why = "no upscaling: the display size is unknown (mpv scales)"; return r; }
    const double s = std::min(double(tw) / double(srcW), double(th) / double(srcH));
    if (s <= 1.05) { r.why = "no upscaling: the target is not larger than the source"; return r; }
    r.kind = kind;
    r.w = std::max(2, int(std::lround(srcW * s / 2.0)) * 2);
    r.h = std::max(2, int(std::lround(srcH * s / 2.0)) * 2);
    char b[200];
    snprintf(b, sizeof(b), "%s %dx%d -> %dx%d (%s%s)", kind == GpuUpscaler::Nis ? "NIS" : "FSR1 (EASU + RCAS)", srcW, srcH, r.w, r.h,
             target == "screen" || target.empty() ? "the screen" : target.c_str(), upscaler == "auto" || upscaler.empty() ? ", Auto" : "");
    r.why = b;
    return r;
}

} // namespace pmvs
