// frame_keys.h: what the planner and the source repair remember per source frame, in one place each, so that a seek (forget) drops all of
// it and nothing else does. CPU only (held_test checks it). PlanBook: the planner's queued jobs, its finished plans and the marks of the
// queue (planner.h, under its lock). SpanKeys: which source frame each picture of the source repair stands for (source_repair.h).
// StartOver: the one place the held queue starts over and both forget.
#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace pushmpc::core {

// Job: { seq, epoch, plan } at least; Plan: what a planned frame gets. A plan made for an epoch a seek ended is not kept.
template <class Job, class Plan>
struct PlanBook {
    std::deque<Job> jobs;
    std::map<uint64_t, Plan> plans;
    uint64_t epoch = 0, firstQueued = 0, lastQueued = 0, lastPlanQueued = 0, lastPlanDone = 0;
    bool anyQueued = false, anyPlanQueued = false, anyPlanDone = false;

    // a frame to classify; with it, the plans of every frame up to seq - lookahead (also frames without a grid: a discontinuity)
    void queue(Job j, uint64_t lookahead) {
        const uint64_t seq = j.seq; j.epoch = epoch; jobs.push_back(std::move(j));
        if (!anyQueued) firstQueued = seq;
        lastQueued = seq; anyQueued = true;
        if (seq >= lookahead) {
            const uint64_t q = seq - lookahead;
            for (uint64_t f = anyPlanQueued ? lastPlanQueued + 1 : q; f <= q; ++f) planJob(f);
            if (!anyPlanQueued || q > lastPlanQueued) { lastPlanQueued = q; anyPlanQueued = true; }
        }
    }
    // the end of the stream at seq: the plans not asked for yet are asked for now; true = some were
    bool queueRest(uint64_t seq) {
        if (!(anyQueued && seq <= lastQueued && (!anyPlanQueued || lastPlanQueued < lastQueued))) return false;
        for (uint64_t q = anyPlanQueued ? lastPlanQueued + 1 : firstQueued; q <= lastQueued; ++q) planJob(q);
        lastPlanQueued = lastQueued; anyPlanQueued = true;
        return true;
    }
    void done(const Job& j, Plan r, size_t kept) {
        if (j.epoch == epoch) { plans[j.seq] = std::move(r); lastPlanDone = anyPlanDone ? std::max(lastPlanDone, j.seq) : j.seq; anyPlanDone = true; }
        while (plans.size() > kept) plans.erase(plans.begin());
    }
    bool take(uint64_t seq, Plan& out) {
        auto it = plans.find(seq);
        if (it == plans.end()) return false;
        out = std::move(it->second); plans.erase(it);
        return true;
    }
    void restart() { jobs.clear(); plans.clear(); anyPlanDone = false; lastPlanDone = 0; }   // a new graph's thread
    void forget() { ++epoch; restart(); anyQueued = anyPlanQueued = false; lastQueued = lastPlanQueued = firstQueued = 0; }   // a seek

private:
    void planJob(uint64_t f) { Job pj; pj.seq = f; pj.epoch = epoch; pj.plan = true; jobs.push_back(std::move(pj)); }
};

// the source repair's frame keys: the ingress slot and version of every tested frame, the frame and version each RGB copy holds (one key per
// RGB slot; a version is the frame's wait value: a repair of the frame gives it a new one, so its old copy misses), the pair
// each span stream holds, the pair the cut guard tested last (PushCoreSpanGuard.h), the span decisions and the future ends repaired ahead
// (the cascade). StartOver forgets them: the stage has no seek call of its own.
struct SpanKeys {
    static constexpr uint64_t kNone = UINT64_MAX;
    struct Version { uint64_t seq = kNone, value = kNone; bool operator==(const Version&) const = default; };
    struct Ingress { uint32_t slot = 0; uint64_t value = kNone; };
    std::map<uint64_t, Ingress> slotOf;
    std::vector<Version> rgb; uint32_t rgbNext = 0;
    uint64_t pairA = kNone, pairB = kNone, lowPairA = kNone, lowPairB = kNone;
    std::pair<uint64_t, uint64_t> guardPair{ kNone, kNone };
    std::map<std::tuple<uint64_t, uint64_t, uint64_t>, uint8_t> spanDecision;   // (d0, d1, pair start) -> SpanRoute for the whole span
    std::set<uint64_t> repairedAhead;

    void ingested(uint64_t seq, uint32_t slot, uint64_t value, size_t slots) { while (slotOf.size() > slots) slotOf.erase(slotOf.begin()); slotOf[seq] = { slot, value }; }
    Version version(uint64_t seq) const { auto it = slotOf.find(seq); return it == slotOf.end() ? Version{} : Version{ seq, it->second.value }; }
    // the frame was laid in again (a repair): value is its new wait value, which the caller hands on
    uint64_t laidIn(uint64_t seq, uint64_t value) { if (auto it = slotOf.find(seq); it != slotOf.end()) it->second.value = value; return value; }
    int rgbFind(uint64_t seq) const { const Version v = version(seq); auto it = std::find(rgb.begin(), rgb.end(), v); return v.seq == kNone || it == rgb.end() ? -1 : int(it - rgb.begin()); }
    uint32_t rgbTurn() { return uint32_t(rgbNext++ % rgb.size()); }   // the RGB slot a new copy goes to (the oldest)
    void forget() {
        slotOf.clear(); spanDecision.clear(); repairedAhead.clear(); pairA = pairB = lowPairA = lowPairB = kNone;
        guardPair = { kNone, kNone };
    }
};

// the held queue starts over (a seek; the route arming with nothing queued): its frames and the re-timer go, and with them what the planner
// (its PlanBook) and the source repair (SpanKeys) remember of them. The core's only way to forget either
template <class Queue, class Planner>
void StartOver(Queue& q, Planner& planner, SpanKeys& keys) {
    q.pendingIn.clear(); q.waiting.clear(); q.readyGraph.clear(); q.retimer.Reset();
    planner.forget();
    keys.forget();
}

}  // namespace pushmpc::core
