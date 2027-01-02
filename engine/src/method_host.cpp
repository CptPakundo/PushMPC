// method_host.cpp: see method_host.h. Built into the static library pm_methods (engine/modules/CMakeLists.txt), which every binary
// that links the engine's pipeline gets with it.
#include "pushmpc/method_host.h"
#include "base/utf8.h"
#include "engine/src/installed_parts.h"
#include "platform/gpu/adapter.h"
#include "platform/os/exit_first.h"
#include "platform/os/files.h"
#include "platform/os/process.h"
#include "pushmpc/pm_data_root.h"
#include "veyra/Log.h"
#include "veyra/RuntimePaths.h"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/gfx/GpuSchedulingPriority.h"
#include "veyra/pipeline/AmdHipPreflight.h"
#include "veyra/pipeline/PushMpcCutGuard.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <mutex>

namespace fs = std::filesystem;
namespace pc = pm::components;
namespace pushmpc::parts {
namespace {

// ---- the services (PmHost). `user` is the folder of the part that asks; nothing thrown here reaches a part
const fs::path& folderOf(void* user) { return *static_cast<const fs::path*>(user); }
void hostLog(void*, uint32_t level, const char* component, const char* text) {
    if (!component || !text) return;
    try {
        (level >= PM_LOG_ERROR ? veyra::log::error : level == PM_LOG_WARN ? veyra::log::warn : level == PM_LOG_INFO ? veyra::log::info : veyra::log::trace)(component, text);
    } catch (...) {}
}
uint32_t hostPath(void* user, uint32_t which, wchar_t* out, uint32_t chars) {
    try {
        fs::path p;
        switch (which) {
        case PM_PATH_PART: p = folderOf(user); break;
        case PM_PATH_SHADERS: p = folderOf(user) / L"shaders"; break;
        case PM_PATH_APP_ROOT: p = veyra::runtime::applicationRoot(); break;
        case PM_PATH_RUNTIME: p = veyra::runtime::localRuntimeDirectory(); break;
        case PM_PATH_LOCAL_DATA: p = veyra::runtime::localDataDirectory(); break;
        case PM_PATH_USER_DATA: p = veyra::runtime::userDataDirectory(); break;
        case PM_PATH_LOGS: p = veyra::runtime::logsDirectory(); break;
        case PM_PATH_HIP_PREFLIGHT: p = veyra::pipeline::amdhip::preflightExecutable(); break;
        default: return 0;
        }
        const std::wstring& s = p.native();
        if (out && s.size() < chars) wmemcpy(out, s.c_str(), s.size() + 1);
        return uint32_t(s.size());
    } catch (...) { return 0; }
}
int64_t hostFact(void*, uint32_t which) {
    switch (which) {
    case PM_FACT_VERBOSE_FRAMES: return veyra::log::verboseFrameLogs();
    case PM_FACT_FSR4_ON_WINDOWS_10: return veyra::gfx::win10Fsr4UnlockOptIn();
    case PM_FACT_GPU_PRIORITY: return veyra::gfx::gpuPriorityStatus().actual;
    default: return 0;
    }
}
void hostTell(void*, uint32_t which, int64_t value) {
    if (which == PM_TELL_GPU_PRIORITY_CAP) veyra::gfx::setGpuPriorityComputeCap(veyra::gfx::GpuPriority(value));
}
int32_t hostVideoMemory(void*, ID3D12Device* device, uint64_t* budget, uint64_t* usage) {
    if (!device || !budget || !usage) return PM_FAILED;
    return pm::VideoMemoryOfAdapter(pm::LuidNumber(device->GetAdapterLuid()), *budget, *usage) ? PM_DONE : PM_FAILED;
}
void* hostPairOpen(void*, ID3D12Device* device, uint32_t w, uint32_t h, DXGI_FORMAT format, const char* who) {
    try {
        auto g = std::make_unique<veyra::pipeline::CutGuard>();
        return g->initialize(device, w, h, format, false, who) ? g.release() : nullptr;
    } catch (...) { return nullptr; }
}
veyra::pipeline::CutGuard* guardOf(void* test) { return static_cast<veyra::pipeline::CutGuard*>(test); }
void hostPairRecord(void*, void* test, ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current, uint32_t rowPitch, uint32_t parity, int32_t compare) {
    try { if (test) guardOf(test)->record(list, previous, current, rowPitch, parity, compare != 0); } catch (...) {}
}
ID3D12Resource* hostPairResult(void*, void* test) { return test ? guardOf(test)->results() : nullptr; }
void hostPairClose(void*, void* test) { delete guardOf(test); }

// what a part keeps for good: its folder and the services that name it
struct Services { fs::path folder; PmHost host{}; };
const PmHost* servicesFor(const fs::path& folder, Range range) {
    auto* s = new Services{folder};   // never freed: the part's DLL and its pointer to this stay until the process ends
    s->host = {sizeof(PmHost), range.now, range.oldest, &s->folder, hostLog, hostPath, hostFact, hostTell, hostVideoMemory,
               hostPairOpen, hostPairRecord, hostPairResult, hostPairClose};
    return &s->host;
}

// ---- the ranges, in words
std::string judge(const std::string& who, uint32_t now, uint32_t oldest, Range mine, uint32_t& speaks) {
    speaks = pmAgree(now, oldest, mine.now, mine.oldest);
    if (speaks) return {};
    if (oldest > now) return std::format("{} is broken: it names interface {} as its newest and {} as its oldest", who, now, oldest);
    if (now < mine.oldest) return std::format("{} is too old: it speaks interface {}, this engine needs {} or newer", who, now, mine.oldest);
    return std::format("{} is too new: it needs interface {} or newer, this engine speaks {}", who, oldest, mine.now);
}
const char* missingStep(const PmMethod& m) {
    return !m.probe ? "probe" : !m.open ? "open" : !m.close ? "close" : !m.recordOut ? "recordOut" : !m.state ? "state" : nullptr;
}
std::string read(Part& p, const PmPart* table, Range mine) {
    PmPart t{};
    if (!table || table->size < sizeof(uint64_t)) return p.id + " is broken: it has no table";
    pmTake(&t, sizeof t, table);
    if (std::string why = judge(p.id, t.now, t.oldest, mine, p.speaks); !why.empty()) return why;
    if (!t.id || p.id != t.id) return std::format("{} is broken: it names itself {}", p.id, t.id ? t.id : "nothing");
    if ((t.needs & PM_PART_SHADERS) && !pm::DirExists((p.folder / L"shaders").wstring())) return p.id + " is incomplete: its shader folder is missing";
    for (uint32_t i = 0; i < t.count && t.methods; ++i) {
        const PmMethod* from = t.methods[i];
        if (!from || from->size < sizeof(uint64_t)) return p.id + " is broken: one of its methods has no table";
        Method m;
        pmTake(&m.call, sizeof m.call, from);
        m.id = m.call.id ? m.call.id : "";
        uint32_t speaks = 0;
        m.why = judge(p.id + " (" + m.id + ")", m.call.now, m.call.oldest, mine, speaks);
        if (const char* step = m.why.empty() ? missingStep(m.call) : nullptr) m.why = std::format("{} ({}) is broken: it has no {}", p.id, m.id, step);
        p.methods.push_back(std::move(m));
    }
    return p.methods.empty() ? p.id + " is broken: it brings no method" : std::string();
}
PmPartMethods entryOf(HMODULE dll) { return reinterpret_cast<PmPartMethods>(reinterpret_cast<void*>(GetProcAddress(dll, PM_PART_EXPORT))); }

fs::path ownFolder() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&ownFolder), &self);
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(self, path.data(), DWORD(path.size())));
    return fs::path(path).parent_path();
}
fs::path dllOf(const fs::path& root, const std::string& id) { return root / id / (id + ".dll"); }

