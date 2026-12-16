// core_types.h: what every unit of the GPU core starts from: the C ABI (this module exports it), the Windows and D3D types, the
// clock, and the records two or more parts of the core hand each other. A part's own state stands beside it (core_device.h,
// core_state.h, stages/<stage>_state.h); struct PushCore (PushCoreGpu.cpp) inherits those structs, so it has no hidden state.
#pragma once
#ifndef PUSHCORE_BUILD
#define PUSHCORE_BUILD 1
#endif
#include "pushmpc/pushcore_abi.h"
#include "engine/src/PushCoreHdrCurve.h"   // the curve a batch carries
#include "logic/picture/HoldPlan.h"           // hold plans for generated frames (motion classes, transients); HeldFrames.h's repair groups
#include "engine/src/PushCoreIntel.h"      // Intel VSR (before the graph) and Intel VPL frame interpolation (after it)
#include "engine/src/stages/held_queue.h"   // the held queue: its source frames (Pending), the pairs to the graph, its start-over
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
#include <filesystem>
#include <memory>
#include <vector>

namespace pushmpc::core {

extern PushCoreTestOptions gTestOptions;   // TEST ONLY: what a test run handed in (pushcore_testOptions); no host does. Defined in PushCoreGpu.cpp

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
inline double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
std::filesystem::path moduleDirectory();                   // pushcore.dll's folder (PushCoreGpu.cpp)
// every export's first step: where runtimes and data lie (the folder the caller names, else the core's own) and where the shaders lie (the folder a
// caller names, else those beside the core, as an install has them, else the root's). Returns the root
std::filesystem::path useFolders(const wchar_t* rootDir, const wchar_t* shaderDir = nullptr);
bool findAdapter(uint64_t luid, DXGI_ADAPTER_DESC1& out);   // the adapter by LUID (0 = DXGI's first high-performance hardware adapter)

// a source frame as the graph's RGB, kept for the source repair
struct RgbSlot { ComPtr<ID3D12Resource> res; ComPtr<ID3D11Texture2D> tex; uint64_t readyValue11 = 0; };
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
