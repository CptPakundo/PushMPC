// pushmpc-nvvfx-selftest: the RTX 30 VFG gate (nvl_selftest.h) and a smoke test of the Linux NVIDIA backend.
//   pushmpc-nvvfx-selftest [--ampere] [--hud] [--device N] [--runtime DIR] [--quiet]
// Without --ampere: VFG as NVIDIA ships it (Ada / Blackwell / Hopper), then HUD Lock's kernels against the rule. With
// --ampere: through the RTX 30 compatibility only; the result is cached for Auto. --hud: HUD Lock's kernels only (needs
// just the driver: the rule's golden sequence on this GPU, exact mismatch counts). Exit 0 = plausible output / exact
// match, 1 = implausible, mismatching or failed, 2 = cannot run here.
#include "../../base/env.h"   // the one environment reader
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "nvl_engine.h"
#include "nvl_selftest.h"

using namespace pmvs::nvl;

int main(int argc, char** argv)
{
    bool ampere = false, quiet = false, gpu = false, hudOnly = false;
    int device = -1;
    std::string runtime;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--ampere")) ampere = true;
        else if (!std::strcmp(argv[i], "--quiet")) quiet = true;
        else if (!std::strcmp(argv[i], "--gpu")) gpu = true;
        else if (!std::strcmp(argv[i], "--hud")) hudOnly = true;
        else if (!std::strcmp(argv[i], "--device") && i + 1 < argc) device = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--runtime") && i + 1 < argc) runtime = argv[++i];
        else { std::fprintf(stderr, "usage: %s [--gpu] [--ampere] [--hud] [--device N] [--runtime DIR] [--quiet]\n", argv[0]); return 2; }
    }
    // the GPU only on purpose: --ampere (Auto's own call from the plugin), --gpu / --hud (a tester), PUSHMPC_TEST_GPU=1 (CI)
    const char* allow = pm_env("PUSHMPC_TEST_GPU");
    if (!ampere && !gpu && !hudOnly && !(allow && !std::strcmp(allow, "1"))) { std::fprintf(stderr, "pass --gpu to run the self-test on this machine's GPU\n"); return 2; }
    const GpuInfo g = ProbeGpu(device, runtime);
    if (!quiet) std::printf("GPU: %s (SM %d.%d, %s), driver %d, runtime %s%s\n", g.driver ? g.name.c_str() : "none", g.major, g.minor, g.arch.label, g.driverVersion,
                            g.runtimeDir.c_str(), g.runtime ? "" : " (missing)");
    if (!g.driver) { std::fprintf(stderr, "no NVIDIA GPU: %s\n", g.why.c_str()); return 2; }
    // HUD Lock's kernels against the rule (never part of the RTX 30 gate's cached result)
    // 1 match, 0 mismatch / failure, -1 not in this build (skipped); the counts are printed either way
    bool hudExact = false;
    auto hud = [&]() {
        std::string report;
        const int r = HudSelfTestRun(g, report, hudExact);
        std::printf("%s: %s\n", r > 0 ? "PASS" : r == 0 ? "FAIL" : "SKIP", report.c_str());
        return r;
    };
    if (hudOnly) { const int r = hud(); return r > 0 ? 0 : r == 0 ? 1 : 2; }
    if (!g.runtime) { std::fprintf(stderr, "%s\n", g.runtimeWhy.c_str()); return 2; }
    std::string report;
    const bool pass = SelfTestRun(g, ampere, report);
    std::printf("%s: %s\n", pass ? "PASS" : "FAIL", report.c_str());
    if (ampere) { WriteSelfTest(SelfTestKey(g), pass); return pass ? 0 : 1; }
    // the plain run: HUD Lock decides the exit status only where it promises zero mismatches (its exact module ran)
    const int h = hud();
    return pass && (h != 0 || !hudExact) ? 0 : 1;
}
