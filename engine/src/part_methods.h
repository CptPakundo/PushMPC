// part_methods.h: the one list of what the core knows of every method: where its maker's files lie, what the self-test gives it, and which capability stands on it with
// which maker's file. Data only; a method is named by part + id, since two parts bring nvidia.vfg, and that name is the same here, in the catalogue's `methods`
// (schema/gen.js holds the two against each other), in a film's note and in the self-test's report. Whether one of a part can be used here is one question: whyNot below.
// The rows of Files::Core are the core's own: its graph opens the maker's file without a part between them (core_graph.cpp ownMethods), and the self-test asks that graph
// for them as a player does. One row, one line.
#pragma once
#include "engine/modules/amd/upscaler.h"   // fidelityFxFolder
#include "engine/src/installed_parts.h"
#include "logic/auto/caps.h"
#include "pushmpc/method_host.h"
#include "pushmpc/pushcore_abi.h"   // PUSHCORE_CAP_*
#include "veyra/RuntimePaths.h"
#include "veyra/pipeline/VfgBackend.h"   // where NVIDIA Video Effects lies
#include "../../base/env.h"
#include <charconv>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <dxgiformat.h>

namespace pushmpc::parts {
enum class Files { Runtime, FidelityFx, AmdNr, AmdNrRdna3, Core };
enum class Makes { Upscale, Frame, Picture };   // a larger picture; one between two; one of the same size
struct Opens { uint32_t cap = PUSHCORE_CAP_COUNT; const char* part = nullptr; const char* file = nullptr; };   // a capability, a maker's part it runs on (schema/components.json), a file that the part's record names
struct Ask {                                    // what the core's graph is asked for (Files::Core)
    uint32_t fg = PUSHCORE_FG_NONE, sr = PUSHCORE_SR_METHOD_NONE, quality = 0;
    uint32_t model = 0;                         // PUSHCORE_ANIME_SR_*
    bool lite = false, nr = false, hdr = false;
    bool worker = false;                        // its file is loaded in another process
    bool ngx = false;                           // NVIDIA's NGX opens its file (ngxMissing)
};
inline constexpr DXGI_FORMAT kBytes = DXGI_FORMAT_R8G8B8A8_UNORM, kHalves = DXGI_FORMAT_R16G16B16A16_FLOAT;
inline constexpr uint32_t kFlow = 540;          // the engine's own default (EnhanceGraph.h vfgFlowResolution)
inline constexpr uint32_t kBest = 4;            // of NVIDIA's video upscaler's qualities
// RTX Video's upscaler has two makers' files, and NGX takes the one of the folder it is given first: NVIDIA Video Effects', where that lies here ("" = it does not), else the
// runtime's own. Our one place that says which: the core's NGX start (warm_state.cpp), its list and the self-test ask here; Veyra's graph has the same rule (EnhanceGraph.cpp resolveVsr183Directory)
inline std::filesystem::path videoSrFolder(const std::filesystem::path& runtimeDir) {
    std::error_code e; const std::filesystem::path dir = pm_env_w(L"VEYRA_TEST_VFX_SR_LEGACY", nullptr, 0) ? std::wstring() : veyra::pipeline::VfgBackend::runtimeDirectory(runtimeDir.wstring());
    return !dir.empty() && std::filesystem::is_regular_file(dir / L"nvngx_vsr.dll", e) ? std::filesystem::absolute(dir, e).lexically_normal() : std::filesystem::path();
}
inline std::filesystem::path videoSrFile(const std::filesystem::path& runtimeDir) { const auto dir = videoSrFolder(runtimeDir); return (dir.empty() ? runtimeDir : dir) / L"nvngx_vsr.dll"; }
struct Known {
    const char* part; const char* id;
    Files files; Makes makes;
    Opens opens[3]{};
    Ask ask{};
    DXGI_FORMAT format = kBytes;
    uint32_t takesFrom = 0, runsFrom = 0;       // the first picture it can be given, and the first one it can run at (a pair needs two)
    uint32_t quality = 0, flow = 0;
    bool tellsCard = false;                     // its probe knows whether it is for this card; the others' makers decide at the open
    bool (*meant)(uint32_t vendor, uint32_t family) = nullptr;   // the cards it is meant for (the card table's word, schema/gpu.json); none: any card its maker's file takes
    std::filesystem::path (*loads)(const std::filesystem::path& runtimeDir) = nullptr;   // where more than one maker brings its file: the one the core loads
};
inline bool onNone(uint32_t, uint32_t) { return false; }   // only where it is scored
inline bool withoutVfg(uint32_t, uint32_t f) { return !pm::NativeVfg(f); }
inline bool hlxFrames(uint32_t v, uint32_t f) { return pm::HardwareGpu(v) && pm::FamilyRow(f).hlxFg; }
inline bool hlxLite(uint32_t, uint32_t f) { return pm::HlxFsr4Of(f) == 1; }
inline bool hlxFull(uint32_t, uint32_t f) { return pm::HlxFsr4Of(f) == 2; }
inline constexpr const char* kOwnPart = "core";
inline constexpr Known kKnown[] = {
    {"core-pushflow", "push.flow", Files::Runtime, Makes::Frame, {{PUSHCORE_CAP_PUSHFLOW, "pushflow", "pushflow-fast.onnx"}}, {}, kBytes, 1, 1, 1},
    {"core-nvidia-vfx", "nvidia.vfg", Files::Runtime, Makes::Frame, {{PUSHCORE_CAP_VFG, "nvidia-vfx", "nvVFXVideoFrameGeneration.dll"}}, {}, kBytes, 0, 1, 1, kFlow, true},
    {"core-nvidia-vfx", "nvidia.vsr", Files::Runtime, Makes::Upscale, {{PUSHCORE_CAP_VSR_FAMILIES, "nvidia-vfx", "nvVFXVideoSuperRes.dll"}}, {}, kBytes, 0, 0, kBest, 0, true},
    {"core-dml", "nvidia.vfg", Files::Runtime, Makes::Frame, {{PUSHCORE_CAP_VFG, "nvidia-vfg-model", "nvVFXVideoFrameGeneration.dll"}}, {}, kBytes, 0, 1, 2, kFlow, false, withoutVfg},
    {"core-dml", "veyra.rife", Files::Runtime, Makes::Frame, {}, {}, kBytes, 0, 1},
    {"core-amd", "amd.fsr", Files::FidelityFx, Makes::Upscale, {{PUSHCORE_CAP_FSR_SR, "amd-fidelityfx", "amd_fidelityfx_upscaler_dx12.dll"}}, {}, kHalves},
    {"core-amd", "amd.fsr4", Files::FidelityFx, Makes::Upscale, {}, {}, kHalves, 0, 0, 3, 0, false, onNone},   // quality: the network (engine/modules/amd/fsr4_network.h)
    {"core-amd", "amd.fsrfg", Files::FidelityFx, Makes::Frame, {{PUSHCORE_CAP_NVOF_FG, "amd-fidelityfx", "amd_fidelityfx_framegeneration_dx12.dll"}, {PUSHCORE_CAP_FSR_FG, "amd-fidelityfx", "amd_fidelityfx_framegeneration_dx12.dll"}, {PUSHCORE_CAP_FSR4_FG, "amd-fidelityfx", "amd_fidelityfx_framegeneration_dx12.dll"}}},
    {"core-amd", "amd.frc", Files::FidelityFx, Makes::Frame},
    {"core-amd", "amd.videosr", Files::FidelityFx, Makes::Upscale},
    {"core-amd-nr", "lmxxf.nr", Files::AmdNr, Makes::Picture, {{PUSHCORE_CAP_NR, "nr-rx9000", "LmxxfNrRuntime.dll"}}, {}, kHalves},
    {"core-amd-nr", "redduke.nr", Files::AmdNrRdna3, Makes::Picture, {{PUSHCORE_CAP_NR, "nr-rx7000", "veyra_amd_nr_worker.exe"}}, {}, kHalves},
    {"xess", "intel.xess", Files::Runtime, Makes::Upscale, {}, {}, kHalves},   // the core's own table (PushCoreXess.h srPart)
    {"core", "intel.xefg", Files::Core, Makes::Frame, {{PUSHCORE_CAP_XEFG, "xess", "libxess_fg.dll"}}, {.fg = PUSHCORE_FG_XEFG}},
    {"core", "nvidia.dlss", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_DLSS_SR, "nvidia-dlss", "nvngx_dlss.dll"}}, {.sr = PUSHCORE_SR_METHOD_DLSS, .ngx = true}},
    {"core", "nvidia.dlssg", Files::Core, Makes::Frame, {{PUSHCORE_CAP_DLSSG, "nvidia-dlssg", "nvngx_dlssg.dll"}}, {.fg = PUSHCORE_FG_DLSSG, .ngx = true}},
    {"core", "nvidia.dlssglite", Files::Core, Makes::Frame, {{PUSHCORE_CAP_DLSSG_LITE, "nvidia-dlssg-extra", "nvngx_dlssg.dll"}}, {.fg = PUSHCORE_FG_DLSSG, .lite = true, .ngx = true}},
    {"core", "port.dlssg", Files::Core, Makes::Frame, {{PUSHCORE_CAP_DLSSG, "dlssg-port", "sm86_backend.dll"}}, {.fg = PUSHCORE_FG_DLSSG, .ngx = true}},
    {"core", "nvidia.rtxvsr", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_RTX_VSR, "nvidia-rtx-video", "nvngx_vsr.dll"}, {PUSHCORE_CAP_RTX_VSR, "nvidia-vfx", "nvngx_vsr.dll"}}, {.sr = PUSHCORE_SR_METHOD_RTX, .quality = kBest, .ngx = true}, kBytes, 0, 0, 0, 0, false, nullptr, videoSrFile},
    {"core", "nvidia.rtxhdr", Files::Core, Makes::Picture, {{PUSHCORE_CAP_RTX_HDR, "nvidia-rtx-video", "nvngx_truehdr.dll"}}, {.hdr = true, .ngx = true}},
    {"core", "zluda.vsr", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_ZLUDA_VSR, "zluda-vsr", "nvngx_vsr.dll"}, {PUSHCORE_CAP_RTX_VSR, "zluda-vsr", "nvngx_vsr.dll"}}, {.sr = PUSHCORE_SR_METHOD_ZLUDA_VSR, .quality = kBest, .worker = true}},
    {"core", "nvidia.nr", Files::Core, Makes::Picture, {{PUSHCORE_CAP_NR, "nr-nvidia", "nvngx_dlssnr.dll"}}, {.nr = true, .ngx = true}},
    {"core", "nvidia.nroriginal", Files::Core, Makes::Picture, {{PUSHCORE_CAP_NR, "nr-nvidia-original", "nvngx_dlssnr.dll"}}, {.nr = true, .ngx = true}},
    {"core", "anime.artcnn", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_ANIME_SR, "artcnn", "ArtCNN_C4F16.onnx"}}, {.sr = PUSHCORE_SR_METHOD_PMML, .model = PUSHCORE_ANIME_SR_ARTCNN_C4F16}},
    {"core", "anime.cunny", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_ANIME_SR, "cunny", "CuNNy-fast-NVL.pickle"}}, {.sr = PUSHCORE_SR_METHOD_PMML, .model = PUSHCORE_ANIME_SR_CUNNY_FAST}},
    {"core", "anime.animesr", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_ANIME_SR, "animesr", "AnimeSR_v2.pth"}}, {.sr = PUSHCORE_SR_METHOD_PMML, .model = PUSHCORE_ANIME_SR_ANIMESR_V2}},
    {"core", "helix.fg", Files::Core, Makes::Frame, {{PUSHCORE_CAP_HELIX_FG, "helixsr-fg", "nvngx_dlssg.dll"}}, {.fg = PUSHCORE_FG_HELIXFG}, kBytes, 0, 0, 0, 0, false, hlxFrames},
    {"core", "helix.fsr4lite", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_HLX_FSR4, "helixsr-fsr4lite", "amd_fidelityfx_upscaler_dx12.dll"}}, {.sr = PUSHCORE_SR_METHOD_FSR}, kBytes, 0, 0, 0, 0, false, hlxLite},
    {"core", "helix.fsr4full", Files::Core, Makes::Upscale, {{PUSHCORE_CAP_HLX_FSR4, "helixsr-fsr4full", "amd_fidelityfx_upscaler_dx12.dll"}}, {.sr = PUSHCORE_SR_METHOD_FSR}, kBytes, 0, 0, 0, 0, false, hlxFull},
};
inline const Known* known(std::string_view part, std::string_view id) {
    for (const Known& k : kKnown) if (part == k.part && id == k.id) return &k;
    return nullptr;
}
// The one method this process scores on a card it is not meant for: "<part>/<method>[:<level>]", which only our test program gives (PushCoreApi.testOptions, pushcore_gpu_harness --score).
// Without it every method stays with its cards; a method without a word about cards needs none, so it cannot be named here.
struct Score { const Known* method = nullptr; uint32_t level = 0; };
inline Score scoreOf(std::string_view text) {
    const size_t dot = text.find(':'), slash = text.find('/');
    const Known* k = slash < dot ? known(text.substr(0, slash), text.substr(slash + 1, dot == text.npos ? dot : dot - slash - 1)) : nullptr;
    Score s{k && k->meant ? k : nullptr, k ? k->quality : 0};
    if (dot != text.npos && std::from_chars(text.data() + dot + 1, text.data() + text.size(), s.level).ptr != text.data() + text.size()) s.method = nullptr;
    return s;
}
inline Score gScore;   // set by testOptions alone
inline bool runsOn(const Known& k, uint32_t vendor, uint32_t family, const Score& s = gScore) { return !k.meant || k.meant(vendor, family) || s.method == &k; }
inline bool runsOn(const char* part, const char* id, uint32_t vendor, uint32_t family) { const Known* k = known(part, id); return k && runsOn(*k, vendor, family); }
inline int hlxFsr4(uint32_t vendor, uint32_t family) {   // which HLX network: 2 Full, 1 Lite, 0 none
    return runsOn(kOwnPart, "helix.fsr4full", vendor, family) ? 2 : runsOn(kOwnPart, "helix.fsr4lite", vendor, family) ? 1 : 0;
}
// a method of the core's own by its name; one the table lacks does not compile
consteval const char* own(std::string_view method) {
    for (const Known& k : kKnown) if (k.files == Files::Core && method == k.id) return k.id;
    throw "kKnown has no such method";
}
// does this method run on that file of a maker's part: the one its record names, and of several makers' the one the core loads
inline bool uses(const Known& k, const std::filesystem::path& recorded, const std::filesystem::path& runtimeDir) { std::error_code e; return !recorded.empty() && (!k.loads || std::filesystem::equivalent(recorded, k.loads(runtimeDir), e)); }
// whose file it runs on, asked while it runs: the maker's part whose recorded program file is loaded here. "" = it cannot be told (no record names it, a model, another process);
// nothing = not one of theirs (the graphics driver has files of the same name)
inline std::optional<std::string> madeBy(const Known& k) {
    bool asked = false;
    if (!k.ask.worker) for (const Opens& o : k.opens) {
        const auto at = o.part && std::string_view(o.file).ends_with(".dll") ? installed::FileOf(o.part, o.file) : std::filesystem::path();
        if (at.empty()) continue;
        if (GetModuleHandleW(at.lexically_normal().c_str())) return o.part;
        asked = true;
    }
    if (k.loads && GetModuleHandleW(k.loads(veyra::runtime::localRuntimeDirectory()).lexically_normal().c_str())) return "";
    return asked ? std::nullopt : std::optional<std::string>("");
}
inline std::filesystem::path folderOf(Files f, const std::filesystem::path& runtimeDir) {
    return f == Files::FidelityFx ? amd::fidelityFxFolder() : f == Files::AmdNr ? (runtimeDir / L".." / L"amd-nr").lexically_normal()
         : f == Files::AmdNrRdna3 ? (runtimeDir / L".." / L"amd-nr-rdna3").lexically_normal() : runtimeDir;
}
// why this install cannot use it, the part first, then its maker's files; empty = it can
inline std::string whyNot(const char* part, const char* id, const std::filesystem::path& runtimeDir, const On* on = nullptr) {
    const Known* k = known(part, id);
    return whyNot(on ? method(part, id, *on) : method(part, id), k ? folderOf(k->files, runtimeDir) : runtimeDir);
}
// NGX starts only with the identity file that an install keeps beside the runtime's folder: why it cannot here; empty = the file is there
inline std::filesystem::path ngxFile(const std::filesystem::path& runtimeDir) { return runtimeDir / L".." / L"config" / L"ngx-local.json"; }
inline std::string ngxMissing(const std::filesystem::path& runtimeDir) {
    std::error_code e; return std::filesystem::is_regular_file(ngxFile(runtimeDir), e) ? "" : "runtime\\config\\ngx-local.json is missing";
}
// what stands on NGX on a card of this family, as capability bits: none but on NVIDIA's (AMD's Neural Rendering and ZLUDA's RTX VSR bring files of their own)
inline uint32_t ngxCaps(uint32_t family) {
    uint32_t bits = 0;
    if (pm::NvidiaRuntimes(family)) for (const Known& k : kKnown) if (k.ask.ngx) for (const Opens& o : k.opens) if (o.part) bits |= 1u << o.cap;
    return bits;
}

}  // namespace pushmpc::parts
