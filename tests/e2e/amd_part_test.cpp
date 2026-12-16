// amd_part: the real core-amd.dll beside the test, behind its forwarders (engine/modules/amd), on a D3D12 device of Windows' software
// adapter and without one of AMD's runtime files: what is missing is a state with a reason, and who runs in the graph's FSR slot is the
// choice of whoever builds the graph. One row per promise.
#include "../contract/logic_test.h"
#include "engine/modules/amd/upscaler.h"
#include "engine/src/start_rule.h"
#include "logic/components/installed.h"
#include "pushmpc/pm_data_root.h"
#include "veyra/gfx/FsrSrBackend.h"
#include <dxgi1_6.h>
#include <filesystem>
#include <fstream>
#include <wrl/client.h>

namespace fs = std::filesystem;
namespace pc = pm::components;
using namespace pushmpc;
using Microsoft::WRL::ComPtr;

namespace {
ComPtr<ID3D12Device> softwareDevice() {
    ComPtr<IDXGIFactory4> f; ComPtr<IDXGIAdapter> a; ComPtr<ID3D12Device> d;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumWarpAdapter(IID_PPV_ARGS(&a)))) D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d));
    return d;
}
std::string noted(const char* part, const char* method) {   // the state its note says; a failed start is for the updater and bars nothing (the module installed)
    for (const pc::NoteFile& n : pc::ReadNotes(pm::DataRoot())) if (n.note.part == part && n.note.method == method) return n.note.state;
    return {};
}
// another upscaler for the slot: it keeps what it was asked
PmOpen opened; PmStep stepped; uint32_t opens = 0, closes = 0; std::wstring folder;
int32_t probe(const PmOpen*, PmProbe*) { return PM_DONE; }
int32_t open(const PmOpen* o, void** h) { opened = *o; folder = o->runtimeDir; ++opens; *h = &opened; return PM_DONE; }
void close(void*, int32_t) { ++closes; }
int32_t recordOut(void*, const PmStep* s) { stepped = *s; return s->inWidth == 1 ? PM_FAILED : PM_DONE; }
int32_t state(void*, PmState* out) { PmState s{}; strcpy_s(s.version, "other 1"); pmGive(out, &s, sizeof s); return PM_DONE; }
const PmMethod kOther = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "other.sr", {}, {}, probe, open, close, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                         recordOut, nullptr, nullptr, state, nullptr};
}  // namespace

