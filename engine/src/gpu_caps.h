// gpu_caps.h: the GPU capability unit of the core: what this adapter can run (pushcore_capabilities) and the rules behind it, the
// community-unlock decisions and the file probes the open's method choices read too. Its pass and its self-tests stand in gpu_caps.cpp.
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/dmlvfg_caps.h"
#include "pushmpc/unlocks.h"
#include <filesystem>
#include <string>

namespace pushmpc::core {

bool fileExists(const std::filesystem::path& p);
std::filesystem::path system32();
std::wstring driverVersionOf(const LUID& luid);   // the user-mode driver version ("32.0.15.9140"), the self-test cache's key
// the community DLSS-G port: its unlock on this GPU (Count = it does not serve it), its self-test key and decision
pmu::Unlock portUnlockFor(uint32_t vendor, uint32_t device, uint32_t fam);
std::wstring portVersionW();
std::wstring portSelfTestKey(uint32_t vendor, uint32_t device, const LUID& luid);
pmu::UnlockDecision portDlssgDecision(pmu::Unlock u, uint32_t vendor, uint32_t device, const LUID& luid, bool files);
// HelixSR (PushCoreHelix.h): its frame generation's GPUs, its folders and HLX FSR 4's files (kind 1 Lite, 2 Full)
bool helixFgGpu(uint32_t vendor, uint32_t fam);
std::filesystem::path helixRoot();
std::filesystem::path hlxFsr4Dir(int kind);
bool hlxFsr4Files(int kind);
pmu::UnlockDecision communityDecision(pmu::Unlock u, uint32_t vendor, uint32_t device, const LUID& luid, bool files, const wchar_t* notInstalled);
bool dmlVfgTestAny();   // P643 TEST ONLY PUSHMPC_TEST_DMLVFG_ANY=1
pushmpc::dmlvfg::Decision dmlVfgDecide(uint32_t realVendor, uint32_t device, const LUID& luid, const std::wstring& rt, uint32_t family);
// NVIDIA optical flow on this adapter (T5b): NVOFA on the card (every Turing but TU117, Ampere and later), the NvofWarp off
// switch, a core built with the Optical Flow SDK. ONE fact for the NVOF FG capability and the motion rule's Caps.nvidiaFlow.
struct NvFlowFact { bool nvofa, off, sdk; bool usable() const { return nvofa && !off && sdk; } };
NvFlowFact nvidiaFlowFact(uint32_t vendor, uint32_t device, uint32_t family, const std::wstring& name);
// DLSS SR's one availability rule (the capability row and the stream's fallback): "" = it runs, else what is missing
const char* dlssSrMissing(bool rtxCard, const std::filesystem::path& runtimeDir);

}  // namespace pushmpc::core
