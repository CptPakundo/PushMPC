// Settings changed while a file plays, the DirectShow route's side: the registry watcher, the live path, the drain before a rebuild and the
// rebuild itself on its own bounded thread (the rules are in PushMpcReload.h).
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/graph_life.h"
#include "routes/dshow/src/page_status.h"
#include <algorithm>
#include <cmath>

static constexpr DWORD kSettleMs = 400;                    // after a registry change: the writer's other values arrive

// ------------------------------------------------------------------------------------------------ settings: watch, apply, reload
void CPushMpcFilter::StartWatcher()
{
    if (m_watcher.joinable() || m_rt.dataDir.empty() || !DirExists(m_rt.dataDir)) return;
    { std::lock_guard<std::mutex> lk(m_sigLock); m_settingsSig = SettingsSignature(m_rt.dataDir); }
    m_hWatchStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_watcher = std::thread([this] { WatcherLoop(); });
}
void CPushMpcFilter::StopWatcher()
{
    if (m_hWatchStop) SetEvent(m_hWatchStop);
    if (m_watcher.joinable()) m_watcher.join();
    if (m_hWatchStop) { CloseHandle(m_hWatchStop); m_hWatchStop = nullptr; }
}
void CPushMpcFilter::WatcherLoop()
{
    const std::wstring dir = m_rt.dataDir;
    HANDLE h = FindFirstChangeNotificationW(dir.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    if (h == INVALID_HANDLE_VALUE) { Log(std::format("settings watch: FindFirstChangeNotification failed {}", GetLastError())); return; }
    LogW(L"settings watch: " + dir + L"\\chain-session.v1*");
    HANDLE hs[2] = { m_hWatchStop, h };
    for (;;) {
        DWORD w = WaitForMultipleObjects(2, hs, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0 + 1) break;
        FindNextChangeNotification(h);
        while ((w = WaitForMultipleObjects(2, hs, FALSE, kSettleMs)) == WAIT_OBJECT_0 + 1) FindNextChangeNotification(h);
        if (w == WAIT_OBJECT_0) break;
        const std::wstring sig = SettingsSignature(dir);
        bool changed = false;
        { std::lock_guard<std::mutex> lk(m_sigLock); if (sig != m_settingsSig) { m_settingsSig = sig; changed = true; } }
        if (changed) { LogW(L"settings watch: chain session changed: " + sig); m_reloadWanted = true; SetEvent(m_hSubmit); }
    }
    FindCloseChangeNotification(h);
}
// Copier thread. First PushFPS's live path (pushcore_applySettings: no rebuild, nothing dropped); a change of the
// graph's shape rebuilds (1-3 s, more when the NGX key changes) while Receive delivers the source frames converted.
pm::reload::Hooks CPushMpcFilter::ReloadHooks()
{
    pm::reload::Hooks hooks;
    hooks.close = &SehClose; hooks.log = &Log; hooks.spawn = DetachSpawn();
    hooks.quit = [this] { return m_quit.load(); };
    hooks.tick = [this] { if (m_flushing) m_copierAck = m_flushGen.load(); };   // the copier's flush acknowledgement (EndFlush waits for it)
    hooks.keep = [this] { return !m_faulted && m_facts->mode == Mode::Active; };       // under m_coreLock
    hooks.describe = &DescribePhase;                                             // pushcore's step, logged when a reload is stuck
    return hooks;
}
// Copier thread, on the source frames after a reload abandoned at the timeout: when that reload succeeded after all, its
// graph takes over (as a reload that finished in time would have), for the rest of this file
void CPushMpcFilter::AdoptLate()
{
    if (!m_veto.StillValid(m_lateGen)) {   // a fallback, a lost device or an interlaced verdict since the timeout
        Log("settings reload: the file has to stay on the source frames (vetoed since the timeout): a late reload is not taken over");
        ReleaseLate();
        return;
    }
    PushCoreOutputInfo oi = {}; PlanSettings run = {};
    double ms = 0;
    PushCore* c = pm::reload::TakeLate(m_late, &oi, &ms);
    if (!c) return;
    m_late.reset();
    if (m_deviceLostSeen || DeviceGone()) { CloseAsync(m_api, c, "pushcore (a late reload, device lost)"); return; }
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (m_core) { CloseAsync(m_api, c, "pushcore (a late reload, another instance runs)"); return; }
        m_core = c; run = m_runSettings;
        m_coreDisc = true; m_lastSubmitPts = INT64_MIN; m_discardUpTo = m_shownUpTo = INT64_MIN;
    }
    { std::lock_guard<std::mutex> sl(m_sideLock); m_sideByPts.clear(); }
    m_facts.Run(FactsBy::LateTakeOver, [&](char a, FactsChange& ch) {   // R14: the row (N, F, M) runs the site; R9: the word, the multiplier and the mode change in one scope
    if (a == 'N') { NewGraph(ch, pm::step::Graph::LateTakeOver, -1, pm::AdmissionNewGraph(m_fgLevel.load()).grace); return; }   // a05: a new graph as every other (the clean count starts over too)
    if (a == 'F') { m_oi = oi; ch.mult = PlanMult(oi, run); return; }
    { std::lock_guard<std::mutex> l2(m_srvLock); m_srvs.clear(); }
    { OutFmt cur; { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; } RequestOutFmt({ cur.fmt, oi.width, oi.height }, "a late settings reload (size only)"); }
    ++m_reloads;
    m_activeQpc = Qpc();
    { std::lock_guard<std::mutex> al(m_autoLock); m_autoTimings.clear(); m_graphGen++; m_graphQpc = Qpc(); }
    if (LegacyMode()) { std::lock_guard<std::mutex> lk(m_sigLock); m_settingsSig = SettingsSignature(m_rt.dataDir); }
    m_lateAdoptQpc = Qpc();   // Auto re-arms its "upgrade did not hold" window from here (its own thread)
    m_faulted = false;
    ch.mode = Mode::Active; });
    Log(std::format("settings reload: the late reload ({:.0f} ms) is taken over: {}; output {}x{} x{}", ms, oi.description, oi.width, oi.height, oi.multiplier));
    SetStatus(L"active: " + Widen(oi.description) + std::format(L" (settings reloaded {}x, late)", m_reloads));
}
// Copier thread: PushFPS's live path (pushcore_applySettings: no rebuild, nothing dropped); true = applied
bool CPushMpcFilter::TryApplyLive(int64_t t0)
{
    int lr = PUSHCORE_NEEDS_REBUILD;
    PlanSettings run = {};
    int graphWas = 0, lvl = 0; uint32_t was = 0; bool multChanged = false, ladderStep = false; pm::LiveApplyReset rs = {}; pm::AdmNewGraph ng = {};
    {
        // R7: ONE hold for the apply, the facts read for it, and one scope (R9) for the new graph's word and the multiplier
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (m_core && m_api->applySettings) lr = m_api->applySettings(m_core);
        if (lr != PUSHCORE_OK) return false;
        const bool haveOi = m_core && SyncOutputInfo(m_api, m_core, m_oi, Log);   // a changed multiplier / HDR info = a new generation
        run = m_asked;   // CAD-3b9: what setSettings got (the live path applied it), not a re-read of m_pending
        graphWas = int(m_runSettings.multiplier);   // CAD-18: the graph k before (part B 5 -> part A 4 keeps the plan k 4)
        ++m_reloads;
        // round 15a: a new frame generation multiplier no higher than the graph's own runs on the graph as it is (pushcore's
        // live path, no drain, no source frames shown): the deliverer paces by the new multiplier from here, the FG admission
        // starts as on a new graph (its windows read the old multiplier's pairs; PushMpcAdmission.h AdmissionNewGraph), and the
        // route's readings of the new multiplier are held for one share window (RouteWatch::Hold, as after a reload)
        was = m_facts->mult.load();
        multChanged = haveOi && m_oi.multiplier && (PlanMult(m_oi, run) != was || int(run.multiplier) != graphWas);   // CAD-18: + a graph k change at the same plan k
        // P667: the ladder's own half-step (down: its cap landed; up: its lift) keeps the ladder (no NewGraph / AdmissionNewGraph level),
        // only on the graph (word epoch) whose cap Auto carried; the window history and grace still clear (LadderLiveApplyReset)
        int carried = 0; uint32_t carriedEpoch = 0;
        { std::lock_guard<std::mutex> al(m_autoLock); carried = m_pendingLadCap; carriedEpoch = m_pendingLadEpoch; }
        const pm::LadderWord lwA = LadNow();   // one read: the same graph AND the word still holds the cap carried (a raise under the swap latch drops it: no ladder step)
        ladderStep = multChanged && lwA.epoch == carriedEpoch && lwA.cap == carried && pm::LadderMultStep(graphWas, int(run.multiplier), m_capAtLastLiveApply.load(), carried);   // CAD-18: on the graph k (the rung's k)
        // P707 (orchestrator 12-06): the epoch-only bump only when the FG method, quality and multiplier stay (the graph's old settings are
        // m_runSettings until the copier stamps the new ones after this; run is what setSettings got)
        rs = pm::LadderLiveApplyReset(multChanged, ladderStep, lwA.costPending, m_haveRunSettings && pm::LadderFgSame(m_runSettings, run));   // P694: + a live apply under the cost ask
        m_facts.Run(FactsBy::LiveApply, [&](char a, FactsChange& ch) {   // R14: the row (E, N, F) runs the site; R15: an apply that changes no fact opens no scope
        if (a == 'N' && multChanged) {
            lvl = m_fgLevel.load();
            ng = pm::AdmissionNewGraph(lvl);
            NewGraph(ch, rs.newGraph ? pm::step::Graph::LiveMult : pm::step::Graph::HalfStep, ng.level, ng.grace);   // P498 (c); P667: the ladder's own half-step keeps the ladder, the counts and the grace start over
            m_capAtLastLiveApply = ladderStep ? carried : 0;   // P667: after NewGraph (which zeroes it)
        }
        if (a == 'E' && !multChanged && rs.epochOnly) LadderEpochOnly(ch);
        if (a == 'N' && !multChanged && rs.newGraph) NewGraph(ch, pm::step::Graph::LiveFgUnderStep, -1);
        if (a == 'F' && haveOi) ch.mult = PlanMult(m_oi, run); });
    }
    const PushCoreOutputInfo& oi = m_oi;
    if (multChanged) {
        if (ladderStep) Log(std::format("FG ladder: half-step {}x -> {}x landed live (the ladder keeps its rung; history and grace cleared) [P667]", graphWas, run.multiplier));
        if (rs.newGraph && lvl != ng.level && m_cfg.admission) Log(std::format("FG admission: the new multiplier starts at full groups (the old one ran {}): its own windows decide", lvl == 1 ? "2X midpoints" : "no generated frames"));
        { std::lock_guard<std::mutex> lk(m_routeLock); m_route.Hold(QpcMs(Qpc()) / 1000.0); }
        Log(std::format("settings applied live in {:.1f} ms, no rebuild: frame generation graph x{} plan x{} (was graph x{} plan x{}) on the running graph: {}; output {}x{}", QpcMs(Qpc() - t0), run.multiplier, m_facts->mult.load(), graphWas, was, oi.description, oi.width, oi.height));   // CAD-19: graph k + plan k
    } else {
        // P694: a live apply under the FG ladder's pending upscaler step moves the epoch so the ask can land. P699 (orchestrator 12-06): the
        // epoch ONLY (the FG graph keeps its model: rung 2, the half-dead flag, the level, grace and window history stay)
        if (rs.epochOnly) Log("FG ladder: the upscaler step's plan applied live: the ladder's epoch moved, its rung kept (the step can land) [P699]");
        // P707: an FG method / quality change under the ask is a real new graph (the P694 route; level kept, grace and window history kept)
        if (rs.newGraph) Log("FG ladder: a live FG change under the upscaler step: a new graph for the ladder (the step can land) [P707]");
        Log(std::format("settings applied live in {:.1f} ms, no rebuild", QpcMs(Qpc() - t0)));
    }
    SetStatus(L"active: " + Widen(m_oi.description) + std::format(L" (settings applied {}x)", m_reloads));
    return true;
}
// Copier thread, before a rebuild (round 5): pushcore's queued source frames and its outputs go out through the old graph
// and on to the renderer first (pushcore_drain; Receive waits: pushcore takes no new source frame meanwhile). One step per
// copier pass (pm::reload::DrainVerdict): true = the reload may start (nothing inside; or what is left is late anyway;
// or a core without the drain), false = keep polling. The live path is tried first (it drops nothing and needs no drain):
// m_liveApplied then says the change is in and no reload follows.
// P260, copier (no lock held): a change of Auto's hold flags alone whose seamless swap was refused (or failed): the hold
// flags go back to what the running graph was built with and wait for the next rebuild for another reason, as fix 1 did;
// the rest of the change (a lower multiplier, deband) goes the live way. Auto asks again only after an input change.
// true = applied live (no rebuild); false = the live path still refused: the tear-down reload as before.
bool CPushMpcFilter::HoldsSwapRefused()
{
    PlanSettings ps;
    decltype(ps.holdFlags) running = 0, wanted = 0;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        running = m_runSettings.holdFlags;
        std::lock_guard<std::mutex> al(m_autoLock);
        wanted = m_pending.holdFlags;
        m_pending.holdFlags = running; m_applied.holdFlags = running;
        ps = m_pending;
        AskCore(ps);
    }
    m_holdsSwapRefused = true;
    Log(std::format("Auto: holds {} -> {}: no seamless swap: kept as they run until the next rebuild (no rebuild mid-play for them alone)", running, wanted));
    return TryApplyLive(Qpc());
}
bool CPushMpcFilter::DrainBeforeReload()
{
    const bool first = m_drainQpc == 0;
    if (first) {
        const int64_t q = Qpc(); m_liveApplied = false;
        // P260: the "no swap once" flag belongs to this change: taken now, also when the live path then applies it
        const bool noSwap = m_noSwapOnce.exchange(false);
        if (m_settingsPending) {   // Auto's new settings: what the live path and the reload use
            PlanSettings ps;
            { std::lock_guard<std::mutex> lk(m_autoLock); ps = m_pending; }
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); AskCore(ps); }
        }
        if (TryApplyLive(q)) { m_liveApplied = true; return true; }
        // P259: a rebuild for a settings change at the same format: the new graph opens beside the running one, which keeps
        // playing (no drain, no source frames); the copier's reload branches wait (m_quickPhase) until the swap ended
        if (m_settingsPending && TryStartSwap(noSwap)) return true;
        // P260: Auto's hold flags alone and no swap: they stay as they run (fix 1: no tear-down rebuild for them alone)
        if (m_settingsPending && m_holdsOnlyPending.exchange(false) && !m_reloadWanted && HoldsSwapRefused()) { m_liveApplied = true; return true; }
        m_drainQpc = q;   // R49: the drain starts; the trace rows carry it (kRecDraining) until the reload starts or Stop cuts it
        RecRow("drain", 0, nullptr, "drain", "a reload's drain starts: the trace has the request whatever the window timing (R49)");
    }
    int r = PUSHCORE_ERROR;
    std::string drainErr;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (!m_core || !g_drainFn) { m_drainQpc = 0; return true; }
        r = g_drainFn(m_core, 1);
        if (r != PUSHCORE_OK && r != PUSHCORE_BUSY) { const char* e = m_api->lastError(m_core); drainErr = e ? e : ""; }
        if (first) {
            PushCoreStats st = { sizeof(st) };
            m_drainFrom = m_api->stats(m_core, &st) == PUSHCORE_OK ? st.pendingFrames : 0;
            m_drainLastPts = m_lastSubmitPts;
        }
    }
    REFERENCE_TIME now = 0;
    const bool clock = StreamNow(now);
    const pm::reload::DrainStep v = pm::reload::DrainVerdict(g_drainFn != nullptr, r, clock, now, m_drainLastPts, m_atpf);
    const double ms = QpcMs(Qpc() - m_drainQpc);
    if (v == pm::reload::DrainStep::Wait) {
        if (first) Log(std::format("settings reload: the {} frame(s) inside pushcore go out first (no new source frame until the rebuild)", m_drainFrom));
        return false;
    }
    if (v == pm::reload::DrainStep::ReloadLate) Log(std::format("settings reload: after {:.0f} ms the stream clock passed the last source frame given to pushcore (pts {:.3f} s): what is still inside would be late, the reload drops it", ms, m_drainLastPts / 1e7));
    else if (v == pm::reload::DrainStep::ReloadNoDrain && r != PUSHCORE_OK) Log(std::format("settings reload: pushcore_drain -> {} {}: the reload drops what is inside", r, drainErr));
    else if (!first) Log(std::format("settings reload: the {} frame(s) inside pushcore came out first ({:.0f} ms)", m_drainFrom, ms));
    m_drainQpc = 0;
    return true;
}
void CPushMpcFilter::DoReload()
{
    const int64_t t0 = Qpc();
    SetReloading(true);
    WakeAll();
    // The frames already copied for the renderer stay (round 5: they were dropped here, and with them every pushcore
    // output, 10-18 source frames at each Auto reload of the 9bf476f retest): they come before the source frames shown
    // during the rebuild, and the deliverer drops any that are late by its own rule. DrainBeforeReload sent pushcore's.
    // F-T1: the idle quick graph is taken out here and closed BEFORE the reload, on the reload's thread (DrainCore would
    // close it on another thread at the same moment: in 4 of 5 rebuilds neither that close nor the reload returned)
    PushCore* retired = nullptr; bool retiredSwapOld = false;
    { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); retired = m_retired; m_retired = nullptr; m_coreDisc = true; m_lastSubmitPts = INT64_MIN;
      while (PushCore* q = m_parkedQuick.Unpark(retired)) CloseAsync(m_api, q, "an idle graph (parked through the swap)");   // P291: a parked one too (P302: each)
      retiredSwapOld = m_retiredSwapOld; m_retiredSwapOld = false; }
    if (retired) Log(retiredSwapOld ? "seamless swap: the previous swap's idle old graph closes first, then the reload (one after the other)" : "quick start: the idle quick graph closes first, then the reload (one after the other)");
    DrainCore(false);
    { std::lock_guard<std::mutex> sl(m_sideLock); m_sideByPts.clear(); }
    // The reload runs on its own thread with the core lock released (the source frames are shown meanwhile; Receive,
    // the deliverer, EndFlush and Stop never wait for it); a Stop gives it 1 s, then abandons it (its thread closes the
    // instance); after 20 s it is abandoned too and the source frames stay (no frozen picture, no hung player).
    const uint32_t veto0 = m_veto.Now();   // a late reload is kept only when nothing but the timeout vetoes it
    pm::reload::Limits limits;
    if (m_cfg.reloadTimeoutMs > 0) { limits.timeoutMs = m_cfg.reloadTimeoutMs; Log(std::format("settings reload: bound {} ms (debug ReloadTimeoutMs)", m_cfg.reloadTimeoutMs)); }
    const pm::reload::Result rr = pm::reload::Run(m_api, m_coreLock, m_core, retired, ReloadHooks(), limits);
    { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); m_coreDisc = true; m_lastSubmitPts = INT64_MIN; }
    int r = rr.r;
    const PushCoreOutputInfo oi = rr.oi;
    if (rr.how == pm::reload::Outcome::Stopped || rr.how == pm::reload::Outcome::TimedOut) {
        const bool stopped = rr.how == pm::reload::Outcome::Stopped;
        Log(std::format("settings reload {} after {:.0f} ms: abandoned; the source frames are shown{}",
            stopped ? "still running at Stop" : "did not finish", rr.totalMs,
            stopped ? "; its thread closes the instance when pushcore returns" : "; should it still succeed, its graph is taken over then (this file)"));
        SetReloading(false);
        m_faulted = true;
        const uint32_t veto1 = Fallback(stopped ? L"stopped during a settings reload (the reload was abandoned)" : L"the settings reload did not finish in its bound (abandoned; taken over should it still succeed)");
        if (!stopped && rr.late && pm::reload::Veto::KeepAtTimeout(veto0, veto1, m_deviceLostSeen)) { m_late = rr.late; m_lateGen = veto1; }
        else if (rr.late) {
            if (!stopped) Log("settings reload: another fallback happened during the reload: a late success is not taken over");
            pm::reload::ReleaseLate(rr.late, m_api, ReloadHooks());
        }
        return;
    }
    if (rr.hadCore && r != PUSHCORE_OK) Log(std::format("pushcore_reload -> {} {}", r, rr.err));
    if (rr.retiredMs > 0 || rr.waitMs >= 100) Log(std::format("settings reload: quick graph closed first in {:.0f} ms, waited {:.0f} ms for other closes, rebuild {:.0f} ms", rr.retiredMs, rr.waitMs, rr.reloadMs));
    if (r == PUSHCORE_OK && !rr.reinstalled) r = PUSHCORE_ERROR;   // stopped or faulted meanwhile: the instance was closed
    if (r == PUSHCORE_OK) {
        m_oi = oi;
        m_facts.Run(FactsBy::Reload, [&](char a, FactsChange& ch) {   // R14: the row (F, N, L) runs the site; R9: the multiplier, the new graph's word and the end of reloading change in one scope
        if (a == 'F') { PlanSettings run; { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); run = m_asked; } ch.mult = PlanMult(oi, run); return; }   // what the reload was asked for (CAD-3b9: the asked copy, not a re-read)
        if (a == 'L') { ch.reloading = false; return; }
        { std::lock_guard<std::mutex> l2(m_srvLock); m_srvs.clear(); }
        { OutFmt cur; { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; } RequestOutFmt({ cur.fmt, oi.width, oi.height }, "settings reload (size only)"); }
        ++m_reloads;
        {   // round 14 (PushMpcAdmission.h AdmissionNewGraph): the new graph starts at full groups; its own windows decide
            const int was = m_fgLevel.load();
            const pm::AdmNewGraph ng = pm::AdmissionNewGraph(was);
            NewGraph(ch, pm::step::Graph::Reload, ng.level, ng.grace);   // P498 (c)
            if (was != ng.level && m_cfg.admission)
                Log(std::format("FG admission: the reload's new graph starts at {} (the old graph ran {}): its own windows decide", ng.level == 0 ? "full groups" : "2X midpoints", was == 1 ? "2X midpoints" : "no generated frames"));
        }
        Log(std::format("settings reloaded in {:.0f} ms: {}; output {}x{} x{}", QpcMs(Qpc() - t0), oi.description, oi.width, oi.height, oi.multiplier));
        SetStatus(L"active: " + Widen(oi.description) + std::format(L" (settings reloaded {}x)", m_reloads));
        if (LegacyMode()) { std::lock_guard<std::mutex> lk(m_sigLock); m_settingsSig = SettingsSignature(m_rt.dataDir); } });
    } else if (r == PUSHCORE_DEVICE_LOST && rr.reinstalled) {
        SetReloading(false);
        DeviceLost(1, "pushcore_reload");
    } else {
        SetReloading(false);
        m_faulted = true;
        Fallback(L"pushcore reload failed");
    }
}
