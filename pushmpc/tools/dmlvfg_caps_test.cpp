// SPDX-License-Identifier: GPL-3.0-only
// P633: rows for pushmpc/dmlvfg_caps.h (DirectML VFG on AMD / Intel / other GPUs). Compile-time rows (static_assert) plus a
// printed count; no GPU. Build: cl /std:c++20 /EHsc /I pushmpc\include pushmpc\tools\dmlvfg_caps_test.cpp
#include "pushmpc/dmlvfg_caps.h"

#include <cstdio>

using namespace pushmpc::dmlvfg;

namespace {
constexpr Files kAll{true, true, true, true};
constexpr Files kNoBuild{false, true, true, true};
constexpr Files kNoOrt{true, false, true, true};
constexpr Files kNoModel{true, true, false, true};
constexpr Files kNoShaders{true, true, true, false};
constexpr uint32_t kAmd = 0x1002, kIntel = 0x8086, kQualcomm = 0x5143, kNvidia = 0x10DE;

// NVIDIA with native VFG (RTX 30/40/50) never routes here, whatever the files and the unlock say
static_assert(!Decide(kNvidia, false, kAll, false, true, true).route && !Decide(kNvidia, false, kAll, false, true, true).available);
static_assert(!Decide(kNvidia, false, kAll, false, true, true).hardware);
// software adapters never
static_assert(!Decide(0x1414, false, kAll, false, true, false).available && !Decide(kAmd, true, kAll, false, true, false).available);
static_assert(!Decide(0, false, kAll, false, true, false).route);

constexpr bool Row(uint32_t vendor, Files f, bool off, bool allows, bool hw, bool avail) {
    const Decision d = Decide(vendor, false, f, off, allows, false);
    return d.route && d.hardware == hw && d.available == avail && (avail ? d.reason[0] == 0 : d.reason[0] != 0);
}
// vendor x files complete / each piece missing x unlock off / pending-or-passed (allows) / failed (!allows)
#define VENDOR_ROWS(v) \
    static_assert(Row(v, kAll, false, true, true, true)); \
    static_assert(Row(v, kAll, false, false, true, false)); \
    static_assert(Row(v, kAll, true, true, false, false)); \
    static_assert(Row(v, kAll, true, false, false, false)); \
    static_assert(Row(v, kNoBuild, false, true, true, false)); \
    static_assert(Row(v, kNoOrt, false, true, true, false)); \
    static_assert(Row(v, kNoModel, false, true, true, false)); \
    static_assert(Row(v, kNoShaders, false, true, true, false)); \
    static_assert(Row(v, kNoModel, true, true, false, false));
VENDOR_ROWS(kAmd)
VENDOR_ROWS(kIntel)
VENDOR_ROWS(kQualcomm)

// the 8x clamp: DirectML VFG at most 8x, native VFG keeps its cap
static_assert(RungCap(true, 16) == 8 && RungCap(true, 8) == 8 && RungCap(true, 4) == 4 && RungCap(true, 2) == 2);
static_assert(RungCap(false, 16) == 16 && RungCap(false, 4) == 4);
static_assert(kMaxMultiplier == 8);
// P639: the quality clamp: DirectML VFG 1..2, native VFG untouched (sensitivity arm)
static_assert(ClampQuality(true, 0) == 1 && ClampQuality(true, 1) == 1 && ClampQuality(true, 2) == 2 && ClampQuality(true, 5) == 2);
static_assert(ClampQuality(false, 0) == 0 && ClampQuality(false, 5) == 5);
}  // namespace

int main() {
    std::printf("dmlvfg_caps_test: 3 vendors x 9 rows + 5 NVIDIA/software rows + 7 clamp rows: pass\n");
    return 0;
}
