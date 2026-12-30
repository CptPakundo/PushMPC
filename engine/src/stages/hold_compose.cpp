// hold_compose.cpp: the passes of the hold compose (hold_compose.h): its modes and budget, the compose on the host's device, the snapshots of the
// deferred path
#include "../../../base/env.h"   // the one environment reader
#include "engine/src/stages/hold_compose.h"
#include "pushmpc/pm_root.h"   // the test switches of the registry
#include "veyra/Log.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <string>

namespace pushmpc::core {


// ---- anime round 5: the hold compose ----
// The verdict split (test only, not in the UI): PUSHMPC_SPLIT=<A>|<B> (or HKCU\Software\PushMPC\Test\Split, a string),
// each side "full", "camera" or "off", optionally followed by +t / -t (transient hold), +u / -u (P55: unexplained-object
// hold, Pop-in protection), +l / -l (line art), +s / -s
// (sign hold: one graph runs it or not, so +s / -s only make sense on both sides alike or as an A/B of whole runs):
// e.g. "full|camera", "full-t|full+t", "full|full+l". Left half = A, right half = B, a 2-pixel divider on generated
// frames. PUSHMPC_AB_SWAP=<source frame>: the sides swap from that frame on (a side bias shows up).
static bool parseSide(std::string v, pushmpc::held::AnimMode& m, uint32_t& f) {
    using pushmpc::held::AnimMode;
    for (auto& c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
    size_t k = v.find_first_of("+-");
    const std::string name = v.substr(0, k);
    if (name == "full") m = AnimMode::Full; else if (name == "camera") m = AnimMode::CameraOnly; else if (name == "off") m = AnimMode::Off; else return false;
    while (k != std::string::npos && k + 1 < v.size()) {
        const bool on = v[k] == '+'; const char w = v[k + 1];
        const uint32_t bit = w == 't' ? pushmpc::held::kHoldTransients : w == 'l' ? pushmpc::held::kHoldLineArt : w == 's' ? pushmpc::held::kHoldSigns
                           : w == 'f' ? pushmpc::held::kHoldFilmTime : w == 'u' ? pushmpc::held::kHoldUnexplained : 0u;
        if (on) f |= bit; else f &= ~bit;
        k = v.find_first_of("+-", k + 1);
    }
    return true;
}
void HoldComposeStage::modes(bool flashOnly, bool noBudget) {
    using namespace pushmpc::held;
    sides_.split = false; holdSwapAt = UINT64_MAX; this->noBudget = noBudget;
    const AnimMode mode = !config_->haveSettings ? AnimMode::Full : config_->settings.animationMode == PUSHCORE_ANIM_CAMERA_ONLY ? AnimMode::CameraOnly : config_->settings.animationMode == PUSHCORE_ANIM_OFF ? AnimMode::Off : AnimMode::Full;
    const uint32_t flags = config_->haveSettings ? config_->settings.holdFlags : 0u;
    sides_.mode[0] = sides_.mode[1] = mode; sides_.flags[0] = sides_.flags[1] = flags;
    if (flashOnly) {
        // P40: Animation Off: the flash / impact hold only (whatever else the caller set: no mode, no other hold, no split)
        sides_.mode[0] = sides_.mode[1] = AnimMode::Full;
        sides_.flags[0] = sides_.flags[1] = flags & (kHoldTransients | kHoldLiveTransients);
        return;
    }
    std::string split;
    if (const char* e = pm_env("PUSHMPC_SPLIT")) split = e;
    else {
        wchar_t buf[128]{}; DWORD sz = sizeof(buf);
        if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"Split", RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS)
            for (const wchar_t* c = buf; *c; ++c) split.push_back(char(*c & 0x7f));
    }
    const size_t bar = split.find('|');
    if (bar != std::string::npos) {
        AnimMode m[2] = { mode, mode }; uint32_t f[2] = { flags, flags };
        if (parseSide(split.substr(0, bar), m[0], f[0]) && parseSide(split.substr(bar + 1), m[1], f[1])) {
            sides_.split = true;
            for (int i = 0; i < 2; ++i) { sides_.mode[i] = m[i]; sides_.flags[i] = f[i]; }
            if (const char* sw = pm_env("PUSHMPC_AB_SWAP")) holdSwapAt = std::strtoull(sw, nullptr, 10);
            veyra::log::info("pushcore", std::format("verdict split: left \"{}\", right \"{}\"{}", split.substr(0, bar), split.substr(bar + 1),
                holdSwapAt != UINT64_MAX ? std::format(", sides swap at source frame {}", holdSwapAt) : std::string()));
        } else veyra::log::warn("pushcore", "PUSHMPC_SPLIT not understood (sides: full | camera | off, with +t -t +u -u +l -l): " + split);
    }
}
bool HoldComposeStage::open(Device11& device) {
    using namespace pushmpc::held;
    if (!holdPass.ready() && !holdPass.init(device.d11.Get())) { veyra::log::warn("pushcore", "hold compose unavailable: " + holdPass.why()); return false; }
    sides_.on = true;
    holdPrevReal = nullptr; holdReady.clear();
    (void)holdDeferOn();   // logs which path the compose takes (the A/B switch proof)
    holdPairs = holdFrames = holdFlashes = holdLineFrames = holdFail = holdGated = 0; holdUnexplPairs = 0; holdAfterLayIn = 0; wholeLaidOf.clear(); holdShedPairs = 0; holdCutPairs = 0; holdNoPlanPairs = 0; holdGuardHeld = 0; holdGuardUnknown = 0; holdShed = false; holdOverLogged = false;
    auto modeName = [](AnimMode m) { return m == AnimMode::CameraOnly ? "Camera only" : m == AnimMode::Off ? "Off" : "Full"; };
    veyra::log::info("pushcore", std::format("hold compose on: animation mode {}, transients {}{}, unexplained objects (pop-in) {}, line art {}{}", modeName(sides_.mode[0]),
        (sides_.flags[0] & kHoldTransients) ? "on" : "off", (sides_.flags[0] & kHoldLiveTransients) ? " (flash / impact on every video)" : "",
        (sides_.flags[0] & kHoldUnexplained) ? "on" : "off",
        (sides_.flags[0] & kHoldLineArt) ? "on" : "off", sides_.split ? " (verdict split: see above)" : ""));
    return true;
}
void HoldComposeStage::openAreas(Device11& device, bool asked) {
    areasAsked_ = asked && (holdPass.ready() || holdPass.init(device.d11.Get()));
    if (asked && !areasAsked_) veyra::log::warn("pushcore", "areas left alone: not available here: " + holdPass.why());
    if (!asked) { areas_ = {}; areasSaid_ = "-"; }
}
void HoldComposeStage::areas(const pm::areas::List& boxes) {
    if (!areasAsked_) return;
    std::string said;
    for (const pm::areas::Area& a : boxes) if (a.Valid()) said += std::format("{}{}-{} x {}-{}", said.empty() ? "" : ", ", a.left, a.right, a.top, a.bottom);
    if (said == areasSaid_) return;
    areas_ = boxes; areasSaid_ = said;
    if (said.empty()) veyra::log::warn("pushcore", std::string(pm::areas::kUnread));
    else veyra::log::info("pushcore", "areas left alone in added frames (thousandths of the picture): " + said);
}
void HoldComposeStage::close() {
    if (areaFrames_ || areaFail_) veyra::log::info("pushcore", std::format("areas left alone: {} added frames filled, {} failures", areaFrames_, areaFail_));
    areaFrames_ = areaFail_ = 0; areasAsked_ = false;
    holdPass.forgetViews();
}
void HoldComposeStage::budget(const Budget& at) {
    const double graphP95 = at.graphP95, interval = at.intervalMs; const uint32_t multiplier = at.multiplier;
    if (noBudget || graphP95 <= 0) return;
    const bool shed = holdShed.load(std::memory_order_relaxed);
    const bool now = pushmpc::held::HoldShed(shed, graphP95, kHoldReserveMs, interval, multiplier, at.share);
    if (now && !shed)
        veyra::log::info("pushcore", std::format("budget: line-art protection and sign hold off (graph p95 {:.1f} ms + {:.1f} ms over {:.0f} % of {:.1f} ms at {}x, the lowest multiplier)", graphP95, kHoldReserveMs, 100 * at.share, interval, multiplier));
    else if (!now && shed)
        veyra::log::info("pushcore", std::format("budget: line-art protection and sign hold back (graph p95 {:.1f} ms, {}x)", graphP95, multiplier));
    else if (!now && !holdOverLogged && multiplier > 2 && graphP95 + kHoldReserveMs > at.share * interval) {
        holdOverLogged = true;   // once per graph: the multiplier is the host's to lower (decision 8), the extras stay
        veyra::log::info("pushcore", std::format("budget: graph p95 {:.1f} ms + {:.1f} ms over {:.0f} % of {:.1f} ms at {}x: line-art protection and sign hold stay on (the multiplier drops first)", graphP95, kHoldReserveMs, 100 * at.share, interval, multiplier));
    }
    holdShed = now;
}
// the test-only switch for the A/B (harness -Step mpchold): PUSHMPC_HOLD_DEFER=0 or HKCU\Software\PushMPC\Test
// HoldDefer 0 keeps the old path (a GPU wait on the host's D3D11 context); ships on
bool HoldComposeStage::holdDeferOn() {
    if (holdDeferCached < 0) {
        int v = 1;
        if (const char* e = pm_env("PUSHMPC_HOLD_DEFER")) v = std::atoi(e) != 0 ? 1 : 0;
        else {
            DWORD d = 1, sz = sizeof(d);
            if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"HoldDefer", RRF_RT_REG_DWORD, nullptr, &d, &sz) == ERROR_SUCCESS) v = d != 0 ? 1 : 0;
        }
        holdDeferCached = v;
        veyra::log::info("pushcore", v ? std::string("hold compose: deferred (issued once the GPU has the pair; no GPU wait on the host's D3D11 context)")
                                       : std::string("hold compose: TEST ONLY (PUSHMPC_HOLD_DEFER 0 / Test HoldDefer 0): the old path, a GPU wait on the host's D3D11 context"));
    }
    return holdDeferCached != 0;
}
// the split: a side that runs Off gets no source repair (its half of every part's mask is given back); P51: a Camera only
// side keeps the whole-frame plans (the only ones laid in on any side since round 18: LayInPartFor)
bool HoldComposeStage::takePlan(FramePlanner& planner, HeldRoute& route, TransientState& transients, uint32_t heldFrames, uint64_t seq, PlanResult& out) {
    if (!planner.takePlan(seq, out)) return false;
    if (sides_.on) {
        // P40: where the content is not drawn (the live-action gate closed), a flash / impact hold needs the still gate
        if (transientsWanted() && !route.animationGate(heldFrames)) { transients.stillFilter(seq, out.hold[0]); transients.stillFilter(seq, out.hold[1]); }
        taken(seq, std::move(out.hold[0]), std::move(out.hold[1]));
    }
    if (sides_.split) clipRepairToSplit(out, seq);
    return true;
}
void HoldComposeStage::clipRepairToSplit(PlanResult& r, uint64_t seq) const {
    using pushmpc::held::AnimMode;
    const bool swap = seq >= holdSwapAt;
    const AnimMode mL = sides_.mode[swap ? 1 : 0], mR = sides_.mode[swap ? 0 : 1];
    const bool fullL = mL != AnimMode::Off, fullR = mR != AnimMode::Off;
    if (fullL && fullR) return;
    for (auto& g : r.groups) {
        if (!g.w || g.mask.size() != size_t(g.w) * g.h) continue;
        for (uint32_t y = 0; y < g.h; ++y)
            for (uint32_t x = 0; x < g.w; ++x) {
                const bool left = x < g.w / 2;
                if ((left && !fullL) || (!left && !fullR)) g.mask[size_t(y) * g.w + x] = 0;
            }
    }
}
// submit thread, right after graph->process(s): the generated frames of the pair (s - 1, s) composed in place on the
// caller's D3D11 device. The D3D11 work waits for the graph's queue (fence12) and the batch fence waits for it
// (fence11), so egress (direct or copy) hands out composed frames only.
int HoldComposeStage::composeHolds(GpuWork& w, veyra::pipeline::EnhanceGraph& graph, Batch& b, uint32_t gap, uint64_t seq, bool plans, bool drawn, bool mayDefer, const Budget& at) {
    using veyra::pipeline::FrameKind;
    ID3D12Resource* realNow = nullptr; bool made = false;
    for (uint32_t i = 0; i < b.out.batch.count; ++i) { auto& f = b.out.batch.frames[i]; if (f.kind == FrameKind::Real && f.lease) realNow = f.lease->texture.Get(); made |= f.kind == FrameKind::Generated && f.lease; }
    ID3D12Resource* realPrev = holdPrevReal;
    holdPrevReal = realNow;
    const bool pair = realNow && realPrev && b.out.batch.b100ns > b.out.batch.a100ns;
    HoldJob job;
    const bool held = plans && pickHolds(job, seq, pair && gap == 1, drawn, at);
    if (!held) {
        if (!pair || !made || !pm::areas::Any(areas_)) return PUSHCORE_OK;
        job = {};
    }
    job.held = held; job.areas = areas_;
    ID3D11Texture2D *now = nullptr, *prev = nullptr;
    if (!w.direct(realNow, now) || !w.direct(realPrev, prev)) { ++(held ? holdFail : areaFail_); return PUSHCORE_OK; }
    job.realNow = realNow;
    lastComposed = held;
    if (holdDeferOn() && mayDefer) {
        // round 6b (HoldDefer.h): only D3D12 work now (the previous real frame into a snapshot); the compose is issued
        // when the batch is polled and the CPU sees the GPU has it (composeDeferred), with no wait on the D3D11 context
        if (const int slot = snapshotPrev(w, realPrev, prev); slot >= 0) {
            job.snap = slot; job.pending = true; ++holdDeferred;
            b.hold = std::move(job);
            return PUSHCORE_OK;
        }
        ++holdDeferFallback;   // no snapshot slot free (or it failed): this pair the old way (whole holds only: no guard answer yet)
    }
    const Ready ready = readyFor(w, graph, b);
    return onHost(w, [&](const PlayerContext::Held& player) { runCompose(player, graph, b, job, prev, now, ready); });
}
// what the pair's hold plans ask for, into the job; pair = two real frames right after one another; false = nothing to hold
bool HoldComposeStage::pickHolds(HoldJob& job, uint64_t seq, bool pair, bool drawn, const Budget& at) {
    using namespace pushmpc::held;
    std::array<HoldPlan, 2> hp;
    bool havePlan = false;
    if (auto it = holdReady.find(seq); it != holdReady.end()) { hp = std::move(it->second); holdReady.erase(it); havePlan = true; }
    if (!pair) return false;
    // no objects to plan from (PlanHolds), or no plan in time: nothing is composed
    if (hp[0].cut || hp[1].cut) { ++holdCutPairs; return false; }
    if (!havePlan) { ++holdNoPlanPairs; return false; }
    // P51: the pair right after a whole-frame lay-in that ends here moves only the rest of the step (HoldPlan.h
    // CameraAfterLayIn); Camera only's held drawings follow that (Full's plans as before)
    if (auto laid = wholeLaidOf.find(seq - 1); laid != wholeLaidOf.end()) {
        if (laid->second.second == seq) for (int i = 0; i < 2; ++i) if (sides_.mode[i] == AnimMode::CameraOnly) { CameraAfterLayIn(hp[size_t(i)], laid->second.first); ++holdAfterLayIn; }
        wholeLaidOf.erase(laid);
    }
    const bool anim = drawn;
    const bool swap = seq >= holdSwapAt;
    budget(at);
    const bool shed = holdShed.load(std::memory_order_relaxed);
    if (shed) ++holdShedPairs;
    job.drawn = anim; job.shed = shed;
    const int sides = sides_.split ? 2 : 1;
    bool any = sides_.split;   // the split draws its divider on every generated frame
    for (int i = 0; i < sides; ++i) {
        const HoldPlan& p = hp[size_t(i)];
        job.side[i] = uint32_t(swap ? 1 - i : i); job.flags[i] = sides_.flags[i];
        if (!p.whole && p.cells > 0 && !anim) ++holdGated;
        const ComposePick want = PickCompose(p, sides_.flags[i], anim, shed, 0);   // the guard is asked when the pair is composed
        any = any || want.hold || want.line;
    }
    job.hp = std::move(hp);
    return any;
}
// the areas of frames made behind the graph, after their maker's own hold on cuts
int HoldComposeStage::fill(GpuWork& w, const std::vector<AreaFill>& fills) {
    if (fills.empty() || !asked() || !pm::areas::Any(areas_)) return PUSHCORE_OK;
    std::vector<ID3D11Texture2D*> before(fills.size());
    for (size_t i = 0; i < fills.size(); ++i) if (!fills[i].before || !w.direct(fills[i].before, before[i])) before[i] = nullptr;
    const int rc = onHost(w, [&](const PlayerContext::Held& player) {
        pushmpc::HoldCompose::Pass pass;
        pass.flags = pushmpc::HoldCompose::kAreas; pass.areas = areas_;
        for (size_t i = 0; i < fills.size(); ++i) ++(before[i] && holdPass.compose(player, fills[i].made, before[i], before[i], pass) ? areaFrames_ : areaFail_);
    });
    if (rc != PUSHCORE_OK) return rc;
    return w.hrFail(w.ring.queue()->Signal(w.fence12.Get(), ++w.value12), "D3D12 Signal(areas)") ? PUSHCORE_ERROR : PUSHCORE_OK;
}
// run() on the host's context between the graph queue's work so far and what comes after it
template <class Run> int HoldComposeStage::onHost(GpuWork& w, Run&& run) {
    // the old path (the test-only switch, XeFG / VPL, no free snapshot): the D3D11 context waits for the pair's group.
    // Inferred from the 9bf476f retest: every D3D11 command queued after this wait (the host's copies of outputs
    // already handed out) waits for the whole group too (F5: a 10-20 ms renderer Deliver 8-16 ms after each pair held whole)
    if (w.hrFail(w.ring.queue()->Signal(w.fence12.Get(), ++w.value12), "D3D12 Signal(hold)")) return PUSHCORE_ERROR;
    {
        const auto player = w.player.held();
        player->Wait(w.fence12in11.Get(), w.value12);
        run(player);
        if (w.hrFail(player->Signal(w.fence11.Get(), ++w.value11), "D3D11 Signal(hold)")) return PUSHCORE_ERROR;
        w.flush11(player);
    }
    w.ring.queue()->Wait(w.fence11in12.Get(), w.value11);
    return PUSHCORE_OK;
}
// the compose passes of one held pair on the D3D11 context (G of the batch, A the previous real frame, B its own); the
// timestamps start after any wait queued before them: the compose's own GPU time
HoldComposeStage::Ready HoldComposeStage::readyFor(GpuWork& w, veyra::pipeline::EnhanceGraph& graph, const Batch& b) {
    Ready r;
    // the cut guard's answer for this pair: there once the GPU has the batch (the deferred path); the old path runs before it
    r.guard = graph.cutAnswer(b.out.batch.identity.sourceFrameId);
    for (uint32_t i = 0; i < b.out.batch.count; ++i) {
        const auto& f = b.out.batch.frames[i];
        if (f.kind == veyra::pipeline::FrameKind::Generated && f.lease && !w.direct(f.lease->texture.Get(), r.made[i])) r.made[i] = nullptr;
    }
    return r;
}
void HoldComposeStage::runCompose(const PlayerContext::Held& player, veyra::pipeline::EnhanceGraph& graph, Batch& b, const HoldJob& j, ID3D11Texture2D* A, ID3D11Texture2D* B, const Ready& ready) {
    using namespace pushmpc::held;
    using veyra::pipeline::FrameKind;
    const int sides = sides_.split ? 2 : 1;
    const int ct = timing_->routeTimer.begin(player, b.sourceIndex);
    const float out2src = config_->stream.width ? float(graph.workWidth()) / float(config_->stream.width) : 1.f;
    const float px = cells_->px.load() * out2src;
    const double a100 = double(b.out.batch.a100ns), span = double(b.out.batch.b100ns) - a100;
    bool pairHeld = false, pairFlash = false, pairUnexpl = false;
    uint8_t cls = 0;   // the stage block: what this pair's compose carried
    const int guard = ready.guard;
    if (j.held) { holdGuardHeld += guard > 0; holdGuardUnknown += guard < 0; }
    const bool areas = pm::areas::Any(j.areas);
    for (uint32_t i = 0; i < b.out.batch.count; ++i) {
        auto& f = b.out.batch.frames[i];
        if (f.kind != FrameKind::Generated || !f.lease) continue;
        const float t = float((double(f.pts100ns) - a100) / span);
        const bool between = t > 0.f && t < 1.f;   // else a forecast (extrapolated) frame: no hold, and the real frame before it is B
        if (!between && !areas) continue;
        ID3D11Texture2D* const G = ready.made[i];
        if (!G) { ++holdFail; continue; }
        bool composed = false;
        for (int k = 0; k < sides; ++k) {
            const HoldPlan& p = j.hp[size_t(k)];
            const ComposePick pick = j.held && between ? PickCompose(p, j.flags[k], j.drawn, j.shed, guard) : ComposePick{};
            pushmpc::HoldCompose::Pass pass;
            pass.t = t; pass.camX = p.camDx * px; pass.camY = p.camDy * px; pass.camScale = p.camScale;
            if (j.held && sides_.split) { pass.split = 0.5f * float(graph.workWidth()); pass.side = j.side[k]; if (k == 0) pass.flags |= pushmpc::HoldCompose::kDivider; }
            if (pick.hold && !p.whole && !holdPass.setMask(player, p.mask, p.w, p.h, cells_->coverW.load(), cells_->coverH.load(), 2.0f)) ++holdFail;
            else if (pick.hold) {
                pass.flags |= p.whole ? pushmpc::HoldCompose::kWhole : pushmpc::HoldCompose::kMask;
                if (p.nearest) pass.flags |= pushmpc::HoldCompose::kNearest;
                pass.tSwitch = p.tSwitch;
                pairHeld = true; pairFlash = pairFlash || p.whole; pairUnexpl = pairUnexpl || (!p.whole && (p.kinds & HoldPlan::Unexplained));
            }
            if (pick.line) pass.flags |= pushmpc::HoldCompose::kLineArt;
            composed |= pass.flags != 0;
            if (areas && k == sides - 1) { pass.flags |= pushmpc::HoldCompose::kAreas; pass.areas = j.areas; }   // last, over both sides
            if (!pass.flags) continue;
            if (!holdPass.compose(player, G, between ? A : B, B, pass)) { ++(j.held ? holdFail : areaFail_); continue; }
            areaFrames_ += (pass.flags & pushmpc::HoldCompose::kAreas) != 0;
            if (pick.line) ++holdLineFrames;
            if (pass.flags & pushmpc::HoldCompose::kLineArt) cls |= pushmpc::stagecost::kLine;
            if (pass.flags & pushmpc::HoldCompose::kWhole) cls |= pushmpc::stagecost::kWhole;
            if (pass.flags & pushmpc::HoldCompose::kMask) cls |= pushmpc::stagecost::kMask;
        }
        if (composed) ++holdFrames;
    }
    holdPairs += pairHeld; holdFlashes += pairFlash; holdUnexplPairs += pairUnexpl;
    timing_->routeTimer.end(player, ct, StageTiming::kComposeSpan | cls);
}
// round 6b: the previous real frame (A) into a snapshot slot, on the D3D12 queue right after the pair's group (nothing
// later on the queue has overwritten it yet; the graph may reuse its texture once the host presented it). -1: no slot
// free or the copy could not be made (the caller composes the old way)
int HoldComposeStage::snapshotPrev(GpuWork& w, ID3D12Resource* src, ID3D11Texture2D* in11) {
    D3D11_TEXTURE2D_DESC sd{}; in11->GetDesc(&sd);
    const int slot = holdSnapRing.Acquire(++holdJobSeq);
    if (slot < 0) return -1;
    auto giveBack = [&] { holdSnapRing.Composed(slot, holdSnapRing.ReadDone(slot)); return -1; };
    auto& s = holdSnaps[size_t(slot)];
    if (!s.tex || s.w != sd.Width || s.h != sd.Height || s.fmt != sd.Format) {
        s = {};
        D3D11_TEXTURE2D_DESC d{};
        d.Width = sd.Width; d.Height = sd.Height; d.MipLevels = 1; d.ArraySize = 1; d.Format = sd.Format; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        // the bind flags of the repair's shared RGB textures (makeShared: the D3D11 -> D3D12 pattern this code already
        // runs), fewer only when the format refuses them
        HRESULT ch = E_FAIL;
        for (const UINT bf : { UINT(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET),
                               UINT(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET), UINT(D3D11_BIND_SHADER_RESOURCE) }) {
            d.BindFlags = bf;
            if (SUCCEEDED(ch = w.d11->CreateTexture2D(&d, nullptr, &s.tex))) break;
        }
        ComPtr<IDXGIResource1> dr; HANDLE hd = nullptr;
        if (FAILED(ch) || FAILED(s.tex.As(&dr)) ||
            FAILED(dr->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hd))) {
            if (holdDeferFallback == 0) veyra::log::warn("pushcore", "hold compose: no snapshot texture (composed the old way)");
            s = {}; return giveBack();
        }
        const HRESULT hr = w.ctx.device()->OpenSharedHandle(hd, IID_PPV_ARGS(&s.res));
        CloseHandle(hd);
        if (FAILED(hr)) { s = {}; return giveBack(); }
        s.w = sd.Width; s.h = sd.Height; s.fmt = sd.Format;
    }
    const uint32_t a = holdCopyNext++ % 4;
    if (!holdCopyAlloc[a] && FAILED(w.ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&holdCopyAlloc[a])))) return giveBack();
    if (!holdCopyList) {
        // made recording, on this allocator
        if (FAILED(w.ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, holdCopyAlloc[a].Get(), nullptr, IID_PPV_ARGS(&holdCopyList)))) return giveBack();
    } else {
        // the allocator's last list must be done (four in flight: a CPU wait on the submit thread, never on the D3D11 context)
        if (!w.allocatorFree(holdCopyAllocValue[a], "hold copy list")) return giveBack();
        if (FAILED(holdCopyAlloc[a]->Reset()) || FAILED(holdCopyList->Reset(holdCopyAlloc[a].Get(), nullptr))) { holdCopyList.Reset(); return giveBack(); }
    }
    w.barrier(holdCopyList.Get(), src, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    w.barrier(holdCopyList.Get(), s.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    holdCopyList->CopyResource(s.res.Get(), src);
    w.barrier(holdCopyList.Get(), src, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    w.barrier(holdCopyList.Get(), s.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    if (FAILED(holdCopyList->Close())) { holdCopyList.Reset(); return giveBack(); }
    // the compose that read this slot last was issued on the D3D11 context already (Acquire gives only such slots)
    if (const uint64_t r = holdSnapRing.ReadDone(slot)) w.ring.queue()->Wait(w.fence11in12.Get(), r);
    ID3D12CommandList* lists[] = {holdCopyList.Get()};
    w.ring.queue()->ExecuteCommandLists(1, lists);
    if (w.hrFail(w.ring.queue()->Signal(w.fence12.Get(), ++w.value12), "D3D12 Signal(hold snapshot)")) return giveBack();
    holdCopyAllocValue[a] = w.value12;
    return slot;
}
// round 6b: a batch's deferred compose, from the poll: issued once the D3D12 fence has passed the batch (a check, no
// wait), on the D3D11 context, then the batch's outputs may go. ready = false: not yet (ask again at the next poll)
int HoldComposeStage::composeDeferred(GpuWork& w, veyra::pipeline::EnhanceGraph& graph, Batch& b, bool& ready) {
    ready = true;
    if (!b.hold.pending) return PUSHCORE_OK;
    if (!pushmpc::held::HoldBatchReady(true, w.fence12->GetCompletedValue(), b.readyValue)) { ready = false; return PUSHCORE_OK; }
    auto& s = holdSnaps[size_t(b.hold.snap)];
    ID3D11Texture2D* now = nullptr;
    const bool can = s.tex && w.direct(b.hold.realNow, now);
    const Ready made = can ? readyFor(w, graph, b) : Ready{};
    {
        const auto player = w.player.held();
        if (can) runCompose(player, graph, b, b.hold, s.tex.Get(), now, made);
        else ++holdFail;
        if (w.hrFail(player->Signal(w.fence11.Get(), ++w.value11), "D3D11 Signal(hold, deferred)")) return PUSHCORE_ERROR;
        w.flush11(player);
    }
    b.hold.done11 = w.value11; b.hold.pending = false;
    composeAfter11 = w.value11;
    holdSnapRing.Composed(b.hold.snap, w.value11);
    return PUSHCORE_OK;
}
void HoldComposeStage::logClose(const FramePlanner& plan, bool signsOn) {
    veyra::log::info("pushcore", std::format("hold compose: {} pairs held ({} flash / impact pairs whole, {} with an unexplained object held), {} generated frames composed, {} with line art; "
        "{} pairs gated (not animation), {} failures; block match {:.2f} ms a pair (planner thread); class {} (0 unknown, 1 feature, 2 TV limited); "
        "scroll layer: {} pairs (smooth, never held); {} pairs without line art / sign hold (budget); sign hold {}; {} pairs with over half the cells changed, {} with no plan (nothing composed); cut guard: {} pairs held, {} answer not known (whole holds only); {} Camera only plans after a whole-frame lay-in (camera scaled)",
        holdPairs, holdFlashes, holdUnexplPairs, holdFrames, holdLineFrames, holdGated, holdFail, plan.matchMs(), plan.animClass(), plan.scrollPairs(), holdShedPairs,
        signsOn ? "on (the subtitle pass over the whole picture; see sign-hold lines)" : "off", holdCutPairs, holdNoPlanPairs, holdGuardHeld, holdGuardUnknown, holdAfterLayIn));
    // the path the composes took (the -Step mpchold proof: pairs actually deferred, not only the path asked for) and the
    // route's D3D11 GPU times (timestamps after any queued wait: a compose p50 far below the FG group = the compose only)
    veyra::log::info("pushcore", std::format("hold compose path: {} pairs deferred (no GPU wait on the host's D3D11 context), {} the old way ({}); "
        "GPU per composed pair p50 {:.2f} p95 {:.2f} ms ({} timed), held-frame / flash test per frame p50 {:.2f} p95 {:.2f} ms ({} timed)",
        holdDeferred, holdDeferFallback + (holdDeferCached == 0 ? holdPairs : 0), holdDeferCached == 0 ? "TEST ONLY switch PUSHMPC_HOLD_DEFER 0" : "no snapshot slot free",
        timing_->costCompose.pct(0.5, Now100()), timing_->costCompose.pct(kP95, Now100()), timing_->costCompose.count(Now100()), timing_->costTest.pct(0.5, Now100()), timing_->costTest.pct(kP95, Now100()), timing_->costTest.count(Now100())));
}

}  // namespace pushmpc::core
