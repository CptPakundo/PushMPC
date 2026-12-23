// SPDX-License-Identifier: GPL-3.0-or-later
// engines/gpu/grain_front.h: the front stage (engines/grain/stage.h) opened for an engine that has no Vulkan of its own: on the process's own Vulkan device, beside
// whatever the engine runs on. No device, one that cannot, or a build without Vulkan: off, with the reason (StreamFront::line).
#pragma once
#include <string>
#include <utility>
#include "../grain/stage.h"

namespace pmvs::gpu {

// device, allowCpu: vk_context.h DeviceRequest's
void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string& device, bool allowCpu = false);
template <class P> void OpenGrainStage(pm::grain::Stage<P>& stage, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string& device, bool allowCpu = false)
{
    stage.size(w, h, store); OpenGrainFront(stage.front, w, h, store, std::move(wish), device, allowCpu);
}

#ifndef PMVS_GPU
inline void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string&, bool)
{
    front.open(w, h, store, std::move(wish), [](std::string& why) { why = "this build has no Vulkan engine"; return nullptr; });
}
#endif

}  // namespace pmvs::gpu
