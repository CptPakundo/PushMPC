// SPDX-License-Identifier: GPL-3.0-only
// P633: VFG through the engine's DirectML backend (FrameGenerationBackend::AmdVfg) on AMD, Intel and other non-NVIDIA GPUs,
// Experimental behind its self-test (unlock DmlVfg). Pure: pushcore feeds it the engine's file probes
// (VfgAmdDmlBackend::compiledIn / dmlRuntimeAvailable / modelDllAvailable / shadersAvailable) and the unlock decision;
// filter/tools/auto_test runs its rows without AMD or Intel hardware. NVIDIA never comes here (native VFG, unchanged).
#pragma once

#include <cstdint>

namespace pushmpc::dmlvfg {

constexpr uint32_t kMaxMultiplier = 8;   // the engine's AmdVfg limit (EnhancementSettings validate, EffectChain)

struct Files { bool compiledIn = false, dmlOrt = false, modelDll = false, shaders = false; };

struct Decision {
    bool route = false;        // this adapter is a DirectML VFG candidate (non-NVIDIA hardware GPU)
    bool hardware = false;     // CAP hardware bit: a candidate and the unlock not switched off
    bool available = false;    // CAP available bit: files complete and the unlock on or its self-test pending
    const char* reason = "";   // why not (empty when available)
};

// vendor: PCI vendor id; software: WARP / Basic Render; unlockOff: Unlocks\DmlVfg = 0 or PUSHMPC_DISABLE_DMLVFG=1;
// unlockAllows: the unlock decision is on (self-test passed / forced) or runs its self-test (pending)
constexpr Decision Decide(uint32_t vendor, bool software, const Files& f, bool unlockOff, bool unlockAllows) {
    Decision d;
    if (vendor == 0x10DE) { d.reason = "NVIDIA runs native VFG"; return d; }
    if (software || vendor == 0 || vendor == 0x1414) { d.reason = "needs a hardware GPU (DirectML VFG does not run on a software adapter)"; return d; }
    d.route = true;
    if (unlockOff) { d.reason = "switched off (PUSHMPC_DISABLE_DMLVFG / Unlocks DmlVfg = 0)"; return d; }
    d.hardware = true;
    if (!f.compiledIn) { d.reason = "this pushcore was built without the DirectML VFG backend"; return d; }
    if (!f.dmlOrt) { d.reason = "DirectML / ONNX Runtime for VFG are not installed (runtime\\amd-vfg)"; return d; }
    if (!f.modelDll) { d.reason = "the VFG model DLL is not installed (runtime\\amd-vfg)"; return d; }
    if (!f.shaders) { d.reason = "the DirectML VFG shaders are missing"; return d; }
    if (!unlockAllows) { d.reason = "Experimental DirectML VFG failed its self-test on this adapter + driver (off until a new driver)"; return d; }
    d.available = true;
    return d;
}

// the multiplier cap of the VFG rung: native VFG keeps the caller's cap, DirectML VFG at most 8x
constexpr uint32_t RungCap(bool dml, uint32_t cap) { return dml && cap > kMaxMultiplier ? kMaxMultiplier : cap; }
// P639: DirectML VFG's quality is 1 or 2 only (no mixed tiers); native VFG keeps the caller's value
constexpr uint32_t ClampQuality(bool dml, uint32_t q) { return !dml ? q : q < 1 ? 1u : q > 2 ? 2u : q; }

}  // namespace pushmpc::dmlvfg
