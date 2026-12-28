// logic/hdr/mastering.h - the mastering display an HDR10 picture is declared with (SMPTE ST 2086): CIE 1931 x, y of its primaries and white. Data.
#pragma once
#include <algorithm>
#include <cmath>

namespace pm::hdr {

struct Xy { double x, y; };
struct Primaries { Xy r, g, b; };
inline constexpr Primaries kMasterP3 = { { 0.680, 0.320 }, { 0.265, 0.690 }, { 0.150, 0.060 } };
inline constexpr Primaries kMasterBt2020 = { { 0.708, 0.292 }, { 0.170, 0.797 }, { 0.131, 0.046 } };
inline constexpr Xy kD65 = { 0.3127, 0.3290 };
inline constexpr double kMinNonZero = 0.0001;   // cd/m2: the least light, stated instead of 0 ("unknown")

// the light an ordinary video shown as HDR10 is declared with, whole cd/m2: mastered at the curve's peak, which is its brightest pixel too; the limiter's
// average, 0 = none runs ("unknown")
struct HdrLight { unsigned peak, average; };
inline HdrLight DeclaredLight(double peak, double average) { return { unsigned(std::lround(peak)), unsigned(std::lround(std::min(average, peak))) }; }

}  // namespace pm::hdr
