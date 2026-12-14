// Delivery in the DirectShow route: the copier thread takes pushcore's frames and draws them into the output samples, the deliverer thread
// hands each one to the renderer at its time (the lead, the late rule, step mode, the preroll after a seek).
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/graph_life.h"
#include "logic/measure/pacing.h"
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
bool CPushMpcFilter::StreamNow(REFERENCE_TIME& t)
{
    if (m_State != State_Running || !m_pClock) return false;
    REFERENCE_TIME c = 0;
    if (FAILED(m_pClock->GetTime(&c))) return false;
    t = c - m_tStart;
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
void CPushMpcFilter::StartThreads()
{
    if (m_copier.joinable() || m_facts->mode == Mode::PassSys || m_facts->mode == Mode::None) return;
    if (!m_admCsv) {   // P455: the admission's per-window line, test builds and release alike (4 lines/s, no per-frame strings)
        m_admCsv = _wfsopen((LogDir() + std::format(L"\\filter-adm-{}.csv", GetCurrentProcessId())).c_str(), L"a", _SH_DENYWR);
        if (m_admCsv) fprintf(m_admCsv, "%s,%s\n", pm::kAdmCsvHeader, pm::kAdmRecTail);   // S2a: the record tail's columns too
    }
    if (!m_csv && m_cfg.frameLog) {
        const std::wstring s = Stamp();
        m_csv = _wfsopen((LogDir() + L"\\filter-frames-" + s + L".csv").c_str(), L"w", _SH_DENYWR);
        if (m_csv) fprintf(m_csv, "deliverQpcMs,deliverMs,ptsMs,kind,source,lateMs,queue,copyToDeliverMs,dropped,fgLevel,lateAtStartMs,slackMs\n");   // P370: column 11; m04: 12
        m_gpuCsv = _wfsopen((LogDir() + L"\\filter-gpu-" + s + L".csv").c_str(), L"w", _SH_DENYWR);
        if (m_gpuCsv) fprintf(m_gpuCsv, "sourceFrameId,colorMs,srMs,fgBatchMs,fg1Ms,graphMs\n");
    }
    m_threadsRunning = true;
    m_copier = std::thread([this] { CopierLoop(); });
    m_deliverer = std::thread([this] { DelivererLoop(); });
}
void CPushMpcFilter::StopThreads()
{
    m_quit = true;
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
void CPushMpcFilter::CopierLoop()
{
    timeBeginPeriod(1);
    ComPtr<ID3D11DeviceContext> def;
    m_device->CreateDeferredContext(0, &def);
    int64_t lastStats = Qpc();
    uint64_t copied = 0;
    pm::reload::CopierHealth health;   // output health: the copier's own inputs
    while (!m_quit) {
        CpStage(kCpTop);
        if (m_facts->mode != Mode::Active || m_State != State_Running || m_flushing || m_facts->reloading || m_faulted) health.lastExcl = QpcMs(Qpc());
        if (m_flushing) {
            const uint32_t gen = m_flushGen;
            DrainCore(false);
            m_drainQpc = 0;   // a seek ends a drain (pushcore_flush ends pushcore's side): the reload drains afresh
            m_copierAck = gen;
            WaitForSingleObject(m_hWake, 1);
            continue;
        }
        if (m_late && m_facts->mode == Mode::PassD3D && !m_stopReq) AdoptLate();
        if (m_facts->mode != Mode::Active || m_faulted) { m_drainQpc = 0; WaitForSingleObject(m_hSubmit, kPollMs); continue; }
        // a rebuild drains first (DrainBeforeReload): while pushcore's frames still come out the copier polls and
        // delivers them below, Receive waits (pushcore takes no new source frame), then the reload drops nothing
        const bool reloadAsked = !m_quickPhase && (m_settingsPending || m_reloadWanted);
        if (reloadAsked) CpStage(kCpReload);
        if (reloadAsked && !DrainBeforeReload()) { /* frames still inside pushcore: polled below */ }
        else if (!m_quickPhase && m_settingsPending.exchange(false)) {
            PlanSettings ps; const bool live = m_liveApplied.exchange(false);   // DrainBeforeReload asked and applied it live (drain or HoldsSwapRefused)
            if (!live) { { std::lock_guard<std::mutex> lk(m_autoLock); ps = m_pending; } { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); AskCore(ps); } DoReload(); }
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); m_runSettings = ps = live ? m_asked : ps; }   // what the graph now runs (CAD-3b10: live = the ask it applied, no 2nd m_pending read; a later swap puts it back)
            if (PlanSettings now; live) { { std::lock_guard<std::mutex> lk(m_autoLock); now = m_pending; } if (!pm::SameAsk(now, ps)) m_settingsPending = true; }   // CAD-3b11a: an ask Auto made during the live apply (written before its flag, which the exchange above cleared) stays pending
            health.lastExcl = QpcMs(Qpc());
            { std::lock_guard<std::mutex> lk(m_autoLock); m_autoTimings.clear(); m_graphGen++; m_graphQpc = Qpc(); }
            continue;
        }
        else if (!m_quickPhase && m_reloadWanted) {
            m_reloadWanted = false;
            CpStage(kCpReload);
            if (!m_liveApplied.exchange(false)) DoReload();   // forced: no live path; else DrainBeforeReload tried it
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
            src = m_facts->old ? m_facts->old : m_core;
            if (src) pr = m_api->poll(src, fr, 8, &n, 0);
            if (n && src == m_core) SyncOutputInfo(m_api, src, m_oi, Log);   // m_oi is the current core's: a failed curve pass reaches the side data too
            if (const int64_t qP3 = Qpc(); QpcMs(qP3 - qP0) > StallLogMs())
                Log(std::format("P419 copier: slow poll step {:.1f} ms (core lock wait {:.1f}, SwapDrainOld {:.1f}, pushcore_poll {:.1f}), {} frame(s)",
                    QpcMs(qP3 - qP0), QpcMs(qP1 - qP0), QpcMs(qP2 - qP1), QpcMs(qP3 - qP2), n));
        }
        if (pr == PUSHCORE_DEVICE_LOST) { DeviceLost(1, "pushcore_poll"); continue; }
        using pm::reload::OutStep;
        OutStep hv;
        {   // output health: the ONE verdict (pm::reload::Health), evaluated and acted on here only; every input has one writer
            const int64_t lo = m_lastCoreOutQpc, fi = m_firstInQpc; const double now = QpcMs(Qpc()); const bool held = m_held;
            const bool excl = m_facts->mode != Mode::Active || m_State != State_Running || m_flushing || m_facts->reloading || m_faulted; bool openRunning = false;
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (m_swapJob) { std::lock_guard<std::mutex> jl(m_swapJob->lock); openRunning = !m_swapJob->done; }
            const pm::reload::HealthStep v = health.Step(now, lo, lo ? QpcMs(lo) : -1, fi ? QpcMs(fi) : -1, held, excl, openRunning, QpcMs(m_swapQpc), m_lastSubmitPts, TestStuckOpen() == 2);
            hv = v.out;
            if (v.open == pm::reload::OpenStep::Abandon) AbandonSwap("the new graph did not open within the bound", true);
            if (m_health.exchange(uint8_t(hv)) != uint8_t(hv)) Log(std::format("output health: {}{}", pm::reload::OutName(hv), simulatedStop ? " (SimulateNoOutput)" : ""));
            if (hv == OutStep::Rebuild) { if (m_facts->old) RetireOld("no output"); AbandonSwap("no output", false); SwapEnd(); m_quickPhase = false; }
        }
        if (hv == OutStep::Rebuild) { DoReload(); health.lastExcl = QpcMs(Qpc()); continue; }
        if (hv == OutStep::GiveUp) {
            m_faulted = true;
            Fallback(L"PushFPS stopped giving frames back: the source frames are shown");
            {
                // the stuck instance closes on its own thread now: the player's stop never waits for it
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (m_facts->old) CloseAsync(m_api, TakeOld(), "the quick graph (no output)");
                if (m_core) { CloseAsync(m_api, m_core, "pushcore (no output)"); m_core = nullptr; }
                AbandonSwap("no output", false); SwapEnd();
                m_quickPhase = false;
            }
            SetEvent(m_hLease);
            continue;
        }
        OutFmt f;
        { std::lock_guard<std::mutex> lk(m_fmtLock); f = m_outFmt; }
        for (uint32_t i = 0; i < n; i++) {
            m_cpPts.store(fr[i].pts100ns, std::memory_order_relaxed); CpStage(kCpDiscard);
            const int64_t qF0 = m_cpStageQpc.load(std::memory_order_relaxed);
            {
                // fast start: the full graph's own output for the handover frame (and anything before it) is dropped
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (src != m_core && src != m_facts->old) break;
                if (pm::reload::DropOutput(fr[i].pts100ns, src == m_core, m_discardUpTo, m_shownUpTo)) {
                    m_api->presented(src, fr[i].lease, nullptr); SetEvent(m_hLease);
                    if (health.Fresh(fr[i].pts100ns, m_shownUpTo, m_atpf)) m_lastCoreOutQpc = Qpc();
                    if (src == m_facts->old && fr[i].kind == PUSHCORE_FRAME_REAL && fr[i].pts100ns >= m_handoverPts) RetireOld("its last frame shown as source");
                    continue;
                }
            }
            CpStage(kCpGetFree); const int64_t qF1 = m_cpStageQpc.load(std::memory_order_relaxed);
            CD3D11Sample* s = GetFree(f, false);
            CpStage(kCpDrawLock); const int64_t qF2 = m_cpStageQpc.load(std::memory_order_relaxed);
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (src != m_core && src != m_facts->old) { if (s) s->Release(); break; }
            if (!s) { m_api->presented(src, fr[i].lease, nullptr); if (src == m_facts->old && fr[i].kind == PUSHCORE_FRAME_REAL && fr[i].pts100ns >= m_handoverPts) RetireOld("its last frame dropped"); continue; }
            CpStage(kCpFence); const int64_t qF3 = m_cpStageQpc.load(std::memory_order_relaxed);
            m_ctx4->Wait(fr[i].readyFence, fr[i].readyValue);
            CpStage(kCpDraw); const int64_t qF4 = m_cpStageQpc.load(std::memory_order_relaxed);
            const bool hdrIn = fr[i].texture && [&] { D3D11_TEXTURE2D_DESC d; fr[i].texture->GetDesc(&d); return d.Format == DXGI_FORMAT_R10G10B10A2_UNORM; }();
            if (s->fmt.fmt == Fmt::Y410 || s->fmt.fmt == Fmt::Y416) {
                if (!hdrIn && !m_warnedSdrIntoY410) { m_warnedSdrIntoY410 = true; Log("pushcore output is SDR in an HDR10 connection: converted to PQ BT.2020 (SDR white 203 cd/m2)"); }
                ItmLimit(SrvFor(fr[i].texture), s, fr[i].kind == PUSHCORE_FRAME_REAL, hdrIn);
                if (m_conv.sdr) { m_conv.ms.clear(); m_conv.sdr = false; }
                ConvBegin();
                Dispatch(def.Get(), s, s->fmt.fmt == Fmt::Y416 ? m_csRgb2Y416.Get() : m_csRgb2Y410.Get(), SrvFor(fr[i].texture), nullptr, !hdrIn, false);
                ConvEnd();
            } else if (s->fmt.fmt == Fmt::P010H) {
                ItmLimit(SrvFor(fr[i].texture), s, fr[i].kind == PUSHCORE_FRAME_REAL, hdrIn);
                if (m_conv.sdr) { m_conv.ms.clear(); m_conv.sdr = false; }
                ConvBegin();
                DispatchP010(def.Get(), s, m_scrCopier, true, SrvFor(fr[i].texture), nullptr, !hdrIn, false);
                ConvEnd();
            } else {
                // the cost study (PUSHMPC_STAGE_TIMING=1, as pushcore's stage cost line): the SDR draw timed too (D3D11
                // timestamps, 4 in flight; the "SDR output conversion" log line); untimed otherwise, as before
                static const bool timeSdr = [] { const char* e = std::getenv("PUSHMPC_STAGE_TIMING"); return e && e[0] == '1' && !e[1]; }();
                if (timeSdr) { if (!m_conv.sdr) { m_conv.ms.clear(); m_conv.sdr = true; } ConvBegin(); }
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
                const pm::OutputSide rule = pm::OutputSideRule(m_dvP5 ? pm::DvIn::P5 : pm::DvIn::NotP5, m_hlgOut.load(), m_oi.hdrOutput && m_oi.hdrMetaRewritten);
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
            if (src == m_facts->old && fr[i].kind == PUSHCORE_FRAME_REAL && fr[i].pts100ns >= m_handoverPts) RetireOld("after its last frame");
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
                if (st.pendingFrames == 0) { m_eos = false; PushReady(ReadyItem{ nullptr, 0, 0, ReadyItem::kEos, 0, m_flushGen.load(), Qpc() }); Log("EOS: pushcore drained"); }
            }
            CpStage(kCpIdle);
            WaitForSingleObject(m_hSubmit, 1);
        }
        if (QpcMs(Qpc() - lastStats) >= 1000.0) {
            CpStage(kCpStats);
            lastStats = Qpc();
            {
                bool retired = false; { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); retired = m_retired != nullptr || m_parkedQuick.Has(); }
                if (retired && VideoMemoryShort()) { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); CloseRetired("video memory is needed"); }
            }
            PushCoreGpuTiming g[256]; uint32_t gn = 0;
            {
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (m_core) m_api->takeGpuTimingsSized(m_core, g, uint32_t(sizeof *g), 256, &gn);
            }
            for (uint32_t i = 0; i < gn; i++) {
                if (m_gpuCsv) fprintf(m_gpuCsv, "%llu,%.3f,%.3f,%.3f,%.3f,%.3f\n", g[i].sourceFrameId, g[i].colorMs, g[i].srMs, g[i].fgBatchMs, g[i].fg1Ms, g[i].graphMs);
                if (g[i].srMs >= 0) m_recentSr.push_back(float(g[i].srMs));
                if (g[i].fgBatchMs >= 0) m_recentFg.push_back(float(g[i].fgBatchMs));
            }
            {
                std::lock_guard<std::mutex> lk(m_autoLock);
                const int lvl = [&] { const pm::LadderWord lw = LadNow(); return pm::LadderWanted(lw.pos.level, lw.pos.rung2On); }();   // P497: fast-model (rung 2) timings tagged 3, never learned as the normal model's cost
                for (uint32_t i = 0; i < gn; i++) m_autoTimings.push_back({ g[i], lvl, Qpc() });
                while (m_autoTimings.size() > 2048) m_autoTimings.pop_front();
            }
            while (m_recentSr.size() > kRecentTimings) m_recentSr.pop_front();
            while (m_recentFg.size() > kRecentTimings) m_recentFg.pop_front();
            auto med = [](std::deque<float> d) { if (d.empty()) return 0.0; std::sort(d.begin(), d.end()); return double(d[d.size() / 2]); };
            m_srMedian = med(m_recentSr); m_fgMedian = med(m_recentFg);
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
            ll.pct, ll.startMs / 1000.0, ll.durMs / 1000.0, ll.persist ? " (persist: every rung)" : ll.persistHalf ? " (persist=half: on rung 2 and the half-step, absorbed by 2X) [P591]" : ll.persistRung2 ? " (persist=rung2: on rung 2, absorbed by the half-step) [P591]" : " (not on rung 2 / the half-step)"));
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
    uint64_t statDelivered = m_delivered; // the counters live across Stop/Run (thread restarts)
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
            {   // try-lock: the delivery thread never waits for pushcore (F-T1: a stuck reload held this lock and froze the picture)
                std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock);
                if (lk.owns_lock() && m_core && !m_faulted) m_api->stats(m_core, &st);
            }
            const int64_t qn = m_qN.exchange(0), ql = m_qLateSum.exchange(0);
            Log(std::format("stats: {:.2f} fps delivered over {:.1f} s; delivered real {} gen {} source {}; dropped late gen {} real {}; delivered late {}; "
                "skipped late source {}; FG level {} (pairs full {} reduced {} none {}); MPC-VR quality: mean lateness vs its -8 ms target {:.2f} ms over {} samples; "
                "upload {:.2f} ms/frame, submit {:.2f} ms/frame; GPU VSR {:.2f} ms VFG {:.2f} ms (medians); deband {}; pushcore leasesOut {} pending {}; ready {}",
                d * 1000.0 / el, el / 1000.0, m_delReal, m_delGen, m_delSrc, m_dropGen, m_dropReal, m_lateDelivered, m_skippedIngest, m_fgLevel.load(), st.fgFull, st.fgReduced, st.fgSkipped,
                qn ? double(ql) / qn / 1e4 : 0.0, qn, m_uploads ? m_uploadMs / m_uploads : 0.0, st.submitted ? m_submitMs / st.submitted : 0.0, m_srMedian, m_fgMedian,
                st.debandActive ? std::format("{:.3f} ms (D3D11 timestamps, median)", st.debandMs) : std::string("off"), st.leasesOut, st.pendingFrames, ReadySize()));

            statQpc = Qpc(); statDelivered = m_delivered;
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
            const bool lateGen = it.kind == 1 && pm::LateGenerated(late, srcStep, mult);
            const bool lateReal = it.kind != 1 && pm::LateReal(late, srcStep) && ReadySize() > 0 && !m_stepMode;
            if (lateGen || lateReal) {
                (lateGen ? m_dropGen : m_dropReal)++;
                if (m_csv) fprintf(m_csv, "%.3f,0,%.3f,%d,%llu,%.3f,%zu,%.3f,1,%d,%.3f,nan\n", QpcMs(Qpc()), it.start / 1e4, it.kind, it.src, late / 1e4, depth, QpcMs(Qpc() - it.copiedQpc), m_fgLevel.load(), late / 1e4);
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
        it.sample->SetTime(&st, &sp);
        it.sample->SetSyncPoint(TRUE);
        it.sample->SetDiscontinuity(m_discNext.exchange(false) ? TRUE : FALSE);
        it.sample->SetPreroll(FALSE);
        it.sample->SetActualDataLength(0);
        REFERENCE_TIME before = 0;
        const bool haveBefore = StreamNow(before);   // P370: fresh stamp at the hand-over (the preroll branch has no `now`)
        const int64_t q0 = Qpc();
        // m04: the frame's one pacing record (logic/measure/pacing.h); ready is placed on the stream clock through the hand-off moment
        const pm::measure::PacingRecord pace{ it.start, before - REFERENCE_TIME(QpcMs(q0 - it.copiedQpc) * 1e4), before };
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
                const bool oldLate = forced || pm::LateGenerated(after - it.start, step, mult);
                const bool newLate = forced || (haveBefore ? pm::AdmissionLateGenerated(before - it.start, after - it.start, step, mult, refresh) : oldLate);
                if (oldLate) m_lateDeliveredRaw++;
                if (oldLate && !newLate) m_heldOnTime++;
                if ((HoldExempt() && !m_heldNetOn.load(std::memory_order_relaxed)) ? newLate : oldLate) m_lateDelivered++;   // P376: the net counts held rows again
            }
        }
        { const uint32_t fi = m_ftN.load(std::memory_order_relaxed); m_ftQpc[fi % kFtRing].store(q0, std::memory_order_relaxed); m_ftN.store(fi + 1, std::memory_order_release); }
        // P902 (R4b): graph A's ring, only while the box can show the graph (OSD on, Stats detail; else Feed returns at once). Target =
        // the source pair step / multiplier (the last non-zero one; none yet = no feed); the latch restarts on a new file or a seek
        if (const bool want = m_appliedSettings.Read(pm::OsdLookOf).stats; !want) m_osdGraph->Feed({}, 0.0, 0.0, false);
        else {
            if (itStep > 0) m_osdGraphTgtUs = double(itStep) / 10.0 / double(std::max<uint32_t>(1, m_facts->mult));
            const uint32_t fs = m_osdFileSerial.load(std::memory_order_relaxed);
            if (m_osdGraphKeys.Changed(fs, it.gen, m_osdRunSerial.load())) m_osdGraph->Reset();   // P903: + resume
            if (m_osdGraphTgtUs > 0.0 && !OsdGraphResetKeys::BeforeResume(q0, m_osdResumeQpc.load())) {   // P903: read after the serial
                OsdFrameSample gs; gs.qpc = q0; gs.presentQpc = q1; gs.due = it.start; gs.targetUs = uint32_t(std::lround(m_osdGraphTgtUs));
                gs.kind = uint8_t(it.kind); gs.fgLevel = uint8_t(m_fgLevel.load()); gs.timeSrc = kOsdTsHanded | kOsdTsPresented;
                m_osdGraph->Feed(gs, QpcFreq(), m_leadHz.load(), true);
            }
        }
        m_osdQueue.store(int(depth), std::memory_order_relaxed);
        // P370: column 11 = late at the Deliver start, m04: column 12 = the slack (ms; nan when the clock was not readable)
        if (m_csv) fprintf(m_csv, "%.3f,%.3f,%.3f,%d,%llu,%.3f,%zu,%.3f,0,%d,%.3f,%.3f\n", QpcMs(q0), QpcMs(q1 - q0), it.start / 1e4, it.kind, it.src, lateMs, depth, QpcMs(q0 - it.copiedQpc), m_fgLevel.load(),
            haveBefore ? double(pace.Lateness()) / 1e4 : NAN, haveBefore ? double(pace.Slack()) / 1e4 : NAN);
        if (m_csv && QpcMs(q1 - m_csvFlushQpc) > kCsvFlushMs) { fflush(m_csv); m_csvFlushQpc = q1; } // readable while paused/stepping
        if (FAILED(hr) && m_lastDeliverHr != hr) Log(std::format("Deliver -> 0x{:08X}", uint32_t(hr)));
        m_lastDeliverHr = hr;
        it = {};
    }
    if (have && it.sample) it.sample->Release();
    if (probeRan) Log(pm::ProbeSummary(probeRun));
    if (m_csv) fflush(m_csv);
    if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
    timeEndPeriod(1);
}
