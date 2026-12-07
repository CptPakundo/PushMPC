// Module "mpcvr": contract check of the MPC Video Renderer adapter (platform/renderer/mpcvr.h) and its decision
// (logic/vrr/policy.h RendererVpOff, VpSwitchFor) over a fake IVideoRenderer: no renderer, no registry.
#include "logic_test.h"
#include "../../platform/renderer/mpcvr.h"

using namespace pm;
namespace {
struct FakeVpFmts { bool bNV12 = true, bP01x = true, bYUY2 = true, bOther = true; bool operator==(const FakeVpFmts&) const = default; };
struct FakeSettings { bool bUseD3D11 = true, bShowStats = false; int iResizeStats = 0, iTexFormat = 0; FakeVpFmts VPFmts;
                      bool bHdrLocalToneMapping = false; int iHdrLocalToneMappingType = 1, iHdrDisplayMaxNits = 1000; bool operator==(const FakeSettings&) const = default; };
struct FakeRenderer {   // IVideoRenderer's three settings methods, with counters
    FakeSettings sets; int gets = 0, setsCalls = 0, saves = 0;
    void GetSettings(FakeSettings& s) { ++gets; s = sets; }
    void SetSettings(const FakeSettings& s) { ++setsCalls; sets = s; }
    long SaveSettings() { ++saves; return 0; }
};
using Session = mpcvr::VpSession<FakeSettings, FakeRenderer*>;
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
    // when: not with the user's fixed refresh, not on a display known unable; Unknown acts
    CHECK(vrr::RendererVpOff(false, vrr::Tri::Yes) && vrr::RendererVpOff(false, vrr::Tri::Unknown));
    CHECK(!vrr::RendererVpOff(false, vrr::Tri::No) && !vrr::RendererVpOff(true, vrr::Tri::Yes));

    // switch off exactly the format's bit, restore the exact old value, never save
    for (const VpSwitch sw : { VpSwitch::Nv12, VpSwitch::P01x, VpSwitch::Yuy2, VpSwitch::Other }) {
        FakeRenderer r; const FakeSettings before = r.sets; Session s;
        CHECK(s.Begin(&r, Id(0, 10, 9, 2605), sw) == mpcvr::VpResult::SwitchedOff);
        CHECK(!mpcvr::VpBit(r.sets.VPFmts, sw));
        int on = r.sets.VPFmts.bNV12 + r.sets.VPFmts.bP01x + r.sets.VPFmts.bYUY2 + r.sets.VPFmts.bOther;
        CHECK_EQ(on, 3);
        CHECK(s.Begin(&r, Id(0, 10, 9, 2605), sw) == mpcvr::VpResult::SwitchedOff && r.setsCalls == 1);   // a second connect: nothing re-recorded
        s.End();
        CHECK(r.sets == before);
        CHECK_EQ(r.saves, 0);
    }
    {   // already off (the user's own): untouched, nothing to restore
        FakeRenderer r; r.sets.VPFmts.bOther = false; Session s;
        CHECK(s.Begin(&r, Id(0, 11, 2, 2651), VpSwitch::Other) == mpcvr::VpResult::AlreadyOff);
        s.End();
        CHECK(!r.sets.VPFmts.bOther && r.setsCalls == 0);
    }
    {   // the user switched it back on meanwhile: kept, no write at End
        FakeRenderer r; Session s;
        s.Begin(&r, Id(0, 11, 2, 2669), VpSwitch::Other);
        r.sets.VPFmts.bOther = true;
        s.End();
        CHECK(r.sets.VPFmts.bOther && r.setsCalls == 1 && !s.Active());
    }
    // builds outside the proven table (older, newer, a revision past the last read, another module): no call at all
    for (const mpcvr::Identity& id : { Id(0, 10, 8, 2600), Id(0, 11, 3, 2700), Id(0, 11, 2, 2670), Id(0, 11, 1, 2640), mpcvr::Identity{} }) {
        FakeRenderer r; Session s;
        CHECK(s.Begin(&r, id, VpSwitch::Other) == mpcvr::VpResult::NotProven);
        CHECK(r.gets == 0 && r.setsCalls == 0 && r.saves == 0);
    }
    {   // a switch that is not a real bool: the layout is not ours, untouched
        FakeRenderer r; const unsigned char two = 2; std::memcpy(&r.sets.VPFmts.bYUY2, &two, 1); Session s;
        CHECK(s.Begin(&r, Id(0, 10, 9, 2605), VpSwitch::Other) == mpcvr::VpResult::NotProven && r.setsCalls == 0);
    }
    {   // the HDR tone map: only builds with the proven tail; never saved
        FakeRenderer r;
        CHECK(mpcvr::ApplyHdrToneMap<FakeSettings>(&r, Id(0, 10, 9, 2605), 1000).find("next start") != std::string::npos && r.setsCalls == 0);
        CHECK(!mpcvr::ApplyHdrToneMap<FakeSettings>(&r, Id(0, 11, 2, 2651), 1000).empty() && r.sets.iHdrLocalToneMappingType == 7 && r.setsCalls == 1);
        CHECK(mpcvr::ApplyHdrToneMap<FakeSettings>(&r, Id(0, 11, 2, 2651), 1000).empty() && r.setsCalls == 1 && r.saves == 0);
    }
}
