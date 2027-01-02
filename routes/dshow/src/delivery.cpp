// Delivery in the DirectShow route: the copier thread takes pushcore's frames and draws them into the output samples, the deliverer thread
// hands each one to the renderer at its time (the lead, the late rule, step mode, the preroll after a seek).
#include "../../../base/env.h"   // the one environment reader
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/graph_life.h"
#include "platform/core/bounded_core.h"
#include "logic/measure/pacing.h"
#include "logic/number.h"
#include <avrt.h>
#include <mmsystem.h>
#include <algorithm>
#include <chrono>
#include <cmath>

static constexpr int kPollMs = 5;                          // idle waits of both threads
static constexpr REFERENCE_TIME kTimerFrom = 3000, kTimerLead = 2000, kTimerMost = 40000;   // 100 ns units: the waitable timer takes the long part of a wait
static constexpr DWORD kTimerGuardMs = 50;
static constexpr size_t kRecentTimings = 240;
static constexpr double kHlgMinNits = 0.005;               // the BT.2100 reference display's black
static constexpr double kCopierStuckMs = 50.0, kStepModeEndMs = 300.0, kPrerollMostMs = 400.0, kCsvFlushMs = 300.0;
static constexpr int kSlowSpanLines = 20;

void CPushMpcFilter::ClearReady()
{
    std::deque<ReadyItem> old;
    { std::lock_guard<std::mutex> lk(m_readyLock); old.swap(m_ready); }
    for (auto& it : old) if (it.sample) it.sample->Release();
}
void CPushMpcFilter::AckFlush(uint32_t gen)
{
    m_copierAck = gen;
}
bool CPushMpcFilter::StreamNow(REFERENCE_TIME& t, REFERENCE_TIME* clock)
{
    if (m_State != State_Running || !m_pClock) return false;
    REFERENCE_TIME c = 0;
    if (FAILED(m_pClock->GetTime(&c))) return false;
    c -= m_tStart; if (clock) *clock = c;
    std::lock_guard<std::mutex> lk(m_catchLock);
    t = c - m_catchUp.Behind(c, int64_t(QpcMs(Qpc()) * 1e4));
    return true;
}
std::string CPushMpcFilter::CopierWhere() {
    char file[CodeFile::kChars + 1] = {};
    for (int i = 0; i < 2; ++i) { const uint64_t w = m_coFile[i].load(); std::memcpy(file + i * sizeof(w), &w, sizeof(w)); }
    const int64_t sq = m_cpStageQpc.load(), oq = m_coQpc.load(), now = Qpc();
    return std::format("copier stage {} for {:.1f} ms (since qpc {:.3f}), frame pts {:.3f} ms; core lock last taken at line {} of {} by thread {} {:.1f} ms ago",
        m_cpStage.load(), sq ? QpcMs(now - sq) : -1.0, QpcMs(sq), m_cpPts.load() / 1e4, m_coSite.load(), file, m_coTid.load(), oq ? QpcMs(now - oq) : -1.0);
}
// P71 (P68 compare.md #7, 4c): the source step an output is judged by (its stop time, the late rules). pushcore's outputs
// (real 0, generated 1) use their own pair's span from the submitted timestamps (PushMpcPacing.h PairSpan100ns): on VFR
// content (a 29.97-tagged file with 1/24 s frames, mixed 24/30) a long pair's frames were judged against the short median
// and dropped or counted late, and the admission reacted to it. Other items, or a span not known: the median step.
REFERENCE_TIME CPushMpcFilter::PairStep(REFERENCE_TIME pts, int kind, uint32_t& k)
{
    const REFERENCE_TIME median = m_ptsStepMs > 0 ? REFERENCE_TIME(m_ptsStepMs * 1e4) : m_atpf; k = 0;
    if (kind != 0 && kind != 1) return median;
    int64_t span = 0;
    { std::lock_guard<std::mutex> sl(m_sideLock); if ((span = pm::PairSpan100ns(m_sideByPts, pts)) > 0) k = m_sideByPts.upper_bound(pts)->second.pairK; }   // CAD-4b: the k sent with the pair's END frame
    return span > 0 ? REFERENCE_TIME(span) : median;
}
// P71: from the exact refresh rate of the display showing the player's window (PushMpcPacing.h LeadUsFor), which the Auto
// thread reads again every second (a move to another display, a mode change); before it has, the window's display once
// (VrrMode::Off: no NVAPI). Was the primary display's integer Hz, read once per process.
int CPushMpcFilter::LeadUs()
{
    if (m_cfg.leadUs >= 0) return m_cfg.leadUs;
    double hz = m_leadHz.load();
    if (!(hz > 1.0)) {
        hz = pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Off, false).refreshHz;
        double none = 0.0;
        m_leadHz.compare_exchange_strong(none, hz);   // a value the Auto thread wrote meanwhile wins
        hz = m_leadHz.load();
    }
    return pm::LeadUsFor(hz);
}

