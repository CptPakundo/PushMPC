// SPDX-License-Identifier: GPL-3.0-or-later
// engines/gpu/grain_front.h: the front stage (engines/grain/stage.h) opened for an engine that has no removal of its own: on the process's own Vulkan device, beside whatever the
// engine runs on. No device answers, the build has no Vulkan, or the engine is the processor's own (kProcessor): on the processor, for a picture it can do in time (portable_grain.h).
// A device that answers and cannot, or is too slow: off, with the reason (StreamFront::line). A driver that is the processor itself is none, unless allowCpu asks for it (tests)
#pragma once
#include <string>
#include <utility>
#include "../grain/stage.h"
#include "../../platform/os/quiet_thread.h"
#include "../portable/portable_grain.h"   // on the processor

namespace pmvs::gpu {

inline constexpr const char* kProcessor = "cpu";   // device: no card is asked
// device, allowCpu: vk_context.h DeviceRequest's, or kProcessor
void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string& device, bool allowCpu = false);
// what the stage will take beside an engine that plans before it opens (ms 0: it will not run, or nothing is known)
pm::GrainMs GrainBeside(const pm::grain::Wish& wish, int w, int h, const std::string& device, bool allowCpu = false);
template <class P> void OpenGrainStage(pm::grain::Stage<P>& stage, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string& device, bool allowCpu = false)
{
    stage.size(w, h, store); OpenGrainFront(stage.front, w, h, store, std::move(wish), device, allowCpu);
}

// ... asked by every engine that plans before it opens, between its costs and its first plan. s: the host's settings (pmvs::PortableSettings); on: its Vulkan device
struct FrontOn { std::string device; bool allowCpu = false; };
template <class S> pm::GrainMs GrainInFront(const S& s, double fps, int w, int h, const FrontOn& on) { return GrainBeside({ s.grainRemoval, s.grainStrength, {}, {}, {}, fps, s.preset, s.threads }, w, h, on.device, on.allowCpu); }

#ifndef PMVS_GPU
inline pm::GrainMs GrainBeside(const pm::grain::Wish& wish, int w, int h, const std::string&, bool) { std::string why; return portable::GrainOn(w, h, wish, why); }
inline void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish, const std::string&, bool)
{
    front.open(w, h, store, std::move(wish), [&](std::string& why) { return portable::OpenGrain(w, h, store, front.wish(), why); }, pm::QuietThread);
}
#endif

}  // namespace pmvs::gpu
