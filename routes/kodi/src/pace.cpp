// pace.cpp: the multiplier and the frame time
#include "adapter.h"

namespace pmkodi {

namespace {
constexpr double kFilmUs = 41708.0;   // a film's frame: a stream that names no rate
} // namespace

void PaceOpen(CodecSys* sys)
{
    sys->pace.k = sys->pace.kOpen = std::max(1, PlanK(sys->in));
    sys->pace.frameUs = PlanFrameUs(sys->in);
}
// a late film gave made pictures up; pushcore's route (no engine of ours) reports the count that runs
int PaceK(const CodecSys* sys) { return Eng(sys) ? sys->anime.late.Most(sys->pace.k) : sys->pace.k; }
void PaceSet(CodecSys* sys, int k) { sys->pace.k = k; }
void PaceClamp(CodecSys* sys, int maxK) { sys->pace.k = std::clamp(sys->pace.kOpen, 1, std::max(1, maxK)); }
// a file that switches between 24p and 30p keeps one on-screen rate (logic/auto/portable_k.h PortablePace)
void PacePair(CodecSys* sys, int64_t pts)
{
    if (sys->pace.k <= 1 || !Eng(sys) || !Eng(sys)->pace.ask) return;
    pm::PortablePace& p = Eng(sys)->pace;
    const auto count = p.Pair(pts * 10, !Prev(sys).have);
    if (count.moved) Log(ADDON_LOG_INFO, "multiplier: %s", p.plan.why.c_str());
    sys->pace.k = std::clamp(count.k, 2, std::max(2, Eng(sys)->MaxK()));   // never x1: the engine takes every picture
}
double PaceFrameUs(const CodecSys* sys) { return sys->pace.frameUs; }
double PaceInterval(const CodecSys* sys) { return sys->pace.frameUs > 0 ? sys->pace.frameUs : kFilmUs; }
bool PaceFollows(const CodecSys* sys, int64_t pts) { return Prev(sys).have && pmk::Contiguous(Prev(sys).pts, pts, sys->pace.frameUs); }

} // namespace pmkodi
