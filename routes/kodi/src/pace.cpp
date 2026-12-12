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
int PaceK(const CodecSys* sys) { return sys->pace.k; }
void PaceSet(CodecSys* sys, int k) { sys->pace.k = k; }
void PaceClamp(CodecSys* sys, int maxK) { sys->pace.k = std::clamp(sys->pace.kOpen, 1, std::max(1, maxK)); }
double PaceFrameUs(const CodecSys* sys) { return sys->pace.frameUs; }
double PaceInterval(const CodecSys* sys) { return sys->pace.frameUs > 0 ? sys->pace.frameUs : kFilmUs; }
bool PaceFollows(const CodecSys* sys, int64_t pts) { return Prev(sys).have && pmk::Contiguous(Prev(sys).pts, pts, sys->pace.frameUs); }

} // namespace pmkodi
