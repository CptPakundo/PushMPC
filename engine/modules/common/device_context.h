// device_context.h: Veyra's D3D12DeviceContext inside a part. A backend that takes one gets a small one of the part's own, on the host's
// device and queue (device_context.cpp defines the two members such a backend needs). A part that uses it lists device_context.cpp.
#pragma once
#include "platform/gpu/adapter.h"
#include "pushmpc/method_abi.h"
#include "veyra/gfx/D3D12DeviceContext.h"

namespace pushmpc::part {
// the card behind the host's device, by the one adapter read; false: no device, or Windows lists no adapter for it. probe asks it too: when an
// open fails although probe says the method runs, the host takes the part's files for broken (method_host.h Open)
bool cardOf(const PmOpen& what, pm::GpuAdapter& card);
// false: no device or queue, or Windows lists no adapter for it. The adapter's video memory size and its driver's version stay empty
bool adopt(veyra::gfx::D3D12DeviceContext& context, const PmOpen& what);
}  // namespace pushmpc::part
