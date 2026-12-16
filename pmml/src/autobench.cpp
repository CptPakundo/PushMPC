// SPDX-License-Identifier: GPL-3.0-or-later
#include "pmml/autobench.h"
#include "internal.h"
#include "../../logic/auto/candidates.h"   // the one plan's home for measured candidates (ranks, flow once, share: data)
#include "../../logic/auto/policy_set.h"   // the stored preset's rank row

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

namespace pmml {

using namespace detail;

std::string Candidate::key() const { return backend.key() + "|" + tier + "|" + (flowOnce ? "once" : "pert"); }

bool Candidate::parse(const std::string& key, Candidate* out) {
    const auto a = key.find('|'), b = key.rfind('|');
    if (a == std::string::npos || b == a) return false;
    Candidate c;
    if (!Backend::parse(key.substr(0, a), &c.backend)) return false;
    c.tier = key.substr(a + 1, b - a - 1);
    c.flowOnce = key.substr(b + 1) == "once";
    *out = c;
    return true;
}

double ProbeResult::costMs(int m) const {
    const int extra = std::max(0, m - 1);
    return candidate.flowOnce ? packMs + (extra > 0 ? netMs : 0) + extra * synthMs : packMs + extra * (netMs + synthMs);
}

bool isVfgTier(const std::string& tier) { return tier.rfind("vfg", 0) == 0; }

// preset: the host's stored one (user presets included; policy_set.h Resolve: "" or unknown = the default)
int rankOf(const Candidate& c, std::string_view preset) {
    ProbeResult r;
    r.candidate = c;
    const pm::policy::RankClass* e = pm::CandidateClass(pm::CandidateRanks(pm::policy::OrderOf(preset).policy), pm::CandidatesOf(std::vector<ProbeResult>{ r })[0]);
    return e ? e->rank : -1;
}

Pick pick(const std::vector<ProbeResult>& results, double sourceFps, int wantMultiplier, std::string_view preset) {
    const pm::CandidatePick p = pm::PickCandidate(pm::CandidatesOf(results), pm::policy::OrderOf(preset).policy, sourceFps, wantMultiplier);
    Pick best;
    best.budgetMs = p.budgetMs;
    if (!p.ok) {
        best.why = "no candidate fits even 2x within " + std::to_string(best.budgetMs) + " ms";
        return best;
    }
    best.ok = true;
    best.candidate = results[size_t(p.index)].candidate;
    best.multiplier = p.k;
    best.costMs = p.costMs;
    std::ostringstream ss;
    ss << best.candidate.key() << " at " << p.k << "x: " << best.costMs << " ms of " << best.budgetMs << " ms per source frame";
    if (p.k < wantMultiplier) ss << " (" << wantMultiplier << "x does not fit)";
    if (isVfgTier(best.candidate.tier)) ss << "; VFG-EMA ranked above PushFlow (fidelity scorecard), its cheapest tier that fits";
    best.why = ss.str();
    return best;
}

std::vector<Candidate> candidatesFor(const std::vector<DeviceInfo>& devices) { return candidatesFor(devices, false); }

// DirectML too (frontier-first Auto, 12-06): its graphs (the Gather warp variant) passed the correctness gate here (P725 /
// P746); the autobench + the VFG-EMA gate still decide per PC
bool vfgCandidateEp(const std::string& ep) { return ep == "trt-rtx" || ep == "webgpu" || ep == "openvino" || ep == "coreml" || ep == "migraphx" || ep == "dml"; }

std::vector<Candidate> candidatesFor(const std::vector<DeviceInfo>& devices, bool vfg) {
    std::vector<Candidate> v;
    if (vfg)
        for (const auto& d : devices) {
            if (!vfgCandidateEp(d.backend.ep) || d.type == "CPU") continue;
            for (const char* tier : {"vfg540", "vfg448", "vfg384"}) {
                Candidate c;
                c.backend = d.backend;
                c.tier = tier;
                v.push_back(c);
            }
        }
    for (const auto& d : devices) {
        // the CPU only as a last resort, and only the Fast tier
        const bool cpu = d.backend.ep == "cpu" || d.type == "CPU";
        for (const char* tier : {"quality", "balanced", "fast"}) {
            if (cpu && std::string(tier) != "fast") continue;
            for (bool once : {false, true}) {
                Candidate c;
                c.backend = d.backend;
                c.tier = tier;
                c.flowOnce = once;
                v.push_back(c);
            }
        }
    }
    // O4 on Snapdragon: the int8 network on the NPU with the warp on the Adreno GPU, when the QNN EP offers both devices
    const auto has = [&](const char* ep) { return std::any_of(devices.begin(), devices.end(), [&](const DeviceInfo& d) { return d.backend.ep == ep; }); };
    if (has("qnn") && has("qnn-gpu")) {
        for (const char* tier : {"quality", "balanced", "fast"})
            for (bool once : {false, true}) {
                Candidate c;
                c.backend.ep = "qnn-split";
                c.tier = tier;
                c.flowOnce = once;
                v.push_back(c);
            }
    }
    return v;
}

static std::string sanitize(std::string s) {
    for (char& c : s) if (c == '.' || c == '"' || c == '\\') c = '_';
    return s;
}

std::string cacheKey(const std::string& device, uint32_t vendorId, uint32_t deviceId, const std::string& driver, int w, int h) {
    char ids[64];
    std::snprintf(ids, sizeof ids, "%04x-%04x", vendorId, deviceId);
    return sanitize(device + " " + ids + " drv " + driver + " " + std::to_string(w) + "x" + std::to_string(h));
}

std::string toJson(const ProbeResult& r) {
    std::ostringstream ss;
    ss << "{\"candidate\": \"" << jsonEscape(r.candidate.key()) << "\", \"ok\": " << (r.ok ? 1 : 0) << ", \"error\": \"" << jsonEscape(r.error)
       << "\", \"initMs\": " << r.initMs << ", \"packMs\": " << r.packMs << ", \"netMs\": " << r.netMs << ", \"synthMs\": " << r.synthMs
       << ", \"netW\": " << r.netW << ", \"netH\": " << r.netH << ", \"describe\": \"" << jsonEscape(r.describe) << "\"";
    if (!r.candidate.variant.empty()) {
        if (isVfgTier(r.candidate.tier)) ss << ", \"gate\": " << kVfgGateRule;
        ss << ", \"variant\": \"" << jsonEscape(r.candidate.variant) << "\"";
    }
    ss << "}";
    return ss.str();
}

bool fromJson(const std::string& j, ProbeResult* r) {
    ProbeResult p;
    if (!Candidate::parse(jsonString(j, "candidate"), &p.candidate)) return false;
    p.ok = jsonNumber(j, "ok") != 0;
    p.error = jsonString(j, "error");
    p.initMs = jsonNumber(j, "initMs"); p.packMs = jsonNumber(j, "packMs"); p.netMs = jsonNumber(j, "netMs"); p.synthMs = jsonNumber(j, "synthMs");
    p.netW = int(jsonNumber(j, "netW")); p.netH = int(jsonNumber(j, "netH"));
    p.describe = jsonString(j, "describe");
    p.candidate.variant = jsonString(j, "variant");
    // gated under an older rule set (kVfgGateRule): pre-gate for every engine
    if (isVfgTier(p.candidate.tier) && int(jsonNumber(j, "gate")) != kVfgGateRule) p.candidate.variant.clear();
    *r = p;
    return true;
}

bool cacheLoad(const std::string& file, const std::string& key, std::vector<ProbeResult>* out) {
    const std::string all = readText(file);
    if (all.empty()) return false;
    std::string entry;
    if (!jsonRaw(all, "entries." + key, &entry)) return false;
    std::string results;
    if (!jsonRaw(entry, "results", &results)) return false;
    out->clear();
    for (const auto& k : jsonKeys(results, "")) {
        std::string raw;
        if (!jsonRaw(results, k, &raw)) continue;
        ProbeResult r;
        if (fromJson(raw, &r)) out->push_back(r);
    }
    return !out->empty();
}

bool cacheStore(const std::string& file, const std::string& key, const std::vector<ProbeResult>& results) {
    // keep the other entries (other cards, drivers, sizes)
    const std::string all = readText(file);
    std::ostringstream ss;
    ss << "{\n  \"schema\": 1,\n  \"entries\": {\n";
    bool first = true;
    for (const auto& k : jsonKeys(all, "entries")) {
        if (k == key) continue;
        std::string raw;
        if (!jsonRaw(all, "entries." + k, &raw)) continue;
        ss << (first ? "" : ",\n") << "    \"" << k << "\": " << raw;
        first = false;
    }
    ss << (first ? "" : ",\n") << "    \"" << key << "\": {\"time\": " << static_cast<long long>(std::time(nullptr)) << ", \"pmml\": \"" << kVersion << "\", \"results\": {\n";
    for (size_t i = 0; i < results.size(); ++i)
        ss << "      \"" << sanitize(results[i].candidate.key()) << "\": " << toJson(results[i]) << (i + 1 < results.size() ? ",\n" : "\n");
    ss << "    }}\n  }\n}\n";
    const std::filesystem::path tmp = pm::stored::Path(file + ".tmp");   // the file as cacheLoad's readText opens it (D20)
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << ss.str();
    }
    std::error_code ec;
    std::filesystem::rename(tmp, pm::stored::Path(file), ec);   // replaces the old one
    return !ec;
}

}  // namespace pmml
