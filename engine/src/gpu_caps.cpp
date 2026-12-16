// gpu_caps.cpp: the GPU capability unit of the core (gpu_caps.h): pushcore_capabilities, the rules it and the open read (the
// community-unlock decisions, the file probes) and the vendor self-tests registered here (ZludaVsr, the anime upscaler).
// Moved whole from PushCoreGpu.cpp (e14); it reads no instance of the core.
#include "../../base/env.h"   // the one environment reader
#include "engine/src/gpu_caps.h"
#include "engine/src/part_methods.h"
#include "engine/src/PushCoreAnimeSr.h"
#include "engine/src/PushCoreDlssgPort.h"
#include "engine/src/PushCoreHelix.h"
#include "engine/src/PushCoreSelfTest.h"
#include "engine/src/PushCoreXess.h"
#include "engine/src/PushCoreZludaVsr.h"
#include "pushmpc/method_host.h"
#include "engine/src/installed_parts.h"
#include "veyra/ngx/DlssgLite.h"
#include "veyra/ngx/NvOfSession.h"
#include "veyra/pipeline/AmdNrProvider.h"
#include "veyra/pipeline/Rdna3NrBackend.h"
#include "veyra/pipeline/VfgAmdDmlBackend.h"
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/VfxSrBackend.h"
#include "veyra/pushflow/PushFlowBackend.h"
#include "veyra/RuntimePaths.h"
#include "veyra/Log.h"
#include "../../logic/auto/caps.h"   // the GPU family table: the one place vendor ids are read (FamilyOf)
#include "../../logic/settings/stored.h"
#include <cstdio>
#include <format>

