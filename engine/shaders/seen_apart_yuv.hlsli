// Colour vision assist in the Vulkan engine's last step: colour_vision.hlsli with its numbers made part of the shader as it is set up (engines/gpu/gpu_engine_shown.cpp), so a picture waits for
// none of them. Needs sdr_curve.hlsli before it
#include "light.hlsli"
#include "colour_vision.hlsli"
#define AT_HOW 3   // Numbers, row by row, four to a row
#define AT_GG 5
#define AT_GB 6
#define AT_BG 9
#define AT_BB 10
[[vk::constant_id(0)]] const float SEEN_RR = 1.0; [[vk::constant_id(1)]] const float SEEN_RG = 0.0; [[vk::constant_id(2)]] const float SEEN_RB = 0.0; [[vk::constant_id(AT_HOW)]] const float SEEN_HOW = 0.0;
[[vk::constant_id(4)]] const float SEEN_GR = 0.0; [[vk::constant_id(AT_GG)]] const float SEEN_GG = 1.0; [[vk::constant_id(AT_GB)]] const float SEEN_GB = 0.0;
[[vk::constant_id(8)]] const float SEEN_BR = 0.0; [[vk::constant_id(AT_BG)]] const float SEEN_BG = 0.0; [[vk::constant_id(AT_BB)]] const float SEEN_BB = 1.0;
#define SEEN_ROWS float4(SEEN_RR, SEEN_RG, SEEN_RB, SEEN_HOW), float4(SEEN_GR, SEEN_GG, SEEN_GB, 0.0), float4(SEEN_BR, SEEN_BG, SEEN_BB, 0.0)
