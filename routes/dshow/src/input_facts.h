// input_facts.h (e04b): the input type's facts the DirectShow filter keeps, and the one rule that turns a parsed media type into
// them. Connect starts from InputFacts{} (the defaults), a sample's type change from the last facts; the caller reacts to a change
// of the colour word. Pure: no filter, no DirectShow call.
#pragma once
#include <cstdint>

namespace pm {

inline constexpr int64_t kFrame24p = 417083;               // 100 ns units: one frame at 23.976
inline constexpr uint32_t kColourInfoPresent = 0x80;       // AMCONTROL_COLORINFO_PRESENT (dvdmedia.h): the word carries colour

struct InputFacts {
    int64_t atpf = kFrame24p;                               // frame time (100 ns)
    uint32_t ctrl = 0, arX = 0, arY = 0, stride = 0;        // colour word (0 = none), aspect ratio (0 = none), bytes per luma row
};
// the last facts + what a type says: frame time and aspect ratio kept unless the type names them (both ratio numbers); the
// colour word and the stride as the type says
inline InputFacts InputFactsOf(InputFacts prev, const InputFacts& seen)
{
    prev.stride = seen.stride;
    if (seen.atpf > 0) prev.atpf = seen.atpf;
    if (seen.arX && seen.arY) { prev.arX = seen.arX; prev.arY = seen.arY; }
    prev.ctrl = (seen.ctrl & kColourInfoPresent) ? seen.ctrl : 0;
    return prev;
}

}  // namespace pm
