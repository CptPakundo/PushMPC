// SPDX-License-Identifier: GPL-3.0-or-later
#include "grain_front.h"
#include "../../platform/os/quiet_thread.h"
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

void OpenGrainFront(pm::grain::StreamFront& front, uint32_t w, uint32_t h, const pm::grain::Storage& store, pm::grain::Wish wish)
{
    double takes = 0; front.open(w, h, store, std::move(wish), [&](std::string& why) -> std::unique_ptr<pm::grain::Remover> {
        Card card = CardFor(front.wish(), int(w), int(h));
        if (takes = card.takes.ms; card.on) if (auto there = OpenGrain(std::move(card.on), w, h, store, card.why, front.wish().back)) return there;
        auto own = portable::OpenGrain(w, h, store, front.wish(), why);
        std::string none; if (own && front.wish().back) takes = portable::GrainOn(int(w), int(h), front.wish(), none).ms;
        if (!own && !card.why.empty()) why = card.answered ? card.why + "; on the processor: " + why : why + " (on the processor: " + card.why + ")";
        return own;
    }, pm::QuietThread);
    OpenBack(front, takes, int(w), int(h));
}
pm::GrainMs GrainBeside(const pm::grain::Wish& wish, Size film, Size shown)
{
    if (!wish.on) return {};
    const Card card = CardFor(wish, film.w, film.h); std::string why; return WithBack(card.on ? card.takes : portable::GrainOn(film.w, film.h, wish, why), wish, shown);
}

}  // namespace pmvs::gpu
