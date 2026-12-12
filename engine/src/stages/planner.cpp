// planner.cpp: the planner thread (planner.h): its queue, the classes of each frame's parts, the plans
#include "engine/src/stages/planner.h"
#include "veyra/Log.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <string>

namespace pushmpc::core {

constexpr size_t kFramesKept = 16, kPairsKept = 8, kPlansKept = 32;   // how far back each record goes
constexpr uint64_t kMarksBehind = 2;             // the marks of a frame need the two frames after it
constexpr double kMatchKeep = 0.98;              // the running mean of the block match
constexpr double kChangedShareMin = 0.002;       // below it a frame says nothing about its cadence
constexpr size_t kCadenceStep = 7;               // every seventh changed cell is enough for the median
constexpr uint32_t kClassFinal = 16u;            // beside the class: it no longer moves
constexpr uint64_t kDeadlineLinesFirst = 6;      // log lines before the rate limit
constexpr double kDeadlineLineMs = 250.0;
constexpr double k100nsPerMs = 10000.0;

void FramePlanner::queueClassify(uint64_t seq, pushmpc::held::CellGrid grid, bool wholly, int64_t pts, bool repeat, bool drawn) {
    if (!planner.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(planMx);
        PlanJob j; j.seq = seq; j.epoch = planEpoch; j.wholly = wholly; j.repeat = repeat; j.drawn = drawn; j.pts = pts; j.grid = std::move(grid);
        planJobs.push_back(std::move(j));
        if (!anyQueued) firstQueued = seq;
        lastQueued = seq; anyQueued = true;
        if (seq >= uint64_t(pushmpc::held::kLookahead)) {
            const uint64_t q = seq - uint64_t(pushmpc::held::kLookahead);
            // every frame up to q gets its plan, also frames that had no grid of their own (a discontinuity)
            for (uint64_t f = anyPlanQueued ? lastPlanQueued + 1 : q; f <= q; ++f) { PlanJob pj; pj.seq = f; pj.epoch = planEpoch; pj.plan = true; planJobs.push_back(std::move(pj)); }
            if (!anyPlanQueued || q > lastPlanQueued) { lastPlanQueued = q; anyPlanQueued = true; }
        }
    }
    planCv.notify_all();
}
bool FramePlanner::planReady(uint64_t seq, const Ask& ask) {
    std::lock_guard<std::mutex> lk(planMx);
    if (ask.final && anyQueued && seq <= lastQueued && (!anyPlanQueued || lastPlanQueued < lastQueued)) {
        for (uint64_t q = anyPlanQueued ? lastPlanQueued + 1 : firstQueued; q <= lastQueued; ++q) { PlanJob pj; pj.seq = q; pj.epoch = planEpoch; pj.plan = true; planJobs.push_back(std::move(pj)); }
        lastPlanQueued = lastQueued; anyPlanQueued = true;
        planCv.notify_all();
    }
    pushmpc::held::PlanView v;
    v.havePlan = plans.count(seq) != 0;
    v.repairedAhead = ask.repairedAhead;
    v.anyQueued = anyQueued; v.lastQueued = lastQueued;
    v.anyDone = anyPlanDone; v.lastDone = lastPlanDone;
    const bool ok = pushmpc::held::PlanReady(seq, ask.final, ask.cascade, v, ask.deadline);
    if (ok && ask.deadline && !v.havePlan && !v.repairedAhead && v.anyQueued && seq <= v.lastQueued && !(v.anyDone && v.lastDone >= seq)) {
        ++planDeadlineGone;   // P361 (per graph)
        if (planDeadlineGone <= kDeadlineLinesFirst || std::chrono::duration<double, std::milli>(Clock::now() - planDeadlineLast).count() >= kDeadlineLineMs) {
            planDeadlineLast = Clock::now();
            veyra::log::info("pushcore", std::format("queue: source frame {} went at the presentation deadline without its plan (planned up to {}){}: no repair or hold compose for it ({} such frame(s) this graph)",
                seq, v.anyDone ? std::to_string(v.lastDone) : std::string("none"), ask.draining ? " (drain)" : "", planDeadlineGone));
        }
    }
    return ok;
}
bool FramePlanner::takePlan(uint64_t seq, PlanResult& out) {
    std::lock_guard<std::mutex> lk(planMx);
    auto it = plans.find(seq);
    if (it == plans.end()) return false;
    out = std::move(it->second); plans.erase(it);
    return true;
}
void FramePlanner::start(const HoldSides& holds, bool repairs, TestOff off) {
    repairs_ = repairs;
    if (planner.joinable()) return;   // the holds started it, the source repair joins
    holds_ = holds; off_ = off;
    if (holds.on) { showClass.Reset(); animClassNow = 0; holdScrollPairs = 0; }
    { std::lock_guard<std::mutex> lk(planMx); planStop = false; planJobs.clear(); plans.clear(); anyPlanDone = false; lastPlanDone = 0; }
    planner = std::thread([this] { plannerLoop(); });
}
void FramePlanner::stop() {
    if (!planner.joinable()) return;
    { std::lock_guard<std::mutex> lk(planMx); planStop = true; }
    planCv.notify_all();
    planner.join();
}
void FramePlanner::forget() {
    std::lock_guard<std::mutex> lk(planMx);
    ++planEpoch; planJobs.clear(); plans.clear(); anyQueued = anyPlanQueued = anyPlanDone = false; lastQueued = lastPlanQueued = lastPlanDone = firstQueued = 0;
}
FramePlanner::Backlog FramePlanner::backlog() {
    std::lock_guard<std::mutex> lk(planMx);
    return { planJobs.size(), lastQueued, lastPlanDone, anyQueued, anyPlanDone };
}
void FramePlanner::plannerLoop() {
    using namespace pushmpc::held;
    uint64_t epoch = UINT64_MAX;
    noiseFloor.Reset();   // the thread runs per graph: a new clip or a rebuilt graph learns its noise again
    for (;;) {
        PlanJob j;
        {
            std::unique_lock<std::mutex> lk(planMx);
            planCv.wait(lk, [&] { return planStop || !planJobs.empty(); });
            if (planStop) return;
            plBacklogMax = std::max(plBacklogMax, planJobs.size());
            j = std::move(planJobs.front()); planJobs.pop_front();
        }
        const auto jobT = Clock::now();
        if (j.epoch != epoch) { epoch = j.epoch; gridOf.clear(); regionOf.clear(); whollyHeld.clear(); repeatSeq.clear(); cadenceHist.Reset(); meanOf.clear(); objOf.clear(); marksOf.clear(); holdOf.clear(); camFixOf.clear(); filmSwitchOf.clear(); ptsOf.clear(); filmTime.Reset(); slidX.clear(); slidY.clear(); }
        if (!j.plan) {
            ptsOf[j.seq] = j.pts; while (ptsOf.size() > kPairsKept) ptsOf.erase(ptsOf.begin()); classifyRegion(j.seq, std::move(j.grid), j.wholly, j.repeat, j.drawn);
            const double ms = msSince(jobT); ++plClassN; plClassMs += ms; plClassMax = std::max(plClassMax, ms);
            continue;
        }
        PlanResult r;
        try {
            auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = regionOf.find(q); return it == regionOf.end() ? nullptr : &it->second; };
            auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = gridOf.find(q); return it == gridOf.end() ? nullptr : &it->second; };
            // P44: also for Camera only's hold compose (no span stream): the drawn evidence needs the exact partial holds (CPU only)
            if (repairs_ || holds_.on) r.groups = PlanRepairs(j.seq, frameAt, gridAt, kLookahead, PhaseShape::Linear, noiseFloor.Threshold(), &cadenceHist, &planStats);
            if (off_.vetoes) r.groups = WholeOnOwnPair(j.seq, whollyHeld, gridAt(j.seq));   // TEST ONLY
            if (off_.layIn) r.groups.clear();   // TEST ONLY (round 17): planned, nothing laid in
            if (auto h = holdOf.find(j.seq); h != holdOf.end()) { r.hold[0] = std::move(h->second[0]); r.hold[1] = std::move(h->second[1]); holdOf.erase(h); }
            const auto wh = whollyHeld.find(j.seq);
            r.wholly = wh != whollyHeld.end() && wh->second;
            r.repeat = repeatSeq.count(j.seq) != 0;
            if (const auto g = gridOf.find(j.seq); g != gridOf.end() && g->second.cell) r.cellPx = float(g->second.cell);
        } catch (...) { r.groups.clear(); }
        planThr = noiseFloor.Threshold(); planNoise = noiseFloor.Value();
        if (planStats.trace) {   // PUSHMPC_REPAIR_TRACE=1 (test only): every judged part of the plan (round 16)
            for (const auto& q : planStats.parts)
                veyra::log::info("pushcore", std::format("repair trace: source frame {} part {} -> {}: {} cells, {} interior, {} redrawn at d1: {}", q[0], q[1], q[2], q[3], q[4], q[5], q[6] ? "held as drawn" : "laid in"));
            planStats.parts.clear();
        }
        { const double ms = msSince(jobT); ++plPlanN; plPlanMs += ms; plPlanMax = std::max(plPlanMax, ms); }
        {
            std::lock_guard<std::mutex> lk(planMx);
            if (j.epoch == planEpoch) {
                plans[j.seq] = std::move(r);
                lastPlanDone = anyPlanDone ? std::max(lastPlanDone, j.seq) : j.seq; anyPlanDone = true;
            }
            while (plans.size() > kPlansKept) plans.erase(plans.begin());
        }
        planCv.notify_all();
    }
}
// planner thread
void FramePlanner::classifyRegion(uint64_t seq, pushmpc::held::CellGrid grid, bool wholly, bool repeat, bool drawn) {
    if (!grid.ok()) return;
    auto prev = gridOf.find(seq - 1);
    whollyHeld[seq] = wholly;
    while (whollyHeld.size() > kFramesKept) whollyHeld.erase(whollyHeld.begin());
    if (repeat) repeatSeq.insert(seq); else repeatSeq.erase(seq);
    while (repeatSeq.size() > kFramesKept) repeatSeq.erase(repeatSeq.begin());
    if (prev != gridOf.end() && seq > 0) {
        // a repeat's coding noise is not the clip's noise floor (it is louder than a drawing's hold)
        if (wholly && !repeat) noiseFloor.Push(pushmpc::held::CellChangeP99(prev->second, grid));
        regionOf[seq] = pushmpc::held::CompareRegions(prev->second, grid, noiseFloor.Threshold());
        // round 16: a phase-locked repeat shows the frame before it: nothing changed (its coding noise is no part); one
        // with a mover of its own is not a pure repeat (planned as it is, not wholly held)
        if (repeat && pushmpc::held::RepeatHasMover(regionOf[seq], uint32_t(pushmpc::held::kMinGroupShare * double(regionOf[seq].cells)) + 1)) {
            repeat = false; whollyHeld[seq] = false; repeatSeq.erase(seq); ++repeatMovers;
        }
        if (repeat) pushmpc::held::MarkRepeat(regionOf[seq]);
        cadenceHist.Push(seq, regionOf[seq]);
    }
    gridOf[seq] = std::move(grid);
    if (holds_.on) holdClassify(seq, drawn);
    while (gridOf.size() > kFramesKept) gridOf.erase(gridOf.begin());     // d0 - 1 (the step signature) .. s + kCascadeLookahead
    while (regionOf.size() > kFramesKept) regionOf.erase(regionOf.begin());
}
// the pair (seq - 1, seq)'s own interval from the submitted timestamps (a VFR file tagged 29.97 has 1/24 s frames in
// its 23.976 body); the stream's rate when a timestamp is missing or not increasing
double FramePlanner::pairIntervalMs(uint64_t seq) const {
    const auto a = ptsOf.find(seq - 1), b = ptsOf.find(seq);
    if (seq == 0 || a == ptsOf.end() || b == ptsOf.end() || a->second == INT64_MIN || b->second == INT64_MIN || b->second <= a->second) return SourceIntervalMs(*config_, *interval_);
    return double(b->second - a->second) / k100nsPerMs;
}
// planner thread: block match + objects of the pair (seq - 1, seq); transient marks of seq - 2; the hold plans of
// the pair ending at seq - 2 (its marks need two frames after it)
void FramePlanner::holdClassify(uint64_t seq, bool drawn) {
    using namespace pushmpc::held;
    const CellGrid& cur = gridOf[seq];
    meanOf[seq] = GridMean(cur);
    if (cur.cell) { cells_.px = float(cur.cell); if (config_->stream.width && config_->stream.height) { cells_.coverW = float(cur.w * cur.cell) / float(config_->stream.width); cells_.coverH = float(cur.h * cur.cell) / float(config_->stream.height); } }
    const auto rit = regionOf.find(seq);
    const auto pit = gridOf.find(seq - 1);
    std::vector<ObjectClass> objs;
    if (rit != regionOf.end() && rit->second.valid && !rit->second.cut && pit != gridOf.end()) {
        const auto t0 = Clock::now();
        const BlockMotion bm = MatchBlocks(pit->second, cur, rit->second, noiseFloor.Threshold());
        std::vector<int16_t> nx, ny;
        objs = ClassifyObjects(rit->second, bm, slidX, slidY, &nx, &ny);
        slidX.swap(nx); slidY.swap(ny);
        if (ScrollPair(rit->second, bm, objs)) holdScrollPairs.fetch_add(1, std::memory_order_relaxed);
        camFixOf[seq] = { bm.camFixX, bm.camFixY };
        // P9 film time: the drawn layer (redrawn / unexplained objects; slid camera and effects excluded) of this pair
        bool drawn = false;
        for (const auto& o : objs) drawn = drawn || (o.kind != ObjectClass::Slid && o.cells >= kMinObjectCells);
        filmTime.Push(seq, drawn, false, pairIntervalMs(seq));
        filmSwitchOf[seq] = drawn && filmTime.Engaged() ? filmTime.SwitchT(seq) : -1.f;
        holdMatchMs = holdMatchMs.load() * kMatchKeep + msSince(t0) * (1 - kMatchKeep);
    } else { slidX.clear(); slidY.clear(); filmTime.Reset(); }
    objOf[seq] = std::move(objs);
    if (rit != regionOf.end() && rit->second.valid) {
        const RegionFrame& r = rit->second;
        const float cad = r.changedShare() > kChangedShareMin ? cadenceHist.Median(seq, r.changed.size(), [&](size_t i) { return r.changed[i] != 0; }, kCadenceStep) : 0.f;
        showClass.Push(cad, drawn);
        animClassNow = uint32_t(showClass.Provisional()) | (showClass.Class() != ShowClass::Unknown ? kClassFinal : 0u);   // 16: final
    }
    if (seq >= kMarksBehind + 1) {
        const uint64_t s = seq - kMarksBehind;
        static const RegionFrame none{};
        auto rf = [&](uint64_t q) -> RegionFrame* { auto it = regionOf.find(q); return it == regionOf.end() ? nullptr : &it->second; };
        auto gr = [&](uint64_t q) -> const CellGrid* { auto it = gridOf.find(q); return it == gridOf.end() ? nullptr : &it->second; };
        float m[4];
        for (int k = 0; k < 4; ++k) { auto it = meanOf.find(s - 1 + uint64_t(k)); m[k] = it == meanOf.end() ? std::nanf("") : it->second; }
        const RegionFrame* r0 = rf(s); const RegionFrame* r1 = rf(s + 1); const RegionFrame* r2 = rf(s + 2);
        const TransientMarks tm = DetectTransient(m, r0 ? *r0 : none, r1 ? *r1 : none, r2 ? *r2 : none, gr(s - 1), gr(s), gr(s + 1));
        marksOf[s] = tm;
        // the source repair spans no flash / impact frame (PlanRepairs' gate)
        if (tm.flash || tm.insert || tm.flash2) { if (RegionFrame* x = rf(s)) x->transient = true; }
        if (tm.flash2) { if (RegionFrame* x = rf(s + 1)) x->transient = true; }
        auto mk = [&](uint64_t q) { auto it = marksOf.find(q); return it == marksOf.end() ? TransientMarks{} : it->second; };
        const auto oit = objOf.find(s);
        static const std::vector<ObjectClass> noObjs;
        const CellGrid* gs = gr(s);
        std::pair<float, float> cf{ 0.f, 0.f };
        if (auto c = camFixOf.find(s); c != camFixOf.end()) cf = c->second;
        float fs = -1.f;
        if (auto c = filmSwitchOf.find(s); c != filmSwitchOf.end()) fs = c->second;
        std::array<HoldPlan, 2> plans;
        // round 16: the drawn-animation evidence (holdAnimNow: the live-action gate or the share of held drawings), not
        // "the route is armed": a pulldown repeat arms the route on pulled-down live action too, and there no object
        // may be held as drawn (the flash / impact hold does not depend on it: kHoldLiveTransients)
        const bool drawnNow = drawn;
        if (r0 && gs)
            for (int side = 0; side < (holds_.split ? 2 : 1); ++side)
                plans[size_t(side)] = PlanHolds(holds_.mode[side], holds_.flags[side], drawnNow, *r0, oit == objOf.end() ? noObjs : oit->second, mk(s - 2), mk(s - 1), tm, gs->w, gs->h,
                                                cf.first, cf.second, fs);
        if (planStats.trace && (plans[0].kinds & HoldPlan::Unexplained))   // PUSHMPC_REPAIR_TRACE=1 (test only)
            veyra::log::info("pushcore", std::format("hold trace: pair ending at source frame {}: {} unexplained object(s) held, {} cells{}", s,
                plans[0].unexplained, plans[0].cells, plans[0].whole ? " (whole)" : ""));
        holdOf[s] = std::move(plans);
    }
    while (meanOf.size() > kFramesKept) meanOf.erase(meanOf.begin());
    while (objOf.size() > kPairsKept) objOf.erase(objOf.begin());
    while (camFixOf.size() > kPairsKept) camFixOf.erase(camFixOf.begin());
    while (filmSwitchOf.size() > kPairsKept) filmSwitchOf.erase(filmSwitchOf.begin());
    while (marksOf.size() > kFramesKept) marksOf.erase(marksOf.begin());
    while (holdOf.size() > kPlansKept) holdOf.erase(holdOf.begin());
}
void FramePlanner::logClose() const {
    if (plClassN || plPlanN)   // round 14 (log only): the planner thread's own time (the CPU it spends per source frame)
        veyra::log::info("pushcore", std::format("planner (this graph): {} frame(s) classified, mean {:.2f} ms, longest {:.2f} ms; {} plan(s), mean {:.2f} ms, longest {:.2f} ms; longest backlog {} job(s)",
            plClassN, plClassN ? plClassMs / double(plClassN) : 0.0, plClassMax, plPlanN, plPlanN ? plPlanMs / double(plPlanN) : 0.0, plPlanMax, plBacklogMax));
}
void FramePlanner::clearCounts() {
    plClassN = plPlanN = 0; plClassMs = plClassMax = plPlanMs = plPlanMax = 0; plBacklogMax = 0;
    planDeadlineGone = 0;
}

}  // namespace pushmpc::core
