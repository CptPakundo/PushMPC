// assumed_gpu.h: what mpv's engine assumes of its adapter when pushcore_capabilities cannot answer (d3d11_backend.cpp): what
// the adapter's family (platform/gpu/adapter.h, the one adapter read) runs with the files Setup installs. Pure, so engine_test
// checks it without an adapter of that make.
#pragma once
#include <cstdint>
#include "../../../logic/auto/caps.h"

namespace pme {

struct AssumedGpu { uint32_t family; uint32_t caps; };

// frame generation stays on (an open that then fails is retried once without frame generation, see d3d11_backend's Init);
// no adapter at all: the adapter read's other GPU
inline AssumedGpu AssumeGpu(uint32_t fam)
{
    uint32_t c = (1u << pm::kCapPushFlow) | (1u << pm::kCapFsrFg) | (1u << pm::kCapFsrSr) | (1u << pm::kCapNis);
    if (pm::NativeVfg(fam)) c |= (1u << pm::kCapVfg) | (1u << pm::kCapDlssg);
    if (pm::Rtx(fam)) c |= (1u << pm::kCapRtxVsr) | (1u << pm::kCapVsrFamilies) | (1u << pm::kCapRtxHdr);
    return {fam, c};
}

} // namespace pme
