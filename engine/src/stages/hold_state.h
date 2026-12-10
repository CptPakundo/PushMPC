// hold_state.h: the state of the hold compose (HoldPlan.h, PushCoreHold.h, HoldDefer.h)
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/src/PushCoreHold.h"   // ... and their compose pass
#include "pushmpc/src/HoldDefer.h"   // round 6b: the hold compose without a GPU wait on the host's D3D11 context
#include <atomic>
#include <map>
#include <utility>

namespace pushmpc::core {

// hold plans for generated frames and their compose pass
struct HoldState {
    // ---- anime round 5: the hold compose (HoldPlan.h, PushCoreHold.h) ----
    // Per side (two only with the verdict split PUSHMPC_SPLIT): the animation mode and hold flags. holdOn: plans are made
    // (planner thread: block match, objects, transients, plans; submit thread: compose after the graph, before egress).
    pushmpc::HoldCompose holdPass;
    bool holdOn = false, holdSplit = false;
    pushmpc::held::AnimMode holdMode[2]{};
    uint32_t holdFlg[2]{};
    uint64_t holdSwapAt = UINT64_MAX;                            // PUSHMPC_AB_SWAP=<source frame>: the sides swap there
    std::atomic<float> holdCellPx{4.f}, holdCoverW{1.f}, holdCoverH{1.f};
    std::map<uint64_t, float> meanOf;                           // planner thread: grid means
    std::map<uint64_t, std::vector<pushmpc::held::ObjectClass>> objOf;
    std::map<uint64_t, pushmpc::held::TransientMarks> marksOf;
    std::map<uint64_t, std::array<pushmpc::held::HoldPlan, 2>> holdOf;
    std::vector<int16_t> slidX, slidY;
    pushmpc::held::ShowClassifier showClass;
    std::atomic<uint32_t> animClassNow{0};
    std::atomic<bool> holdAnimNow{false};
    std::atomic<double> holdMatchMs{0.0};                       // planner CPU per pair for the block match (running mean)
    std::map<uint64_t, std::pair<float, float>> camFixOf;      // planner thread: MatchBlocks' camera correction per pair (compose warp)
    pushmpc::held::FilmTimeDetector filmTime;                  // P9 (off unless PUSHCORE_HOLD_FILM_TIME): 24p-grid drawings in 29.97
    std::map<uint64_t, float> filmSwitchOf;                    // per pair: the drawn layer's film-time switch t (-1: none)
    std::map<uint64_t, int64_t> ptsOf;                         // planner thread: the frames' submitted pts (100 ns)
    std::atomic<uint64_t> holdScrollPairs{0};                   // pairs with a scrolling layer (credits; ScrollPair), planner thread
    // Budget (research §9), round 16 (the user's decision 8): the multiplier drops first, line-art protection and the sign
    // hold stay: they are shed only at 2x, the lowest multiplier (HeldFrames.h HoldShed). holdShedPairs counts the pairs
    // without them.
    static constexpr double kHoldReserveMs = 1.5;                // line-art compose at 8x 4K (1-2 ms) + sign FIND (0.3-0.6 ms), priors
    std::atomic<bool> holdShed{false};
    uint64_t holdShedPairs = 0;
    uint64_t holdCutPairs = 0, holdNoPlanPairs = 0;   // round 17: pairs with over half the cells changed / with no plan (nothing composed)
    uint64_t holdGuardHeld = 0, holdGuardUnknown = 0;   // compose pairs the cut guard held / whose answer was not known (whole holds only)
    bool holdOverLogged = false;
    std::map<uint64_t, std::array<pushmpc::held::HoldPlan, 2>> holdReady;   // submit thread: plans taken with their frame
    ID3D12Resource* holdPrevReal = nullptr;
    uint64_t holdPairs = 0, holdFrames = 0, holdFlashes = 0, holdLineFrames = 0, holdFail = 0, holdGated = 0;
    uint64_t holdUnexplPairs = 0;   // P55: pairs with an unexplained object (pop-in, smear) held (the close log)
    uint64_t holdAfterLayIn = 0;   // P51: plans whose camera was scaled after a whole-frame lay-in (CameraAfterLayIn)
};

// round 6b: snapshots for a hold compose that does not wait
struct HoldSnapshots {
    // the deferred hold compose (round 6b, HoldDefer.h): the previous-real snapshots and their D3D12 copy lists
    pushmpc::held::SnapshotRing holdSnapRing{4};
    struct HoldSnap { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D12Resource> res; UINT w = 0, h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN; };
    std::array<HoldSnap, 4> holdSnaps;
    ComPtr<ID3D12CommandAllocator> holdCopyAlloc[4]; ComPtr<ID3D12GraphicsCommandList> holdCopyList;
    uint64_t holdCopyAllocValue[4]{}; uint32_t holdCopyNext = 0;
    uint64_t holdJobSeq = 0, holdDeferred = 0, holdDeferFallback = 0;
    uint64_t composeAfter11 = 0;      // copy egress: the D3D12 copies of composed outputs wait for this fence11 value
    int holdDeferCached = -1;
};

}  // namespace pushmpc::core
