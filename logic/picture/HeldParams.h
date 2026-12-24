// HeldParams.h: the held-frame module's numbers (HeldFrames.h), each with its source, in one place. The tuned values are data:
// one HeldParams record, kHeld (the window step's kParams form); the rest are named facts of the picture or the maths.
#pragma once
#include <cstdint>

namespace pushmpc::held {

struct HeldParams {
    float noiseRate, noiseGain, noiseMinCodes, noiseMaxCodes;   // NoiseFloor: EMA rate of the clip's p99; threshold = gain x p99 + 2, clamped
    float slideCells;          // camera shift (|dx| + |dy|, cells) from which the camera counts as moved
    float cadenceMin;          // median drawing interval (frames) from which a part's own cadence caps its span
    uint32_t cadenceSamples;   // about this many member cells sampled for a key's median cadence
    float cadenceMatch;        // two keys' median cadences closer than this (frames) are one drawing
    float followCells;         // a part within this residual (cells) of the camera moves with it
    float exactStepRatio;      // an exact repeat: both steps around it at least this many times the change threshold
    uint32_t evidenceMinFrames;   // frames seen before the animation evidence may open (2 s at 24 fps)
    uint32_t evidenceWindow;      // source frames of the evidence window (10 s at 24 fps)
    int lockPeriods;              // a cadence locks after at least this many periods
    double shedBack;              // HoldShed: shed over the budget's share of a source frame at 2x, back under this part of that share
};

inline constexpr HeldParams kHeld = {
    0.05f, 2.5f, 5.0f, 12.0f,   // measured (NoiseFloor note): clean digital anime p99 ~1 code -> 5 codes, grainy BD p99 3-4 -> 10-12
    0.25f,                      // a quarter cell: below it the sub-cell parabola fit is not a shift (CompareRegions)
    1.5f, 400, 0.75f,           // cadence: rounds to 2 frames at least; 400 samples; three quarters of a frame apart = one drawing
    1.5f,                       // camera follow: one and a half cells
    3.f,                        // exact repeat: steps three times the threshold (round 17)
    48, 240,                    // 48 frames (2 s) open the evidence; 240 frames (10 s) of window
    5,                          // MEASURED (notes): four periods let random held frames at 8-10 % lock 9-11 times in 40000, five never
    0.75 / 0.85,                // decision 8 (hold budget): at the shipped share, 85 %, back under 75 % (hysteresis); no cost measurement yet
};

inline constexpr double kNoError = 1e30;           // start of a minimum search: above any mean error in codes
inline constexpr float kCos45 = 0.70710678f;       // cos 45 deg: a grid direction within one 8-neighbour step of u
inline constexpr float kCosSlack = 1e-4f;          // float rounding of the diagonal's length
inline constexpr int kMinGridW = 32, kMinGridH = 18;   // the smallest cell grid the camera search runs on (16:9)
inline constexpr int kSampleStep = 3;              // every third cell (camera error, gain median, cadence sample)
inline constexpr int kZoomParts = 3;               // the zoom compares the outer thirds of the picture

}
