// SPDX-License-Identifier: GPL-3.0-or-later
#include "grain_front.h"
#include "gpu_grain.h"

namespace pmvs::gpu {

namespace {
// the card that takes it out; none: why it does not ("": the user named the processor), and whether one answered
struct Card { std::shared_ptr<Context> on; pm::GrainMs takes; std::string why; bool answered = false; };
Card CardFor(const pm::grain::Wish& wish, int w, int h)
{
    Card c; if (wish.device == pm::grain::kProcessor) return c;
    DeviceRequest ask; ask.device = wish.device; ask.allowCpu = wish.allowCpu; c.on = Context::Get(ask, c.why); if (!c.on) return c;
    c.answered = true; c.why = GrainCannot(*c.on, pm::grain::MakePlan(uint32_t(w), uint32_t(h), pm::grain::kP010), true, true);
    if (c.why.empty()) c.takes = GrainOn(c.on->Info(), w, h, wish, c.why);
    if (!c.why.empty()) c.on.reset();
    return c;
}
}  // namespace

std::unique_ptr<pm::grain::Remover> OpenRemover(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, double& ms, std::string& why)
{
    Card card = CardFor(wish, int(w), int(h));
    if (ms = card.takes.ms; card.on) if (auto there = OpenGrain(std::move(card.on), w, h, store, card.why, wish.back)) return there;
    why = card.why; return ElseProcessor(why, card.answered, [&](std::string& no) { return OpenOwn(w, h, store, wish, ms, no); });
}
pm::GrainMs GrainBeside(const pm::grain::Wish& wish, Size film, const pm::grain::Finished& shown)
{
    if (!wish.on) return {};
    const Card card = CardFor(wish, film.w, film.h); std::string why; return WithBack(card.on ? card.takes : portable::GrainOn(film.w, film.h, wish, why), wish, shown);
}

}  // namespace pmvs::gpu