LOGIC_MODULE(amd_part)
{
    if (const std::string only = logic_test::Option("part"); !only.empty() && only != "core-amd") return logic_test::Skip(lt_counts_, "core-amd is not in this build");
    const ComPtr<ID3D12Device> device = softwareDevice();
    CHECK(device != nullptr);
    const fs::path none = fs::path(pm::DataPath(L"amd-none")), broken = fs::path(pm::DataPath(L"amd-broken"));
    std::error_code ec;
    fs::create_directories(none, ec); fs::create_directories(broken, ec);
    const wchar_t* const names[] = {L"amd_fidelityfx_loader_dx12.dll", L"amd_fidelityfx_upscaler_dx12.dll", L"amd_fidelityfx_framegeneration_dx12.dll", L"amdxcffx64.dll"};
    for (const wchar_t* n : names) std::ofstream(broken / n) << "not a program";

    CHECK_EQ(parts::part("core-amd").why, "");
    for (const char* id : {"amd.fsr", "amd.fsrfg", "amd.fsr4arc"}) {
        struct Row { const char* name; const fs::path& dir; ID3D12Device* device; bool files, runs; const char* why; };
        const Row rows[] = {{"no files", none, nullptr, false, false, "the FidelityFX files are not installed"}, {"the files", broken, nullptr, true, true, ""},
                            {"a card is only promised by an open", broken, device.Get(), true, false, "only an open shows"}};
        for (const Row& r : rows) {
            const std::wstring dir = r.dir.wstring();
            PmOpen o = parts::openOf(r.device, nullptr); o.runtimeDir = dir.c_str();
            PmProbe p{}; p.size = sizeof p;
            const parts::Method& m = parts::method("core-amd", id);
            CHECK_MSG(m.why.empty() && m.call.probe(&o, &p) == PM_DONE && (p.flags & PM_PROBE_BUILT) && bool(p.flags & PM_PROBE_RUNTIME) == r.files &&
                      bool(p.flags & PM_PROBE_RUNS) == r.runs && (*r.why ? std::string(p.why).starts_with(r.why) : !p.why[0]), "%s, %s: flags %u, '%s'", id, r.name, p.flags, p.why);
        }
        // files that do not load: the open says no, with a reason, and the note says failed
        const std::wstring dir = broken.wstring();
        PmOpen o = parts::openOf(device.Get(), nullptr);
        o.runtimeDir = dir.c_str(); o.width = o.height = 64; o.outWidth = o.outHeight = 128; o.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        parts::Open open("core-amd", id);
        CHECK_MSG(open.open(o) == PM_FAILED && open.why().find("did not start: ") != std::string::npos && noted("core-amd", id) == pc::kFailed, "%s: '%s'", id, open.why().c_str());
    }

    // the slot: the named upscaler gets what the graph says, an open slot keeps its own, and without a name it is AMD's again
    const parts::Part other{.id = "other", .speaks = PM_METHOD_NOW, .methods = {{"other.sr", "", kOther}}};
    veyra::gfx::FsrSrBackend slot;
    {
        const amd::UseUpscaler use({&other, "other.sr", 4, none});
        CHECK(slot.initialize(device.Get(), 64, 32, 128, 96, true) && slot.created());
        CHECK_EQ(std::string(slot.providerVersion()), "other 1");
        CHECK(opened.quality == 4 && opened.width == 64 && opened.height == 32 && opened.outWidth == 128 && opened.outHeight == 96 && (opened.flags & PM_OPEN_HDR) && folder == none.wstring());
    }
    {
        const amd::UseUpscaler use({.folder = none});
        veyra::gfx::FsrSrBackend amds;
        CHECK(!amds.initialize(device.Get(), 64, 32, 128, 96, true) && !amds.created() && opens == 1);
    }
    {   // a part whose open fails: the slot says so, and the core's rule takes the next upscaler (engine/src/start_rule.h)
        parts::Part shut = other;
        shut.methods[0].call.open = [](const PmOpen*, void**) -> int32_t { return PM_FAILED; };
        const amd::UseUpscaler use({&shut, "other.sr", 4, none});
        veyra::gfx::FsrSrBackend refused;
        CHECK(!refused.initialize(device.Get(), 64, 32, 128, 96, true) && !refused.created() && opens == 1);
        const start::Next n = start::After(start::Failed::Sr, {.sr = PUSHCORE_SR_METHOD_FSR}, 0);
        const uint32_t next = start::Upscaler(PUSHCORE_SR_METHOD_FSR, n.lost, true, [](uint32_t) { return std::string(); }, [](uint32_t, const std::string&) {});
        CHECK_EQ(start::NameOf(next), "RTX VSR");
    }
    CHECK(slot.evaluate(nullptr, nullptr, nullptr, nullptr, nullptr, 60, 30, 120, 90, true, 16.0f, 0.5f));
    CHECK(stepped.inWidth == 60 && stepped.inHeight == 30 && stepped.outWidth == 120 && stepped.outHeight == 90 && stepped.flags == PM_STEP_RESET && stepped.frameMs == 16.0f && stepped.strength == 0.5f);
    CHECK(!slot.evaluate(nullptr, nullptr, nullptr, nullptr, nullptr, 1, 1, 2, 2, false, 16.0f));
    CHECK(slot.evaluateCount() == 1 && slot.failureCount() == 1);
    slot.release();
    CHECK(!slot.created() && closes == 1 && !slot.evaluate(nullptr, nullptr, nullptr, nullptr, nullptr, 60, 30, 120, 90, true, 16.0f));
}
