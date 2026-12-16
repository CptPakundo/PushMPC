// method_host: the base's boundary with its parts (engine/include/pushmpc/method_host.h) against a stand-in part, no device and no GPU:
// which part is used, in which number, why not, and what its start leaves behind. One row per promise; the host speaks 3, oldest 2.
#include "../contract/logic_test.h"
#include "base/utf8.h"
#include "engine/src/part_methods.h"
#include "engine/tools/warp_adapter.h"
#include "logic/components/installed.h"
#include "platform/os/file_hash.h"
#include "pushmpc/method_host.h"
#include "pushmpc/pm_data_root.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;
namespace pc = pm::components;
using namespace pushmpc::parts;

namespace {
fs::path beside(const wchar_t* file) { wchar_t p[MAX_PATH * 4]{}; GetModuleFileNameW(nullptr, p, DWORD(std::size(p))); return fs::path(p).parent_path() / file; }
fs::path systemFile(const wchar_t* file) { wchar_t p[MAX_PATH]{}; GetSystemDirectoryW(p, MAX_PATH); return fs::path(p) / file; }
pc::Note noteOf(const std::string& id) {   // as the updater reads it
    for (const pc::NoteFile& f : pc::ReadNotes(pm::DataRoot())) if (f.note.part == id && f.note.process.starts_with(std::to_string(GetCurrentProcessId()) + "-")) return f.note;
    return {};
}
std::string said(const std::string& id) { const pc::Note n = noteOf(id); return n.state + " " + n.method; }
struct Row { const char* name; const char* id; uint32_t speaks; const char* why; };   // why: what the reason says; "" = it can be used
const Row kRows[] = {
    {"the same numbers", "p-3-2", 3, ""},
    {"older by one", "p-2-1", 2, ""},
    {"newer by one", "p-4-3", 3, ""},
    {"a newer part with a longer table", "p-4-3-long", 3, ""},
    {"an older part with a shorter table", "p-2-1-short", 2, ""},
    {"too old", "p-1-1", 0, "is too old: it speaks interface 1, this engine needs 2 or newer"},
    {"too new", "p-5-4", 0, "is too new: it needs interface 4 or newer, this engine speaks 3"},
    {"broken range", "p-3-4", 0, "is broken: it names interface 3 as its newest and 4 as its oldest"},
    {"shader folder missing", "p-3-2-needs", 3, "its shader folder is missing"},
    {"a required function missing", "p-3-2-noout", 3, "it has no recordOut"},
    {"another id", "p-3-2-other", 3, "it names itself somebody"},
    {"no method", "p-3-2-none", 3, "it brings no method"},
};
// the parts this engine is built with: what their tables promise the graph, which does the transitions, and a PC without the maker's files
struct Built { const char* part; const char* id; D3D12_RESOURCE_STATES in, out; const wchar_t* const* files = nullptr; };   // files: what its probe looks for, when it needs a maker's card
const wchar_t* const kVideoEffects[] = {L"NVVideoEffects.dll", L"NVCVImage.dll", L"nvVFXVideoFrameGeneration.dll", L"nvngxruntime.dll", L"cudart64_12.dll",
                                        L"nvVFXVideoSuperRes.dll", L"nvngx_vsr.dll", nullptr};
const wchar_t* const kDirectMl[] = {L"pushflow\\DirectML.dll", L"pushflow\\onnxruntime.dll", L"vfg\\nvVFXVideoFrameGeneration.dll", nullptr};
const Built kBuilt[] = {
    {"core-pushflow", "push.flow", D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST},
    {"core-nvidia-vfx", "nvidia.vfg", D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, kVideoEffects},
    {"core-nvidia-vfx", "nvidia.vsr", D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, kVideoEffects},
    {"core-dml", "nvidia.vfg", D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kDirectMl},
    {"core-dml", "veyra.rife", D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS},
    {"core-amd-nr", "lmxxf.nr", D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST},
    {"core-amd-nr", "redduke.nr", D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST},
};
struct Start { const char* id; int32_t opens; const char* note; };   // how it ends when the method throws, or does not open
const Start kStarts[] = {{"p-3-2-throws", PM_DONE, "passed stand.in"}, {"p-3-2-shut", PM_FAILED, "failed stand.in"}};
}  // namespace

