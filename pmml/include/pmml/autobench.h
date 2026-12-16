// SPDX-License-Identifier: GPL-3.0-or-later
// Auto for pmml: measure every candidate (runtime/EP x PushFlow tier x per-t / flow once) on the user's GPU at the
// real size, once per card + driver (cached), and pick the best quality whose cost fits the frame budget.
// The measurement of one candidate runs in its own process (pmml_cli probe): a driver or EP fault ends that process,
// not the player, and every ONNX Runtime flavor gets a process of its own. Same rules as the filter's Auto
// (PushMpcAuto.h) and the vsplugin's (autopick.h): a share of the budget, the largest multiplier that fits, quality first.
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

// Auto's pick goes through the one plan's home (logic/auto/candidates.h PickCandidate): the rank of each candidate class, the
// least multiplier (flow once 3) and the share of the source frame time (the preset's own share caps it) are the types data's "fg.candidate" row (its sources:
// tier first, per t over flow once of the same tier (flow once cost 0.3 to 1.6 dB at 4x on public clips), the int8 qnn-split
// just below its float network, VFG-EMA above every PushFlow tier with its three sizes one rank, fidelity scorecard P670 /
// P670c). VFG-EMA's cost is the per-t formula: its probe counts the backbone in packMs and the flow head + merge per t.
// Pick: the way back (the candidate taken, its multiplier, cost and budget) and the words the logs show.
struct Pick {
    bool ok = false;
    Candidate candidate;
    int multiplier = 1;
    double costMs = 0, budgetMs = 0;
    std::string why;
};
// The best candidate for `wantMultiplier` (stepping down to 2 when nothing fits), within the row's share of the source frame time.
// preset: the user's stored Auto preset id (its own "fg.candidate" ranks row, else the types data's; "" or unknown = the default)
Pick pick(const std::vector<ProbeResult>& results, double sourceFps, int wantMultiplier, std::string_view preset);
int rankOf(const Candidate& c, std::string_view preset);   // the preset's rank of a candidate's class (higher is better; -1: no class)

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
bool cacheStore(const std::string& file, const std::string& key, const std::vector<ProbeResult>& results);

std::string toJson(const ProbeResult& r);
bool fromJson(const std::string& json, ProbeResult* r);

}  // namespace pmml
