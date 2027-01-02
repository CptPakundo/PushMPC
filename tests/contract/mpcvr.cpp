// Module "mpcvr": contract check of the MPC Video Renderer adapter (platform/renderer/mpcvr.h) and its decision
// (logic/vrr/policy.h RendererVpOff, VpSwitchFor) over a fake IVideoRenderer and a fake saved key: no renderer, no registry.
#include "logic_test.h"
#include "../../platform/renderer/mpcvr.h"
#include <algorithm>
#include <array>
#include <cwchar>

using namespace pm;
namespace {
struct FakeVpFmts { bool bNV12 = true, bP01x = true, bYUY2 = true, bOther = true; bool operator==(const FakeVpFmts&) const = default; };
struct FakeSettings { bool bUseD3D11 = true, bShowStats = false; int iResizeStats = 0, iTexFormat = 0; FakeVpFmts VPFmts;
                      bool bHdrLocalToneMapping = false; int iHdrLocalToneMappingType = 1, iHdrDoviToneMappingType = 6, iHdrDisplayMaxNits = 1000; bool operator==(const FakeSettings&) const = default; };
struct FakeRenderer {   // IVideoRenderer's three settings methods, with counters; SaveSettings writes the (one, shared) saved key
    FakeSettings sets; int gets = 0, setsCalls = 0, saves = 0;
    static inline FakeSettings saved; static inline uint64_t savedAt = 1;
    void GetSettings(FakeSettings& s) { ++gets; s = sets; }
    void SetSettings(const FakeSettings& s) { ++setsCalls; sets = s; }
    long SaveSettings() { ++saves; saved = sets; ++savedAt; return 0; }
};
struct FakeStore {   // player: the process the next session runs in; alive: who still does
    static inline std::vector<mpcvr::VpMark> marks; static inline uint32_t player = 1; static inline std::vector<uint32_t> alive;
    static void New() { FakeRenderer::saved = {}; marks.clear(); player = 1; alive = { 1 }; }
    static void Kill(uint32_t p) { std::erase(alive, p); }
    static FakeRenderer Start(uint32_t p) { player = p; alive.push_back(p); FakeRenderer r; r.sets = FakeRenderer::saved; return r; }   // a renderer starts from what is saved
    static bool SavedOn(vrr::VpSwitch sw) { return mpcvr::VpBit(FakeRenderer::saved.VPFmts, sw); }
    static uint64_t SavedAt() { return FakeRenderer::savedAt; }
    static mpcvr::VpMark Own() { mpcvr::VpMark m; m.pid = player; return m; }
    static bool Alive(const mpcvr::VpMark& m) { return std::find(alive.begin(), alive.end(), m.pid) != alive.end(); }
    static std::vector<mpcvr::VpMark> Marks() { return marks; }
    static void Drop(const mpcvr::VpMark& m) { std::erase_if(marks, [&](const mpcvr::VpMark& o) { return o.pid == m.pid && o.session == m.session; }); }
    static void Put(const mpcvr::VpMark& m) { Drop(m); marks.push_back(m); }
};
using Session = mpcvr::VpSession<FakeSettings, FakeRenderer*, FakeStore>;
mpcvr::Identity Id(unsigned a, unsigned b, unsigned c, unsigned rev) { mpcvr::Identity i; i.found = true; i.major = a; i.minor = b; i.build = c; i.rev = rev; return i; }
}  // namespace