LOGIC_MODULE(method_host)
{
    const fs::path root = fs::path(pm::DataPath(L"standin"));
    const auto place = [&](const std::string& id, const fs::path& from) {
        std::error_code ec;
        fs::create_directories(root / id, ec);
        return fs::copy_file(from, root / id / (id + ".dll"), fs::copy_options::overwrite_existing, ec);
    };
    const auto why = [](const Part& p) { return find(p, "stand.in").why; };
    for (const Row& r : kRows) {
        CHECK_MSG(place(r.id, beside(L"part_standin.dll")), "%s: no stand-in beside the test", r.name);
        const Part p = load({root}, r.id, {3, 2});
        const std::string w = why(p);
        CHECK_MSG(p.speaks == r.speaks && (*r.why ? w.find(r.why) != std::string::npos : w.empty()), "%s: speaks %u, says '%s'", r.name, p.speaks, w.c_str());
    }
    CHECK_EQ(why(load({root}, "p-0-0")), "p-0-0 is not installed");
    CHECK(place("text", systemFile(L"drivers\\etc\\services")) && why(load({root}, "text")).starts_with("text cannot be loaded"));
    CHECK(place("strange", systemFile(L"version.dll")) && why(load({root}, "strange")) == "strange is not a part of this engine");
    CHECK_EQ(find(load({root}, "p-3-2", {3, 2}), "else").why, "p-3-2 does not bring else");

    // where it lies: beside the binary's folder, else in its modules folder
    const fs::path in = root / "install", core = in / "core";
    CHECK(whereOf(core, "p-3-2").root == core / "modules");
    for (const fs::path& at : {core / "modules" / "p-3-2", in / "p-3-2"}) {
        std::error_code ec;
        fs::create_directories(at, ec);
        CHECK(fs::copy_file(beside(L"part_standin.dll"), at / "p-3-2.dll", fs::copy_options::overwrite_existing, ec));
        CHECK(whereOf(core, "p-3-2").root / "p-3-2" == at);   // both there: the first one, placed last here
    }

    // an open method: what the host asks arrives, a step it lacks answers FAILED, the note follows the start
    {
        pc::State s;
        s["core"].Set(pc::Status::Installed, pc::By::Auto, ""); s["core"].version = "1.2.3";
        const fs::path dll = in / "p-3-2" / "p-3-2.dll";
        const pc::File whole{"p-3-2/p-3-2.dll", uint64_t(fs::file_size(dll)), pm::FileHash(dll), {}};
        // the install's record is asked first: what it does not answer with yes is not loaded, and says why
        const auto loaded = [&](void (*how)(pc::Record&)) {
            s["p-3-2"] = pc::Record(pc::Status::Installed, pc::By::Auto); s["p-3-2"].files = {whole};
            how(s["p-3-2"]);
            std::ofstream(pc::RecordFile(in), std::ios::binary) << pc::StateText(s);
            return load(whereOf(core, "p-3-2"), "p-3-2", {3, 2});
        };
        const auto kept = [&](const Part& p, const char* why) { CHECK_EQ(p.why, std::string("p-3-2 is not used: ") + why); CHECK(p.methods.empty() && !GetModuleHandleW(dll.c_str())); };
        kept(loaded([](pc::Record& r) { r.moving = true; }), "its files are being exchanged");
        kept(loaded([](pc::Record& r) { r.refused = {{pc::FilesId(r), "", "", "", "", "the player ended twice in a row while it was starting", "", "", {}}}; }), "the player ended twice in a row while it was starting");
        kept(loaded([](pc::Record& r) { r.files[0].sha256 = "AB"; }), "p-3-2/p-3-2.dll is not the file the record names");
        kept(loaded([](pc::Record& r) { r.Set(pc::Status::Removed, pc::By::User, ""); }), "not installed");
        Part p = loaded([](pc::Record& r) { r.refused = {{pc::FilesId(r), "", "", "", "", "the sister ended twice", "", "stand.by", {}}}; });   // another method of the part
        CHECK(p.why.empty() && why(p).empty() && noteOf(p.id).part.empty());   // loaded, offered, and the note of its loading is gone
        {   // the exchange begins between the question and the load: asked again with the DLL in hand, it is let go
            const fs::path moving = in / "p-3-2-moves" / "p-3-2-moves.dll";
            std::error_code ec;
            fs::create_directories(moving.parent_path(), ec);
            fs::copy_file(dll, moving, fs::copy_options::overwrite_existing, ec);
            s["p-3-2-moves"] = pc::Record(pc::Status::Installed, pc::By::Auto);
            s["p-3-2-moves"].files = {{"p-3-2-moves/p-3-2-moves.dll", whole.size, whole.sha256, {}}};
            std::ofstream(pc::RecordFile(in), std::ios::binary) << pc::StateText(s);
            const Part m = load(whereOf(core, "p-3-2-moves"), "p-3-2-moves", {3, 2});
            CHECK_EQ(m.why, "p-3-2-moves is not used: its files are being exchanged");
            CHECK(m.methods.empty() && !GetModuleHandleW(moving.c_str()) && noteOf(m.id).part.empty());
        }
        p.refused["stand.in"] = "stand.in: the player ended twice in a row while it was starting";
        CHECK_EQ(why(p), "p-3-2 is not used: stand.in: the player ended twice in a row while it was starting");
        CHECK_EQ(Open(p, "stand.in").open(openOf(nullptr, nullptr)), int32_t(PM_FAILED));
        p.refused.clear();
        Open o(p, "stand.in");
        PmOpen what = openOf(nullptr, nullptr);
        what.width = 1234;
        CHECK_EQ(o.recordOut(stepOf()), int32_t(PM_FAILED));
        CHECK_EQ(o.open(what), int32_t(PM_DONE));
        CHECK_EQ(said(p.id), "started stand.in");
        CHECK(noteOf(p.id).files == pc::FilesId(s["p-3-2"]) && noteOf(p.id).core == "1.2.3");
        CHECK_EQ(o.state().modelWidth, 1234u);
        CHECK_EQ(std::string(o.state().version), "p-3-2");
        CHECK_EQ(o.join(1), int32_t(PM_FAILED));
        for (uint32_t i = 0; i + 1 < kSteady; ++i) o.recordOut(stepOf());
        CHECK_EQ(said(p.id), "started stand.in");
        CHECK_EQ(o.recordOut(stepOf()), int32_t(PM_DONE));
        CHECK_EQ(said(p.id), "passed stand.in");
        const std::string passed = noteOf(p.id).date;
        CHECK_EQ(o.open(what), int32_t(PM_DONE));   // the next film in the same player: its start does not wipe the pass
        CHECK(said(p.id) == "started stand.in" && !passed.empty() && noteOf(p.id).passed == passed);
    }
    for (const Start& s : kStarts) {
        CHECK(place(s.id, beside(L"part_standin.dll")));
        const Part p = load({root}, s.id, {3, 2});
        {
            Open o(p, "stand.in");
            CHECK_EQ(o.open(openOf(nullptr, nullptr)), s.opens);
            CHECK_EQ(o.recordOut(stepOf()), int32_t(PM_FAILED));   // a throw inside the part, or nothing open
        }
        CHECK_EQ(said(p.id), s.note);
    }
    const std::string only = logic_test::Option("part");   // a build of one part: that one starts, the others are not there
    if (!only.empty()) CHECK_EQ(part(only.c_str()).why, "");
    // every method a part brings has its row: the capabilities and the one self-test ask by it
    for (const char* id : {"core-pushflow", "core-nvidia-vfx", "core-dml", "core-amd", "core-amd-nr"})
        for (const Method& m : part(id).methods) CHECK_MSG(known(id, m.id) != nullptr, "%s/%s has no row in part_methods.h", id, m.id.c_str());
    if (only.empty()) CHECK(whyNot("core-pushflow", "no.such", {}) == "core-pushflow does not bring no.such" && whyNot("no-part", "no.such", {}) == "no-part is not installed");
    for (const Built& b : kBuilt) {
        if (!only.empty() && only != b.part) continue;
        const Method& m = method(b.part, b.id);
        CHECK_MSG(m.why.empty() && m.call.inState == b.in && m.call.outState == b.out, "%s: '%s', pictures in state %u, out %u", b.id, m.why.c_str(),
                  unsigned(m.call.inState), unsigned(m.call.outState));
        if (!m.why.empty()) continue;
        PmOpen none = openOf(nullptr, nullptr);
        const std::wstring nowhere = (root / L"no files").wstring();
        none.runtimeDir = nowhere.c_str();
        PmProbe p{}; p.size = sizeof p;
        CHECK_MSG(m.call.probe(&none, &p) == PM_DONE && !(p.flags & PM_PROBE_RUNS) && p.why[0], "%s without its files: flags %u '%s'", b.id, p.flags, p.why);
        Open o(b.part, b.id);
        CHECK_MSG(o.open(none) == PM_FAILED && !o && !o.why().empty(), "%s opened without a device", b.id);
        if (!b.files || !(p.flags & PM_PROBE_BUILT)) continue;   // the files are there, the card is another maker's: no RUNS, or the host refuses good files for good
        const fs::path all = root / L"all files";
        for (const wchar_t* const* f = b.files; *f; ++f) { fs::create_directories((all / *f).parent_path()); std::ofstream(all / *f).put(' '); }
        none.runtimeDir = all.c_str();
        CHECK_MSG(m.call.probe(&none, &p) == PM_DONE && (p.flags & PM_PROBE_RUNS) && !p.why[0], "%s with its files: flags %u '%s'", b.id, p.flags, p.why);
        Microsoft::WRL::ComPtr<ID3D12Device> software;
        CHECK_MSG(SUCCEEDED(D3D12CreateDevice(WarpAdapter().Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&software))), "no WARP device");
        none.device = software.Get();
        CHECK_MSG(m.call.probe(&none, &p) == PM_DONE && !(p.flags & PM_PROBE_RUNS) && p.why[0], "%s on another card: flags %u '%s'", b.id, p.flags, p.why);
    }
}
