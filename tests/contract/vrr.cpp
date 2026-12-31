// Module "vrr": contract check of the VRR policy (logic/vrr/policy.h) over a fake NVIDIA driver and a fake backup store:
// no NVAPI, no registry. Each CHECK carries its row's label as the comment above it.
#include "logic_test.h"
#include "../../logic/vrr/nv_writer.h"
#include "../../logic/settings/stored.h"   // stored::Bytes
#include "../../platform/display/vrr_active.h"   // WaylandSocket
#include "../../platform/display/vrr_writers.h"  // WinFilmWriters::NameIn
#include "../../platform/gpu/amd/adl.h"
#include "../../platform/gpu/intel/igcl.h"
#include "../../logic/vrr/film.h"
#include <list>
#include <map>
#include <iterator>
#include <memory>
#include <sstream>

using namespace pm::vrr;
namespace vrr = pm::vrr;

namespace {
// one fake driver for every row; admin = false: the gate is refused as NVAPI does non-elevated (-137, R8/R9)
struct FP { std::wstring name; bool predefined = false, global = false, alive = true; std::vector<std::wstring> apps; std::map<uint32_t, NvRead> vals; std::map<uint32_t, uint32_t> defs; uint32_t extra = 0; };
struct Fake : NvDrsIo {
    std::list<FP> ps; int creates = 0, restoreDefaults = 0, saves = 0, deletesProfile = 0, sets = 0; bool facts = true, findGlobal = false, admin = true; std::wstring unreadable;
    FP* add(FP p) { ps.push_back(std::move(p)); return &ps.back(); }
    bool denied(uint32_t id) const { return !admin && id == kNvVrrGateId; }
    void* Find(const std::wstring& exe) override { for (auto& p : ps) if (p.alive && (!p.global || findGlobal)) for (auto& a : p.apps) if (AppIsExe(a, exe)) return &p; return nullptr; }
    bool Facts(void* h, NvProfileFacts& f, uint32_t& s) override { auto* p = (FP*)h; if (!facts || p->name == unreadable) return false; f.predefined = p->predefined; f.isGlobalOrBase = p->global; f.profileName = p->name; f.apps = p->apps; s = uint32_t(p->vals.size()) + p->extra; return true; }
    bool Read(void* h, uint32_t id, NvRead& r) override { auto* p = (FP*)h; auto it = p->vals.find(id); r = it == p->vals.end() ? NvRead{} : it->second; return true; }
    bool Set(void* h, uint32_t id, uint32_t v) override { if (denied(id)) return false; ++sets; ((FP*)h)->vals[id] = NvRead{ true, false, v }; return true; }
    bool Delete(void* h, uint32_t id) override { if (denied(id)) return false; ((FP*)h)->vals.erase(id); return true; }
    bool RestoreDefault(void* h, uint32_t id) override { if (denied(id)) return false; ++restoreDefaults; auto* p = (FP*)h; const auto d = p->defs.find(id); p->vals[id] = NvRead{ true, true, d == p->defs.end() ? 1u : d->second }; return true; }
    void* Create(const std::wstring& n, const std::wstring& a) override { ++creates; FP p; p.name = n; p.apps = { a }; return add(p); }
    bool DeleteProfile(void* h) override { ++deletesProfile; ((FP*)h)->alive = false; return true; }
    bool Save() override { ++saves; return true; }
};
// the backup store as the registry keeps it: Save overwrites the encoded values (never deletes one), m = what Load decodes
struct Store : NvBackupStore {
    std::map<std::wstring, NvRestoreRecord> m; std::map<std::wstring, std::map<std::wstring, NvRegVal>> raw; int saves = 0;
    std::vector<std::wstring> Keys() override { std::vector<std::wstring> k; for (auto& [x, y] : m) k.push_back(x); return k; }
    bool Load(const std::wstring& k, NvRestoreRecord& r) override { auto it = m.find(k); if (it == m.end()) return false; r = it->second; return true; }
    bool Save(const std::wstring& k, const NvRestoreRecord& r) override
    {
        ++saves; auto& v = raw[k];
        for (const auto& [n, x] : EncodeRecord(r)) v[n] = x;
        m[k] = DecodeRecord(k, NvRegVals(v.begin(), v.end()));
        return true;
    }
    bool Remove(const std::wstring& k) override { m.erase(k); raw.erase(k); return true; }
};
// NVIDIA's profile with FORCE_OFF as its default, and the gate 0x1077A11A of its own when gate >= 0
FP Predefined(const wchar_t* name, std::vector<std::wstring> apps, int gate)
{
    FP p; p.name = name; p.predefined = true; p.apps = std::move(apps);
    p.vals[kNvVrrAppOverrideId] = { true, true, 1 }; p.defs[kNvVrrAppOverrideId] = 1;
    if (gate >= 0) { p.vals[kNvVrrGateId] = { true, true, uint32_t(gate) }; p.defs[kNvVrrGateId] = uint32_t(gate); }
    return p;
}
// Intel's library as a table: every output on one adapter, its handle = its row + 1
struct IntelOut { uint32_t target, config; bool supported; uint32_t profile; };
std::vector<IntelOut> g_intel;
int g_intelRefuse = 0;   // 1: the profile query fails
pm::igcl::Library IntelFake()
{
    pm::igcl::Library l; l.api = &g_intel;
    l.devices = [](void*, uint32_t* n, void** v) { if (v) v[0] = &g_intel; *n = 1; return 0; };
    l.outputs = [](void*, uint32_t* n, void** v) { for (size_t i = 0; v && i < g_intel.size(); ++i) v[i] = reinterpret_cast<void*>(i + 1); *n = uint32_t(g_intel.size()); return 0; };
    l.output = [](void* o, pm::igcl::Output* p) { const auto& x = g_intel[size_t(o) - 1]; p->id.target = x.target; p->config = x.config; return p->size == sizeof(*p) ? 0 : 1; };
    l.info = [](void* o, pm::igcl::SyncInfo* p) { p->supported = g_intel[size_t(o) - 1].supported; return p->size == sizeof(*p) ? 0 : 1; };
    l.profile = [](void* o, pm::igcl::SyncProfile* p) { p->profile = g_intel[size_t(o) - 1].profile; return g_intelRefuse || p->size != sizeof(*p) ? 1 : 0; };
    return l;
}
void IntelRows(logic_test::Counts& lt_counts_)
{
    // "supported, switched on" for a target; "?" = not known
    const auto ask = [](uint32_t target, std::vector<IntelOut> out) { g_intel = std::move(out); DisplaySync s; return !pm::igcl::AdaptiveSyncOf(IntelFake(), target, s) ? std::string("?") : std::string(s.supported ? "y" : "n") + (s.switchedOn ? "y" : "n"); };
    // the player's screen by its id among two; its profile Off; a monitor without it; every other profile is on
    CHECK_EQ(ask(7, { { 5, 1, false, 1 }, { 7, 1, true, 1 } }), std::string("yy")); CHECK_EQ(ask(7, { { 5, 1, true, 1 }, { 7, 1, true, pm::igcl::kProfileOff } }), std::string("yn"));
    CHECK_EQ(ask(5, { { 5, 1, false, 1 }, { 7, 1, true, 1 } }), std::string("nn")); CHECK_EQ(ask(7, { { 7, 1, true, 7 } }), std::string("yy"));
    // an id Intel does not use: the only active output is the screen, of two active ones neither
    CHECK_EQ(ask(99, { { 5, 0, false, 1 }, { 7, 1, true, 1 } }), std::string("yy")); CHECK_EQ(ask(99, { { 5, 1, true, 1 }, { 7, 1, true, 1 } }), std::string("?"));
    // no output, no valid profile, a refused query, no library: not known
    CHECK_EQ(ask(7, {}), std::string("?")); CHECK_EQ(ask(7, { { 7, 1, true, pm::igcl::kProfileInvalid } }), std::string("?"));
    g_intelRefuse = 1; CHECK_EQ(ask(7, { { 7, 1, true, 1 } }), std::string("?")); g_intelRefuse = 0;
    DisplaySync s; CHECK(!pm::igcl::AdaptiveSyncOf({}, 7, s));
}
// The NVIDIA policy rows moved from routes/dshow/tools/auto_test.cpp (VRR2, VRR-R1, VRR-R1b, VRR-R1c) with their fake driver.
void MovedRows(logic_test::Counts& lt_counts_)
{
    {
        const std::wstring hc = L"mpc-hc64.exe";
        // R1b: the user chose "Use NVIDIA's profile" (12-07): NVIDIA's own profile is now written (two values, exact restore)
        using vrr::NvPlanKind;
        const vrr::Player& hcRow = *vrr::FindById(L"mpc-hc");
        auto facts = [](bool found, bool pre, std::vector<std::wstring> apps, bool glob = false) { vrr::NvProfileFacts f; f.found = found; f.predefined = pre; f.apps = std::move(apps); f.isGlobalOrBase = glob; f.profileName = L"P"; return f; };
        const NvPlanKind own = vrr::PlanNv(hcRow, facts(true, false, { L"MPC-HC64.EXE" }), L"").kind, path = vrr::PlanNv(hcRow, facts(true, false, { L"C:\\Players\\mpc-hc64.exe" }), L"").kind;
        const NvPlanKind none = vrr::PlanNv(hcRow, facts(false, false, {}), L"").kind, pre = vrr::PlanNv(hcRow, facts(true, true, { hc }), L"").kind;
        const NvPlanKind shared = vrr::PlanNv(hcRow, facts(true, false, { hc, L"mpc-hc.exe" }), L"").kind, other = vrr::PlanNv(hcRow, facts(true, false, { L"xmpc-hc64.exe" }), L"").kind;
        const NvPlanKind glob = vrr::PlanNv(hcRow, facts(true, false, { hc }, true), L"").kind;
        // VRR2 apply: own single-program profile (name or path, any case) is written; none: a profile is made
        CHECK(own == NvPlanKind::UseOwn && path == NvPlanKind::UseOwn && none == NvPlanKind::CreateOwn);
        // VRR2 apply: NVIDIA's own profile -> its two values; user-shared / another program's / global refused
        CHECK(pre == NvPlanKind::WriteIntoNvidia && shared == NvPlanKind::Refuse && other == NvPlanKind::Refuse && glob == NvPlanKind::Refuse);
        // sensitivity: the same multi-program profile without the predefined flag is the user's -> refused (row FAILS if the flag is ignored)
        const NvPlanKind preBlind = vrr::PlanNv(hcRow, facts(true, false, { hc, L"vlc.exe" }), L"").kind, preFlag = vrr::PlanNv(hcRow, facts(true, true, { hc, L"vlc.exe" }), L"").kind;
        // VRR2 apply sensitivity: the predefined flag alone decides that row (no flag: refused)
        CHECK(preBlind == NvPlanKind::Refuse && preFlag == NvPlanKind::WriteIntoNvidia);
        const std::wstring vOk = VerifyNote(hc, 2, 2, 1, 1, 1, 1), vGlob = VerifyNote(hc, 2, 2, 1, 1, 2, 1), vApp = VerifyNote(hc, 1, 2, -1, -1, -1, -1);
        // VRR2 verify: 2/2 read back and global unchanged = clean; a global change or a wrong value is reported
        CHECK(vOk.empty() && vGlob.find(L"global profile changed") != std::wstring::npos && vApp.find(L"read back 1 / 2") != std::wstring::npos);
        // VRR2 players: MPC-HC, MPC-BE, PotPlayer, mpv, mpv.net, VLC; exe match needs a path separator
        CHECK(std::size(kNvPlayers) == 6 && AppIsExe(L"C:/x/vlc.exe", L"vlc.exe") && !AppIsExe(L"myvlc.exe", L"vlc.exe"));
        // ---- VRR-R1: the shared VRR model (pm::vrr, pure; fakes for every driver fact) ----
        {
            using namespace pm::vrr;
            // 1 capability alone never counts
            const VrrView capOnly = Make(Backend::NvDrs, Tri::Yes, Tri::No, Tri::Yes, L""), capUnk = Make(Backend::NvDrs, Tri::Yes, Tri::Unknown, Tri::Yes, L"");
            // VRR-R1 core: capable but not on -> active no; on unknown -> unknown
            CHECK(capOnly.active == Tri::No && capUnk.active == Tri::Unknown);
            // 2 NVIDIA fullscreen-only scope
            const VrrView n1w = DecideNv(Tri::Yes, 1, false, true), n1f = DecideNv(Tri::Yes, 1, true, false), n2w = DecideNv(Tri::Yes, 2, false, false), n0f = DecideNv(Tri::Yes, 0, true, false);
            // VRR-R1 NVIDIA (scope = NvProgramScope, row below): fullscreen-only windowed -> no (running elsewhere ignored); fullscreen -> yes; 2 windowed -> yes; 0 -> no
            CHECK(n1w.active == Tri::No && n1f.active == Tri::Yes && n2w.active == Tri::Yes && n0f.active == Tri::No);
            // 3 macOS: the mode alone is not running
            const VrrView mw = DecideMac(true, Tri::No), mf = DecideMac(true, Tri::Yes), moff = DecideMac(false, Tri::Yes), munk = DecideMac(true, Tri::Unknown);
            // VRR-R1 macOS: variable mode + windowed -> no; full screen -> yes; mode off -> no; full screen not told -> unknown
            CHECK(mw.active == Tri::No && mf.active == Tri::Yes && moff.active == Tri::No && munk.active == Tri::Unknown);
            // 4 DRM: only the screen showing the player's window counts (one active screen: it)
            pm::display::DisplayFacts on, off; on.vrrOn = pm::display::Tri::Yes; on.desktop = { 0, 0, 1920, 1080 };
            off.vrrOn = pm::display::Tri::No; off.desktop = { 1920, 0, 3840, 1080 };
            const std::vector<pm::display::DisplayFacts> two = { on, off }, one = { on };
            const pm::display::Rect onWin{ 100, 100, 900, 600 }, offWin{ 2000, 100, 2800, 600 };
            const VrrView dOther = DecideDrm(two, offWin), dOwn = DecideDrm(two, onWin), dOne = DecideDrm(one, std::nullopt);
            // VRR-R1 DRM: other screen's VRR not counted; own on -> yes; 1 active -> yes (no window: display.cpp's row)
            CHECK(dOther.active == Tri::No && dOwn.active == Tri::Yes && dOne.active == Tri::Yes);
            // VRR-R1 DRM: an unreadable screen is not known, that screen only (the other screen still answers)
            pm::display::DisplayFacts unread = on, right = off; unread.vrrOn = pm::display::Tri::Unknown; right.vrrOn = pm::display::Tri::Yes;
            const std::vector<pm::display::DisplayFacts> part = { unread, right };
            CHECK(DecideDrm(part, onWin).active == Tri::Unknown && DecideDrm(part, offWin).active == Tri::Yes);
            // 5 NVIDIA's predefined profile: our two values only, one plan + record per profile, exact restore
            const Player* hc = FindById(L"mpc-hc"); const Player* vlcP = FindById(L"vlc"); const Player* be = FindById(L"mpc-be");
            NvProfileFacts mpcProf; mpcProf.found = true; mpcProf.predefined = true; mpcProf.profileName = L"Media Player Classic";
            mpcProf.apps = { L"mpc-hc64.exe", L"mplayerc.exe", L"mpc-be.exe", L"mpc-hc.exe" };
            const NvPlan pHc = PlanNv(*hc, mpcProf, L""), pAgain = PlanNv(*hc, mpcProf, L"", { L"media player classic" });
            NvProfileFacts noPre = mpcProf; noPre.predefined = false;
            const NvPlan pShared = PlanNv(*hc, noPre, L"");   // sensitivity: the predefined flag alone flips write-into-NVIDIA to refuse
            NvProfileFacts none; const NvPlan pBe = PlanNv(*be, none, L"");
            // VRR-R1 NVIDIA plan: in NVIDIA's profile -> write into it, once per profile; unflagged -> refuse; none -> own
            CHECK(pHc.kind == NvPlanKind::WriteIntoNvidia && pHc.key == L"Media Player Classic" && pAgain.kind == NvPlanKind::Skip && pShared.kind == NvPlanKind::Refuse && pBe.kind == NvPlanKind::CreateOwn);
            const OldValue absent{}, user1{ OldOrigin::UserSet, 1 }, nvDef{ OldOrigin::NvidiaDefault, 1 };
            const NvRestoreRecord rec{ L"Media Player Classic", L"mpc-hc64.exe", false, absent, absent };
            const NvRestoreStep s0 = RestoreStep(rec.mode, 2, 2), s1 = RestoreStep(user1, 2, 2), s2 = RestoreStep(nvDef, 2, 2), s3 = RestoreStep(user1, 1, 2), s4 = RestoreStep(absent, -1, 2);
            // VRR-R1 NVIDIA restore: absent -> delete; user value -> set; NVIDIA default -> its default; changed since -> kept
            CHECK(!rec.created && s0 == NvRestoreStep::Delete && s1 == NvRestoreStep::SetOld && s2 == NvRestoreStep::RestoreNvidiaDefault && s3 == NvRestoreStep::KeepUsersChange && s4 == NvRestoreStep::KeepUsersChange);
            // 6 mpv: never by bare name (SVP's mpv shares it)
            const Player* mpvP = FindById(L"mpv"); const Player* own = FindById(L"mpv-native");
            NvProfileFacts mpvPre; mpvPre.found = true; mpvPre.predefined = true; mpvPre.profileName = L"mpv"; mpvPre.apps = { L"mpv.exe" };
            NvProfileFacts mpvOwn = mpvPre; mpvOwn.predefined = false;
            const NvPlan m0 = PlanNv(*mpvP, none, L""), m1 = PlanNv(*mpvP, mpvPre, L""), m2 = PlanNv(*mpvP, mpvOwn, L""), m3 = PlanNv(*own, none, L"C:\\PushMPC\\mpv-native\\mpv.exe"), m4 = PlanNv(*own, none, L"");
            auto bare = [](const NvPlan& x) { return x.kind == NvPlanKind::CreateOwn || x.kind == NvPlanKind::UseOwn || x.kind == NvPlanKind::WriteIntoNvidia; };
            // VRR-R1 NVIDIA plan: mpv.exe never by bare name; PushMPC's own mpv only by full path (untested)
            CHECK(!bare(m0) && !bare(m1) && !bare(m2) && !bare(m4) && m0.kind == NvPlanKind::Skip && m3.kind == NvPlanKind::CreateByPath && m3.untested && m3.key.find(L"mpv-native") != std::wstring::npos);
            // 7 the table
            bool idsUnique = true, nvIn = true;
            for (size_t i = 0; i < std::size(kPlayers); ++i) for (size_t j = i + 1; j < std::size(kPlayers); ++j) idsUnique &= !IEq(kPlayers[i].id, kPlayers[j].id);
            for (const wchar_t* e : kNvPlayers) nvIn &= FindByExe(e) != nullptr;
            // VRR-R1 players: one table, unique ids, every G-SYNC writer exe in it; MPC-HC NVIDIA-profiled; mpv shared
            CHECK(idsUnique && nvIn && hc->nv == NvKind::NvidiaPredefined && FindByExe(L"MPV.EXE") == mpvP && mpvP->nv == NvKind::SharedName && own->nv == NvKind::SharedName && vlcP && !FindByExe(L"svp.exe"));
            // 8 AMD
            const VrrView aOn = DecideAmd(true, true, true, true), aWin = DecideAmd(true, true, true, false);
            // VRR-R1 AMD: on + covers -> yes; windowed -> no
            CHECK(aOn.active == Tri::Yes && aWin.active == Tri::No);
            // ---- VRR-R1b: the NVIDIA writer engine over a fake driver + fake backup store (no NVAPI, no registry) ----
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
                // VRR-R1b apply: into NVIDIA's profile, record per profile (NVIDIA default / absent), global untouched
                CHECK(one && rec.mode.origin == OldOrigin::NvidiaDefault && rec.mode.value == 1 && rec.request.origin == OldOrigin::Absent && !rec.created && val(mpc, kNvVrrModeId) == 2 && val(mpc, kNvVrrRequestId) == 2 && d.creates == 0 && globalSame(d));
                // VRR-R1b apply: two players in one NVIDIA profile -> written and recorded once
                CHECK(r.written.size() == 1 && r.written[0] == L"mpc-hc64.exe" && s.saves == 1 && d.saves == 1);
                // VRR-R1b apply: the user's shared profile is refused (no write, no record); global never written
                CHECK(sh->vals.empty() && r.notes.size() >= 1 && globalSame(d));
                // VRR-R1b state: host in NVIDIA's profile counts once written (0 before, 1 after)
                CHECK(st0 == 0 && st1 == 1);
                // 10: a second apply keeps the first record (not our 2s)
                const NvApplyResult r2 = ApplyNv(d, s, t);
                // VRR-R1b apply again: the first record is kept (old values not replaced by ours)
                CHECK(r2.written.size() == 1 && s.m.size() == 1 && s.m.begin()->second.mode.origin == OldOrigin::NvidiaDefault && s.m.begin()->second.request.origin == OldOrigin::Absent && s.saves == 1);
                // 6: restore -> NVIDIA default through the driver call, absent deleted, records cleared
                std::vector<std::wstring> kept;
                const bool ok = RestoreNv(d, s, kept);
                // VRR-R1b restore: NVIDIA default back through the driver, absent deleted, backup cleared
                CHECK(ok && d.restoreDefaults == 1 && mpc->vals.count(kNvVrrModeId) && mpc->vals[kNvVrrModeId].isNvidiaDefault && !mpc->vals.count(kNvVrrRequestId) && s.m.empty() && kept.empty() && globalSame(d));
            }
            // OSD-F2 the one program check (StateNv + the filter's probe): the two values' scope; 0 under NVIDIA's gate or a non-ALLOW override
            CHECK(NvProgramScope(2, 2, -1, false) == 2 && NvProgramScope(2, 2, 0, false) == 2 && NvProgramScope(2, 2, 1, false) == 0 && NvProgramScope(2, 2, 0, true) == 0
                  && NvProgramScope(-1, -1, -1, false) == 1 && NvProgramScope(1, 2, -1, false) == 1);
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
                // VRR-R5 apply: NVIDIA's G-SYNC override FORCE_OFF -> ALLOW 0, recorded as nvidia-default:00000001 (round trip), global untouched
                CHECK(r.written.size() == 1 && val(mpc, kNvVrrAppOverrideId) == 0 && !mpc->vals[kNvVrrAppOverrideId].isNvidiaDefault && rec.appOverride.origin == OldOrigin::NvidiaDefault && rec.appOverride.value == 1
                      && encStr == L"nvidia-default:00000001" && back.appOverride.origin == OldOrigin::NvidiaDefault && back.appOverride.value == 1 && globalSame(d));
                // VRR-R5 state: 2 / 2 under NVIDIA's FORCE_OFF override reads 0; after apply 1
                CHECK(stBlocked == 0 && st1 == 1);
                std::vector<std::wstring> kept;
                const int defs0 = d.restoreDefaults;
                const bool ok = RestoreNv(d, s, kept);
                // VRR-R5 restore: NVIDIA's override default (FORCE_OFF 1) back through the driver call
                CHECK(ok && d.restoreDefaults == defs0 + 2 && val(mpc, kNvVrrAppOverrideId) == 1 && mpc->vals[kNvVrrAppOverrideId].isNvidiaDefault && !mpc->vals.count(kNvVrrRequestId) && s.m.empty() && kept.empty() && globalSame(d));
                struct NoDef : Fake { bool RestoreDefault(void*, uint32_t) override { return false; } };
                NoDef d2; FP* m2 = mk(d2); Store s2;
                ApplyNv(d2, s2, t);
                std::vector<std::wstring> kept2;
                const bool ok2 = RestoreNv(d2, s2, kept2);
                // VRR-R5 restore without the driver's default call: the recorded NVIDIA value 1 is set back
                CHECK(ok2 && val(m2, kNvVrrAppOverrideId) == 1 && val(m2, kNvVrrModeId) == 1 && s2.m.empty() && globalSame(d2));
                Fake d3; FP* m3 = mk(d3); Store s3;
                ApplyNv(d3, s3, t);
                m3->vals[kNvVrrAppOverrideId] = { true, false, 2 };   // the user picks another G-SYNC override after our write
                std::vector<std::wstring> kept3;
                const bool ok3 = RestoreNv(d3, s3, kept3);
                // VRR-R5 restore: a user's later override change is kept, the other ids restored
                CHECK(ok3 && val(m3, kNvVrrAppOverrideId) == 2 && kept3.size() == 1 && val(m3, kNvVrrModeId) == 1 && globalSame(d3));
                Fake d4; world(d4); Store s4;   // own profile: three values of ours, still deleted on restore
                ApplyNv(d4, s4, { { pot, L"" } });
                FP* made = &d4.ps.back();
                const int ov = val(made, kNvVrrAppOverrideId);
                std::vector<std::wstring> kept4;
                const bool ok4 = RestoreNv(d4, s4, kept4);
                // VRR-R5 restore: PushMPC's own profile with the three G-SYNC values is still deleted
                CHECK(ok4 && ov == 0 && made->vals.size() == 3 && !made->alive && d4.deletesProfile == 1 && kept4.empty() && globalSame(d4));
            }
            {   // 3 + user value + changed since: PotPlayer without a profile; mpc-hc profile with a user value that the user changes later
                Fake d; world(d); Store s; FP* mpc = &*std::next(d.ps.begin()); mpc->vals[kNvVrrModeId] = { true, false, 0 }; mpc->vals[kNvVrrRequestId] = { true, false, 1 };
                const std::vector<NvTarget> t = { { hc, L"" }, { pot, L"" } };
                ApplyNv(d, s, t);
                FP* made = &d.ps.back();
                // VRR-R1b apply: no profile -> one of PushMPC's own (one program), recorded as created
                CHECK(d.creates == 1 && made->name == L"PushMPC PotPlayerMini64.exe" && made->apps.size() == 1 && s.m.count(L"PushMPC PotPlayerMini64.exe") && s.m[L"PushMPC PotPlayerMini64.exe"].created && val(made, kNvVrrModeId) == 2);
                mpc->vals[kNvVrrRequestId] = { true, false, 0 };   // the user changes it after our write
                std::vector<std::wstring> kept;
                const bool ok = RestoreNv(d, s, kept);
                // VRR-R1b restore: user value set back, user's later change kept, our own profile deleted
                CHECK(ok && val(mpc, kNvVrrModeId) == 0 && val(mpc, kNvVrrRequestId) == 0 && !made->alive && kept.size() == 1 && s.m.empty());
            }
            {   // 4: mpv never by bare name; own mpv by path is not executed (untested)
                Fake d; world(d); Store s;
                FP svp; svp.name = L"SVP mpv"; svp.apps = { L"mpv.exe" }; FP* svpP = d.add(svp);
                const NvApplyResult r = ApplyNv(d, s, { { mpvP, L"" }, { own, L"C:\\PushMPC\\mpv-native\\mpv.exe" } });
                bool anyMpv = false; for (auto& p : d.ps) if (p.alive && p.name.find(L"PushMPC") != std::wstring::npos) anyMpv = true;
                // VRR-R1b apply: mpv.exe never written by bare name; PushMPC's own mpv by path not executed (untested)
                CHECK(d.creates == 0 && !anyMpv && svpP->vals.empty() && s.m.empty() && r.written.empty() && r.notes.size() == 2);
                // unreadable facts: skipped before planning
                Fake u; world(u); u.facts = false; Store s2;
                const NvApplyResult ru = ApplyNv(u, s2, { { hc, L"" } });
                // VRR-R1b apply: an unreadable profile is left alone (no record, no create)
                CHECK(ru.written.empty() && s2.m.empty() && u.creates == 0);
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
                // VRR-R1b restore: old per-exe records (bare mpv.exe made by us: deleted; a foreign profile: never; values set back)
                CHECK(ok && !oldP->alive && forP->alive && d.deletesProfile == 1 && val(beQ, kNvVrrModeId) == 1 && val(beQ, kNvVrrRequestId) == -1 && s.m.empty());
            }
            // ---- VRR-R1c: backup encoding (pure, no registry), the host rule, covered players, the global guard, targets ----
            {   // N1 + N2
                const OldValue ab{}, u0{ OldOrigin::UserSet, 0 }, u2{ OldOrigin::UserSet, 2 }, nd{ OldOrigin::NvidiaDefault, 1 };
                auto same = [](const OldValue& a, const OldValue& b) { return a.origin == b.origin && a.value == b.value; };
                const NvRegVal eAb = EncodeOld(ab), eNd = EncodeOld(nd), eU2 = EncodeOld(u2);
                NvRegVal bare; bare.present = true; bare.str = L"nvidia-default";
                const OldValue dBare = DecodeOld(bare), dMissing = DecodeOld(NvRegVal{});
                // VRR-R1c backup values: absent / DWORD / nvidia-default:value round trip; missing -> absent
                CHECK(same(DecodeOld(eAb), ab) && same(DecodeOld(EncodeOld(u0)), u0) && same(DecodeOld(eU2), u2) && same(DecodeOld(eNd), nd) && eAb.str == L"absent" && !eAb.isDword
                      && eU2.isDword && eU2.dword == 2 && eNd.str == L"nvidia-default:00000001" && dBare.origin == OldOrigin::NvidiaDefault && dBare.value == 1 && dMissing.origin == OldOrigin::Absent);
                NvRestoreRecord rec; rec.profileName = L"Media Player Classic"; rec.exe = L"mpc-hc64.exe"; rec.mode = nd; rec.request = ab;
                const NvRestoreRecord back = DecodeRecord(L"Media Player Classic", EncodeRecord(rec));
                NvRegVals old;
                { NvRegVal c; c.present = c.isDword = true; c.dword = 1; old.push_back({ L"Created", c });
                  NvRegVal m; m.present = m.isDword = true; m.dword = 0; old.push_back({ L"1194f158", m });
                  NvRegVal q; q.present = true; q.str = L"absent"; old.push_back({ L"1094F1F7", q }); }
                const NvRestoreRecord o = DecodeRecord(L"mpv.exe", old);
                // VRR-R1c backup record: new record round trip; old per-exe key without Exe -> exe = key, no profile
                CHECK(back.exe == rec.exe && back.profileName == rec.profileName && !back.created && same(back.mode, nd) && same(back.request, ab)
                      && o.exe == L"mpv.exe" && o.profileName.empty() && o.created && same(o.mode, u0) && o.request.origin == OldOrigin::Absent);
            }
            {   // N3 + N4: the host decides in any readable profile it has
                Fake d; world(d); FP* mpc = &*std::next(d.ps.begin()); FP* sh = &*std::next(d.ps.begin(), 2);
                const int s0 = StateNv(d, { { be, L"" } }, L"mpc-be64.exe");
                mpc->vals[kNvVrrModeId] = { true, false, 2 }; mpc->vals[kNvVrrRequestId] = { true, false, 2 };
                const int sNonHost = StateNv(d, { { hc, L"" }, { be, L"" } }, L"mpc-hc64.exe");
                sh->vals[kNvVrrModeId] = { true, false, 2 }; sh->vals[kNvVrrRequestId] = { true, false, 2 };
                const int s1 = StateNv(d, { { be, L"" } }, L"mpc-be64.exe");
                // VRR-R1c state: host in the user's shared profile: its own values decide (0 / 1); not host: ignored
                CHECK(s0 == 0 && s1 == 1 && sNonHost == 1);
                d.unreadable = L"My players";
                const int s2 = StateNv(d, { { be, L"" } }, L"mpc-be64.exe");
                const int sNone = StateNv(d, {}, L"mpc-be64.exe");
                // VRR-R1c state: the host's profile unreadable or the host not a target -> 0 (the offer stays)
                CHECK(s2 == 0 && sNone == 0);
            }
            {   // N5: a second player in an already-written profile is covered, not "left alone"
                Fake d; world(d); Store s;
                const NvApplyResult r = ApplyNv(d, s, { { hc, L"" }, { vlcP, L"" } });
                bool vlcNoted = false; for (const auto& n : r.notes) if (n.find(L"vlc.exe") != std::wstring::npos) vlcNoted = true;
                // VRR-R1c apply: second player in a written profile -> covered, not in the left-alone notes
                CHECK(r.written.size() == 1 && r.covered.size() == 1 && r.covered[0] == L"vlc.exe" && !vlcNoted && r.notes.empty());
            }
            {   // N6: an exe that resolves to the global profile: never written, never restored into
                Fake d; world(d); d.findGlobal = true; Store s; FP* g = &d.ps.front(); g->apps = { L"mpc-be64.exe" };
                const NvApplyResult r = ApplyNv(d, s, { { be, L"" } });
                const bool applyClean = r.written.empty() && r.covered.empty() && s.m.empty() && d.sets == 0 && d.creates == 0 && globalSame(d);
                g->vals[kNvVrrModeId] = { true, false, 2 }; g->vals[kNvVrrRequestId] = { true, false, 2 };   // as if 2 / 2 there: a restore would act on it
                Store s2; NvRestoreRecord old; old.exe = L"mpc-be64.exe"; old.mode = { OldOrigin::UserSet, 0 }; s2.m[L"mpc-be64.exe"] = old;
                std::vector<std::wstring> kept;
                RestoreNv(d, s2, kept);
                // VRR-R1c global: an exe in the global profile -> no write, no record; restore never touches it
                CHECK(applyClean && d.sets == 0 && val(g, kNvVrrModeId) == 2 && val(g, kNvVrrRequestId) == 2 && kept.size() == 1);
            }
            {   // N7: the adapter's targets
                const auto tg = NvTargetsFor({ L"mpc-hc64.exe", L"mpv.exe", L"unknown.exe", L"VLC.EXE" }, L"C:\\PushMPC\\mpv-native\\mpv.exe");
                const auto tn = NvTargetsFor({ L"mpv.exe" }, L"");
                // VRR-R1c targets: exe names -> table rows (mpv.exe -> mpv, unknown dropped); own mpv by its path
                CHECK(tg.size() == 4 && tg[0].p == hc && tg[1].p == mpvP && tg[2].p == vlcP && tg[3].p == own && tg[3].ownPath == L"C:\\PushMPC\\mpv-native\\mpv.exe" && tg[1].ownPath.empty() && tn.size() == 1);
            }
        }

    }
    {   // VRR-R2: the Windows portable routes' probe decided through pm::vrr (D1 window, D2 capability, D4 vendor), moved from auto_test (SHRINK-1)
        auto nv = [](bool possible, bool caps, bool running, int m, int r) { WinProbeFacts f; f.driver = Backend::NvDrs; f.windowKnown = true; f.nvPossible = possible; f.nvCaps = caps; f.nvRunning = running; f.scope = NvProgramScope(m, r, -1, false); return f; };
        const int capsOnly = ToInt(DecideWin(nv(false, true, false, 2, 2), false).active), p22w = ToInt(DecideWin(nv(true, true, false, 2, 2), false).active),
            p11w = ToInt(DecideWin(nv(true, true, false, 1, 1), false).active), p11f = ToInt(DecideWin(nv(true, true, false, 1, 1), true).active),
            run22 = ToInt(DecideWin(nv(false, false, true, 2, 2), false).active), p00 = ToInt(DecideWin(nv(true, true, false, 0, 0), true).active);
        // VRR-R2 D2 NVIDIA: monitor capability alone -> 0 (was 1); possible 2/2 windowed 1; 1/1 windowed 0, fullscreen 1; running 1; off 0
        CHECK(capsOnly == 0 && p22w == 1 && p11w == 0 && p11f == 1 && run22 == 1 && p00 == 0);
        auto sync = [](Backend b, bool sup, bool usable, bool on) { WinProbeFacts f; f.driver = b; f.windowKnown = true; f.sync = { sup, usable, on }; return f; };
        auto amd = [&](bool sup, bool usable, bool on) { return sync(Backend::AmdAdl, sup, usable, on); };
        const VrrView amdMode = DecideWin(amd(true, false, false), true);
        const int aFs = ToInt(DecideWin(amd(true, true, true), true).active), aWin = ToInt(DecideWin(amd(true, true, true), false).active), aOff = ToInt(DecideWin(amd(true, true, false), true).active),
            aMode = ToInt(amdMode.active), unk = ToInt(DecideWin(WinProbeFacts{}, true).active);
        // VRR-R2 AMD: on + fullscreen 1; windowed 0; off 0; not usable in the mode 0; no driver answer -> unknown
        CHECK(aFs == 1 && aWin == 0 && aOff == 0 && aMode == 0 && amdMode.how.find(L"display mode") != std::wstring::npos && unk == -1);
        // Intel, the same way (its driver does not tell about the mode): on + full screen 1, windowed 0, switched off 0, a monitor without it 0
        const auto intel = [&](bool sup, bool on, bool fs) { return ToInt(DecideWin(sync(Backend::IntelIgcl, sup, sup, on), fs).active); };
        CHECK(intel(true, true, true) == 1 && intel(true, true, false) == 0 && intel(true, false, true) == 0 && intel(false, false, true) == 0);
        // the setting's reach whatever the window does, and the display's ability: the status box and the hosts' full screen start read these
        CHECK(WinReach(WinProbeFacts{}) == -1 && WinReach(nv(true, true, false, 1, 1)) == 1 && WinReach(nv(true, true, false, 2, 2)) == 2 && WinReach(nv(false, true, false, 2, 2)) == 0 && WinReach(amd(true, true, true)) == 1
              && WinReach(sync(Backend::IntelIgcl, true, true, true)) == 1 && WinReach(amd(true, true, false)) == 0 && WinCapable(nv(false, true, false, 2, 2)) && !WinCapable(amd(true, false, false)) && !WinCapable(WinProbeFacts{}));
        IntelRows(lt_counts_);
        const uint16_t vN = VendorFromDeviceId(L"PCI\\VEN_10DE&DEV_2B85&SUBSYS_00000000"), vA = VendorFromDeviceId(L"pci\\ven_1002&dev_744c"),
            vI = VendorFromDeviceId(L"PCI\\VEN_8086&DEV_E20B"), v0 = VendorFromDeviceId(L"ROOT\\BasicDisplay");
        // VRR-R2 D4 vendor: adapter device ID -> NVIDIA / AMD / Intel / none; NVAPI first only for NVIDIA or unknown
        CHECK(vN == kVenNvidia && vA == kVenAmd && vI == kVenIntel && v0 == 0 && NvidiaFirst(vN) && NvidiaFirst(0) && !NvidiaFirst(vA) && !NvidiaFirst(vI));
        const uintptr_t pick = PickPlayerWindow({ { 1, false, false, 9000000 }, { 2, true, true, 8000000 }, { 3, true, false, 100 }, { 4, true, false, 2000 }, { 5, true, false, 0 } }),
            none = PickPlayerWindow({ { 1, false, false, 9000000 }, { 2, true, true, 8000000 } });
        // VRR-R2 D1 window: largest visible, not minimized window of the process; none -> primary; host fullscreen flag wins, unknown -> window covers
        CHECK(pick == 4 && none == 0 && PortableFullscreen(1, false) && !PortableFullscreen(0, true) && PortableFullscreen(-1, true) && !PortableFullscreen(-1, false));
        WinProbeFacts nw = nv(true, true, false, 1, 1); nw.windowKnown = false;
        const VrrView vw = DecideWin(nw, false);
        // VRR-R2 log: no window -> says primary display assumed
        CHECK(vw.how.ends_with(L"assumed primary display)"));
    }
}
// The one switch (logic/vrr/switch.h, nv_writer.h): a value per program and its records as tables. stop: the process ends at that step
// (a throw); refuse / lie: a write fails / says yes and changes nothing; stuck: it lands once, then nothing can be written
struct Texts : RecordStore {
    std::map<std::wstring, std::wstring> m;
    std::vector<std::wstring> Keys() override { std::vector<std::wstring> k; for (auto& [a, b] : m) k.push_back(a); return k; }
    bool Load(const std::wstring& k, std::wstring& t) override { const auto i = m.find(k); return i != m.end() && (t = i->second, true); }
    bool Save(const std::wstring& k, const std::wstring& t) override { m[k] = t; return true; }
    bool Remove(const std::wstring& k) override { m.erase(k); return true; }
};
enum class Break { None, Refuse, Lie, Stuck, StopBefore, StopAfter };
struct Entries : WindowsEntry {
    std::map<std::wstring, std::wstring> m; Break how = Break::None; std::wstring at; int writes = 0;   // at: the slot it breaks on ("" = every one)
    bool Read(const std::wstring& s, Value& v) override { const auto i = m.find(s); v = i == m.end() ? Value() : Value(i->second); return true; }
    bool Write(const std::wstring& s, const Value& v) override
    {
        ++writes; const Break h = at.empty() || at == s ? how : Break::None;
        if (h == Break::StopBefore) throw 1;
        if (h == Break::Refuse || (h == Break::Stuck && writes > 1)) return false;
        if (h == Break::Lie) return true;
        if (h == Break::Stuck) m[s] = L"something else"; else if (v) m[s] = *v; else m.erase(s);
        if (h == Break::StopAfter) throw 1;
        return true;
    }
};
// Intel's 3D feature as a table: per card, program -> value; a program without one answers 0
struct IntelCard { bool has = true, perApp = true; std::map<std::string, uint32_t> v; };
std::vector<IntelCard> g_cards;
pm::igcl::Library IntelSync()
{
    pm::igcl::Library l; l.api = &g_cards;
    l.devices = [](void*, uint32_t* n, void** v) { for (size_t i = 0; v && i < g_cards.size(); ++i) v[i] = &g_cards[i]; *n = uint32_t(g_cards.size()); return 0; };
    l.features = [](void* c, pm::igcl::FeatureCaps* p) {
        auto& x = *static_cast<IntelCard*>(c); p->count = 2;
        if (p->list) { p->list[0].feature = 1; p->list[1].feature = x.has ? pm::igcl::kVrrWindowedBlt : 2; p->list[1].valueType = pm::igcl::kEnumValue; p->list[1].perApp = x.perApp; }
        return 0; };
    l.feature = [](void* c, pm::igcl::FeatureValue* p) {
        auto& x = *static_cast<IntelCard*>(c); const std::string name(p->app, size_t(p->appChars));
        if (p->size != sizeof(*p) || p->feature != pm::igcl::kVrrWindowedBlt || p->valueType != pm::igcl::kEnumValue) return 1;
        if (p->set) x.v[name] = p->value; else p->value = x.v.count(name) ? x.v[name] : 0;
        return 0; };
    return l;
}
const SwitchRow& RowOf(const std::string& id) { for (const SwitchRow& r : kSwitchRows) if (id == r.id) return r; throw 1; }

