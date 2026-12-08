// Module "mpcvr": contract check of the MPC Video Renderer adapter (platform/renderer/mpcvr.h) and its decision
// (logic/vrr/policy.h RendererVpOff, VpSwitchFor) over a fake IVideoRenderer and a fake saved key: no renderer, no registry.
#include "logic_test.h"
#include "../../platform/renderer/mpcvr.h"

using namespace pm;
namespace {
struct FakeVpFmts { bool bNV12 = true, bP01x = true, bYUY2 = true, bOther = true; bool operator==(const FakeVpFmts&) const = default; };
struct FakeSettings { bool bUseD3D11 = true, bShowStats = false; int iResizeStats = 0, iTexFormat = 0; FakeVpFmts VPFmts;
                      bool bHdrLocalToneMapping = false; int iHdrLocalToneMappingType = 1, iHdrDoviToneMappingType = 6, iHdrDisplayMaxNits = 1000; bool operator==(const FakeSettings&) const = default; };
struct FakeRenderer {   // IVideoRenderer's three settings methods, with counters; SaveSettings writes the (one, shared) saved key
    FakeSettings sets; int gets = 0, setsCalls = 0, saves = 0;
    static inline FakeSettings saved;
    void GetSettings(FakeSettings& s) { ++gets; s = sets; }
    void SetSettings(const FakeSettings& s) { ++setsCalls; sets = s; }
    long SaveSettings() { ++saves; saved = sets; return 0; }
};
bool FakeSavedOn(vrr::VpSwitch sw) { return mpcvr::VpBit(FakeRenderer::saved.VPFmts, sw); }
using Session = mpcvr::VpSession<FakeSettings, FakeRenderer*, FakeSavedOn>;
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
        s.Begin(&r, Id(0, 11, 2, 2669), VpSwitch::Other, W);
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
    // builds outside the proven table (older, newer, a revision past the last read, another module): no call at all
    for (const mpcvr::Identity& id : { Id(0, 10, 8, 2600), Id(0, 11, 3, 2700), Id(0, 11, 2, 2670), Id(0, 11, 1, 2640), Id(0, 11, 2, 2621), mpcvr::Identity{} }) {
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
