// tests/support/hlsl_text.h: what a shader's text of ours needs of HLSL, for C++: the contract runs the very lines that a card gets (engine/shaders/seen_sure.hlsli). Include the text in namespace pm::hlsl,
// between PM_EXACT_FLOAT_BEGIN and _END, with `precise` defined as nothing
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "../../base/exact_float.h"
#include "../../logic/hdr/tier.h"   // PQ's numbers

namespace pm::hlsl {

using uint = uint32_t;
struct float2 { float x, y; float2(double a, double b) : x(float(a)), y(float(b)) {} };
struct float3 { float x, y, z; float3(double a, double b, double c) : x(float(a)), y(float(b)), z(float(c)) {} };
struct float4 { float x, y, z, w; };
constexpr float PQ_M1 = float(hdr::kPqM1), PQ_M2 = float(hdr::kPqM2), PQ_C1 = float(hdr::kPqC1), PQ_C2 = float(hdr::kPqC2), PQ_C3 = float(hdr::kPqC3);
inline float abs(float a) { return std::fabs(a); }
inline float max(float a, float b) { return std::max(a, b); }
inline float floor(float a) { return std::floor(a); }
inline float log(float a) { return std::log(a); }
inline float asfloat(uint u) { float f; std::memcpy(&f, &u, sizeof f); return f; }
inline float3 saturate(float3 a) { const auto cut = [](float v) { return std::clamp(v, 0.f, 1.f); }; return { cut(a.x), cut(a.y), cut(a.z) }; }
inline float3 PqOetf(float3 a) { const auto of = [](float y) { const float p = std::pow(std::max(y, 0.f), PQ_M1); return std::pow((PQ_C1 + PQ_C2 * p) / (1.f + PQ_C3 * p), PQ_M2); }; return { of(a.x), of(a.y), of(a.z) }; }

}  // namespace pm::hlsl
