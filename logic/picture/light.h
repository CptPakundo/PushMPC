// logic/picture/light.h: how a finished picture holds light, for whoever changes one, and a value as light and back: the numbers and the rule are the shaders' (engine/shaders/light.hlsli
// LIGHT_*, ToLight, ToShown). Pure
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include "../hdr/sdr_curve.h"   // the decode power, the reference white
#include "../hdr/tier.h"        // PQ

namespace pm {

enum class Light : uint32_t { Sdr, Pq, Hlg, Linear };   // a power, PQ, HLG; Linear: scRGB (shown only)

// what 1.0 is, cd/m2, and one channel's value in cd/m2. HLG by the power, as the shaders have it: what its user does to it leaves greys alone
constexpr double WholeOf(Light how) { constexpr double kScRgbOne = 80; return how == Light::Linear ? kScRgbOne : how == Light::Pq ? hdr::kPqMost : double(hdr::SdrCurve::kWhite); }
inline double ToLight(double v, Light how) { return how == Light::Linear ? v * WholeOf(how) : how == Light::Pq ? hdr::PqToNits(std::clamp(v, 0.0, 1.0) * 4095) : std::pow(std::max(v, 0.0), double(hdr::SdrCurve::kPower)) * WholeOf(how); }
inline double ToShown(double l, Light how) { return how == Light::Linear ? l / WholeOf(how) : how == Light::Pq ? hdr::PqOfNits(l) : std::pow(std::max(l, 0.0) / WholeOf(how), 1 / double(hdr::SdrCurve::kPower)); }

}  // namespace pm