namespace pushmpc::core {

// ---- GPU family and capabilities (pushcore_capabilities, the open's normalisation) -------------------------------
bool fileExists(const std::filesystem::path& p) { std::error_code ec; return std::filesystem::is_regular_file(p, ec); }
std::filesystem::path system32() { wchar_t s[MAX_PATH]{}; GetSystemDirectoryW(s, MAX_PATH); return s; }

// The user-mode driver version of the adapter ("32.0.15.9140"), the key of the self-test cache (pushmpc/unlocks.h)
std::wstring driverVersionOf(const LUID& luid) {
    ComPtr<IDXGIFactory4> f;
    ComPtr<IDXGIAdapter> a;
    LARGE_INTEGER v{};
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f))) || FAILED(f->EnumAdapterByLuid(luid, IID_PPV_ARGS(&a))) ||
        FAILED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v))) return L"unknown";
    return std::format(L"{}.{}.{}.{}", HIWORD(v.HighPart), LOWORD(v.HighPart), HIWORD(v.LowPart), LOWORD(v.LowPart));
}
// T5b unlock: RTX VSR on GTX 16 (TU116 / TU117, compute capability 7.5: nvngx_vsr ships complete sm_75 kernels; the only
// gate is NGX's feature table). Eligible when the files are there; on only after its self-test passed on this adapter
// and driver (tests\gtx16-vsr-manual.ps1 runs engine\tools\vsr_gate_probe and records the result), or forced on.
// Off switch PUSHMPC_DISABLE_GTX16VSR=1 / Unlocks\Gtx16Vsr = 0. The decision goes to the log and to reason[RTX_VSR].
static pmu::UnlockDecision gtx16VsrDecision(const DXGI_ADAPTER_DESC1& d, bool files) {
    std::wstring src;
    const pmu::UnlockMode mode = pmu::ReadUnlockMode(pmu::Unlock::Gtx16Vsr, &src);
    const pmu::SelfTest t = pmu::ReadSelfTest(pmu::Unlock::Gtx16Vsr, pmu::SelfTestKey(d.VendorId, d.DeviceId, driverVersionOf(d.AdapterLuid)));
    return pmu::DecideUnlock(pmu::Unlock::Gtx16Vsr, mode, files, L"nvngx_vsr.dll is not installed", t, false, src);
}
static pmu::SelfTest readSelfTest(pmu::Unlock u, const std::wstring& key) {   // logs the one-time clear of a pre-12-08 crash FAIL
    const pmu::SelfTest t = pmu::ReadSelfTest(u, key);
    if (t.retest) veyra::log::info("pushcore", std::format("self-test {}: an earlier \"did not finish\" failure was cleared (before 12-08 two graphs of one player read as a crash): it runs again", pm::stored::Bytes(pmu::UnlockName(u))));
    return t;
}
// DLSS-G through the community port (unlock TuringDlssg / AmpereDlssg): NVIDIA's DLSS-G runtime 310.9.16 with the port's
// SM75 / SM86 kernels (PushCoreDlssgPort.h; Setup fetches the port pinned). Eligible when the pinned files are there;
// Auto tries it once on a new adapter + driver (the first DLSS-G open on the port is the self-test: the port installs,
// NGX reports frame generation, the graph starts and delivers valid generated frames) and keeps it on only after that
// passed. Off switch PUSHMPC_DISABLE_TURINGDLSSG=1 / PUSHMPC_DISABLE_AMPEREDLSSG=1 or Unlocks\<Name> = 0.
// The port's self-test key: card + driver + the port's version (the install record's), so a result from another port
// version is not reused (the new version tests again; the decision's why says so)
std::wstring portVersionW() { return pm::stored::Wide(installed::Version(pmport::kPortPart)); }
std::wstring portSelfTestKey(uint32_t vendor, uint32_t device, const LUID& luid) {
    return pmu::PortSelfTestKey(pmu::SelfTestKey(vendor, device, driverVersionOf(luid)), portVersionW());
}
pmu::UnlockDecision portDlssgDecision(pmu::Unlock u, uint32_t vendor, uint32_t device, const LUID& luid, bool files) {
    std::wstring src;
    const pmu::UnlockMode mode = pmu::ReadUnlockMode(u, &src);
    const pmu::SelfTest t = readSelfTest(u, portSelfTestKey(vendor, device, luid));
    pmu::UnlockDecision d = pmu::DecideUnlock(u, mode, files, L"the community DLSS-G port is not installed (Setup fetches it on RTX 20, GTX 16 and RTX 30 cards)", t, false, src);
    const std::wstring drop = pmu::PortSelfTestDropWhy(t, pmu::SelfTestKey(vendor, device, driverVersionOf(luid)), portVersionW());
    if (!drop.empty() && files && mode != pmu::UnlockMode::Off) d.why += L"; " + drop;
    return d;
}
// HelixSR (PushCoreHelix.h). Its frame generation: on GPUs without DLSS-G / VFG (GTX, Radeon, Intel, other hardware);
// HLX FSR 4 as the FSR upscaler: RX 5000 and older Radeons (Full network), GTX 16 / GTX 10 (Lite), where AMD's DLL only has FSR 3.1.
// Both are unproven on these cards by their author ("expected"), so each runs only after its self-test on this adapter
// + driver (unlocks HelixFg / HlxFsr4; off: PUSHMPC_DISABLE_HELIXFG=1 / PUSHMPC_DISABLE_HLXFSR4=1 or Unlocks\<Name> = 0).
bool helixFgGpu(uint32_t vendor, uint32_t fam) {
    return pm::HardwareGpu(vendor) && pm::FamilyRow(fam).hlxFg;   // schema/gpu.json hlxFg (the catalogue's helixsr-fg row reads it too)
}
const char* hlxFsr4Part(int kind) { return kind == 2 ? pmhelix::kFsr4Full : pmhelix::kFsr4Lite; }
pmu::UnlockDecision communityDecision(pmu::Unlock u, uint32_t vendor, uint32_t device, const LUID& luid, bool files, const wchar_t* notInstalled) {
    std::wstring src;
    const pmu::UnlockMode mode = pmu::ReadUnlockMode(u, &src);
    const pmu::SelfTest t = readSelfTest(u, pmu::SelfTestKey(vendor, device, driverVersionOf(luid)));
    return pmu::DecideUnlock(u, mode, files, notInstalled, t, false, src);
}
// P643: TEST ONLY switch PUSHMPC_TEST_DMLVFG_ANY=1 (the engine reads the same one): DirectML VFG on an NVIDIA adapter too,
// to prove the backend on a card here. Read in this one place; unset = no change. Logged once when active.
bool dmlVfgTestAny() {
    static const bool on = [] {
        wchar_t v[4] = {};
        const bool set = pm_env_w(L"PUSHMPC_TEST_DMLVFG_ANY", v, 4) == 1 && v[0] == L'1';
        if (set) veyra::log::info("pushcore", "PUSHMPC_TEST_DMLVFG_ANY=1: DirectML VFG allowed on NVIDIA adapters (TEST ONLY)");
        return set;
    }();
    return on;
}
// P633: DirectML VFG on a non-NVIDIA adapter (pushmpc/dmlvfg_caps.h): the engine's own file probes + the unlock decision;
// P832: also on NVIDIA without native VFG (RTX 20, GTX; family = PUSHCORE_FAMILY_*)
pushmpc::dmlvfg::Decision dmlVfgDecide(uint32_t realVendor, uint32_t device, const LUID& luid, const std::wstring& rt, uint32_t family) {
    // P643: under the test switch an NVIDIA adapter is decided as a non-NVIDIA one (the self-test key keeps the real ids)
    const uint32_t vendor = (realVendor == 0x10DE && dmlVfgTestAny()) ? 0x1002u : realVendor;
    pushmpc::dmlvfg::Files f;
    PmOpen asked = parts::openOf(nullptr, nullptr);
    asked.runtimeDir = rt.c_str(); asked.quality = parts::known("core-dml", "nvidia.vfg")->quality;
    const uint32_t has = parts::probed(parts::method("core-dml", "nvidia.vfg"), asked).flags;
    f.compiledIn = has & PM_PROBE_BUILT; f.dmlOrt = has & PM_PROBE_RUNTIME; f.modelDll = has & PM_PROBE_MODEL; f.shaders = has & PM_PROBE_SHADERS;
    const bool files = f.compiledIn && f.dmlOrt && f.modelDll && f.shaders;
    const bool off = pmu::ReadUnlockMode(pmu::Unlock::DmlVfg) == pmu::UnlockMode::Off;
    bool allows = false;
    const bool nativeVfg = pm::NativeVfg(family) && !dmlVfgTestAny();
    if (!nativeVfg && !off && files) {
        const pmu::UnlockDecision u = communityDecision(pmu::Unlock::DmlVfg, realVendor, device, luid, true, L"DirectML VFG is not installed");
        allows = u.on || u.runSelfTest;
    }
    return pushmpc::dmlvfg::Decide(vendor, false, f, off, allows, nativeVfg);
}
static pushmpc::dmlvfg::Decision dmlVfgDecide(const DXGI_ADAPTER_DESC1& d, const std::wstring& rt) {
    return dmlVfgDecide(d.VendorId, d.DeviceId, d.AdapterLuid, rt, pm::FamilyOf(d.VendorId, d.Description));
}
NvFlowFact nvidiaFlowFact(uint32_t vendor, uint32_t device, uint32_t family, const std::wstring& name) {
    return { pmu::HasNvofa(vendor, device, pm::Rtx(family), name), pmu::ReadUnlockMode(pmu::Unlock::NvofWarp) == pmu::UnlockMode::Off,
             veyra::ngx::NvOfSession::builtWithSdk() };
}