LOGIC_MODULE(mpcvr)
{
    using vrr::VpSwitch; using vrr::FourCc;
    // the renderer's own mapping: NV12; P010 / P016; YUY2; everything else (Y410, Y416, ARGB32's non-FOURCC first field)
    CHECK(vrr::VpSwitchFor(FourCc("NV12")) == VpSwitch::Nv12);
    CHECK(vrr::VpSwitchFor(FourCc("P010")) == VpSwitch::P01x);
    CHECK(vrr::VpSwitchFor(FourCc("P016")) == VpSwitch::P01x);
    CHECK(vrr::VpSwitchFor(FourCc("YUY2")) == VpSwitch::Yuy2);
    CHECK(vrr::VpSwitchFor(FourCc("Y410")) == VpSwitch::Other);
    CHECK(vrr::VpSwitchFor(0x773C9AC0u) == VpSwitch::Other);
    // when: not with the user's fixed refresh, not on a display known unable; Unknown acts; the reason reaches Begin's answer untouched
    using vrr::VpOff; constexpr VpOff W = VpOff::Wanted;
    CHECK(vrr::RendererVpOff(false, vrr::Tri::Yes) == W && vrr::RendererVpOff(false, vrr::Tri::Unknown) == W);
    CHECK(vrr::RendererVpOff(false, vrr::Tri::No) == VpOff::DisplayNoVrr && vrr::RendererVpOff(true, vrr::Tri::Yes) == VpOff::UserFixedRefresh);
    for (const VpOff why : { VpOff::UserFixedRefresh, VpOff::DisplayNoVrr }) {
        FakeRenderer r; Session s;
        CHECK(s.Begin(&r, Id(0, 10, 9, 2605), VpSwitch::Other, why) == (why == VpOff::UserFixedRefresh ? mpcvr::VpResult::UserFixedRefresh : mpcvr::VpResult::DisplayNoVrr));
        CHECK(r.gets == 0 && s.End() == mpcvr::VpEnd::NothingToRestore);
    }

    // switch off exactly the format's bit, restore the exact old value, never save
    for (const VpSwitch sw : { VpSwitch::Nv12, VpSwitch::P01x, VpSwitch::Yuy2, VpSwitch::Other }) {
        FakeRenderer r; const FakeSettings before = r.sets; Session s;
        CHECK(s.Begin(&r, Id(0, 10, 9, 2605), sw, W) == mpcvr::VpResult::SwitchedOff);
        CHECK(!mpcvr::VpBit(r.sets.VPFmts, sw));
        int on = r.sets.VPFmts.bNV12 + r.sets.VPFmts.bP01x + r.sets.VPFmts.bYUY2 + r.sets.VPFmts.bOther;
        CHECK_EQ(on, 3);
        CHECK(s.Begin(&r, Id(0, 10, 9, 2605), sw, W) == mpcvr::VpResult::SwitchedOff && r.setsCalls == 1);   // a second connect: nothing re-recorded
        CHECK(s.End() == mpcvr::VpEnd::Restored);
        CHECK(r.sets == before);
        CHECK_EQ(r.saves, 0);
    }
    {   // already off (the user's own): untouched, nothing to restore
        FakeRenderer r; r.sets.VPFmts.bOther = false; Session s;
        CHECK(s.Begin(&r, Id(0, 11, 2, 2651), VpSwitch::Other, W) == mpcvr::VpResult::AlreadyOff);
        CHECK(s.End() == mpcvr::VpEnd::NothingToRestore);
        CHECK(!r.sets.VPFmts.bOther && r.setsCalls == 0);
    }
    {   // the user switched it back on meanwhile: kept, no write at End
        FakeRenderer r; Session s;
        s.Begin(&r, Id(0, 11, 2, 2672), VpSwitch::Other, W);
        r.sets.VPFmts.bOther = true;
        CHECK(s.End() == mpcvr::VpEnd::LeftAsIs);
        CHECK(r.sets.VPFmts.bOther && r.setsCalls == 1 && !s.Active());
    }
    {   // the renderer saved while our bit was off (its property page's OK, its statistics toggle): End saves the user's value again
        FakeRenderer::saved = {}; FakeRenderer r; Session s;
        CHECK(s.Begin(&r, Id(0, 11, 1, 2636), VpSwitch::Other, W) == mpcvr::VpResult::SwitchedOff);
        r.SaveSettings();
        CHECK(!FakeRenderer::saved.VPFmts.bOther);
        CHECK(s.End() == mpcvr::VpEnd::RestoredAndResaved && FakeRenderer::saved.VPFmts.bOther && FakeRenderer::saved == r.sets && r.saves == 2);
    }
    { const auto* const last = mpcvr::LayoutOf(Id(0, 11, 3, 2674)); CHECK(last && last->vp && last->toneMap); }   // the release of 27 December 2026: its video processor, and the HDR settings
    // killed in a session (no End), then the next player, its renderer made from what is saved. The filter's look comes once a second
    const mpcvr::Identity id = Id(0, 11, 1, 2636);
    const auto userSets = [](bool on) { FakeRenderer::saved.VPFmts.bOther = on; ++FakeRenderer::savedAt; };   // in the renderer's page, without PushMPC
    const struct { const char* what; bool renderSaved; std::vector<bool> user; VpSwitch next; mpcvr::VpResult begins; bool otherOn; } kKilled[] = {
        { "killed after the renderer saved our off: the next session gives the user's on back", true, {}, VpSwitch::Other, mpcvr::VpResult::SwitchedOff, true },
        { "killed, nothing saved: nothing to repair", false, {}, VpSwitch::Other, mpcvr::VpResult::SwitchedOff, true },
        { "the mark of another switch is no reason", true, {}, VpSwitch::Nv12, mpcvr::VpResult::AlreadyOff, false },
        { "killed, nothing saved, then the user turns it off: it stays off", false, { false }, VpSwitch::Other, mpcvr::VpResult::AlreadyOff, false },
        { "saved and killed, the user on, then off again: it stays off", true, { true, false }, VpSwitch::Other, mpcvr::VpResult::AlreadyOff, false },
    };
    for (const auto& k : kKilled) {
        FakeStore::New(); FakeRenderer::saved.VPFmts.bNV12 = k.next != VpSwitch::Nv12;   // NV12 off: the user's own
        FakeRenderer r = FakeStore::Start(2); Session s; s.Begin(&r, id, VpSwitch::Other, W);
        if (k.renderSaved) r.SaveSettings();
        s.Look(); FakeStore::Kill(2);
        for (const bool on : k.user) userSets(on);
        FakeRenderer r2 = FakeStore::Start(3); Session s2; const auto got = s2.Begin(&r2, id, k.next, W); s2.End();
        CHECK_MSG(got == k.begins && FakeRenderer::saved.VPFmts.bOther == k.otherOn && r2.saves == int(k.renderSaved && k.otherOn), "%s", k.what);
    }
    for (const bool sameFormat : { true, false }) {   // the first one ends before the other's off is saved, or (on another format) after it
        FakeStore::New(); FakeRenderer a = FakeStore::Start(2); Session one; one.Begin(&a, id, sameFormat ? VpSwitch::Other : VpSwitch::Nv12, W);
        FakeRenderer b = FakeStore::Start(3); Session two; two.Begin(&b, id, VpSwitch::Other, W);
        if (sameFormat) one.End();
        b.SaveSettings(); two.Look(); one.End(); FakeStore::Kill(3);
        FakeRenderer n = FakeStore::Start(4); Session next; const auto got = next.Begin(&n, id, VpSwitch::Other, W); next.End();
        CHECK_MSG(got == mpcvr::VpResult::SwitchedOff && FakeRenderer::saved.VPFmts.bOther, "two players: the first one's end leaves the other's mark");
    }
    {
        FakeStore::New(); FakeRenderer a = FakeStore::Start(2); Session gone; gone.Begin(&a, id, VpSwitch::Other, W); FakeStore::Kill(2);
        FakeRenderer b = FakeStore::Start(3); Session runs; runs.Begin(&b, id, VpSwitch::Other, W);
        FakeRenderer n = FakeStore::Start(4); Session next; next.Begin(&n, id, VpSwitch::Other, VpOff::UserFixedRefresh);
        CHECK_MSG(FakeStore::marks.size() == 1 && FakeStore::marks[0].pid == 3, "a gone player's mark without a proof goes at the next start, also when nothing is switched");
        runs.End(); CHECK_MSG(FakeStore::marks.empty(), "a normal End leaves no mark");
    }
    {   // the real marks, in this run's own settings root
        mpcvr::VpMark m = mpcvr::VpStore::Own(); m.sw = 2; m.session = 7; m.proof = 9; mpcvr::VpStore::Put(m); const auto v = mpcvr::VpStore::Marks(); mpcvr::VpStore::Drop(m);
        CHECK(pm::Root() != pm::names::kRegRoot && v.size() == 1 && v[0].pid == m.pid && v[0].start == m.start && v[0].sw == 2 && v[0].session == 7 && v[0].proof == 9
              && mpcvr::VpStore::Alive(v[0]) && mpcvr::VpStore::Marks().empty());
    }
    if (CHECK(pm::Root() != pm::names::kRegRoot), pm::Root() != pm::names::kRegRoot) {   // the saved HDR settings: before each write of ours what the user has is noted for the uninstall, also what they set since; the nits once
        const std::wstring key = RegKey(L"TestRenderer"), kept = RegKey(names::kRegSubMpcVrBackup); constexpr int kNone = -1, kAbsent = -2;   // no value; "absent"
        static const wchar_t* const kName[] = { L"HdrLocalToneMapping", L"HdrLocalToneMappingType", L"HdrDisplayNits" };
        const auto read = [&](const std::wstring& at, int i) { DWORD v = 0, n = sizeof v; if (RegGetValueW(HKEY_CURRENT_USER, at.c_str(), kName[i], RRF_RT_REG_DWORD, nullptr, &v, &n) == ERROR_SUCCESS) return int(v);
            wchar_t t[16]; n = sizeof t; return RegGetValueW(HKEY_CURRENT_USER, at.c_str(), kName[i], RRF_RT_REG_SZ, nullptr, t, &n) == ERROR_SUCCESS && !std::wcscmp(t, L"absent") ? kAbsent : kNone; };
        const struct { const char* what; std::array<int, 3> user; DWORD nits; std::array<int, 3> noted; const char* wrote; } kSteps[] = {   // user: what they set before it (kNone: taken out)
            { "first: what is there", { kNone, 2, 400 }, 1000, { kAbsent, 2, 400 }, "HdrLocalToneMapping=1 HdrLocalToneMappingType=7 HdrDisplayNits=1000" },
            { "ours stand: nothing", { 1, 7, 1000 }, 1000, { kAbsent, 2, 400 }, "" },
            { "another display: its nits alone", { 1, 7, 1000 }, 600, { kAbsent, 2, 400 }, "HdrDisplayNits=600" },
            { "set by the user since", { 0, 4, 900 }, 600, { 0, 4, 400 }, "HdrLocalToneMapping=1 HdrLocalToneMappingType=7 HdrDisplayNits=600" },
            { "taken out by the user since", { 1, kNone, 600 }, 600, { 0, kAbsent, 400 }, "HdrLocalToneMappingType=7" } };
        RegDeleteTreeW(HKEY_CURRENT_USER, kept.c_str());   // a world of its own may bring one along
        for (const auto& s : kSteps) {
            for (int i = 0; i < 3; ++i) { const DWORD v = DWORD(s.user[size_t(i)]); if (s.user[size_t(i)] == kNone) RegDeleteKeyValueW(HKEY_CURRENT_USER, key.c_str(), kName[i]); else RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), kName[i], REG_DWORD, &v, sizeof v); }
            const std::string wrote = mpcvr::SaveHdrToneMap(s.nits, key.c_str()); const std::array<int, 3> noted{ read(kept, 0), read(kept, 1), read(kept, 2) };
            CHECK_MSG(wrote == s.wrote && noted == s.noted && read(key, 0) == 1 && read(key, 1) == 7 && read(key, 2) == int(s.nits), "%s: wrote '%s', noted %d %d %d", s.what, wrote.c_str(), noted[0], noted[1], noted[2]);
        }
        CHECK(!RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str()) && !RegDeleteTreeW(HKEY_CURRENT_USER, kept.c_str()));
    }
    // builds outside the proven table (older, newer, a revision past the last read, another module): no call at all
    for (const mpcvr::Identity& id : { Id(0, 10, 8, 2600), Id(0, 11, 3, 2700), Id(0, 11, 3, 2675), Id(0, 11, 3, 2673), Id(0, 11, 2, 2673), Id(0, 11, 1, 2640), Id(0, 11, 2, 2621), mpcvr::Identity{} }) {
        FakeRenderer r; Session s;
        CHECK(s.Begin(&r, id, VpSwitch::Other, W) == (id.found ? mpcvr::VpResult::NotProven : mpcvr::VpResult::NotRecognised));
        CHECK(r.gets == 0 && r.setsCalls == 0 && r.saves == 0);
    }
    {   // a switch that is not a real bool: the layout is not ours, untouched
        FakeRenderer r; const unsigned char two = 2; std::memcpy(&r.sets.VPFmts.bYUY2, &two, 1); Session s;
        CHECK(s.Begin(&r, Id(0, 10, 9, 2605), VpSwitch::Other, W) == mpcvr::VpResult::NotProven && r.setsCalls == 0);
    }
    {   // the HDR tone map: only builds with the proven tail; never saved
        FakeRenderer r;
        CHECK(mpcvr::ApplyHdrToneMap<FakeSettings>(&r, Id(0, 10, 9, 2605), 1000).find("next start") != std::string::npos && r.setsCalls == 0);
        CHECK(!mpcvr::ApplyHdrToneMap<FakeSettings>(&r, Id(0, 11, 2, 2651), 1000).empty() && r.sets.iHdrLocalToneMappingType == 7 && r.setsCalls == 1);
        CHECK(mpcvr::ApplyHdrToneMap<FakeSettings>(&r, Id(0, 11, 2, 2651), 1000).empty() && r.setsCalls == 1 && r.saves == 0
              && mpcvr::HdrToneMapNow<FakeSettings>(&r, Id(0, 11, 2, 2651)) == (7 << 16 | 1 << 15 | 1000) && mpcvr::HdrToneMapNow<FakeSettings>(&r, Id(0, 10, 9, 2605)) == 0);   // the live read: proven tail only
    }
}
