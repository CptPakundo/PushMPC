// SPDX-License-Identifier: GPL-3.0-or-later
// engines/gpu/grain_front.h: the front stage (engines/grain/stage.h) opened for an engine that has no removal of its own, and who takes the grain out, the one rule of every
// host and of the Vulkan engine itself: the card first, on the process's own Vulkan device beside whatever the engine runs on, where one answers, can do it and does it in time; else the
// processor, where that does it in time (portable_grain.h); else nobody, with both reasons (StreamFront::line). No card is asked where the user named the processor (wish.h kProcessor). A driver that is the
// processor itself is no card, unless Wish::allowCpu asks for it (tests).
// Whoever takes it out, what goes back over the finished pictures (Wish::back) is laid in normal memory, where they lie, by the processor's threads (engines/grain/back.h)
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include "../grain/stage.h"
#include "../../platform/os/quiet_thread.h"
#include "../portable/portable_grain.h"   // on the processor

namespace pmvs::gpu {

// who takes it out in front of an engine; null: why. ms: what that takes, where the wish puts it back
std::unique_ptr<pm::grain::Remover> OpenRemover(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, double& ms, std::string& why);
// where no card does it: the processor, by open; null: both reasons in why, which comes with the card's (answered: one did, and cannot or not in time)
inline std::unique_ptr<pm::grain::Remover> ElseProcessor(std::string& why, bool answered, const std::function<std::unique_ptr<pm::grain::Remover>(std::string&)>& open)
{
    std::string no; auto own = open(no);
    why = own ? "" : answered ? why + "; on the processor: " + no : why.empty() ? no : no + " (on the processor: " + why + ")";
    return own;
}
inline void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Finished& shown, pm::grain::Wish wish)
{
    const bool another = wish.back && !shown.sameLight; if (another) wish.back = false;
    double takes = 0; front.open(w, h, store, std::move(wish), [&](std::string& why) { return OpenRemover(w, h, store, front.wish(), takes, why); }, pm::QuietThread);
    if (!front.later()) return;
    if (another) front.putBack(nullptr, "the picture is shown as HDR");
    else if (front.wish().back) { std::string no; auto lays = portable::OpenBack(shown.w, shown.h, front.wish(), takes, no); front.putBack(std::move(lays), std::move(no)); }
}
template <class P> void OpenGrainStage(pm::grain::Stage<P>& stage, uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Finished& shown, pm::grain::Wish wish)
{
    stage.size(w, h, store); OpenGrainFront(stage.front, w, h, store, shown, std::move(wish));
}
// what the stage will take beside an engine that plans before it opens, by the same rule (ms 0: it will not run, or nothing is known). shown: another size than the film's where the engine enlarges
struct Size { int w, h; };
pm::GrainMs GrainBeside(const pm::grain::Wish& wish, Size film, const pm::grain::Finished& shown);

// the processor's part of both: what it takes there, and what laying it takes beside that
inline std::unique_ptr<pm::grain::Remover> OpenOwn(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, double& ms, std::string& why)
{
    auto own = portable::OpenGrain(w, h, store, wish, why); if (std::string none; own && wish.back) ms = portable::GrainOn(int(w), int(h), wish, none).ms; return own;
}
inline pm::GrainMs WithBack(pm::GrainMs takes, const pm::grain::Wish& wish, const pm::grain::Finished& shown) { std::string why; if (takes.ms > 0 && shown.sameLight) takes.back = portable::BackOn(shown.w, shown.h, wish, takes.ms, why); return takes; }

#ifndef PMVS_GPU
inline std::unique_ptr<pm::grain::Remover> OpenRemover(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, double& ms, std::string& why) { return OpenOwn(w, h, store, wish, ms, why); }
inline pm::GrainMs GrainBeside(const pm::grain::Wish& wish, Size film, const pm::grain::Finished& shown) { std::string why; return WithBack(portable::GrainOn(film.w, film.h, wish, why), wish, shown); }
#endif

}  // namespace pmvs::gpu
