// logic/measure/load.h - PC load over a window: how busy the GPU engines and the CPU were with OUR process and with
// every OTHER process (design notes MEAS1 2.3 / 2.5 LoadSample; section 8: othersBusy is a state-tag input, never a
// multiplier on the frame interval). Pure code: no OS, no GPU, no I/O (C++17). The platform probe
// (platform/os/load_probe.h) or its fake supplies two snapshots; this file only differences them.
// No policy numbers live here: quiet / shared / throttled tags and their thresholds belong to the caller's policy.
#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace pm::measure {

enum class Engine { k3D, Compute, VideoDecode, VideoEncode, Copy, Other, Count };
constexpr int kEngines = int(Engine::Count);
inline const char* engineName(Engine e) {
    static const char* n[kEngines] = {"3D", "Compute", "VideoDecode", "VideoEncode", "Copy", "Other"};
    return n[int(e)];
}
// The OS's engine type text (Windows: "3D", "Compute_0", "Cuda", "VideoDecode", "Copy", ...) -> engine class.
inline Engine engineFromType(std::string_view t) {
    auto has = [&](std::string_view s) { return t.substr(0, s.size()) == s; };
    if (has("3D") || has("Graphics")) return Engine::k3D;
    if (has("Compute") || has("Cuda")) return Engine::Compute;
    if (has("VideoDecode")) return Engine::VideoDecode;
    if (has("VideoEncode")) return Engine::VideoEncode;
    if (has("Copy")) return Engine::Copy;
    return Engine::Other;
}

// One engine node's cumulative running time for one process. `node` names the physical node uniquely across adapters
// (adapter LUID + engine index); the probe builds it, this file only compares it.
struct GpuNodeTime {
    uint32_t pid = 0;
    std::string node;
    Engine engine = Engine::Other;
    uint64_t running100ns = 0;
};
struct LoadSnapshot {
    bool ok = false;
    uint64_t time100ns = 0;       // wall clock of the reading
    std::vector<GpuNodeTime> gpu;
    uint64_t cpuBusy100ns = 0;    // whole machine, summed over all logical processors (kernel - idle + user)
    uint64_t cpuOurs100ns = 0;    // the probed process (kernel + user)
    uint32_t cpus = 0;            // logical processors
};
// Fractions of wall time over the window. GPU: per engine class, the busiest node of that class. CPU: machine fraction.
struct LoadSample {
    bool ok = false;
    double dtSec = 0;
    double ourBusy[kEngines] = {}, othersBusy[kEngines] = {};
    double cpuOurs = 0, cpuOthers = 0;
    int nodesOverOne = 0;         // limit log: node fractions above 1.0 (counter jitter), reported, never clamped
};

// Window from snapshot a to b; `ours` = the pid counted as ours (any pid: the player, or a test child).
// A process that appears in b only started in the window (its counter starts at 0); a counter that went backwards is a
// reused pid / reset and counts from 0. A process that ended in the window is missing from b: its time is lost (the
// caller ends windows while the processes of interest still run).
inline LoadSample loadBetween(const LoadSnapshot& a, const LoadSnapshot& b, uint32_t ours) {
    LoadSample s;
    if (!a.ok || !b.ok || b.time100ns <= a.time100ns) return s;
    s.dtSec = double(b.time100ns - a.time100ns) * 1e-7;
    const double dt100 = double(b.time100ns - a.time100ns);
    std::map<std::tuple<uint32_t, std::string>, uint64_t> prev;
    for (auto& g : a.gpu) prev[{g.pid, g.node}] = g.running100ns;
    struct Node { Engine e; double ours = 0, others = 0; };
    std::map<std::string, Node> nodes;
    for (auto& g : b.gpu) {
        auto it = prev.find({g.pid, g.node});
        const uint64_t p = (it == prev.end() || it->second > g.running100ns) ? 0 : it->second;
        auto& n = nodes.try_emplace(g.node, Node{g.engine}).first->second;
        (g.pid == ours ? n.ours : n.others) += double(g.running100ns - p) / dt100;
    }
    for (auto& [k, n] : nodes) {
        const int e = int(n.e);
        s.ourBusy[e] = std::max(s.ourBusy[e], n.ours);
        s.othersBusy[e] = std::max(s.othersBusy[e], n.others);
        s.nodesOverOne += (n.ours > 1.0) + (n.others > 1.0);
    }
    if (b.cpus) {
        const double cap = dt100 * b.cpus;
        const double all = double(int64_t(b.cpuBusy100ns - a.cpuBusy100ns)) / cap;
        s.cpuOurs = double(int64_t(b.cpuOurs100ns - a.cpuOurs100ns)) / cap;
        s.cpuOthers = all - s.cpuOurs;
    }
    s.ok = true;
    return s;
}

}  // namespace pm::measure
