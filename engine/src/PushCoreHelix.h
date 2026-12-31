#pragma once
// PushMPC: HelixSR (github.com/lonewolf0622/HelixSR, release 3.4.1, HelixSR Freeware License; community work, not
// affiliated with NVIDIA or AMD). Setup fetches it on the user's PC; the install record names its files and version, so a newer one needs no new core. It keeps
// only what pushcore uses, under <runtime_local>\community\helixsr\:
//   anr\nvngx_dlssg.dll, anr\helixsr.ini   HelixSR frame generation (FidelityFX frame interpolation + HelixSR's own work,
//                                          2x-6x) behind the DLSS-G (NGX) provider interface; PushFPS drives it as a direct
//                                          provider (FrameGenerationBackend::Anr), no NVIDIA driver involved
//   fsr4-full\amd_fidelityfx_upscaler_dx12.dll, hlx_fsr4.ini   HLX FSR 4 Full: AMD's FSR 4.1.2 network (MIT) as compute
//                                          shaders, for RX 5000; behind the FidelityFX upscaler API
//   fsr4\amd_fidelityfx_upscaler_dx12.dll  HLX FSR 4 (the Lite network; GTX 16 / GTX 10 paths)
//   LICENSE, THIRD_PARTY_NOTICES.md, SOURCE.md
// Setup also copies AMD's pinned FidelityFX loader next to each HLX FSR 4 DLL (PushFPS's FSR upscaler loads the loader and
// the provider from one folder, PmOpen.runtimeDir). HLX DLSS (NVIDIA's DLSS network rebuilt from NVIDIA's DLL on the PC)
// is NOT used: PushMPC does not copy or convert NVIDIA's models.
// Nothing here is disassembled or modified (the licence forbids it): pushcore uses the two public interfaces only.
#include "engine/src/installed_parts.h"

namespace pmhelix {
constexpr const char* kFg = "helixsr-fg", * kFsr4Full = "helixsr-fsr4full", * kFsr4Lite = "helixsr-fsr4lite";   // the parts (schema/components.json)
// the folder PushFPS's provider starts from (it loads anr\nvngx_dlssg.dll below it), and the one an HLX FSR 4 lies in with AMD's loader; empty = not recorded
inline std::filesystem::path FgRoot() { return pushmpc::installed::FileOf(kFg, "nvngx_dlssg.dll").parent_path().parent_path(); }
inline std::filesystem::path Fsr4Dir(const char* part) { return pushmpc::installed::FileOf(part, "amd_fidelityfx_upscaler_dx12.dll").parent_path(); }
}  // namespace pmhelix
