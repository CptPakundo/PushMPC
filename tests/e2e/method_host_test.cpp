// method_host: the base's boundary with its parts (engine/include/pushmpc/method_host.h) against a stand-in part, no device and no GPU:
// which part is used, in which number, why not, and what its start leaves behind. One row per promise; the host speaks 3, oldest 2.
#include "../contract/logic_test.h"
#include "base/utf8.h"
#include "engine/src/part_methods.h"
#include "engine/src/own_methods.h"
#include "engine/tools/warp_adapter.h"
#include "stubs/part_standin.h"
#include "logic/components/installed.h"
#include "platform/os/file_hash.h"
#include "pushmpc/method_host.h"
#include "pushmpc/pm_data_root.h"
#include <windows.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <thread>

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
struct LoadRow { const char* id; int32_t opens; const char* note; };   // how it ends when the method throws, or does not open
const LoadRow kStarts[] = {{"p-3-2-throws", PM_DONE, "passed stand.in"}, {"p-3-2-shut", PM_FAILED, "failed stand.in"}};
// a player that ends while the method opens: closed by its user; closed by one that gives the open up and ends by a way no DLL of ours sees; a crash; one the
// player survives, and is closed then; one after it gave the open up; a runtime that ends the player from inside
struct End { const char* id; bool orderly, lost; };
const End kEnds[] = {{"p-3-2-holds", true, false}, {"p-3-2-cut-holds", true, false}, {"p-3-2-dies", false, true}, {"p-3-2-caught-dies", true, true}, {"p-3-2-cut-wakes", false, true}, {"p-3-2-quits", false, true}};
void opens(const Part& p) { Open(p, "stand.in").open(openOf(nullptr, nullptr)); }
void survives(const Part& p) { __try { opens(p); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
DWORD ends(const fs::path& install, const char* id)   // such a player; its exit code
{
    const std::wstring self = beside(L"egress_contract_test.exe").wstring();
    std::wstring line = L"egress_contract_test --tool method_start \"" + install.wstring() + L"\" " + pm::stored::Path(id).wstring();
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    DWORD code = STILL_ACTIVE;
    if (!CreateProcessW(self.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return code;
    if (WaitForSingleObject(pi.hProcess, 30000) != WAIT_OBJECT_0) {   // slow or never: no clock here tells them apart. The suite's own ends the run, and this line says where
        std::printf("%s has not ended in 30 s, waiting for it\n", id); std::fflush(stdout);
        WaitForSingleObject(pi.hProcess, INFINITE);
    }
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}
}  // namespace

LOGIC_TOOL(method_start)   // <install> <part>: opens the part's method on a thread of its own and ends in the way the part's name says (kEnds)
{
    if (argc != 2) return 9;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    static const Part p = load({fs::path(argv[0]), true}, argv[1], {3, 2});
    const bool cut = p.id.find("-cut-") != p.id.npos, holds = p.id.ends_with("-holds");
    if (p.id.find("-caught-") != p.id.npos) { std::thread([] { survives(p); }).join(); return 0; }
    const HANDLE reached = CreateEventW(nullptr, TRUE, FALSE, standin::named(standin::kReached).c_str()), givenUp = CreateEventW(nullptr, TRUE, FALSE, standin::named(standin::kGivenUp).c_str());
    HANDLE opening = nullptr;
    { std::thread t([] { opens(p); }); DuplicateHandle(GetCurrentProcess(), t.native_handle(), GetCurrentProcess(), &opening, 0, FALSE, DUPLICATE_SAME_ACCESS); t.detach(); }
    const HANDLE first[] = {reached, opening};
    if (WaitForMultipleObjects(2, first, FALSE, INFINITE) != WAIT_OBJECT_0) return 8;   // the method was never asked
    if (cut || holds) {
        if (said(p.id) != "started stand.in") return 8;   // the note stands before the method is asked
        if (cut) { closing(); SetEvent(givenUp); }
        if (holds) { if (cut) TerminateProcess(GetCurrentProcess(), 0); return 0; }
    }
    WaitForSingleObject(opening, INFINITE);   // the open ends the player
    return 8;
}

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
    {   // this engine as it is, with a part of the oldest number it speaks, whose table ends before the newest steps: used, in that number
        const std::string id = std::format("p-{0}-{0}-short", PM_METHOD_OLDEST);
        CHECK(place(id, beside(L"part_standin.dll")));
        const Part old = load({root}, id.c_str());
        const std::string w = why(old);
        CHECK_MSG(old.speaks == PM_METHOD_OLDEST && w.empty(), "%s: speaks %u, says '%s'", id.c_str(), old.speaks, w.c_str());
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

    {   // a device that was taken away, without a reset of this PC's card
        Microsoft::WRL::ComPtr<ID3D12Device5> own;
        CHECK(!gone(nullptr) && SUCCEEDED(D3D12CreateDevice(WarpAdapter().Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&own))) && !gone(own.Get()));
        if (own) { own->RemoveDevice(); CHECK(gone(own.Get())); }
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
        p.refused = {{p.files, "", "", "", "", "stand.in: the player ended twice in a row while it was starting", "1-1", "stand.in", {}}};
        CHECK_EQ(why(p), "p-3-2 is not used: stand.in: the player ended twice in a row while it was starting");
        CHECK_EQ(Open(p, "stand.in").open(openOf(nullptr, nullptr)), int32_t(PM_FAILED));
        p.refused.clear();
        { Open a(p, "stand.in"); CHECK(a.open(openOf(nullptr, nullptr)) == PM_DONE); a.close(true); CHECK_MSG(noteOf(p.id).part.empty(), "closed on a device that is gone: it says '%s'", said(p.id).c_str()); }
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
        CHECK(o.recordBox(boxOf(nullptr, nullptr, 0, {0, 0, 0, 77, 1, 1})) == PM_DONE && o.state().modelWidth == 77u);
        { const Part old = load({root}, "p-2-1-short", {3, 2}); Open a(old, "stand.in"); CHECK(a.open(what) == PM_DONE && a.recordBox(boxOf(nullptr, nullptr, 0, {0, 0, 0, 77, 1, 1})) == PM_FAILED && a.state().modelWidth == 1234u); }   // a part from before the step
        for (uint32_t i = 0; i + 1 < kSteady; ++i) o.recordOut(stepOf());
        CHECK_EQ(said(p.id), "started stand.in");
        CHECK_EQ(o.recordOut(stepOf()), int32_t(PM_DONE));
        CHECK_EQ(said(p.id), "passed stand.in");
        const std::string passed = noteOf(p.id).date;
        CHECK_EQ(o.open(what), int32_t(PM_DONE));   // the next film in the same player: its start does not wipe the pass
        CHECK(said(p.id) == "started stand.in" && !passed.empty() && noteOf(p.id).passed == passed);
        {   // the maker's files the graph opens itself: one start and one note each; a pass only where that piece runs, a failure only of the piece that failed, and after a pass here the others alone are in question
            using pushmpc::core::OwnMethods; using Piece = OwnMethods::Piece;
            s["core"].files = {whole}; std::ofstream(pc::RecordFile(in), std::ios::binary) << pc::StateText(s);
            Part core; core.id = "core"; CHECK(ask(core, in, false));
            const auto words = [] { std::string t; for (const char* m : {"nvidia.dlss", "nvidia.rtxhdr"}) { std::string one = "-"; for (const pc::NoteFile& f : pc::ReadNotes(pm::DataRoot())) if (f.note.part == "core" && f.note.method == m) one = f.note.state; t += one + " "; } return t; };
            const std::vector<pushmpc::core::OwnMethod> two = {{own("nvidia.dlss"), Piece::Sr}, {own("nvidia.rtxhdr"), Piece::VideoHdr}};
            const auto sr = [](Piece p) { return p == Piece::Sr; }; Piece piece = Piece::None; std::string during;
            OwnMethods of(core);
            CHECK(of.plan(two, {}, piece).empty() && of.open([&] { during = words(); return PM_DONE; }) == PM_DONE);
            CHECK_EQ(during + "| " + words(), "started started | started started ");
            for (uint32_t i = 0; i < kSteady; ++i) of.picture(sr);
            CHECK_EQ(words(), "passed started ");
            of.closing(sr)();
            CHECK_EQ(words(), "passed - ");
            CHECK(of.plan(two, {}, piece).empty() && of.open([] { return PM_DONE; }) == PM_DONE);   // one passed, then the other takes the graph with it: the word of the first stays
            for (uint32_t i = 0; i < kSteady; ++i) of.picture(sr);
            of.failed(Piece::VideoHdr, "no");
            CHECK_EQ(words(), "passed failed ");
            CHECK(of.plan(two, {}, piece).empty() && of.open([] { return PM_DONE; }) == PM_DONE);   // and one that stops while the graph goes on
            of.lost(Piece::Sr, "it stopped"); of.picture(sr);
            CHECK_EQ(words(), "failed started ");
            of.closing([](Piece) { return true; })();
            CHECK_EQ(words(), "failed passed ");
            CHECK(of.plan(two, {}, piece).empty() && of.open([] { return PM_DONE; }) == PM_DONE);
            of.failed(Piece::Dlaa, "it stopped");   // DLSS at the film's own size is another piece of the graph and the same method
            CHECK_EQ("DLAA: " + words(), "DLAA: failed - ");
            bool reset = false; const auto again = [&] { reset = false; CHECK(of.plan(two, {}, piece, [&] { return reset; }).empty() && of.open([] { return PM_DONE; }) == PM_DONE); for (uint32_t i = 0; i < kSteady; ++i) of.picture(sr); reset = true; };
            again(); of.failed(Piece::VideoHdr, "no");   // the graphics card was reset: nobody's fault, and no pass either
            CHECK_EQ("a reset, the graph fails: " + words(), "a reset, the graph fails: passed - ");
            again(); of.lost(Piece::Sr, "it stopped"); of.closing([](Piece) { return true; })();
            CHECK_EQ("a reset, the graph goes: " + words(), "a reset, the graph goes: passed - ");
            const pc::Passed ran{core.core, "", "", {}, {{"10DE:2B85", {"core/nvidia.dlss"}}}}; core.passed = ran;
            CHECK(of.plan(two, {"", "", "10DE:2684"}, piece).empty() && of.open([&] { during = words(); return PM_DONE; }) == PM_DONE); of.closing([](Piece) { return false; })();
            CHECK_EQ("it ran on another card only: " + during, "it ran on another card only: started started ");
            core.passed = {}; again(); core.passed = ran;
            CHECK(of.plan(two, {}, piece).empty() && of.open([&] { during = words(); return PM_FAILED; }) == PM_FAILED);
            of.failed(Piece::VideoHdr, "no");
            CHECK_EQ(during + "| " + words(), "passed started | passed failed ");
            core.refused = {{core.files, "", "", "", "", "nvidia.dlss: the player ended twice", "1-1", "nvidia.dlss", {}, "10DE:2B85"}};
            CHECK(of.plan(two, {"", "", "10DE:2684"}, piece).empty());   // it was on another card
            CHECK(of.plan(two, {"", "", "10DE:2B85"}, piece) == "nvidia.dlss: the player ended twice" && piece == Piece::Sr);
            s["core"].files.clear();
        }
        // somebody reads a note the moment it changes (a virus scanner) and lets it be neither exchanged nor removed: no word is lost
        pc::Note of = noteOf(p.id);
        const auto read = [&] { return CreateFileW(pc::NotePath(pm::DataRoot(), of).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); };
        const auto word = [&] { bool there = false; pc::Note n; return pc::NoteFrom(pc::ReadText(pc::NotePath(pm::DataRoot(), of), there), n) ? n.state : std::string("no note"); };
        HANDLE reader = read();
        CHECK(reader != INVALID_HANDLE_VALUE);
        for (uint32_t i = 0; i < kSteady; ++i) o.recordOut(stepOf());
        CloseHandle(reader);
        CHECK_EQ("a method that passes while its note is read: " + word(), "a method that passes while its note is read: passed");
        of.method.clear(); of.state = pc::kFailed; of.passed.clear();   // the note of the part's loading, from a start before
        CHECK(pc::WriteNote(pm::DataRoot(), of));
        reader = read();
        CHECK(reader != INVALID_HANDLE_VALUE && loaded([](pc::Record&) {}).why.empty());
        CloseHandle(reader);
        closing();   // on the thread that loaded it
        CHECK_EQ("a part that loads while its note is read: " + word(), "a part that loads while its note is read: no note");
        // a player ends while the method opens, twice: only a crash, whenever it comes, or an end from inside the open is a lost start
        for (const End& e : kEnds) {
            const std::string file = std::string(e.id) + "/" + e.id + ".dll";
            std::error_code ec;
            fs::create_directories(in / e.id, ec);
            CHECK(fs::copy_file(dll, in / file, fs::copy_options::overwrite_existing, ec));
            s[e.id] = pc::Record(pc::Status::Installed, pc::By::Auto); s[e.id].files = {{file, whole.size, whole.sha256, {}}};
        }
        std::ofstream(pc::RecordFile(in), std::ios::binary) << pc::StateText(s);
        for (int time = 0; time < 2; ++time) {
            if (time) Sleep(1100);   // a note's date is in seconds: the second start must be the later one
            for (const End& e : kEnds) { const DWORD code = ends(in, e.id); CHECK_MSG((code == 0) == e.orderly && code != 8 && code != 9 && code != STILL_ACTIVE, "%s ended with %lu", e.id, code); }
        }
        for (const End& e : kEnds)
            CHECK_EQ(why(load({in, true}, e.id, {3, 2})), e.lost ? std::string(e.id) + " is not used: stand.in: the player ended twice in a row while it was starting" : std::string());
    }
    for (const LoadRow& s : kStarts) {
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
    {   // NVIDIA's NGX needs the install's identity file: without it all that stands on NGX is out on an NVIDIA card, and nothing on another maker's
        const fs::path rt = root / L"ngx" / L"experimental", file = root / L"ngx" / L"config" / L"ngx-local.json"; fs::create_directories(rt); fs::create_directories(file.parent_path());
        CHECK_EQ(ngxMissing(rt), std::string("runtime\\config\\ngx-local.json is missing"));
        std::ofstream(file) << "{}"; CHECK_EQ(ngxMissing(rt), std::string());
        constexpr uint32_t all = 1u << PUSHCORE_CAP_RTX_VSR | 1u << PUSHCORE_CAP_DLSS_SR | 1u << PUSHCORE_CAP_DLSSG | 1u << PUSHCORE_CAP_DLSSG_LITE | 1u << PUSHCORE_CAP_RTX_HDR | 1u << PUSHCORE_CAP_NR;
        CHECK_EQ(ngxCaps(PUSHCORE_FAMILY_RTX50), all); CHECK_EQ(ngxCaps(PUSHCORE_FAMILY_RDNA3), 0u); CHECK_EQ(ngxCaps(PUSHCORE_FAMILY_INTEL), 0u);
    }
    {   // of two makers' files the one the core loads is judged: Video Effects' where it lies, else the runtime's own; a method with one maker has no such question
        const fs::path rt = root / L"vsr" / L"experimental", own = rt / L"nvngx_vsr.dll", vfx = root / L"vsr" / L"nvidia-vfg" / L"nvngx_vsr.dll"; const Known &vsr = *known("core", "nvidia.rtxvsr"), &hdr = *known("core", "nvidia.rtxhdr");
        const auto file = [](const fs::path& p) { fs::create_directories(p.parent_path()); std::ofstream(p).put(' '); };
        const auto taken = [&] { return std::string(uses(vsr, own, rt) ? "own" : "-") + (uses(vsr, vfx, rt) ? " vfx" : " -"); };
        SetEnvironmentVariableW(L"VEYRA_VFG_RUNTIME", nullptr);
        file(own); CHECK_EQ(taken(), "own -"); file(vfx.parent_path() / L"NVVideoEffects.dll"); file(vfx); CHECK_EQ(taken(), "- vfx"); CHECK(uses(hdr, own, rt) && !uses(hdr, {}, rt));
    }
    // a method stays with the cards it is meant for, unless it is the one our test program names; a wrong name lets nothing in
    constexpr uint32_t kNvidia = 0x10DE, kIntel = 0x8086;
    struct Card { const char* asked; const char* part; const char* id; uint32_t vendor, family; bool runs; };
    const Card kCards[] = {{"", "core-amd", "amd.fsr4", kNvidia, pm::kRtx50, false}, {"core-amd/amd.fsr4:2", "core-amd", "amd.fsr4", kNvidia, pm::kRtx50, true}, {"core-amd/amd.fsr4:2", "core", "helix.fg", kNvidia, pm::kRtx50, false},
                           {"core-amd/amd.fsr4:x", "core-amd", "amd.fsr4", kNvidia, pm::kRtx50, false}, {"core-amd/amd.fsr", "core-amd", "amd.fsr4", kNvidia, pm::kRtx50, false}, {"amd.fsr4", "core-amd", "amd.fsr4", kNvidia, pm::kRtx50, false},
                           {"", "core-amd", "amd.fsr4", kIntel, pm::kIntel, false}, {"", "core-amd", "amd.fsr", kNvidia, pm::kRtx50, true}, {"", "core-dml", "nvidia.vfg", kNvidia, pm::kRtx50, false}, {"", "core-dml", "nvidia.vfg", kNvidia, pm::kRtx20, true}};
    for (const Card& c : kCards) CHECK_MSG(runsOn(*known(c.part, c.id), c.vendor, c.family, scoreOf(c.asked)) == c.runs, "%s on %x/%u, scored '%s'", c.id, c.vendor, c.family, c.asked);
    CHECK(scoreOf("core-amd/amd.fsr4:2").level == 2 && scoreOf("core-amd/amd.fsr4").level == 3 && !gScore.method);
    SetEnvironmentVariableW(L"VEYRA_VFG_RUNTIME", nullptr);   // a developer's own folder would stand in for the empty one below
    for (const Built& b : kBuilt) {
        if (!only.empty() && only != b.part) continue;
        const Method& m = method(b.part, b.id);
        CHECK_MSG((m.id != "nvidia.vfg") == !m.call.recordBox, "%s: which methods take a box again", b.id);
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
