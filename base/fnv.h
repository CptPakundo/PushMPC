#pragma once
// FNV-1a, 32 bit: a short hash of some bytes ("abc" -> 1a47e90b). More bytes of the same text: the hash so far as `h`
#include <cstddef>
#include <cstdint>

namespace pm {

inline constexpr uint32_t kFnvBasis = 2166136261u, kFnvPrime = 16777619u;   // the algorithm's own
inline uint32_t Fnv1a32(const void* p, size_t n, uint32_t h = kFnvBasis)
{
    for (size_t i = 0; i < n; ++i) { h ^= static_cast<const unsigned char*>(p)[i]; h *= kFnvPrime; }
    return h;
}

}  // namespace pm
