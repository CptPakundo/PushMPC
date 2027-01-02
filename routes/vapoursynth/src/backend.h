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
// Off switch for VFG-EMA (every OS): the unlock DmlVfg Off (platform.h ReadUnlockSetting; BackendProbe.mlVfgOff; ml_vs.cpp drops its candidates).
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "../../../engines/ml/vfg_words.h"   // VFG-EMA's words: IsVfgEmaMethod, VfgEmaInAuto
#include "../../../logic/auto/portable_k.h"   // DecidePortable: Auto's plan for the portable engines; kPortableMaxK; cadence.h
#include "../../../logic/auto/policy_set.h"   // the preset data DecidePortable keeps to
#include "../../../logic/settings/settings_abi.h"   // PM_SMOOTHER_AUTO / _OFF
#include "../../../platform/display/vrr_active.h"   // VrrActive: VRR for Auto's cadence (DecidePortable callers)

namespace pmvs {

// The largest multiplier of the portable engines (CPU, Vulkan; mpv, VapourSynth, Kodi, VLC, the hook) and of pmml:
// PushMPC's ceiling PUSHCORE_MAX_MULTIPLIER (engine/include/pushmpc/pushcore_abi.h, VFG16's), which this pure header
// cannot include on every platform; pushmpc_vs.cpp and the mpv engine static_assert that the two agree. The engines
// place generated frames at t = j / k for any k.
using pm::kPortableMaxK;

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
    bool mlVfgOff = false;        // VFG-EMA switched off (unlock DmlVfg Off): never picked, whatever mlVfgK says
    int srcHeight = 0;            // the clip (SelectBackend's optional width / height), 0 = unknown
    uint32_t capsAvailable = 0;   // pushcore_capabilities' available bits (PUSHCORE_CAP_*)
    bool anyGpuDisabled = false;  // PUSHMPC_DISABLE_ANYGPUCORE=1: pushcore on RTX only (the old rule)
    bool mlVfgPinned = false;     // fg_method is a VFG word (IsVfgEmaMethod) and VFG-EMA is not switched off: the user's
                                  // setting wins (Linux PickInterp: over the optical-flow tier; Mac text: no "fits")
    bool mlVfgFits = false;       // a measured VFG-EMA row runs this clip in real time (mlVfgK is a real fit, not the pinned
                                  // x2 below real time): the Mac's pinned text says "measured", else "may not keep up"
};
inline bool IsRtxFamily(uint32_t f) { return f >= 1 && f <= 4; }
// the IINA bridge tries it first when the file asks for x2 or more and no engine is forced (PUSHMPC_IINA_BACKEND, tests)
inline bool BridgeTriesVfgFirst(int k, const std::string& forcedBackend) { return k >= 2 && forcedBackend.empty(); }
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

// ------------------------------------------------------------------------------------------------ the multiplier
// Auto's plan for the portable engines is logic/auto/portable_k.h DecidePortable.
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
struct UpscaleChoice { GpuUpscaler kind = GpuUpscaler::None; int w = 0, h = 0; std::string why; bool byAuto = false; };   // byAuto: nobody named the upscaler
inline UpscaleChoice DecideUpscale(std::string upscaler, std::string target, int displayW, int displayH, int srcW, int srcH)
{
    for (auto& c : upscaler) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (auto& c : target) c = char(std::tolower(static_cast<unsigned char>(c)));
    UpscaleChoice r;
    r.w = srcW; r.h = srcH;
    if (upscaler == "off" || upscaler == "none" || upscaler == "0") { r.why = "upscaling off (your setting)"; return r; }
    const GpuUpscaler kind = upscaler == "nis" ? GpuUpscaler::Nis : upscaler == "fsr" || upscaler == "fsr1" ? GpuUpscaler::Fsr : kAutoUpscaler;
    r.byAuto = upscaler != "nis" && upscaler != "fsr" && upscaler != "fsr1";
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
