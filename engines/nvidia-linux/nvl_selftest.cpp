// The RTX 30 VFG gate (nvl_selftest.h).
#include "../../base/env.h"   // the one environment reader
#include "nvl_selftest.h"
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include "../../engine/include/pushmpc/pm_root.h"   // data root from the names table
#else
#include <dlfcn.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>
#include "nvl_ampere.h"
#include "../../engine/include/pushmpc/vfg_library.h"
#include <filesystem>
#include "nvl_engine.h"
#include "nvl_os.h"

#ifndef _WIN32
extern char** environ;
#endif

namespace pmvs::nvl {

std::string SelfTestKey(const GpuInfo& g)
{
    // the build that lies here: what was found with one library says nothing of another
    std::error_code e; const auto size = std::filesystem::file_size(std::filesystem::u8path(VfxApi::LibDir(g.runtimeDir)) / os::EffectFile(sel::kVfg), e);
    const pm::vfg::Library* lib = e ? nullptr : pm::vfg::Of(pm::vfg::kLinux, size);
    return g.name + "|" + std::to_string(g.driverVersion) + "|" + (lib ? std::string(lib->sha256).substr(0, 16) : e ? "none" : std::to_string(size));
}

std::string SelfTestCachePath()
{
#ifdef _WIN32
    const char* l = pm_env("LOCALAPPDATA");
    return l ? pm::DataRootWinA(l) + "\\cache\\nvvfx-selftest" : std::string();
#else
    const char* x = pm_env("XDG_CACHE_HOME");
    if (x && *x == '/') return std::string(x) + "/pushmpc/nvvfx-selftest";
    const char* h = pm_env("HOME");
    return h ? std::string(h) + "/.cache/pushmpc/nvvfx-selftest" : std::string();
#endif
}

int ReadSelfTest(const std::string& key)
{
    std::ifstream f(SelfTestCachePath());
    std::string line;
    int r = -1;
    while (std::getline(f, line)) {
        const size_t t = line.rfind('\t');
        if (t != std::string::npos && line.substr(0, t) == key) r = line.substr(t + 1) == "pass" ? 1 : 0;
    }
    return r;
}

void WriteSelfTest(const std::string& key, bool pass)
{
    const std::string path = SelfTestCachePath();
    if (path.empty()) return;
#ifdef _WIN32
    const char sep = '\\';
    auto makeDir = [](const std::string& d) { _mkdir(d.c_str()); };
#else
    const char sep = '/';
    auto makeDir = [](const std::string& d) { mkdir(d.c_str(), 0755); };
#endif
    std::string dir = path.substr(0, path.rfind(sep));
    for (size_t p = 1; p != std::string::npos; p = dir.find(sep, p + 1)) makeDir(dir.substr(0, p));
    makeDir(dir);
    std::ofstream f(path, std::ios::app);
    f << key << '\t' << (pass ? "pass" : "fail") << '\n';
}

#ifdef _WIN32
// Windows (on Arm): the self-test exists for the RTX 30 compatibility only, which this build never needs
std::string SelfTestExe() { return {}; }
int RunSelfTest(const std::string&, const std::string&, int, int, std::string& log) { log = "not needed on Windows"; return -1; }
#else
std::string SelfTestExe()
{
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&SelfTestExe), &info) || !info.dli_fname) return {};
    std::string p = info.dli_fname;
    const size_t s = p.rfind('/');
    return (s == std::string::npos ? std::string(".") : p.substr(0, s)) + "/pushmpc-nvvfx-selftest";
}

int RunSelfTest(const std::string& exe, const std::string& runtimeDir, int device, int timeoutS, std::string& log)
{
    if (access(exe.c_str(), X_OK) != 0) { log = exe + " is missing"; return -1; }
    const std::string dev = std::to_string(device);
    std::vector<std::string> args = { exe, "--ampere", "--quiet", "--device", dev };
    if (!runtimeDir.empty()) { args.push_back("--runtime"); args.push_back(runtimeDir); }
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawn(&pid, exe.c_str(), nullptr, nullptr, argv.data(), environ) != 0) { log = "posix_spawn failed"; return -1; }
    // it writes its own answer; one that hung or crashed has none, and every film would wait for it again
    const auto never = [&] { WriteSelfTest(SelfTestKey(ProbeGpu(device, runtimeDir)), false); return 0; };
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutS);
    int status = 0;
    for (;;) {
        const pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0) { log = "waitpid failed"; return -1; }
        if (std::chrono::steady_clock::now() > until) { kill(pid, SIGKILL); waitpid(pid, &status, 0); log = "timed out"; return never(); }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (WIFEXITED(status)) { const int rc = WEXITSTATUS(status); log = "exit " + std::to_string(rc); return rc == 0 ? 1 : rc == 1 ? 0 : -1; }   // 2: it could not run
    const int by = WTERMSIG(status); log = "killed by signal " + std::to_string(by);
    return by == SIGINT || by == SIGTERM || by == SIGHUP || by == SIGKILL ? -1 : never();   // somebody ended it: nothing is known
}
#endif

