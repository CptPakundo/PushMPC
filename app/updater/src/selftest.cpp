// The self-tests: each runs in a child process of the updater, so a crash cannot take the updater down.
#include "updater.h"
#include "../../../engine/include/pushmpc/pushcore_abi.h"   // the core's start-up check (SelfTestCore with a runtime root)
#include "../../../platform/core/loader.h"                // LoadCore
#include "../../../platform/gpu/adapter.h"
#include "../../../platform/os/load_look.h"               // do other programs use the card
#include "../../../platform/store/registry.h"              // LoadSettings
#include "../../../logic/auto/learned_costs.h"            // ForeignShare
#include <objbase.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#pragma comment(lib, "ole32.lib")

namespace pm::updater {
// ------------------------------------------------------------------ self-tests (in a child process, so a crash cannot take the updater down)
namespace {
ULONGLONG g_endsBy = 0;   // GetTickCount64 of the run's end; 0: it has none
DWORD OwnMs(const wchar_t* what, int usual, int before) {
    const DWORD ms = DWORD(update::Seconds(usual, before)) * 1000; const std::wstring own = std::wstring(what) + L"=";
    if (!g.testCheck.starts_with(own)) return ms;
    const size_t later = g.testCheck.find(L','); return !before ? DWORD(_wtoi(g.testCheck.c_str() + own.size())) : later == std::wstring::npos ? ms : DWORD(_wtoi(g.testCheck.c_str() + later + 1));
}
}
void EndsBy(int seconds) { g_endsBy = GetTickCount64() + ULONGLONG(seconds) * 1000; }
int SecondsLeft() { const ULONGLONG now = GetTickCount64(); return !g_endsBy ? 0 : g_endsBy > now + 1000 ? int((g_endsBy - now) / 1000) : 1; }
Ran RunChild(const wchar_t* what, const std::wstring& args, int usualSeconds, int cutBefore, bool installed) {
    const DWORD own = OwnMs(what, usualSeconds, cutBefore); const ULONGLONG now = GetTickCount64();
    const DWORD most = g_endsBy ? (std::min)(own, OwnMs(what, usualSeconds, 0)) : own, left = !g_endsBy ? own : g_endsBy > now ? DWORD((std::min)(g_endsBy - now, ULONGLONG(own))) : 0, timeoutMs = (std::min)(most, left);   // a run with an end (a logon's) never takes the longer time, also where it goes on with an exchange that broke off
    std::wstring cmd = QuoteArg(ModulePath()) + L" " + args;
    STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return {};
    CloseHandle(pi.hThread);
    constexpr DWORD kMinuteMs = 60000; const bool longer = most > OwnMs(what, usualSeconds, 0);
    if (longer) Prog(kInstallPct, Widen(update::Say(update::kSayLonger, { { "what", installed ? update::kTheInstalled : update::kTheUpdate }, { "minutes", std::to_string((timeoutMs + kMinuteMs - 1) / kMinuteMs) } })));
    DWORD code = 0; Ran ran;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) != WAIT_OBJECT_0) {
        FILETIME x{}, kernel{}, user{}; GetProcessTimes(pi.hProcess, &x, &x, &kernel, &user);
        const auto s = [](const FILETIME& f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) / 1e7; };
        TerminateProcess(pi.hProcess, kTimedOut); ran.cut = timeoutMs == own; code = kTimedOut;
        constexpr DWORD kGoneMs = 10000; const bool gone = WaitForSingleObject(pi.hProcess, kGoneMs) == WAIT_OBJECT_0;   // until then it holds the files it tried, and they have to go back now
        Log::Writef(L"the self-test %s was ended after %.1f s%s; it had used the processor for %.1f s%s", what, timeoutMs / 1000.0, ran.cut ? L"" : L", the time of this run being over", s(kernel) + s(user), gone ? L"" : L"; it stands in a driver and is not gone yet");
    }
    else GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); if (longer) Prog(kInstallPct, kInstalling);
    ran.code = int(code); return ran;
}
// the card a word is asked of (its text, CardText; none named: the core's own choice, PlayingGpus' first); 0 = it is not here
static uint64_t CardHere(const std::string& of) {
    for (const pm::GpuAdapter& a : pm::PlayingGpus()) if (of.empty() || of == pm::CardText({}) || pm::CardText(a) == of) return a.luid;
    return 0;
}
int BesideOthers(const std::string& card, const std::function<int()>& child, bool& others) {
    platform::LookNow look({ learned::ForeignShare(LoadSettings().preset), false, CardHere(card) }); look.look();
    const int rc = child(); others = (look.look() & measure::kLoaded) != 0;
    return rc;
}
update::Methods AskCore(const std::string& card, const std::string& part, const std::set<std::string>& methods, const std::function<Ran(const std::vector<std::string>& words)>& child) {
    const cl::Row& core = *std::find_if(std::begin(kUnits), std::end(kUnits), [](const cl::Row& u) { return u.check == cl::Check::CoreStartup; });
    std::string what; for (const std::string& m : methods) what += (what.empty() ? "" : "|") + m;
    const std::wstring said = JoinPath(Dir(L"staging"), Widen(part) + L"-trial.json"); EnsureDir(ParentDir(said)); DeleteFileW(said.c_str());
    bool others = false;
    Ran ran; BesideOthers(card, [&] { return (ran = child({ "--selftest-core", Narrow(JoinPath(UnitDir(core), L"pushcore.dll")), Narrow(Dir(Widen(core.needs).c_str())), what.empty() ? part : what, Narrow(said), "--gpu", card })).code; }, others);
    bool there = false; const update::Methods m = update::Beside(update::MethodsOf(cl::ReadText(said, there)), others); DeleteFileW(said.c_str());
    if (ran.code != kTimedOut) return m;
    update::Methods all = update::CutShort(m, methods.empty() ? std::set<std::string>{ part } : methods);
    if (!ran.cut) for (auto& [method, word] : all) if (update::IsCut(word)) word = std::string(update::kInUse) + "; the time of this run was over";
    return all;
}
int SelfTestFilter(const std::wstring& ax, const std::wstring& clsidStr) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CLSID clsid{};
    if (FAILED(CLSIDFromString(clsidStr.c_str(), &clsid))) return kBadClsid;
    HMODULE m = LoadLibraryExW(ax.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) return kFilterNoLoad;
    using GetClassObjectFn = HRESULT(__stdcall*)(REFCLSID, REFIID, void**);
    auto fn = reinterpret_cast<GetClassObjectFn>(GetProcAddress(m, "DllGetClassObject"));
    if (!fn) return kFilterNoExport;
    IClassFactory* cf = nullptr;
    HRESULT hr = fn(clsid, IID_IClassFactory, reinterpret_cast<void**>(&cf));
    if (FAILED(hr) || !cf) return kFilterNoFactory;
    cf->Release();
    FreeLibrary(m);
    return 0;
}
// The core's start-up check. Without a runtime root: the image only (mapped without running its code or resolving its
// imports: a valid image with the C ABI entry point). With the runtime root (what Apply runs): then loaded the way the
// filter loads it (its imports resolved from its own folder, the runtime root and System32), the filter's ABI conditions,
// and the core's own self-test entry point: its D3D11 + D3D12 devices and the bridge round trip, pixels compared
// (flags 0: nothing recorded). 0 passed; 21/22 image; 23 does not load (missing or broken dependency); 24 ABI;
// 25 no self-test export; 26 the GPU self-test failed; 27 no GPU adapter at all (inconclusive); 28 the self-test raised an
// exception on this thread (caught; counted unless the installed core crashes there too). A crash on another thread still
// ends the child with a raw code (counted). A new runtime also gets its own load check (29, SelfTestRuntime below).
// SEH may not share a function with C++ objects that need unwinding (C2712): plain arguments only.
static bool CallCoreSelfTest(const PushCoreApi& core, uint64_t card, const wchar_t* root, uint32_t which, char* report, uint32_t size, int* rc) {
    __try { *rc = core.selfTest(card, root, which, 0, report, size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int SelfTestCore(const std::wstring& dll, const std::wstring& runtimeRoot, const std::wstring& part, const std::wstring& said) {
    // a broken dependency must never raise a Windows error box (the logon task runs with nobody watching)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) return kCoreNoImage;
    const bool ok = pm::CoreEntry(m) != nullptr;
    FreeLibrary(m);
    if (!ok) return kCoreNoEntry;
    if (runtimeRoot.empty()) return 0;
    const pm::Core core = pm::LoadCore(dll, runtimeRoot);
    if (!core) { Out(Widen(core.why)); return core.fault == pm::Core::Fault::Unfit ? kCoreAbi : kCoreNoLoad; }
    if (!core.api.selfTest) return kCoreNoTest;
    if (!part.empty()) SetEnvironmentVariableW(L"PUSHMPC_SELFTEST_PART", part.c_str());   // its methods alone, each with its word in the report (`said`, the file the parent reads)
    uint64_t card = 0;   // the core's own choice: PlayingGpus' first
    if (const std::string of = Narrow(g.gpu); !of.empty() && of != pm::CardText({}))   // the word is written of this card, so on no other one
        if (card = CardHere(of); !card) return kCoreNoAdapter;
    std::string report(8192, '\0');
    int rc = -1;
    const bool returned = CallCoreSelfTest(core.api, card, runtimeRoot.c_str(), part.empty() ? PUSHCORE_SELFTEST_BRIDGE : PUSHCORE_SELFTEST_METHODS, report.data(), uint32_t(report.size()), &rc);
    report.back() = '\0';
    report.resize(strlen(report.c_str()));
    Out(Widen(report));
    if (returned && !said.empty()) std::ofstream(fs::path(said), std::ios::binary) << report;
    // after a caught crash the core's state is unknown: end here, without unloading it or running its detach code
    if (!returned) { Out(L"core self-test crashed"); TerminateProcess(GetCurrentProcess(), kCoreCrashed); }
    if (rc == PUSHCORE_OK) return 0;
    return report.find("\"adapter\": \"none") != std::string::npos ? kCoreNoAdapter : kCoreGpuFailed;
}
// The runtime's load check (29): every DLL its manifest lists is opened as the engine opens it and freed: loaded with its imports from
// its own folder and System32 only (no PATH, no ML-runtime folder, no setting read). The runtime's root serves the core's own DLLs, which
// lie there: the engine has it on the search path only while the core loads (LoadApi), not for the DLLs of the other folders; a file
// of data-only= is mapped as an image, not loaded. One line per file into outFile, flushed as it goes, "done" at the end:
// "ok|<rel>"; "absent <DLLs>|<rel>" (all it lacks is a graphics driver's, driver-dlls=: not loadable on this PC, no fault of the
// runtime); "fail <error>[ needs <DLLs>]|<rel>"; "crash|<rel>" (an exception on this thread: the child ends there, the loader's state
// is unknown). 0 no fault; 29 one; 30 no manifest or no list file. Loaded, not exercised: a fault that shows only in a playback
// session is not seen here.
// what the import tables of a DLL and of the DLLs beside it that it needs name and neither its folder nor System32 has (nothing of them runs)
void MissingImports(const std::wstring& path, Names& seen, Names& missing) {
    if (!seen.insert(Lower(path)).second) return;
    HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!h) return;
    const auto* base = reinterpret_cast<const char*>(uintptr_t(h) & ~uintptr_t(3));   // the low bits mark the mapping's kind
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + rva); rva && d->Name; ++d) {
        const std::wstring n = Lower(Widen(base + d->Name)), own = JoinPath(ParentDir(path), n);
        if (FileExists(own)) MissingImports(own, seen, missing);
        else if (HMODULE s = LoadLibraryExW(n.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) FreeLibrary(s);
        else missing.insert(n);
    }
    FreeLibrary(h);
}
static bool OpenGuarded(const std::wstring& path, bool dataOnly, DWORD* err, Names* seen, Names* missing) {
    __try {
        HMODULE h = LoadLibraryExW(path.c_str(), nullptr, dataOnly ? LOAD_LIBRARY_AS_IMAGE_RESOURCE
                                   : LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        *err = h ? 0 : GetLastError();
        if (h) FreeLibrary(h);
        else if (*err == ERROR_MOD_NOT_FOUND) MissingImports(path, *seen, *missing);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool IsDll(const std::wstring& rel) { return rel.size() > 4 && _wcsicmp(rel.c_str() + rel.size() - 4, L".dll") == 0; }
int SelfTestRuntime(const std::wstring& dir, const std::wstring& outFile) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);   // a DLL's own LoadLibrary calls: System32 only, never PATH
    Manifest m = ReadManifest(dir);
    if (!m.valid) {   // a component's own folder: what the records name there, a user's file is not asked; no record: what lies there
        for (const auto& [id, r] : cl::Load(InstallDir())) for (const cl::File& one : r.files) if (fs::path rel = (fs::path(InstallDir()) / stored::Path(one.path)).lexically_relative(dir); !rel.empty() && *rel.begin() != L"..") m.files.push_back({ "", 0, rel.make_preferred().wstring() });
        std::erase_if(m.files, [&](const auto& x) { return !FileExists(JoinPath(dir, x.rel)); });
        if (m.files.empty()) for (const fs::path& rel : update::FilesBelow(dir)) m.files.push_back({ "", 0, rel.wstring() });
    }
    FILE* f = nullptr;
    if (m.files.empty() || _wfopen_s(&f, outFile.c_str(), L"wb") != 0 || !f) return kRuntimeNoList;
    const Names dataOnly = ManifestList(m, "data-only"), driver = ManifestList(m, "driver-dlls");
    int rc = 0;
    for (auto& mf : m.files) {
        if (!IsDll(mf.rel)) continue;
        const std::string rel = Narrow(mf.rel);
        DWORD err = 0;
        Names seen, missing;
        if (!OpenGuarded(JoinPath(dir, mf.rel), dataOnly.count(Lower(mf.rel)) != 0, &err, &seen, &missing)) {
            fprintf(f, "crash|%s\n", rel.c_str()); fflush(f); fclose(f);
            TerminateProcess(GetCurrentProcess(), kRuntimeFault);
        }
        std::string ours, drivers;
        for (auto& n : missing) (driver.count(n) ? drivers : ours) += " " + Narrow(n);
        const bool absent = ours.empty() && !drivers.empty();
        if (!err) fprintf(f, "ok|%s\n", rel.c_str());
        else if (absent) fprintf(f, "absent%s|%s\n", drivers.c_str(), rel.c_str());
        else { fprintf(f, "fail %lu%s%s|%s\n", err, ours.empty() ? "" : " needs", ours.c_str(), rel.c_str()); rc = kRuntimeFault; }
        fflush(f);
    }
    fputs("done\n", f);
    fclose(f);
    return rc;
}
// a load-check list: lower-case relative path -> its verdict; done = the list is complete
std::map<std::wstring, std::string> ReadLoadList(const std::wstring& file, bool* done) {
    std::map<std::wstring, std::string> r;
    std::string text;
    *done = false;
    if (!ReadFileBytes(file, text)) return r;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(pos, e - pos);
        pos = e + 1;
        if (line == "done") { *done = true; continue; }
        const size_t a = line.find('|');
        if (a != std::string::npos) r[Lower(Widen(line.substr(a + 1)))] = line.substr(0, a);
    }
    return r;
}
// what the runtime check counts (Lost, and why; Untried = passed; Silent: a clock ended the new files' check before its end, or the installed runtime's own before it came to the file that fails now): a DLL of the installed runtime that the new manifest lacks and does not name
// in its removed= key (|-separated relative paths); a fault of a DLL of the new runtime ("fail", "crash"). One rule for an update, a
// first install and a card change. Logged, not counted: "absent" (a graphics driver this PC does not have), and a fault this PC had
// before: the installed runtime's same file fails too, or one of its files needs the same missing DLL (e.g. a part of Windows).
// A list that broke off (a crash on another thread) counts only through a line written before.
// The first rule compares manifests only (files on disk that the installed manifest does not list are never looked at) and holds only
// when the installed runtime's manifest is our packaging's own: a runtime taken over from an existing install (source "existing
// install ...", extras "... from an existing install") or one without a manifest has no shipped file list to compare against, so
// files it may lack are not checked for that update (one log line says so).
update::Word RuntimeVerdict(const Manifest& oldM, const Manifest& newM, const std::wstring& oldList, const std::wstring& newList, const Ran& oldRan, const Ran& newRan) {
    Names have;
    for (auto& f : newM.files) have.insert(Lower(f.rel));
    // removed= (dropped on purpose) and optional= of either manifest (an add-on that may fail to download or be skipped here):
    // neither counts as dropped; a failed add-on is absent from the new manifest, so the installed one's optional= matters most
    Names removed = ManifestList(newM, "removed");
    removed.merge(ManifestList(newM, "optional")); removed.merge(ManifestList(oldM, "optional"));
    // a GPU vendor change swaps the installed runtime's vendor-only= DLLs on purpose: exempt them ONLY when the vendors differ
    // (both manifests name a vendor= and they differ); same vendor or a missing vendor= -> a vendor DLL that vanishes still
    // counts. A DLL every vendor's runtime has (not in vendor-only=) always counts.
    Names vendorSwap;
    {
        const std::string ov = oldM.get("vendor"), nv = newM.get("vendor");
        if (!ov.empty() && !nv.empty() && _stricmp(ov.c_str(), nv.c_str()) != 0) {
            vendorSwap = ManifestList(oldM, "vendor-only");
            Log::Writef(L"runtime load check: GPU vendor change (%s -> %s): the installed runtime's %zu vendor-only DLLs do not count as dropped",
                        Widen(ov).c_str(), Widen(nv).c_str(), vendorSwap.size());
        }
    }
    const bool shipped = oldM.valid && oldM.get("component") == "runtime" && oldM.get("source").rfind("existing install", 0) != 0 &&
                         oldM.get("extras").find("from an existing install") == std::string::npos;
    if (!shipped)
        Log::Write(L"runtime load check: the installed runtime was not packaged by " + PN + L" (no manifest of ours, or taken over from an existing install): files it may lack are not checked this time");
    else for (auto& f : oldM.files)
        if (IsDll(f.rel) && !have.count(Lower(f.rel)) && !removed.count(Lower(f.rel)) && !vendorSwap.count(Lower(f.rel))) return { update::Said::Lost, Narrow(L"the runtime lacks " + f.rel + L" (self-test 29)") };
    bool oldDone = false, newDone = false;
    auto o = ReadLoadList(oldList, &oldDone), n = ReadLoadList(newList, &newDone);
    if (!newDone) Log::Writef(L"runtime load check: the list of the new runtime is incomplete (%zu files)", n.size());
    for (auto& [rel, v] : n) {
        if (v == "ok") continue;
        const std::string_view lacking = " needs ";   // SelfTestRuntime's word before the missing DLLs
        const bool needs = v.find(lacking) != std::string::npos;
        const bool before = std::any_of(o.begin(), o.end(), [&, &rel = rel, &v = v](auto& i) { return i.second != "ok" && i.second.rfind("absent", 0) != 0 && (i.first == rel || (needs && i.second == v)); });
        if (before || v.rfind("absent", 0) == 0) { Log::Write(L"runtime load check: " + rel + L" is not loadable here (" + Widen(v) + (before ? L"; the installed runtime has the same fault)" : L": a graphics driver this PC does not have)") + L": not counted"); continue; }
        if (oldRan.code == kTimedOut && !oldDone && !o.count(rel)) { Log::Write(L"runtime load check: " + rel + L" does not load (" + Widen(v) + L"), and the installed runtime's own check was cut before it said so of its file: no verdict"); return { .said = update::Said::Silent, .why = update::kSayCut, .cut = oldRan.cut }; }
        return { update::Said::Lost, Narrow(L"a file of the runtime does not load (self-test 29: " + rel + L", " + Widen(v) + L")") };
    }
    if (newRan.code == kTimedOut && !newDone) return { .said = update::Said::Silent, .why = update::kSayCut, .cut = newRan.cut };   // what was not loaded is not known to load
    return {};
}
}  // namespace pm::updater