// AMD's library as a table of screens, T and U. sets: every switch call so far; stop: the process ends before or after a call
struct AmdScreen { int uses = 0, caps = 15; bool away = false; int dark = 0; };   // dark: so many questions stay without an answer
struct Amd { std::map<char, AmdScreen> screens{ { 'T', {} }, { 'U', {} } }; std::string sets; int loads = 0, keeps = 0, keepsBits = 7, dark = 0, darkBack = 0, looks = 0; bool refuse = false, mirror = false, late = false, setter = true; Break stop = Break::None; } g_amd;
AmdScreen* AmdAt(int display) { const auto i = g_amd.screens.find(char(display)); return i == g_amd.screens.end() || i->second.away ? nullptr : &i->second; }
const pm::adl::Library& AmdFake()
{
    static pm::adl::Library l; ++g_amd.loads; l = {}; l.context = &g_amd;
    l.count = [](void*, int* n) { *n = int(g_amd.screens.size()); return 0; };
    l.adapters = [](void*, pm::adl::Adapter* a, int) { for (const auto& [name, s] : g_amd.screens) { a->index = name + 100; a->displayName[0] = s.away || (g_amd.late && !g_amd.looks) ? '-' : g_amd.mirror ? 'T' : name; ++a; } return 0; };
    l.displays = [](void*, int adapter, int* n, pm::adl::Display** d, int) { *n = 1; *d = static_cast<pm::adl::Display*>(std::calloc(1, sizeof(pm::adl::Display))); (*d)->logicalAdapter = adapter; (*d)->logical = adapter - 100; (*d)->value = 3; return 0; };
    l.getCap = [](void*, int, int display, pm::adl::Cap* c) { AmdScreen* s = AmdAt(display); if (s && s->dark > 0) { --s->dark; return 1; } if (s) c->caps = s->caps; return s ? 0 : 1; };
    l.refresh = [](void*) { ++g_amd.looks; return 0; };
    l.getState = [](void*, int, int display, int* now, int*, int*, int*) { const AmdScreen* s = AmdAt(display); if (s) *now = s->uses; return s ? 0 : 1; };
    if (g_amd.setter) l.setState = [](void*, int adapter, int display, int uses, int rate) {
        AmdScreen* s = AmdAt(display); if (!s || rate || adapter != display + 100) return 1;
        if (g_amd.stop == Break::StopBefore) throw 1;
        g_amd.sets += std::string(1, char(display)) + std::to_string(uses) + (g_amd.refuse ? "! " : " "); if (g_amd.refuse) return 1;
        s->uses = uses & g_amd.keepsBits; s->dark = uses ? g_amd.dark : g_amd.darkBack; if (g_amd.stop == Break::StopAfter) throw 1;
        return 0; };
    return l;
}
// One evening on that table: players a, b, ..., each with its own writer and loop over the PC's one set of records.
// <p>+<screen>: p plays a film there (or its window goes there); <p>-: the film ends; <p>~: only time passes; <p>^: a seek; <p>!: p is killed. <screen>=<n>: the
// user's own change; <p>_: the next film a moment later; mirror: the screens show one picture; restart: the PC starts again; lost:, back:<screen>; at_once: Off and chosen again with no time between. next: another player starts; helper: a killed player's helper. mode:<n> the setting, followed as the app does; refuse, takes; busy, free: the turn
struct Evening {
    Texts records, holds; std::map<std::string, bool> dead; bool busy = false, quick = false; SwitchMode mode = SwitchMode::Experimental; uint16_t card = kVenAmd; int64_t ms = 100000; int boot = 1; std::vector<std::wstring> said; std::string clone;
    struct Player {
        pm::adl::ScreenSync io; OfThisBoot mine; FilmWriter w; FilmSwitch loop; pm::display::Settled<bool> now; bool film = false; char on = 'T';
        Player(Evening& e, const std::string& me)
            : io(AmdFake, [](const std::wstring& s) { return pm::WinFilmWriters::NameIn(Live(), s); }, [] { return std::wstring(L"T"); }), mine(e.records, std::to_wstring(e.boot)),
              w(RowOf("amd"), io, mine, { e.holds, std::wstring(me.begin(), me.end()), [&e](const std::wstring& p) { return !e.dead[std::string(p.begin(), p.end())]; }, [&e](bool) { return e.busy ? nullptr : std::make_shared<int>(0); }, [] { return ++g_amd.keeps > 0; } }),
              loop({ [this](const std::string& id) { return id == "amd" ? &w : nullptr; }, [&e](const std::wstring&) { return e.card; }, [&e] { return e.mode; } }, [&e](const std::wstring& s) { e.said.push_back(s); })
        { Screens(e); }
        static std::vector<pm::hdr::ActiveDisplay> Live()   // as Windows lists them
        {
            std::vector<pm::hdr::ActiveDisplay> v; for (const auto& [n, s] : g_amd.screens) if (!s.away) { v.emplace_back(); v.back().facts.attachment = n; v.back().gdi = g_amd.mirror ? 'T' : n; if (g_amd.mirror) v.back().facts.mirrorGroup = "1"; }
            return v;
        }
        void Screens(const Evening& e) { std::vector<pm::display::DisplayFacts> f; for (const auto& [n, s] : g_amd.screens) if (!s.away) { f.emplace_back(); f.back().session = f.back().attachment = n; f.back().mirrorGroup = g_amd.mirror ? "1" : e.clone; const int x = n == 'T' ? 0 : 100; f.back().desktop = { x, 0, x + 100, 100 }; } now.Screens(std::move(f)); loop.Screens(); }
    };
    std::map<std::string, std::unique_ptr<Player>> players; int starts = 0;
    Player& Of(const std::string& me) { auto& p = players[me]; if (!p) p = std::make_unique<Player>(*this, me); return *p; }
    void Pass(int64_t many) { for (int64_t t = 0; t < many; t += 250) { ms += 250; for (auto& [n, p] : players) { const int x = p->on == 'T' ? 10 : 110; if (p->now.See(p->film, pm::display::Rect{ x, 10, x + 50, 50 }, ms) && p->loop.Now(p->now.film, p->now.on, ms)) p->now.Again(ms); } } }
    void Do(const std::string& s)
    {
        const std::string rest = s.substr(s.find(':') + 1), me = s.substr(0, 1);
        if (s == "next") Of("n" + std::to_string(++starts)); else if (s == "helper") { Player h(*this, "h"); GiveBackFilms([&](const std::string&) { return &h.w; }, true); }
        else if (s == "refuse" || s == "takes") g_amd.refuse = s == "refuse"; else if (s == "busy" || s == "free") busy = s == "busy";
        else if (s == "at_once") { quick = true; Do("mode:0"); quick = false; Do("mode:2"); }
        else if (s.starts_with("mode:")) { mode = SwitchMode(rest[0] - '0'); Player app(*this, "app"); Follow({ [&] { return card; }, [&](const std::string& id) -> Writer* { return id == "amd" ? &app.w : nullptr; }, [] { return Programs{ { L"vlc.exe", L"C:\\v\\vlc.exe" } }; } }, mode); for (auto& [n, p] : players) p->now.Again(ms); }
        else if (s == "mirror") { g_amd.mirror = true; for (auto& [n, p] : players) p->Screens(*this); }
        else if (s == "restart") { for (auto& [n, p] : players) dead[n] = true; players.clear(); ++boot; for (auto& [n, x] : g_amd.screens) x.uses = 0; }
        else if (s.starts_with("lost:") || s.starts_with("back:")) { g_amd.screens[rest[0]].away = s[0] == 'l'; for (auto& [n, p] : players) p->Screens(*this); }
        else if (s[1] == '=') g_amd.screens[s[0]].uses = s[2] - '0';
        else if (s[1] == '!') { dead[me] = true; players.erase(me); }
        else { Player& p = Of(me); if (s[1] == '^') { p.film = false; Pass(1000); p.film = true; } else if (s[1] == '_') { p.film = false; Pass(3500); p.film = true; } else if (s[1] != '~') { p.film = s[1] == '+'; if (p.film) p.on = s[2]; } }
        if (!quick) Pass(9000);
    }
};
void FilmRows(logic_test::Counts& lt_counts_)
{
    struct R { const char *label, *steps, *sets; int t = 0, u = 0; void (*before)(Evening&) = nullptr; };   // t, u: what the screens hold at the end; sets: every call to the driver, ! = refused
    const R rows[] = {
        { "on for the film, then back", "a+T", "T7 ", 7 }, { "on for the film, then back", "a+T a-", "T7 T0 " }, { "time alone changes nothing", "a+T a~ a~", "T7 ", 7 },
        { "a seek changes nothing", "a+T a^", "T7 ", 7 },
        { "on already: left alone", "a+T b+T a- b-", "", 4, 0, [](Evening&) { g_amd.screens['T'].uses = 4; } },
        { "on already, switched off by the user during two films", "a+T T=0 b+T a- b-", "", 0, 0, [](Evening&) { g_amd.screens['T'].uses = 4; } },
        { "two films on one screen: the first goes", "a+T b+T a-", "T7 ", 7 }, { "two films on one screen: the last gives back", "a+T b+T a- b-", "T7 T0 " },
        { "two films on one screen, the first killed", "a+T b+T a! next", "T7 ", 7 }, { "then the last gives back", "a+T b+T a! helper b-", "T7 T0 " },
        { "two screens", "a+T b+U a-", "T7 U7 T0 ", 0, 7 }, { "it follows the player", "a+T a+U", "T7 T0 U7 ", 0, 7 }, { "and comes back from there", "a+T a+U a-", "T7 T0 U7 U0 " },
        { "the user's off stays", "a+T T=0 a~ a-", "T7 " }, { "the user's other value stays", "a+T T=4 a-", "T7 ", 4 }, { "the user's off stays for a second film too", "a+T T=0 b+T a- b-", "T7 " },
        { "refused: once a film", "refuse a+T a~ next a~", "T7! " }, { "refused: once a film and screen", "refuse a+T a+U a+T", "T7! U7! " }, { "refused: the next film asks again", "refuse a+T a- takes a+T", "T7! T7 ", 7 },
        { "killed: its helper", "a+T a! helper", "T7 T0 " }, { "killed: the next player's start", "a+T a! next", "T7 T0 " }, { "the PC stopped and the driver forgot it", "a+T a! T=0 next", "T7 " },
        { "killed, and the user's value since", "a+T a! T=4 next", "T7 ", 4 },
        { "the screen is lost: back when it returns", "a+T lost:T a- back:T", "T7 T0 " }, { "the driver refuses the way back: the next start", "a+T refuse a- takes next", "T7 T0! T0 " },
        { "the setting's Off during a film", "a+T mode:0", "T7 T0 " }, { "Off, then chosen again", "a+T mode:0 mode:2", "T7 T0 T7 ", 7 }, { "chosen during a film", "mode:0 a+T mode:2", "T7 ", 7 },
        { "Off and chosen again at once", "a+T at_once", "T7 T0 T7 ", 7 }, { "chosen with no film", "mode:0 mode:2 next", "" }, { "On is for what was tried", "mode:1 a+T a-", "" },
        { "another player has the turn: a little later", "busy a+T free a~ busy a- free a~", "T7 T0 " },
        { "a driver that keeps two of the three", "a+T b+T a- b-", "T7 T0 ", 0, 0, [](Evening&) { g_amd.keepsBits = 6; } },
        { "a driver that says yes and does nothing", "a+T a-", "T7 T0 ", 0, 0, [](Evening&) { g_amd.keepsBits = 0; } },
        { "a driver without the call", "a+T a-", "", 0, 0, [](Evening&) { g_amd.setter = false; } }, { "not in this mode", "a+T a-", "", 0, 0, [](Evening&) { g_amd.screens['T'].caps = 7; } },
        { "a screen without FreeSync, then one with it", "a+T a+U", "U7 ", 0, 7, [](Evening&) { g_amd.screens['T'].caps = 0; } }, { "a cloned screen", "a+T a-", "", 0, 0, [](Evening& e) { e.clone = "1"; } },
        { "the next film a moment later: held over the gap", "a+T a_ a_", "T7 ", 7 }, { "the setting's Off in the gap", "a+T a_ mode:0", "T7 T0 " },
        { "dark at the switch: looked at again, on, and back", "a+T a-", "T7 T0 ", 0, 0, [](Evening&) { g_amd.dark = g_amd.darkBack = 2; } }, { "dark for longer: held on to, and back", "a+T a- a~", "T7 T0 ", 0, 0, [](Evening&) { g_amd.dark = 7; } },
        { "mirrored during the film: given back behind it", "a+T mirror a-", "T7 T0 " }, { "... and the other one of the two is left alone", "a+U mirror a-", "U7 U0 ", 4, 0, [](Evening&) { g_amd.screens['T'].uses = 4; } }, { "mirrored, and the player killed: its helper", "a+T mirror a! helper", "T7 T0 " },
        { "the PC starts again, and the user switches it on since", "a+T restart T=7 next", "T7 ", 7 }, { "killed, and the PC starts again", "a+T a! restart next", "T7 " },
        { "a screen that came behind the driver's first look", "a+T a-", "T7 T0 ", 0, 0, [](Evening&) { g_amd.late = true; } },
    };
    for (const R& r : rows) {
        g_amd = {}; Evening e; if (r.before) r.before(e);
        std::istringstream in(r.steps); std::string bad; for (std::string s; in >> s;) e.Do(s);
        const int t = g_amd.screens['T'].uses, u = g_amd.screens['U'].uses;
        if (g_amd.sets != r.sets || t != r.t || u != r.u) bad = "sets " + g_amd.sets + "T " + std::to_string(t) + " U " + std::to_string(u);
        for (const char* p : { "a!", "b!", "helper" }) e.Do(p);   // every player killed: what is ours goes back, what is the user's stays
        const auto end = [&](int v) { return v == 7 && !strstr(r.steps, "restart") ? 0 : v; };
        if (!e.records.m.empty() || !e.holds.m.empty() || g_amd.screens['T'].uses != end(t) || g_amd.screens['U'].uses != end(u)) bad += " left behind";
        logic_test::Report(lt_counts_, bad.empty(), "a film's screen", __FILE__, __LINE__, std::string(r.label) + ": " + bad);
    }
    {   // no AMD card: its library is not even loaded; what is said, once
        g_amd = {}; Evening e; e.card = kVenNvidia; e.Do("a+T"); e.Do("mode:1"); e.Do("mode:2"); e.Do("a-"); e.Do("helper"); CHECK_EQ(g_amd.loads, 0);
        g_amd = {}; Evening f; g_amd.refuse = true; f.Do("a+T"); f.Do("a~"); f.Do("next"); CHECK(f.said.size() == 1 && f.said[0] == L"FreeSync: the change was refused; it is as it was");
        g_amd = {}; Evening g; g.Do("a+T"); CHECK(g_amd.keeps == 1 && g.said.size() == 1 && g.said[0].starts_with(L"FreeSync: on the screen that shows the film, for every program on it, while the film plays (Experimental: not tried on a real card yet)"));
    }
    {   // what the player's host says of it, live: on, on the screen it went to, refused, and none again behind the film, the setting's Off and on another card
        const auto word = [](Evening& e) { const FilmWord w = e.Of("a").loop.Word(); return w.row != &RowOf("amd") ? w.row ? "another" : "none" : w.refused ? "refused" : "on"; };
        const struct { const char *steps, *says; } says[] = { { "a~", "none" }, { "a+T", "on" }, { "a+T a+U", "on" }, { "a+T a-", "none" }, { "a+T mode:0", "none" }, { "a+T mode:0 mode:2", "on" }, { "mode:1 a+T", "none" },
            { "refuse a+T", "refused" }, { "refuse a+T a~ a~", "refused" }, { "refuse a+T a-", "none" }, { "refuse a+T mode:0", "none" }, { "refuse a+T a- takes a+T", "on" }, { "refuse a+T takes a+U", "on" }, { "refuse a+T takes a+U a+T", "refused" }, { "busy a+T", "none" } };
        for (const auto& r : says) { g_amd = {}; Evening e; std::istringstream in(r.steps); for (std::string s; in >> s;) e.Do(s); const std::string got = word(e); logic_test::Report(lt_counts_, got == r.says, "the word of a film's screen", __FILE__, __LINE__, std::string(r.steps) + ": " + got); }
    }
    for (const Break stop : { Break::StopBefore, Break::StopAfter }) {   // the player ends between the record and the switch, or right after the switch
        g_amd = {}; Evening e; g_amd.stop = stop; bool stopped = false; try { e.Do("a+T"); } catch (int) { stopped = true; }
        g_amd.stop = Break::None; const size_t kept = e.records.m.size(); const int was = g_amd.screens['T'].uses; e.Do("a!"); e.Do("next");
        logic_test::Report(lt_counts_, stopped && g_amd.keeps == 1 && kept == 1 && was == (stop == Break::StopAfter ? 7 : 0) && !g_amd.screens['T'].uses && e.records.m.empty(), "a stop in the middle of a film's switch", __FILE__, __LINE__, std::to_string(was));
    }
    {   // what a page asks: FreeSync first while it is off, nothing to offer once it is chosen, Windows' entry where FreeSync is on already
        g_amd = {}; Evening e; Evening::Player& p = e.Of("a"); Entries w; Texts t; ValueWriter win(RowOf("windows"), w, t);
        const SwitchPc pc = { [] { return kVenAmd; }, [&](const std::string& id) -> Writer* { return id == "amd" ? static_cast<Writer*>(&p.w) : id == "windows" ? &win : nullptr; }, [] { return Programs{ { L"vlc.exe", L"C:\\v\\vlc.exe" } }; } };
        const Offer off = Ask(pc); g_amd.screens['T'].uses = 7; const Offer on = Ask(pc); g_amd.screens['T'].uses = 0;
        CHECK(off.row == &RowOf("amd") && off.Open(SwitchMode::Off) && off.Open(SwitchMode::On) && !off.Open(SwitchMode::Experimental) && on.row == &RowOf("windows") && on.Open(SwitchMode::Off));
        const Did d = Follow(pc, SwitchMode::Experimental); CHECK(d.ok && d.say.starts_with(L"FreeSync: on the screen that shows the film, for every program on it") && d.say.find(L"windowed games: on for vlc.exe") != std::wstring::npos && g_amd.sets.empty() && t.m.size() == 1);
        g_amd.setter = false; const Did no = Follow(pc, SwitchMode::Experimental); CHECK(!no.ok && no.say.starts_with(L"FreeSync: this version of AMD's driver has no way to switch it") && Ask(pc).row != &RowOf("amd"));
        pm::vrr::DisplaySync s; g_amd.screens['T'].uses = 2; CHECK(pm::adl::QueryFreeSync(AmdFake(), L"T", s) && s.supported && s.usableInMode && s.switchedOn && !pm::adl::QueryFreeSync(AmdFake(), L"X", s) && !pm::adl::QueryFreeSync({}, L"T", s));
    }
}
void SwitchRows(logic_test::Counts& lt_counts_)
{
    const auto row = [&](bool ok, const char* label, int line, const std::string& more = "") { logic_test::Report(lt_counts_, ok, label, __FILE__, line, more); };
    const SwitchRow &win = RowOf("windows"), &intel = RowOf("intel");
    const std::wstring hc = L"C:\\Players\\mpc-hc64.exe", vlc = L"C:\\Players\\vlc.exe", on = L"SwapEffectUpgradeEnable=1;", gpu = L"GpuPreference=1; ";
    const Programs two = { { L"mpc-hc64.exe", hc, false, true }, { L"vlc.exe", vlc } };
    using Map = std::map<std::wstring, std::wstring>;
    {   // S1, S2: what a write that fails leaves
        struct R { const char* label; Break how; Map after; size_t records; const wchar_t* says; };
        for (const R& r : { R{ "S1 refused", Break::Refuse, { { hc, gpu } }, 0, L"refused; it is as it was" }, R{ "S2 read-back differs", Break::Lie, { { hc, gpu } }, 0, L"refused; it is as it was" },
                            R{ "S2 and no way back", Break::Stuck, { { hc, L"something else" } }, 1, L"not back yet" } }) {
            Entries e; Texts t; e.m = { { hc, gpu } }; e.how = r.how; ValueWriter w(win, e, t);
            const Did d = w.On({ two[0] }, true);
            row(!d.ok && e.m == r.after && t.m.size() == r.records && d.say.find(r.says) != std::wstring::npos, r.label, __LINE__);
        }
    }
    // S3, S4: the process ends between the record and the write, or right after the write; a new one puts back what was there, an absent entry as absent
    for (const Break stop : { Break::StopBefore, Break::StopAfter }) for (const Map& was : { Map{ { hc, gpu } }, Map{} }) {
        Entries e; Texts t; e.m = was; e.how = stop; bool stopped = false;
        try { ValueWriter(win, e, t).On({ two[0] }, true); } catch (int) { stopped = true; }
        e.how = Break::None; const bool held = t.m.size() == 1, off = ValueWriter(win, e, t).Off().ok;
        row(stopped && held && off && e.m == was && t.m.empty(), stop == Break::StopBefore ? "S3 stop before the write" : "S4 stop after the write", __LINE__);
    }
    {   // S5: two players; on twice keeps the first record; a value the user changed since stays; one that refuses keeps its own record only
        Entries e; Texts t; e.m = { { hc, gpu } }; ValueWriter w(win, e, t);
        const bool both = w.On(two, true).ok && w.On(two, true).ok && w.State(two) == 1 && t.m.size() == 2 && e.m == Map{ { hc, gpu + L"" + on }, { vlc, on } };
        Entries kept = e; Texts held = t; kept.m[vlc] = L"SwapEffectUpgradeEnable=0;"; ValueWriter u(win, kept, held); const Did d = u.Off();
        row(both && d.ok && d.say.find(vlc) != std::wstring::npos && held.m.empty() && kept.m == Map{ { hc, gpu }, { vlc, L"SwapEffectUpgradeEnable=0;" } }, "S5 two players", __LINE__);
        e.how = Break::Refuse; e.at = hc; const bool left = !w.Off().ok && t.m.size() == 1 && t.m.count(hc) && !e.m.count(vlc);
        e.how = Break::None; row(left && w.Off().ok && t.m.empty() && e.m == Map{ { hc, gpu } }, "S5 one refuses", __LINE__);
    }
    {   // S7: Windows' text, byte for byte but our token; taken out again with what another program wrote since kept
        Entries e; struct T { const wchar_t *was, *with; };
        for (const T& x : { T{ L"", L"SwapEffectUpgradeEnable=1;" }, T{ L"GpuPreference=1; ", L"GpuPreference=1; SwapEffectUpgradeEnable=1;" }, T{ L"AutoHDREnable=2097;GpuPreference=2", L"AutoHDREnable=2097;GpuPreference=2;SwapEffectUpgradeEnable=1;" },
                            T{ L"SwapEffectUpgradeEnable=0;AppStatus=0;", L"SwapEffectUpgradeEnable=1;AppStatus=0;" }, T{ L"A=1; swapeffectupgradeenable=1;", L"A=1; swapeffectupgradeenable=1;" } })
            row(e.On(Value(x.was)) == x.with, "S7 the token", __LINE__, pm::stored::Bytes(e.On(Value(x.was))));
        row(e.Undo(Value(gpu + on + L"AutoHDREnable=1;"), Value(gpu)) == Value(gpu + L"AutoHDREnable=1;") && e.Undo(Value(on + L"B=1;"), Value(L"SwapEffectUpgradeEnable=0;")) == Value(L"SwapEffectUpgradeEnable=0;B=1;")
                && e.Undo(Value(on + L"B=1;"), Value()) == Value(L"B=1;") && !e.Undo(Value(), Value(gpu)), "S7 undo keeps the rest", __LINE__);
        row(e.Slot({ L"DirectXUserGlobalSettings", L"C:\\x\\y.exe" }).empty() && e.Slot({ L"vlc.exe", L"" }).empty() && e.Slot({ L"mpv.exe", L"C:\\m\\mpv.exe" }) == L"C:\\m\\mpv.exe", "S7 slots", __LINE__);
    }
    {   // S9: the feature per program on every card, or nothing written; a value for each card, each back as it was
        Texts t; const Programs one = { two[1] };
        const auto use = [&](auto&& f) { const pm::igcl::Library lib = IntelSync(); pm::igcl::WindowedSync io(lib); ValueWriter w(intel, io, t); return f(w); };
        for (const bool perApp : { true, false }) {
            g_cards = { { perApp, !perApp, {} } };   // without the feature; with it, but not per program
            row(use([&](ValueWriter& w) { return w.State(one) == -1 && w.On(one, true).ok; }) && g_cards[0].v.empty() && t.m.empty(), perApp ? "S9 per program" : "S9 no feature", __LINE__);
        }
        g_cards = { { true, true, { { "vlc.exe", 2 } } }, {} };
        const bool on2 = use([&](ValueWriter& w) { return w.State(one) == 0 && w.On(one, true).ok && w.State(one) == 1; }) && g_cards[0].v["vlc.exe"] == 1 && g_cards[1].v["vlc.exe"] == 1;
        row(on2 && use([](ValueWriter& w) { return w.Off().ok; }) && g_cards[0].v["vlc.exe"] == 2 && g_cards[1].v["vlc.exe"] == 0 && t.m.empty(), "S9 two cards", __LINE__);
        row(use([&](ValueWriter& w) { return w.State({ { L"mpv.exe", L"C:\\m\\mpv.exe" } }) == -1; }), "S8 shared", __LINE__);
    }
    {   // S6, S8, S10: the owner over the three back ends, NVIDIA's on its fake driver
        Fake d; Store s; Entries e; Texts tw, ti; g_cards = { {} };
        struct Pass : NvDrsIo {   // a session is closed after each use: the driver stays
            NvDrsIo& d; explicit Pass(NvDrsIo& x) : d(x) {}
            void* Find(const std::wstring& x) override { return d.Find(x); } bool Facts(void* h, NvProfileFacts& f, uint32_t& n) override { return d.Facts(h, f, n); }
            bool Read(void* h, uint32_t i, NvRead& r) override { return d.Read(h, i, r); } bool Set(void* h, uint32_t i, uint32_t v) override { return d.Set(h, i, v); }
            bool Delete(void* h, uint32_t i) override { return d.Delete(h, i); } bool RestoreDefault(void* h, uint32_t i) override { return d.RestoreDefault(h, i); }
            void* Create(const std::wstring& n, const std::wstring& a) override { return d.Create(n, a); } bool DeleteProfile(void* h) override { return d.DeleteProfile(h); }
            void* Global() override { return d.Global(); } bool Save() override { return d.Save(); }
        };
        NvWriter nv([&] { return std::make_unique<Pass>(d); }, s, [](NvElevOp, const std::wstring&) { return NvElevStart{ false, 1223, 0 }; });
        const pm::igcl::Library lib = IntelSync(); pm::igcl::WindowedSync io(lib); ValueWriter wi(intel, io, ti), ww(win, e, tw);
        uint16_t vendor = kVenNvidia; g_amd = {}; Evening film;
        const SwitchPc pc = { [&] { return vendor; }, [&](const std::string& id) -> Writer* { return id == "nvidia" ? static_cast<Writer*>(&nv) : id == "intel" ? &wi : id == "amd" ? static_cast<Writer*>(&film.Of("a").w) : &ww; }, [&] { return two; } };
        const auto held = [&] { return std::string(nv.Holds() ? "n" : "-") + (wi.Holds() ? "i" : "-") + (ww.Holds() ? "w" : "-"); };
        struct C { const char* label; uint16_t vendor; SwitchMode mode; const char* held; };
        for (const C& c : { C{ "S8 NVIDIA alone", kVenNvidia, SwitchMode::Experimental, "n--" }, C{ "S8 chosen", kVenIntel, SwitchMode::On, "---" }, C{ "S8 Intel and Windows", kVenIntel, SwitchMode::Experimental, "-iw" },
                            C{ "S6 left out goes back", kVenIntel, SwitchMode::On, "---" }, C{ "S8 AMD", kVenAmd, SwitchMode::Experimental, "--w" }, C{ "S6 another card now", kVenNvidia, SwitchMode::On, "n--" } }) {
            vendor = c.vendor; const bool ok = Follow(pc, c.mode).ok; const std::string now = held(); row(ok && now == c.held && g_amd.sets.empty(), c.label, __LINE__, now + g_amd.sets);
        }
        // S10: the same two players through policy.h itself, word for word and value for value
        Fake d2; Store s2; ApplyNv(d2, s2, NvTargetsFor({ L"mpc-hc64.exe", L"vlc.exe" }, L""));
        bool same = d.creates > 0 && s.raw.size() == s2.raw.size(); std::list<FP> alive; for (const FP& p : d.ps) if (p.alive) alive.push_back(p);
        for (const FP& p : d2.ps) same = same && std::any_of(alive.begin(), alive.end(), [&](const FP& q) { return q.apps == p.apps && q.vals.size() == p.vals.size() && std::equal(p.vals.begin(), p.vals.end(), q.vals.begin(), [](auto& a, auto& b) { return a.first == b.first && a.second.value == b.second.value; }); });
        row(same && alive.size() == d2.ps.size() && Ask(pc).row == &kSwitchRows[0] && Ask(pc).state == 1, "S10 NVIDIA as before", __LINE__);
        vendor = kVenAmd; Follow(pc, SwitchMode::Experimental); vendor = kVenNvidia; nv.On(two, false); wi.On(two, false);
        const bool all = held() == "niw"; const Did off = Follow(SwitchPc{ {}, pc.writer, {} }, SwitchMode::Off);   // Setup's removal: no card asked, no player looked up
        row(all && off.ok && held() == "---" && e.m.empty() && g_cards[0].v["vlc.exe"] == 0 && std::none_of(d.ps.begin(), d.ps.end(), [](const FP& p) { return p.alive; }), "S6 uninstall", __LINE__, held());
        // a player's start: nothing while Off; itself alone, and only where it is not switched yet
        vendor = kVenAmd; const int w0 = e.writes; AtStart(pc, SwitchMode::Off, two[1]); AtStart(pc, SwitchMode::On, two[1]); const bool none = e.writes == w0;
        AtStart(pc, SwitchMode::Experimental, two[1]); AtStart(pc, SwitchMode::Experimental, two[1]);
        row(none && e.writes == w0 + 1 && e.m == Map{ { vlc, on } }, "S8 a player's start", __LINE__);
    }
}
}  // namespace

