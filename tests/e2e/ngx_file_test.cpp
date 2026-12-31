// module ngx_file of egress_contract_test: the real core beside this program, opened as a host opens it, on two installs that differ in NVIDIA's identity file alone (the makers' files are
// stand-ins by name: none is loaded). Without it the table of capabilities leaves out what runs on NGX and names the file, and an upscaler asked for past the table is passed over before a start.
// The rows need an NVIDIA RTX card.
#include "../contract/logic_test.h"
#include "engine/src/part_methods.h"
#include "tests/support/real_core.h"
#include "pushmpc/pm_data_root.h"
#include <dxgi1_4.h>
#include <filesystem>
#include <fstream>
#include <wrl/client.h>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

LOGIC_MODULE(ngx_file)
{
    if (!logic_test::Option("part").empty()) return logic_test::Skip(lt_counts_, "the core is not in this build");
    RealCore real; const PushCoreApi& core = real.api; if (!real.why.empty()) { CHECK_MSG(false, "%s", real.why.c_str()); return; }
    const auto install = [](const wchar_t* name, bool file) {
        const fs::path root = fs::path(pm::DataPath(L"ngxfile")) / name, rt = root / L"runtime" / L"experimental"; fs::create_directories(rt); fs::create_directories(root / L"runtime" / L"config");
        for (const wchar_t* f : {L"nvngx_vsr.dll", L"nvngx_truehdr.dll", L"nvngx_dlss.dll", L"nvngx_dlssg.dll"}) std::ofstream(rt / f).put(' ');
        if (file) std::ofstream(root / L"runtime" / L"config" / L"ngx-local.json") << "{}";
        return root; };
    const auto table = [&](const fs::path& root) { PushCoreCaps c = pmSized<PushCoreCaps>(); core.capabilities(0, root.c_str(), &c); return c; };
    const fs::path away = install(L"away", false);
    const PushCoreCaps with = table(install(L"there", true)), without = table(away);
    if (!pm::Rtx(with.family)) return logic_test::Skip(lt_counts_, "NVIDIA's identity file: no NVIDIA RTX card here", 4);
    const uint32_t ngx = pushmpc::parts::ngxCaps(with.family), three = 1u << PUSHCORE_CAP_RTX_VSR | 1u << PUSHCORE_CAP_DLSS_SR | 1u << PUSHCORE_CAP_RTX_HDR;
    CHECK_MSG((with.available & three) == three, "the stand-ins do not count as an install: available %u", with.available);
    CHECK_MSG(without.available == (with.available & ~ngx), "file away: available %u, with it %u, on NGX %u", without.available, with.available, ngx);
    std::string named; for (uint32_t b = 0; b < PUSHCORE_CAP_COUNT; ++b) if (with.available & ngx & 1u << b) named += std::string(without.reason[b]) == "runtime\\config\\ngx-local.json is missing" ? "" : std::to_string(b) + ": " + without.reason[b] + "; ";
    CHECK_EQ(named, std::string());

    ComPtr<IDXGIFactory4> factory; ComPtr<IDXGIAdapter1> card; ComPtr<ID3D11Device> device;
    const LUID luid{DWORD(with.adapterLuid), LONG(with.adapterLuid >> 32)};
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&card))) ||
        FAILED(D3D11CreateDevice(card.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)))
        { CHECK_MSG(false, "no D3D11 device on the RTX card"); return; }
    real.s.sr = 1; real.s.srQuality = 4; real.s.srTarget = PUSHCORE_SR_TARGET_4K; real.s.srMethod = PUSHCORE_SR_METHOD_RTX;
    std::string error; PushCore* const film = real.open(device.Get(), away, error);
    if (!film) { CHECK_MSG(false, "the film does not play with the file away: %s", error.c_str()); return; }
    PushCoreStats st = pmSized<PushCoreStats>(); core.stats(film, &st); const std::string note = st.fgNote; core.close(film);
    CHECK_MSG(note.starts_with("RTX VSR not used: runtime\\config\\ngx-local.json is missing; "), "the upscaler's word: %s", note.c_str());
}
