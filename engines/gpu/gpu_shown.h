// SPDX-License-Identifier: GPL-3.0-or-later
// The shaders of the Vulkan engine's last step (gpu_engine_shown.cpp): their constants as engine/shaders/film_yuv.hlsli and sdr_sums_yuv.hlsl have them, and their code
#pragma once
#include <cstdint>
#include "../../logic/hdr/sdr_curve.h"
#include "gpu_grain.h"   // HlslShader

namespace pmvs::gpu {

struct CurveNumbers { float rgb[4], codes[4]; pm::hdr::SdrCurve::Numbers curve; };   // FilmRgb's; SdrCurve's
struct CurveConsts { uint32_t w, h, bytes, flags, from[4], to[4]; CurveNumbers n; };   // cbuffer SY
struct SumsConsts { uint32_t w, h; float whole; uint32_t wide; CurveNumbers n; };                // cbuffer SS
struct Config;
HlslShader LastOf(const Config& c);   // HDR, Colour vision assist, or both; none: no code
HlslShader SdrSumsYuv();

}  // namespace pmvs::gpu
