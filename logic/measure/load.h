// logic/measure/load.h - PC load over a window: how busy the GPU engines and the CPU were with OUR process and with
// every OTHER process (design notes MEAS1 2.3 / 2.5 LoadSample; section 8: othersBusy is a state-tag input, never a
// multiplier on the frame interval). Pure code: no OS, no GPU, no I/O (C++17). The platform probe
// (platform/os/load_probe.h) or its fake supplies two snapshots; this file only differences them.
// No policy numbers live here: quiet / shared / throttled tags and their thresholds belong to the caller's policy.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <set>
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
    uint64_t card = 0;         // the adapter's number (platform/gpu/adapter.h LuidNumber); 0 = the reader does not tell
};
struct Process { uint32_t pid = 0, parent = 0; std::string name; };   // name: the program's file name
struct LoadSnapshot {
    bool ok = false;
    uint64_t time100ns = 0;       // wall clock of the reading
    std::vector<GpuNodeTime> gpu;
    uint64_t cpuBusy100ns = 0;    // whole machine, summed over all logical processors (kernel - idle + user)
    uint64_t cpuOurs100ns = 0;    // the probed process (kernel + user)
    uint32_t cpus = 0;            // logical processors
    std::vector<Process> processes;   // every process, from a probe that was asked for them (oursIn)
};
// Fractions of wall time over the window. GPU: per engine class, the busiest node of that class. CPU: machine fraction.
struct LoadSample {
    bool ok = false;
    double dtSec = 0;
    double ourBusy[kEngines] = {}, othersBusy[kEngines] = {};
    double cpuOurs = 0, cpuOthers = 0;
    int nodesOverOne = 0;         // limit log: node fractions above 1.0 (counter jitter), reported, never clamped
    double foreignShare = 0;      // the others' busiest shader node (3D or compute) on the asked card, else on an adapter whose shaders we used: what slows our work
};

// The processes that work for us: the player (self), what it started, and our programs by name with what they started.
inline std::set<uint32_t> oursIn(const std::vector<Process>& all, uint32_t self, const std::vector<std::string>& programs) {
    const auto same = [](std::string_view a, std::string_view b) {
        return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
    };
    std::set<uint32_t> ours{self};
    for (auto& p : all)
        if (std::any_of(programs.begin(), programs.end(), [&](const std::string& n) { return same(n, p.name); })) ours.insert(p.pid);
    for (size_t before = 0; before != ours.size();) {   // until no further child is found (the list has no order)
        before = ours.size();
        for (auto& p : all) if (p.parent && ours.count(p.parent)) ours.insert(p.pid);
    }
    return ours;
}

// Window from snapshot a to b; `ours` = the pids counted as ours (any: the player and its helpers, or a test child).
// A process that appears in b only started in the window (its counter starts at 0); a counter that went backwards is a
// reused pid / reset and counts from 0. A process that ended in the window is missing from b: its time is lost (the
// caller ends windows while the processes of interest still run). card: the one that is asked about (GpuNodeTime.card); 0 = where we work.
inline LoadSample loadBetween(const LoadSnapshot& a, const LoadSnapshot& b, const std::set<uint32_t>& ours, uint64_t card = 0) {
    LoadSample s;
    if (!a.ok || !b.ok || b.time100ns <= a.time100ns) return s;
    s.dtSec = double(b.time100ns - a.time100ns) * 1e-7;
    const double dt100 = double(b.time100ns - a.time100ns);
    std::map<std::tuple<uint32_t, std::string>, uint64_t> prev;
    for (auto& g : a.gpu) prev[{g.pid, g.node}] = g.running100ns;
    struct Node { Engine e; uint64_t card; double ours = 0, others = 0; };
    std::map<std::string, Node> nodes;
    for (auto& g : b.gpu) {
        auto it = prev.find({g.pid, g.node});
        const uint64_t p = (it == prev.end() || it->second > g.running100ns) ? 0 : it->second;
        auto& n = nodes.try_emplace(g.node, Node{g.engine, g.card}).first->second;
        (ours.count(g.pid) ? n.ours : n.others) += double(g.running100ns - p) / dt100;
    }
    const auto shaders = [](const Node& n) { return n.e == Engine::k3D || n.e == Engine::Compute; };
    const auto adapter = [](const std::string& node) { return node.substr(0, node.rfind("_eng_")); };
    std::set<std::string> used;
    for (auto& [k, n] : nodes) if (shaders(n) && n.ours > 0) used.insert(adapter(k));
    for (auto& [k, n] : nodes) {
        const int e = int(n.e);
        if (shaders(n) && (card ? n.card == card : used.count(adapter(k)) > 0)) s.foreignShare = std::max(s.foreignShare, n.others);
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
inline LoadSample loadBetween(const LoadSnapshot& a, const LoadSnapshot& b, uint32_t ours) { return loadBetween(a, b, std::set<uint32_t>{ours}); }

// Whether other programs used our GPU (or, asked so, the processor) while something was measured, one look per measuring tick. The window after a loaded one
// counts as loaded too: a GPU time arrives some frames after its frame. No earlier look, or no answer of the OS: Unknown.
class ForeignWatch {
public:
    enum class Is { Unknown, Quiet, Loaded };
    // share: of a shader node, or of the whole processor, from which the others count (the caller's rule); card: the one that is asked, also where none of ours has worked on it yet (0 = where we work)
    ForeignWatch(double share, bool processor = false, uint64_t card = 0) : share_(share), processor_(processor), card_(card) {}
    Is look(LoadSnapshot now, uint32_t self, const std::vector<std::string>& programs) {
        const LoadSample s = loadBetween(before_, now, oursIn(now.processes, self, programs), card_);
        const bool loaded = s.ok && (processor_ ? s.cpuOthers : s.foreignShare) >= share_, late = loaded_;
        before_ = std::move(now); loaded_ = loaded;
        return !s.ok ? Is::Unknown : loaded || late ? Is::Loaded : Is::Quiet;
    }
    void pause() { before_ = {}; loaded_ = false; }   // nothing is measured now: the next look starts a window
private:
    double share_; bool processor_; uint64_t card_; LoadSnapshot before_; bool loaded_ = false;
};

}  // namespace pm::measure
