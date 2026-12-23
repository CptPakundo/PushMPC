// SPDX-License-Identifier: GPL-3.0-or-later
#include "grain_front.h"
#include "../../platform/os/quiet_thread.h"
#include "gpu_grain.h"

namespace pmvs::gpu {

// the card for it; null: none answers, or none is to be asked (without a reason), so it is the processor's
static std::shared_ptr<Context> CardFor(const std::string& device, bool allowCpu, std::string& none)
{
    if (device == kProcessor) return nullptr;
    DeviceRequest ask; ask.device = device; ask.allowCpu = allowCpu; return Context::Get(ask, none);
}
void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string& device, bool allowCpu)
{
    front.open(w, h, store, std::move(wish), [&](std::string& why) -> std::unique_ptr<pm::grain::Remover> {
        std::string none; auto ctx = CardFor(device, allowCpu, none);
        if (!ctx) { auto own = portable::OpenGrain(w, h, store, front.wish(), why); if (!own && !none.empty()) why += " (on the processor: " + none + ")"; return own; }
        GrainOn(ctx->Info(), int(w), int(h), front.wish(), why);
        return why.empty() ? OpenGrain(std::move(ctx), w, h, store, why) : nullptr;
    }, pm::QuietThread);
}
pm::GrainMs GrainBeside(const pm::grain::Wish& wish, int w, int h, const std::string& device, bool allowCpu)
{
    if (!wish.on) return {};
    std::string why; const auto ctx = CardFor(device, allowCpu, why);
    return ctx ? GrainOn(ctx->Info(), w, h, wish, why) : portable::GrainOn(w, h, wish, why);
}

}  // namespace pmvs::gpu