// The starts of this process. One that has no word yet at a closing is no lost start, its note goes, unless it went wrong (installed.h WentWrong); then the
// note is there, also where an earlier closing had taken it. At the process's end the other threads are gone with whatever they held, and after a crash
// nothing is sure: so no lock, no memory, only the system's own calls on what stands ready here
struct Started {
    std::wstring at;                  // its note
    Started* next;                    // never freed, as Services
    std::string text{};               // what the note says
    std::atomic<bool> waits{false};   // the note says "started" and tells of no pass
    std::atomic<DWORD> inside{0};     // the thread that is in the part's code for it
    std::atomic<ULONGLONG> since{0};  // when it went in
    std::atomic<bool> crashed{false}; // it left that code by a crash, which the player may have survived
};
void keep(const std::wstring& at, const std::string& text) {
    const HANDLE f = CreateFileW(at.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD put = 0;
    WriteFile(f, text.data(), DWORD(text.size()), &put, nullptr);
    CloseHandle(f);
}
// the part's code for a start, which is inside from its note on until this is back; a crash in it is noted and goes on to whoever it would have met
int crashes(Started* s) {
    if (s && s->waits) { s->crashed = true; keep(s->at, s->text); }
    return EXCEPTION_CONTINUE_SEARCH;
}
template <class Call> auto watched(Started* s, Call call) -> decltype(call()) {
    __try { const auto r = call(); if (s) s->inside = 0; return r; } __except (crashes(s)) { return {}; }
}
std::atomic<Started*> starts{nullptr};
Started& startOf(const fs::path& at) {
    static std::mutex m;
    static const int once = (pm::TheExits().last = closing, std::atexit(closing));   // in the core's DLL this runs as Windows takes it out of the ending process, or before that (platform/os/exit_first.h)
    (void)once;
    std::lock_guard lock(m);
    for (Started* s = starts; s; s = s->next) if (s->at == at.native()) return *s;
    return *(starts = new Started{at.native(), starts});
}

// what this process says of a part's method (method "" = of the part itself, while it loads); state null = nothing any more. The start it speaks of
Started* note(const Part& p, const std::string& method, const char* state, const On& on, const std::string& why) {
    try {
        const fs::path root = pm::DataRoot();
        if (root.empty()) return nullptr;
        pc::Note n{p.id, std::format("{}-{}", GetCurrentProcessId(), pm::hdr::OwnStartTime()), state ? state : "", method, p.files, p.core, on.driver,
                   std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now())), why, {}, on.card};
        const fs::path at = pc::NotePath(root, n);
        pc::Note was;
        bool there = false;
        if (pc::NoteFrom(pc::ReadText(at, there), was)) n.passed = was.state == pc::kPassed ? was.date : was.passed;   // the film before this one
        Started& s = startOf(at);
        const bool waits = n.state == pc::kStarted && n.passed.empty();
        if (waits) { s.waits = false; s.text = pc::NoteText(n); s.crashed = false; s.since = GetTickCount64(); s.inside = GetCurrentThreadId(); s.waits = true; }
        std::error_code e;   // who reads the note just now (a virus scanner) lets it be neither exchanged nor removed: written into it then, or left to the closing
        if (state && !pc::WriteNote(root, n)) keep(at.native(), pc::NoteText(n));
        if (!state) fs::remove(at, e);
        if (!waits && !e) s.waits = false;
        return &s;
    } catch (...) { return nullptr; }
}

}  // namespace