// ------------------------------------------------------------------------------------------------ threads
static constexpr const wchar_t* kFramesCsv = L"\\filter-frames-";
static constexpr const char* kFramesHead = "deliverQpcMs,deliverMs,ptsMs,kind,source,lateMs,queue,copyToDeliverMs,dropped,fgLevel,lateAtStartMs,slackMs\n";   // P370: column 11; m04: 12
// the Frame log: f is open and the setting is on now (it can change while the film plays). Each file is its own thread's
bool CPushMpcFilter::LogInto(FILE*& f, const wchar_t* name, const char* head)
{
    if (!m_appliedSettings.Read([](const pm::Settings& s) { return s.frameLog; })) return false;
    if (!f && (f = _wfsopen((LogDir() + name + Stamp() + L".csv").c_str(), L"w", _SH_DENYWR))) fputs(head, f);
    return f != nullptr;
}
void CPushMpcFilter::StartThreads()
{
    m_quit = false; PlayerWaits(false);
    if (m_copier.joinable() || m_facts->mode == Mode::PassSys || m_facts->mode == Mode::None) return;
    if (!m_admCsv) {   // P455: the admission's per-window line, test builds and release alike (4 lines/s, no per-frame strings)
        m_admCsv = _wfsopen((LogDir() + std::format(L"\\filter-adm-{}.csv", GetCurrentProcessId())).c_str(), L"a", _SH_DENYWR);
        if (m_admCsv) fprintf(m_admCsv, "%s,%s\n", pm::kAdmCsvHeader, pm::kAdmRecTail);   // S2a: the record tail's columns too
    }
    m_threadsRunning = true;
    m_copier = std::thread([this] { CopierLoop(); });
    m_deliverer = std::thread([this] { DelivererLoop(); });
}
void CPushMpcFilter::StopThreads()
{
    pm::LeavesNow(m_copier); pm::LeavesNow(m_deliverer);
    m_quit = true; PlayerWaits(true);
    WakeAll();
    if (m_threadsRunning) Log(std::format("P419 StopThreads: {}; deliverer in Deliver {}", CopierWhere(), m_inDeliver.load()));
    const int64_t q0 = Qpc();
    if (m_copier.joinable()) m_copier.join();
    if (m_deliverer.joinable()) m_deliverer.join();
    if (m_threadsRunning) Log(std::format("threads joined in {:.1f} ms", QpcMs(Qpc() - q0)));
    m_threadsRunning = false;
    ClearReady();
    if (m_csv) fflush(m_csv);
    if (m_gpuCsv) fflush(m_gpuCsv);
}
// output health: the ONE verdict (pm::reload::Health), asked by the copier only, m_coreLock held; every input has one writer
pm::reload::HealthStep CPushMpcFilter::Verdict(pm::reload::CopierHealth& of, REFERENCE_TIME lastSubmit)
{
    const int64_t lo = m_lastCoreOutQpc, fi = m_firstInQpc;
    const bool excl = m_facts->mode != Mode::Active || m_State != State_Running || m_flushing || m_facts->reloading || m_faulted;
    return of.Step(QpcMs(Qpc()), lo, lo ? QpcMs(lo) : -1, fi ? QpcMs(fi) : -1, m_held, excl, m_over.Expects(pm::ChangeOver::Kind::Change) && m_over.Opening(), QpcMs(m_swapQpc), lastSubmit, TestStuckOpen() == 2);
}
void CPushMpcFilter::CopierLoop()
{
    timeBeginPeriod(1);
    ComPtr<ID3D11DeviceContext> def;
    m_device->CreateDeferredContext(0, &def);
    int64_t lastStats = Qpc();
    uint64_t copied = 0; REFERENCE_TIME lastReal = INT64_MIN, restAsked = INT64_MIN;   // the running graph's last picture of the film; behind which one it was asked whether it is empty
    pm::reload::CopierHealth health;   // output health: the copier's own inputs
    health.lastExcl = QpcMs(Qpc());    // a start: what was owed before it (m_firstInQpc lives on across Stop) is not owed by the graph of this run
    const auto shows = [this](pm::reload::OutStep v, const char* note) { if (m_health.exchange(uint8_t(v)) != uint8_t(v)) Log(std::format("output health: {}{}", pm::reload::OutName(v), note)); };
    // while a call of this thread stands (it holds the lock): output owed too long shows the source pictures already now. Each other step waits for the next pass, so a copy is asked
    const pm::WhileWaiting word([&](double ms) {
        if (auto look = health; Verdict(look, INT64_MIN).out != pm::reload::OutStep::Healthy) shows(pm::reload::OutStep::ShowSource, " while a call into the core runs");
        return WaitsOn(ms);
    });
    while (!m_quit) {
        CpStage(kCpTop);
        if (m_facts->mode != Mode::Active || m_State != State_Running || m_flushing || m_facts->reloading || m_faulted) health.lastExcl = QpcMs(Qpc());
        if (m_flushing) {
            const uint32_t gen = m_flushGen;
            DrainCore(false);
            m_drainQpc = 0;   // a seek ends a drain (pushcore_flush ends pushcore's side): the reload drains afresh
            AckFlush(gen);
            WaitForSingleObject(m_hWake, 1);
            continue;
        }
        if (m_late && m_facts->mode == Mode::PassD3D && !m_stopReq) AdoptLate();
        if (m_facts->mode != Mode::Active || m_faulted) { m_drainQpc = 0; WaitForSingleObject(m_hSubmit, kPollMs); continue; }
        if (LeaveStanding()) continue;
        // a rebuild drains first (DrainBeforeReload): while pushcore's frames still come out the copier polls and
        // delivers them below, Receive waits (pushcore takes no new source frame), then the reload drops nothing
        const bool reloadAsked = !m_over.Busy() && (m_settingsPending || m_reloadWanted);
        if (reloadAsked) CpStage(kCpReload);
        bool live = false;
        if (reloadAsked && !DrainBeforeReload(live)) { /* frames still inside pushcore: polled below */ }
        else if (!m_over.Busy() && m_settingsPending.exchange(false)) {
            PlanSettings ps;
            if (!live) { { std::lock_guard<std::mutex> lk(m_autoLock); ps = m_pending; } { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); AskCore(ps); } DoReload(); }
            ps = RunsAsAsked();   // what the graph now runs: the ask above or the one applied live (CAD-3b10: no 2nd m_pending read)
            if (PlanSettings now; live) { { std::lock_guard<std::mutex> lk(m_autoLock); now = m_pending; } if (!pm::SameAsk(now, ps)) m_settingsPending = true; }   // CAD-3b11a: an ask Auto made during the live apply (written before its flag, which the exchange above cleared) stays pending
            health.lastExcl = QpcMs(Qpc());
            NoteGraphChanged();
            continue;
        }
        else if (!m_over.Busy() && m_reloadWanted) {
            m_reloadWanted = false;
            CpStage(kCpReload);
            if (!live) DoReload();   // forced: no live path; else DrainBeforeReload tried it
            health.lastExcl = QpcMs(Qpc());
            continue;
        }
        PushCoreFrame fr[8]; uint32_t n = 0;
        int pr = PUSHCORE_OK;
        PushCore* src = nullptr;   // fast start: the quick graph first, until it delivered its last frame (handover)
        const bool simulatedStop = m_cfg.simulateNoOutputSec > 0 && QpcMs(Qpc() - m_activeQpc) >= m_cfg.simulateNoOutputSec * 1000.0;
        if (!simulatedStop) {
            CpStage(kCpPollLock);
            const int64_t qP0 = Qpc();
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            CpStage(kCpPoll);
            const int64_t qP1 = m_cpStageQpc.load(std::memory_order_relaxed);
            SwapDrainOld();   // P260: the swap's old graph sends out what its held-frame route still queues
            const int64_t qP2 = Qpc();
            src = m_over.Source(m_core);
            if (src) pr = m_api->poll(src, fr, sizeof fr[0], 8, &n, 0);
            if (!n && src && src == m_core && !m_rests) {   // everything that went in may be out: it is asked once behind the last picture, else with the copy
                const bool out = lastReal == m_lastSubmitPts && std::exchange(restAsked, m_lastSubmitPts) != m_lastSubmitPts;
                if (PicturesInside(out ? 0 : kToldMs) == 0) Rests(true);
            }
            if (n && src == m_core) SyncRunningInfo();   // m_oi is the current core's: a failed curve pass reaches the side data too
            if (const int64_t qP3 = Qpc(); QpcMs(qP3 - qP0) > StallLogMs())
                Log(std::format("P419 copier: slow poll step {:.1f} ms (core lock wait {:.1f}, SwapDrainOld {:.1f}, pushcore_poll {:.1f}), {} frame(s)",
                    QpcMs(qP3 - qP0), QpcMs(qP1 - qP0), QpcMs(qP2 - qP1), QpcMs(qP3 - qP2), n));
        }
        if (pr == PUSHCORE_DEVICE_LOST) { DeviceLost(1, "pushcore_poll"); continue; }
        using pm::reload::OutStep;
        OutStep hv;
        if (pr != PUSHCORE_OK && LeaveStanding()) continue;
        {   // the verdict is acted on here only
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            const pm::reload::HealthStep v = Verdict(health, m_lastSubmitPts);
            hv = v.out;
            if (v.open == pm::reload::OpenStep::Abandon) AbandonSwap("the new graph did not open within the bound", true);
            shows(hv, simulatedStop ? " (SimulateNoOutput)" : "");
            if (hv == OutStep::Rebuild) {
                for (uint32_t i = 0; i < n; i++) m_api->presented(src, fr[i].lease, nullptr);   // what this pass polled goes back first: with a picture out the core refuses a rebuild (PUSHCORE_BUSY)
                if (m_facts->old) RetireOld("no output"); SwapOff("no output");
            }
        }
        if (hv == OutStep::Rebuild) { DoReload(); health.lastExcl = QpcMs(Qpc()); continue; }
        if (hv == OutStep::GiveUp) {
            GiveUpGraph(L"PushMPC's engine stopped giving frames back: the source frames are shown");
            SetEvent(m_hLease);
            continue;
        }
        const OutFmt f = OutFmtNow();
        for (uint32_t i = 0; i < n; i++) {
            m_cpPts.store(fr[i].pts100ns, std::memory_order_relaxed); CpStage(kCpDiscard); if (fr[i].kind == PUSHCORE_FRAME_REAL) lastReal = fr[i].pts100ns;
            const int64_t qF0 = m_cpStageQpc.load(std::memory_order_relaxed);
            {
                // a new graph's own output for the handover frame, and what was shown as source: presented without delivery
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (src != m_core && src != m_facts->old) break;
                if (m_over.Drops(m_core, src, fr[i].pts100ns) || fr[i].pts100ns <= m_shownUpTo) {
                    m_api->presented(src, fr[i].lease, nullptr); SetEvent(m_hLease);
                    if (health.Fresh(fr[i].pts100ns, m_shownUpTo, m_atpf)) m_lastCoreOutQpc = Qpc();
                    if (m_over.Last(src, fr[i])) RetireOld("its last frame shown as source");
                    continue;
                }
            }
            CpStage(kCpGetFree); const int64_t qF1 = m_cpStageQpc.load(std::memory_order_relaxed);
            CD3D11Sample* s = GetFree(f, false);
            CpStage(kCpDrawLock); const int64_t qF2 = m_cpStageQpc.load(std::memory_order_relaxed);
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (src != m_core && src != m_facts->old) { if (s) s->Release(); break; }
            if (!s) { m_api->presented(src, fr[i].lease, nullptr); if (m_over.Last(src, fr[i])) RetireOld("its last frame dropped"); continue; }
            CpStage(kCpFence); const int64_t qF3 = m_cpStageQpc.load(std::memory_order_relaxed);
            m_ctx4->Wait(fr[i].readyFence, fr[i].readyValue);
            CpStage(kCpDraw); const int64_t qF4 = m_cpStageQpc.load(std::memory_order_relaxed);
            const bool hdrIn = fr[i].texture && [&] { D3D11_TEXTURE2D_DESC d; fr[i].texture->GetDesc(&d); return d.Format == DXGI_FORMAT_R10G10B10A2_UNORM; }();
            if (s->fmt.fmt == Fmt::Y410 || s->fmt.fmt == Fmt::Y416) {
                if (!hdrIn && !m_warnedSdrIntoY410) { m_warnedSdrIntoY410 = true; Log("pushcore output is SDR in an HDR10 connection: converted to PQ BT.2020 (SDR white 203 cd/m2)"); }
                ItmLimit(SrvFor(fr[i].texture), s, fr[i].kind == PUSHCORE_FRAME_REAL, hdrIn);
                ConvBegin(false);
                Dispatch(def.Get(), s, s->fmt.fmt == Fmt::Y416 ? m_csRgb2Y416.Get() : m_csRgb2Y410.Get(), SrvFor(fr[i].texture), nullptr, !hdrIn, false);
                ConvEnd();
            } else if (s->fmt.fmt == Fmt::P010H) {
                ItmLimit(SrvFor(fr[i].texture), s, fr[i].kind == PUSHCORE_FRAME_REAL, hdrIn);
                ConvBegin(false);
                DispatchP010(def.Get(), s, m_scrCopier, true, SrvFor(fr[i].texture), nullptr, !hdrIn, false);
                ConvEnd();
            } else {
                // the cost study (PUSHMPC_STAGE_TIMING=1, as pushcore's stage cost line): the SDR draw timed too (D3D11
                // timestamps, 4 in flight; the "SDR output conversion" log line); untimed otherwise, as before
                static const bool timeSdr = [] { const char* e = pm_env("PUSHMPC_STAGE_TIMING"); return e && e[0] == '1' && !e[1]; }();
                if (timeSdr) ConvBegin(true);
                Draw(def.Get(), s, m_psRgb.Get(), SrvFor(fr[i].texture), nullptr);
                if (timeSdr) ConvEnd();
            }
            CpStage(kCpPresented); const int64_t qF5 = m_cpStageQpc.load(std::memory_order_relaxed);
            m_api->presented(src, fr[i].lease, m_ctx.Get());
            CpStage(kCpReady); const int64_t qF6 = m_cpStageQpc.load(std::memory_order_relaxed);
            SetEvent(m_hLease);
            {
                // Side data per output frame: a real frame takes its own source frame's; a generated frame takes that of
                // the real frame before it (the pair's earlier source frame: the latest source pts <= its pts). HDR10+
                // and Dolby Vision RPU are per source frame, so a generated frame between two scenes keeps the earlier
                // scene's metadata, as its pixels mostly do until the midpoint.
                std::lock_guard<std::mutex> sl(m_sideLock);
                auto st = m_sideByPts.upper_bound(fr[i].pts100ns);
                const bool hasSrc = st != m_sideByPts.begin();
                const REFERENCE_TIME srcPts = hasSrc ? std::prev(st)->first : 0;
                if (hasSrc) s->side = std::prev(st)->second; else s->side = m_hdrSide;
                FixHdrMin(s->side);
                if (m_hlgOut.load() && !s->side.m.count(IID_MediaSideDataHDR)) SetHdr10Side(s->side, 1, 1000.0, kHlgMinNits, 1000, 0);   // HLG: the BT.2100 reference display
                if (m_sceneCll.load()) SceneMaxCll(s->side);   // reads Dolby Vision L1 before a strip below
                const pm::OutputSide rule = pm::OutputSideRule(m_dvP5 ? pm::DvIn::P5 : pm::DvIn::NotP5, m_hlgOut.load(), m_oi.hdrOutput && m_oi.hdrMetaRewritten, VisionNow().On());
                ApplyOutputSide(s->side, rule, m_oi);   // m_oi: current per its generation (SyncOutputInfo)
                if (!hdrIn && m_itmOn.load() && IsHdrFmt(s->fmt.fmt)) {   // SDR shown as HDR10: the curve's static metadata
                    std::lock_guard<std::mutex> il(m_itmLock);
                    for (const auto& kv : m_itmSide.m) s->side.m[kv.first] = kv.second;
                }
                if (FILE* tf = pm::SideTraceFile()) pm::TraceSide(tf, fr[i].kind == PUSHCORE_FRAME_REAL ? "real" : "gen", fr[i].pts100ns, hasSrc ? &srcPts : nullptr, s->side.m);
            }
            uint32_t pk = 0; const REFERENCE_TIME srcStep = PairStep(fr[i].pts100ns, fr[i].kind == PUSHCORE_FRAME_REAL ? 0 : 1, pk);
            const uint32_t mult = pk ? pk : std::max<uint32_t>(1, m_facts->mult);   // CAD-4b: the item's own pair k; none (part A) -> m_facts->mult
            ReadyItem it{ s, fr[i].pts100ns, fr[i].pts100ns + srcStep / mult, fr[i].kind == PUSHCORE_FRAME_REAL ? 0 : 1, fr[i].sourceIndex, m_flushGen.load(), Qpc() };
            PushReady(it);
            if (const int64_t qF7 = Qpc(); QpcMs(qF7 - qF0) > StallLogMs())
                Log(std::format("P419 copier: frame pts {:.3f} ms body {:.1f} ms (discard check {:.1f}, GetFree {:.1f}, core lock wait {:.1f}, ctx Wait {:.1f}, draw {:.1f}, presented {:.1f}, side+PushReady {:.1f})",
                    fr[i].pts100ns / 1e4, QpcMs(qF7 - qF0), QpcMs(qF1 - qF0), QpcMs(qF2 - qF1), QpcMs(qF3 - qF2), QpcMs(qF4 - qF3), QpcMs(qF5 - qF4), QpcMs(qF6 - qF5), QpcMs(qF7 - qF6)));
            copied++;
            if (health.Fresh(fr[i].pts100ns, m_shownUpTo, m_atpf)) m_lastCoreOutQpc = Qpc();
            if (m_over.Last(src, fr[i])) RetireOld("after its last frame");
        }
        if (n == 0 && src) {
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (src == m_facts->old) {
                PushCoreStats st = { sizeof(st) };
                if (m_api->stats(src, &st) == PUSHCORE_OK && st.pendingFrames == 0) RetireOld("drained");
            }
        }
        if (n == 0) {
            if (m_eos) {
                PushCoreStats st = { sizeof(st) };
                { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core) m_api->stats(m_core, &st); }
                if (st.pendingFrames == 0) { EndsHere(); Log("EOS: pushcore drained"); }
            }
            CpStage(kCpIdle);
            WaitForSingleObject(m_hSubmit, m_rests && !m_over.Busy() ? DWORD(kRestMs) : 1);
        }
        if (QpcMs(Qpc() - lastStats) >= 1000.0) {
            CpStage(kCpStats);
            lastStats = Qpc();
            {
                bool retired = false; { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); retired = m_retired != nullptr || m_parkedQuick.Has(); }
                if (retired && VideoMemoryShort()) { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); CloseRetired("video memory is needed"); }
            }
            pm::CoreAccount::Batch g;
            {
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (m_core) { m_notes->Give(*m_api, m_core); pm::CoreAccount::Take(*m_api, m_core, g); }
            }
            const bool log = g.n && LogInto(m_gpuCsv, L"\\filter-gpu-", "sourceFrameId,colorMs,srMs,fgBatchMs,fg1Ms,graphMs\n");
            for (uint32_t i = 0; i < g.n && log; i++) pm::Print(m_gpuCsv, "%llu,%.3f,%.3f,%.3f,%.3f,%.3f\n", g.t[i].sourceFrameId, g.t[i].colorMs, g.t[i].srMs, g.t[i].fgBatchMs, g.t[i].fg1Ms, g.t[i].graphMs);
            {
                std::lock_guard<std::mutex> lk(m_autoLock);
                const int lvl = [&] { const pm::LadderWord lw = LadNow(); return pm::LadderWanted(lw.pos.level, lw.pos.rung2On); }();   // P497: fast-model (rung 2) timings tagged 3, never learned as the normal model's cost
                m_film.account.Keep(g, lvl, Qpc());
            }
            if (m_gpuCsv) fflush(m_gpuCsv);
        }
    }
    timeEndPeriod(1);
}

