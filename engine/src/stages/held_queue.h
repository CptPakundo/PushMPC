// held_queue.h: the held queue: the source frames that wait for their test result, for the next distinct frame or for the graph, the
// route's gate, and the two ways it starts over (a seek; the route arming with nothing queued), which forget what the planner and the source repair remember of
// them. CPU only (rows feed/* of tests/data/held.txt).
#pragma once
#include "engine/src/stages/frame_keys.h"
#include "pushmpc/pushcore_abi.h"
#include "logic/picture/HeldFrames.h"
#include "logic/picture/HeldQueue.h"   // the queue's rules: cap, gap, arming
#include <deque>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace pushmpc::core {

// a source frame that waits for its turn
struct Pending {
    uint32_t slot = 0; uint64_t seq = 0; int64_t pts = 0; uint32_t flags = 0; uint64_t copyValue = 0;
    bool compared = false, haveTiming = false;
    bool compared2 = false;            // also tested against the frame two before (held2: the live inserted-frame test)
    uint64_t test11 = 0;               // round 7: fence11 after this frame's compares (testRead's CPU wait; 0: none)
    pushmpc::held::TransientRead tread;   // the route not armed: the first compare's result, kept while the second is not in (HeldFrames.h)
    PushCoreSubmitTiming timing{};
};
// a pair given to the graph
struct ReadyGraph { uint64_t seq; uint32_t multiplier, gap, k; };   // CAD-4a: k = the running multiplier multiplier was asked at

struct HeldQueue {
    std::deque<Pending> pendingIn;         // ingested, the test result not read yet
    std::map<uint64_t, Pending> waiting;   // tested: waiting for the next distinct frame, or for the graph
    std::deque<ReadyGraph> readyGraph;     // to the graph, in order, when it has a slot
    pushmpc::held::Retimer retimer;
    static constexpr size_t kMaxQueued = pushmpc::held::kQueueCap;

    size_t queued(bool repairBusy) const { return pendingIn.size() + waiting.size() + (repairBusy ? 1u : 0u); }   // repairBusy: the frame whose repair is under way
    // the oldest frame queued by pts (of equals the first in queue order), the frame under repair counted; nullptr: none
    const Pending* oldest(const Pending* repairing) const {
        const Pending* h = nullptr; auto see = [&](const Pending& p) { if (!h || p.pts < h->pts) h = &p; };
        for (const auto& p : pendingIn) see(p);
        for (const auto& kv : waiting) see(kv.second);
        if (repairing) see(*repairing);
        return h;
    }
    // the head's test result is read: it waits for the next distinct frame and the re-timer places it (retime: it may drop it as held;
    // k: the multiplier the pairs are asked at). The frames the re-timer drops go; handed back with their pts (none: no longer waiting)
    std::vector<std::pair<uint64_t, std::optional<int64_t>>> tested(bool retime, uint32_t k) {
        const uint64_t seq = pendingIn.front().seq;
        const bool disc = pushmpc::held::RetimeGap((pendingIn.front().flags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, pendingIn.front().compared);
        waiting.emplace(seq, std::move(pendingIn.front())); pendingIn.pop_front();
        std::vector<pushmpc::held::Action> acts; retimer.Push(seq, retime, disc, acts);
        std::vector<std::pair<uint64_t, std::optional<int64_t>>> dropped;
        for (const auto& a : acts) {
            if (a.kind != pushmpc::held::Action::Drop) { readyGraph.push_back({ a.frame, a.multiplier, a.gap, k }); continue; }
            auto n = waiting.extract(a.frame); dropped.push_back({ a.frame, n ? std::optional<int64_t>(n.mapped().pts) : std::nullopt });
        }
        return dropped;
    }
    // final (the stream paused or ended, the queue drains): the frames the re-timer still holds go to the graph as they are
    void releaseHeld(uint32_t k) {
        if (!retimer.Waiting()) return;
        std::vector<pushmpc::held::Action> acts; retimer.Flush(acts);
        for (const auto& a : acts) readyGraph.push_back({ a.frame, a.multiplier, a.gap, k });
    }
    // the head pair goes to the graph: its frame (none: it went since; the next pair is asked)
    std::optional<Pending> take() {
        auto n = waiting.extract(readyGraph.front().seq); readyGraph.pop_front();
        return n ? std::optional<Pending>(std::move(n.mapped())) : std::nullopt;
    }
    // a seek: its frames and the re-timer go, and with them what the planner (its book, under the book's lock) and the source repair (SpanKeys)
    // remember of them. The core's only way to forget either
    template <class Book>
    void startOver(Book& book, SpanKeys& keys) {
        pendingIn.clear(); waiting.clear(); readyGraph.clear(); retimer.Reset();
        book.forget();
        keys.forget();
    }
    // Animation Auto: the route (this queue, the planner, the hold compose, the source repair) runs only while held drawings are found (HeldFrames.h RouteGate;
    // it lives as long as the instance: a seek or a reload keeps it, a full graph takes the quick graph's, round 8). The route arms only here, each true when
    // armed (RouteArmed: a and the gate): fed (one frame's strict result; true: the gate changed; arms in Auto), gateCarry / gateAdopt (a gate handed over;
    // none: not understood), gateRearm (the quick graph stays)
    pushmpc::held::RouteGate routeGate;
    struct Arming { bool haveSettings = false; uint32_t heldFrames = 0; bool quickGraph = false; bool autoArms() const { return pushmpc::held::GateMayArm(haveSettings, heldFrames); } };   // autoArms: the gate's change may arm
    template <class Book>
    bool fed(bool compared, bool held, const Arming& a, bool repairBusy, Book& book, SpanKeys& keys) {
        const bool changed = routeGate.Push(compared, held); if (changed && a.autoArms()) arm(a, repairBusy, book, keys);
        return changed; }
    template <class Book> bool gateCarry(const pushmpc::held::RouteGate& from, const Arming& a, bool repairBusy, Book& book, SpanKeys& keys) { routeGate.CarryFrom(from); return arm(a, repairBusy, book, keys); }
    template <class Book> std::optional<bool> gateAdopt(const uint8_t* p, size_t n, const Arming& a, bool repairBusy, Book& book, SpanKeys& keys) { if (!routeGate.Adopt(p, n)) return std::nullopt; return arm(a, repairBusy, book, keys); }
    template <class Book> bool gateRearm(const Arming& a, bool repairBusy, Book& book, SpanKeys& keys) { return arm(a, repairBusy, book, keys); }
private:
    // armed, the queue starts with the next source frame when nothing is queued (a disarm still draining: its frames take the route again)
    template <class Book>
    bool arm(const Arming& a, bool repairBusy, Book& book, SpanKeys& keys) {
        const bool on = pushmpc::held::RouteArmed(a.haveSettings, a.heldFrames, routeGate.Armed(), a.quickGraph); if (pushmpc::held::ArmStartsOver(on, queued(repairBusy))) startOver(book, keys);
        return on; }
};

}  // namespace pushmpc::core