LOGIC_MODULE(vrr)
{
    // a player on Wayland is told by its line to the compositor, whatever the session names it (vrr_active.h WindowSign)
    { using pmvs::WaylandSocket; CHECK(WaylandSocket("/run/user/1000/wayland-0", "") && WaylandSocket("/run/user/1000/wayland-1", "") && WaylandSocket("/run/user/1000/sway.sock", "sway.sock") && WaylandSocket("/tmp/own", "/tmp/own")
        && !WaylandSocket("", "") && !WaylandSocket("/run/user/1000/bus", "") && !WaylandSocket("/run/user/1000/pipewire-0", "wayland-0") && !WaylandSocket("/run/user/1000/bus", "wayland-0")); }
    const Player* hc = FindById(L"mpc-hc");
    const std::vector<NvTarget> t = { { hc, L"" } };
    {   // gate 0 on NVIDIA's profile (MPC, Unreal CRC: FIXED with ALLOW, R8): nothing written, nothing recorded, state 0, a note
        Fake d; Store s; FP* mpc = d.add(Predefined(L"Media Player Classic", { L"mpc-hc64.exe", L"vlc.exe" }, 0));
        const size_t before = mpc->vals.size();
        const NvApplyResult r = ApplyNv(d, s, t);
        // gate 0 on NVIDIA's profile: no write, no record, no save; reported as gated with a note
        CHECK(r.written.empty() && r.gated.size() == 1 && d.sets == 0 && d.saves == 0 && s.m.empty() && mpc->vals.size() == before && !r.notes.empty());
        mpc->vals[kNvVrrModeId] = { true, false, 2 }; mpc->vals[kNvVrrRequestId] = { true, false, 2 }; mpc->vals[kNvVrrAppOverrideId] = { true, false, 0 };
        // gate 0: 2 / 2 + ALLOW still reads as off
        CHECK(StateNv(d, t, L"mpc-hc64.exe") == 0);
    }
    {   // the same profile without the gate (EA-like: ALLOW gives VRR, R7) and with the gate at 1: written as before
        for (int gate : { -1, 1 }) {
            Fake d; Store s; FP* mpc = d.add(Predefined(L"Media Player Classic", { L"mpc-hc64.exe" }, gate));
            const NvApplyResult r = ApplyNv(d, s, t);
            // gate < 0 ? "no gate: ALLOW + 2 / 2 written and recorded" : "gate 1: written as without the gate"
            CHECK(r.written.size() == 1 && r.gated.empty() && mpc->vals[kNvVrrAppOverrideId].value == 0 && mpc->vals[kNvVrrModeId].value == 2 && s.m.size() == 1
                  && StateNv(d, t, L"mpc-hc64.exe") == 1);
        }
    }
    {   // the gate counts only on NVIDIA's profile: a user profile with 1077A11A = 0 is not "gated" (the rule is the predefined record, R8)
        Fake d; Store s; FP own; own.name = L"Mine"; own.apps = { L"mpc-hc64.exe" }; own.vals[kNvVrrGateId] = { true, false, 0 }; d.add(own);
        NvProfileFacts f; uint32_t n = 0;
        // a user's profile is never gated
        CHECK(NvFacts(d, d.Find(L"mpc-hc64.exe"), f, n) && f.found && !f.gated && PlanNv(*hc, f, L"").kind == NvPlanKind::UseOwn);
    }
    {   // VRR-W1 route 1: the elevated step over a gated NVIDIA profile, one walk apply -> restore (pure parts; the live step needs UAC)
        const std::wstring x = L"mpc-hc64.exe";
        Fake d; Store s; FP* mpc = d.add(Predefined(L"Media Player Classic", { x, L"mpc-be64.exe" }, 0));
        const std::vector<NvTarget> tt = { { hc, L"" } };
        NvElevOp op{}; auto at = [&]() -> NvDrsIo* { return &d; }; auto none = []() -> NvDrsIo* { return nullptr; };
        // the step's argv (through the helper's entry): apply / restore + a known player exe only; no driver: nothing written
        bool bad = true;
        for (const std::vector<std::wstring>& a : std::vector<std::vector<std::wstring>>{ {}, { L"apply" }, { L"apply", x, x }, { L"apply", L"cmd.exe" }, { L"set", x }, { L"apply", L"" } })
            bad = bad && NvGateMain(a, at) == kElevBadArgs;
        CHECK(NvElevArgs(L"apply", x, op) && op == NvElevOp::Apply && NvElevArgs(L"restore", L"MPC-HC64.EXE", op) && op == NvElevOp::Restore
              && bad && NvGateMain({ L"apply", x }, none) == kElevNoDriver && d.sets == 0);
        NvPreRecord undo; const bool rec = NvRecordGated(d, s, x, undo);
        const NvRestoreRecord r0 = s.m.count(L"Media Player Classic") ? s.m[L"Media Player Classic"] : NvRestoreRecord{};
        const NvRestoreRecord back = DecodeRecord(L"Media Player Classic", EncodeRecord(r0));
        // record before the step, in the user's store: gate + override as NVIDIA defaults (restore = restore-default), round trip keeps the gate
        CHECK(rec && r0.gate.origin == OldOrigin::NvidiaDefault && r0.gate.value == 0 && r0.appOverride.origin == OldOrigin::NvidiaDefault && back.gate.origin == OldOrigin::NvidiaDefault && d.sets == 0);
        const int ap = NvGateMain({ L"apply", x }, at);   // write + fresh-session read-back
        // apply writes exactly the elevated set (gate 1, override 0), read back as written
        CHECK(ap == kElevOk && d.sets == int(kNvElevatedCount) && mpc->vals[kNvVrrGateId].value == 1 && mpc->vals[kNvVrrAppOverrideId].value == 0 && mpc->vals.size() == 2);
        const NvApplyResult w = ApplyNv(d, s, tt);
        // then the normal path writes 2 / 2 under the same record and the state reads on
        CHECK(w.written.size() == 1 && s.m.size() == 1 && s.m[L"Media Player Classic"].gate.origin == OldOrigin::NvidiaDefault && StateNv(d, tt, x) == 1);
        std::vector<std::wstring> need, kept; bool ok = false;
        const int rs = NvElevRestoreAll(at, s, [&](NvElevOp o, const std::wstring& e) { need.push_back(e); return NvElevStart{ true, 0, NvGateMain({ o == NvElevOp::Restore ? L"restore" : L"apply", e }, at) }; }, kept, ok);
        // restore through the caller's seam (store kept as the registry keeps it): one elevated step for the gated record,
        // elevated set back to NVIDIA's defaults, then the rest; no leftover gate, no false "changed since", record removed, profile as found
        CHECK(need.size() == 1 && need[0] == x && rs == kElevOk && ok && kept.empty() && s.m.empty()
              && mpc->vals[kNvVrrGateId].isNvidiaDefault && mpc->vals[kNvVrrGateId].value == 0 && mpc->vals[kNvVrrAppOverrideId].isNvidiaDefault && mpc->vals[kNvVrrAppOverrideId].value == 1 && mpc->vals.size() == 2);
    }
    {   // VRR-W1: the step refuses where no gate holds; records without the gate leave it; declined is its own text
        Fake d; Store s; FP* mpc = d.add(Predefined(L"Media Player Classic", { L"mpc-hc64.exe" }, 1));
        const std::vector<NvTarget> tt = { { hc, L"" } };
        ApplyNv(d, s, tt);
        std::vector<std::wstring> kept; NvPreRecord u;
        const bool notGated = NvElevated(d, NvElevOp::Apply, L"mpc-hc64.exe") == kElevNotGated, noRecord = !NvRecordGated(d, s, L"mpc-hc64.exe", u);
        const bool noGateRec = s.m.size() == 1 && s.m.begin()->second.gate.origin == OldOrigin::NotRecorded && NvElevatedRestores(s).empty();
        const bool ok = RestoreNv(d, s, kept);
        // ungated NVIDIA profile (gate 1): no elevated step, no gate in the record, restore leaves the gate with no "changed since"
        CHECK(notGated && noRecord && noGateRec && ok && kept.empty() && mpc->vals[kNvVrrGateId].value == 1 && mpc->vals[kNvVrrGateId].isNvidiaDefault
              && RestoreStep({ OldOrigin::NotRecorded, 0 }, 1, 1) == NvRestoreStep::Leave);
        // plain results: declined, refused and done are distinct texts; every exit code of the step has its own words (bad
        // arguments and a failed start share "could not be started")
        bool worded = NvElevText(kElevBadArgs, NvElevOp::Apply) == NvElevText(kElevStartFailed, NvElevOp::Apply);
        for (int rc : { int(kElevOk), int(kElevNoDriver), int(kElevNoProfile), int(kElevNotGated), int(kElevRefused), int(kElevSaveFailed), int(kElevVerifyFailed), int(kElevDeclined) })
            for (NvElevOp o : { NvElevOp::Apply, NvElevOp::Restore }) worded = worded && NvElevText(rc, o) != NvElevText(-1, o);
        CHECK(worded && NvElevText(kElevDeclined, NvElevOp::Apply) != NvElevText(kElevRefused, NvElevOp::Apply) && NvElevText(kElevOk, NvElevOp::Apply) != NvElevText(kElevOk, NvElevOp::Restore));
        // the driver does not keep the written gate (read-back fails after Save): the helper rolls its write back
        Fake g; FP* m2 = g.add(Predefined(L"Media Player Classic", { L"mpc-hc64.exe" }, 0)); int opens = 0;
        const int vf = NvGateMain({ L"apply", L"mpc-hc64.exe" }, [&]() -> NvDrsIo* { if (++opens == 2) m2->vals[kNvVrrGateId] = NvRead{ true, false, 0 }; return &g; });
        CHECK(vf == kElevVerifyFailed && opens == 3 && m2->vals[kNvVrrAppOverrideId].isNvidiaDefault && m2->vals[kNvVrrAppOverrideId].value == 1);
    }
    {   // VRR-W2: apply only on a Gated plan; a declined step leaves no record; a pending gate never blocks the other records
        Fake d; Store s; FP* mpc = d.add(Predefined(L"Media Player Classic", { L"mpc-hc64.exe", L"mpv.exe" }, 0));
        NvPreRecord u;
        // a shared-name row (mpv.exe) on NVIDIA's gated profile: no elevated write, no record
        CHECK(NvElevated(d, NvElevOp::Apply, L"mpv.exe") == kElevNotGated && !NvRecordGated(d, s, L"mpv.exe", u) && d.sets == 0 && s.m.empty());
        // the caller's start seam: declined (1223), a failed start, a step that stopped before Save: the record is undone,
        // nothing written, the declined text exact; a step that wrote (read back ours) keeps the record
        auto at = [&]() -> NvDrsIo* { return &d; };
        bool undone = true;
        for (const NvElevStart st : { NvElevStart{ false, 1223, 0 }, NvElevStart{ false, 2, 0 }, NvElevStart{ true, 0, kElevRefused } })
            undone = undone && NvElevApply(at, s, L"mpc-hc64.exe", [&](NvElevOp, const std::wstring&) { return st; }) == (st.started ? st.exitCode : st.lastError == 1223 ? kElevDeclined : kElevStartFailed)
                     && s.m.empty() && s.raw.empty() && NvElevatedRestores(s).empty() && d.sets == 0;
        CHECK(undone && NvElevText(kElevDeclined, NvElevOp::Apply) == L"Nothing was changed: Windows' permission was not given.");
        const std::vector<NvTarget> tb = { { FindById(L"mpc-be"), L"" } };
        const int kept1 = NvElevApply(at, s, L"mpc-hc64.exe", [&](NvElevOp, const std::wstring& x) { return NvElevStart{ true, 0, NvGateMain({ L"apply", x }, at) }; });
        CHECK(kept1 == kElevOk && NvElevatedRestores(s).size() == 1);
        ApplyNv(d, s, tb);
        d.admin = false; std::vector<std::wstring> kept; bool ok = false;
        const int rd = NvElevRestoreAll(at, s, [](NvElevOp, const std::wstring&) { return NvElevStart{ false, 1223, 0 }; }, kept, ok);
        // the restore's elevated step declined: only the gated record waits (kept), the other player's record is restored and
        // removed, and the note says PushMPC asks again next time
        CHECK(rd == kElevDeclined && ok && s.m.size() == 1 && s.m.count(L"Media Player Classic") && kept.size() == 1 && d.ps.back().alive == false && mpc->vals[kNvVrrGateId].value == 1
              && NvElevText(rd, NvElevOp::Restore) == L"NVIDIA's settings were not put back: Windows' permission was not given. PushMPC asks again next time.");
        // the next restore's step finds the profile gone or no longer gated: done, the record goes, nothing waits
        for (const int gone : { int(kElevNoProfile), int(kElevNotGated) }) {
            Store c = s; std::vector<std::wstring> k2; bool ok2 = false;
            CHECK(NvElevRestoreAll(at, c, [&](NvElevOp, const std::wstring&) { return NvElevStart{ true, 0, gone }; }, k2, ok2) == kElevOk && ok2 && c.m.empty() && NvElevatedRestores(c).empty());
        }
    }
    MovedRows(lt_counts_);
    SwitchRows(lt_counts_);
    FilmRows(lt_counts_);
}
