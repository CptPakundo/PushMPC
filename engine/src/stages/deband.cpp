// deband.cpp: the deband stage (deband.h)
#include "engine/src/stages/deband.h"
#include "veyra/Log.h"
#include <algorithm>
#include <format>

namespace pushmpc::core {

bool DebandStage::open(Device11& device) {
    eligible_ = pass_.init(device.d11.Get());
    if (!eligible_) veyra::log::warn("pushcore", "deband pass unavailable: " + why());
    return eligible_;
}

void DebandStage::close() {
    pass_ = Deband{};
    eligible_ = false;
}

bool DebandStage::run(const PlayerContext::Held& player, const OpenConfig& c, ID3D11Texture2D* src, UINT subresource, UINT width, UINT height, uint64_t frame, int64_t pts) {
    return pass_.run(player, src, subresource, width, height, c.settings.debandStrength, frame, pts);
}

void DebandStage::note(const OpenConfig& c, bool runs, bool applied, UINT width, UINT height) {
    const int state = runs && applied ? 1 + int(std::min<uint32_t>(c.settings.debandStrength, PUSHCORE_DEBAND_HIGH)) : 0;
    if (state == logged_) return;
    logged_ = state;
    veyra::log::info("pushcore", state ? std::format("deband on ({}): {} iteration(s) on the {}x{} NV12 source before the graph",
                                                     kDebandPresets[state - 1].name, kDebandPresets[state - 1].iterations, width, height)
                                       : std::string(runs ? "deband off: " + why() : "deband off"));
    pass_.resetTimings();
}

}  // namespace pushmpc::core
