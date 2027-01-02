// engines/portable/portable_grain.h: film grain removal on the processor: the reference (engines/grain/reference.h), its rows over the threads the processor's engine runs on, behind
// the front stage every engine shares (engines/grain/front.h). Who opens it: engines/gpu/grain_front.h; its figures: engines/grain/cost.h.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include "../grain/cost.h"
#include "../grain/front.h"
#include "programs.h"   // kGrainRows

namespace pmvs {

namespace portable {

// this processor as the figures of a program on so many of its threads name it (programs.h), for every step over a film's pictures there
pm::grain::Home ThisProcessor(int threads, const char* program);
// what it takes on this processor with as many threads as the wish says (cost.h TakesOn)
pm::GrainMs GrainOn(int w, int h, const pm::grain::Wish& wish, std::string& why);
// the front stage's Remover on it; null with the reason: it does not fit the film
std::unique_ptr<pm::grain::Remover> OpenGrain(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, std::string& why);
// what laying it again over a finished picture of w x h takes there, beside removal's `removal` ms (cost.h), and who does that for a stream whose finished pictures lie in
// normal memory; null with the reason: it does not fit the film
pm::GrainMs::Back BackOn(int w, int h, const pm::grain::Wish& wish, double removal, std::string& why);
std::unique_ptr<pm::grain::LaysBack> OpenBack(int w, int h, const pm::grain::Wish& wish, double removal, std::string& why);

}  // namespace portable
}  // namespace pmvs
