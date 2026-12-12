// grain_knobs.h: the grain stage's TEST ONLY switches (environment, read once per process): the product never sets one
#pragma once
#include "pushmpc/grain_meter_capture.h"
#include "pushmpc/grain_meter.h"
#include "pushmpc/PushCoreGrain.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace pushmpc::core {

inline bool envIs(const char* name, const char* word) { const char* e = std::getenv(name); return e && std::strcmp(e, word) == 0; }
// TEST ONLY (P151, the P147 repro step 2; no host sets it and it is no user setting): PUSHMPC_TEST_ARMED_READ_DEFER set
// (not "0") stops submit's own tail pump from reading held-frame test results, so the reads (and a route disarm) land
// in canSubmit's or poll's pump. Read once per process. Unset: no effect.
// TEST ONLY override (P384): PUSHMPC_TEST_GRAIN_METER=1 runs the grain meter with the setting off and logs every triplet. Read once per process.
inline bool grainMeterKnob() {
    static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GRAIN_METER"));
    return on;
}
// TEST ONLY (P712g, R7a): PUSHMPC_TEST_GRAIN_METER_C=1 = meter (c)'s block table on the GPU (FULL merge arm). Off: nothing created or run.
inline bool grainMeterCTest() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_METER_C", "1"); return on; }
// TEST ONLY (P515): PUSHMPC_TEST_GPU_METER_ALIGN=1: the meter's align on the GPU (double kernels; step 3b). Read once per process; off: nothing created.
inline bool gpuMeterAlignTest() {
    static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN"));
    return on;
}
// TEST ONLY (P520, step 3c): PUSHMPC_TEST_GPU_METER_FLOWS=1 (with PUSHMPC_TEST_GPU_METER_ALIGN=1): the meter worker takes the align flows of all
// 16 tiles from the GPU chain (GPU seed + null-seed chain, read back on the submit thread) instead of its CPU phasecorr + align. Off: unchanged.
inline bool gpuMeterFlowsFeed() {
    static const bool on = gpuMeterAlignTest() && pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS"));
    return on;
}
// TEST ONLY (P790g): PUSHMPC_TEST_GRAIN_METER_C_TILES=1 (with PUSHMPC_TEST_GRAIN_METER_C=1 and the GPU meter feed, ALIGN=1 + FLOWS=1): meter (c)
// on meter (a)'s tiles, seeds and feed flows, each 512 tile warped on its own (clamp at the tile edge) in a 2048x2048 atlas; the frame-wide (c)
// on the remover's flows is not dispatched. Off: unchanged.
inline bool mcTiles() {
    static const bool on = grainMeterCTest() && gpuMeterFlowsFeed() && pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GRAIN_METER_C_TILES"));
    return on;
}
// TEST ONLY override (P410, P452): PUSHMPC_TEST_GRAIN_MERGE=1 the R7a path (wsin), 2 the chain (seed -> GPU align -> GPU warp -> merge); else 0 = the
// setting decides (grain.h grainMergeMode). Read once per process.
inline int grainMergeKnob() {
    static const int m = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE"); return pushmpc::grainmerge::KnobOn(e) ? 1 : (e && std::strcmp(e, "2") == 0 ? 2 : 0); }();
    return m;
}
// P619g (R3a): the PRODUCT path = =2 WITHOUT the TILE=1 test knob: the aligned FULL chain with the EXACT median (was: =2 alone ran as =1).
// The test arms keep their old spelling and meaning, reachable only with TILE=1: crop arm (TILE=1), FULL stand-in (+ FULL=1), FULL exact (+ MEDIAN=exact).
inline bool grainMergeTileKnob() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_MERGE_TILE", "1"); return on; }
// P560 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_FULL=1 (with =2 and TILE=1): the =2 chain on the FULL frame (seed from the tile, median = strided stand-in)
inline bool grainMergeFullKnob() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_MERGE_FULL", "1"); return on; }
// P588g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_MEDIAN=exact (with FULL=1): the exact median of the whole previous-level field instead of the strided stand-in
inline bool grainMergeMedKnob() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_MERGE_MEDIAN", "exact"); return on; }
// P620g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_CUT=raw = the cut statistic on the RAW neighbours everywhere (HEAD 676ad7a, reproducible); unset = the FULL
// chain's statistic on the WARPED neighbours (after the warp; epoch, host read-back and the GmV2 gate all use it). =g is reserved (F2, not built yet).
inline bool grainMergeCutRaw() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_MERGE_CUT", "raw"); return on; }
// P632g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_CUT=g (F2): on ring-stage centres that do not defer to the FULL chain, GmCut reads each neighbour at
// pixel + that neighbour's GPU phasecorr seed of this centre (computed on the ring stage, no read-back). Unset = as before.
inline bool grainMergeCutG() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_MERGE_CUT", "g"); return on; }
// P637g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_NOHOLD=<k> = the first k non-warm-up submits run without the hold (the merge runs with the shown frame unused,
// as under frame generation); later submits hold as usual. Unset = 0 = unchanged. A harness driver for the no-hold path on clips where FG does not open.
inline int grainMergeNoHold() {
    static const int k = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_NOHOLD"); return e ? std::max(0, std::atoi(e)) : 0; }();
    return k;
}
// P594g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_MEDSYN=1 (with FULL=1): before each FULL median dispatch of the first 40 chain runs, Fm is overwritten
// with a synthetic field of distinct shuffled values (the median known-answer arm; the output after it is garbage by design)
inline bool grainMergeMedSyn() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_MERGE_MEDSYN", "1"); return on; }

}  // namespace pushmpc::core
