// The life of pushcore's graph in the DirectShow route: what other files ask about it. The class's own part is in filter.h, the bodies in graph_life.cpp.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include "pushmpc/pushcore_abi.h"
#include "filter/src/PushMpcNrWire.h"    // NrSameDials, LiveSame
#include "filter/src/PushMpcPacing.h"    // SamePlan
#include "logic/settings/core_wire.h"

extern std::atomic<uint32_t> g_reloadSerial;   // forced rebuild (debug)
std::wstring GraphKey(const PushCoreSettings& p);

template <class S> bool SameGraph(const S& a, const S& b)   // CAD-3b9: S = PlanSettings (+ the plan, pm::SamePlan)
{
    if (a.sr != b.sr || a.multiplier != b.multiplier || a.nr != b.nr || a.videoHdr != b.videoHdr) return false;
    if (a.videoHdr && a.videoHdrPeak != b.videoHdrPeak) return false;
    if (a.multiplier > 1 && (a.cutGuard != b.cutGuard || a.subtitleHold != b.subtitleHold || a.hudLock != b.hudLock || a.heldFrames != b.heldFrames || a.animationMode != b.animationMode || a.holdFlags != b.holdFlags || !pm::SamePlan(a, b))) return false;
    if (a.sr && (a.srQuality != b.srQuality || a.srTarget != b.srTarget || a.srFamily != b.srFamily || a.srMethod != b.srMethod)) return false;
    if (a.multiplier > 1 && (a.vfgQuality != b.vfgQuality || a.fgBackend != b.fgBackend || a.fgTier != b.fgTier || a.fgLite != b.fgLite)) return false;
    // NR on: every dial; the live-only class (pm::GraphPart's one list: Veyra's HDR curve, deband, grain) must still reach pushcore (setSettings)
    return pm::NrSameDials(a, b) && pm::LiveSame(a, b) && pm::wire::SameGraph(a, b);   // + the wire rows' graph targets
}
