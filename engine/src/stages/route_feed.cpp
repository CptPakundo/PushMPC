#include "engine/src/stages/route_feed.h"
#include "engine/src/core_state.h"
#include "engine/src/stages/held_pump.h"
#include "engine/src/stages/source_repair.h"
#include "veyra/Log.h"
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>

namespace pushmpc::core {
namespace {
// P675g TEST ONLY: PUSHMPC_TEST_SEQ_LOG=1: one log line per feed call (the per-seq detection record, gate G3). Read once per process; unset: nothing.
bool seqLogTest() { static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_SEQ_LOG"); return e && std::strcmp(e, "1") == 0; }(); return on; }
HeldQueue::Arming arming(const RouteFeed::Reads& r) {   // RouteArmed's inputs beside the gate
    return { r.config->haveSettings, r.config->haveSettings ? uint32_t(r.config->settings.heldFrames) : 0u, r.route->quickGraph }; }
}  // namespace

void RouteFeed::gateMirror() { on_.route->gateArmedNow.store(on_.queue->gate().Armed(), std::memory_order_relaxed); }

void RouteFeed::logArmed(uint64_t seq, int64_t pts, const char* how) {
    const auto& routeGate = on_.queue->gate(); const SourceRepairStage& repair = *on_.repair;
    const int look = repair.runs() && repair.cascadeOn() ? pushmpc::held::kCascadeLookahead : pushmpc::held::kLookahead;
    veyra::log::info("pushcore", std::format("held-frame route armed at source frame {} (pts {:.3f} s): held drawings in {:.1f} % of the last {} frames; re-timing queue{}{} on, "
        "the source runs up to {} frames further ahead from here (latency only, timestamps unchanged)", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size(),
        repair.runs() ? ", source repair" : "", on_.hold->sides().on ? ", hold compose" : "", look + 1) + how
        + (routeGate.Locked() ? std::string(" (round 16: a locked cadence, the held / distinct pattern repeats exactly)") : std::string()));
}
std::string RouteFeed::quickWaitNote() const {
    return on_.route->quickGraph ? std::string("; on this quick-start graph the gate only measures: the route arms on the full graph (from its first frame when the evidence is in by the handover)") : std::string();
}
void RouteFeed::carryFrom(const pushmpc::held::RouteGate& quick) {
    HeldPump& q = *on_.queue; const auto& routeGate = q.gate();
    if (q.gateCarry(quick, arming(on_), on_.repair->busy(), on_.planner->seekBook(), on_.repair->seekKeys())) on_.route->routeProofLogged = false;   // the route arms through the queue (HeldQueue)
    gateMirror();
    carryPending = true;
    carriedArmed = routeGate.Armed();
    veyra::log::info("pushcore", std::format("held-frame route: the quick graph's gate handed to this graph: held drawings in {:.1f} % of the last {} frames, {}",
        100.0 * routeGate.Ratio(), routeGate.Size(), carriedArmed ? "the evidence says armed: re-timing from this graph's first frame" : "not armed (the gate goes on measuring from there)"));
}
bool RouteFeed::adopt(const uint8_t* p, size_t n) {
    HeldPump& q = *on_.queue; const auto& routeGate = q.gate();
    const std::optional<bool> armed = q.gateAdopt(p, n, arming(on_), on_.repair->busy(), on_.planner->seekBook(), on_.repair->seekKeys());
    if (!armed) { veyra::log::info("pushcore", "held-frame route: the gate state handed in was not understood (version, window or size): this graph measures afresh"); return false; }
    adoptPending = true;
    gateMirror();
    carriedArmed = routeGate.Armed();
    if (*armed) on_.route->routeProofLogged = false;
    veyra::log::info("pushcore", std::format("held-frame route: the gate of the graph before (closed, the same file) handed in: held drawings in {:.1f} % of the last {} frames, {}",
        100.0 * routeGate.Ratio(), routeGate.Size(), carriedArmed ? (on_.route->quickGraph ? "evidence open (this quick graph still does not arm)" : "the evidence says armed") : "not armed"));
    return true;
}
void RouteFeed::newFile() {
    HeldRoute& r = *on_.route; const auto& routeGate = on_.queue->gate();
    const bool was = routeGate.Armed();
    on_.queue->gateReset(); r.evidence.Reset(); r.partialEvidence.Reset(); r.heldRatio.Reset(); r.repeatCad.Reset(); gateMirror();
    carryPending = armLogPending = adoptPending = false; carriedArmed = false;
    veyra::log::info("pushcore", std::format("held-frame route: a new file: the gate starts from zero (it was {}; a seek keeps it)", was ? "armed" : "not armed"));
}
void RouteFeed::quickStays() {
    HeldRoute& r = *on_.route; const auto& routeGate = on_.queue->gate();
    if (!r.quickGraph) return;
    r.quickGraph = false;
    const bool armed = on_.queue->gateRearm(arming(on_), on_.repair->busy(), on_.planner->seekBook(), on_.repair->seekKeys());
    armLogPending = armed && on_.config->settings.heldFrames < 2;
    if (armed) r.routeProofLogged = false;
    veyra::log::info("pushcore", std::format("held-frame route: no full graph follows: this quick graph is the graph from here, its route arms by its own evidence ({}; held drawings in {:.1f} % of the last {} frames; the source repair stays off until a rebuild)",
        armed ? "armed from the next frame" : "not armed", 100.0 * routeGate.Ratio(), routeGate.Size()));
}
void RouteFeed::feed(int site, bool compared, bool isHeld, uint64_t seq, int64_t pts) {
    const OpenConfig& c = *on_.config; HeldRoute& r = *on_.route; const auto& routeGate = on_.queue->gate();
    if (c.flashOnly()) return;   // P40: Animation Off measures no held drawings (the gate stays empty, nothing to hand over)
    const HeldQueue::Arming a = arming(on_); const bool changed = on_.queue->fed(compared, isHeld, a, on_.repair->busy(), on_.planner->seekBook(), on_.repair->seekKeys());
    if (seqLogTest())   // P675g TEST ONLY (PUSHMPC_TEST_SEQ_LOG=1): the per-seq detection record (G3); site 1 pump/direct, 2 queue
        veyra::log::info("pushcore", std::format("TEST ONLY seq: seq {} pts {} compared {} held {} gate-armed {} site {}", seq, pts, compared ? 1 : 0, isHeld ? 1 : 0, routeGate.Armed() ? 1 : 0, site));
    if (compared && isHeld && routeGate.Locked()) { r.cadenceLockedSeq.insert(seq); while (r.cadenceLockedSeq.size() > 64) r.cadenceLockedSeq.erase(r.cadenceLockedSeq.begin()); }
    gateMirror();
    if (carryPending) {
        // the full graph's first frame (the handover frame): where it starts, and the arm the handover made
        carryPending = false;
        veyra::log::info("pushcore", std::format("held-frame route: the full graph starts with the quick graph's evidence at source frame {} (pts {:.3f} s): {}",
            seq, double(pts) / 1e7, carriedArmed ? "armed" : "not armed"));
        if (carriedArmed && c.haveSettings && c.settings.heldFrames < 2) logArmed(seq, pts, " (from the handover: the quick graph's evidence)");
    }
    if (armLogPending) { armLogPending = false; logArmed(seq, pts, " (the quick graph stays: no full graph)"); }
    if (adoptPending) {
        // round 8b: the first frame after the gate came in from the graph before (the same file)
        adoptPending = false;
        veyra::log::info("pushcore", std::format("held-frame route: this graph goes on with the evidence of the graph before it at source frame {} (pts {:.3f} s): {}",
            seq, double(pts) / 1e7, carriedArmed ? "armed" : "not armed"));
        if (carriedArmed && !r.quickGraph && c.haveSettings && c.settings.heldFrames < 2) logArmed(seq, pts, " (the gate of the graph before it)");
    }
    if (!changed || !a.autoArms()) return;   // the arm's own read (HeldQueue::Arming)
    if (a.quickGraph) {
        // the quick graph never arms (HeldFrames.h RouteArmed): what its gate found, for the log and the handover
        veyra::log::info("pushcore", std::format("held-frame route (quick graph): held drawings {} at source frame {} (pts {:.3f} s): {:.1f} % of the last {} frames; {}",
            routeGate.Armed() ? "found" : "gone", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size(),
            routeGate.Armed() ? "not armed on the quick graph (the full graph arms from the handover)" : "the full graph starts not armed"));
        return;
    }
    if (routeGate.Armed()) {   // fed started the queue over (HeldQueue::arm)
        r.routeProofLogged = false;
        logArmed(seq, pts, "");
    } else {
        PumpLedger& l = *on_.ledger;
        ++l.disarmsBy[l.pumpSite < PumpLedger::kSiteCount ? l.pumpSite : PumpLedger::kSiteOther];
        veyra::log::info("pushcore", std::format("held-frame route disarmed at source frame {} (pts {:.3f} s): held drawings in {:.1f} % of the last {} frames; the queued frames go to the graph as they are, "
            "then every frame as with Animation Off", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size()));
    }
}
// P40: the still gate's part of the summaries
std::string RouteFeed::stillNote() const {
    const TransientState& t = *on_.marks;
    return std::format("; still gate: {} marked frame(s), {} released (the shot before was not near-still){}", t.tMarked, t.tReleased,
                       t.tArmedReleased ? std::format(", {} armed-route pair(s) released (content not drawn)", t.tArmedReleased) : std::string());
}
void RouteFeed::logClose(bool armedNow) {
    const OpenConfig& c = *on_.config; const auto& settings = c.settings; const auto& routeGate = on_.queue->gate(); const TransientState& t = *on_.marks;
    const uint64_t deadlineFlushes = on_.clock->deadlineFlushes;
    if (!c.haveSettings || settings.heldFrames == 0 || !on_.route->heldEligible) return;
    if (c.flashOnly()) {
        veyra::log::info("pushcore", std::format("flash / impact test (Animation Off: no held-frame route): {} pairs through it, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
            t.tPairs, t.tHeldPairs, t.tFlashPairs, t.tInsertPairs, deadlineFlushes) + stillNote());
        return;
    }
    if (on_.route->quickGraph) {
        // round 8: the quick graph's own summary (never armed here; what its gate found), apart from the graphs' lines
        veyra::log::info("pushcore", std::format("held-frame route ({}, quick graph): never armed here; held drawings found {} time(s), gone {} time(s), found for {} of {} tested frames; held drawings now {:.1f} % of the last {} frames, at most {:.1f} %",
            settings.heldFrames >= 2 ? "Animation On" : "Animation Auto", routeGate.Arms(), routeGate.Disarms(), routeGate.ArmedFrames(), routeGate.Frames(),
            100.0 * routeGate.Ratio(), routeGate.Size(), 100.0 * routeGate.MaxRatio())
            + (on_.hold->transientsWanted() ? std::format("; {} pairs through the flash test, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                                                t.tPairs, t.tHeldPairs, t.tFlashPairs, t.tInsertPairs, deadlineFlushes) + stillNote()
                                  : std::format("; presentation deadline reached {} time(s)", deadlineFlushes)));
        return;
    }
    veyra::log::info("pushcore", std::format("held-frame route ({}): {}; armed {} time(s), disarmed {} time(s), armed for {} of {} tested frames; held drawings now {:.1f} % of the last {} frames, at most {:.1f} %",
        settings.heldFrames >= 2 ? "Animation On: always armed" : "Animation Auto", armedNow ? "armed" : "not armed",
        routeGate.Arms(), routeGate.Disarms(), routeGate.ArmedFrames(), routeGate.Frames(), 100.0 * routeGate.Ratio(), routeGate.Size(), 100.0 * routeGate.MaxRatio())
        + (on_.hold->transientsWanted() ? std::format("; while not armed: {} pairs through the flash test, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                                            t.tPairs, t.tHeldPairs, t.tFlashPairs, t.tInsertPairs, deadlineFlushes) + stillNote()
                              : std::format("; presentation deadline reached {} time(s)", deadlineFlushes)));
}

}  // namespace pushmpc::core
