// Contract check of the NVIDIA VRR policy (logic/vrr/policy.h) over a fake driver and a fake backup store: no NVAPI, no
// registry. Exit code 0 = every check passed. Build: cl /std:c++17 /EHsc /utf-8 vrr_nv_test.cpp
#include "../../logic/vrr/policy.h"
#include <cstdio>
#include <list>
#include <map>

using namespace pm::vrr;

namespace {
struct FP { std::wstring name; bool predefined = false, global = false; std::vector<std::wstring> apps; std::map<uint32_t, NvRead> vals; };
struct Fake : NvDrsIo {
    std::list<FP> ps; int sets = 0, saves = 0;
    FP* add(FP p) { ps.push_back(std::move(p)); return &ps.back(); }
    void* Find(const std::wstring& exe) override { for (auto& p : ps) if (!p.global) for (auto& a : p.apps) if (AppIsExe(a, exe)) return &p; return nullptr; }
    bool Facts(void* h, NvProfileFacts& f, uint32_t& s) override { auto* p = (FP*)h; f.predefined = p->predefined; f.isGlobalOrBase = p->global; f.profileName = p->name; f.apps = p->apps; s = uint32_t(p->vals.size()); return true; }
    bool Read(void* h, uint32_t id, NvRead& r) override { auto* p = (FP*)h; auto it = p->vals.find(id); r = it == p->vals.end() ? NvRead{} : it->second; return true; }
    bool Set(void* h, uint32_t id, uint32_t v) override { ++sets; ((FP*)h)->vals[id] = NvRead{ true, false, v }; return true; }
    bool Delete(void* h, uint32_t id) override { ((FP*)h)->vals.erase(id); return true; }
    bool RestoreDefault(void* h, uint32_t id) override { ((FP*)h)->vals[id] = NvRead{ true, true, 1 }; return true; }
    void* Create(const std::wstring& n, const std::wstring& a) override { FP p; p.name = n; p.apps = { a }; return add(p); }
    bool DeleteProfile(void*) override { return true; }
    bool Save() override { ++saves; return true; }
};
struct Store : NvBackupStore {
    std::map<std::wstring, NvRestoreRecord> m;
    std::vector<std::wstring> Keys() override { std::vector<std::wstring> k; for (auto& [x, y] : m) k.push_back(x); return k; }
    bool Load(const std::wstring& k, NvRestoreRecord& r) override { auto it = m.find(k); if (it == m.end()) return false; r = it->second; return true; }
    bool Save(const std::wstring& k, const NvRestoreRecord& r) override { m[k] = r; return true; }
    void Clear() override { m.clear(); }
};
int failed = 0;
void check(bool ok, const char* what) { std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failed; }
// NVIDIA's profile with FORCE_OFF as its default, and the gate 0x1077A11A of its own when gate >= 0
FP Predefined(const wchar_t* name, std::vector<std::wstring> apps, int gate)
{
    FP p; p.name = name; p.predefined = true; p.apps = std::move(apps);
    p.vals[kNvVrrAppOverrideId] = { true, true, 1 };
    if (gate >= 0) p.vals[kNvVrrGateId] = { true, true, uint32_t(gate) };
    return p;
}
}  // namespace

int main()
{
    const Player* hc = FindById(L"mpc-hc");
    const std::vector<NvTarget> t = { { hc, L"" } };
    {   // gate 0 on NVIDIA's profile (MPC, Unreal CRC: FIXED with ALLOW, R8): nothing written, nothing recorded, state 0, a note
        Fake d; Store s; FP* mpc = d.add(Predefined(L"Media Player Classic", { L"mpc-hc64.exe", L"vlc.exe" }, 0));
        const size_t before = mpc->vals.size();
        const NvApplyResult r = ApplyNv(d, s, t);
        check(r.written.empty() && r.gated.size() == 1 && d.sets == 0 && d.saves == 0 && s.m.empty() && mpc->vals.size() == before && !r.notes.empty(),
              "gate 0 on NVIDIA's profile: no write, no record, no save; reported as gated with a note");
        mpc->vals[kNvVrrModeId] = { true, false, 2 }; mpc->vals[kNvVrrRequestId] = { true, false, 2 }; mpc->vals[kNvVrrAppOverrideId] = { true, false, 0 };
        check(StateNv(d, t, L"mpc-hc64.exe") == 0, "gate 0: 2 / 2 + ALLOW still reads as off");
    }
    {   // the same profile without the gate (EA-like: ALLOW gives VRR, R7) and with the gate at 1: written as before
        for (int gate : { -1, 1 }) {
            Fake d; Store s; FP* mpc = d.add(Predefined(L"Media Player Classic", { L"mpc-hc64.exe" }, gate));
            const NvApplyResult r = ApplyNv(d, s, t);
            check(r.written.size() == 1 && r.gated.empty() && mpc->vals[kNvVrrAppOverrideId].value == 0 && mpc->vals[kNvVrrModeId].value == 2 && s.m.size() == 1
                  && StateNv(d, t, L"mpc-hc64.exe") == 1, gate < 0 ? "no gate: ALLOW + 2 / 2 written and recorded" : "gate 1: written as without the gate");
        }
    }
    {   // the gate counts only on NVIDIA's profile: a user profile with 1077A11A = 0 is not "gated" (the rule is the predefined record, R8)
        Fake d; Store s; FP own; own.name = L"Mine"; own.apps = { L"mpc-hc64.exe" }; own.vals[kNvVrrGateId] = { true, false, 0 }; d.add(own);
        NvProfileFacts f; uint32_t n = 0;
        check(NvFacts(d, d.Find(L"mpc-hc64.exe"), f, n) && f.found && !f.gated && PlanNv(*hc, f, L"").kind == NvPlanKind::UseOwn, "a user's profile is never gated");
    }
    std::printf("%s\n", failed ? "FAILED" : "ALL PASS");
    return failed ? 1 : 0;
}