int32_t Start::watch(const std::function<int32_t()>& open) {
    pictures_ = 0; waits_ = true;
    return watched(note(*part_, method_, pc::kStarted, on_, ""), [&] { return open(); });
}
void Start::tell(const char* state, const std::string& why) { waits_ = false; note(*part_, method_, state, on_, why); }

void closing() {
    for (const Started* s = starts; s; s = s->next) {
        if (!s->waits) continue;
        if (pc::WentWrong(s->crashed, s->inside == GetCurrentThreadId(), s->inside ? GetTickCount64() - s->since : 0)) keep(s->at, s->text);
        else DeleteFileW(s->at.c_str());
    }
}
bool ask(Part& p, const fs::path& root, bool bytes) {
    installed::Answer a = installed::Ask(p.id.c_str(), {}, bytes ? installed::Look::Bytes : installed::Look::Sizes, nullptr, root);
    p.files = a.files; p.core = a.core; p.refused = std::move(a.refused); p.passed = std::move(a.passed);
    if (!a.verdict) p.why = p.id + " is not used: " + a.verdict.why;
    return bool(a.verdict);
}
Where whereOf(const fs::path& binaryFolder, const char* id) {
    const fs::path beside = binaryFolder.parent_path();
    return pm::FileExists(dllOf(beside, id).wstring()) ? Where{beside, true} : Where{binaryFolder / L"modules", false};
}
Part load(const Where& at, const char* id, Range range) {
    Part p;
    try {
        p.id = id;
        p.folder = at.root / id;
        p.version = at.installed ? installed::Version(id) : "(build tree)";
        const fs::path file = dllOf(at.root, p.id);
        if (!pm::FileExists(file.wstring())) { p.why = p.id + " is not installed"; return p; }
        if (at.installed && !ask(p, at.root)) return p;
        const On loading{"", installed::Cards().front().driver, ""};   // it runs on no card yet
        Started* const start = at.installed ? note(p, "", pc::kStarted, loading, "") : nullptr;
        const HMODULE dll = watched(start, [&] { return LoadLibraryExW(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH); });
        const DWORD error = dll ? 0 : GetLastError();
        if (dll && at.installed && !ask(p, at.root)) {   // the mover marks the part first and looks for holders after: one of us two sees the other
            FreeLibrary(dll);
            note(p, "", nullptr, loading, "");
            return p;
        }
        const PmPartMethods entry = dll ? entryOf(dll) : nullptr;
        p.why = !dll ? std::format("{} cannot be loaded (Windows error {})", p.id, error) : entry ? read(p, entry(servicesFor(p.folder, range)), range) : p.id + " is not a part of this engine";
        if (at.installed) note(p, "", p.why.empty() ? nullptr : pc::kFailed, loading, p.why);
    } catch (const std::exception& e) { p.why = p.id + " cannot be used: " + e.what(); }
    return p;
}
const Part& part(const char* id) {
    static std::mutex m;
    static std::map<std::string, Part> parts;
    std::lock_guard lock(m);
    const auto [it, fresh] = parts.try_emplace(id);
    if (fresh) {
        it->second = load(whereOf(ownFolder(), id), id);
        const Part& p = it->second;
        if (p.why.empty()) veyra::log::info("parts", std::format("{} {} loaded from {}, interface {}", p.id, p.version, pm::stored::Text(p.folder), p.speaks));
        else veyra::log::warn("parts", std::format("{} ({})", p.why, pm::stored::Text(p.folder)));
    }
    return it->second;
}
const Part& itself() {
    static const Part p = [] { Part core; core.id = "core"; ask(core, {}, false); return core; }();
    return p;
}
On onOf(ID3D12Device* device) { return device ? installed::OnOf(pm::LuidNumber(device->GetAdapterLuid())) : On{}; }
bool gone(ID3D12Device* device) { return device && FAILED(device->GetDeviceRemovedReason()); }
std::string barred(const Part& p, std::string_view method, const On* on) {
    const pc::Refusal* const x = on && !on->card.empty() ? pc::Barred(p.refused, p.files, *on, method) : pc::Barred(p.refused, p.files, installed::Cards(), method);
    return x ? x->why : std::string();
}
Method find(const Part& p, const char* id, const On* on) {
    for (Method m : p.methods) if (m.id == id) {
        if (const std::string no = barred(p, m.id, on); m.why.empty() && !no.empty()) m.why = p.id + " is not used: " + no;
        return m;
    }
    return {id, p.why.empty() ? std::format("{} does not bring {}", p.id, id) : p.why};
}
const Method& method(const char* partId, const char* id) {
    static std::mutex m;
    static std::map<std::string, Method> found;
    const Part& p = part(partId);
    std::lock_guard lock(m);
    const auto [it, fresh] = found.try_emplace(p.id + "/" + id);
    if (fresh) it->second = find(p, id);
    return it->second;
}
Method method(const char* partId, const char* id, const On& on) { return find(part(partId), id, &on); }

