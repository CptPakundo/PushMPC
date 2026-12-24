// engines/portable/portable_grain.h: film grain removal on the processor: the reference (engines/grain/reference.h), its rows over the threads the processor's engine runs on, behind
// the front stage every engine shares (engines/grain/front.h). Who opens it: engines/gpu/grain_front.h; its figures: engines/grain/cost.h.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include "../grain/cost.h"
#include "../grain/front.h"

namespace pmvs {

namespace portable {

// the version of removal's and laying's rows on a processor, in the store where a card has its driver: raised with every change that makes them faster, so what was too slow is asked again
inline constexpr const char* kGrainRows = "grain 1";
// what it takes on this processor with as many threads as the wish says (cost.h TakesOn)
pm::GrainMs GrainOn(int w, int h, const pm::grain::Wish& wish, std::string& why);
// the front stage's Remover on it; null with the reason: it does not fit the film
std::unique_ptr<pm::grain::Remover> OpenGrain(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, std::string& why);
// what laying it again over a finished picture of the wish's size takes there, beside removal's `removal` ms (cost.h), and who does that for a stream whose finished pictures lie in
// normal memory; null with the reason: it does not fit the film
pm::GrainMs::Back BackOn(const pm::grain::Wish& wish, double removal, std::string& why);
std::unique_ptr<pm::grain::LaysBack> OpenBack(const pm::grain::Wish& wish, double removal, std::string& why);

}  // namespace portable
}  // namespace pmvs
