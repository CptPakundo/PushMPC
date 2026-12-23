// SPDX-License-Identifier: GPL-3.0-or-later
#include "grain_front.h"
#include "../../platform/os/quiet_thread.h"
#include "gpu_grain.h"

namespace pmvs::gpu {

void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string& device, bool allowCpu)
{
    front.open(w, h, store, std::move(wish), [&](std::string& why) -> std::unique_ptr<pm::grain::Remover> {
        DeviceRequest ask; ask.device = device; ask.allowCpu = allowCpu; auto ctx = Context::Get(ask, why);
        return ctx ? OpenGrain(std::move(ctx), w, h, store, why) : nullptr;
    }, pm::QuietThread);
}

}  // namespace pmvs::gpu
