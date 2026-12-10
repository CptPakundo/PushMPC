// core_types.h: what every unit of the GPU core starts from: the C ABI (this module exports it), the Windows and D3D types, the
// clock, and the records two or more parts of the core hand each other. A part's own state stands beside it (core_device.h,
// core_state.h, stages/<stage>_state.h); struct PushCore (PushCoreGpu.cpp) inherits those structs, so it has no hidden state.
#pragma once
#ifndef PUSHCORE_BUILD
#define PUSHCORE_BUILD 1
#endif
#include "pushmpc/pushcore_abi.h"
#include "pushmpc/src/PushCoreHdrCurve.h"   // the curve a batch carries
#include "pushmpc/src/PushCoreHeld.h"       // held-frame re-timing (HeldFrames.h): animation on twos / threes
#include "pushmpc/src/HoldPlan.h"           // hold plans for generated frames (motion classes, transients)
#include "pushmpc/src/PushCoreIntel.h"      // Intel VSR (before the graph) and Intel VPL frame interpolation (after it)
#include "veyra/pipeline/EnhanceGraph.h"
#include "veyra/pipeline/FrameBatch.h"
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace pushmpc::core {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
inline double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// a source frame that waits for its turn
struct Pending {
    uint32_t slot = 0; uint64_t seq = 0; int64_t pts = 0; uint32_t flags = 0; uint64_t copyValue = 0;
    bool compared = false, haveTiming = false;
    bool compared2 = false;            // also tested against the frame two before (held2: the live inserted-frame test)
    uint64_t test11 = 0;               // round 7: fence11 after this frame's compares (testRead's CPU wait; 0: none)
    pushmpc::held::TransientRead tread;   // the route not armed: the first compare's result, kept while the second is not in (HeldFrames.h)
    PushCoreSubmitTiming timing{};
};
// a pair given to the graph
struct ReadyGraph { uint64_t seq; uint32_t multiplier, gap, k; };   // CAD-4a: k = the running multiplier multiplier was asked at
// a source frame as the graph's RGB, kept for the source repair
struct RgbSlot { ComPtr<ID3D12Resource> res; ComPtr<ID3D11Texture2D> tex; uint64_t seq = UINT64_MAX; uint64_t readyValue11 = 0; };
// what the planner decided for a frame
struct PlanResult { std::vector<pushmpc::held::RepairGroup> groups; bool wholly = false, repeat = false; float cellPx = 1.f; pushmpc::held::HoldPlan hold[2]; };
// a hold compose decided when the pair went to the graph (composeHolds); deferred: issued when the batch is polled and
// the GPU has it (HoldDefer.h), from these
struct HoldJob {
    bool pending = false;                     // deferred, not composed yet: the batch's outputs wait for it
    std::array<pushmpc::held::HoldPlan, 2> hp;
    uint32_t side[2]{}, flags[2]{}; bool drawn = false, shed = false;   // PickCompose's inputs
    ID3D12Resource* realNow = nullptr;        // the batch's own real frame (B)
    int snap = -1;                            // the snapshot slot holding the previous real frame (A)
    uint64_t done11 = 0;                      // fence11 value after the deferred compose (the outputs' ready value)
};
// the outputs of one pair
struct Batch {
    veyra::pipeline::EnhanceGraph::FrameOutputs out;
    uint64_t sourceIndex = 0;
    int64_t realPts = 0;
    uint64_t readyValue = 0;          // fence12 value covering every list of this batch
    uint32_t next = 0;
    // Intel VPL (after the graph): the frames between the previous real frame and this one, handed out before it
    bool vplReset = false, vplStarted = false, vplDone = false;
    std::vector<pushmpc::VplEgress::Gen> vplGen;
    uint64_t vplReady = 0; int64_t prevPts = 0; uint32_t vplNext = 0; int32_t fgLevel = 0;
    pushmpc::hdrcurve::Constants curve;   // HDRC-2: the curve in force at this frame's submit (graph + VPL outputs read it)
    HoldJob hold;
    double toGraphMs = -1;                // P343 (diagnostic): the frame's submit to pushcore -> its hand-off to the graph
    Clock::time_point handoff{};          // P343: when it was given to the graph (wall clock)
    bool handoutSampled = false;          // P361: its first generated output went into the deadline lead's history
};
// what a frame the host holds keeps alive
struct Lease { std::shared_ptr<veyra::pipeline::FrameLease> graphLease; uint32_t kind = 0, parity = 0; int outSlot = -1, curveSlot = -1; int xefgSlot = -1, vplSlot = -1; };

}  // namespace pushmpc::core
