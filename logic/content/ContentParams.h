// ContentParams.h: the content detection numbers (content_detect.h), each with its source, in one place. The tuned values are
// data: one ContentParams record, kContent (the window step's kParams form); the rest are named facts of the specs or the maths.
#pragma once

namespace pushmpc::content {

struct ContentParams {
    double cueWeight, imageWeight;   // log-odds blend of the hand-built cues and the image model while it runs
    float bigStep;                   // a BIG step: over this many times the noise threshold
    unsigned dupMinCells, dupCellsPer; double dupMeanCodes;   // a repeat: over-8 cells at most max(dupMinCells, n / dupCellsPer), mean under
    float noiseRate;                 // EMA rate of the repeat frames' p99 noise
    float cutL1;                     // a cut: luma histogram L1 change at least this (with most cells changed)
    unsigned minFrames;                   // frames after the window's reference before features are taken
    unsigned minBigCells, minActiveCells; // cells needed for the big-step and the hold features
    double step2Lo, step2Hi;         // a big step every 1.5 to 4.5 frames: drawn on twos / threes
    double twosLo, twosHi;           // a held share between these: drawn on twos
    double maxStepSec;               // a frame step above this (s) is a gap, not a frame interval
    float flat2Grad, midGrad, edgeGrad;   // gradient magnitude bands (codes per pixel)
    float outlineCodes;              // a dark outline: this many codes under both neighbours
    unsigned minSharp; float stepSharp;   // step-vs-blur: samples needed; gradient / range above this is a step edge
    float orientGrad; unsigned minOrient; // orientation entropy: gradients over this, samples needed
    float lowSat;                    // a low-saturation pixel
    int combMoveCodes; unsigned combMinMoving;   // comb / field order: a moving pixel changes over this many codes; pixels needed
    int parityDominance;             // field order: the other order at most 1 / this of the dominant one
    double intervalOff;              // frame interval: a segment this far off the base is re-measured
};

inline constexpr ContentParams kContent = {
    0.15, 0.85,          // offline: drawn recall 98.1 %, live / game called drawn 0.9 % of their run time (Classify note)
    3.f,                 // "BIG steps (> 3x the noise threshold)" (WindowFeatures note)
    3, 20000, 3.0,       // a repeat: about 1 in 20000 cells over 8 codes, mean under 3 codes (no measurement on record)
    0.05f,               // the noise floor's smoothing (as the held-frame module's NoiseFloor)
    0.30f,               // cut (no measurement on record)
    6, 30, 50,           // window minimums (no measurement on record)
    1.5, 4.5, 0.3, 0.8,  // drawn on twos / threes (no measurement on record)
    0.25,                // 4 fps: slower steps are gaps (IntervalMeter note: VFR and 24p bodies measured on the library)
    2.5f, 12.f, 20.f, 20.f,   // appearance cues: the classic cel-vs-photo cues the trees were trained on (offline extractor)
    50, 0.8f, 3.f, 50, 0.08f,  // appearance cues (offline extractor)
    6, 2000, 3,          // comb / field order (CombMeter note)
    0.08,                // "2 windows of 16 steps more than 8 % off" (IntervalMeter note, measured on the library)
};

inline constexpr int kTransferPq = 16, kTransferHlg = 18;   // ITU-T H.273 TransferCharacteristics: SMPTE ST 2084 (PQ), ARIB STD-B67 (HLG)
inline constexpr float kBt601Kr = 1.402f, kBt601Kgb = 0.344f, kBt601Kgr = 0.714f, kBt601Kb = 1.772f;   // ITU-R BT.601 YCbCr -> RGB
inline constexpr float kBt601Yr = 0.299f, kBt601Yg = 0.587f, kBt601Yb = 0.114f;   // ITU-R BT.601 luma weights
inline constexpr int kClipSide = 224;          // CLIP ViT-B/32 image encoder input side (content-model-pin.json's model)
inline constexpr int kRgb = 3;                 // colour channels
inline constexpr double kPi = 3.14159265358979;   // pi, the digits the offline extractor used
inline constexpr double kNoTime = 1e18;        // "no time yet": far below any stream time (seconds)
inline constexpr double kTimeSet = 1e17;       // a time above -kTimeSet was set
inline constexpr double kFar = 1e30;           // start of a maximum search: below any logit
inline constexpr float kFarF = 1e30f;          // the same for a correlation peak (float)
inline constexpr double kProbClamp = 1e-4;     // probabilities clamped to [kProbClamp, 1 - kProbClamp] before a logit
inline constexpr int kTreeDepth = 3;           // the boosted trees' depth (kModelFeat: (1 << depth) - 1 nodes)
inline constexpr int kFftSmooth[3] = { 2, 3, 5 };   // Bluestein: a padded length made of these primes only

}
