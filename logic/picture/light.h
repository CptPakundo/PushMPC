// logic/picture/light.h: how a finished picture holds light, for whoever changes one: the numbers are the shaders' (engine/shaders/light.hlsli LIGHT_*). Pure
#pragma once
#include <cstdint>

namespace pm {

enum class Light : uint32_t { Sdr, Pq, Hlg, Linear };   // a power, PQ, HLG; Linear: scRGB (shown only)

}  // namespace pm