bool SelfTestRun(const GpuInfo& g, bool ampere, std::string& report)
{
    const int w = 1280, h = 720, box = 160, shift = 64;
    EngineConfig cfg;
    cfg.srcW = w; cfg.srcH = h; cfg.bits = 8;
    cfg.plan.k = 2; cfg.plan.vfgQuality = 1; cfg.plan.outW = w; cfg.plan.outH = h;
    cfg.ampere = ampere; cfg.slots = 4;
    Engine e;
    std::string err;
    if (!e.Open(g, cfg, err)) { report = "open: " + err; return false; }
    // three frames: a bright box on grey moving right by `shift` per frame, with a little texture
    auto frame = [&](int x0, std::vector<uint8_t>& y, std::vector<uint8_t>& u, std::vector<uint8_t>& v) {
        y.assign(size_t(w) * h, 0); u.assign(size_t(w / 2) * (h / 2), 128); v.assign(size_t(w / 2) * (h / 2), 128);
        for (int yy = 0; yy < h; ++yy)
            for (int xx = 0; xx < w; ++xx) {
                const bool in = xx >= x0 && xx < x0 + box && yy >= h / 2 - box / 2 && yy < h / 2 + box / 2;
                y[size_t(yy) * w + xx] = uint8_t(in ? 220 : 60 + ((xx / 8 + yy / 8) & 1) * 20);
            }
    };
    std::vector<uint8_t> Y[3], U[3], V[3];
    for (int i = 0; i < 3; ++i) frame(200 + i * shift, Y[i], U[i], V[i]);
    std::vector<uint8_t> mid, mu, mv; frame(200 + shift + shift / 2, mid, mu, mv);   // truth between frames 1 and 2
    SrcView sv; sv.width = w; sv.height = h; sv.bits = 8; sv.fmt.bits = 8; sv.fmt.full = false; sv.fmt.matrix = 1;
    int gen = -1;
    for (int i = 0; i < 3; ++i) {
        sv.data[0] = Y[i].data(); sv.data[1] = U[i].data(); sv.data[2] = V[i].data();
        sv.stride[0] = w; sv.stride[1] = sv.stride[2] = w / 2;
        if (!e.Upload(sv, i & 1, err)) { report = "upload: " + err; return false; }
        if (i == 2) { gen = e.Generate(i & 1, 1, 2, true, err); if (gen < 0) { report = "VFG: " + err; return false; } }
    }
    if (!e.Wait(gen, 30000)) { report = "VFG did not finish (CUDA error or timeout)"; return false; }
    const OutView o = e.View(gen);
    double dMid = 0, dA = 0, dB = 0, mean = 0, meanIn = 0;
    for (int yy = 0; yy < h; ++yy)
        for (int xx = 0; xx < w; ++xx) {
            const double g8 = o.data[0][o.pitch[0] * size_t(yy) + size_t(xx)];
            const size_t i = size_t(yy) * w + xx;
            dMid += std::fabs(g8 - mid[i]); dA += std::fabs(g8 - Y[1][i]); dB += std::fabs(g8 - Y[2][i]);
            mean += g8; meanIn += 0.5 * (Y[1][i] + Y[2][i]);
        }
    const double n = double(w) * h;
    dMid /= n; dA /= n; dB /= n; mean /= n; meanIn /= n;
    // the engine writes limited range: the test frames were limited too, so the codes compare directly
    char b[256];
    snprintf(b, sizeof(b), "VFG x2 1280x720%s: |gen-mid| %.2f, |gen-A| %.2f, |gen-B| %.2f, mean %.1f (inputs %.1f); hooks: %u retargeted loads, %u spoofs, %u rejected",
             ampere ? " (RTX 30 compatibility)" : "", dMid, dA, dB, mean, meanIn, AmpereCompat::PatchedLoads(), AmpereCompat::AttributeSpoofs(), AmpereCompat::RejectedLoads());
    report = b;
    const bool finite = std::isfinite(dMid) && mean > 10;
    return finite && std::fabs(mean - meanIn) < 0.05 * meanIn + 2 && dMid < dA && dMid < dB && (!ampere || AmpereCompat::PatchedLoads() > 0);
}

} // namespace pmvs::nvl
