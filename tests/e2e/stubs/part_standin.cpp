// part_standin.cpp: an engine part whose role is its folder's name, "p-<now>-<oldest>[-<flaw>]" (method_host_test.cpp copies this DLL into
// one folder per row). One method "stand.in". Flaws: noout (no recordOut), needs (asks for shaders), other (names itself another id),
// none (brings no method), long (a table longer than the host knows), short (a table that ends before `report`), throws (recordOut throws),
// shut (open fails), holds (open does not come back), dies (open reads where nothing is), wakes (it does so once the player gave the open up), quits (open ends the process), moves (the record beside its folder says "moving" from the moment the DLL is in the process).
#include "engine/modules/common/part.h"
#include "base/utf8.h"
#include "logic/install_root.h"
#include "part_standin.h"
#include "veyra/RuntimePaths.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {
std::string role;
bool flaw(const char* f) { return role.ends_with(std::string("-") + f); }
uint32_t opened = 0;
struct Moves {
    Moves() {
        HMODULE self = nullptr;
        wchar_t path[MAX_PATH * 4]{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&opened), &self);
        GetModuleFileNameW(self, path, DWORD(std::size(path)));
        const std::filesystem::path folder = std::filesystem::path(path).parent_path(), record = folder.parent_path() / pm::install_root::kComponentsStateJsonA;
        if (!folder.native().ends_with(L"-moves")) return;
        std::ifstream in(record, std::ios::binary);
        std::string text{std::istreambuf_iterator<char>(in), {}};
        in.close();
        for (size_t at = 0; (at = text.find("\"status\"", at)) != text.npos; at += 24) text.insert(at, "\"moving\": true, ");
        std::ofstream(record, std::ios::binary) << text;
    }
} const moves;
int32_t probe(const PmOpen*, PmProbe* out) { PmProbe p{}; p.flags = PM_PROBE_RUNS; pmGive(out, &p, sizeof p); return PM_DONE; }
int32_t open(const PmOpen* from, void** h) {
    if (HANDLE e = standin::event(standin::kReached)) { SetEvent(e); CloseHandle(e); }
    if (flaw("shut")) return PM_FAILED;
    if (flaw("holds")) Sleep(INFINITE);
    if (flaw("wakes")) WaitForSingleObject(standin::event(standin::kGivenUp), INFINITE);
    if (flaw("dies") || flaw("wakes")) opened = *static_cast<uint32_t* volatile>(nullptr);
    if (flaw("quits")) std::exit(3);
    opened = pushmpc::part::taken(from).width;
    *h = &opened;
    return PM_DONE;
}
void close(void*, int32_t) {}
int32_t recordOut(void*, const PmStep*) { return pushmpc::part::guarded([] { if (flaw("throws")) throw std::runtime_error("planted"); return PM_DONE; }); }
int32_t state(void*, PmState* out) { PmState s{}; s.modelWidth = opened; pushmpc::part::put(s.version, role); pmGive(out, &s, sizeof s); return PM_DONE; }
uint32_t report(void*, PmItem*, uint32_t) { return 0; }
int32_t recordBox(void*, const PmStep* from) { opened = pushmpc::part::taken(from).box.right; return PM_DONE; }   // state tells it
}  // namespace

extern "C" __declspec(dllexport) const PmPart* pm_part_methods(const PmHost* h) {
    pushmpc::part::keepHost(h);
    role = pm::stored::Text(veyra::runtime::shaderDirectory().parent_path().filename());   // the host's path service at work
    unsigned now = 0, oldest = 0;
    (void)sscanf_s(role.c_str(), "p-%u-%u", &now, &oldest);
    static struct { PmMethod m; uint64_t later[4]; } method;
    method.m = {sizeof(PmMethod), uint16_t(now), uint16_t(oldest), "stand.in", {}, {}, probe, open, close, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                flaw("noout") ? nullptr : recordOut, nullptr, nullptr, state, report, recordBox};
    if (flaw("long")) method.m.size = uint32_t(sizeof method);
    if (flaw("short")) method.m.size = uint32_t(offsetof(PmMethod, report));
    static const PmMethod* const list[] = {&method.m};
    static PmPart part;
    part = {sizeof part, uint16_t(now), uint16_t(oldest), flaw("other") ? "somebody" : role.c_str(), "", flaw("needs") ? uint32_t(PM_PART_SHADERS) : 0u,
            flaw("none") ? 0u : 1u, list};
    return &part;
}
