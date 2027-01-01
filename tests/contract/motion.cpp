// Module "motion": the contract of logic/auto/motion.h (the motion-provider rule) + its golden rows.
#include "logic_test.h"
#include "../../logic/auto/motion.h"
#include "../../logic/auto/policy_set.h"

using namespace pm::motion;

LOGIC_MODULE(motion)
{
    const Cost prior = m2bPrior();
    const Caps nv{ true }, other{ false };
    auto run = [&](Facts f, Caps c) { return decide(needs(f), c, prior); };
    const uint32_t methods[] = { PUSHCORE_FG_VFG, PUSHCORE_FG_DLSSG, PUSHCORE_FG_PUSHFLOW, PUSHCORE_FG_XEFG, PUSHCORE_FG_NVOF,
                                 PUSHCORE_FG_FSR, PUSHCORE_FG_AMDFRC, PUSHCORE_FG_VPL, PUSHCORE_FG_HELIXFG, PUSHCORE_FG_NONE };
    // activeFg: FG off (multiplier < 2) is no FG for every saved method; on, the saved method
    for (uint32_t m : methods) { CHECK_EQ(activeFg(m, 1), PUSHCORE_FG_NONE); CHECK_EQ(activeFg(m, 0), PUSHCORE_FG_NONE); CHECK_EQ(activeFg(m, 2), m); }
    // golden rows: FG off + NR temporal -> the same provider for each saved FG method: equal quality (MP1 + MP1b) -> NR's own
    // vendor first (user 12-07 17:1x): NVIDIA; with the cost-first tie-break the measured cost: FidelityFX; FidelityFX
    // without NVIDIA's flow
    for (uint32_t m : methods) {
        Facts f; f.fg = activeFg(m, 1); f.nrTemporal = true;
        const Plan p = run(f, nv);
        CHECK(p.provider == Provider::Nvidia && served(p, Consumer::NrTemporal));
        CHECK(decide(needs(f), nv, prior, fromSetting(Source::FastestAtEqualQuality)).provider == Provider::FidelityFx);
        CHECK(decide(needs(f), nv, Cost{}).provider == Provider::Nvidia);
        CHECK(run(f, other).provider == Provider::FidelityFx && served(run(f, other), Consumer::NrTemporal));
    }
    // no consumer (FG off, NR temporal off): no NVIDIA session (the side finding: today NR without temporal still opened it)
    { Facts f; f.fg = activeFg(PUSHCORE_FG_VFG, 1); const Plan p = run(f, nv); CHECK(p.provider == Provider::FidelityFx && p.served == 0); }
    // a must-have NVIDIA consumer wins over cost; a conflict resolves by the table's priority (temporal SR first)
    { Facts f; f.fg = PUSHCORE_FG_NVOF; f.nrTemporal = true; CHECK(run(f, nv).provider == Provider::Nvidia); }
    { Facts f; f.fg = PUSHCORE_FG_NVOF; f.temporalSr = true; const Plan p = run(f, nv);
      CHECK(p.provider == Provider::FidelityFx && served(p, Consumer::TemporalSr) && !served(p, Consumer::FgNvidiaFlow)); }
    // quality tier before cost (XeFG prefers NVIDIA's flow); without the hardware the next tier
    { Facts f; f.fg = PUSHCORE_FG_XEFG; CHECK(run(f, nv).provider == Provider::Nvidia); CHECK(run(f, other).provider == Provider::FidelityFx); }
    // equal tiers: the consumer's own vendor (DLSS-G: NVIDIA) before cost; cost-first: the cheaper; none -> FidelityFX
    { Facts f; f.fg = PUSHCORE_FG_DLSSG; CHECK(run(f, nv).provider == Provider::Nvidia);
      CHECK(decide(needs(f), nv, prior, fromSetting(Source::FastestAtEqualQuality)).provider == Provider::FidelityFx);
      Cost flip = prior; flip.at[size_t(Provider::FidelityFx)].ms = 5.0; CHECK(decide(needs(f), nv, flip).provider == Provider::Nvidia);
      CHECK(decide(needs(f), nv, Cost{}).provider == Provider::Nvidia); }
    // FSR FG: NVIDIA's flow measured better (MOT-F2), so it wins the tier where the hardware has it
    { Facts f; f.fg = PUSHCORE_FG_FSR; CHECK(decide(needs(f), nv, Cost{}).provider == Provider::Nvidia); CHECK(run(f, other).provider == Provider::FidelityFx); }
    // the 'Motion source' setting: two tie-breaks, two pins (the provider natives are motion.source's in types.json)
    { const char* const native[] = { "SameVendor", "Fastest", "Nvidia", "FidelityFx" }; const pm::policy::Type* t = pm::policy::Current().types.find("motion.source"); CHECK(t && t->impls.size() == 4);
      for (size_t i = 0; t && i < t->impls.size() && i < 4; ++i) CHECK(t->impls[i].native == native[i]); }   // the data's order is Source's: the core reads the place as the enum
    { const Source s[] = { Source::SameVendor, Source::FastestAtEqualQuality, Source::Nvidia, Source::Amd };
      const TieBreak o[] = { TieBreak::OwnVendorFirst, TieBreak::CostFirst, TieBreak::OwnVendorFirst, TieBreak::OwnVendorFirst };
      const Provider p[] = { kNone, kNone, Provider::Nvidia, Provider::FidelityFx };
      for (int i = 0; i < 4; ++i) CHECK(fromSetting(s[i]).order == o[i] && fromSetting(s[i]).pin == p[i]); }
    // the pin (user's "pinned values win", orchestrator 12-07): no pin = the plan above for every method x caps; a pin never
    // changes who is served; it wins over tier + tie-break when it survives priority serving, else the normal plan + who refused
    for (uint32_t m : methods) for (Caps c : { nv, other }) {
        Facts f; f.fg = activeFg(m, 2); f.nrTemporal = true;
        const Plan p0 = run(f, c), pn = decide(needs(f), c, prior, fromSetting(Source::Nvidia)), pa = decide(needs(f), c, prior, fromSetting(Source::Amd));
        const Plan pd = decide(needs(f), c, prior, fromSetting(Source::SameVendor));
        CHECK(pd.provider == p0.provider && pd.served == p0.served && !pd.pinned && pd.pinRefused == 0);
        CHECK(pn.served == p0.served && pa.served == p0.served);
        CHECK(pn.pinned == (pn.provider == Provider::Nvidia) && pa.pinned == (pa.provider == Provider::FidelityFx));
        CHECK(pn.pinned || pn.provider == p0.provider); CHECK(pa.pinned || pa.provider == p0.provider);
    }
    struct PinRow { uint32_t fg; bool nrT, hw; Source s; Provider want; bool pinned; uint32_t refused; const char* why; };
    const PinRow pins[] = {
        { PUSHCORE_FG_XEFG, false, true,  Source::Amd,    Provider::FidelityFx, true,  0, "pin beats the quality tier" },
        { PUSHCORE_FG_NONE, true,  true,  Source::Amd,    Provider::FidelityFx, true,  0, "pin beats the own-vendor tie-break" },
        { PUSHCORE_FG_DLSSG, false, true, Source::Amd,    Provider::FidelityFx, true,  0, "pin beats own vendor (DLSS-G)" },
        { PUSHCORE_FG_NVOF, false, true,  Source::Amd,    Provider::Nvidia,     false, 1u << unsigned(Consumer::FgNvidiaFlow), "must-have NVIDIA consumer refuses AMD" },
        { PUSHCORE_FG_NONE, true,  false, Source::Nvidia, Provider::FidelityFx, false, 0, "no NVIDIA flow on this GPU" },
        { PUSHCORE_FG_FSR,  false, true,  Source::Nvidia, Provider::Nvidia,     true,  0, "FSR FG accepts the NVIDIA pin (MOT-F2 row)" },
    };
    for (const auto& r : pins) {
        Facts f; f.fg = r.fg; f.nrTemporal = r.nrT;
        const Plan p = decide(needs(f), Caps{ r.hw }, prior, fromSetting(r.s));
        CHECK(p.provider == r.want && p.pinned == r.pinned && p.pinRefused == r.refused);
    }
    { Facts f; CHECK(!decide(needs(f), nv, prior, fromSetting(Source::Nvidia)).pinned); }   // no consumer: no NVIDIA session for a pin
    // flowGroup (CM2 sitting 2): who is charged the optical flow's work; one row per line
    auto group = [&](uint32_t fg, bool sr, bool nrT, Caps c) { Facts f; f.fg = fg; f.temporalSr = sr; f.nrTemporal = nrT; return flowGroup(run(f, c), fg); };
    CHECK(group(PUSHCORE_FG_DLSSG, false, false, nv) == FlowGroup::Fg);       // DLSS-G on NVIDIA
    CHECK(group(PUSHCORE_FG_NONE, true, false, nv) == FlowGroup::Sr);         // FSR / XeSS SR alone
    CHECK(group(PUSHCORE_FG_VFG, false, true, nv) == FlowGroup::Nr);          // VFG (finds motion itself) + temporal NR
    CHECK(group(PUSHCORE_FG_VFG, false, false, nv) == FlowGroup::None);       // VFG alone
    CHECK(group(PUSHCORE_FG_DLSSG, true, false, nv) == FlowGroup::Fg);        // DLSS-G + temporal SR share one flow: counted once, in FG
    CHECK(group(PUSHCORE_FG_NVOF, false, false, other) == FlowGroup::None);   // NVOF without NVIDIA's flow: its consumer is not served
}
