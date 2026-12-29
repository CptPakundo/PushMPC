// SPDX-License-Identifier: GPL-3.0-or-later
// The two shaders of the Vulkan engine's HDR step (gpu_engine_curve.cpp): their constants as engine/shaders/sdr_curve_yuv.hlsl and sdr_sums_yuv.hlsl have them, and their code
#pragma once
#include <cstdint>
#include "../../logic/hdr/sdr_curve.h"
#include "gpu_grain.h"   // HlslShader

namespace pmvs::gpu {

struct CurveNumbers { float rgb[4], codes[4]; pm::hdr::SdrCurve::Numbers curve; };   // FilmRgb's; SdrCurve's
struct CurveConsts { uint32_t w, h, bytes, flags, from[4], to[4]; CurveNumbers n; };   // cbuffer SY
struct SumsConsts { uint32_t w, h; float whole; uint32_t wide; CurveNumbers n; };                // cbuffer SS
HlslShader SdrCurveYuv();
HlslShader SdrSumsYuv();

}  // namespace pmvs::gpu
