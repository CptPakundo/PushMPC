// The Enhance options that set pm::Settings, in registration order: the named ones, then every wire row (core_wire.h) by its
// option (its key, where the row names none). The ONE list: the VapourSynth registration (pushmpc_vs.cpp, every platform) and the hosts' option loop (autopick.h
// ApplyOptions: VapourSynth Enhance and mpv's D3D11 engine) both walk it. Portable (no OS header).
#pragma once
#include <string>
#include "../../../logic/settings/core_wire.h"

namespace pmvs {
inline constexpr const char* kNamedOptions[] = { "enable", "auto_preset", "smoother", "sharper", "cleanup", "sdr_to_hdr", "deband",
    "fg_quality", "fg_method", "vrr", "upscaler", "target", "vsr_style", "cleanup_strength", "on_battery", "subtitle_hold", "hud_lock",
    "neural_rendering", "neural_rendering_preset", "neural_rendering_strength", "neural_rendering_tone", "neural_rendering_structure",
    "flash_protection", "popin_protection" };
inline constexpr const char* kLaterOptions[] = { "areas", "area_list", "colour_vision", "colour_vision_strength" };   // named too, registered last
// f(name) for every settings option: the named ones, the wire rows, the later ones
template <class F> void ForEachOption(F&& f) {
    for (const char* k : kNamedOptions) f(k);
    for (const pm::wire::Row& r : pm::wire::kRows) f(pm::settings::kTable[r.desc].option);
    for (const char* k : kLaterOptions) f(k);
}
// the registration's "name:data:opt;" run of the named options (wire = false) or of the wire rows (wire = true); the two stay
// where they always were in Enhance's signature (named right after clip, wire rows last), so positional calls keep their meaning
inline std::string DataOpts(bool wire) {
    std::string a; size_t i = 0;
    ForEachOption([&](const char* n) { if ((i++ >= std::size(kNamedOptions)) == wire) a += std::string(n) + ":data:opt;"; });
    return a;
}
}  // namespace pmvs