// DLSS SR's one availability rule (the capability row and the stream's fallback): "" = it runs, else what is missing
const char* dlssSrMissing(bool rtxCard, const std::filesystem::path& runtimeDir) { return !rtxCard ? "needs an NVIDIA RTX card" : fileExists(runtimeDir / L"nvngx_dlss.dll") ? "" : "nvngx_dlss.dll is not installed"; }
// the parts whose files a method runs on (schema/components.json), with a file that the part's record names
struct PartOf { uint32_t cap; const char* part, * file; };
static constexpr PartOf kPartOf[] = {
    { PUSHCORE_CAP_VFG, "nvidia-vfx", "nvVFXVideoFrameGeneration.dll" }, { PUSHCORE_CAP_VFG, "nvidia-vfg-model", "nvVFXVideoFrameGeneration.dll" },
    { PUSHCORE_CAP_VSR_FAMILIES, "nvidia-vfx", "nvVFXVideoSuperRes.dll" },
    { PUSHCORE_CAP_RTX_VSR, "nvidia-rtx-video", "nvngx_vsr.dll" }, { PUSHCORE_CAP_RTX_VSR, "zluda-vsr", "nvngx_vsr.dll" }, { PUSHCORE_CAP_RTX_HDR, "nvidia-rtx-video", "nvngx_truehdr.dll" },
    { PUSHCORE_CAP_DLSS_SR, "nvidia-dlss", "nvngx_dlss.dll" }, { PUSHCORE_CAP_DLSSG, "nvidia-dlssg", "nvngx_dlssg.dll" }, { PUSHCORE_CAP_DLSSG_LITE, "nvidia-dlssg", "nvngx_dlssg.dll" },
    { PUSHCORE_CAP_PUSHFLOW, "pushflow", "pushflow-fast.onnx" },
    { PUSHCORE_CAP_NVOF_FG, "amd-fidelityfx", "amd_fidelityfx_framegeneration_dx12.dll" }, { PUSHCORE_CAP_FSR_FG, "amd-fidelityfx", "amd_fidelityfx_framegeneration_dx12.dll" },
    { PUSHCORE_CAP_FSR4_FG, "amd-fidelityfx", "amd_fidelityfx_framegeneration_dx12.dll" }, { PUSHCORE_CAP_FSR_SR, "amd-fidelityfx", "amd_fidelityfx_upscaler_dx12.dll" },
    { PUSHCORE_CAP_NR, "nr-nvidia", "nvngx_dlssnr.dll" }, { PUSHCORE_CAP_NR, "nr-nvidia-original", "nvngx_dlssnr.dll" },
    { PUSHCORE_CAP_NR, "nr-rx9000", "LmxxfNrRuntime.dll" }, { PUSHCORE_CAP_NR, "nr-rx7000", "veyra_amd_nr_worker.exe" },
};
// a method whose part is here but may not be used now (its files are being exchanged, are not the record's, or failed here) leaves the list, with the reason;
// another part that brings the method keeps it. A part without a record is judged by its files alone (above), as a folder without records is
static void leaveOutParts(PushCoreCaps& c) {
    for (uint32_t bit = 0; bit < PUSHCORE_CAP_COUNT; bit++) {
        if (!(c.available & (1u << bit))) continue;
        std::string why;
        for (const PartOf& p : kPartOf) {
            if (p.cap != bit || installed::FileOf(p.part, p.file).empty()) continue;
            const pm::components::Verdict v = installed::Whole(p.part, installed::Look::Sizes);
            if (v) { why.clear(); break; }
            why = std::string(p.part) + ": " + v.why;
        }
        if (why.empty()) continue;
        c.available &= ~(1u << bit);
        std::snprintf(c.reason[bit], sizeof(c.reason[bit]), "%s", why.c_str());
        veyra::log::info("pushcore", why);
    }
}
static void fillCaps(const DXGI_ADAPTER_DESC1& d, const std::filesystem::path& runtimeDir, PushCoreCaps& c) {
    const std::wstring name = d.Description;
    const uint32_t v = d.VendorId, fam = pm::FamilyOf(v, name);
    c.vendorId = v; c.deviceId = d.DeviceId; c.family = fam;
    c.adapterLuid = (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart;
    c.dedicatedVideoMemory = d.DedicatedVideoMemory;
    { const std::string n = pm::stored::Bytes(name); std::snprintf(c.adapter, sizeof(c.adapter), "%s", n.c_str()); }
    const std::filesystem::path data = veyra::runtime::localDataDirectory();
    const auto whyNot = [&](const char* part, const char* method) { return pushmpc::parts::whyNot(part, method, runtimeDir); };   // of a method of an engine part
    const std::string fsrFgWhy = whyNot("core-amd", "amd.fsrfg"), fsrWhy = whyNot("core-amd", "amd.fsr"), frcWhy = whyNot("core-amd", "amd.frc");
    const bool nvidia = pm::NvidiaRuntimes(fam), rtx = pm::Rtx(fam), amd = pm::AmdRuntimes(fam), vfgHw = pm::NativeVfg(fam);
    auto set = [&](uint32_t bit, bool hardware, bool files, const char* needHw, const char* needFiles) {
        if (hardware) c.hardware |= 1u << bit;
        if (hardware && files) { c.available |= 1u << bit; c.reason[bit][0] = 0; return; }
        std::snprintf(c.reason[bit], sizeof(c.reason[bit]), "%s", !hardware ? needHw : needFiles);
    };
    const std::wstring rt = runtimeDir.wstring();
    // T5b: NVOF frame generation (FSR 3.1 interpolation on NVIDIA's optical flow, nvidiaFlowFact) + the FidelityFX files
    {
        const NvFlowFact nf = nvidiaFlowFact(v, d.DeviceId, fam, name);
        set(PUSHCORE_CAP_NVOF_FG, nf.nvofa && !nf.off, fsrFgWhy.empty() && nf.sdk,
            nf.off ? "switched off (PUSHMPC_DISABLE_NVOFWARP / Unlocks NvofWarp = 0)" : "needs NVIDIA's optical-flow hardware (Turing except GTX 1650 / TU117, or newer)",
            !fsrFgWhy.empty() ? fsrFgWhy.c_str() : "this pushcore was built without NVIDIA Optical Flow support");
    }
    // G10: Intel XeSS frame generation and super resolution (PushCoreXessCaps.cpp: Intel GPU or the files installed, the
    // pinned Intel-signed files, the unlocks XessFg / XessSr behind their self-tests, run here once per adapter + driver)
    {
        const pushmpc::xess::XessCaps xc = pushmpc::xess::capabilities(d, driverVersionOf(d.AdapterLuid), true);
        set(PUSHCORE_CAP_XEFG, xc.fgHw, xc.fgOn, xc.fgWhy.c_str(), xc.fgWhy.c_str());
        set(PUSHCORE_CAP_XESS_SR, xc.srHw, xc.srOn, xc.srWhy.c_str(), xc.srWhy.c_str());
        if (xc.srOn && xc.srMs4k > 0) std::snprintf(c.reason[PUSHCORE_CAP_XESS_SR], sizeof(c.reason[0]), "ms4k=%.2f", xc.srMs4k);
        if (xc.fgOn && xc.fgMs4k > 0) std::snprintf(c.reason[PUSHCORE_CAP_XEFG], sizeof(c.reason[0]), "ms4k=%.2f", xc.fgMs4k);
    }
    if (vfgHw) {
        const std::string why = whyNot("core-nvidia-vfx", "nvidia.vfg");
        set(PUSHCORE_CAP_VFG, vfgHw, why.empty(), "needs an NVIDIA RTX 30, 40 or 50 card", why.c_str());
    } else {
        // P633: AMD, Intel and other GPUs (P832: and NVIDIA RTX 20 / GTX, no native VFG): VFG through the engine's DirectML backend (AmdVfg, runtime\amd-vfg), Experimental
        // behind its self-test (unlock DmlVfg: the first VFG graph on this adapter + driver; a failure falls back to the next
        // method and turns it off until a new driver; off switch PUSHMPC_DISABLE_DMLVFG=1 / Unlocks\DmlVfg = 0)
        const pushmpc::dmlvfg::Decision dv = dmlVfgDecide(d, rt);
        const std::string& part = pushmpc::parts::method("core-dml", "nvidia.vfg").why;
        set(PUSHCORE_CAP_VFG, dv.hardware, dv.available, dv.reason, part.empty() ? dv.reason : part.c_str());
        if (dv.route) veyra::log::info("pushcore", std::format("unlock DmlVfg: {}", dv.available ? "available (Experimental)" : c.reason[PUSHCORE_CAP_VFG]));
    }
    const pmu::Unlock port = pmu::DlssgPortUnlock(v, d.DeviceId, fam);   // the community DLSS-G port's unlock here (schema/gpu.json)
    if (port == pmu::Unlock::TuringDlssg) {
        // RTX 20 / GTX 16: the community port (unlock TuringDlssg); available while its self-test is pending (the first DLSS-G
        // open runs it; a failure falls back to the next method and turns it off for this adapter + driver) or passed
        const bool files = pmport::PortFilesPresent(runtimeDir);
        const pmu::UnlockDecision u = portDlssgDecision(pmu::Unlock::TuringDlssg, v, d.DeviceId, d.AdapterLuid, files);
        const std::string why = pm::stored::Bytes(u.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        const bool off = pmu::ReadUnlockMode(pmu::Unlock::TuringDlssg) == pmu::UnlockMode::Off;
        set(PUSHCORE_CAP_DLSSG, !off, files && (u.on || u.runSelfTest), why.c_str(),
            files ? why.c_str() : "the community DLSS-G port is not installed (Setup fetches it on RTX 20 and GTX 16 cards)");
    } else {
        // RTX 30: Transfusion's runtime, or the community port (unlock AmpereDlssg) when only that is installed
        const bool portOnly = port == pmu::Unlock::AmpereDlssg && pmport::PortFilesPresent(runtimeDir)
                           && pmu::ReadUnlockMode(pmu::Unlock::AmpereDlssg) != pmu::UnlockMode::Off;
        set(PUSHCORE_CAP_DLSSG, nvidia && rtx, fileExists(runtimeDir / L"nvngx_dlssg.dll") || portOnly, "needs an NVIDIA RTX 20, 30, 40 or 50 card",
            "the DLSS-G files are not installed (nvngx_dlssg.dll)");
    }
    if (nvidia && port == pmu::Unlock::AmpereDlssg) {
        // RTX 30: FG Lite is the community port's DLSS-G preset C (unlock AmpereDlssg); offered once the port's self-test
        // passed on this card + driver (Auto's FG Lite tier then runs on the port, pmu::ChooseDlssgRoute)
        const bool files = pmport::PortFilesPresent(runtimeDir);
        const pmu::UnlockDecision u = portDlssgDecision(pmu::Unlock::AmpereDlssg, v, d.DeviceId, d.AdapterLuid, files);
        const std::string why = pm::stored::Bytes(u.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        set(PUSHCORE_CAP_DLSSG_LITE, pmu::ReadUnlockMode(pmu::Unlock::AmpereDlssg) != pmu::UnlockMode::Off, files && u.on, why.c_str(),
            files ? "RTX 30: FG Lite runs on the community DLSS-G port once its self-test passed (the first DLSS-G videos run it)"
                  : "RTX 30: FG Lite needs the community DLSS-G port (Setup fetches it on RTX 30 cards)");
    } else {
        set(PUSHCORE_CAP_DLSSG_LITE, nvidia && fam == PUSHCORE_FAMILY_RTX50, veyra::ngx::dlssgLiteRuntimePresent(runtimeDir),
            "DLSS-G performance mode runs on RTX 50 (and RTX 30 through the community port)", "the DLSS-G Lite runtime is not installed (dlssg-lite)");
    }
    {   // HelixSR (community): frame generation and HLX FSR 4, each available while its self-test is pending or passed
        const bool fgHw = helixFgGpu(v, fam);
        const bool fgFiles = bool(installed::Whole(pmhelix::kFg, installed::Look::Sizes));
        const pmu::UnlockDecision uf = communityDecision(pmu::Unlock::HelixFg, v, d.DeviceId, d.AdapterLuid, fgFiles, L"HelixSR is not installed (Setup fetches it)");
        const std::string wf = pm::stored::Bytes(uf.why);
        set(PUSHCORE_CAP_HELIX_FG, fgHw, fgFiles && (uf.on || uf.runSelfTest), "RTX cards run DLSS-G / VFG instead", fgFiles ? wf.c_str() : "HelixSR is not installed (Setup fetches it)");
        const int hk = pm::HlxFsr4Of(fam);   // which HLX network the family tries (schema/gpu.json); the self-test decides
        const bool srFiles = hk && installed::Whole(hlxFsr4Part(hk), installed::Look::Sizes);
        const pmu::UnlockDecision us = communityDecision(pmu::Unlock::HlxFsr4, v, d.DeviceId, d.AdapterLuid, srFiles, L"HLX FSR 4 is not installed (Setup fetches it)");
        const std::string ws = pm::stored::Bytes(us.why);
        set(PUSHCORE_CAP_HLX_FSR4, hk != 0, srFiles && (us.on || us.runSelfTest), "only for RX 5000, older Radeon and GTX cards (others have AMD's FSR 4, RTX VSR or XeSS)",
            srFiles ? ws.c_str() : "HLX FSR 4 is not installed (Setup fetches it)");
        if (fgHw || hk) veyra::log::info("pushcore", std::format("unlock {}; unlock {}", wf, ws));
    }
    const std::string flowWhy = whyNot("core-pushflow", "push.flow"), vsrStyleWhy = whyNot("core-nvidia-vfx", "nvidia.vsr");
    set(PUSHCORE_CAP_PUSHFLOW, true, flowWhy.empty(), "", flowWhy.c_str());
    set(PUSHCORE_CAP_FSR_FG, true, fsrFgWhy.empty(), "", fsrFgWhy.c_str());
    set(PUSHCORE_CAP_FSR4_FG, amd && fam == PUSHCORE_FAMILY_RDNA4, fsrFgWhy.empty(), "FSR 4 ML frame generation needs an AMD RX 9000", fsrFgWhy.c_str());
    set(PUSHCORE_CAP_AMDFRC, amd || frcWhy.empty(), frcWhy.empty(), "needs AMD's driver (AMF runtime)", frcWhy.c_str());
    const bool vsrFiles = fileExists(runtimeDir / L"nvngx_vsr.dll");
    const bool gtx16 = nvidia && !rtx && pmu::IsGtx16(v, d.DeviceId, name);
    if (gtx16) {
        // hardware: the card can run it through the unlock (unless switched off); available: files + the unlock is on
        const pmu::UnlockDecision u = gtx16VsrDecision(d, vsrFiles);
        const std::string why = pm::stored::Bytes(u.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        const bool off = pmu::ReadUnlockMode(pmu::Unlock::Gtx16Vsr) == pmu::UnlockMode::Off;
        set(PUSHCORE_CAP_RTX_VSR, !off, vsrFiles && u.on, why.c_str(), vsrFiles ? why.c_str() : "nvngx_vsr.dll is not installed");
    } else if (amd && pmu::ZludaEligibleFamily(fam)) {
        // G11: RTX VSR on RX 7000 / 9000 through ZLUDA (unlock ZludaVsr): hardware = the family (unless switched off);
        // available = HIP + ZLUDA + nvngx_vsr.dll + the worker, and its self-test passed (or forced on). The RTX VSR
        // bit follows it, so the filter's "RTX VSR" choice and Auto pick it like on NVIDIA (pushcore runs it through
        // ZLUDA, PUSHCORE_SR_METHOD_ZLUDA_VSR); PUSHCORE_CAP_ZLUDA_VSR says which route it is.
        const auto z = pushmpc::zludaVsrState(d, fam, driverVersionOf(d.AdapterLuid), runtimeDir, moduleDirectory());
        const std::string why = pm::stored::Bytes(z.decision.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        const bool off = z.mode == pmu::UnlockMode::Off;
        const char* filesWhy = !z.elig.files ? z.elig.why.c_str() : why.c_str();
        set(PUSHCORE_CAP_ZLUDA_VSR, !off, z.elig.files && z.decision.on, off ? why.c_str() : z.elig.why.c_str(), filesWhy);
        set(PUSHCORE_CAP_RTX_VSR, !off, z.elig.files && z.decision.on, off ? why.c_str() : "RTX VSR on AMD runs through ZLUDA (RX 7000 / 9000)", filesWhy);
    } else {
        set(PUSHCORE_CAP_RTX_VSR, nvidia && rtx, vsrFiles, "needs an NVIDIA RTX card (GTX 16: unlock Gtx16Vsr after its self-test)", "nvngx_vsr.dll is not installed");
    }
    if (!(amd && pmu::ZludaEligibleFamily(fam)))
        set(PUSHCORE_CAP_ZLUDA_VSR, false, false, "RTX VSR through ZLUDA needs an AMD RX 7000 or RX 9000", "");
    set(PUSHCORE_CAP_VSR_FAMILIES, nvidia && rtx, vsrStyleWhy.empty(), "needs an NVIDIA RTX card", vsrStyleWhy.c_str());
    set(PUSHCORE_CAP_FSR_SR, true, fsrWhy.empty(), "", fsrWhy.c_str());
    const auto shaders = veyra::runtime::shaderDirectory();
    set(PUSHCORE_CAP_NIS, true, fileExists(shaders / L"NisScalerSdr.dxil") && fileExists(shaders / L"NisColor.dxil"), "", "the NIS shaders are missing");
    // anime upscalers (srMethod PMML): any DirectX 12 GPU through DirectML, TensorRT-RTX on RTX; the default model's files
    {
        const std::string miss = pushmpc::animeSrMissing(PUSHCORE_ANIME_SR_ARTCNN_C4F16, nvidia && rtx);
        set(PUSHCORE_CAP_ANIME_SR, true, miss.empty(), "", miss.c_str());
    }
    { const char* miss = dlssSrMissing(nvidia && rtx, runtimeDir); set(PUSHCORE_CAP_DLSS_SR, nvidia && rtx, !*miss, miss, miss); }
    set(PUSHCORE_CAP_RTX_HDR, nvidia && rtx, fileExists(runtimeDir / L"nvngx_truehdr.dll"), "needs an NVIDIA RTX card", "nvngx_truehdr.dll is not installed");
    // DLSS 5 Neural Rendering (NR): NVIDIA's original (RTX 50) or the community SF build (RTX 20-50); AMD: lmxxf (RX 9000) or the
    // RedDuke ZLUDA worker (RX 7000)
    if (nvidia) {
        const bool sf = fileExists(runtimeDir / L"nr-ampere" / L"nvngx_dlssnr.dll");
        const bool original = fileExists(runtimeDir / L"nr-original" / L"nvngx_dlssnr.dll");
        const bool hw = rtx;
        const bool files = sf || (original && fam == PUSHCORE_FAMILY_RTX50);
        set(PUSHCORE_CAP_NR, hw, files, "needs an NVIDIA RTX card", fam == PUSHCORE_FAMILY_RTX50 ? "no Neural Rendering runtime installed" :
            "needs the community SF Neural Rendering runtime (nr-ampere) on this card");
        std::snprintf(c.nrRuntime, sizeof(c.nrRuntime), "%s", sf ? "SF 310.9.16 (community)" : original ? "NVIDIA 310.8.0" : "");
    } else if (amd) {
        const auto provider = veyra::pipeline::amdNrProvider(v, name);
        const bool rx7000 = provider == veyra::pipeline::AmdNrProvider::RedDukeRdna3;
        const std::string why = whyNot("core-amd-nr", rx7000 ? "redduke.nr" : "lmxxf.nr");
        if (provider != veyra::pipeline::AmdNrProvider::Unsupported) std::snprintf(c.nrRuntime, sizeof(c.nrRuntime), "%s", rx7000 ? "RedDuke ZLUDA worker (RX 7000)" : "lmxxf (RX 9000)");
        set(PUSHCORE_CAP_NR, provider != veyra::pipeline::AmdNrProvider::Unsupported, why.empty(), "Neural Rendering on AMD needs an RX 7000 or RX 9000", why.c_str());
    } else {
        set(PUSHCORE_CAP_NR, false, false, "Neural Rendering needs an NVIDIA RTX or AMD RX 7000 / 9000 card", "");
    }
    // Intel video methods (PushCoreIntel.cpp): Intel VSR and VPL frame interpolation behind their self-tests (run here once
    // per adapter + driver on an Intel GPU, cached in SelfTest\IntelVsr / VplFi); when available, reason[] carries the
    // measured numbers Auto uses (the cost; VPL's default-on gate)
    {
        const pushmpc::IntelCaps ic = pushmpc::intelCaps(d, driverVersionOf(d.AdapterLuid), true);
        set(PUSHCORE_CAP_IVSR, ic.ivsrHw, ic.ivsrOn, ic.ivsrWhy.c_str(), ic.ivsrWhy.c_str());
        if (ic.ivsrOn) std::snprintf(c.reason[PUSHCORE_CAP_IVSR], sizeof(c.reason[0]), "ms4k=%.2f", ic.ivsrMs4k);
        set(PUSHCORE_CAP_VPL_FI, ic.vplHw, ic.vplOn, ic.vplWhy.c_str(), ic.vplWhy.c_str());
        if (ic.vplOn) std::snprintf(c.reason[PUSHCORE_CAP_VPL_FI], sizeof(c.reason[0]), "%s ms=%.2f psnr=%.2f maxM=%u", ic.vplGate ? "gate passed" : "candidate",
                                    ic.vplMs1080, ic.vplPsnr, ic.vplMaxMultiplier);
    }
}

// pushcore_selfTest PUSHCORE_SELFTEST_ZLUDA_VSR (G11): the ZludaVsr self-test now, waiting for it (Setup, the harness, a
// tester); the same state the capabilities and the open use
static pushmpc::selftest::Result testZludaVsr(const pushmpc::selftest::Context& ctx) {
    pushmpc::selftest::Result r;
    if (!ctx.haveAdapter) { r.verdict = "unavailable: no adapter"; return r; }
    const uint32_t fam = pm::FamilyOf(ctx.adapter.VendorId, ctx.adapter.Description);
    if (ctx.warp || !pmu::ZludaEligibleFamily(fam)) { r.verdict = "unavailable: needs an AMD RX 7000 / 9000"; return r; }
    const auto z = pushmpc::zludaVsrState(ctx.adapter, fam, driverVersionOf(ctx.adapter.AdapterLuid), veyra::runtime::localRuntimeDirectory(), moduleDirectory());
    std::string why;
    constexpr uint32_t kWaitMs = 120000;   // the wait this call always had (moved unchanged from PushCoreGpu.cpp)
    const int v = pushmpc::zludaVsrSelfTestNow(z, kWaitMs, why);
    r.pass = v == 1;
    r.verdict = v == 1 ? "pass; " + why : v == 0 ? "fail: " + why : "unavailable: " + why;
    return r;
}
const pushmpc::selftest::Registrar kZludaVsrSelfTest({PUSHCORE_SELFTEST_ZLUDA_VSR, "zludavsr", &testZludaVsr});
// pushcore_selfTest PUSHCORE_SELFTEST_ANIME_SR (256): the default anime upscaler (ArtCNN C4F16) on this adapter's backend
// (TensorRT-RTX on RTX, else DirectML / CPU), pushmpc::animeSrSelfTest
static pushmpc::selftest::Result testAnimeSr(const pushmpc::selftest::Context& ctx) {
    pushmpc::selftest::Result r;
    const bool rtx = ctx.haveAdapter && !ctx.warp && pm::Rtx(pm::FamilyOf(ctx.adapter.VendorId, ctx.adapter.Description));
    std::string why;
    const bool ok = pushmpc::animeSrSelfTest(PUSHCORE_ANIME_SR_ARTCNN_C4F16, rtx, &why);
    r.pass = ok;
    r.verdict = ok ? "pass; " + why : (pushmpc::animeSrMissing(PUSHCORE_ANIME_SR_ARTCNN_C4F16, rtx).empty() ? "fail: " : "unavailable: ") + why;
    return r;
}
const pushmpc::selftest::Registrar kAnimeSrSelfTest({PUSHCORE_SELFTEST_ANIME_SR, "animesr", &testAnimeSr});

}  // namespace pushmpc::core

using namespace pushmpc::core;

extern "C" {

int pushcore_capabilities(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreCaps* out) {
    if (!out) return PUSHCORE_ERROR;
    try {
        PushCoreCaps c{};
        c.structSize = sizeof(c);
        const std::filesystem::path root = useFolders(rootDir);
        DXGI_ADAPTER_DESC1 d{};
        if (!findAdapter(adapterLuid, d)) {
            for (auto& r : c.reason) std::snprintf(r, sizeof(r), "no DirectX 12 hardware adapter found");
            pmGive(out, &c, sizeof c);
            return PUSHCORE_ERROR;
        }
        fillCaps(d, veyra::runtime::localRuntimeDirectory(), c);
        leaveOutParts(c);
        pmGive(out, &c, sizeof c);
        return PUSHCORE_OK;
    } catch (...) { return PUSHCORE_ERROR; }
}

}  // extern "C"
