// start_rule.h: what a start that failed takes out of the next one, and which upscaler runs then: a missing part or file costs its method,
// never the engine. Pure: the core starts, names the piece that failed and follows the answer (core_graph.cpp buildGraph).
#pragma once
#include "engine/include/pushmpc/worker_life.h"   // GraphLosses, kWorkerCaps
#include "logic/auto/methods.h"                   // UpscalerThatRuns: the host's own rule, so both name the same replacement
#include "base/utf8.h"
#include <cstdint>
#include <string>

namespace pushmpc::start {

enum class Failed { Other, Fg, Sr, Nr, Hdr, Ngx, Flow };   // the piece that did not start; Other: the engine itself (a device, memory)
struct Asked {                                             // what that start was to run
    uint32_t sr = PUSHCORE_SR_METHOD_NONE;
    uint32_t ngx = 0;                                      // what stands on NVIDIA's NGX on this card, as capability bits (part_methods.h ngxCaps)
    bool nr = false, hdr = false, dlssg = false;
    bool nextFg = false;                                   // another frame generation method is left to try
    uint32_t way = 0;                                      // the optional way to enlarge (PUSHCORE_SRLOST_*)
};
struct Next {
    enum Do { Stop, OtherFg, Without } act = Stop;
    uint32_t lost = 0;                                     // Without: these go, as capability bits, and the same start runs again
};
constexpr bool NeedsMotion(uint32_t sr) { return sr == PUSHCORE_SR_METHOD_FSR || sr == PUSHCORE_SR_METHOD_XESS || sr == PUSHCORE_SR_METHOD_DLSS; }
constexpr uint32_t Bit(uint32_t cap) { return cap < pm::kCapCount ? 1u << cap : 0u; }
inline uint32_t BitsOf(uint32_t sr)
{
    return sr == PUSHCORE_SR_METHOD_NONE ? 0u : sr == PUSHCORE_SR_METHOD_ZLUDA_VSR ? pmz::kWorkerCaps : Bit(pm::UpRowOf(pm::UpscalerOfCore(sr)).cap);
}
constexpr uint32_t UpscalerBits() { uint32_t b = 0; for (const pm::UpRow& r : pm::kUpRows) b |= Bit(r.cap); return b; }
// whether the frame generation is at fault, so that it is booked against its backend: its own piece, or NGX under DLSS-G. Not where NGX's file is missing: no method can help that, and with
// the file back nothing may stand against it
constexpr bool FgAtFault(Failed f, bool dlssg, bool ngxFile) { return f == Failed::Fg || (f == Failed::Ngx && dlssg && ngxFile); }
// lost: what this instance lost before. Every Without takes something new, so the starts end at a graph that asks for nothing
inline Next After(Failed f, const Asked& a, uint32_t lost)
{
    if (a.nextFg && (f == Failed::Fg || f == Failed::Flow || (f == Failed::Ngx && a.dlssg))) return {Next::OtherFg};
    const uint32_t sr = BitsOf(a.sr), nr = a.nr ? Bit(pm::kCapNr) : 0u, hdr = a.hdr ? Bit(pm::kCapRtxHdr) : 0u;
    uint32_t go = 0;
    switch (f) {
    case Failed::Sr: go = a.way & ~lost ? a.way : sr; break;   // the way goes before the upscaler
    case Failed::Nr: go = nr; break;
    case Failed::Hdr: go = hdr; break;
    case Failed::Ngx: go = a.ngx & ((sr & a.ngx ? UpscalerBits() : 0u) | nr | hdr); break;   // an upscaler on NGX takes the others on it along
    case Failed::Flow: go = NeedsMotion(a.sr) ? sr : nr; break;
    case Failed::Other: go = a.way; break;                     // it asks for the most memory
    case Failed::Fg: break;
    }
    go &= ~lost;
    return go ? Next{Next::Without, go} : a.nextFg && f == Failed::Ngx ? Next{Next::OtherFg} : Next{};
}
inline std::string NameOf(uint32_t sr) { return sr == PUSHCORE_SR_METHOD_NONE ? "none" : pm::stored::Bytes(pm::UpRowOf(pm::UpscalerOfCore(sr)).name); }
inline std::string NamesOf(const Asked& a, uint32_t lost)
{
    std::string s;
    const auto add = [&](bool on, const std::string& name) { if (on) s += (s.empty() ? "" : ", ") + name; };
    add((BitsOf(a.sr) & lost) != 0, NameOf(a.sr));
    for (const auto w : {pm::SrWay::TwoSteps, pm::SrWay::Above}) add((pm::SrWayBit(w) & lost) != 0, pm::stored::Bytes(pm::SrWayName(w)));
    add((Bit(pm::kCapNr) & lost) != 0, "Neural Rendering");
    add((Bit(pm::kCapRtxHdr) & lost) != 0, "RTX Video HDR");
    return s;
}
// The upscaler of the next start: the asked one, or what the host would pick without those that are lost or missing. missing(method) = why
// it cannot start, empty when it can; asked only of the one that would run. skipped(method, why) for each one passed over
template <class Missing, class Skipped>
uint32_t Upscaler(uint32_t asked, uint32_t lost, bool nvidia, Missing missing, Skipped skipped)
{
    pm::Gpu g;
    g.available = ~lost;
    for (;;) {
        g.stages = g.has(pm::kCapNis) ? pm::settings::kStage_sr : 0u;
        const pm::Upscaler u = pm::UpscalerThatRuns(g, pm::UpscalerOfCore(asked));
        if (u == pm::Upscaler::Off) return PUSHCORE_SR_METHOD_NONE;
        const uint32_t m = u == pm::Upscaler::Rtx ? (nvidia ? PUSHCORE_SR_METHOD_RTX : PUSHCORE_SR_METHOD_ZLUDA_VSR) : u == pm::Upscaler::Anime ? PUSHCORE_SR_METHOD_PMML : uint32_t(u) - 1;
        const std::string why = missing(m);
        if (why.empty()) return m;
        skipped(m, why);
        g.available &= ~BitsOf(m);
    }
}

}  // namespace pushmpc::start
