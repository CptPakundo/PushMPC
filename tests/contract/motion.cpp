// Module "motion": the contract of logic/auto/motion.h (the motion-provider rule) + its golden rows.
#include "logic_test.h"
#include "../../logic/auto/motion.h"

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
        Facts f; f.fg = activeFg(m, 1); f.nrTemporal = true; f.nrW = 3840; f.nrH = 2160;
        const Plan p = run(f, nv);
        CHECK(p.provider == Provider::Nvidia && served(p, Consumer::NrTemporal) && p.w == 3840 && p.h == 2160);
        CHECK(decide(needs(f), nv, prior, TieBreak::CostFirst).provider == Provider::FidelityFx);
        CHECK(decide(needs(f), nv, Cost{}).provider == Provider::Nvidia);
        CHECK(run(f, other).provider == Provider::FidelityFx && served(run(f, other), Consumer::NrTemporal));
    }
    // the same with the cut guard's flow wanted: at FG off the guard reads no flow (EnhanceGraph guardFlow_ needs the graph's
    // FG; ruling 12-07), so it is not served; still one provider for every saved method - NR's own vendor, NVIDIA
    for (uint32_t m : methods) {
        Facts f; f.fg = activeFg(m, 1); f.nr = f.nrTemporal = true; f.guardFlow = true;
        const Plan p = run(f, nv);
        CHECK(p.provider == Provider::Nvidia && served(p, Consumer::NrTemporal) && !served(p, Consumer::CutGuard));
    }
    // the per-method guard column (needs): guard flow wanted, FG on -> a guard consumer where the guard reads flow beside that
    // method (VFG: its own guard; XeFG: only as NR's guard; VPL: graph at 1x); not wanted -> none. (Served or not is then the
    // rule's priority: FSR FG takes FidelityFX first, which the guard does not accept.)
    auto guardNeed = [](const Facts& f) { bool g = false; for (const auto& n : needs(f)) g = g || n.c == Consumer::CutGuard; return g; };
    for (uint32_t m : methods) {
        Facts f; f.fg = activeFg(m, 2); f.guardFlow = true;
        const bool reads = m != PUSHCORE_FG_XEFG && m != PUSHCORE_FG_VPL && m != PUSHCORE_FG_NONE;
        CHECK_EQ(guardNeed(f), reads);
        f.nr = true; CHECK_EQ(guardNeed(f), reads || m == PUSHCORE_FG_XEFG);
        f.guardFlow = false; CHECK(!guardNeed(f));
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
      CHECK(decide(needs(f), nv, prior, TieBreak::CostFirst).provider == Provider::FidelityFx);
      Cost flip = prior; flip.at[size_t(Provider::FidelityFx)].ms = 5.0; CHECK(decide(needs(f), nv, flip).provider == Provider::Nvidia);
      CHECK(decide(needs(f), nv, Cost{}).provider == Provider::Nvidia); }
    { Facts f; f.fg = PUSHCORE_FG_FSR; CHECK(decide(needs(f), nv, Cost{}).provider == Provider::FidelityFx); }
    // the cut guard takes NVIDIA's flow at its own small extent when it is the only consumer; with temporal NR the guard keeps it
    { Facts f; f.fg = PUSHCORE_FG_VFG; f.guardFlow = true; f.guardW = 960; f.guardH = 540; const Plan p = run(f, nv);
      CHECK(p.provider == Provider::Nvidia && served(p, Consumer::CutGuard) && p.w == 960);
      f.nrTemporal = true; f.nrW = 3840; f.nrH = 2160; const Plan q = run(f, nv);
      CHECK(q.provider == Provider::Nvidia && served(q, Consumer::CutGuard) && q.w == 3840);
      CHECK(!served(run(f, other), Consumer::CutGuard)); }
    // the 'Motion source' setting: two tie-breaks, two pins (the provider natives are motion.source's in types.json)
    { const Source s[] = { Source::SameVendor, Source::FastestAtEqualQuality, Source::Nvidia, Source::Amd };
      const TieBreak o[] = { TieBreak::OwnVendorFirst, TieBreak::CostFirst, TieBreak::OwnVendorFirst, TieBreak::OwnVendorFirst };
      const Provider p[] = { kNone, kNone, Provider::Nvidia, Provider::FidelityFx };
      for (int i = 0; i < 4; ++i) CHECK(fromSetting(s[i]).order == o[i] && fromSetting(s[i]).pin == p[i]); }
}
