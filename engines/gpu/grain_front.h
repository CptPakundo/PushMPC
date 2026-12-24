// SPDX-License-Identifier: GPL-3.0-or-later
// engines/gpu/grain_front.h: the front stage (engines/grain/stage.h) opened for an engine that has no removal of its own, and who takes the grain out there, the one rule of every
// host: the card first, on the process's own Vulkan device beside whatever the engine runs on, where one answers, can do it and does it in time; else the processor, where that does
// it in time (portable_grain.h); else nobody, with both reasons (StreamFront::line). No card is asked where the user named the processor (wish.h kProcessor). A driver that is the
// processor itself is no card, unless Wish::allowCpu asks for it (tests).
// Whoever takes it out, what goes back over the finished pictures (Wish::back) is laid in normal memory, where they lie, by the processor's threads (engines/grain/back.h)
#pragma once
#include <string>
#include <utility>
#include "../grain/stage.h"
#include "../../platform/os/quiet_thread.h"
#include "../portable/portable_grain.h"   // on the processor

namespace pmvs::gpu {

void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish);
// what the stage will take beside an engine that plans before it opens, by the same rule (ms 0: it will not run, or nothing is known). shown: the finished picture, over which grain goes
// back: another one than the film's where the engine enlarges
struct Size { int w, h; };
pm::GrainMs GrainBeside(const pm::grain::Wish& wish, Size film, Size shown);
template <class P> void OpenGrainStage(pm::grain::Stage<P>& stage, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish)
{
    stage.size(w, h, store); OpenGrainFront(stage.front, w, h, store, std::move(wish));
}

// what laying it takes beside removal's own time, and who does that for an opened front: both by the one verdict
inline pm::grain::Wish ShownAs(pm::grain::Wish wish, int w, int h) { if (wish.shownW <= 0 || wish.shownH <= 0) { wish.shownW = w; wish.shownH = h; } return wish; }
inline pm::GrainMs WithBack(pm::GrainMs takes, pm::grain::Wish wish, Size shown) { std::string why; wish.shownW = shown.w; wish.shownH = shown.h; if (takes.ms > 0) takes.back = portable::BackOn(wish, takes.ms, why); return takes; }
inline void OpenBack(pm::grain::StreamFront& front, double removal, int w, int h)
{
    if (!front.later() || !front.wish().back) return;
    std::string no; auto lays = portable::OpenBack(ShownAs(front.wish(), w, h), removal, no); front.putBack(std::move(lays), std::move(no));
}

#ifndef PMVS_GPU
inline pm::GrainMs GrainBeside(const pm::grain::Wish& wish, Size film, Size shown) { std::string why; return WithBack(portable::GrainOn(film.w, film.h, wish, why), wish, shown); }
inline void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish)
{
    front.open(w, h, store, std::move(wish), [&](std::string& why) { return portable::OpenGrain(w, h, store, front.wish(), why); }, pm::QuietThread);
    std::string why; if (front.wish().back) OpenBack(front, portable::GrainOn(int(w), int(h), front.wish(), why).ms, int(w), int(h));
}
#endif

}  // namespace pmvs::gpu
