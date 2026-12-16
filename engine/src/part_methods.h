// part_methods.h: what the core knows of every method of every part: where its maker's files lie, and what the self-test gives it. Data only;
// a method is named by part + id, since two parts bring nvidia.vfg. Whether one can be used here is one question: whyNot below.
#pragma once
#include "engine/modules/amd/upscaler.h"   // fidelityFxFolder
#include "pushmpc/method_host.h"
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>

namespace pushmpc::parts {

enum class Files { Runtime, FidelityFx, AmdNr, AmdNrRdna3 };
enum class Makes { Upscale, Frame, Picture };   // a picture twice as large; the one between two; the same one, rendered again
struct Known {
    const char* part; const char* id;
    Files files; Makes makes;
    DXGI_FORMAT format;
    uint32_t takesFrom = 0, runsFrom = 0;       // the first picture it can be given, and the first one it can run at (a pair needs two)
    uint32_t quality = 0, flow = 0;
    bool tellsCard = false;                     // its probe knows whether it is for this card; the others' makers decide at the open
};
inline constexpr DXGI_FORMAT kBytes = DXGI_FORMAT_R8G8B8A8_UNORM, kHalves = DXGI_FORMAT_R16G16B16A16_FLOAT;
inline constexpr uint32_t kFlow = 540;          // the engine's own default (EnhanceGraph.h vfgFlowResolution)
inline constexpr Known kKnown[] = {
    {"core-pushflow", "push.flow", Files::Runtime, Makes::Frame, kBytes, 1, 1, 1},
    {"core-nvidia-vfx", "nvidia.vfg", Files::Runtime, Makes::Frame, kBytes, 0, 1, 1, kFlow, true},
    {"core-nvidia-vfx", "nvidia.vsr", Files::Runtime, Makes::Upscale, kBytes, 0, 0, 4, 0, true},
    {"core-dml", "nvidia.vfg", Files::Runtime, Makes::Frame, kBytes, 0, 1, 2, kFlow},
    {"core-dml", "veyra.rife", Files::Runtime, Makes::Frame, kBytes, 0, 1},
    {"core-amd", "amd.fsr", Files::FidelityFx, Makes::Upscale, kHalves},
    {"core-amd", "amd.fsr4arc", Files::FidelityFx, Makes::Upscale, kHalves},
    {"core-amd", "amd.fsrfg", Files::FidelityFx, Makes::Frame, kBytes, 0, 0},
    {"core-amd", "amd.frc", Files::FidelityFx, Makes::Frame, kBytes},
    {"core-amd", "amd.videosr", Files::FidelityFx, Makes::Upscale, kBytes},
    {"core-amd-nr", "lmxxf.nr", Files::AmdNr, Makes::Picture, kHalves},
    {"core-amd-nr", "redduke.nr", Files::AmdNrRdna3, Makes::Picture, kHalves},
    {"xess", "intel.xess", Files::Runtime, Makes::Upscale, kHalves},   // the core's own table (PushCoreXess.h srPart)
};
inline const Known* known(std::string_view part, std::string_view id) {
    for (const Known& k : kKnown) if (part == k.part && id == k.id) return &k;
    return nullptr;
}
inline std::filesystem::path folderOf(Files f, const std::filesystem::path& runtimeDir) {
    return f == Files::FidelityFx ? amd::fidelityFxFolder() : f == Files::AmdNr ? (runtimeDir / L".." / L"amd-nr").lexically_normal()
         : f == Files::AmdNrRdna3 ? (runtimeDir / L".." / L"amd-nr-rdna3").lexically_normal() : runtimeDir;
}
// why this install cannot use it, the part first, then its maker's files; empty = it can
inline std::string whyNot(const char* part, const char* id, const std::filesystem::path& runtimeDir) {
    const Known* k = known(part, id);
    return whyNot(method(part, id), k ? folderOf(k->files, runtimeDir) : runtimeDir);
}

}  // namespace pushmpc::parts
