// Contract check of the NVIDIA VRR policy (logic/vrr/policy.h) over a fake driver and a fake backup store: no NVAPI, no
// registry. Exit code 0 = every check passed. Build: cl /std:c++20 /EHsc /utf-8 vrr_nv_test.cpp
#include "../../logic/vrr/policy.h"
#include <cstdio>
#include <list>
#include <map>
#include <format>
#include <cwchar>
#include <iterator>

using namespace pm::vrr;
namespace vrr = pm::vrr;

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
// The NVIDIA policy rows moved from filter/tools/auto_test.cpp (VRR2, VRR-R1, VRR-R1b, VRR-R1c) with their fake driver.
int movedFails = 0;
void check(bool ok, const wchar_t* what, const std::wstring& detail = L"")
{
    std::wprintf(L"%ls  %ls%ls%ls\n", ok ? L"PASS" : L"FAIL", what, detail.empty() ? L"" : L"  ", detail.c_str());
    movedFails += ok ? 0 : 1;
}
void MovedRows()
{
    {
        const std::wstring hc = L"mpc-hc64.exe";
        // R1b: the user chose "Use NVIDIA's profile" (12-07): NVIDIA's own profile is now written (two values, exact restore)
        using vrr::NvPlanKind;
        const vrr::Player& hcRow = *vrr::FindById(L"mpc-hc");
        auto facts = [](bool found, bool pre, std::vector<std::wstring> apps, bool glob = false) { vrr::NvProfileFacts f; f.found = found; f.predefined = pre; f.apps = std::move(apps); f.isGlobalOrBase = glob; f.profileName = L"P"; return f; };
        auto name = [](NvPlanKind k) { return k == NvPlanKind::UseOwn ? L"use" : k == NvPlanKind::CreateOwn ? L"create" : k == NvPlanKind::WriteIntoNvidia ? L"into-nvidia" : k == NvPlanKind::Refuse ? L"refuse" : L"other"; };
        const NvPlanKind own = vrr::PlanNv(hcRow, facts(true, false, { L"MPC-HC64.EXE" }), L"").kind, path = vrr::PlanNv(hcRow, facts(true, false, { L"C:\\Players\\mpc-hc64.exe" }), L"").kind;
        const NvPlanKind none = vrr::PlanNv(hcRow, facts(false, false, {}), L"").kind, pre = vrr::PlanNv(hcRow, facts(true, true, { hc }), L"").kind;
        const NvPlanKind shared = vrr::PlanNv(hcRow, facts(true, false, { hc, L"mpc-hc.exe" }), L"").kind, other = vrr::PlanNv(hcRow, facts(true, false, { L"xmpc-hc64.exe" }), L"").kind;
        const NvPlanKind glob = vrr::PlanNv(hcRow, facts(true, false, { hc }, true), L"").kind;
        check(own == NvPlanKind::UseOwn && path == NvPlanKind::UseOwn && none == NvPlanKind::CreateOwn,
              L"VRR2 apply: own single-program profile (name or path, any case) is written; none: a profile is made",
              std::format(L"own {} path {} none {}", name(own), name(path), name(none)));
        check(pre == NvPlanKind::WriteIntoNvidia && shared == NvPlanKind::Refuse && other == NvPlanKind::Refuse && glob == NvPlanKind::Refuse,
              L"VRR2 apply: NVIDIA's own profile -> its two values; user-shared / another program's / global refused",
              std::format(L"predefined {} shared {} other {} global {}", name(pre), name(shared), name(other), name(glob)));
        // sensitivity: the same multi-program profile without the predefined flag is the user's -> refused (row FAILS if the flag is ignored)
        const NvPlanKind preBlind = vrr::PlanNv(hcRow, facts(true, false, { hc, L"vlc.exe" }), L"").kind, preFlag = vrr::PlanNv(hcRow, facts(true, true, { hc, L"vlc.exe" }), L"").kind;
        check(preBlind == NvPlanKind::Refuse && preFlag == NvPlanKind::WriteIntoNvidia, L"VRR2 apply sensitivity: the predefined flag alone decides that row (no flag: refused)",
              std::format(L"{} / {}", name(preBlind), name(preFlag)));
        const std::wstring vOk = VerifyNote(hc, 2, 2, 1, 1, 1, 1), vGlob = VerifyNote(hc, 2, 2, 1, 1, 2, 1), vApp = VerifyNote(hc, 1, 2, -1, -1, -1, -1);
        check(vOk.empty() && vGlob.find(L"global profile changed") != std::wstring::npos && vApp.find(L"read back 1 / 2") != std::wstring::npos,
              L"VRR2 verify: 2/2 read back and global unchanged = clean; a global change or a wrong value is reported",
              std::format(L"ok '{}' | glob '{}' | app '{}'", vOk, vGlob, vApp));
        check(std::size(kNvPlayers) == 6 && AppIsExe(L"C:/x/vlc.exe", L"vlc.exe") && !AppIsExe(L"myvlc.exe", L"vlc.exe"),
              L"VRR2 players: MPC-HC, MPC-BE, PotPlayer, mpv, mpv.net, VLC; exe match needs a path separator");
        // ---- VRR-R1: the shared VRR model (pm::vrr, pure; fakes for every driver fact) ----
        {
            using namespace pm::vrr;
            auto tn = [](Tri t) { return t == Tri::Yes ? L"yes" : t == Tri::No ? L"no" : L"unknown"; };
            // 1 capability alone never counts
            const VrrView capOnly = Make(Backend::NvDrs, Tri::Yes, Tri::No, Tri::Yes, L""), capUnk = Make(Backend::NvDrs, Tri::Yes, Tri::Unknown, Tri::Yes, L"");
            check(capOnly.active == Tri::No && capUnk.active == Tri::Unknown && !CountsForAuto(capOnly) && !CountsForAuto(capUnk),
                  L"VRR-R1 core: capable but not on -> active no; on unknown -> unknown; neither counts for Auto",
                  std::format(L"off {} | unknown {}", tn(capOnly.active), tn(capUnk.active)));
            // 2 NVIDIA fullscreen-only scope
            const VrrView n11w = DecideNv(Tri::Yes, 1, 1, false, true), ndefw = DecideNv(Tri::Yes, -1, -1, false, false), n11f = DecideNv(Tri::Yes, 1, 1, true, false),
                          n22w = DecideNv(Tri::Yes, 2, 2, false, false), n21w = DecideNv(Tri::Yes, 2, 1, false, false);
            check(n11w.active == Tri::No && ndefw.active == Tri::No && n11f.active == Tri::Yes && n22w.active == Tri::Yes && n21w.active == Tri::No && !n11w.fixes.empty() && n22w.fixes.empty(),
                  L"VRR-R1 NVIDIA: fullscreen-only scope windowed -> no (running elsewhere ignored); fullscreen -> yes; 2/2 windowed -> yes",
                  std::format(L"1/1 win {} default win {} 1/1 fs {} 2/2 win {} 2/1 win {}; how '{}'", tn(n11w.active), tn(ndefw.active), tn(n11f.active), tn(n22w.active), tn(n21w.active), n11w.how));
            // 3 macOS: the mode alone is not running
            const VrrView mw = DecideMac(true, false, false), mf = DecideMac(true, true, false), moff = DecideMac(false, true, false), mpro = DecideMac(true, false, true);
            check(mw.active == Tri::No && mf.active == Tri::Yes && moff.active == Tri::No && mpro.active == Tri::Unknown,
                  L"VRR-R1 macOS: variable mode + windowed -> no; full screen -> yes; mode off -> no; ProMotion windowed -> unknown",
                  std::format(L"win {} fs {} off {} promotion {}", tn(mw.active), tn(mf.active), tn(moff.active), tn(mpro.active)));
            // 4 DRM: only the player's CRTC counts
            const std::vector<DrmCrtc> two = { { 41, true, 1 }, { 42, true, 0 } }, one = { { 41, true, 1 }, { 42, false, 0 } };
            const VrrView dOther = DecideDrm(two, 42), dOwn = DecideDrm(two, 41), dUnk = DecideDrm(two, 0), dOne = DecideDrm(one, 0);
            bool anyOn = false; for (const auto& c : two) anyOn |= c.active && c.vrrEnabled == 1;   // sensitivity: the old any-CRTC rule says yes
            check(dOther.active == Tri::No && dOwn.active == Tri::Yes && dUnk.active == Tri::Unknown && dOne.active == Tri::Yes && anyOn,
                  L"VRR-R1 DRM: other CRTC's VRR not counted; own on -> yes; 2 active + player unknown -> unknown; 1 active -> yes",
                  std::format(L"other {} own {} unknown {} single {}; any-CRTC rule {}", tn(dOther.active), tn(dOwn.active), tn(dUnk.active), tn(dOne.active), anyOn));
            // 5 NVIDIA's predefined profile: our two values only, one plan + record per profile, exact restore
            const Player* hc = FindById(L"mpc-hc"); const Player* vlcP = FindById(L"vlc"); const Player* be = FindById(L"mpc-be");
            NvProfileFacts mpcProf; mpcProf.found = true; mpcProf.predefined = true; mpcProf.profileName = L"Media Player Classic";
            mpcProf.apps = { L"mpc-hc64.exe", L"mplayerc.exe", L"mpc-be.exe", L"mpc-hc.exe" };
            const NvPlan pHc = PlanNv(*hc, mpcProf, L""), pAgain = PlanNv(*hc, mpcProf, L"", { L"media player classic" });
            NvProfileFacts noPre = mpcProf; noPre.predefined = false;
            const NvPlan pShared = PlanNv(*hc, noPre, L"");   // sensitivity: the predefined flag alone flips write-into-NVIDIA to refuse
            NvProfileFacts none; const NvPlan pBe = PlanNv(*be, none, L"");
            check(pHc.kind == NvPlanKind::WriteIntoNvidia && pHc.key == L"Media Player Classic" && pAgain.kind == NvPlanKind::Skip && pShared.kind == NvPlanKind::Refuse && pBe.kind == NvPlanKind::CreateOwn,
                  L"VRR-R1 NVIDIA plan: in NVIDIA's profile -> write into it, once per profile; unflagged -> refuse; none -> own",
                  std::format(L"hc {} again {} unflagged {} be {}", int(pHc.kind), int(pAgain.kind), int(pShared.kind), int(pBe.kind)));
            const OldValue absent{}, user1{ OldOrigin::UserSet, 1 }, nvDef{ OldOrigin::NvidiaDefault, 1 };
            const NvRestoreRecord rec{ L"Media Player Classic", L"mpc-hc64.exe", false, absent, absent };
            const NvRestoreStep s0 = RestoreStep(rec.mode, 2, 2), s1 = RestoreStep(user1, 2, 2), s2 = RestoreStep(nvDef, 2, 2), s3 = RestoreStep(user1, 1, 2), s4 = RestoreStep(absent, -1, 2);
            check(!rec.created && s0 == NvRestoreStep::Delete && s1 == NvRestoreStep::SetOld && s2 == NvRestoreStep::RestoreNvidiaDefault && s3 == NvRestoreStep::KeepUsersChange && s4 == NvRestoreStep::KeepUsersChange,
                  L"VRR-R1 NVIDIA restore: absent -> delete; user value -> set; NVIDIA default -> its default; changed since -> kept",
                  std::format(L"{} {} {} {} {}", int(s0), int(s1), int(s2), int(s3), int(s4)));
            // 6 mpv: never by bare name (SVP's mpv shares it)
            const Player* mpvP = FindById(L"mpv"); const Player* own = FindById(L"mpv-native");
            NvProfileFacts mpvPre; mpvPre.found = true; mpvPre.predefined = true; mpvPre.profileName = L"mpv"; mpvPre.apps = { L"mpv.exe" };
            NvProfileFacts mpvOwn = mpvPre; mpvOwn.predefined = false;
            const NvPlan m0 = PlanNv(*mpvP, none, L""), m1 = PlanNv(*mpvP, mpvPre, L""), m2 = PlanNv(*mpvP, mpvOwn, L""), m3 = PlanNv(*own, none, L"C:\\PushMPC\\mpv-native\\mpv.exe"), m4 = PlanNv(*own, none, L"");
            auto bare = [](const NvPlan& x) { return x.kind == NvPlanKind::CreateOwn || x.kind == NvPlanKind::UseOwn || x.kind == NvPlanKind::WriteIntoNvidia; };
            check(!bare(m0) && !bare(m1) && !bare(m2) && !bare(m4) && m0.kind == NvPlanKind::Skip && m3.kind == NvPlanKind::CreateByPath && m3.untested && m3.key.find(L"mpv-native") != std::wstring::npos,
                  L"VRR-R1 NVIDIA plan: mpv.exe never by bare name; PushMPC's own mpv only by full path (untested)",
                  std::format(L"none {} nv {} own {} path {} nopath {}", int(m0.kind), int(m1.kind), int(m2.kind), int(m3.kind), int(m4.kind)));
            // 7 the table
            bool idsUnique = true, nvIn = true;
            for (size_t i = 0; i < std::size(kPlayers); ++i) for (size_t j = i + 1; j < std::size(kPlayers); ++j) idsUnique &= !IEq(kPlayers[i].id, kPlayers[j].id);
            for (const wchar_t* e : kNvPlayers) nvIn &= FindByExe(e) != nullptr;
            check(idsUnique && nvIn && hc->nv == NvKind::NvidiaPredefined && hc->blt && FindByExe(L"MPV.EXE") == mpvP && mpvP->nv == NvKind::SharedName && own->nv == NvKind::SharedName && vlcP && !FindByExe(L"svp.exe"),
                  L"VRR-R1 players: one table, unique ids, every G-SYNC writer exe in it; MPC-HC NVIDIA-profiled + blt; mpv shared",
                  std::format(L"{} rows", std::size(kPlayers)));
            // 8 AMD
            const VrrView aOn = DecideAmd(true, true, true, true, Tri::Unknown), aWin = DecideAmd(true, true, true, false, Tri::Unknown), aGame = DecideAmd(true, true, true, true, Tri::No);
            check(aOn.active == Tri::Yes && aWin.active == Tri::No && aGame.active == Tri::No && aGame.fixes.size() == 1 && aGame.fixes[0].action == FixAction::WriteAuto && aGame.fixes[0].untestedOnHardware,
                  L"VRR-R1 AMD: on + covers -> yes; windowed -> no; game profile off -> no + automatic per-app fix (untested HW)",
                  std::format(L"on {} win {} game-off {}", tn(aOn.active), tn(aWin.active), tn(aGame.active)));
            // 9 OS fixes: Windows per-program only once proven (full path), else a pointer to the global switch; KDE rule asked once
            const auto wYes = OsFixes(*hc, kWin, Tri::Yes, L"C:\\Program Files\\MPC-HC\\mpc-hc64.exe", false), wUnk = OsFixes(*hc, kWin, Tri::Unknown, L"C:\\x\\mpc-hc64.exe", false);
            const auto kde = OsFixes(*mpvP, kLinux, Tri::Unknown, L"", true), wMpv = OsFixes(*mpvP, kWin, Tri::Yes, L"C:\\x\\mpv.exe", false);
            check(wYes.size() == 1 && wYes[0].perApp && wYes[0].action == FixAction::WriteAuto && wYes[0].key.find(L"\\MPC-HC\\") != std::wstring::npos
                  && wUnk.size() == 1 && !wUnk[0].perApp && wUnk[0].action == FixAction::PointOnly && kde.size() == 1 && kde[0].action == FixAction::AskOnce && kde[0].key == L"mpv" && wMpv.empty(),
                  L"VRR-R1 OS fixes: Windows per-program by full path only once proven, else point to global; KDE rule asked once; flip players none",
                  std::format(L"win yes {} unknown {} kde {} mpv-win {}", wYes.size(), wUnk.size(), kde.size(), wMpv.size()));
            // ---- VRR-R1b: the NVIDIA writer engine over a fake driver + fake backup store (no NVAPI, no registry) ----
            struct FP { std::wstring name; bool predefined = false, global = false, alive = true; std::vector<std::wstring> apps; std::map<uint32_t, NvRead> vals; uint32_t extra = 0; };
            struct Fake : NvDrsIo {
                std::list<FP> ps; int creates = 0, restoreDefaults = 0, saves = 0, deletesProfile = 0, sets = 0; bool facts = true, findGlobal = false; std::wstring unreadable;
                FP* add(FP p) { ps.push_back(std::move(p)); return &ps.back(); }
                void* Find(const std::wstring& exe) override { for (auto& p : ps) if (p.alive && (!p.global || findGlobal)) for (auto& a : p.apps) if (AppIsExe(a, exe) || IEq(a, exe)) return &p; return nullptr; }
                bool Facts(void* h, NvProfileFacts& f, uint32_t& s) override { auto* p = (FP*)h; if (!facts || p->name == unreadable) return false; f.predefined = p->predefined; f.isGlobalOrBase = p->global; f.profileName = p->name; f.apps = p->apps; s = uint32_t(p->vals.size()) + p->extra; return true; }
                bool Read(void* h, uint32_t id, NvRead& r) override { auto* p = (FP*)h; auto it = p->vals.find(id); r = it == p->vals.end() ? NvRead{} : it->second; return true; }
                bool Set(void* h, uint32_t id, uint32_t v) override { ++sets; ((FP*)h)->vals[id] = NvRead{ true, false, v }; return true; }
                bool Delete(void* h, uint32_t id) override { ((FP*)h)->vals.erase(id); return true; }
                bool RestoreDefault(void* h, uint32_t id) override { ++restoreDefaults; ((FP*)h)->vals[id] = NvRead{ true, true, 1 }; return true; }
                void* Create(const std::wstring& n, const std::wstring& a) override { ++creates; FP p; p.name = n; p.apps = { a }; return add(p); }
                bool DeleteProfile(void* h) override { ++deletesProfile; ((FP*)h)->alive = false; return true; }
                bool Save() override { ++saves; return true; }
            };
            struct Store : NvBackupStore {
                std::map<std::wstring, NvRestoreRecord> m; int saves = 0;
                std::vector<std::wstring> Keys() override { std::vector<std::wstring> k; for (auto& [x, y] : m) k.push_back(x); return k; }
                bool Load(const std::wstring& k, NvRestoreRecord& r) override { auto it = m.find(k); if (it == m.end()) return false; r = it->second; return true; }
                bool Save(const std::wstring& k, const NvRestoreRecord& r) override { ++saves; m[k] = r; return true; }
                void Clear() override { m.clear(); }
            };
            const Player* pot = FindById(L"potplayer");
            auto world = [&](Fake& d) {
                FP g; g.name = L"Base Profile"; g.global = true; g.vals[kNvVrrModeId] = { true, true, 1 }; g.vals[kNvVrrRequestId] = { true, true, 1 }; d.add(g);
                FP mpc; mpc.name = L"Media Player Classic"; mpc.predefined = true; mpc.apps = { L"mpc-hc64.exe", L"mpc-hc.exe", L"vlc.exe" }; mpc.vals[kNvVrrModeId] = { true, true, 1 }; mpc.extra = 3; d.add(mpc);
                FP sh; sh.name = L"My players"; sh.apps = { L"mpc-be64.exe", L"other.exe" }; d.add(sh);
            };
            auto globalSame = [](Fake& d) { const FP& g = d.ps.front(); return g.vals.at(kNvVrrModeId).value == 1 && g.vals.at(kNvVrrRequestId).value == 1 && g.vals.size() == 2; };
            auto val = [](FP* p, uint32_t id) { auto it = p->vals.find(id); return it == p->vals.end() ? -1 : int(it->second.value); };
            {   // 1 + 2 + 5 + 9: into NVIDIA's profile once; shared + global left alone; state 0 -> 1
                Fake d; world(d); Store s; FP* mpc = &*std::next(d.ps.begin()); FP* sh = &*std::next(d.ps.begin(), 2);
                const std::vector<NvTarget> t = { { hc, L"" }, { vlcP, L"" }, { be, L"" } };
                const int st0 = StateNv(d, t, L"mpc-hc64.exe");
                const NvApplyResult r = ApplyNv(d, s, t);
                const int st1 = StateNv(d, t, L"mpc-hc64.exe");
                const bool one = s.m.size() == 1 && s.m.count(L"Media Player Classic") == 1;
                const NvRestoreRecord rec = one ? s.m.begin()->second : NvRestoreRecord{};
                check(one && rec.mode.origin == OldOrigin::NvidiaDefault && rec.mode.value == 1 && rec.request.origin == OldOrigin::Absent && !rec.created && val(mpc, kNvVrrModeId) == 2 && val(mpc, kNvVrrRequestId) == 2 && d.creates == 0 && globalSame(d),
                      L"VRR-R1b apply: into NVIDIA's profile, record per profile (NVIDIA default / absent), global untouched",
                      std::format(L"records {} mode {} req {} creates {}", s.m.size(), val(mpc, kNvVrrModeId), val(mpc, kNvVrrRequestId), d.creates));
                check(r.written.size() == 1 && r.written[0] == L"mpc-hc64.exe" && s.saves == 1 && d.saves == 1,
                      L"VRR-R1b apply: two players in one NVIDIA profile -> written and recorded once",
                      std::format(L"written {} record saves {} driver saves {}", r.written.size(), s.saves, d.saves));
                check(sh->vals.empty() && r.notes.size() >= 1 && globalSame(d),
                      L"VRR-R1b apply: the user's shared profile is refused (no write, no record); global never written",
                      std::format(L"shared vals {} notes {}", sh->vals.size(), r.notes.size()));
                check(st0 == 0 && st1 == 1, L"VRR-R1b state: host in NVIDIA's profile counts once written (0 before, 1 after)", std::format(L"{} -> {}", st0, st1));
                // 10: a second apply keeps the first record (not our 2s)
                const NvApplyResult r2 = ApplyNv(d, s, t);
                check(r2.written.size() == 1 && s.m.size() == 1 && s.m.begin()->second.mode.origin == OldOrigin::NvidiaDefault && s.m.begin()->second.request.origin == OldOrigin::Absent && s.saves == 1,
                      L"VRR-R1b apply again: the first record is kept (old values not replaced by ours)", std::format(L"record saves {}", s.saves));
                // 6: restore -> NVIDIA default through the driver call, absent deleted, records cleared
                std::vector<std::wstring> kept;
                const bool ok = RestoreNv(d, s, kept);
                check(ok && d.restoreDefaults == 1 && mpc->vals.count(kNvVrrModeId) && mpc->vals[kNvVrrModeId].isNvidiaDefault && !mpc->vals.count(kNvVrrRequestId) && s.m.empty() && kept.empty() && globalSame(d),
                      L"VRR-R1b restore: NVIDIA default back through the driver, absent deleted, backup cleared",
                      std::format(L"ok {} defaults {} req {} records {}", ok, d.restoreDefaults, val(mpc, kNvVrrRequestId), s.m.size()));
            }
            {   // VRR-R5: NVIDIA's G-SYNC app override 0x10A879CF (FORCE_OFF 1 as NVIDIA's default on its MPC profile) -> ALLOW 0, restored
                auto mk = [&](Fake& d) { world(d); FP* mpc = &*std::next(d.ps.begin()); mpc->vals[kNvVrrAppOverrideId] = { true, true, 1 }; return mpc; };
                const std::vector<NvTarget> t = { { hc, L"" } };
                Fake d; FP* mpc = mk(d); Store s;
                mpc->vals[kNvVrrModeId] = { true, false, 2 }; mpc->vals[kNvVrrRequestId] = { true, false, 2 };   // 2 / 2 but FORCE_OFF
                const int stBlocked = StateNv(d, t, L"mpc-hc64.exe");
                mpc->vals[kNvVrrModeId] = { true, true, 1 }; mpc->vals.erase(kNvVrrRequestId);
                const NvApplyResult r = ApplyNv(d, s, t);
                const int st1 = StateNv(d, t, L"mpc-hc64.exe");
                const NvRestoreRecord rec = s.m.count(L"Media Player Classic") ? s.m[L"Media Player Classic"] : NvRestoreRecord{};
                const NvRegVals enc = EncodeRecord(rec);
                std::wstring encStr; for (const auto& [k, v] : enc) if (k == L"10A879CF") encStr = v.str;
                const NvRestoreRecord back = DecodeRecord(L"Media Player Classic", enc);
                check(r.written.size() == 1 && val(mpc, kNvVrrAppOverrideId) == 0 && !mpc->vals[kNvVrrAppOverrideId].isNvidiaDefault && rec.appOverride.origin == OldOrigin::NvidiaDefault && rec.appOverride.value == 1
                      && encStr == L"nvidia-default:00000001" && back.appOverride.origin == OldOrigin::NvidiaDefault && back.appOverride.value == 1 && globalSame(d),
                      L"VRR-R5 apply: NVIDIA's G-SYNC override FORCE_OFF -> ALLOW 0, recorded as nvidia-default:00000001 (round trip), global untouched",
                      std::format(L"override {} record \"{}\" back {}", val(mpc, kNvVrrAppOverrideId), encStr, int(back.appOverride.origin)));
                check(stBlocked == 0 && st1 == 1, L"VRR-R5 state: 2 / 2 under NVIDIA's FORCE_OFF override reads 0; after apply 1", std::format(L"{} -> {}", stBlocked, st1));
                std::vector<std::wstring> kept;
                const int defs0 = d.restoreDefaults;
                const bool ok = RestoreNv(d, s, kept);
                check(ok && d.restoreDefaults == defs0 + 2 && val(mpc, kNvVrrAppOverrideId) == 1 && mpc->vals[kNvVrrAppOverrideId].isNvidiaDefault && !mpc->vals.count(kNvVrrRequestId) && s.m.empty() && kept.empty() && globalSame(d),
                      L"VRR-R5 restore: NVIDIA's override default (FORCE_OFF 1) back through the driver call",
                      std::format(L"ok {} defaults {} override {}", ok, d.restoreDefaults - defs0, val(mpc, kNvVrrAppOverrideId)));
                struct NoDef : Fake { bool RestoreDefault(void*, uint32_t) override { return false; } };
                NoDef d2; FP* m2 = mk(d2); Store s2;
                ApplyNv(d2, s2, t);
                std::vector<std::wstring> kept2;
                const bool ok2 = RestoreNv(d2, s2, kept2);
                check(ok2 && val(m2, kNvVrrAppOverrideId) == 1 && val(m2, kNvVrrModeId) == 1 && s2.m.empty() && globalSame(d2),
                      L"VRR-R5 restore without the driver's default call: the recorded NVIDIA value 1 is set back", std::format(L"override {}", val(m2, kNvVrrAppOverrideId)));
                Fake d3; FP* m3 = mk(d3); Store s3;
                ApplyNv(d3, s3, t);
                m3->vals[kNvVrrAppOverrideId] = { true, false, 2 };   // the user picks another G-SYNC override after our write
                std::vector<std::wstring> kept3;
                const bool ok3 = RestoreNv(d3, s3, kept3);
                check(ok3 && val(m3, kNvVrrAppOverrideId) == 2 && kept3.size() == 1 && val(m3, kNvVrrModeId) == 1 && globalSame(d3),
                      L"VRR-R5 restore: a user's later override change is kept, the other ids restored", std::format(L"override {} kept {}", val(m3, kNvVrrAppOverrideId), kept3.size()));
                Fake d4; world(d4); Store s4;   // own profile: three values of ours, still deleted on restore
                ApplyNv(d4, s4, { { pot, L"" } });
                FP* made = &d4.ps.back();
                const int ov = val(made, kNvVrrAppOverrideId);
                std::vector<std::wstring> kept4;
                const bool ok4 = RestoreNv(d4, s4, kept4);
                check(ok4 && ov == 0 && made->vals.size() == 3 && !made->alive && d4.deletesProfile == 1 && kept4.empty() && globalSame(d4),
                      L"VRR-R5 restore: PushMPC's own profile with the three G-SYNC values is still deleted", std::format(L"override {} alive {}", ov, made->alive));
            }
            {   // 3 + user value + changed since: PotPlayer without a profile; mpc-hc profile with a user value that the user changes later
                Fake d; world(d); Store s; FP* mpc = &*std::next(d.ps.begin()); mpc->vals[kNvVrrModeId] = { true, false, 0 }; mpc->vals[kNvVrrRequestId] = { true, false, 1 };
                const std::vector<NvTarget> t = { { hc, L"" }, { pot, L"" } };
                ApplyNv(d, s, t);
                FP* made = &d.ps.back();
                check(d.creates == 1 && made->name == L"PushMPC PotPlayerMini64.exe" && made->apps.size() == 1 && s.m.count(L"PushMPC PotPlayerMini64.exe") && s.m[L"PushMPC PotPlayerMini64.exe"].created && val(made, kNvVrrModeId) == 2,
                      L"VRR-R1b apply: no profile -> one of PushMPC's own (one program), recorded as created", std::format(L"creates {} name {}", d.creates, made->name));
                mpc->vals[kNvVrrRequestId] = { true, false, 0 };   // the user changes it after our write
                std::vector<std::wstring> kept;
                const bool ok = RestoreNv(d, s, kept);
                check(ok && val(mpc, kNvVrrModeId) == 0 && val(mpc, kNvVrrRequestId) == 0 && !made->alive && kept.size() == 1 && s.m.empty(),
                      L"VRR-R1b restore: user value set back, user's later change kept, our own profile deleted",
                      std::format(L"mode {} req {} ours alive {} kept {}", val(mpc, kNvVrrModeId), val(mpc, kNvVrrRequestId), made->alive, kept.size()));
            }
            {   // 4: mpv never by bare name; own mpv by path is not executed (untested)
                Fake d; world(d); Store s;
                FP svp; svp.name = L"SVP mpv"; svp.apps = { L"mpv.exe" }; FP* svpP = d.add(svp);
                const NvApplyResult r = ApplyNv(d, s, { { mpvP, L"" }, { own, L"C:\\PushMPC\\mpv-native\\mpv.exe" } });
                bool anyMpv = false; for (auto& p : d.ps) if (p.alive && p.name.find(L"PushMPC") != std::wstring::npos) anyMpv = true;
                check(d.creates == 0 && !anyMpv && svpP->vals.empty() && s.m.empty() && r.written.empty() && r.notes.size() == 2,
                      L"VRR-R1b apply: mpv.exe never written by bare name; PushMPC's own mpv by path not executed (untested)",
                      std::format(L"creates {} notes {}", d.creates, r.notes.size()));
                // unreadable facts: skipped before planning
                Fake u; world(u); u.facts = false; Store s2;
                const NvApplyResult ru = ApplyNv(u, s2, { { hc, L"" } });
                check(ru.written.empty() && s2.m.empty() && u.creates == 0, L"VRR-R1b apply: an unreadable profile is left alone (no record, no create)");
            }
            {   // 8: old per-exe records (earlier builds): bare mpv.exe Created=1 -> our profile deleted; a foreign one never; DWORD -> set back
                Fake d; world(d); Store s;
                FP old; old.name = L"PushMPC mpv.exe"; old.apps = { L"mpv.exe" }; old.vals[kNvVrrModeId] = { true, false, 2 }; old.vals[kNvVrrRequestId] = { true, false, 2 }; FP* oldP = d.add(old);
                FP beP; beP.name = L"MPC-BE"; beP.apps = { L"mpc-be64.exe" }; beP.vals[kNvVrrModeId] = { true, false, 2 }; beP.vals[kNvVrrRequestId] = { true, false, 2 };
                d.ps.erase(std::next(d.ps.begin(), 2));   // drop the shared profile so mpc-be64.exe has its own
                FP* beQ = d.add(beP);
                FP foreign; foreign.name = L"Someone's kodi"; foreign.apps = { L"kodi.exe" }; foreign.vals[kNvVrrModeId] = { true, false, 2 }; foreign.vals[kNvVrrRequestId] = { true, false, 2 }; FP* forP = d.add(foreign);
                NvRestoreRecord a; a.exe = L"mpv.exe"; a.created = true; s.m[L"mpv.exe"] = a;
                NvRestoreRecord b; b.exe = L"mpc-be64.exe"; b.mode = { OldOrigin::UserSet, 1 }; s.m[L"mpc-be64.exe"] = b;
                NvRestoreRecord c; c.exe = L"kodi.exe"; c.created = true; s.m[L"kodi.exe"] = c;
                std::vector<std::wstring> kept;
                const bool ok = RestoreNv(d, s, kept);
                check(ok && !oldP->alive && forP->alive && d.deletesProfile == 1 && val(beQ, kNvVrrModeId) == 1 && val(beQ, kNvVrrRequestId) == -1 && s.m.empty(),
                      L"VRR-R1b restore: old per-exe records (bare mpv.exe made by us: deleted; a foreign profile: never; values set back)",
                      std::format(L"mpv alive {} foreign alive {} deletes {} be {} / {}", oldP->alive, forP->alive, d.deletesProfile, val(beQ, kNvVrrModeId), val(beQ, kNvVrrRequestId)));
            }
            // ---- VRR-R1c: backup encoding (pure, no registry), the host rule, covered players, the global guard, targets ----
            {   // N1 + N2
                const OldValue ab{}, u0{ OldOrigin::UserSet, 0 }, u2{ OldOrigin::UserSet, 2 }, nd{ OldOrigin::NvidiaDefault, 1 };
                auto same = [](const OldValue& a, const OldValue& b) { return a.origin == b.origin && a.value == b.value; };
                const NvRegVal eAb = EncodeOld(ab), eNd = EncodeOld(nd), eU2 = EncodeOld(u2);
                NvRegVal bare; bare.present = true; bare.str = L"nvidia-default";
                const OldValue dBare = DecodeOld(bare), dMissing = DecodeOld(NvRegVal{});
                check(same(DecodeOld(eAb), ab) && same(DecodeOld(EncodeOld(u0)), u0) && same(DecodeOld(eU2), u2) && same(DecodeOld(eNd), nd) && eAb.str == L"absent" && !eAb.isDword
                      && eU2.isDword && eU2.dword == 2 && eNd.str == L"nvidia-default:00000001" && dBare.origin == OldOrigin::NvidiaDefault && dBare.value == 1 && dMissing.origin == OldOrigin::Absent,
                      L"VRR-R1c backup values: absent / DWORD / nvidia-default:value round trip; missing -> absent",
                      std::format(L"absent '{}' nd '{}' u2 {}", eAb.str, eNd.str, eU2.dword));
                NvRestoreRecord rec; rec.profileName = L"Media Player Classic"; rec.exe = L"mpc-hc64.exe"; rec.mode = nd; rec.request = ab;
                const NvRestoreRecord back = DecodeRecord(L"Media Player Classic", EncodeRecord(rec));
                NvRegVals old;
                { NvRegVal c; c.present = c.isDword = true; c.dword = 1; old.push_back({ L"Created", c });
                  NvRegVal m; m.present = m.isDword = true; m.dword = 0; old.push_back({ L"1194f158", m });
                  NvRegVal q; q.present = true; q.str = L"absent"; old.push_back({ L"1094F1F7", q }); }
                const NvRestoreRecord o = DecodeRecord(L"mpv.exe", old);
                check(back.exe == rec.exe && back.profileName == rec.profileName && !back.created && same(back.mode, nd) && same(back.request, ab)
                      && o.exe == L"mpv.exe" && o.profileName.empty() && o.created && same(o.mode, u0) && o.request.origin == OldOrigin::Absent,
                      L"VRR-R1c backup record: new record round trip; old per-exe key without Exe -> exe = key, no profile",
                      std::format(L"new {} / {} | old {} created {}", back.exe, back.profileName, o.exe, o.created));
            }
            {   // N3 + N4: the host decides in any readable profile it has
                Fake d; world(d); FP* mpc = &*std::next(d.ps.begin()); FP* sh = &*std::next(d.ps.begin(), 2);
                const int s0 = StateNv(d, { { be, L"" } }, L"mpc-be64.exe");
                mpc->vals[kNvVrrModeId] = { true, false, 2 }; mpc->vals[kNvVrrRequestId] = { true, false, 2 };
                const int sNonHost = StateNv(d, { { hc, L"" }, { be, L"" } }, L"mpc-hc64.exe");
                sh->vals[kNvVrrModeId] = { true, false, 2 }; sh->vals[kNvVrrRequestId] = { true, false, 2 };
                const int s1 = StateNv(d, { { be, L"" } }, L"mpc-be64.exe");
                check(s0 == 0 && s1 == 1 && sNonHost == 1, L"VRR-R1c state: host in the user's shared profile: its own values decide (0 / 1); not host: ignored",
                      std::format(L"host without {} with 2/2 {} | not host {}", s0, s1, sNonHost));
                d.unreadable = L"My players";
                const int s2 = StateNv(d, { { be, L"" } }, L"mpc-be64.exe");
                const int sNone = StateNv(d, {}, L"mpc-be64.exe");
                check(s2 == 0 && sNone == 0, L"VRR-R1c state: the host's profile unreadable or the host not a target -> 0 (the offer stays)", std::format(L"{} / no targets {}", s2, sNone));
            }
            {   // N5: a second player in an already-written profile is covered, not "left alone"
                Fake d; world(d); Store s;
                const NvApplyResult r = ApplyNv(d, s, { { hc, L"" }, { vlcP, L"" } });
                bool vlcNoted = false; for (const auto& n : r.notes) if (n.find(L"vlc.exe") != std::wstring::npos) vlcNoted = true;
                check(r.written.size() == 1 && r.covered.size() == 1 && r.covered[0] == L"vlc.exe" && !vlcNoted && r.notes.empty(),
                      L"VRR-R1c apply: second player in a written profile -> covered, not in the left-alone notes",
                      std::format(L"written {} covered {} notes {}", r.written.size(), r.covered.size(), r.notes.size()));
            }
            {   // N6: an exe that resolves to the global profile: never written, never restored into
                Fake d; world(d); d.findGlobal = true; Store s; FP* g = &d.ps.front(); g->apps = { L"mpc-be64.exe" };
                const NvApplyResult r = ApplyNv(d, s, { { be, L"" } });
                const bool applyClean = r.written.empty() && r.covered.empty() && s.m.empty() && d.sets == 0 && d.creates == 0 && globalSame(d);
                g->vals[kNvVrrModeId] = { true, false, 2 }; g->vals[kNvVrrRequestId] = { true, false, 2 };   // as if 2 / 2 there: a restore would act on it
                Store s2; NvRestoreRecord old; old.exe = L"mpc-be64.exe"; old.mode = { OldOrigin::UserSet, 0 }; s2.m[L"mpc-be64.exe"] = old;
                std::vector<std::wstring> kept;
                RestoreNv(d, s2, kept);
                check(applyClean && d.sets == 0 && val(g, kNvVrrModeId) == 2 && val(g, kNvVrrRequestId) == 2 && kept.size() == 1,
                      L"VRR-R1c global: an exe in the global profile -> no write, no record; restore never touches it",
                      std::format(L"apply clean {} sets {} global {} / {} kept {}", applyClean, d.sets, val(g, kNvVrrModeId), val(g, kNvVrrRequestId), kept.size()));
            }
            {   // N7: the adapter's targets
                const auto tg = NvTargetsFor({ L"mpc-hc64.exe", L"mpv.exe", L"unknown.exe", L"VLC.EXE" }, L"C:\PushMPC\mpv-native\mpv.exe");
                const auto tn = NvTargetsFor({ L"mpv.exe" }, L"");
                check(tg.size() == 4 && tg[0].p == hc && tg[1].p == mpvP && tg[2].p == vlcP && tg[3].p == own && tg[3].ownPath == L"C:\PushMPC\mpv-native\mpv.exe" && tg[1].ownPath.empty() && tn.size() == 1,
                      L"VRR-R1c targets: exe names -> table rows (mpv.exe -> mpv, unknown dropped); own mpv by its path",
                      std::format(L"{} targets, {} without own mpv", tg.size(), tn.size()));
            }
        }

    }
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
    MovedRows();
    failed += movedFails;
    std::printf("%s\n", failed ? "FAILED" : "ALL PASS");
    return failed ? 1 : 0;
}
