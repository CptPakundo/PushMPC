// SPDX-License-Identifier: GPL-3.0-only
// module (dmlvfg) of logic_test (logic_test.h), compile-time only: P633's rows for pushmpc/dmlvfg_caps.h (DirectML VFG on
// AMD / Intel / other GPUs) as static_asserts, so a wrong row stops the logic_test build; no runtime check, no GPU.
#include "engine/include/pushmpc/dmlvfg_caps.h"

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
// P832: NVIDIA by family: RTX 20 and GTX route here, RTX 30 / 40 / 50 and an unknown NVIDIA card do not; another vendor's card is no such NVIDIA
static_assert(NvidiaNoNativeVfg(kNvidia, pm::kRtx20) && NvidiaNoNativeVfg(kNvidia, pm::kGtx) && !NvidiaNoNativeVfg(kNvidia, pm::kFamUnknown) && !NvidiaNoNativeVfg(kNvidia, pm::kRtx50)
              && !NvidiaNoNativeVfg(kNvidia, pm::kRtx40) && !NvidiaNoNativeVfg(kNvidia, pm::kRtx30) && !NvidiaNoNativeVfg(kAmd, pm::kRtx20));
static_assert(Decide(kNvidia, false, kAll, false, true, false).route && Decide(kNvidia, false, kAll, false, true, false).hardware && Decide(kNvidia, false, kAll, false, true, false).available);
static_assert(!Decide(kNvidia, true, kAll, false, true, false).route);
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
