// input_facts.h (e04b): the input type's facts the DirectShow filter keeps, and the one rule that turns a parsed media type into
// them. Connect starts from InputFacts{} (the defaults), a type that comes while the film plays from the last facts; the caller reacts to
// what changed (InputChangeOf). Pure: no filter, no DirectShow call.
#pragma once
#include <cstdint>

namespace pm {

inline constexpr int64_t kFrame24p = 417083;               // 100 ns units: one frame at 23.976
inline constexpr uint32_t kColourInfoPresent = 0x80;       // AMCONTROL_COLORINFO_PRESENT (dvdmedia.h): the word carries colour

struct InputFacts {
    int64_t atpf = kFrame24p;                               // frame time (100 ns)
    uint32_t ctrl = 0, arX = 0, arY = 0, stride = 0;        // colour word (0 = none), aspect ratio (0 = none), bytes per luma row
    uint32_t w = 0, h = 0, visW = 0, visH = 0;              // the buffer's picture, and what of it is the film's
    bool ten = false;                                       // 10 bits (P010), else 8 (NV12)
};
// what of a film that plays a new type changes: its colours, its picture (another size or bit depth: whatever was made for it is made again), its shape on the screen
struct InputChange { bool colour = false, picture = false, shape = false; };
inline InputChange InputChangeOf(const InputFacts& was, const InputFacts& is)
{
    return { is.ctrl != was.ctrl, is.visW != was.visW || is.visH != was.visH || is.ten != was.ten, is.arX != was.arX || is.arY != was.arY };
}
// the last facts + what a type says: frame time and aspect ratio kept unless the type names them (both ratio numbers; the ratio of
// another picture is none); all else as the type says
inline InputFacts InputFactsOf(InputFacts prev, const InputFacts& seen)
{
    if (seen.visW != prev.visW || seen.visH != prev.visH) prev.arX = prev.arY = 0;
    prev.stride = seen.stride; prev.w = seen.w; prev.h = seen.h; prev.visW = seen.visW; prev.visH = seen.visH; prev.ten = seen.ten;
    if (seen.atpf > 0) prev.atpf = seen.atpf;
    if (seen.arX && seen.arY) { prev.arX = seen.arX; prev.arY = seen.arY; }
    prev.ctrl = (seen.ctrl & kColourInfoPresent) ? seen.ctrl : 0;
    return prev;
}

}  // namespace pm