PmProbe probed(const Method& m, const PmOpen& what) {
    PmProbe p{}; p.size = sizeof p;
    std::string why = m.why;
    if (why.empty() && m.call.probe(&what, &p) != PM_DONE) { p = {}; why = m.id + " did not answer"; }
    if (!why.empty()) std::snprintf(p.why, sizeof p.why, "%s", why.c_str());
    return p;
}
std::string whyNot(const Method& m, const fs::path& folder) {
    PmOpen o{}; o.size = sizeof o; o.runtimeDir = folder.c_str();
    const PmProbe p = probed(m, o);
    return p.flags & PM_PROBE_RUNS ? "" : p.why[0] ? p.why : "its runtime is not installed";
}

int32_t Open::open(const PmOpen& what) {
    close();
    if (!given_) given_ = &part(id_);
    const On on = onOf(what.device);
    const Method m = find(*given_, method_, &on);
    if (!m.why.empty()) { why_ = m.why; veyra::log::warn("parts", why_); return PM_FAILED; }
    call_ = m.call;
    why_.clear();
    start_ = Start(*given_, method_, on);
    const int32_t r = start_.watch([&] { return call_.open(&what, &handle_); });
    if (r == PM_FAILED || !handle_) {
        PmProbe p{}; p.size = sizeof p;
        handle_ = nullptr;
        call_.probe(&what, &p);
        why_ = std::string(method_) + " did not start" + (p.why[0] ? ": " + std::string(p.why) : "");
        if (gone(what.device)) start_.none(); else start_.failed(why_);
        return PM_FAILED;
    }
    return r;
}
void Open::close(bool abandon) {
    if (!handle_) return;
    const std::string on = start_.waits() ? state().version : "";
    call_.close(handle_, abandon);
    handle_ = nullptr;
    if (start_.waits()) { if (abandon) start_.none(); else start_.passed(on); }
}
int32_t Open::recordOut(const PmStep& s) {
    const int32_t r = ask(&PmMethod::recordOut, &s);
    if (r == PM_DONE && start_.steady()) start_.passed(state().version);
    return r;
}
PmState Open::state() const {
    PmState s{}; s.size = sizeof s;
    if (handle_) call_.state(handle_, &s);
    return s;
}
std::vector<PmItem> Open::report() const {
    std::vector<PmItem> v;
    if (!handle_ || !call_.report) return v;
    v.resize(call_.report(handle_, nullptr, 0));
    v.resize(std::min<size_t>(v.size(), call_.report(handle_, v.data(), uint32_t(v.size()))));
    return v;
}

}  // namespace pushmpc::parts
