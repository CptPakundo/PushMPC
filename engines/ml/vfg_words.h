// engines/ml/vfg_words.h - VFG-EMA by its names: the fg_method words that pin it or keep it out, its label and mark, Auto's policy for it, and which rows an ml_backend
// pin matches. Pure. Contract: tests/unit/apple_test.cpp
#pragma once
#include <algorithm>
#include <cctype>
#include <string>

namespace pmvs {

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
// it). EPs without gate numbers stay marked Experimental (VfgEmaExperimental).
inline constexpr bool kVfgEmaAutoEligible = true;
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
// P739: the rows an ml_backend pin matches. With a device number ("ort:directml:dml:1") that device only; without one
// ("dml", "ort:directml:dml": parse gives device 0) the rows measured on the adapter in use (inUseDevice), never a
// silently parsed 0. B: pmml::Backend (runtime, flavor, ep, device)
template <class B> bool PinBackendMatches(const std::string& asked, const B& parsed, const B& row, int inUseDevice)
{
    if (row.runtime != parsed.runtime || row.flavor != parsed.flavor || row.ep != parsed.ep) return false;
    const bool hasDevice = std::count(asked.begin(), asked.end(), ':') >= 3;
    return row.device == (hasDevice ? parsed.device : inUseDevice);
}

}  // namespace pmvs
