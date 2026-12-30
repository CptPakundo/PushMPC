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

static Found FoundOf(const Card& card, const pm::grain::Wish& wish) { Found f{ card.takes, card.on != nullptr, card.answered || wish.device == pm::grain::kProcessor }; f.library = f.card || Context::Library(); return f; }
std::unique_ptr<pm::grain::Remover> OpenRemover(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, Found& found, std::string& why)
{
    Card card = CardFor(wish, int(w), int(h)); found = FoundOf(card, wish); why = card.why;
    return ByWhom(found, why, [&](std::string& no) { return OpenGrain(std::move(card.on), w, h, store, no, wish.back); }, [&](pm::GrainMs& takes, std::string& no) { return OpenOwn(w, h, store, wish, takes, no); });
}
Found OnCard(const pm::grain::Wish& wish, Size film, std::string& why) { Card card = CardFor(wish, film.w, film.h); why = std::move(card.why); return FoundOf(card, wish); }

}  // namespace pmvs::gpu
