// device_context.cpp: see device_context.h.
#include "engine/modules/common/device_context.h"
#include "engine/modules/common/part.h"
#include <format>

namespace pushmpc::part {
bool cardOf(const PmOpen& what, pm::GpuAdapter& card) {
    if (!what.device) return false;
    const uint64_t luid = pm::LuidNumber(what.device->GetAdapterLuid());
    for (const pm::GpuAdapter& g : pm::GpuAdapters())
        if (g.luid == luid) { card = g; return true; }
    return false;
}
bool adopt(veyra::gfx::D3D12DeviceContext& context, const PmOpen& what) {
    pm::GpuAdapter g;
    if (!what.queue || !cardOf(what, g)) return false;
    const LUID l = what.device->GetAdapterLuid();
    veyra::gfx::AdapterInfo a;   // its texts as the engine's own context writes them
    a.description = g.name;
    a.vendorId = g.vendor; a.deviceId = g.device; a.luid = g.luid;
    a.vendorIdHex = std::format("0x{:04X}", g.vendor);
    a.luidString = std::format("0x{:08X}:0x{:016X}", uint32_t(l.HighPart), uint64_t(l.LowPart));
    a.isNvidia = pm::NvidiaRuntimes(g.family);
    a.isSoftware = g.software;
    context.adopt(what.device, what.queue, a);
    return true;
}
}  // namespace pushmpc::part

namespace veyra::gfx {
D3D12DeviceContext::~D3D12DeviceContext() = default;   // it holds references only: no ring, no fence of its own
bool D3D12DeviceContext::videoMemoryInfo(uint64_t& budget, uint64_t& usage) const {
    const PmHost& h = pushmpc::part::host();
    return h.videoMemory && h.videoMemory(h.user, device_.Get(), &budget, &usage) == PM_DONE;
}
}  // namespace veyra::gfx