// waits until stream time reaches `due` (high-resolution timer, last 0.3 ms spun); false = state changed / flushed
bool CPushMpcFilter::WaitUntil(REFERENCE_TIME due, uint32_t gen)
{
    for (;;) {
        if (m_quit || m_flushing || m_stopReq || gen != m_flushGen) return false;
        REFERENCE_TIME now = 0;
        if (!StreamNow(now)) return false; // not running any more
        const REFERENCE_TIME wait = due - now;
        if (wait <= 0) return true;
        if (wait > kTimerFrom) {
            LARGE_INTEGER li;
            li.QuadPart = -std::min<REFERENCE_TIME>(wait - kTimerLead, kTimerMost);
            SetWaitableTimer(m_hTimer, &li, 0, nullptr, nullptr, FALSE);
            HANDLE hs[2] = { m_hTimer, m_hWake };
            WaitForMultipleObjects(2, hs, FALSE, kTimerGuardMs);
        } else {
            YieldProcessor();
        }
    }
}

void CPushMpcFilter::DelivererLoop()
{
    timeBeginPeriod(1);
    DWORD task = 0;
    HANDLE hAvrt = AvSetMmThreadCharacteristicsW(L"Playback", &task);
    if (hAvrt) AvSetMmThreadPriority(hAvrt, AVRT_PRIORITY_HIGH); else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    REFERENCE_TIME lead = REFERENCE_TIME(LeadUs()) * 10;
    Log(std::format("deliverer started (MMCSS {}), Deliver lead {} us ({:.3f} Hz)", hAvrt ? "Playback/high" : "unavailable", lead / 10, m_leadHz.load()));
    Log(std::format("FG admission: held-on-time exemption {} (P374; both late counts are logged)", HoldExempt() ? "ON (default)" : "OFF (PUSHMPC_TEST_HOLD_EXEMPT=0: the old rule decides)"));
    if (TestLateK()) Log(std::format("TEST ONLY PUSHMPC_TEST_LATE_K: every generated frame at {}x or more is counted late [CAD-15]", TestLateK()));
    if (const pm::LateLoadCfg& ll = LateLoad(); ll.on)
        Log(std::format("TEST ONLY PUSHMPC_TEST_LATE_LOAD: {} % of generated frames counted late from +{:.0f} s for {:.0f} s after the first delivered frame{} [P504]",
            ll.pct, ll.startMs / 1000.0, ll.durMs / 1000.0, ll.persist ? " (persist: every rung)" : " (not on rung 2)"));
    // P370 (log-only): the renderer's own drawn / dropped counts (IQualProp of the downstream filter), once per second and at
    // each swap, FG level change or held-frame route arm / disarm; queried fresh each time and released at once, never cached
    struct QpSnap { int drawn = -1, dropped = -1; uint64_t delGen = 0, dropGen = 0, raw = 0, held = 0; };
    QpSnap qpLast;
    int64_t qpQpc = 0; uint32_t qpSwap = m_trSwapId.load(); int qpLevel = m_fgLevel.load(); bool qpFailLogged = false;
    pm::ProbeTotals probeRun; bool probeRan = m_probeHeld;   // OSD-M7g: the present probe over this run, one log line at its end (support + the hide-rule fractions)
    IBaseFilter* vrIdOf = nullptr; pm::mpcvr::Identity vrId;   // the renderer's module + version, read again only when the renderer changes
    auto qualPoll = [&](const char* why) {
        ComPtr<IBaseFilter> d = m_down;
        ComPtr<IQualProp> qp;
        int drawn = -1, dropped = -1;
        if (ComPtr<IBasicVideo> bv; d && SUCCEEDED(d.As(&bv))) { long l = 0, t = 0, w = 0, h = 0; m_osdSide.dest = SUCCEEDED(bv->GetDestinationPosition(&l, &t, &w, &h)) && w > 0 && h > 0 ? (unsigned long long)w << 32 | unsigned(h) : 0; }   // OSD-M7d: the Video row's scaling
        if (d.Get() != vrIdOf) { vrIdOf = d.Get(); vrId = pm::mpcvr::Identify(d.Get()); }   // OSD-M7e: MPC-VR's tone map as it runs (the Picture row)
        { ComPtr<IVideoRenderer> vr; m_osdSide.vrToneMap = d && SUCCEEDED(d.As(&vr)) ? pm::mpcvr::HdrToneMapNow<Settings_t>(vr, vrId) : 0; }
        OAHWND own = 0;   // OSD-T3: the renderer's present timing on the Stats view only (its chain presents into the owner window or a child)
        const bool stats = m_appliedSettings.Read(pm::OsdLookOf).stats;   // S37: taken and given back with the settings in play (pm::ProbeFollow)
        if (ComPtr<IVideoWindow> vw; stats && d && SUCCEEDED(d.As(&vw))) vw->get_Owner(&own);
        if (const pm::ProbeStep st = pm::ProbeFollow(stats, own != 0, m_probeHeld); st != pm::ProbeStep::None) {
            m_probeHeld = st == pm::ProbeStep::Hold; probeRan = probeRan || m_probeHeld;
            if (m_probeHeld) pm::PresentProbe::Hold(); else pm::PresentProbe::Release();
        }
        if (m_probeHeld) probeRun.Add(pm::PresentProbe::Poll(HWND(own), m_leadHz));
        if (!d || FAILED(d->QueryInterface(IID_IQualProp, reinterpret_cast<void**>(qp.GetAddressOf()))) || !qp || FAILED(qp->get_FramesDrawn(&drawn)) || FAILED(qp->get_FramesDroppedInRenderer(&dropped))) {
            if (!qpFailLogged) { qpFailLogged = true; Log("renderer IQualProp: not available on the downstream filter (log-only poll off for now)"); }
            return;
        }
        m_rdrDrawn = drawn; m_rdrDropped = dropped;
        const bool reset = qpLast.drawn >= 0 && (drawn < qpLast.drawn || dropped < qpLast.dropped);
        Log(std::format("renderer IQualProp ({}) at qpc {:.3f} ms: drawn {} (+{}), dropped in renderer {} (+{}){}; this filter since the last read: generated delivered +{}, dropped late +{}, late by the old stamp +{}, held on time +{} (exemption {})",
            why, QpcMs(Qpc()), drawn, qpLast.drawn >= 0 && !reset ? drawn - qpLast.drawn : 0, dropped, qpLast.dropped >= 0 && !reset ? dropped - qpLast.dropped : 0,
            reset ? " [renderer counters reset]" : "", m_delGen - qpLast.delGen, m_dropGen - qpLast.dropGen, m_lateDeliveredRaw - qpLast.raw, m_heldOnTime - qpLast.held,
            HoldExempt() ? "on" : "off (old rule)"));
        qpLast = { drawn, dropped, m_delGen, m_dropGen, m_lateDeliveredRaw, m_heldOnTime };
    };
    int64_t statQpc = Qpc(), prerollQpc = 0;
    pm_pacing_run paceRun{};              // m04: this run's pacing records, one log line at its end
    uint64_t statCalls = pm::BoundedCore::Calls(), statDelivered = m_delivered; // the counters live across Stop/Run (thread restarts)
    // The item being delivered is owned by this thread (taken off the queue at once), so a flush or stop that clears
    // the queue never touches it; it is dropped here when its flush generation is stale.
    ReadyItem it;
    bool have = false;
    size_t depth = 0;
    while (!m_quit) {
        AdmissionTick();
        if (const int64_t sq = m_cpStageQpc.load(std::memory_order_relaxed); sq && m_threadsRunning && !m_flushing) {   // P419 (log-only, atomics)
            const double age = QpcMs(Qpc() - sq);
            if (age > kCopierStuckMs && !m_cpStuckLogged) { m_cpStuckLogged = true; Log(std::format("P419 copier stuck: {}; ready queue {}", CopierWhere(), ReadySize())); }
            else if (age < 10.0 && m_cpStuckLogged) { m_cpStuckLogged = false; Log(std::format("P419 copier moving again (stage {})", m_cpStage.load())); }
        }
        {   // P370: log-only renderer counters (outside every lock of this filter)
            const uint32_t sw = m_trSwapId.load(); const int lv = m_fgLevel.load(); const bool req = m_qpPollReq.exchange(false);
            const char* why = sw != qpSwap ? "swap" : lv != qpLevel ? "FG level change" : req ? "route arm/disarm" : QpcMs(Qpc() - qpQpc) >= 1000.0 ? "1 s" : nullptr;
            if (why) { qpSwap = sw; qpLevel = lv; qpQpc = Qpc(); qualPoll(why); }
        }
        if (QpcMs(Qpc() - statQpc) >= 10000.0) {
            const double el = QpcMs(Qpc() - statQpc);
            const uint64_t d = m_delivered - statDelivered;
            PushCoreStats st = { sizeof(st) };
            if (const Copy c = Told(); c.ok && !m_faulted) st = c.st;   // the delivery thread never waits for pushcore (F-T1: a stuck reload held its lock and froze the picture)
            const int64_t qn = m_qN.exchange(0), ql = m_qLateSum.exchange(0);
            const auto median = [&](double PushCoreGpuTiming::* ms) { std::lock_guard<std::mutex> lk(m_autoLock); return m_film.account.Last(ms, kRecentTimings); };
            Log(std::format("stats: {:.2f} fps delivered over {:.1f} s; delivered real {} gen {} source {}; dropped late gen {} real {}; delivered late {}; "
                "skipped late source {}; FG level {} (pairs full {} reduced {} none {}); MPC-VR quality: mean lateness vs its -8 ms target {:.2f} ms over {} samples; "
                "upload {:.2f} ms/frame, submit {:.2f} ms/frame; GPU VSR {:.2f} ms VFG {:.2f} ms (medians); deband {}; pushcore leasesOut {} pending {}; ready {}; {:.0f} calls into pushcore a second",
                d * 1000.0 / el, el / 1000.0, m_delReal.load(), m_delGen.load(), m_delSrc.load(), m_dropGen.load(), m_dropReal.load(), m_lateDelivered.load(), m_skippedIngest.load(), m_fgLevel.load(), st.fgFull, st.fgReduced, st.fgSkipped,
                qn ? double(ql) / qn / 1e4 : 0.0, qn, m_uploads ? m_uploadMs / m_uploads : 0.0, st.submitted ? m_submitMs / st.submitted : 0.0, median(&PushCoreGpuTiming::srMs), median(&PushCoreGpuTiming::fgBatchMs),
                st.debandActive ? std::format("{:.3f} ms (D3D11 timestamps, median)", st.debandMs) : std::string("off"), st.leasesOut, st.pendingFrames, ReadySize(), (pm::BoundedCore::Calls() - statCalls) * 1000.0 / el));

            statQpc = Qpc(); statDelivered = m_delivered; statCalls = pm::BoundedCore::Calls();
            if (m_csv) fflush(m_csv);
        }
        if (!have) {
            std::unique_lock<std::mutex> lk(m_readyLock);
            m_readyCv.wait_for(lk, std::chrono::milliseconds(kPollMs), [&] { return m_quit.load() || !m_ready.empty(); });
            if (m_quit || m_ready.empty()) continue;
            it = m_ready.front();
            m_ready.pop_front();
            depth = m_ready.size() + 1;
            have = true;
        }
        auto drop = [&] { if (it.sample) it.sample->Release(); it = {}; have = false; };
        if (it.gen != m_flushGen || m_flushing || m_stopReq) { drop(); if (m_flushing || m_stopReq) WaitForSingleObject(m_hWake, 2); continue; }
        // Frame step. MPC-HC steps with IVideoFrameStep on the graph; the graph manager hands the step to the video
        // renderer (stock MPC-VR implements AM_KSPROPSETID_FrameStep: it runs the graph, shows ONE sample, sends
        // EC_STEP_COMPLETE). The filter is not told; it would step one output frame (a generated one 3 times in 4).
        // So after a pause from playing (step mode), generated frames are not delivered: what MPC-VR gets next, and
        // shows on a step, is the next real frame. Step mode ends once playback has run for 300 ms (a step runs the
        // graph for one frame only); the cost is ~300 ms of real frames only after a resume.
        if (m_stepMode) {
            if (m_State == State_Running && QpcMs(Qpc() - m_resumedQpc) > kStepModeEndMs) {
                m_stepMode = false;
                Log(std::format("frame step mode off (playing again); {} generated frames skipped while paused/stepping", m_stepSkips));
            } else if (it.kind == 1) {
                m_stepSkips++;
                drop();
                continue;
            }
        }
        if (it.kind == ReadyItem::kEos) {
            have = false;
            Log("delivering EndOfStream");
            m_pOutput->DeliverEndOfStream();
            continue;
        }
        REFERENCE_TIME now = 0;
        REFERENCE_TIME itStep = 0; uint32_t itK = 0;   // P71: the item's pair step (CAD-4b: and its k), read before the precise wait (PairStep takes m_sideLock)
        if (!StreamNow(now)) {
            // paused/prerolling: the first frame after the start or a flush completes the pause (MPC-VR's Ready);
            // after a seek it waits until the first pair is ready (PushMPC M2c preroll lead, at most 400 ms)
            if (!m_needPreroll) { WaitForSingleObject(m_hWake, kPollMs); continue; }
            if (it.kind == 1) { drop(); continue; } // a generated frame is never the preroll frame
            if (m_cfg.preroll && m_facts->mode == Mode::Active && it.kind == 0 && m_State == State_Paused) {
                if (!prerollQpc) prerollQpc = Qpc();
                size_t reals = 1;
                { std::lock_guard<std::mutex> lk(m_readyLock); for (auto& r : m_ready) if (r.kind == 0) reals++; }
                if (reals < 2 && QpcMs(Qpc() - prerollQpc) < kPrerollMostMs) { WaitForSingleObject(m_hWake, 2); continue; }
                Log(std::format("preroll: first frame delivered {:.0f} ms after it was ready ({})", QpcMs(Qpc() - prerollQpc), reals >= 2 ? "first pair ready" : "timeout"));
            }
            prerollQpc = 0;
        } else {
            prerollQpc = 0;
            // Stock MPC-VR renders a sample at once when it is due within 8 ms, then sleeps (whole ms, under its locks)
            // until half a refresh period before the frame's time and presents. Delivering at that point makes it
            // present at once: this thread's high-resolution wait sets the present time, MPC-VR's locks are held only
            // for the draw and Present, and the wait between frames is here, where Stop/flush/pause wake it.
            if (const REFERENCE_TIME now10 = REFERENCE_TIME(LeadUs()) * 10; now10 != lead) {   // P71: the display or its refresh changed
                Log(std::format("Deliver lead {} us -> {} us (the window's display: {:.3f} Hz)", lead / 10, now10 / 10, m_leadHz.load()));
                lead = now10;
            }
            itStep = PairStep(it.start, it.kind, itK);
            if (!WaitUntil(it.start - lead, it.gen)) continue; // state change: re-evaluate the same item
            StreamNow(now);
            const uint32_t mult = itK ? itK : std::max<uint32_t>(1, m_facts->mult);
            const REFERENCE_TIME srcStep = itStep;
            const REFERENCE_TIME late = now - it.start;
            const bool lateGen = it.kind == 1 && pm::measure::LateGenerated(late, srcStep, mult);
            const bool lateReal = it.kind != 1 && pm::measure::LateReal(late, srcStep) && ReadySize() > 0 && !m_stepMode;
            if (lateGen || lateReal) {
                (lateGen ? m_dropGen : m_dropReal)++;
                if (LogInto(m_csv, kFramesCsv, kFramesHead)) pm::Print(m_csv, "%.3f,0,%.3f,%d,%llu,%.3f,%zu,%.3f,1,%d,%.3f,nan\n", QpcMs(Qpc()), it.start / 1e4, it.kind, it.src, late / 1e4, depth, QpcMs(Qpc() - it.copiedQpc), m_fgLevel.load(), late / 1e4);
                drop();
                continue;
            }
            // The graph manager pauses the renderer before this filter. A sample delivered into the paused renderer is
            // shown at once and then held, and a frame step shows that held sample again: so nothing is delivered while
            // MPC-VR is not running (step mode starts here), and the next sample it gets is the next real frame.
            if (m_down) {
                FILTER_STATE ds = State_Running;
                m_down->GetState(0, &ds);
                if (ds != State_Running) {
                    if (!m_stepMode) { m_stepMode = true; m_stepSkips = 0; Log("renderer paused before this filter: step mode"); }
                    WaitForSingleObject(m_hWake, 2);
                    continue;
                }
            }
        }
        have = false;
        m_needPreroll = false;
        // the output type follows the sample: a format/size change goes on this sample (MPC-VR re-inits for it)
        CMediaType changed;
        const bool change = it.sample->fmt != m_deliveredFmt;
        if (change) {
            BuildMediaType(it.sample->fmt, &changed);
            it.sample->SetMediaType(&changed);
            Log(std::format("delivering a media type change: {} -> {}", m_deliveredFmt.Str(), it.sample->fmt.Str()));
        }
        REFERENCE_TIME st = it.start, sp = it.stop;
        {
            // the sample lasts until the next one (held-frame re-timing spaces outputs 2-4 grid steps apart in a held span)
            std::lock_guard<std::mutex> lk(m_readyLock);
            if (!m_ready.empty() && m_ready.front().gen == it.gen && m_ready.front().kind != ReadyItem::kEos && m_ready.front().start > st && m_ready.front().start - st < 10000000)
                sp = m_ready.front().start;
        }
        // on the renderer's clock. Behind a hole it is due there now, its wait is over: a clock that stands for the sound would not come to a later time
        REFERENCE_TIME before = 0, clock = 0;
        const bool haveBefore = StreamNow(before, &clock);   // P370: fresh stamp at the hand-over (the preroll branch has no `now`)
        if (haveBefore && clock > before) {
            const bool sound = [&] { std::lock_guard<std::mutex> lk(m_catchLock); return m_catchUp.ForSound(); }();
            const REFERENCE_TIME by = sound ? clock - st : clock - before; st += by; sp += by;
        }
        it.sample->SetTime(&st, &sp);
        it.sample->SetSyncPoint(TRUE);
        it.sample->SetDiscontinuity(m_discNext.exchange(false) ? TRUE : FALSE);
        it.sample->SetPreroll(FALSE);
        it.sample->SetActualDataLength(0);
        const int64_t q0 = Qpc();
        // m04: the frame's one pacing record (logic/measure/pacing.h), on QPC; the due time is placed there through the hand-off moment
        const auto ticks = [](int64_t qpc) { return int64_t(QpcMs(qpc) * 1e4); };
        paceRun.since = ticks(m_osdResumeQpc.load());
        const pm_pacing pace = pm_pacing_note(&paceRun, { .due = haveBefore ? ticks(q0) + (it.start - before) : 0, .ready = ticks(it.copiedQpc), .handoff = ticks(q0) });
        m_keeps.note(pace, it.start);
        m_inDeliver = true;
        const HRESULT hr = m_pOutput->Deliver(it.sample);
        m_inDeliver = false;
        const int64_t q1 = Qpc();
        // P282 (A5, diagnostics only): an MPC-VR Deliver call over 8 ms, one line each (at most 20 per swap trace span,
        // at most one per second outside it); qpc in ms as the frame CSV's first column
        if (QpcMs(q1 - q0) > 8.0) {
            const uint32_t sid = m_trSwapId.load(); const bool sOpen = m_trSwapOpen.load(); const int64_t sEnd = m_trEndQpc.load();
            const bool span = sid != 0 && pm::SwapTraceSpan(sOpen, (sOpen || !sEnd) ? -1.0 : QpcMs(q1 - sEnd));
            if (span && m_dlvSlowSpanId != sid) { m_dlvSlowSpanId = sid; m_dlvSlowSpanLines = 0; }
            if (span ? m_dlvSlowSpanLines < kSlowSpanLines : QpcMs(q1 - m_dlvSlowLastQpc) >= 1000.0) {
                if (span) ++m_dlvSlowSpanLines; else m_dlvSlowLastQpc = q1;
                Log(std::format("Deliver blocked {:.1f} ms at qpc {:.3f} ms, frame {} (source {}), queue {}{}", QpcMs(q1 - q0), QpcMs(q0),
                    it.kind == 0 ? "real" : it.kind == 1 ? "generated" : "source", it.src, depth,
                    span ? pm::SwapSpanTag(m_trQuick.load(), QpcMs(q0 - m_trSwapQpc.load())) : std::string()));
            }
        }
        if (change && SUCCEEDED(hr)) {
            Out()->SetMt(changed);
            m_deliveredFmt = it.sample->fmt;
            Log(std::format("media type change accepted (Deliver {:.1f} ms)", QpcMs(q1 - q0)));
        }
        if (change) it.sample->SetMediaType(nullptr);
        it.sample->Release();
        m_delivered++;
        (it.kind == 0 ? m_delReal : it.kind == 1 ? m_delGen : m_delSrc)++;
        double lateMs = NAN;
        REFERENCE_TIME after = 0;
        if (StreamNow(after)) {
            lateMs = double(after - it.start) / 1e4;
            if (it.kind == 1) {
                // P374: the new count decides unless PUSHMPC_TEST_HOLD_EXEMPT=0; both counts are kept and logged
                uint32_t k = itK; const REFERENCE_TIME step = itStep > 0 ? itStep : PairStep(it.start, it.kind, k);
                const uint32_t mult = k ? k : std::max<uint32_t>(1, m_facts->mult);   // CAD-4b: k from the call that gave the step
                const double hz = m_leadHz.load();
                const int64_t refresh = hz > 1.0 ? int64_t(1e7 / hz) : 0;
                const int lvl = m_fgLevel.load(); const uint32_t genK = lvl >= 2 ? 1u : lvl == 1 ? 2u : mult;   // CAD-18: the frames generated at the level
                const bool forced = TestLateK() && genK >= TestLateK();   // CAD-15 TEST ONLY
                const bool oldLate = forced || pm::measure::LateGenerated(after - it.start, step, mult);
                const bool newLate = forced || (haveBefore ? pm::measure::AdmissionLateGenerated(before - it.start, after - it.start, step, mult, refresh) : oldLate);
                if (oldLate) m_lateDeliveredRaw++;
                if (oldLate && !newLate) m_heldOnTime++;
                if ((HoldExempt() && !m_heldNetOn.load(std::memory_order_relaxed)) ? newLate : oldLate) m_lateDelivered++;   // P376: the net counts held rows again
            }
        }
        { const uint32_t fi = m_ftN.load(std::memory_order_relaxed); m_ftQpc[fi % kFtRing].store(q0, std::memory_order_relaxed); m_ftN.store(fi + 1, std::memory_order_release); }
        // the status text's graphs. Target = the source pair step / multiplier (the last non-zero one; none yet = nothing said); a new file, a seek or a
        // resume begins them again (P903: its keys read before the resume's moment)
        if (itStep > 0) m_osdTargetMs = double(itStep) / 1e4 / double(std::max<uint32_t>(1, m_facts->mult));
        if (m_osdGraphKeys.Changed(m_osdFileSerial.load(std::memory_order_relaxed), it.gen, m_osdRunSerial.load())) m_live.box.Seek();
        if (m_osdTargetMs > 0.0 && !OsdGraphResetKeys::BeforeResume(q0, m_osdResumeQpc.load())) m_live.box.Fed(ticks(q0), m_osdTargetMs, it.kind == 1);
        m_osdQueue.store(int(depth), std::memory_order_relaxed);
        // P370: column 11 = late at the Deliver start, m04: column 12 = the slack (ms; nan = not known)
        if (LogInto(m_csv, kFramesCsv, kFramesHead)) pm::Print(m_csv, "%.3f,%.3f,%.3f,%d,%llu,%.3f,%zu,%.3f,0,%d,%.3f,%.3f\n", QpcMs(q0), QpcMs(q1 - q0), it.start / 1e4, it.kind, it.src, lateMs, depth, QpcMs(q0 - it.copiedQpc), m_fgLevel.load(),
            pm_pacing_late(pace), pm_pacing_slack(pace));
        if (m_csv && QpcMs(q1 - m_csvFlushQpc) > kCsvFlushMs) { fflush(m_csv); m_csvFlushQpc = q1; } // readable while paused/stepping
        if (FAILED(hr) && m_lastDeliverHr != hr) Log(std::format("Deliver -> 0x{:08X}", uint32_t(hr)));
        m_lastDeliverHr = hr;
        it = {};
    }
    if (have && it.sample) it.sample->Release();
    if (probeRan) Log(pm::ProbeSummary(probeRun));
    Log(pm::PacingText(paceRun));
    if (m_csv) fflush(m_csv);
    if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
    timeEndPeriod(1);
}
