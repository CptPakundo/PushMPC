// SPDX-License-Identifier: GPL-3.0-or-later
// The ways pmml can run PushFlow and VFG-EMA here, and pmml_cli's probe of them: each candidate (runtime/EP x tier x per-t / flow once) in a process of its own (pmml_cli
// probe): a driver or EP fault ends that process, not the player, and every ONNX Runtime flavor gets a process of its own. What a probe says of VFG-EMA is its correctness
// gate, which the engines ask for; which way runs is the one search's (engines/ml/ml_choice.h), from the times films took.
#pragma once
#include "pmml/pmml.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace pmml {

struct Candidate {
    Backend backend;
    std::string tier = "balanced";   // fast | balanced | quality
    bool flowOnce = false;            // network once per pair, every timestep rebuilt from its grids
    std::string variant;              // VFG-EMA (tiers vfg*): the graph variant that passed the probe's correctness gate (not in the key)
    std::string graphs;               // PushFlow on ONNX Runtime: the kind of its own graphs there (Interpolator::graphs; not in the key)
    std::string key() const;          // "ort:core:trt-rtx:0|quality|once"
    static bool parse(const std::string& key, Candidate* out);
};

struct ProbeResult {
    Candidate candidate;
    bool ok = false;
    std::string error;
    double initMs = 0, packMs = 0, netMs = 0, synthMs = 0;   // medians over the probe's pairs
    int netW = 0, netH = 0;
    std::string describe;
    // cost of one source frame at multiplier m: per t = pack + (m-1)(net + synth); flow once = pack + net + (m-1) synth
    double costMs(int multiplier) const;
};

// The candidates worth measuring for a device list (pmml::listDevices of each flavor).
std::vector<Candidate> candidatesFor(const std::vector<DeviceInfo>& devices);
// vfg: VFG-EMA's tiers too (the caller found its weights), per t, on the GPU EPs its graphs are built and gated for:
// TensorRT-RTX, WebGPU, OpenVINO, CoreML, MIGraphX and DirectML (the Gather warp variant) (not the CPU, ncnn, qnn-split)
std::vector<Candidate> candidatesFor(const std::vector<DeviceInfo>& devices, bool vfg);
bool vfgCandidateEp(const std::string& ep);
bool isVfgTier(const std::string& tier);   // vfg540 / vfg448 / vfg384
// the correctness gate's rule set, stamped ("gate") on cached vfg* rows that carry a gate variant; a vfg* row read back with
// another stamp (or none) loses its variant, so every engine treats it as pre-gate and pmml_cli auto re-probes the size.
// 2 = P717/P722: flow split into bias (full-res px, per warp and axis) + noise (was: one 0.25 px flow rms)
constexpr int kVfgGateRule = 2;

// The cache: one entry per (device name, vendor/device id, driver, size), in <cacheDir>/pmml-autobench.json.
std::string cacheKey(const std::string& device, uint32_t vendorId, uint32_t deviceId, const std::string& driver, int w, int h);
bool cacheLoad(const std::string& file, const std::string& key, std::vector<ProbeResult>* out);
// the entry of a size (the first, of any card)
std::vector<ProbeResult> cachedResults(const std::string& file, int w, int h);
bool cacheStore(const std::string& file, const std::string& key, const std::vector<ProbeResult>& results);

std::string toJson(const ProbeResult& r);
bool fromJson(const std::string& json, ProbeResult* r);

}  // namespace pmml
