// HDR side data: the per-sample side data trace (a test instrument) and the Dolby Vision RPU rule for output samples.
// Pure functions, no COM: the filter, sink_host and the logic_test module hdr share them.
//
// Trace: with the environment variable PUSHMPC_SIDE_TRACE=<file> the filter appends one CSV line per source frame as it
// came in ("in": the decoder's side data before anything is changed) and per delivered sample ("real" / "gen" from the
// frame generation, "src" from the source path), so a test can check that every output frame carries the HDR10+ and
// Dolby Vision data of the right source frame. Unset or empty: off, nothing is formatted or written.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include "../../base/fnv.h"
#include "../number.h"   // Printed: mpv's side engines read this file with compilers that have no <format>

namespace pm {

// the trace file from the environment variable's value; empty = off
inline std::string SideTracePath(const char* env) { return env && *env ? std::string(env) : std::string(); }

inline constexpr const char* kSideTraceHeader = "kind,pts_ms,src_pts_ms,h10p,h10p_maxscl,dovi,rpu,l1_max_pq,maxcll,maxfall,mdl_max";

struct SideTraceRec {
    const char* kind = "in";     // in / real / gen / src
    double ptsMs = 0.0;          // the sample's time
    double srcPtsMs = -1.0;      // the source frame whose side data it carries (-1: none, the static fallback)
    bool h10p = false; uint32_t h10pHash = 0; double h10pMaxscl = -1.0;   // HDR10+: hash, window 0 max of maxscl (0..1)
    bool dovi = false; uint32_t doviHash = 0;                             // Dolby Vision metadata (LAV's parsed RPU)
    bool rpu = false; uint32_t rpuHash = 0;                               // Dolby Vision RPU bytes
    int l1MaxPq = -1;            // Dolby Vision level 1 max_pq (12 bit), -1 = none
    unsigned maxCll = 0, maxFall = 0;   // content light level (0 = none)
    double mdlMax = 0.0;         // mastering display peak cd/m2 (0 = none)
};

inline std::string SideTraceLine(const SideTraceRec& r)
{
    auto hx = [](bool on, uint32_t h) { return on ? Printed("%08x", h) : std::string("-"); };
    const std::string h10p = hx(r.h10p, r.h10pHash), dovi = hx(r.dovi, r.doviHash), rpu = hx(r.rpu, r.rpuHash);
    return Printed("%s,%.3f,%.3f,%s,%.6f,%s,%s,%d,%u,%u,%.4f", r.kind, r.ptsMs, r.srcPtsMs, h10p.c_str(), r.h10pMaxscl, dovi.c_str(), rpu.c_str(), r.l1MaxPq, r.maxCll, r.maxFall, r.mdlMax);
}

// The ONE side-data rule for an output sample's HDR metadata (every host calls it; user rule: DV / HDR10+ pass through,
// else DV -> HDR10+ -> HDR10):
// - rewritten (the core's hdrMetaRewritten: the HDR curve changed the picture): HDR10+ and Dolby Vision describe the
//   un-curved picture, so both go and the whole static block (mastering + CLL/FALL) is REPLACED by the core's hdr10Metadata;
// - Dolby Vision profile 5 (converted from the RPU by pushcore): the RPU is used up and removed at submit (P5Convert);
// - a profile the host cannot tell (DvIn::Unknown): the RPU is removed (Strip), never passed on unverified;
// - an HLG base (profile 8.4) whose pixels went HLG -> PQ into an HDR10 output: the RPU describes the HLG base, not the PQ
//   picture, so it is removed (Strip); MPC Video Renderer with "prefer Dolby Vision" would otherwise reshape the PQ picture;
// - otherwise (8.1 / 7: HDR10 base, unchanged transfer): everything kept on every sample (Keep).
enum class DvRpu { Keep, P5Convert, Strip };
enum class DvIn { NotP5, P5, Unknown };            // the source's Dolby Vision as the host knows it (none counts as NotP5)
// rewritten: replace the static metadata; perPicture: what is told of each picture (HDR10+) still holds. recoloured: Colour vision assist changed the picture, so what its maker told a screen to do
// with each one does not fit any more; how bright the film gets does, near enough, and stays
struct OutputSide { DvRpu dv; bool rewritten, perPicture; };
inline OutputSide OutputSideRule(DvIn dv, bool hlgToPq, bool rewritten, bool recoloured = false)
{
    return { dv == DvIn::P5 ? DvRpu::P5Convert : (dv == DvIn::Unknown || hlgToPq || rewritten || recoloured) ? DvRpu::Strip : DvRpu::Keep, rewritten, !rewritten && !recoloured };
}
// The Dolby Vision input from a decoder's parsed RPU header (mpv-native: pmeng.h pmeng_image.dovi: 0 none, 1 parsed, 2 an
// RPU left unparsed or a filter too old to say), by FFmpeg's own profile guess (libavcodec ff_dovi_guess_profile_hevc):
// RPU profile 0 with a full-range base layer = 5, RPU profile 1 = 4 / 7 / 8, anything else unknown.
inline DvIn DvOfRpu(unsigned dovi, unsigned rpuProfile, bool blFullRange)
{
    if (dovi == 0) return DvIn::NotP5;
    if (dovi != 1) return DvIn::Unknown;
    return rpuProfile == 0 && blFullRange ? DvIn::P5 : rpuProfile == 1 ? DvIn::NotP5 : DvIn::Unknown;
}

} // namespace pm
