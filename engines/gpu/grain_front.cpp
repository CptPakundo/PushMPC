// SPDX-License-Identifier: GPL-3.0-or-later
#include "grain_front.h"
#include "../../platform/os/quiet_thread.h"
#include "gpu_grain.h"

namespace pmvs::gpu {

void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string& device, bool allowCpu)
{
    front.open(w, h, store, std::move(wish), [&](std::string& why) -> std::unique_ptr<pm::grain::Remover> {
        DeviceRequest ask; ask.device = device; ask.allowCpu = allowCpu; auto ctx = Context::Get(ask, why);
        if (ctx) GrainOn(ctx->Info(), int(w), int(h), front.wish(), why);
        return ctx && why.empty() ? OpenGrain(std::move(ctx), w, h, store, why) : nullptr;
    }, pm::QuietThread);
}
pm::GrainMs GrainBeside(const pm::grain::Wish& wish, int w, int h, const std::string& device, bool allowCpu)
{
    if (!wish.on) return {};
    DeviceRequest ask; ask.device = device; ask.allowCpu = allowCpu; std::string why; const auto ctx = Context::Get(ask, why);
    return ctx ? GrainOn(ctx->Info(), w, h, wish, why) : pm::GrainMs{};
}

}  // namespace pmvs::gpu
