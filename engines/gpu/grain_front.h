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

// who takes it out in front of an engine; null: why. found: what that takes, or would, and what there is of a card
struct Found { pm::GrainMs takes; bool does = false, card = true, library = true; };   // does: a card can, and in time as far as anybody knows; card: one answered, or the user named the processor; library: there is a Vulkan
std::unique_ptr<pm::grain::Remover> OpenRemover(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, Found& found, std::string& why);
// ... and as the app hears it
inline pm::grain::StreamFront::Why LackOf(const Found& f) { return { f.takes.wants <= 0 ? "other" : f.card ? "slow" : f.library ? "noCard" : "noLibrary", f.takes.wants, f.takes.left }; }
// of two that are too slow the one that is less so
inline pm::GrainMs Nearer(const pm::GrainMs& a, const pm::GrainMs& b) { return a.wants > 0 && (b.wants <= 0 || a.wants < b.wants) ? a : b; }
// both reasons, where neither does it. answered: a card did, and cannot or not in time
inline std::string Neither(const std::string& card, bool answered, const std::string& own) { return card.empty() ? own : answered ? card + "; on the processor: " + own : own + " (on the processor: " + card + ")"; }
// where no card does it: the processor, by open; nothing (null, false): both reasons in why, which comes with the card's
template <class Open> auto ElseProcessor(std::string& why, bool answered, Open&& open)
{
    std::string no; auto own = open(no);
    why = own ? "" : Neither(why, answered, no);
    return own;
}
// the rule above, for who opens it and for who asks: card(why), where one does it (found), else own(takes, why). why: the card's word before; found.takes: of who does it, or of the nearer one
template <class Card, class Own> auto ByWhom(Found& found, std::string& why, Card&& card, Own&& own)
{
    if (found.does) if (auto there = card(why)) return there;
    pm::GrainMs takes; auto here = ElseProcessor(why, found.card, [&](std::string& no) { return own(takes, no); });
    found.takes = here ? takes : Nearer(found.takes, takes); return here;
}
inline void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Finished& shown, pm::grain::Wish wish)
{
    const bool another = wish.back && !shown.light.film(); if (another) wish.back = false; wish.before = shown.light.ms(); wish.beforeOwn = shown.light.ms(true);
    Found found; front.open(w, h, store, std::move(wish), [&](std::string& why) { return OpenRemover(w, h, store, front.wish(), found, why); }, { pm::QuietThread, pm::HurryThread });
    if (!front.later()) { if (front.lack().why == "other") front.lack(LackOf(found)); return; }
    const double takes = found.takes.ms;
    if (another) front.putBack(nullptr, "the picture is shown as HDR");
    else if (front.wish().back) { std::string no; auto lays = portable::OpenBack(shown.w, shown.h, front.wish(), takes, no); front.putBack(std::move(lays), std::move(no)); }
}
template <class P> void OpenGrainStage(pm::grain::Stage<P>& stage, uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Finished& shown, pm::grain::Wish wish)
{
    stage.size(w, h, store); OpenGrainFront(stage.front, w, h, store, shown, std::move(wish));
}
// what the stage will take beside an engine that plans before it opens, by the same rule (ms 0: it will not run, or nothing is known), and as an engine module hears it whose host has the stage
// (pmeng.h grain_ms). shown: another size than the film's where the engine enlarges
struct Size { int w, h; };
struct Beside { bool runs = false; pm::GrainMs takes; pm::grain::StreamFront::Why no; std::string why; };   // no, why: asked for, and it will not run (the app's word, the log's)
inline Beside AskGrain(const pm::grain::Wish& wish, Size film, const pm::grain::Finished& shown);
inline pm::GrainMs GrainBeside(const pm::grain::Wish& wish, Size film, const pm::grain::Finished& shown) { return AskGrain(wish, film, shown).takes; }
inline std::string GrainOptions(const pm::GrainMs& takes) { return takes.ms > 0 ? pm::Printed("grain_ms=%.3f\ngrain_back_ms=%.3f\n", takes.ms, takes.back.ms) : ""; }

// the processor's part of both: what it takes there, and what laying it takes beside that
inline std::unique_ptr<pm::grain::Remover> OpenOwn(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, pm::GrainMs& takes, std::string& why)
{
    auto own = portable::OpenGrain(w, h, store, wish, why); if (std::string none; !own || wish.back) takes = portable::GrainOn(int(w), int(h), wish, none); return own;
}
inline pm::GrainMs WithBack(pm::GrainMs takes, const pm::grain::Wish& wish, const pm::grain::Finished& shown) { std::string why; if (takes.ms > 0 && shown.light.film()) takes.back = portable::BackOn(shown.w, shown.h, wish, takes.ms, why); return takes; }

// the card's part: what there is of one, and what it would take, by the rule above; why: it does not
Found OnCard(const pm::grain::Wish& wish, Size film, std::string& why);
inline Beside AskGrain(const pm::grain::Wish& asked, Size film, const pm::grain::Finished& shown)
{
    Beside b; if (!asked.on) return b; pm::grain::Wish wish = asked; wish.before = shown.light.ms(); wish.beforeOwn = shown.light.ms(true);
    if (b.no = pm::grain::StreamFront::never(wish, uint32_t(film.w), uint32_t(film.h), b.why); *b.no.kind) return b;
    Found found = OnCard(wish, film, b.why);
    b.runs = ByWhom(found, b.why, [](std::string&) { return true; }, [&](pm::GrainMs& takes, std::string& no) { takes = portable::GrainOn(film.w, film.h, wish, no); return no.empty(); });
    if (b.runs) b.takes = WithBack(found.takes, wish, shown); else b.no = LackOf(found);
    return b;
}

#ifndef PMVS_GPU
inline std::unique_ptr<pm::grain::Remover> OpenRemover(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, Found& found, std::string& why) { found = {}; return ByWhom(found, why, [](std::string&) { return std::unique_ptr<pm::grain::Remover>(); }, [&](pm::GrainMs& takes, std::string& no) { return OpenOwn(w, h, store, wish, takes, no); }); }
inline Found OnCard(const pm::grain::Wish&, Size, std::string&) { return {}; }
#endif

}  // namespace pmvs::gpu
