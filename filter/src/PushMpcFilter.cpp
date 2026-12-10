// PushMpcFilter.ax: the PushMPC DirectShow filter (design and measurements: docs in the repository).
//
//   LAV Video (NV12/P010) -> [this filter] -> stock MPC Video Renderer (D3D11 mode)
//
// Processed mode (MPC-VR in D3D11 mode downstream, NVIDIA, pushcore usable):
// - The filter creates its own D3D11 device and hands it to MPC-VR (ID3D11DecoderConfiguration::ActivateD3D11Decoding,
//   LAV's handshake). Output samples are IMediaSampleD3D11 textures from the filter's own allocator: BGRA (SDR) or
//   Y410 (HDR10: PushFPS's R10G10B10A2 PQ BT.2020 converted to Y'CbCr BT.2020 on the GPU, colour info in the media
//   type, the source's HDR side data on the samples), so MPC-VR does its own HDR passthrough or tone mapping.
// - Input frames are uploaded into a dynamic texture and submitted to pushcore (PushFPS's VSR + VFG). A copier thread
//   draws pushcore's outputs into the sample textures; a deliverer thread calls Deliver shortly before each frame's
//   time (stock MPC-VR then presents at once; see DelivererLoop), drops late generated frames and runs the frame
//   generation admission (PushMPC M2c).
// - While pushcore opens or reloads, the source frames are converted and delivered at the source rate.
// - The output size and format follow pushcore (dynamic media type change on the sample, QueryAccept first).
// Pass-through: anything else (not NVIDIA, pushcore missing/version skew, switch off, interlaced, Dolby Vision profile 5
// without pushcore's conversion, another renderer) connects in the source format and copies the frames through; at run
// time a fault switches to the source format on D3D11 samples. The reason is in the log, the property page and the
// status line. Dolby Vision 7 / 8 and HDR10+ are processed through their HDR10 (or HLG) base layer; profile 5 is
// converted per frame by pushcore.
#include <streams.h>
#include <initguid.h>
#include "routes/dshow/src/filter.h"
#include <algorithm>
#include <utility>
#include <cmath>
#include <cstring>
#include "pushmpc/unlocks.h"            // T5b: vendor unlocks (off switches, self-test results)
#include "version.h"
#include "PushMpcShows.h"
#include "routes/dshow/src/ids.h"
#include "routes/dshow/src/learned.h"
#include "routes/dshow/src/page_status.h"
#include "routes/dshow/src/source_measure.h"
#include "routes/dshow/src/graph_life.h"

// the multiplier cap has one source (VFG16 track): pushcore's PUSHCORE_MAX_MULTIPLIER; the filter's settings and Auto follow it
static_assert(pm::kMaxSmoother == int(PUSHCORE_MAX_MULTIPLIER), "kMaxSmoother (PushMpcSettings.h) must equal PUSHCORE_MAX_MULTIPLIER (pushcore_abi.h)");

CUnknown* WINAPI CPushMpcFilter::CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
{
    auto* f = new CPushMpcFilter(pUnk, phr);
    if (!f) *phr = E_OUTOFMEMORY;
    return f;
}
CPushMpcFilter::CPushMpcFilter(LPUNKNOWN pUnk, HRESULT* phr) : CTransformFilter(NAME("PushMpcFilter"), pUnk, CLSID_PushMpcFilter)
{
    m_cfg = ReadConfig();
    m_hWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_hLease = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_hSubmit = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_hTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!m_hTimer) m_hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    m_settingsSeen = g_settingsSerial.load();
    Log(std::format("filter {} created ({}); settings: enable {}, Auto preset {}, smoother {}, sharper {}, Neural Rendering {}, SDR to HDR {}, FG quality {}, upscale to {}, Neural Rendering Custom strength {}, "
        "upscale style {}, deband {} ({}), upscaler {}{}; HDR {}, lead {}, admission {}",
        PUSHMPC_VERSION_STR, (void*)this, m_cfg.enable, Narrow(pm::AutoPresetStr(m_cfg.user.preset)), Narrow(pm::ChoiceStr(m_cfg.user.smoother)), Narrow(pm::ChoiceStr(m_cfg.user.sharper)),
        Narrow(pm::NrPageLabel(pm::NrPageIndex(m_cfg.user.cleanUp, m_cfg.user.nrPreset))), Narrow(pm::OnOffStr(m_cfg.user.sdrToHdr)), Narrow(pm::FgQualityStr(m_cfg.user.fgQuality)),
        Narrow(pm::TargetStr(m_cfg.user.target)), Narrow(pm::StrengthLabel(m_cfg.user.strength)),
        Narrow(pm::VsrStyleStr(m_cfg.user.vsrStyle)), Narrow(pm::OnOffStr(m_cfg.user.deband)), Narrow(pm::DebandStrengthStr(m_cfg.user.debandStrength)),
        Narrow(pm::UpscalerStr(m_cfg.user.upscaler)), m_cfg.user.upscaler == pm::Upscaler::Auto ? "" : " (pinned)",
        m_cfg.hdrPushFps ? "HDR to SDR by PushMPC (HdrPushFpsToneMap)" : Narrow(std::wstring(L"HDR to SDR ") + pm::HdrToSdrStr(m_cfg.user.hdrToSdr)), m_cfg.leadUs, m_cfg.admission));
}
CPushMpcFilter::~CPushMpcFilter()
{
    // timed per step (RC1 F7: one close took 9.2 s; the exit helper's line says how long after these steps it ran)
    const int64_t q0 = Qpc();
    ExitMark("filter teardown started");
    m_displays.Stop();   // first: nothing that is joined below may still wait for the display
    StopContent();   // ContentDetect's worker (the image model's thread ends with m_contentModel)
    if (!m_showKey.empty() && pm::CurrentShow() == m_showKey) pm::SetCurrentShow({});   // round 5: no show playing now
    StopThreads();
    if (auto pin = m_pin.exchange(nullptr)) fs::Detach([pin = std::move(pin)]() mutable { pin.reset(); });   // a close never waits for a display call
    if (m_probeHeld) pm::PresentProbe::Release();   // after the deliverer (its only poller) stopped
    const int64_t q1 = Qpc();
    StopWatcher();
    StopAuto();
    const int64_t q2 = Qpc();
    CloseCore();
    if (m_prewarmed && g_prewarmReleaseFn) g_prewarmReleaseFn();   // nothing of the prewarm outlives the filter
    const int64_t q3 = Qpc();
    for (HANDLE h : { m_hWake, m_hLease, m_hSubmit, m_hTimer }) if (h) CloseHandle(h);
    if (m_csv) fclose(m_csv);
    if (m_admCsv) fclose(m_admCsv);
    if (m_gpuCsv) fclose(m_gpuCsv);
    Log(std::format("filter destroyed: teardown {:.1f} ms (threads {:.1f}, watcher + Auto {:.1f}, pushcore {:.1f}, files {:.1f}); the D3D11 objects are released next",
        QpcMs(Qpc() - q0), QpcMs(q1 - q0), QpcMs(q2 - q1), QpcMs(q3 - q2), QpcMs(Qpc() - q3)));
    ExitMark("filter destroyed");
    m_teardownTail.q = Qpc();
}
STDMETHODIMP CPushMpcFilter::NonDelegatingQueryInterface(REFIID riid, void** ppv)
{
    if (riid == IID_ISpecifyPropertyPages) return GetInterface(static_cast<ISpecifyPropertyPages*>(this), ppv);
    return CTransformFilter::NonDelegatingQueryInterface(riid, ppv);
}
STDMETHODIMP CPushMpcFilter::GetPages(CAUUID* pPages)
{
    if (!pPages) return E_POINTER;
    pPages->cElems = 2;
    pPages->pElems = (GUID*)CoTaskMemAlloc(2 * sizeof(GUID));
    if (!pPages->pElems) return E_OUTOFMEMORY;
    pPages->pElems[0] = CLSID_PushMpcPage;
    pPages->pElems[1] = CLSID_PushMpcAboutPage;
    return S_OK;
}
void CPushMpcFilter::Rung2NewGraph(const char* where, int level)
{
    m_rung2Avail = false;
    m_ladderReset = true;   // P645: m_rungs.ctl at the next admission tick top (raised before the word, so the tick re-reads)
    m_capAtLastLiveApply = 0; m_halfEvenFor = 0; m_ladderCostNext = 0; m_ladLiftFits = false;   // P667: no carried cap and no evenness from the old graph; P676: no cost step either
    // P721: the new graph keeps the cost ask + pending unless a source change is pending (closes the one-tick gap where Auto read ask 0
    // between the landing swap's retire and the next admission tick's re-seed; the re-seed brought the same bits back)
    if (pm::LadderUnpack(pm::LadderWordNewGraph(m_ladWord, level, !m_ladCostClear.load())).pos.rung2On) Log(std::format("FG ladder: rung 2 -> normal model ({}: the new graph starts at full groups on the normal model) [P498]", where));
    m_ladLandQpc = Qpc();   // P749: the landing clock first, then the serial (the delivery side reads them the other way round)
    m_ladWakeSerial++;   // P745: Auto republishes the cost code within ~50 ms (not up to 1 s)
}
void CPushMpcFilter::LadderEpochOnly()
{
    m_ladderCostNext = 0; m_ladLiftFits = false;   // CAD-23: the lift fit is republished for the new graph with the cost code
    pm::LadderWordEpochOnly(m_ladWord, m_ladEpochOnlyTo);
    m_ladLandQpc = Qpc();   // P749: the landing clock first, then the serial
    m_ladWakeSerial++;   // P745: Auto republishes the cost code within ~50 ms (not up to 1 s)
}
bool CPushMpcFilter::LadderStore(const pm::LadderCtl& c)
{
    if (pm::LadderCostFreshAsk(c, m_ladCostMem)) m_ladCostSeen = 0;   // P694: before the publish (Auto may answer the fresh ask at once); a failed store: Auto republishes
    if (!pm::LadderWordStore(m_ladWord, m_ladSeen, c.pos, c.cap, c.costAsk, c.costPending)) {   // P681: + the cost ask (m_rungs.ctl owns it)
        const uint64_t now = m_ladWord.load();   // P699: word first, then the marker; an epoch-only bump keeps the ctl (the next tick redoes the step)
        if (!pm::LadderEpochOnlyMove(m_ladSeen, now, m_ladEpochOnlyTo.load())) m_ladderReset = true;
        return false;
    }
    m_rungs.ctl = c; LadCostRemember();   // P683: the cost rung's memory follows every published step
    return true;
}

// Round 6: the armed held-frame route's measured work from pushcore's route block: the hosts' one reader
// (PushMpcRouteCost.h, the mpv engine uses the same one; round 12b adds whether the compose carried line art)
static pm::RouteCost RouteCostOf(const PushCoreStats& st, bool ok) { return pm::RouteCostFromStats(st, ok); }
// FG admission, ported from the fork (PushFps.cpp AdmissionTick, M2c): 250-ms windows of generated frames delivered /
// late (dropped late here, or Deliver returned after half an output interval); step down after two bad windows (or
// four mild ones from full groups); step up when pushcore's measured cost predicts that full groups fit 92 % of the
// source interval in stream time; a flush keeps the level and re-decides it at once from the measured cost.
void CPushMpcFilter::AdmissionTick()
{
    const int64_t q = Qpc();
    const bool rateChanged = m_admRateChanged.exchange(false);
    const bool flushed = m_admFlushed.exchange(false) || rateChanged;
    if (!flushed && QpcMs(q - m_admQpc) < 250.0) return;
    const double ladDtMs = m_admQpc ? QpcMs(q - m_admQpc) : 0.0;
    m_admQpc = q;
    pm::AdmRec rec; rec.graceIn = m_admGrace.load(); rec.histIn = m_ev.histN; rec.goodIn = m_ev.good;   // S2a: the record (log-only): state at entry
    // P645: a new graph's ladder reset (raised off this thread by Rung2NewGraph), then the pending half's tick and the cap sweep;
    // stored only on a change (half off: pending never set, cap 0 -> no store, as before)
    // P648: republish zeros on the consume; the tick's view of level + rung 2 is re-read EVERY tick (the copier's writes win)
    // P659: the word is read FIRST, then the reset consumed (the copier raises the reset before its word): a new graph after this
    // read fails every store of this tick (epoch changed) and re-raises the reset; one read before it sees the reset here
    // P659 (critic): an epoch moved since the last tick's view also resets m_rungs.ctl (a reset consumed against the old word)
    pm::LadderTickTopOut ladTop;
    {
        const uint64_t wNow = m_ladWord.load();
        const uint32_t epochOnlyTo = m_ladEpochOnlyTo.load();   // P699: after the word (the bump stores the marker first)
        const bool resetRaised = m_ladderReset.exchange(false);
        // P683 (B2b-1): a source change clears the cost memory (consumed every tick); then the memory re-seeds the cost fields
        // (identity on a ctl that kept them; after a reset the ask, pending + its timer, taken and dead come back)
        const bool srcChanged = m_ladCostClear.exchange(false);
        // P721: reset (P699: an epoch-only bump is no reset), clear, re-seed, pos + cap from the word, the cost signal (P690: inert
        // unless a cost ask is pending), the tick, the sweep and the publish signal: one pure step (LadderTickTop)
        ladTop = pm::LadderTickTop(m_rungs.ctl, m_ladCostMem, resetRaised, m_ladSeen, wNow, epochOnlyTo, srcChanged,
                                   pm::LadderCostSeenUnpack(m_ladCostSeen.load()), m_trSwapOpen.load(), m_halfGraphK.load(), ladDtMs);   // CAD-19: the graph k (P648 landed, P667 lift)
        m_ladSeen = wNow;
        if (ladTop.reset) m_ladHalfPub = 0;   // P663: no frozen half survives a new graph
        m_ladCostMem = ladTop.mem;
        m_rungs.ctl = ladTop.was;
    }
    {
        pm::LadderCtl nc = ladTop.nc;
        // P683: the cost terms compare against the word just read (P721: a new graph keeps its ask, a source change clears it; a re-seeded ask
        // that differs from the word is published again)
        const bool posOrCap = ladTop.publish;   // P681: the cost ask is in the word too
        const bool landed = m_rungs.ctl.pending && !nc.pending && !nc.halfDead, gaveUp = m_rungs.ctl.pending && !nc.pending && nc.halfDead;
        const pm::LadderCostEnd costEnd = pm::LadderCostEnded(m_rungs.ctl, nc);   // P764: from the transition (a failed lowering sets lowerDead, not costDead)
        const bool costLanded = costEnd.landed, costGaveUp = costEnd.gaveUp;
        const int costAskWas = m_rungs.ctl.costAsk, costTakenWas = m_rungs.ctl.costTaken;   // P756: before the store (it overwrites m_rungs.ctl)
        const bool r2Was = m_rungs.ctl.pos.rung2On; const int capWas = m_rungs.ctl.cap;
        bool stored = true;
        if (posOrCap) stored = LadderStore(nc); else { m_rungs.ctl = nc; LadCostRemember(); }   // P683: the pending timer too
        if (stored) {   // P659: a lost store = a new graph came in: no bookkeeping, no line
        // P648: the pending half's bookkeeping (one line each; the on-screen kit greps "the half-step landed" / "the half-step gave up")
        if ((landed || gaveUp) && r2Was != nc.pos.rung2On) m_rungs.rung2Change = q;
        if (landed) Log(std::format("FG ladder: the half-step landed at {}x (the cap held) [P648]", capWas));
        if (gaveUp) {   // GiveUp -> 2X: as a step down (history, grace, hold, change count)
            pm::step::Plan gu; gu.kind = pm::step::Move::GiveUp;   // the tick top stored the ctl
            m_admGrace = pm::step::Commit(m_ev, m_pace, m_rungs, gu, q, QpcFreq()).grace;
            Log(std::format("FG ladder: the half-step gave up ({}x not applied within {:.0f} s) -> 2X midpoints; no half-step on this graph [P648]", capWas, pm::kHalfPendingMaxMs / 1000.0));
        }
        // P681 (B2a): the per-frame-cost rung's end (the next confirmed bad window takes the frame-rate step after a give-up)
        if (costLanded && ladTop.costSame) {   // P787: a lowering with nothing dearer to build: no rebuild, so no window reset, no hold
            Log(std::format("FG ladder: {} ask lowered without a rebuild (cap code {} -> {}: the dearer code plans the running graph, nothing dearer to build; no retry timer, no hold) [P787]", pm::LadderStepName(costTakenWas), costTakenWas, nc.costTaken));
        }
        else if (costLanded) {
            // P707 (orchestrator 12-06): the cheaper plan is judged on fresh windows (no frame-rate step from windows before the landing)
            const pm::LadderAdmReset ar = pm::LadderCostLandAdm(true, m_ev.histN, m_ev.good, m_admGrace.load());
            m_ev.histN = ar.histN; m_ev.good = ar.good; m_admGrace = ar.grace;
            if (ar.scrReset) m_ev.scr.Reset();   // P713 (c): no catastrophic step from pre-landing windows
            // P809: the deband step (code 5) is named as such; codes 1-4 keep the upscaler wording
            if (nc.costTaken < costTakenWas) Log(std::format("FG ladder: {} step landed (recovery: cap code {} -> {}, the dearer per-frame graph runs at the same frame rate; window history cleared [P707]) [P756]", pm::LadderStepName(costTakenWas), costTakenWas, nc.costTaken));
            else Log(std::format("FG ladder: {} step landed (cap code {}: the cheaper per-frame graph runs at the same frame rate; window history cleared [P707]) [P681]", pm::LadderStepName(nc.costTaken), nc.costTaken));
        }
        if (costGaveUp && costAskWas < nc.costAsk) Log(std::format("FG ladder: {} step gave up (recovery: cap code {} did not land; the cheaper graph at code {} keeps running, no new swap; the next lowering waits {:.0f} s (failure {} on this source) [P773], the upscaler step down stays the first rung [P764]) [P756]", pm::LadderStepName(nc.costAsk), costAskWas, nc.costAsk, nc.lowerRetryMs / 1000.0, nc.lowerFails));
        else if (costGaveUp) Log(std::format("FG ladder: {} step gave up (cap code {}: no cheaper graph landed; the ask falls back to code {}) -> the next step down is the frame rate [P681]; the {} step and its lowering come back in {:.0f} s (failure {} on this source) [P787]", pm::LadderStepName(costAskWas), costAskWas, nc.costAsk, pm::LadderStepName(costAskWas), nc.deadRetryMs / 1000.0, nc.deadFails));
        if (nc.costHeld && !ladTop.was.costHeld)   // P795: once per held stretch
            Log(std::format("FG ladder: {} ask lowering waits (cap code {} -> {}: Auto holds the dearer plan back for now; no timer, no failure, re-checked when the hold ends) [P795]", pm::LadderStepName(nc.costTaken), nc.costTaken, nc.costAsk));
        if (costEnd.withdrawn)
            Log(std::format("FG ladder: the held {} ask lowering was withdrawn (off full; cap code {} keeps running, no failure) [P795]", pm::LadderStepName(nc.costTaken), nc.costTaken));
        if (pm::LadderCostEndHolds(costEnd)) {   // P773: as a landing: Auto republishes at once (P745) and no rung until it did or 1 s (P749)
            m_ladLandQpc = Qpc();   // the clock first, then the serial (as Rung2NewGraph)
            m_ladWakeSerial++;
        }
        }
    }
    const uint64_t presAll = m_delGen, lateAll = m_dropGen + m_lateDelivered, dropAll = m_dropGen;
    uint64_t pres = presAll - m_admGenPresented, late = lateAll - m_admGenLate;
    const uint64_t dropped = dropAll - m_admGenDropped;
    m_admGenPresented = presAll; m_admGenLate = lateAll; m_admGenDropped = dropAll;
    bool lateLoadHit = false;   // P504 TEST ONLY: the knob raised this window's late count (pres + late kept); the frames CSV stays real
    if (LateLoad().on) {
        if (!m_lateLoadT0 && presAll > 0) m_lateLoadT0 = q;
        const uint64_t gen = pres + late, l2 = pm::TestLateInject(late, gen, m_lateLoadT0 ? QpcMs(q - m_lateLoadT0) : -1.0, LateLoad(), m_rung2On.load());
        if (l2 != late) { lateLoadHit = true; late = l2; pres = gen - l2; }
    }
    const uint64_t rawW = m_lateDeliveredRaw - m_admRawAtLast, heldW = m_heldOnTime - m_admHeldAtLast;   // P370: this window, both counts
    m_admRawAtLast = m_lateDeliveredRaw; m_admHeldAtLast = m_heldOnTime;
    // P455: the renderer's own counts for this window (IQualProp of the downstream filter, queried fresh and released at
    // once like P370's poll, which has called the same getters on this thread once per second since P370): read once per
    // window, before any exit, so every delta covers exactly one window. A reset (smaller value) gives no evidence.
    pm::AdmCsvRow row;
    bool straddle = false;
    row.qpcMs = QpcMs(q); row.winMs = m_admQpQpc ? QpcMs(q - m_admQpQpc) : -1.0;
    row.pres = pres; row.late = late; row.dropped = dropped; row.lateRaw = rawW; row.held = heldW;
    row.level = m_fgLevel.load(); row.mult = m_mult.load(); row.refreshHz = m_leadHz.load();
    row.srcStepMs = m_ptsStepMs > 0 ? m_ptsStepMs.load() : double(m_atpf) / 1e4;
    {
        ComPtr<IBaseFilter> d = m_down;
        ComPtr<IQualProp> qp;
        int dr = -1, dp = -1;
        const bool ok = d && SUCCEEDED(d->QueryInterface(IID_IQualProp, reinterpret_cast<void**>(qp.GetAddressOf()))) && qp && SUCCEEDED(qp->get_FramesDrawn(&dr)) && SUCCEEDED(qp->get_FramesDroppedInRenderer(&dp));
        const uint64_t delAll = m_delivered.load(), delW = delAll - m_admDelAtLast;
        m_admDelAtLast = delAll;
        if (ok) {
            if (m_admQpState != 1) Log("FG admission: the renderer has IQualProp counters: a step-down needs the screen to confirm it (frames expected by the clock against drawn + dropped in the renderer) [P455]");
            m_admQpState = 1;
            // P456: stuck (this filter delivered frames, drawn and dropped both still) or reset counters: this window's screen
            // term is unknown (today's rule decides it); kScrUnknownFallback in a row: the stream falls back for good
            if (m_scrCnt.Read(dr, dp, m_State == State_Running ? delW : 0, row.scr))   // paused / stopped: a still count is no evidence
                Log(std::format("FG admission: the renderer's counters stood still or went back for {} windows in a row while this filter delivered frames (drawn {}, dropped {}): step-downs follow the delivery counts alone for this stream (the rule before P455) [P456]",
                    pm::kScrUnknownFallback, dr, dp));
            m_admQpDrawn = dr; m_admQpDropped = dp;
        } else if (d) {
            if (m_admQpState != 0) Log("FG admission: the renderer has no IQualProp counters: step-downs follow the delivery counts alone (the rule before P455) [P455]");
            m_admQpState = 0; m_admQpDrawn = m_admQpDropped = -1; m_scrCnt.Lost();
        }
        m_admQpQpc = q;
        row.qpState = m_admQpState == 1 && m_scrCnt.fallback ? 2 : m_admQpState;   // 2 = counters stuck: fell back (P456)
        // P456: a level / multiplier change since the last window (this tick's own step at its end, a swap or quick handover
        // setting m_mult) means the window straddles it
        straddle = m_scrLastLevel >= 0 && (row.level != m_scrLastLevel || row.mult != m_scrLastMult);
        m_scrLastLevel = row.level; m_scrLastMult = row.mult;
    }
    const char* admAction = nullptr;   // P455: the CSV line's action (set where the tick steps; else derived from the exit)
    auto admCsv = [&](const char* exitWhy, int feed) {
        if (!m_admCsv) return;
        row.grace = m_admGrace.load(); row.histN = m_ev.histN; row.goodRun = m_ev.good; row.backoffS = m_pace.backoffS;
        row.holdUntilLeftMs = m_pace.holdUntil > q ? QpcMs(m_pace.holdUntil - q) : 0.0; row.heldNetOn = m_heldNetOn.load();
        const char* action = admAction ? admAction : feed < 0 ? "reset" : (feed == 2 && std::strncmp(exitWhy, "history pushed", 14) == 0) ? "keep" : "left out";
        rec.flags = RecFlags() | pm::kRecCtl | (flushed ? pm::kRecFlushed : 0) | (rateChanged ? pm::kRecRateChanged : 0) | (ladTop.reset ? pm::kRecLadReset : 0)
            | (pm::LadderUnpack(m_ladWord.load()).epoch != pm::LadderUnpack(m_ladSeen).epoch ? pm::kRecNewGraph : 0);   // S2a: a new graph since this tick's view
        rec.ladWord = m_ladWord.load(); rec.lad = m_rungs.ctl; rec.scr = m_ev.scr; rec.changes = m_pace.changes; rec.rung2Retrips = m_rungs.rung2.count; rec.costLowerRetrips = m_rungs.lower.count;
        rec.sinceUpMs = m_pace.lastUp ? QpcMs(q - m_pace.lastUp) : -1; rec.sinceDownMs = m_pace.lastDown ? QpcMs(q - m_pace.lastDown) : -1; rec.sinceProbeMs = m_pace.lastProbe ? QpcMs(q - m_pace.lastProbe) : -1;
        pm::AdmRecWrite(m_admCsv, row, rec, action, exitWhy);
        if (QpcMs(q - m_admCsvFlushQpc) > 300.0) { fflush(m_admCsv); m_admCsvFlushQpc = q; }
    };
    // P376 (P375 critic b): the safety net, every window (also when the admission does not judge it), exemption on only
    if (HoldExempt() && m_heldNet.Window(pres, heldW)) {
        m_heldNetOn = m_heldNet.active;
        if (m_heldNet.active) {
            m_heldNetQpc = q; m_heldNetRawAt = m_lateDeliveredRaw; m_heldNetHeldAt = m_heldOnTime;
            Log(std::format("FG admission: held-on-time safety net ON: renderer-held frames over 30 % of the generated frames delivered in {} windows in a row ({:.1f} s; this window {} of {}): held frames count as late again (old rule) for the admission and the Auto cap [P376]",
                pm::kHeldNetEnterWins, 0.25 * pm::kHeldNetEnterWins, heldW, pres));
        } else {
            Log(std::format("FG admission: held-on-time safety net off after {:.1f} s: held frames back at or under 30 % for {} windows in a row; while on: late by the old stamp {}, held on time {} [P376]",
                QpcMs(q - m_heldNetQpc), pm::kHeldNetExitWins, m_lateDeliveredRaw - m_heldNetRawAt, m_heldOnTime - m_heldNetHeldAt));
        }
    }
    // P282: the swap admission trace (shadow only, nothing below reads it): one "FG admission trace:" line per window while
    // a seamless swap is open and 2 s past its end, at every exit of this tick (the gate reads atomics, not m_coreLock)
    const bool trOpen = m_trSwapOpen.load();
    const int64_t trStart = m_trSwapQpc.load(), trHo = m_trHandoverQpc.load(), trEnd = m_trEndQpc.load();
    const uint32_t trId = m_trSwapId.load();
    const bool trOn = trId != 0 && pm::SwapTraceSpan(trOpen, (trOpen || !trEnd) ? -1.0 : QpcMs(q - trEnd));
    if (trOn && m_trSeenId != trId) {
        m_trSeenId = trId; m_trLines = 0; m_trRetired = false;
        m_trBuilt.Seed(m_ev.hist, m_ev.histN, m_admGrace.load(), m_fgLevel.load()); m_trDesigned = m_trBuilt;
    }
    const bool trQuick = m_trQuick.load();
    if (trOn && !trOpen && trHo && !m_trRetired) {
        m_trRetired = true; m_trBuilt.NewGraph(); m_trDesigned.NewGraph();
        if (trQuick) m_trBuilt.grace = m_trDesigned.grace = 8;   // P289: the quick retire keeps the quick start's 8 grace windows
    }
    bool trExcused = false, trSevere = false;
    std::string trBusyNote;   // P343: the busy-lock fallback's figures, appended to the trace's reason (trace only)
    // feed: 2 = a judged window (both shadows), 1 = a window the real tick lost (as designed only), 0 = left out by the
    // normal rules too (hold excuse), -1 = the history reset (both)
    auto trace = [&](const char* exitWhy, int feed) {
        admCsv(exitWhy, feed);   // P455: every exit of the tick, traced or not
        if (!trOn) return;
        std::string built, designed;
        if (feed == 2) {
            const pm::AdmCf b = m_trBuilt.Window(uint32_t(pres), uint32_t(late));
            built = pm::AdmCfText(b, m_trBuilt.level);
        } else if (feed == 1) built = "window lost (not judged)";
        if (feed >= 1) {
            const pm::AdmCf d = m_trDesigned.Window(uint32_t(pres), uint32_t(late));
            designed = pm::AdmCfText(d, m_trDesigned.level);
        }
        if (feed == 0) built = designed = "left out (hold excuse)";
        if (feed < 0) { m_trBuilt.ResetHistory(); m_trDesigned.ResetHistory(); built = designed = "history reset"; }
        if (m_trLines >= uint32_t(pm::kSwapTraceLines)) return;
        ++m_trLines;
        const std::string why = (trSevere ? std::string("grace window, severe: judged; ") + exitWhy : std::string(exitWhy)) + trBusyNote;
        const char* phase = trQuick ? (trOpen ? "after quick handover" : "after quick retire")
                                    : trOpen ? (trHo ? "after handover" : "before handover") : (trHo ? "after retire" : "after the swap was abandoned");
        Log(pm::SwapTraceLine({ QpcMs(q - trStart), phase, why.c_str(),
            pres, late, dropped, m_fgLevel.load(), m_admGrace.load(), trExcused, built.c_str(), designed.c_str() }));
    };
    if (!m_cfg.admission || m_mult < 2 || m_reloading || m_mode != Mode::Active) {
        m_ev.histN = 0; m_ev.good = 0; m_ev.scr.Reset();
        trace("not judged: admission off, single multiplier, reloading or not active (history reset)", -1);
        return;
    }
    int level = m_fgLevel;
    PushCoreStats st = { sizeof(st) };
    bool statsOk = true;
    bool swapOpen = false; double swapMs = -1;   // P278: the swap's overlap (m_swap, m_swapQpc: under m_coreLock)
    bool oldAttached = false;                    // P289: an old graph still attached after a handover (m_oldCore, under m_coreLock)
    bool busyJudged = false; pm::BusySwapPath busyPath = pm::BusySwapPath::NoLiveSwap;   // P351: the busy-lock fallback's swap-excuse path
    {
        // try-lock: runs on the delivery thread, which never waits for pushcore; busy -> this tick is skipped
        std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock); rec.lock = lk.owns_lock();
        if (lk.owns_lock()) {
            m_admBusyRun = 0; m_admBusyPathLogged = -1;
            swapOpen = m_swap; swapMs = m_swap ? QpcMs(q - m_swapQpc) : -1; rec.swapAgeMs = swapMs;
            oldAttached = m_oldCore != nullptr;
            m_admLastSwapOpen = swapOpen; m_admLastOldAttached = oldAttached; m_admLastSwapQpc = m_swap ? m_swapQpc : 0;
            m_admLastLockedQpc = q;   // P343: trace only
            straddle = straddle || m_runSettings.plan != m_admLastPlan;   // CAD-5: a part A <-> B flip at an equal multiplier straddles too
            m_admLastPlan = m_runSettings.plan;   // the window step's plan
            if (!m_core || m_api->stats(m_core, &st) != PUSHCORE_OK) { st.fullCostRecentMs = st.reducedCostRecentMs = st.fullCostWindowMs = st.reducedCostWindowMs = -1; statsOk = false; }
            // P663: the half-step's cached sources, taken with the lock (RetireOld clears m_oldCore and sets m_mult under it, so an old graph
            // still attached covers the whole window where these stats describe the new graph while m_mult is the old one's), tagged
            // with the ladder epoch this tick read (a new graph since then = another epoch = not used)
            m_halfStatsOk = statsOk; m_halfHandover = oldAttached; m_halfStatsEpoch = pm::LadderUnpack(m_ladSeen).epoch;
            m_halfLiveMax = pm::LadderLiveMultMax(statsOk, st.structSize, PUSHCORE_STATS_SIZE_LIVE_MULT, st.liveMultiplierMax);
            m_halfGraphK = int(m_runSettings.multiplier); m_halfPlanK = int(m_runSettings.plan);   // CAD-18: the running graph k + its plan (the rung's source)
        } else if (++m_admBusyRun < pm::kAdmBusyJudgeAfter) {
            trace("skipped: the core lock was busy (this window is lost)", 1); return;
        } else {
            // P324: the lock stayed busy for pm::kAdmBusyJudgeAfter windows in a row (a graph thread blocked in a stage):
            // judged from this thread's own counts (late, dropped) without pushcore's costs, with the swap state from
            // the last window that had the lock, so a step-down is never lost for whole seconds while frames are late
            swapOpen = m_admLastSwapOpen; swapMs = swapOpen && m_admLastSwapQpc ? QpcMs(q - m_admLastSwapQpc) : -1;
            oldAttached = m_admLastOldAttached;
            st.fullCostRecentMs = st.reducedCostRecentMs = st.fullCostWindowMs = st.reducedCostWindowMs = -1; statsOk = false;
            if (m_admBusyRun == pm::kAdmBusyJudgeAfter) Log(std::format("FG admission: the core lock was busy for {} windows in a row; judging from the delivery counts (no cost figures) until it frees", m_admBusyRun));
            // P351 (orchestrator decision; PushMpcAdmission.h BusyLockSwapExcuse): the swap excuse may apply only when the
            // swap's live flags (trace atomics, set without the lock) say a swap is open now, before its handover, with the
            // last locked cost figures at most 1 s old; otherwise unchanged (no excuse: real lateness keeps counting). Only
            // the swap excuse uses this; the overlap rule, the hold excuse and the step-up keep the inputs above
            busyJudged = true;
            const double costAge = m_admLastCostQpc ? QpcMs(q - m_admLastCostQpc) : -1.0;
            busyPath = pm::BusyLockSwapExcuse(trOpen, trHo != 0, trOpen && trStart ? QpcMs(q - trStart) : -1.0, costAge,
                                              m_admLastPredictedFull, m_admLastBudget, uint64_t(pres), uint64_t(late));
            if (m_admBusyPathLogged != int(busyPath)) {   // the first judged busy window and every change of path
                m_admBusyPathLogged = int(busyPath);
                Log(std::format("FG admission: lock busy {} windows: {} (live swap open {}{}{}; last locked full groups {} against budget {}, {} old; {} of {} late)",
                    m_admBusyRun, pm::BusySwapPathText(busyPath), trOpen ? "yes" : "no", trOpen && trStart ? std::format(", +{:.0f} ms since start", QpcMs(q - trStart)) : std::string(),
                    trOpen && trHo ? ", handed over" : "",
                    m_admLastPredictedFull > 0 ? std::format("{:.1f} ms", m_admLastPredictedFull) : std::string("none"),
                    m_admLastBudget > 0 ? std::format("{:.1f} ms", m_admLastBudget) : std::string("none"),
                    costAge >= 0 ? std::format("{:.0f} ms", costAge) : std::string("never"), late, pres + late));
            }
            // P343 (P342 item 7, trace only: the judgment above is unchanged, real lateness counts as before): the trace says
            // what this window was judged with and what it did not have: the swap state used (the last locked window's)
            // against the swap's own flags now (the trace atomics, set without the lock), and the last locked cost figures
            if (trOn) {
                const bool liveOpen = m_trSwapOpen.load(); const int64_t liveStart = m_trSwapQpc.load(), liveHo = m_trHandoverQpc.load();
                trBusyNote = std::format(" [lock busy {} windows: judged with the swap state of the last locked window {:.0f} ms ago (swap open {}{}), no live cost figures; swap excuse path: {}; "
                                         "the swap's own flags now: open {}{}{}; last locked full groups predicted {} against budget {}]",
                    m_admBusyRun, m_admLastLockedQpc ? QpcMs(q - m_admLastLockedQpc) : -1.0, swapOpen ? "yes" : "no", swapOpen && swapMs >= 0 ? std::format(", +{:.0f} ms", swapMs) : std::string(),
                    pm::BusySwapPathText(busyPath),
                    liveOpen ? "yes" : "no", liveOpen && liveStart ? std::format(", +{:.0f} ms since start", QpcMs(q - liveStart)) : std::string(),
                    liveOpen && liveHo ? std::format(", handover +{:.0f} ms ago", QpcMs(q - liveHo)) : std::string(),
                    m_admLastPredictedFull > 0 ? std::format("{:.1f} ms", m_admLastPredictedFull) : std::string("none"),
                    m_admLastBudget > 0 ? std::format("{:.1f} ms", m_admLastBudget) : std::string("none"));
            }
        }
    }
    if (statsOk) {   // P497: rung 2 polled from every locked window's stats; a busy-lock window keeps the last value
        const bool avail = pm::Rung2Available(st, true);
        if (avail != m_rung2Avail.load()) Log(std::format("FG ladder: rung 2 (VFG fast model, rate held) {} [P497]", avail ? "available" : "not available on this graph"));
        m_rung2Avail = avail;
        if (!avail && m_rungs.ctl.pos.rung2On) if (pm::LadderCtl nc = m_rungs.ctl; nc.pos.rung2On = false, LadderStore(nc)) { m_rungs.rung2Change = q; Log("FG ladder: rung 2 -> normal model (the fast model is not loaded on this graph; level 0 was already sent) [P497]"); }
    }
    {
        // P663: the half-step from its sources (k = the running graph k, one load; a busy-lock window uses the last locked
        // stats while the ladder epoch is the same). P667: the half is on (LadderAvailRoundA reads m_ladHalfPub with m_ladHalfFor)
        const pm::LadderHalfSrc hs{ m_halfGraphK.load(), m_halfStatsOk && m_halfStatsEpoch == pm::LadderUnpack(m_ladSeen).epoch, m_halfLiveMax,
                                    m_halfHandover, m_autoOwnsMult.load(), m_halfEvenFor.load(), m_halfPlanK };   // CAD-18: the graph k + plan (part B -> part A)
        const int half = pm::LadderHalfFromSrc(m_ladHalfPub, m_rungs.ctl.cap, hs);
        if (half != m_ladHalfPub) Log(std::format("FG ladder: half-step available: {} (applied {}x, live up to {}x{}, Auto owns the multiplier {}, even half for {}x) [P667]",
                                                  half > 0 ? std::format("{}x", half) : std::string("none"), hs.appliedMult, hs.liveMultMax, hs.statsOk ? "" : " (stale stats)",
                                                  hs.autoOwnsMult ? "yes" : "no", hs.evenFor));
        m_ladHalfPub = half; m_ladHalfFor = hs.appliedMult;
    }
    const double budget = (m_planStepMs > 0 ? m_planStepMs.load() : double(m_atpf) / 1e4) * pm::step::kParams.budgetFrac;
    double ratio = 2.2;
    if (st.fullCostWindowMs > 0 && st.reducedCostWindowMs > 0) ratio = std::clamp(st.fullCostWindowMs / st.reducedCostWindowMs, 1.6, 3.0);
    // round 6: the armed held-frame route's measured work (source repair, hold compose, the test) is GPU time the graph's
    // stage costs do not contain; it is added to every prediction as its own term (it does not scale with the group)
    const double routeMs = pm::RouteMeanMs(RouteCostOf(st, statsOk));
    m_admRouteMs = routeMs;
    double groupFull = -1;
    if (st.fullCostRecentN >= 8 && st.fullCostRecentMs > 0) groupFull = st.fullCostRecentMs;
    else if (st.reducedCostRecentN >= 8 && st.reducedCostRecentMs > 0) groupFull = st.reducedCostRecentMs * ratio;
    const double predictedFull = groupFull > 0 ? groupFull + routeMs : -1;
    const bool fullFits = predictedFull > 0 && predictedFull <= budget;
    if (statsOk) { m_admLastPredictedFull = predictedFull; m_admLastBudget = budget; m_admLastCostQpc = q; }   // P343: trace; P351: the busy-lock swap excuse
    {   // P455: the cost inputs of the screen gate and the CSV line; a busy-lock window uses the last locked figures when <= 1 s old
        row.statsOk = statsOk; row.busyRun = m_admBusyRun; row.fullRecentMs = st.fullCostRecentMs; row.fullRecentN = int(st.fullCostRecentN);
        row.reducedRecentMs = st.reducedCostRecentMs; row.reducedRecentN = int(st.reducedCostRecentN); row.ratio = ratio; row.routeMs = routeMs;
        row.predictedFull = predictedFull; row.budget = budget;
        row.costAgeMs = m_admLastCostQpc ? QpcMs(q - m_admLastCostQpc) : -1.0;
        const double pf = statsOk ? predictedFull : (row.costAgeMs >= 0 && row.costAgeMs <= 1000.0 ? m_admLastPredictedFull : -1.0);
        row.scr.costKnown = pf > 0; row.scr.costOver = pf > 0 && pf > budget;
        row.swapOpen = swapOpen; row.oldAttached = oldAttached; row.trOpen = trOpen; row.quickPhase = m_quickPhase.load();
        row.msSinceSwapStart = trStart ? QpcMs(q - trStart) : -1.0; row.msSinceHandover = trHo ? QpcMs(q - trHo) : -1.0;
        const int64_t td = m_lastTeardownQpc.load();
        row.msSinceTeardown = td ? QpcMs(q - td) : -1.0;
        row.scr.transition = swapOpen || oldAttached || row.quickPhase || trOpen || (td && row.msSinceTeardown < pm::kScrTeardownMs) || straddle;
        // P456: a straddling window: the expected figure would need the multiplier of the graph that delivered each frame,
        // which the filter does not record: unknown (expected 0), a transition window (never missing, no backstop count)
        if (straddle && row.scr.unknown == pm::ScrUnknown::No) row.scr.unknown = pm::ScrUnknown::Straddle;
        row.scr.expected = row.scr.qpOk && row.scr.unknown == pm::ScrUnknown::No ? pm::ScrExpected(pm::WindowStepMs(m_admLastPlan, level, m_planStepMs.load(), row.srcStepMs), row.mult, level, row.refreshHz, row.winMs) : 0;
    }
    // round 6 (F5): after a pair held whole, while the measured cost fits (PushMpcAdmission.h HoldExcuse)
    const int64_t wholeHolds = statsOk && (g_coreFeatures & PUSHCORE_FEATURE_ANIME_HOLD) && st.structSize >= offsetof(PushCoreStats, hudLockState) ? int64_t(st.holdFlashes) : -1;
    const bool holdExcused = m_holdExcuse.Window(wholeHolds, fullFits);
    row.holdExcused = holdExcused;   // P455: the CSV line
    // a06 / a07: the moves through the pure steps (pm::step, logic/auto/step/move.h): Plan, the one store, then Commit. This side fills the
    // facts, stores, sets the grace and the landing clock (other threads read both) and writes the lines
    pm::step::MoveFacts mf;
    {
        const uint32_t landSer = m_ladWakeSerial.load(); const int64_t landQ = m_ladLandQpc.load();   // P749: serial first, then the clock
        mf.q = q; mf.freq = QpcFreq(); mf.level = level; mf.rung2On = m_rung2On.load(); mf.fast = m_rung2Avail.load();
        mf.halfPub = m_ladHalfPub; mf.halfFor = m_ladHalfFor; mf.graphK = m_halfGraphK.load(); mf.costNext = m_ladderCostNext.load(); mf.anySwapOpen = trOpen || swapOpen;
        mf.landSerial = landSer; mf.pubFor = m_ladCostPubFor.load(); mf.sinceLandMs = landQ ? QpcMs(q - landQ) : pm::kPostLandHoldMs;
        mf.liftFits = m_ladLiftFits.load(); mf.fullFits = fullFits; mf.rateChanged = rateChanged; mf.pres = pres; mf.late = late;
        mf.predictedFull = predictedFull; mf.budget = budget; mf.reducedWindowMs = st.reducedCostWindowMs; mf.routeMs = routeMs;
        mf.reducedPredicted = ((st.reducedCostRecentN >= 8 && st.reducedCostRecentMs > 0) ? st.reducedCostRecentMs : groupFull / ratio) + routeMs;
    }
    using pm::step::Move;
    // P498 (d) / P659: the whole step in one store; false = the store lost to a new graph: no bookkeeping, hold, count or line
    auto carry = [&](const pm::step::Plan& mv, const char* dropped) {
        if (!LadderStore(mv.ctl)) { if (dropped) trace(dropped, -1); return false; }
        const pm::step::Done d = pm::step::Commit(m_ev, m_pace, m_rungs, mv, q, QpcFreq());
        if (d.grace >= 0) m_admGrace = d.grace;
        if (d.landBump) { m_ladLandQpc = Qpc(); m_ladWakeSerial++; }   // P795: the clock first, then the serial (as Rung2NewGraph): Auto republishes for the taken ask, no rung until then or 1 s
        level = mv.level;
        return true;
    };
    if (flushed) {
        const pm::step::Plan mv = pm::step::PlanFlush(m_ev, m_rungs, mf);
        const pm::LadderCtl& nc = mv.ctl;
        if (mv.kind == Move::RateRung2) {   // P498 (b): the lower per-frame cost first; a further confirmed bad window takes the FG step-down as usual
            if (!carry(mv, "rate change rung 2 dropped: a new graph came in")) return;
            admAction = "down (rate change, rung 2)";
            Log(std::format("FG ladder: playback rate change; full groups measured {:.1f} ms against the new budget {:.1f} ms -> rung 2: the VFG fast model, every generated frame kept (level 3 sent) [P498]",
                predictedFull, budget));
            trace("playback rate change: rung 2 (history reset)", -1);
            return;
        }
        if (mv.kind == Move::RateDown) {   // P645 (P630 decision 1): backstop-class, one backstop step per level up to the cost-sized target
            if (!carry(mv, "rate change step dropped: a new graph came in")) return;
            admAction = "down (rate change)";
            Log(std::format("FG admission: playback rate change; full groups measured {:.1f} ms against the new budget {:.1f} ms -> {} (reduced predicted {:.1f} ms)",
                predictedFull, budget, level == 1 ? "2X midpoints only (PushFPS reduced groups)" : "no generated frames", mv.reduced));
            trace("playback rate change: stepped down (history reset)", -1);
            return;
        }
        if (mv.kind == Move::FlushUp) {   // P645 (P630 decision 2): a held cap lands on the half (cap kept); none: full groups as before
            if (carry(mv, nullptr))
                Log(std::format("FG admission: flush; full groups predicted to fit ({:.1f} of {:.1f} ms) -> {}", predictedFull, budget, nc.pos.halfOn ? "the half-step (cap kept)" : "full groups"));
        } else if (level > 0) {
            Log(std::format("FG admission: flush; keeping {} (full groups predicted {:.1f} ms, budget {:.1f} ms)", level == 1 ? "2X midpoints" : "no generated frames", predictedFull, budget));
        }
        trace("flush or rate change (history reset)", -1);
        return;
    }
    // a06: the window through the pure step (pm::step::Classify, logic/auto/step/window.h): the exits in their order, the histories, the
    // suspicion and the screen gate; this side fills the facts, counts and writes the lines
    const bool screenOn = m_admQpState == 1 && !m_scrCnt.fallback;   // P456: the screen gate decides (not fallen back)
    const double msSinceHandover = trHo ? QpcMs(q - trHo) : -1.0;
    pm::step::WindowFacts wf;
    wf.q = q; wf.freq = QpcFreq(); wf.running = m_State == State_Running; wf.w.level = level; wf.grace = m_admGrace.load();
    wf.w.pres = pres; wf.w.late = late; wf.w.dropped = dropped; wf.w.lateRaw = rawW; wf.scr = row.scr; wf.screenOn = screenOn; wf.lateLoadHit = lateLoadHit;
    wf.w.holdExcused = holdExcused; wf.holdExempt = HoldExempt(); wf.heldNet = m_heldNet.active;
    wf.swap.open = swapOpen; wf.swap.oldAttached = oldAttached; wf.swap.traceOpen = trOpen; wf.swap.coreMs = swapMs; wf.swap.msSinceStart = trOpen && trStart ? QpcMs(q - trStart) : -1.0; wf.swap.msSinceHandover = msSinceHandover;
    wf.fullFits = fullFits; wf.busyJudged = busyJudged; wf.busyPath = busyPath;
    const pm::step::Window win = pm::step::Classify(m_ev, m_pace, wf);
    using pm::step::WinClass;
    if (win.cls == WinClass::NotRunning) { trace("not judged: not running (history reset)", -1); return; }
    // P460: the same window into the delivery check's own screen history (Auto loop reads the atomics)
    if (m_admQpState == 1 && !m_scrCnt.fallback) {
        m_capScr.Push(row.scr);
        m_capScrValidA = m_capScr.valid; m_capScrConfA = m_capScr.confirmed; m_capScrExpA = m_capScr.expected; m_capScrMissA = m_capScr.missing;
    }
    // the step down (P455: one place for every rule): the plan decided, this side stores and writes the line
    auto stepDown = [&](const pm::step::Plan& mv, const char* rule) {
        if (mv.kind == Move::Held) {   // P648 / P681 / P749: no step, reset, count or trace row
            if (mv.postLand && m_ladHoldLogged != mf.landSerial) { m_ladHoldLogged = mf.landSerial; Log("FG ladder: a landing or an upscaler give-up came in and Auto has not republished the upscaler step yet -> no rung for up to 1 s [P749/P773]"); }
            return;
        }
        if (!carry(mv, "step down dropped: a new graph came in")) return;
        const uint32_t p = mv.pres, l = mv.late; const int nWin = mv.wins; const pm::LadderCtl& nc = mv.ctl;
        if (mv.kind == Move::Withdrawn) {   // P795: a bad window withdrew a held lowering: no step; the P773 end path
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> the held {} ask lowering is withdrawn (cap code {} keeps running, no failure); the next bad window asks the upscaler step first [P795]",
                l, p + l, 0.25 * nWin, pm::LadderStepName(nc.costTaken), nc.costTaken));
            admAction = "down (held lowering withdrawn)";
            trace("held upscaler lowering withdrawn (rate held)", 2);
            return;
        }
        if (mv.costReleased)
            Log(std::format("FG ladder: a severe window with the upscaler step pending and its swap open past the {:.0f} ms swap hold -> the next rung is taken; the upscaler step stays pending (give-up after {:.0f} s) [P738]",
                pm::kSwapHoldMaxMs, pm::kCostSwapMaxMs / 1000.0));
        if (mv.kind == Move::CostAsk) {   // P681 (B2a): a fresh cost ask: position and rate unchanged
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> {} step asked (cap code {}: a cheaper per-frame graph at the same frame rate; no frame-rate step while it is pending except a severe window past the swap hold [P738], give-up after {:.0f} s) [P681: {}]",
                l, p + l, 0.25 * nWin, pm::LadderStepName(nc.costAsk), nc.costAsk, pm::kCostPendingMaxMs / 1000.0, rule));
            admAction = "down (upscaler step)";
            trace("upscaler step asked (rate held)", 2);
            return;
        }
        if (mv.kind == Move::Rung2) {   // P497: rung 2 first where available, the FG step-down last
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> rung 2: the VFG fast model, every generated frame kept (level 3 sent; back to the normal model after {:.0f} s clean, re-trips {} [P508]; full groups measured {:.1f} ms, budget {:.1f} ms) [P497: {}]",
                l, p + l, 0.25 * nWin, pm::Rung2UpCleanWinsFor(m_rungs.rung2.count) * 0.25, m_rungs.rung2.count, predictedFull, budget, rule));
            admAction = "down (rung 2)";
            trace("stepped down to rung 2 (fast model, rate held)", 2);
            return;
        }
        Log(std::format("FG admission: {} of {} generated frames late in {:.2f} s -> {} (next predicted step up after {:.0f} s; full groups measured {:.1f} ms{}, budget {:.1f} ms) [P370: last window late by the old stamp {}, held on time {}; totals {} / {}; exemption {}] [P455: {}; screen this window {} of {} expected frames missing (drawn +{}, dropped in renderer +{}); suspicions held back so far {}]",
            l, p + l, 0.25 * nWin, level == 1 ? "2X midpoints only (PushFPS reduced groups)" : "no generated frames", m_pace.backoffS, predictedFull, routeMs > 0 ? std::format(" with the held-frame route's {:.1f} ms", routeMs) : std::string(), budget,
            rawW, heldW, m_lateDeliveredRaw, m_heldOnTime, HoldExempt() ? (m_heldNetOn.load() ? "on, safety net ON (held frames count)" : "on") : "off (old rule)",
            rule, row.scr.qpOk ? int64_t(row.scr.expected) - int64_t(row.scr.drawn) + int64_t(row.scr.rdrop) : -1, row.scr.expected, row.scr.drawn, row.scr.rdrop, m_scrSuspicionsHeld));
        admAction = "down";
        trace("stepped down", 2);
    };
    const double swapOpenMs = win.swapOpenMs; const pm::LadderWinPath winPath = win.path;
    if ((trOpen || swapOpen) && winPath == pm::LadderWinPath::Judge && m_admHoldCapLoggedId != trId) {
        m_admHoldCapLoggedId = trId;
        Log(swapOpenMs >= 0.0
            ? std::format("FG admission: {} open for {:.0f} ms, past the {:.0f} ms swap hold: windows judged by the P289 / P302 rules again (severe and late windows count) [P729]",
                  trQuick ? "quick start" : "swap", swapOpenMs, pm::kSwapHoldMaxMs)
            : std::string("FG admission: a swap is open but its age is unknown: no swap hold, windows judged by the P289 / P302 rules [P729]"));
    }
    if (win.cls == WinClass::Backstop) {
        row.gate = pm::ScrWhy::Catastrophic; ++m_scrCatastrophic;
        stepDown(pm::step::PlanDown(m_ev, m_rungs, mf, true, false), "catastrophic backstop: more than half the frames missing on screen for 2 s (steps even inside a swap)");
        return;
    }
    if (pm::AdmissionOverlapPastCap(oldAttached, msSinceHandover) && m_admOverlapCapLoggedId != trId) {
        // P302 (P299 review 5): an old graph still attached past the cap: its windows are judged normally from here
        m_admOverlapCapLoggedId = trId;
        Log(std::format("FG admission: {} overlap past the {:.0f} ms cap ({:.0f} ms since the handover, old graph still attached): windows judged by the normal rules (the swap hold ended {:.0f} ms after the swap start) [P729]",
            trQuick ? "quick start" : "swap", pm::kOverlapLeftOutCapMs, msSinceHandover, pm::kSwapHoldMaxMs));
        if (trOn) Log(std::format("FG admission trace: overlap cap {:.0f} ms reached, judged normally from here", pm::kOverlapLeftOutCapMs));
    }
    if (win.cls == WinClass::Overlap) { trace(pm::AdmissionOverlapLeftOut(oldAttached, swapOpen, msSinceHandover), 2); return; }   // P289
    if (win.cls == WinClass::HoldExcuse) {
        // a pair held whole, not a group over the GPU budget: this window is left out (the ones before it are kept); its
        // late frames are counted apart, and it is no clean window for a step up either
        m_lateExcused += late;
        if (m_admExcuseLogs++ < 8)
            Log(std::format("FG admission: {} of {} generated frames late ({} dropped) after a pair held whole (a flash / impact hold) while full groups measured {:.1f} ms fit the budget {:.1f} ms: not counted",
                late, pres + late, dropped, predictedFull, budget));
        trace("left out: hold excuse", 0);
        return;
    }
    if (win.graceUsed) --m_admGrace;
    if (win.cls == WinClass::Grace) { trace("grace window, left out (not severe)", 2); return; }
    if (win.severe) trSevere = true;   // P282: trace only
    if (win.cls == WinClass::SwapExcuse) {   // P289: start..handover, <= 3.5 s (P351: a busy-lock window takes the fallback's path)
        trExcused = true;
        // P278 (PushMpcAdmission.h SwapExcused): a new graph opens beside this one (the idle quick graph closes first): its
        // creation work makes a few generated frames late while the measured cost fits; the window is left out (the ones
        // before it are kept), counted apart, and is no clean window for a step up either. A severe window, or one past
        // the handover or 3.5 s into the swap (P289), counts as before
        m_lateExcused += late; m_admSwapLate += late; ++m_admSwapWins;
        if (m_admSwapLogs++ < 8)
            Log(std::format("FG admission: {} of {} generated frames late ({} dropped) while the swap's new graph opens, full groups measured {:.1f} ms fit the budget {:.1f} ms: not counted ({} late in {} window(s) of this swap so far){}",
                late, pres + late, dropped, busyJudged ? m_admLastPredictedFull : predictedFull, busyJudged ? m_admLastBudget : budget, m_admSwapLate, m_admSwapWins,
                busyJudged ? " [core lock busy: live swap flags, last locked cost figures]" : ""));
        trace(busyJudged ? "left out: swap excuse (lock busy: live swap flags, last locked costs)" : "left out: swap excuse", 2);
        return;
    }
    if (win.cls == WinClass::SwapHold) {
        // P726 (orchestrator 12-06): a swap is open (any: start..retire or abandon, the quick start included): the ladder takes no step at all
        // (no cost rung, half, 2X, rung 2, frame-rate rung or up-step) and this window is not counted (it measures the swap transient);
        // supersedes the P289 3.5 s / severe and P302 past-cap rules while the swap stays open, for at most kSwapHoldMaxMs (P729). The backstop above stays armed
        trace("left out: a swap is open, the ladder takes no step [P726]", 2);
        return;
    }
    const bool probing = win.probing, suspicion = win.suspicion, bad = win.bad; const pm::ScrWhy gate = win.gate;
    row.suspicion = suspicion; row.gate = gate; row.probing = probing;
    if (suspicion && !bad) ++m_scrSuspicionsHeld;
    if (win.oldWouldStep) {
        // P376 (P375 critic a): log only, nothing changes: the old rule would have stepped down here
        ++m_oldWouldStep;
        if (m_oldStepGate.Allow(QpcMs(q), 5000.0))
            Log(std::format("FG admission: the old rule would have stepped down here: {} of {} generated frames late by the old stamp in {:.2f} s ({} by the rule in use); no step down (held-on-time rule) [P376: would-be step-downs {}, lines held back since the last {}]",
                win.oldLate, win.oldPres + win.oldLate, 0.25 * win.oldN, win.oldHeld, m_oldWouldStep, m_oldStepGate.TakeHeld()));
    }
    const pm::step::Plan mv = pm::step::PlanJudged(m_ev, m_pace, m_rungs, win, mf);
    if (pm::step::IsDown(mv.kind)) {
        stepDown(mv, lateLoadHit ? "TEST ONLY PUSHMPC_TEST_LATE_LOAD window: the delivery counts decide (screen gate bypassed) [P504]" : screenOn ? pm::ScrWhyText(gate) : m_admQpState == 1 ? "delivery counts (the renderer's counters stood still: fell back for this stream)" : "delivery counts (the renderer has no IQualProp counters)");
        return;
    }
    const pm::LadderCtl& nc = mv.ctl; const int goodWas = mv.good, takenWas = mv.takenWas, rung2Need = mv.need; const char* why = mv.why;
    if (mv.kind == Move::HalfUp) {   // P645: half -> up (damped, after a re-trip only on Auto's measured fit; lifts the cap)
        if (!carry(mv, "half up dropped: a new graph came in")) return;
        admAction = "up (half off)";
        Log(std::format("FG ladder: {:.2f} s clean on the half-step -> {} (the cap lifted) [P645]", goodWas * 0.25, nc.pos.rung2On ? "full groups on rung 2 (VFG fast model)" : "full groups"));
        trace("stepped up from the half", 2);
        return;
    }
    if (mv.kind == Move::Rung2Up) {   // P497: rung 2 back to the normal model (its cost is not measurable while the fast model runs)
        if (!carry(mv, "rung 2 return dropped: a new graph came in")) return;
        admAction = "up (rung 2 off)";
        Log(std::format("FG ladder: {:.2f} s clean on rung 2{} -> the normal model, full groups (predicted {:.1f} ms on the fast model, budget {:.1f} ms) [P497]",
            goodWas * 0.25, goodWas >= rung2Need ? "" : " (30 s probe) [P498]", predictedFull, budget));
        trace("stepped up from rung 2", 2);
        return;
    }
    if (mv.kind == Move::AskLowered) {   // P756 (C1): last in the recovery: the upscaler ask comes down one code; code 1 -> the memory clears
        if (!carry(mv, "upscaler ask lower dropped: a new graph came in")) return;
        admAction = "up (upscaler ask lowered)";
        if (nc.costPending) Log(std::format("FG ladder: {:.2f} s clean at full groups -> {} ask lowered one code ({} -> {}: the dearer per-frame graph is asked; a give-up keeps the cheaper graph) [P756]", goodWas * 0.25, pm::LadderStepName(takenWas), takenWas, nc.costAsk));
        else Log(std::format("FG ladder: {:.2f} s clean at full groups -> {} ask cleared (code {} -> none: Auto plans without the cap) [P756]", goodWas * 0.25, pm::LadderStepName(takenWas), takenWas));
        trace("upscaler ask lowered", 2);
        return;
    }
    if (mv.kind == Move::Up) {   // P640: a frame-rate level up through the ladder controller
        if (!carry(mv, "step up dropped: a new graph came in")) return;
        admAction = "up";
        Log(std::format("FG admission: {} -> {} (full groups predicted {:.1f} ms{}, budget {:.1f} ms, ratio {:.2f})", why, level == 0 ? (nc.pos.rung2On ? "full groups on rung 2 (VFG fast model) [P497]" : "full groups") : "2X midpoints", predictedFull,
                routeMs > 0 ? std::format(" with the held-frame route's {:.1f} ms", routeMs) : std::string(), budget, ratio));
        trace("stepped up", 2);
        return;
    }
    trace("history pushed, keep", 2);
}
pm::Choice CPushMpcFilter::DecideNow(const pm::Settings& s, const pm::Display& d)
{
    if (!m_learnedLoaded) LoadLearned();
    pm::Costs c; pm::Gpu g; pm::Running run;
    { std::lock_guard<std::mutex> lk(m_autoLock); c = m_costs; g = m_gpu; run = RunningNow(LadNow()); }
    return pm::Decide(s, SourceInfo(), d, c, g, run);
}
using pm::KnownFg;
using pm::MethodOf;
// P583 (E): FG quality as an "up is better" rank for the lateral rule (VFG and PushFlow only; other methods: -1 = no lateral)
static int LateralRank(const PushCoreSettings& a)
{
    const pm::FgMethod m = MethodOf(a.fgBackend);
    return m == pm::FgMethod::Vfg ? int(a.vfgQuality) : m == pm::FgMethod::PushFlow ? int(a.fgTier) : -1;
}
CPushMpcFilter::PlanSettings CPushMpcFilter::ToCore(const pm::Settings& s, const pm::Choice& c, const pm::Display& d)   // d: the display c was decided on
{
    pm::CoreIn in;   // logic/settings/to_core.h: the one translation, with this filter's facts
    in.features = g_coreFeatures; in.features2 = g_coreFeatures2; in.display = &d; in.visW = uint32_t(m_visW); in.visH = uint32_t(m_visH);
    { std::lock_guard<std::mutex> lk(m_fmtLock); in.hdrOut = IsHdrFmt(m_outFmt.fmt); }
    in.srcHdr = InputHdr(); in.displayPeak = dxgiPeak_;
    in.subtitleAutoUnlock = pmu::ReadUnlockMode(pmu::Unlock::SubtitleHoldAuto) != pmu::UnlockMode::Off;
    return pm::ToCore<PlanSettings>(s, c, in);
}
static bool IsUpgrade(const PushCoreSettings& from, const PushCoreSettings& to)
{
    return to.multiplier > from.multiplier || (to.sr && (!from.sr || to.srQuality > from.srQuality || (to.multiplier >= from.multiplier && pm::LeavesLastResort(from.srMethod, to.srMethod)))) || (to.nr && !from.nr) ||
           (to.nr && from.nr && pm::NrSizeRank(int(to.nrSize)) > pm::NrSizeRank(int(from.nrSize))) ||   // NRS7: a larger NR work size
           (to.multiplier == from.multiplier && to.fgBackend == from.fgBackend && (to.vfgQuality > from.vfgQuality || to.fgTier > from.fgTier || (from.fgLite && !to.fgLite)));
}
// P258: the two differ in the hold flags and in nothing else pushcore's live path rebuilds for (PushCoreGpu.cpp
// applySettingsLive's list; plus a higher multiplier or another sr / nr / HDR stage, which rebuild too)
static bool HoldsOnlyRebuild(const PushCoreSettings& cur, const PushCoreSettings& next)
{
    return next.holdFlags != cur.holdFlags && next.fgBackend == cur.fgBackend && next.srMethod == cur.srMethod && next.fgTier == cur.fgTier &&
           next.animationMode == cur.animationMode && next.animeSrModel == cur.animeSrModel && (next.cutGuard != 0) == (cur.cutGuard != 0) &&
           (next.subtitleHold != 0) == (cur.subtitleHold != 0) && (next.heldFrames != 0) == (cur.heldFrames != 0) && (next.hudLock != 0) == (cur.hudLock != 0) &&
           next.multiplier <= cur.multiplier && next.sr == cur.sr && next.nr == cur.nr && pm::NrSameDials(next, cur) && next.videoHdr == cur.videoHdr && next.srTarget == cur.srTarget && pm::wire::SameGraph(next, cur);
}
void CPushMpcFilter::PublishNotes(const pm::Settings& s, const pm::Choice& c)
{
    if (!s.enable) { SetNotes(L"off (PushMPC is off)", L"off (PushMPC is off)", L"off (PushMPC is off)", L"off (PushMPC is off)"); return; }
    std::wstring hdr = c.hdrNote;
    bool hdrFmt = false;
    { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); }
    if (c.hdr && !hdrFmt && m_mode != Mode::None && !InputHdr()) hdr = L"off for this file (Windows HDR came on after it was opened; reopen the file)";
    // an HDR source: who tone-maps it for this file (decided when the player connected)
    if (InputHdr() && !m_display.hdr) hdr += m_coreToneMap ? L"; tone-mapped to SDR by PushMPC" : L"; tone-mapped to SDR by the renderer";
    std::wstring deband = c.debandNote;
    if (c.deband) {
        const double ms = m_debandMsNow.load();
        deband += std::format(L" ({} strength{})", pm::DebandStrengthStr(pm::DebandStrength(c.debandStrength)),
                              ms > 0 ? std::format(L", {:.2f} ms per frame", ms) : std::wstring());
    }
    SetNotes(c.smootherNote, c.animeSrNote.empty() ? c.sharperNote : c.sharperNote + L"; anime upscaler: " + c.animeSrNote, c.cleanNote, hdr, deband);
}
void CPushMpcFilter::LogChoice(const char* why, const pm::Choice& c)
{
    Log(std::format("Auto ({}): frame generation {} [stopped at: {}]; sharpen {}{}; Neural Rendering {}; SDR to HDR {}; deband {}; animation {}; output {}x{}; predicted {:.1f} ms{} of {:.1f} ms budget; "
        "HDR to SDR {} (connected: {}); display {} {:.3f} Hz HDR {} VRR {} ({}) {}; GPU {} ({}, prior factor {:.1f})",
        why, Narrow(c.smootherNote), Narrow(c.stoppedAt), Narrow(c.sharperNote), c.animeSrNote.empty() ? std::string() : "; anime upscaler: " + Narrow(c.animeSrNote), Narrow(c.cleanNote), Narrow(c.hdrNote), Narrow(c.debandNote + L"; grain removal: " + c.grainNote), Narrow(c.animNote), c.outW, c.outH, c.predictedMs,
        c.routeMs > 0 ? std::format(" (with the armed held-frame route's measured {:.1f} ms)", c.routeMs) : std::string(), c.budgetMs,
        c.toneMapNote.empty() ? "-" : Narrow(c.toneMapNote), !InputHdr() ? "-" : m_coreToneMap ? "PushMPC" : "the renderer",
        Narrow(m_display.name), m_display.refreshHz, m_display.hdr ? "on" : "off", m_display.vrr ? "on" : "off", Narrow(m_display.vrrHow), m_display.fullscreen ? "fullscreen" : "windowed",
        Narrow(m_gpu.name), Narrow(pm::FamilyName(m_gpu.family)), m_costs.card));
}
void CPushMpcFilter::StartAuto()
{
    ShowChoiceOnce();
    if (m_autoThread.joinable()) return;
    m_hAutoStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_autoThread = std::thread([this] { AutoLoop(); });
}
void CPushMpcFilter::StopAuto()
{
    if (m_hAutoStop) SetEvent(m_hAutoStop);
    if (m_autoThread.joinable()) m_autoThread.join();
    if (m_hAutoStop) { CloseHandle(m_hAutoStop); m_hAutoStop = nullptr; }
    SaveLearned();
}
// Once a second: the settings (the page or the registry), the window's display (monitor, refresh rate, Windows HDR, VRR),
// the playback rate, what pushcore really runs and the learned costs. A change of the settings, the display or the rate
// applies at once; a choice that only the measured costs change applies after 10 s on the current graph, at most every
// 20 s, an upgrade only with 5 % to spare, and an upgrade after which the admission (the step-down safety net) had to step
// down within 10 s is taken back and not tried again for 5 minutes. Applying = pushcore_setSettings + the reload path.
void CPushMpcFilter::AutoLoop()
{
    HWND wnd = nullptr;
    uint32_t tick = 0, benchSeen = g_benchSerial.load();
    uint64_t lastDelivered = m_delivered.load();
    int64_t lastQpc = Qpc();
    int64_t ladLatchTd = 0; m_ladSwapLatch = false;
    pm::LiveAccum ladAcc; int64_t ladPrevQ = 0, ladTdSeen = 0, ladAskQpc = 0;   // P607: accumulated live-rung time; apply asked while latched
    PlanSettings beforeUpgrade = {};
    pm::LadderWord ladTickWord; pm::LadderCapRead ladCapRead; int builtMultNow = 0, runK = 0;   // P667: the tick's one ladder-word read, the cap Decide got, the built multiplier
    uint32_t rateSeen = m_rateSerial.load(), rateWoke = rateSeen, ladWoke = m_ladWakeSerial.load(), ladSerTick = 0, ladDropSeen = m_planDropSerial.load();
    uint32_t displayWoke = m_displays.Changes(), dropWoke = ladDropSeen;   // displayWoke: another display answer wakes the tick (a plan made from the old one is made again); P773: tickWait's own copy (ladDropSeen moves only in the tick body; comparing it would spin after an early continue)
    // W3c-2: Neural Rendering Auto's cut hold. nrCuts: one monotone scene-cut count from per-source deltas (the meter's
    // cut-closed shots; pushcore's cut guard count, which counts only with frame generation: a lower reading = a new core,
    // re-based without adding, so a core reset never swallows a meter cut of the same tick)
    pm::NrCutHold nrHold; uint64_t nrCuts = 0, nrMeterSeen = m_nrMeterCuts.load(), nrCoreSeen = 0, nrCoreNow = 0; bool nrCoreRead = false;
    uint64_t nrCutWoke = nrMeterSeen;   // tickWait's own copy: a meter cut during a hold wakes the tick (no 1 s wait)
    // one tick a second; a playback-rate change wakes it within 50 ms (round 2, F9: it waited up to 1 s on the old graph); P745: so does a
    // ladder new graph / epoch-only landing (the cost code it zeroed is republished at once, not up to 1 s later); P773: and a cost give-up
    // (the same serial) and a P765 plan drop (the replan under the ask comes at once)
    auto tickWait = [&]() {
        for (int i = 0; i < 20; ++i) {
            if (WaitForSingleObject(m_hAutoStop, 50) != WAIT_TIMEOUT) return false;
            const uint32_t rNow = m_rateSerial.load(), lNow = m_ladWakeSerial.load(), dNow = m_planDropSerial.load(), sNow = m_displays.Changes();
            if (pm::AutoTickWakes(rateWoke, rNow, ladWoke, lNow, dropWoke, dNow) || sNow != displayWoke) { rateWoke = rNow; ladWoke = lNow; dropWoke = dNow; displayWoke = sNow; return true; }
            if (const uint64_t cNow = m_nrMeterCuts.load(); cNow != nrCutWoke) { nrCutWoke = cNow; if (nrHold.state == 1) return true; }   // W3c-2
        }
        return true;
    };
    while (tickWait()) {
        ++tick;
        pm::AutoTag recTag;   // S2a: the tick's record row (log-only), written at every exit of the tick; S2a-2: the actions + Decide's inputs
        pm::AtExit recRow{ [&] { pm::AdmCsvRow r; pm::AdmRec x; x.ev = "plan"; x.flags = RecFlags() | (m_quickPhase ? pm::kRecQuick : 0); x.ladWord = m_ladWord.load(); r.qpcMs = QpcMs(Qpc()); r.level = m_fgLevel.load(); r.mult = m_mult.load(); r.refreshHz = m_leadHz.load(); x.dec = recTag.dec; pm::AdmRecWrite(m_admCsv, r, x, recTag.Action().c_str(), recTag.why.c_str()); } };
        if (m_quickPhase) continue;   // fast start: Auto measures and decides on the full graph, after the handover
        if (!wnd || !IsWindow(wnd)) wnd = pm::PlayerWindow();
        pm::Settings s;
        { std::lock_guard<std::mutex> lk(m_autoLock); s = m_appliedSettings; }
        const uint32_t serial = g_settingsSerial.load();
        if (serial != m_settingsSeen || tick % 2 == 0) {
            m_settingsSeen = serial;
            s = pm::LoadSettings();
            std::wstring e; if (EnvStr(L"Enable", e)) s.enable = _wtoi(e.c_str()) != 0;
        }
        // the artifact meter (shadow mode) samples only while a rule it would key is on Auto
        // W3c-2: and while Neural Rendering is on its Auto (the meter's cut-closed shots are its hold's cut signal at 1x)
        m_artInPlay = s.enable && (s.cleanUp == pm::kAuto || s.cleanUp == pm::kNrAuto || s.deband == pm::kAuto || s.vsrStyle == pm::VsrStyle::Auto || s.hdrBoost == pm::HdrBoost::Auto);
        if (g_benchSerial.load() != benchSeen) { benchSeen = g_benchSerial.load(); m_learnedLoaded = false; LoadLearned(); m_lastCostChangeQpc = 0; }
        m_displays.Ask({ wnd, s.vrr, m_gpu.nvidia() });
        const auto seen = m_displays.Latest(); if (!seen) continue;   // never waits for the driver (platform/display/reader.h); the open has had an answer
        const pm::Display& d = seen->d;
        m_leadHz = d.refreshHz;   // P71: the deliverer's lead follows the window's display (a move, a mode change)
        {
            // the deband pass's measured cost and what pushcore runs (its own fallback when a method did not start)
            PushCoreStats st = { sizeof(st) };
            bool ok = false;
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core && !m_faulted) ok = m_api->stats(m_core, &st) == PUSHCORE_OK; }
            m_debandMsNow = ok && st.debandActive ? st.debandMs : -1.0;
            nrCoreRead = ok && (g_coreFeatures & PUSHCORE_FEATURE_CUT_COUNT); nrCoreNow = nrCoreRead ? st.cutGuardCuts : 0;   // W3c-2
            builtMultNow = pm::LadderLiveMultMax(ok, st.structSize, PUSHCORE_STATS_SIZE_LIVE_MULT, st.liveMultiplierMax);   // P667: LadderTrialIsSwap's live ceiling; CAD-19: the core's one owner (heldGraphMultiplier is the running per-span k: part A on a 5x graph read 4, so the live 4 -> 5 raise read as a swap and dropped the ladder cap)
            const bool animeSrRuns = ok && (g_coreFeatures & PUSHCORE_FEATURE_ANIME_SR) && st.animeSrModel < uint32_t(pm::kAnimeSrModels) && st.animeSrMs > 0;
            m_animeSrModelNow = animeSrRuns ? int(st.animeSrModel) : -1; m_animeSrMsNow = animeSrRuns ? double(st.animeSrMs) : -1.0;
            {
                // round 10 ("Count the cost"): the armed held-frame route's measured work, for Decide's own term
                // (Source.route), through pm::RouteWatch (PushMpcAuto.h): counted one share window after the arm, only
                // ever higher while it stays armed, gone at the gate's disarm. Only a read of the running full graph
                // counts: during a reload (its warm-up reports the route not armed) or before the next settings are in,
                // nothing changes, so the rebuild for a new multiplier is never taken for a disarm (the gate itself
                // stays across pushcore_reload).
                const bool valid = ok && st.structSize >= PUSHCORE_STATS_SIZE_ROUTE_COST && m_mode == Mode::Active && !m_reloading && !m_settingsPending && !m_faulted;
                const pm::RouteCost rc = RouteCostOf(st, ok);
                pm::RouteWatch::Event ev;
                bool remembered = false; pm::RouteCost term;
                { std::lock_guard<std::mutex> lk(m_routeLock); ev = m_route.Observe(valid, valid && st.routeArmed != 0, rc, QpcMs(Qpc()) / 1000.0); remembered = m_route.Remembered(); term = m_route.Term(); }
                // round 15a: an arm again in this file counts the term an earlier arm measured at once (RouteWatch::Remembered)
                const pm::RouteCost& shown = ev == pm::RouteWatch::Event::Counted && remembered ? term : rc;
                if (ev == pm::RouteWatch::Event::Counted || ev == pm::RouteWatch::Event::Gone) m_qpPollReq = true;   // P370: log-only renderer counters
                if (ev == pm::RouteWatch::Event::Counted) recTag(pm::kActRoute), Log(std::format("Auto: the held-frame route is armed and measured ({:.1f} ms per source frame{}: test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it",
                                                                     pm::RouteMeanMs(shown), remembered ? ", the highest an earlier arm of this file measured (this arm's readings replace it when higher)" : "",
                                                                     std::max(0.0, shown.testMs), std::max(0.0, shown.repairMs), 100.0 * shown.repairShare, std::max(0.0, shown.composeMs), 100.0 * shown.composeShare, shown.lineInCompose ? ", line art in it" : ""));
                else if (ev == pm::RouteWatch::Event::Gone) recTag(pm::kActRoute), Log("Auto: the held-frame route disarmed (no held drawings now): its cost is no longer counted; nothing applies at once");
                else if (ev == pm::RouteWatch::Event::Grew) recTag(pm::kActRoute), Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms per source frame (test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it (a lower multiplier applies at once)",
                                                                            pm::RouteMeanMs(rc), std::max(0.0, rc.testMs), std::max(0.0, rc.repairMs), 100.0 * rc.repairShare, std::max(0.0, rc.composeMs), 100.0 * rc.composeShare, rc.lineInCompose ? ", line art in it" : ""));
            }
            if (ok && (g_coreFeatures & PUSHCORE_FEATURE_FG_METHODS)) {
                const bool changed = st.fgBackend != m_fgRun;
                m_fgRun = st.fgBackend; m_srRun = st.srMethod; m_cutGuardRun = st.cutGuardActive != 0; m_fgRunNote = Widen(st.fgNote);
                if (g_coreFeatures & PUSHCORE_FEATURE_SUBTITLE_HOLD) { m_subtitleState = st.subtitleHoldState; m_subtitlePixels = st.subtitleHoldPixels; }
                if (g_coreFeatures & PUSHCORE_FEATURE_HUD_LOCK) { m_hudState = st.hudLockState; m_hudPixels = st.hudLockPixels; }
                if ((g_coreFeatures & PUSHCORE_FEATURE_HELD_FRAMES) && st.heldActive && st.heldTested >= 96) {
                    // ~4 s of frames tested: the share of held drawings (the latest: ContentDetect's per-shot class with
                    // its hysteresis decides first; this is the fallback until it has decided)
                    const double share = st.heldRatioPermille / 1000.0;
                    m_heldShare = share;
                    if (!m_heldLogged && share >= pm::kAnimationHeldShare) {
                        m_heldLogged = true;
                        Log(std::format("held drawings: {:.1f} % of the last {} frames (animation); re-timed spans {}, held frames given no graph pair {}, graph {}x",
                                        share * 100.0, st.heldTested, st.heldSpans, st.heldDropped, st.heldGraphMultiplier));
                    }
                }
                if (changed && st.fgFallback) {
                    // the method Auto asked for did not start on this GPU: not offered again in this session
                    PushCoreSettings asked;
                    { std::lock_guard<std::mutex> lk(m_autoLock); asked = m_applied; }
                    const pm::FgMethod bad = MethodOf(asked.fgBackend);
                    if (bad != pm::FgMethod::Auto && asked.fgBackend != st.fgBackend) {
                        std::lock_guard<std::mutex> lk(m_autoLock);
                        m_gpu.available &= ~(1u << pm::CapOf(bad));
                        m_gpu.reason[pm::CapOf(bad)] = L"did not start here (" + m_fgRunNote + L")";
                        { std::lock_guard<std::mutex> sl(g_statusLock); g_gpu = m_gpu; }
                        LogW(std::format(L"Auto: {} did not start ({}); pushcore runs {}; not chosen again in this session", pm::FgMethodLabel(bad, m_gpu), m_fgRunNote,
                                         pm::FgMethodLabel(MethodOf(st.fgBackend), m_gpu)));
                    }
                }
            }
        }
        LearnCosts();
        if (tick % 30 == 0) SaveLearned();
        if (m_mode == Mode::Active && s.smoother == pm::kAuto) {
            // the delivery check: generated frames late or dropped at this multiplier although the GPU timings fit -> one
            // step lower for the rest of this file (DeliveryOverloaded); windows within 5 s of a start, rebuild or seek do not count,
            // nor (round 6) the frames late in the admission's hold-compose windows (PushMpcAdmission.h) or the end drain
            // after the stream's EndOfStream (the last frames, not steady delivery)
            const int64_t nq = Qpc();
            const uint64_t excused = m_lateExcused.load(), lateAll = m_dropGen + m_lateDelivered;
            const uint64_t late = lateAll - std::min(excused, lateAll), gen = m_delGen;
            int64_t gq; PushCoreSettings ap; { std::lock_guard<std::mutex> lk(m_autoLock); gq = m_graphQpc; ap = m_applied; }
            const bool settle = QpcMs(nq - std::max({ gq, m_flushStartQpc, m_activeQpc })) < 5000.0 || m_fgRun > PUSHCORE_FG_NVOF || m_eosSeen.load();
            // P376: the old count (late by the old stamp) for the counterfactual cap line; the excused frames are taken off
            // it too (they are counted in the rule in use, so the old figure is if anything a little high)
            const uint64_t lateOldAll = m_dropGen + m_lateDeliveredRaw, lateOld = lateOldAll - std::min(excused, lateOldAll);
            // P460: the screen evidence (delivery thread, cumulative) at this tick
            const uint64_t scrValid = m_capScrValidA.load(), scrConf = m_capScrConfA.load(), scrExp = m_capScrExpA.load(), scrMiss = m_capScrMissA.load();
            if (!m_capWinQpc || settle) { m_capWinQpc = nq; m_capLate = late; m_capGen = gen; m_capLateOld = lateOld; m_capScrValid0 = scrValid; m_capScrConf0 = scrConf; m_capScrExp0 = scrExp; m_capScrMiss0 = scrMiss; }
            else if (QpcMs(nq - m_capWinQpc) >= 10000.0) {
                const uint64_t dl = late - m_capLate, dg = gen - m_capGen;
                const bool lateNow = pm::DeliveryOverloaded(dl, dg);
                // P460: late frames cap only when the screen confirms them (P455 threshold over this window); no screen evidence -> today's rule
                const uint64_t dsv = scrValid - m_capScrValid0, dsc = scrConf - m_capScrConf0, dse = scrExp - m_capScrExp0, dsm = scrMiss - m_capScrMiss0;
                const bool lateConf = pm::DeliveryCapConfirmed(lateNow, dsv, dsc);
                if (lateNow && !lateConf && ap.multiplier > 2 && (!m_capState.cap || int(ap.multiplier) <= m_capState.cap)) {
                    ++m_capUnconfirmed;
                    if (m_capUnconfGate.Allow(QpcMs(nq), 30000.0))
                        recTag(pm::kActNoCap), Log(std::format("Auto: {} of {} generated frames came late in 10 s at {}x, but the screen was full ({} of {} shown): no cap [P459/P460: screen windows {}, confirming 0; not confirmed so far {}, lines held back since the last {}]",
                            dl, dg, ap.multiplier, dse - std::min(dsm, dse), dse, dsv, m_capUnconfirmed, m_capUnconfGate.TakeHeld()));
                }
                const bool over = lateConf && ap.multiplier > 2 && (!m_capState.cap || int(ap.multiplier) <= m_capState.cap);
                const uint64_t dlOld = lateOld >= m_capLateOld ? lateOld - m_capLateOld : 0;
                if (HoldExempt() && !m_heldNetOn.load() && !lateNow && pm::DeliveryOverloaded(dlOld, dg) && ap.multiplier > 2 && (!m_capState.cap || int(ap.multiplier) <= m_capState.cap)) {
                    // P376 (P375 critic a): log only, nothing changes: the old rule would have capped Auto here
                    ++m_oldWouldCap;
                    if (m_oldCapGate.Allow(QpcMs(nq), 30000.0))
                        recTag(pm::kActNoCap), Log(std::format("Auto: the old rule would have capped here: {} of {} generated frames late by the old stamp or dropped in 10 s at {}x ({} by the rule in use) -> it would allow at most {}x; no cap (held-on-time rule) [P376: would-be caps {}, lines held back since the last {}]",
                            dlOld, dg, ap.multiplier, dl, ap.multiplier - 1, m_oldWouldCap, m_oldCapGate.TakeHeld()));
                }
                const int was = m_capState.cap;
                if (lateConf && !over) m_capState.cleanMs = 0;   // late, but nothing to lower: not a clean stretch either
                else if (m_capState.Update(over, int(ap.multiplier), QpcMs(nq - m_capWinQpc))) {
                    if (over) recTag(pm::kActCapSet), Log(std::format("Auto: {} of {} generated frames came late or were dropped in 10 s at {}x although the GPU timings fit: at most {}x for now [P370: totals late by the old stamp {}, held on time {}; exemption {}]", dl, dg, ap.multiplier, m_capState.cap,
                                              m_lateDeliveredRaw, m_heldOnTime, HoldExempt() ? (m_heldNetOn.load() ? "on, safety net ON (held frames count)" : "on") : "off (old rule)"));
                    else recTag(pm::kActCapLift), Log(std::format("Auto: delivery clean for a while at most {}x: {}", was, m_capState.cap ? std::format("up to {}x again", m_capState.cap) : std::string("no cap")));
                }
                m_autoCap = m_capState.cap;
                m_capWinQpc = nq; m_capLate = late; m_capGen = gen; m_capLateOld = lateOld; m_capScrValid0 = scrValid; m_capScrConf0 = scrConf; m_capScrExp0 = scrExp; m_capScrMiss0 = scrMiss;
            }
        }
        s.autoCap = m_autoCap;
        pm::Source src = SourceInfo();
        {
            // P663: the half-step's Auto-side sources, written every tick (a pinned setting or a display change never leaves a
            // stale yes): Auto owns the multiplier (filter's delivery-cap gate below; Decide's pinned path "pinned values win"),
            // and Decide's own cadence test at the next lower multiplier of the applied ask's GRAPH k, tagged with that graph k
            m_autoOwnsMult = s.smoother == pm::kAuto;
        }
        // CAD-19: the even tag is published at every exit of the tick, after any apply: a new ask's graph k (a lift) is tagged before it
        // lands, so the multiplier rung is there the moment the graph k changes (the delivery side checks it against m_halfGraphK)
        pm::AtExit halfEvenPub{ [&] {
            int k = 0, t = 0, top = 0; { std::lock_guard<std::mutex> lk(m_autoLock); top = m_gpu.core.Max(); k = int(m_applied.multiplier); t = pm::LadderNextLowerMult(k, int(m_applied.plan)); }
            m_halfEvenFor = pm::HalfEvenFor(k, t, d.vrr, d.refreshHz, src.fps, src.cad, src.nCad, top);   // CAD-3b5
        } };
        // P583 (E): until an arm / disarm held pm::kRouteDwellMs, Decide sees the route term Auto last settled on (not the live
        // one), so neither the measured-cost path nor an upgrade at a disarm acts on a state that may flap back
        {
            pm::RouteWatch rw0; { std::lock_guard<std::mutex> lk(m_routeLock); rw0 = m_route; }
            if (!m_routeDwell.Settled(rw0.Counted(), QpcMs(Qpc())) && rw0.Counted() != m_routeSeen.counted) src.route = m_routeSeen.term;
        }
        // P258/P264: a content class the running plan was not made with drives a plan change only once settled
        // (pm::ContentSettleGate: held long enough, a running majority of its windows, the image model agreeing when
        // present); until then Decide sees the plan's class, so a passing false reading never fires, and a real step-down
        // for cost is not held up
        int planContent; { std::lock_guard<std::mutex> lk(m_autoLock); planContent = m_planContent; }
        const int contentKey = src.contentClass * 2 + (src.contentCg ? 1 : 0);
        bool contentChange = false;
        pm::OsdNowItem osdPicture;   // P836: the status box's picture check (the settle gate's own numbers)
        if (contentKey / 2 == 0) osdPicture.kind = pm::OsdNow::PictureMeasure;
        if (contentKey != planContent) {
            pm::ContentSettleGate::Verdict v; int gateKey;
            { std::lock_guard<std::mutex> g(m_settleMx); gateKey = m_settle.Key(); v = m_settle.Evaluate(planContent / 2 == 0); }
            if (gateKey == contentKey && !v.settled && contentKey / 2 != 0)
                osdPicture = { pm::OsdNow::PictureCheck, v.heldSec, v.needSec, Widen(pushmpc::content::ClassName(contentKey / 2)) };
            if (gateKey == contentKey && v.settled) contentChange = true;
            else { src.contentClass = planContent / 2; src.contentCg = (planContent & 1) != 0; }
            if (gateKey == contentKey && m_settleLogged[v.settled ? 1 : 0] != v.stamp) {   // once per class change and verdict
                m_settleLogged[v.settled ? 1 : 0] = v.stamp;
                recTag(pm::kActSettle), Log(std::format("Auto: content change to {}{} {}: held {:.1f} s of {:.0f} s needed ({}), {:.0f} % of its windows agree (need {:.0f} %), image model {}",
                                pushmpc::content::ClassName(contentKey / 2), (contentKey & 1) ? " (rendered 3D CG)" : "", v.settled ? "passed" : "withheld",
                                v.heldSec, v.needSec, v.firstDecision ? "first decision" : v.modelPresent ? "later change" : "later change, cues only",
                                100.0 * v.share, 100.0 * pm::kContentSettleShare,
                                v.modelPresent ? std::format("present, {} ({} readings)", v.modelAgrees ? "agrees" : "disagrees", v.modelReadings) : std::string("absent")));
            }
        }
        pm::Choice c;
        bool weakPf = false;   // a weak GPU with PushFlow installed (its speed test decides PushFlow vs FSR FG)
        {   // P603 (P591 Left b): the swap behind the live rung (rung 2 on, or an FG level > 0) held >= 10 s: Auto then sees no rung 2
            // (the true tier cost -> the cheaper graph); the latch holds through the swap and clears at its retire (Rung2SwapLatch)
            const int64_t lq = Qpc();
            // P765: the copier dropped the last plan at its swap start (the ask moved): nothing of it runs or is in flight (no latch
            // rebuild, no upgrade to watch, no apply on this epoch); before the latch reads ladAskQpc
            if (const uint32_t ds = m_planDropSerial.load(); ds != ladDropSeen) { ladDropSeen = ds; ladAskQpc = 0; m_lastUpgradeQpc = 0; m_ladAppliedEpoch = -1; m_ladAppliedAsk = 0; }
            ladSerTick = m_ladWakeSerial.load();   // P749: the landing serial BEFORE the word read (published with the cost code)
            ladTickWord = LadNow();   // P659/P667: ONE read of the word per tick: the live rung (the half counts) and the ladder cap
            const bool liveOn = pm::LadderLiveRungOn(ladTickWord.pos);
            const int64_t td = m_lastTeardownQpc.load();
            // P607 (R-a): live-rung time accumulated across re-entries (kept through offs < 120 s, zeroed on a new graph: the next
            // swap needs 10 s on it); the first tick only starts the clock
            ladAcc = pm::LiveRungAccum(ladAcc, liveOn, ladPrevQ ? QpcMs(lq - ladPrevQ) : 0.0, td != ladTdSeen);
            ladPrevQ = lq; ladTdSeen = td;
            // P607 (R-b): an apply made while latched holds it; P681: a pending cost rung goes first (P795: a held lowering builds nothing)
            const pm::SwapLatchTick lt = pm::LadderSwapLatchTick(m_ladSwapLatch, liveOn, ladAcc.onMs, m_trSwapOpen.load(), td ? QpcMs(lq - td) : -1.0, m_ladSwapLatch && td != ladLatchTd,
                ladAskQpc ? QpcMs(lq - ladAskQpc) : -1.0, ladTickWord.costPending && !(m_ladHeldAsk > 0 && m_ladHeldAsk == ladTickWord.costAsk), ladAskQpc != 0 || m_trSwapOpen.load());
            m_ladSwapLatch = lt.on;
            if (lt.ev == pm::kLatchYield) { ladAskQpc = 0; recTag(pm::kActLatchClear), Log("FG ladder: swap latch cleared (the upscaler step is pending and goes first; no latch rebuild was in flight) [P681]"); }
            if (lt.ev == pm::kLatchSet) { ladLatchTd = td; ladAskQpc = 0; recTag(pm::kActLatchSet), Log(std::format("FG ladder: live rung held {:.0f} s (summed over re-entries) -> Auto costs the running tier without rung 2 (the swap to a cheaper graph runs behind it) [P603/P607]", ladAcc.onMs / 1000.0)); }
            if (lt.ev == pm::kLatchCleared) { ladAskQpc = 0; recTag(pm::kActLatchClear), Log(std::format("FG ladder: swap latch cleared ({}) [P603]", td != ladLatchTd ? "the swap retired" : "the live rung ended with no swap open or asked")); }
        }
        {
            pm::Costs costs; pm::Gpu g; pm::Running run;
            bool nrRunning = false, nrInput = false;   // W3c-2: the running graph's NR; an input change (as inputsBase below, read before Decide)
            { std::lock_guard<std::mutex> lk(m_autoLock); costs = m_costs; g = m_gpu; m_display = d;
              nrRunning = m_mode == Mode::Active && m_applied.nr != 0;
              { pm::Settings sc = s; sc.autoCap = m_appliedSettings.autoCap;   // autoCap is re-resolved below: a cap change is no NR input
                nrInput = !(sc == m_appliedSettings) || !(d == m_appliedDisplay) || (pm::SourceMoved(src, m_appliedSrc) & pm::kFpsMoved); }
              run = RunningNow(ladTickWord); }
            weakPf = pm::IsWeakGpu(g.family, g.name) && g.has(pm::kCapPushFlow);
            {
                // W3c-2: Neural Rendering Auto's switch-off for measured hand-drawn animation waits for the next scene cut
                // (pm::NrCutHold), with the class Decide sees (after the settle override above: an unsettled reading never
                // starts a hold). No cut signal (the meter not sampling, no frame generation): the hold lasts until the next
                // input change or new file. A rebuild for another reason during the hold keeps NR on (the plan is made with
                // it); the hold still ends at the next counted cut.
                if (m_nrNewFile.exchange(false)) nrHold.NewFile();
                const uint64_t mNow = m_nrMeterCuts.load();
                nrCuts += mNow - nrMeterSeen; nrMeterSeen = mNow;
                if (nrCoreRead) { if (nrCoreNow > nrCoreSeen) nrCuts += nrCoreNow - nrCoreSeen; nrCoreSeen = nrCoreNow; }
                const bool nrAuto = s.cleanUp == pm::kNrAuto && g.has(pm::kCapNr);
                const bool pickOff = nrAuto && !pm::NrAutoPick(s.nrPreset, src.contentClass, src.contentCg).on;
                const int was = nrHold.state;
                src.nrCut = nrHold.Step(nrAuto, pickOff, nrRunning, nrCuts, nrInput);
                m_nrCut = src.nrCut;
                if (src.nrCut != was) {   // W4e: the menu word (Subtle ... Maximum, or Off / Custom once it left the presets)
                    const std::string nrWord = Narrow(pm::NrPageLabel(pm::NrPageIndex(s.cleanUp, s.nrPreset)));
                    recTag(pm::kActNrHold), Log(src.nrCut == 1 ? std::format("Auto: Neural Rendering {}: hand-drawn animation measured: stays on until the next scene cut ({} cuts counted so far)", nrWord, nrCuts)
                        : src.nrCut == 2 ? std::format("Auto: Neural Rendering {}: scene cut ({} counted): switched off now (hand-drawn animation; until a settings change or the next file)", nrWord, nrCuts)
                        : was == 1 ? std::format("Auto: Neural Rendering {}: the hold ended before a cut (the class changed, an input changed, Neural Rendering stopped or left the presets, or Auto is off): no switch-off", nrWord)
                                   : std::format("Auto: Neural Rendering {}: the switch-off ended (an input changed, Neural Rendering left the presets or Auto is off): decided again", nrWord));
                }
            }
            // P707 (B2b-2a part 2): the multiplier hold, latched at the ask; fed ONLY to Decide's settings copies (s.autoCap stays the
            // resolved cap for every settings compare: the P461/P464 keeps, "delivery check", capOnly)
            {
                const bool act = m_mode == Mode::Active;
                const int hw = m_ladMultHold.latched;
                // CAD-17: the running k = the applied ask's graph k (pm::AskMultOf: part B the built k, part A the plan k). Not the core's
                // graph multiplier: held-frame re-timing builds the graph larger than the ask (PushCoreGpu.cpp:3220-3226)
                { std::lock_guard<std::mutex> lk(m_autoLock); runK = int(m_applied.multiplier); }
                m_ladMultHold = pm::LadderMultHoldTick(m_ladMultHold, ladTickWord.costAsk, ladTickWord.costPending, runK, QpcMs(Qpc()), m_ladMultHoldClear.exchange(false), act);   // P713: the real ask; Active gates the latch + clock
                if (m_ladMultHold.latched != hw) recTag(pm::kActMultHold), Log(std::format("FG ladder: multiplier hold {} (the upscaler step does not raise the frame rate) [P707]", m_ladMultHold.latched ? std::format("at {}x", m_ladMultHold.latched) : std::string("cleared")));
            }
            // P667: the ladder cap (the same read as liveOn) merged into Auto's cap AFTER the latch update: Decide never plans above it, so
            // Auto does not re-raise the half until the ladder's own up-step lifts the cap. Latched, no swap asked, cap on: a trial with the
            // delivery cap only says whether dropping the ladder cap would need a new graph (LadderTrialIsSwap; built multiplier 0 = a swap)
            // CAD-22: the same trial (no ladder cap, the hold kept) also says whether the half's lift fits: a k above the cap on Auto's
            // measured costs within its budget margin (m_ladLiftFits, the half's up gate after a re-trip). One trial, two readers
            bool realSwap = false, liftFits = false;
            if (ladTickWord.cap > 0 && m_mode == Mode::Active) {
                pm::Settings ts = s; ts.autoCap = pm::LadderMultHoldCap(m_autoCap, m_ladMultHold);   // P707: + the hold
                const pm::Choice tc = pm::Decide(ts, src, d, costs, g, pm::step::LiftTrial(run));
                liftFits = pm::GraphMultOf(tc) > ladTickWord.cap;
                if (m_ladSwapLatch && !ladAskQpc) {
                    PlanSettings curA; { std::lock_guard<std::mutex> lk(m_autoLock); curA = m_applied; }
                    realSwap = pm::LadderTrialIsSwap(curA, ToCore(ts, tc, d), builtMultNow, SameGraph<PlanSettings>, IsUpgrade, ladTickWord.pos);   // S3e: the hold's verdict
                }
            }
            if (m_ladLiftFits.exchange(liftFits) != liftFits && ladTickWord.cap > 0) Log(std::format("FG ladder: the half's lift {} on Auto's measured costs (no ladder cap; cap {}x) [CAD-22]", liftFits ? "fits" : "does not fit", ladTickWord.cap));
            // While the latch holds with the cap on, the half's k is Auto's multiplier floor (Running.ladderFloor; the trial has none) AND its cap (CAD-24: the latch keeps the merged cap; its liveCap bounds the GRAPH k): the latched
            // Decide takes per-frame cost at the half's k; the only re-raise is this trial's fit (m_ladLiftFits -> LadderHalfUpOk)
            if (const int rawWas = ladCapRead.raw; (ladCapRead = pm::LadderCapReadOnce(m_autoCap, ladTickWord.cap, m_ladSwapLatch && !run.ladderFloor, ladAskQpc != 0, realSwap)).raw != rawWas) recTag(pm::CapJustTightened(ladCapRead.raw, rawWas) ? pm::kActCapSet : pm::kActCapLift);   // S3b: the ladder's half-step cap move (its lines are the delivery side's [P648/P645])
            s.autoCap = ladCapRead.resolved;
            { pm::Settings sd = s; sd.autoCap = pm::LadderMultHoldCap(ladCapRead.resolved, m_ladMultHold); c = pm::Decide(sd, src, d, costs, g, run); recTag.In(serial, sd, src, d, m_learnSession, c); }   // P707: the hold, Decide's copy only
            {   // P676 (B1): trial Decide under the next ladder upscaler cap at the running multiplier -> the cost availability
                // (P733: the delivery side passes it, kLadderCostLive on, none while a swap is open). P683: taken = the word's ask (= the landed code after landed / give-up)
                int nextCode = 0;
                // P681/P721 (rebuild rule): no cost code while any swap is open or the latch's own rebuild is asked; CAD-16: graph k vs the running k
                if (pm::LadderCostStepOpen(m_mode == Mode::Active, runK, pm::GraphMultOf(c), m_ladSwapLatch, ladAskQpc != 0, m_trSwapOpen.load())) {
                    pm::Settings ts = s; ts.autoCap = runK;
                    nextCode = pm::LadderUpCapNext(c, ladTickWord.costAsk, [&](int k) { pm::Running rt = run; rt.ladderUpCap = k; return pm::Decide(ts, src, d, costs, g, rt); });
                }
                m_ladderCostNext = nextCode;
                m_ladCostPubFor = ladSerTick;   // P749: after the code (the delivery side's hold ends on this)
            }
        }
        PublishNotes(s, c);
        // the speed test also runs on the cold start of a weak GPU (FSR FG first): its result decides PushFlow vs FSR FG
        if (c.multiplier >= 2 && (c.fgMethod == pm::FgMethod::PushFlow || weakPf)) MaybeBenchPushFlow(m_oi.width ? m_oi.width : c.outW, m_oi.height ? m_oi.height : c.outH);
        // the live lines of the page: rate, GPU time, what runs (method, quality, cut guard), VRR, where Auto stopped
        const int64_t q = Qpc();
        const uint64_t del = m_delivered.load();
        const double fps = (del - lastDelivered) / std::max(1e-3, QpcMs(q - lastQpc) / 1000.0);
        lastDelivered = del; lastQpc = q;
        const double interval = 1000.0 / std::max(1.0, src.fps);
        const std::wstring gpu = m_gpuMsNow > 0 ? std::format(L"GPU {:.1f} ms per source frame ({:.0f} % of {:.1f} ms)", m_gpuMsNow, 100.0 * m_gpuMsNow / interval, interval) : L"GPU time not measured yet";
        PushCoreSettings applied;
        pm::Gpu labelGpu; labelGpu.family = pm::kFamUnknown;   // P654: the method's name on this GPU (DirectML VFG off NVIDIA)
        { std::lock_guard<std::mutex> lk(m_autoLock); applied = m_applied; labelGpu.core = m_gpu.core; if (m_gpuKnown) labelGpu.family = m_gpu.family; }
        std::wstring running = L"not running";
        if (m_mode == Mode::Active) {
            const pm::FgMethod rm = MethodOf(m_fgRun);
            const int rq = pm::CoreFgQuality(rm, applied);
            running = !KnownFg(m_fgRun) || applied.multiplier < 2 ? std::wstring(L"off")
                    : std::format(L"{} {}x{}, cut guard {}", pm::FgMethodLabel(rm, labelGpu), std::min<int>(int(applied.multiplier), pm::MaxMultiplier(rm, labelGpu.core)),
                                  *pm::QualityName(rm, rq) ? std::wstring(L" ") + pm::QualityName(rm, rq) : std::wstring(), m_cutGuardRun ? (c.guardNote.empty() ? std::wstring(L"on") : L"on, " + c.guardNote) : std::wstring(L"off"));
            if (applied.multiplier >= 2 && KnownFg(m_fgRun) && (m_subtitleState == 1 || m_subtitleState == 2 || m_subtitleState == 3))   // 4 = Auto, nothing holding: nothing to say
                running += m_subtitleState == 1 ? (m_subtitlePixels ? std::format(L", subtitle hold on ({} px held)", m_subtitlePixels) : std::wstring(L", subtitle hold on"))
                         : m_subtitleState == 2 ? std::wstring(L", subtitle hold unavailable") : std::wstring(L", subtitle hold not with this method");
            if (applied.multiplier >= 2 && KnownFg(m_fgRun) && (m_hudState == 1 || m_hudState == 2 || m_hudState == 3))   // 4 = Auto, no still overlay found: nothing to say
                running += m_hudState == 1 ? (m_hudPixels ? std::format(L", steady logos on ({} px)", m_hudPixels) : std::wstring(L", steady logos on"))
                         : m_hudState == 2 ? std::wstring(L", steady logos unavailable") : std::wstring(L", steady logos not with this method");
            if (applied.multiplier >= 2 && m_fgRun <= PUSHCORE_FG_NVOF && applied.heldFrames && applied.heldFrames != PUSHCORE_HELD_FLASH_ONLY)
                running += c.animation ? L", animation: " + c.animNote : std::wstring(applied.heldFrames >= 2 ? L", held frames re-timed" : L", held frames re-timed when found");
            if (!m_fgRunNote.empty()) running += L" (" + m_fgRunNote + L")";
        }
        {
            // P814b: the OSD's lines through the composer (PushMpcOsdText.h): 1 what runs now with full names and versions,
            // 2 PushMPC / engine / core / driver versions (read once per session), 3 the change line for the brief window after a switch
            ReadOsdVersions();
            const bool active = s.enable && m_mode == Mode::Active;   // P869: the old composer's run line is gone (the headline says off / what runs)
            pm::OsdState st;
            if (active) {
                const pm::FgMethod rm = MethodOf(m_fgRun);
                st.fg = applied.multiplier >= 2 && KnownFg(m_fgRun);
                st.fgMethod = rm; st.multiplier = int(applied.multiplier);
                st.fgQuality = pm::CoreFgQuality(rm, applied);
                const pm::Upscaler ru = pm::UpscalerOfCore(m_srRun);   // the upscaler that runs (PushCoreStats.srMethod): none and a plain resize show none
                st.sr = ru != pm::Upscaler::Auto; st.srMethod = ru; st.srLevel = int(applied.srQuality); st.animeModel = m_animeSrModelNow.load();
                // P871: the conversion that RUNS, not the setting; P873: fed the OUTPUT FORMAT (SetItm's input), not the display's HDR
                // flag, and st.battery restored (P871's edit had pulled it into the comment)
                bool outFmtHdr = false; { std::lock_guard<std::mutex> fl(m_fmtLock); outFmtHdr = IsHdrFmt(m_outFmt.fmt); }
                st.hdr = pm::OsdSdrToHdrOn(src.hdr, outFmtHdr, c.hdr); st.vrr = pm::OsdVrrOn(d.vrr, d.vrrReach); st.battery = d.battery;
                st.fgLevel = st.fg ? std::clamp(m_fgLevel.load(), 0, 2) : 0;   // P851: the step-down level for the change line
                ReadOsdMethodVersions(st);
                st.fgVersion = st.fg ? m_osdFgVer : std::wstring(); st.srVersion = st.sr ? m_osdSrVer : std::wstring();
            }
            // the change line: latched at the first tick the shown state differs (the reason comes from the switch's path, or
            // from the display state when no switch named one), recomputed against the current state until its window ends
            const double nowMs = QpcMs(Qpc());
            std::vector<pm::OsdSeg> change;
            bool firstText = false;
            { std::lock_guard<std::mutex> ol(m_osdLock); firstText = m_osdText.empty(); }
            if (!active || firstText || !m_osdShownSet) {
                m_osdShown = st; m_osdShownSet = active; m_osdChangeUntil = 0.0; m_osdWhy = pm::OsdWhy::None; m_osdWhyNote.clear();
            } else {
                if (!pm::OsdChangeSegments(m_osdShown, st, labelGpu, pm::OsdWhy::None).empty()) {
                    // a reason from a switch more than 15 s back belongs to a switch that never showed (a rebuild that did not happen)
                    const bool fresh = nowMs - m_osdWhyMs < 15000.0;
                    pm::OsdWhy why = fresh ? m_osdWhy : pm::OsdWhy::None;
                    if (!fresh) m_osdWhyNote.clear();
                    if (why == pm::OsdWhy::None)
                        why = m_osdShown.battery != st.battery ? (st.battery ? pm::OsdWhy::Battery : pm::OsdWhy::Mains)
                            : m_osdShown.vrr != st.vrr ? pm::OsdWhy::Vrr
                            : m_osdShown.fgLevel != st.fgLevel ? (st.fgLevel > m_osdShown.fgLevel ? pm::OsdWhy::GpuOver : pm::OsdWhy::DeliveryOk)   // P851: the step-down ladder
                            : pm::OsdWhy::None;
                    // a second step inside the window (the multiplier first, the running method a tick later): one line from
                    // the state before the first step, its reason kept unless this step names its own
                    if (nowMs >= m_osdChangeUntil) { m_osdWas = m_osdShown; m_osdChangeWhy = why; m_osdChangeNote = m_osdWhyNote; }
                    else if (why != pm::OsdWhy::None) { m_osdChangeWhy = why; m_osdChangeNote = m_osdWhyNote; }
                    m_osdShown = st;
                    m_osdWhy = pm::OsdWhy::None; m_osdWhyNote.clear();
                    m_osdChangeUntil = nowMs + 3000.0;
                    OsdBrief();   // the window starts when the switch shows (a rebuild may have used the apply's 3 s)
                }
                if (nowMs < m_osdChangeUntil) change = pm::OsdChangeRowSegments(m_osdWas, st, labelGpu, m_osdChangeWhy, m_osdChangeNote);   // P867: the redesign's change row
            }
            // P867: the redesign's composer (OsdLinesV2): headline, label / value rows, the change row last (never cut by the cap)
            pm::OsdLinesV2In in; in.versions = pm::OsdVersionsRow(m_osdVer); in.change = change;
            // P846: per-file baselines (a new file = the graph started from Stopped) and the drops over the last 10 s
            if (const uint32_t fs = m_osdFileSerial.load(); fs != m_osdFileSeen) {
                m_osdFileSeen = fs; m_osdFtBase = m_ftN.load(std::memory_order_acquire); m_osdOpenMs = nowMs;   // P867: Basic shows Versions the first 5 s
                m_osdBaseLate = m_lateDelivered; m_osdBaseGen = m_dropGen; m_osdBaseReal = m_dropReal; m_osdBaseSkip = m_skippedIngest;
                m_osdRecentGen.Reset(); m_osdRecentReal.Reset(); m_osdRecentLate.Reset();
            }
            m_osdRecentLate.Add(QpcMs(q) / 1000.0, (long long)(m_lateDelivered - m_osdBaseLate));   // P869: late counts for the 10 s warning too
            m_osdRecentGen.Add(QpcMs(q) / 1000.0, (long long)(m_dropGen - m_osdBaseGen));
            m_osdRecentReal.Add(QpcMs(q) / 1000.0, (long long)(m_dropReal - m_osdBaseReal));
            in.versionsInBasic = nowMs - m_osdOpenMs < 5000.0;
            {   // the headline: off (by choice / for an error) or what runs, "24 -> 72 fps" (the measured rate in amber when frames were late / dropped in 10 s)
                pm::OsdHeadIn hi;
                if (!s.enable) { hi.off = true; hi.offEnabled = false; }
                else if (!active) { hi.off = true; std::lock_guard<std::mutex> lk(g_statusLock); hi.offWhy = g_page.state; }
                hi.st = st; hi.srcFps = src.fps; hi.outFps = src.fps > 0 && st.fgLevel == 0 ? src.fps * std::max<uint32_t>(1, st.fg ? applied.multiplier : 1) : fps; hi.measuredFps = fps;   // stepped down: the measured rate (the multiplier stays the target)
                hi.late10s = pm::OsdLate10s(m_osdRecentLate.Recent((long long)(m_lateDelivered - m_osdBaseLate)), m_osdRecentGen.Recent((long long)(m_dropGen - m_osdBaseGen)),
                                            m_osdRecentReal.Recent((long long)(m_dropReal - m_osdBaseReal)));   // P869: late OR dropped
                in.head = pm::OsdHeadlineSegments(hi, labelGpu);
            }
            // P836: the Detail setting. Detailed: "Auto now" (what Auto is doing this moment, from the state each check keeps,
            // most important first) + the facts line; Detailed + stats: + what PushMPC itself measures (never the renderer's timing)
            if (active && s.osdDetail != pm::OsdDetail::Basic) {
                std::vector<pm::OsdNowItem> now;
                if (const int lv = m_fgLevel.load(); lv >= 2) now.push_back({ pm::OsdNow::FgLevel2 }); else if (lv == 1) now.push_back({ pm::OsdNow::FgLevel1 });
                if (m_autoCap > 0) now.push_back({ pm::OsdNow::DeliveryCap, double(m_autoCap) });
                if (m_lastUpgradeQpc && QpcMs(q - m_lastUpgradeQpc) < 10000.0) now.push_back({ pm::OsdNow::UpgradeCheck, double(applied.multiplier) });
                if (!m_ilDecided && m_ilSeen > 0) now.push_back({ pm::OsdNow::InterlaceCheck });
                if (osdPicture.kind != pm::OsdNow::None) now.push_back(osdPicture);
                if (m_gpuMsNow <= 0) now.push_back({ pm::OsdNow::GpuMeasure });
                if (g_benchRunning.load()) now.push_back({ pm::OsdNow::SpeedTest });
                double blockedMs = 0;
                for (const auto& [k, t] : m_failedUpgrades) { const double left = 300000.0 - QpcMs(q - t); if (left > 0) blockedMs = std::max(blockedMs, left); }
                if (blockedMs > 0) now.push_back({ pm::OsdNow::UpgradeBlocked, std::ceil(blockedMs / 60000.0) });
                const std::vector<std::wstring> phrases = pm::OsdNowPhrases(now);
                in.autoNow = pm::OsdAutoNowRow(phrases);
                pm::OsdFacts f;
                f.srcW = src.w; f.srcH = src.h; f.srcFps = src.fps; f.cadence = pm::OsdCadence(src.fps, m_inInterlaced, false);
                f.outW = m_oi.width; f.outH = m_oi.height;
                f.hdrIn = src.hdr; f.hdrOut = d.hdr && (src.hdr || c.hdr); f.sdrToHdr = st.hdr;   // P871: one bool for headline + Picture
                if (src.contentClass != 0) f.picture = Widen(pushmpc::content::ClassName(src.contentClass));
                f.format = m_inP010 ? L"P010" : L"NV12";   // P869: Video row (Detailed)
                f.toSdrByUs = m_coreToneMap; f.boost = pm::HdrBoostStr(c.hdrBoost);   // the Picture row's mapping words; who tone-maps: the connected route
                const pm::OsdSources os = pm::OsdSourcesRead(d, (m_inCtrl & AMCONTROL_COLORINFO_PRESENT) ? m_inCtrl : 0, m_dvProfile, m_osdSide);
                in.video = pm::OsdVideoRow(f, os); in.hdr = pm::OsdHdrRow(os, src.hdr); in.display = pm::OsdDisplayRow(os); in.gpu = pm::OsdGpuRow(m_gpuMsNow, interval); in.picture = pm::OsdPictureRow(f.picture, phrases, pm::OsdHdrText(f, os));
                {   // P867: Detailed explains an amber dot: the late / dropped row (since open) when any
                    const long long late = (long long)(m_lateDelivered - m_osdBaseLate), gen = (long long)(m_dropGen - m_osdBaseGen), real = (long long)(m_dropReal - m_osdBaseReal);
                    if (late + gen + real > 0) in.drops = pm::OsdDropsRow(late, gen, real, (long long)(m_skippedIngest - m_osdBaseSkip));
                }
                if (s.osdDetail == pm::OsdDetail::Stats) {
                    pm::OsdStats st2;
                    // the output frames' Deliver starts over the last 2 s, from the ring (newest back), as intervals oldest first
                    const uint32_t n = m_ftN.load(std::memory_order_acquire);
                    std::vector<int64_t> stamps;
                    for (uint32_t k = 1; k <= std::min<uint32_t>(n - std::min(n, m_osdFtBase), kFtRing - 1); ++k) {   // P846: this file's frames only
                        const int64_t t = m_ftQpc[(n - k) % kFtRing].load(std::memory_order_relaxed);
                        if (!t || QpcMs(q - t) > 2000.0 || (!stamps.empty() && t >= stamps.back())) break;
                        stamps.push_back(t);
                    }
                    for (size_t k = stamps.size(); k-- > 1;) st2.intervalsMs.push_back(QpcMs(stamps[k - 1] - stamps[k]));
                    st2.late = (long long)(m_lateDelivered - m_osdBaseLate); st2.dropGen = (long long)(m_dropGen - m_osdBaseGen);   // P846: since this file started
                    st2.dropReal = (long long)(m_dropReal - m_osdBaseReal); st2.skippedIn = (long long)(m_skippedIngest - m_osdBaseSkip);
                    st2.queue = m_osdQueue.load();
                    st2.rdrDrawn = m_rdrDrawn.load(); st2.rdrDropped = m_rdrDropped.load(); st2.rdrTiming = pm::OsdRendererTiming(pm::PresentProbe::Last());
                    in.stats = pm::OsdStatsRows(st2);   // P867: named windows, no Display row
                }
            }
            const std::vector<std::vector<pm::OsdSeg>> segs = pm::OsdLinesV2(s.osdDetail, in);
            // the plain joined text (no width guard; FillOsd fits it to the output): what "has something to show" means; P867: each
            // segment's own separator, colour / tab marks stripped, so any reader of m_osdText gets plain text
            const std::wstring osd = pm::OsdPlainText(segs), key = pm::OsdPlainText(segs, false);   // key keeps the marks: a colour-only change redraws
            bool first = false;
            {
                std::lock_guard<std::mutex> ol(m_osdLock); first = m_osdText.empty();
                if (key != m_osdKey) { m_osdText = osd; m_osdKey = key; m_osdSegs = segs; ++m_osdSerial; }
            }
            // Brief: the full three seconds count from when there is something to show
            if (first && QpcMs(Qpc()) < m_osdUntilMs.load()) OsdBrief();
        }
        // the updater (PushMpcUpdater.exe --auto): once per 24 h, 20 s into stable playback, never during start-up
        if (m_mode == Mode::Active && !m_updateTried && m_activeQpc && QpcMs(Qpc() - m_activeQpc) > 20000.0 && m_fgLevel == 0) {
            m_updateTried = true;
            if (pm::MaybeAutoUpdate()) Log("updater started (--auto, low priority)");
        }
        SetLive(std::format(L"{:.1f} fps out ({:.3f} fps source){}\r\n{}\r\nFrame generation: {}; {}\r\n{} at {:.2f} Hz{}; VRR: {} ({})\r\nAuto stopped at: {}\r\nDropped frames: {} generated, {} real{}",
            fps, src.fps, m_fgLevel > 0 ? (m_fgLevel == 1 ? L", GPU busy: 2x for now" : L", GPU busy: no generated frames for now") : L"", gpu,
            running, m_gpu.name.empty() ? std::wstring(L"GPU unknown") : m_gpu.name + L" (" + pm::FamilyName(m_gpu.family) + L")",
            d.name, d.refreshHz, d.hdr ? L", Windows HDR on" : L"", d.vrr ? L"on" : L"off", d.vrrHow,
            c.stoppedAt.empty() ? L"-" : c.stoppedAt, m_dropGen, m_dropReal, c.batteryNote.empty() ? std::wstring() : L"\r\n" + c.batteryNote));

        if (m_mode != Mode::Active || LegacyMode() || m_reloading || m_faulted || m_settingsPending || m_health.load()) continue;   // no new swap during an output-health incident
        if (m_planDropSerial.load() != ladDropSeen) continue;   // P765: a drop since this tick's top (bumped before the pending flag cleared): the next tick clears its state first
        PlanSettings next = ToCore(s, c, d), cur;
        pm::Settings appliedS; pm::Display appliedD; pm::AppliedSource appliedSrc;
        {
            std::lock_guard<std::mutex> lk(m_autoLock);
            cur = m_applied; appliedS = m_appliedSettings; appliedD = m_appliedDisplay; appliedSrc = m_appliedSrc;
        }
        // W3c-2: NR Auto's switch-off released at a scene cut and NR still running: applied at once (the clamp below), not
        // after the measured-cost path's waits
        const bool nrDue = pm::NrCutDue(nrHold.state, cur.nr != 0);
        // P667: a new graph or a ladder cap change since this tick's one read: the plan is stale (a k/2 apply would be classed against
        // the wrong graph); decided again at the next tick, BEFORE anything below takes the inputs as seen (m_appliedSettings)
        // P757: a cost ask (or its landing / give-up) since the read too: the latch's yield and the apply's ask bit used the old word
        if (const pm::LadderWord lw = LadNow(); pm::LadderPlanStale(ladTickWord.epoch, ladTickWord.cap, ladTickWord.costAsk, ladTickWord.costPending,
                                                                     lw.epoch, lw.cap, lw.costAsk, lw.costPending)) continue;
        // a late reload of this upgrade was taken over: its "did not hold" window starts at the take-over, not at the decision
        if (const int64_t ad = m_lateAdoptQpc.load(); m_lastUpgradeQpc && ad > m_lastUpgradeQpc && GraphKey(cur) == m_lastUpgradeKey) m_lastUpgradeQpc = ad;
        // an upgrade the GPU could not hold: back, and blocked for 5 minutes
        // P498 (e): rung 2 taken (the fast model absorbed the step) counts as a step down too: the upgrade did not hold either
        if (const pm::LadderWord lw = LadNow(); m_lastUpgradeQpc && QpcMs(q - m_lastUpgradeQpc) < 10000.0 && QpcMs(q - m_lastUpgradeQpc) > 2500.0 && (lw.pos.level > 0 || lw.pos.rung2On || lw.pos.halfOn)) {   // P648: a fall to the half too; P659: one read
            const int lvl = lw.pos.level;
            m_failedUpgrades[m_lastUpgradeKey] = q;
            const bool inPlace = pm::StepBackInPlace(lvl);
            recTag(pm::kActUpgradeFailed), Log(std::format("Auto: the upgrade to {} did not hold (frame generation had to step down{}): back to {}, not tried again for 5 minutes; {}", Narrow(m_lastUpgradeKey), lvl == 0 ? " to rung 2, the VFG fast model [P498]" : "", Narrow(GraphKey(beforeUpgrade)),
                inPlace ? "rebuilt in place (no generated frames now: no second graph beside it)" : lvl == 0 ? "through a seamless swap when one can open (full groups on the VFG fast model meanwhile) [P501]" : "through a seamless swap when one can open (the 2X midpoints run meanwhile)"));
            m_lastUpgradeQpc = 0;
            { std::lock_guard<std::mutex> lk(m_autoLock); m_pending = beforeUpgrade; m_applied = beforeUpgrade; m_choice = c; m_pendingLadCap = 0; m_pendingLadAsk = ladTickWord.costAsk; m_pendingLadPend = ladTickWord.costPending; }   // P667: not a ladder step; P765: the plan's ask
            m_lastCostChangeQpc = q;
            // P259: a step back from an upgrade the GPU could not hold rebuilt in place (no second graph). P333: only with no
            // generated frames left (level 2); at the 2X midpoints the GPU has room for the swap (run r3-07: the in-place
            // rebuild cost a second native upscaler create and about 1.3 s at the source rate)
            m_noSwapOnce = inPlace;
            m_holdsOnlyPending = false;
            OsdWhyIs(pm::OsdWhy::GpuOver);   // P814b: the change line's reason (the window starts when the step back shows)
            m_ladAppliedEpoch = ladTickWord.epoch;   // P690: an apply on this epoch (no "same" on it)
            m_ladAppliedAsk = ladTickWord.costPending ? ladTickWord.costAsk : 0;   // P694: under the pending ask -> its rebuild is outstanding
            m_settingsPending = true; SetEvent(m_hSubmit);
            continue;
        }
        const int moved = pm::SourceMoved(src, appliedSrc);   // CAD-7: kFpsMoved is a base input; kSeenMoved (a seen-cadence count change) an input beside the ladder ask (seamless swap)
        const bool inputsBase = !(s == appliedS) || !(d == appliedD) || (moved & pm::kFpsMoved);
        // P690 (B2b-2a): a RAISED ladder cost ask is an Auto input (the capped plan applies at once, not after the measured-cost path's
        // 10 s / 20 s gates). P756 replaced "only a raise" with "only a pending move" (below): N -> 0 (a source change clearing the word's ask, a
        // give-up's fall back; P721: a new graph keeps it) follows silently; a pending LOWERED ask (round C1) is an input. The P259 in-place rule, the boost line and the holds reset keep inputsBase
        // P756 (C1): an input only while the ask is pending and moved (a fresh down ask, or the recovery's lowered ask: its dearer graph
        // applies at once); with nothing pending the ask is followed silently both ways (a lowered ask's give-up falls back with no new swap)
        const bool askLowered = ladTickWord.costPending && ladTickWord.costAsk < m_ladAskActed;
        const bool askInput = pm::LadderAskInput(ladTickWord.costAsk, m_ladAskActed, ladTickWord.costPending);
        if (!askInput) m_ladAskActed = ladTickWord.costAsk;
        const bool inputs = inputsBase || askInput || (moved & pm::kSeenMoved);
        // P756: the only input is the delivery cap's change (a ladder cap lift): held like no input while the ladder is off full
        const bool capOnlyInput = !askInput && s.autoCap != appliedS.autoCap && pm::SameExceptCap(s, appliedS) && d == appliedD && !moved;
        const uint32_t rateSerial = m_rateSerial.load();
        // P820: the ladder's why names its step (pm::LadderStepName; a lowering is one code, so a lowered ask k undoes step k + 1); held here, as routeWhy
        std::string ladWhy, nrWhy;   // W4e: nrWhy holds the Neural Rendering switch-off why (the menu word)
        if (!inputsBase && askInput)
            ladWhy = askLowered ? std::format("the FG ladder's recovery: the {} ask lowered one code (dearer per-frame plan, same multiplier) [P756]", pm::LadderStepName(ladTickWord.costAsk + 1))
                                : std::format("the FG ladder's {} step (cheaper per-frame plan, same multiplier) [P690]", pm::LadderStepName(ladTickWord.costAsk));
        // OSD-M2: the decision record's input flags, taken now (rateSeen is marked below, before the record is read)
        pm::AutoWhyIn whyIn;
        whyIn.inputs = inputs; whyIn.inputsBase = inputsBase; whyIn.ask = askInput; whyIn.askLowered = askLowered;
        whyIn.settings = !(s == appliedS); whyIn.capChanged = s.autoCap != appliedS.autoCap;
        whyIn.capDown = s.autoCap != 0 && (appliedS.autoCap == 0 || s.autoCap < appliedS.autoCap);
        whyIn.display = !(d == appliedD); whyIn.battery = d.battery != appliedD.battery; whyIn.onBattery = d.battery; whyIn.vrr = d.vrr != appliedD.vrr;
        whyIn.rate = rateSerial != rateSeen;
        const int rateKey = int(std::lround(m_rate.load() * 100.0));
        if (inputsBase && rateSerial != rateSeen && s == appliedS && d == appliedD && pm::LadderRateRestoreOk(ladTickWord.costAsk, m_ladMultHold.latched)) {   // P713 (d)
            // R-RATE1: back at a rate this playback ran before, with the same settings and display: its graph again (it
            // was measured there), not a decision from the costs learned at the other rate
            if (const RateGraph* rg = pm::RateGraphRecall(m_rateGraphs, rateKey, s, d)) {   // P718: the lookup as a pure helper (row)
                next = { rg->graph, pm::PlanOf(rg->choice) }; c = rg->choice;
                whyIn.rateRecalled = true;
            }
        }
        // P461: while the cap that kept the quality stays as it is, a later decision does not raise the FG quality or the VSR
        // level at the same multiplier either (that raise would be the swap the cap step avoided); lowering for cost stays free
        // P464: the running choice's upscaler part (method, anime model, style, level, notes) for a kept upscaler below
        auto KeepRunningSr = [&] {
            pm::Choice running; { std::lock_guard<std::mutex> lk(m_autoLock); running = m_choice; }
            c.srMethod = running.srMethod; c.animeModel = running.animeModel; c.srFamily = running.srFamily; c.srLevel = int(cur.srQuality);
            c.sharperNote = running.sharperNote; c.animeSrNote = running.animeSrNote; pm::ChooseSharpness(s, c); pm::wire::Fill(next, c.wire.v);   // its own sharpness, not the plan's upscaler's
        };
        const PlanSettings preHold = next;   // P795: the plan before Auto's holds (P464 / P461 cap keep, holds-only keep, P583 route keep)
        if (pm::CapKeepCleared(m_capKeepFor, s.autoCap)) { m_capKeepFor = 0; m_capKeepLogged = false; }
        else if (m_capKeepFor && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr == cur.sr && pm::CapHoldUpscaler(cur, next, PUSHCORE_SR_METHOD_PMML)) {
            KeepRunningSr();
            // the plan's FG quality was costed for the anime upscaler: it stays as it runs too (no new pairing of the two)
            next.vfgQuality = cur.vfgQuality; next.fgTier = cur.fgTier; next.fgLite = cur.fgLite;
            c.fgQuality = pm::CoreFgQuality(c.fgMethod, cur);
            recTag(pm::kActKept); if (!m_capKeepLogged) { m_capKeepLogged = true; Log(std::format("Auto: delivery cap {}x still in force: the upscaler stays as it runs (no switch to the anime upscaler at {}x for now) [P464]", s.autoCap, cur.multiplier)); }
        }
        if (m_capKeepFor && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr == cur.sr && next.srMethod == cur.srMethod) {
            bool held = false;
            if (next.vfgQuality > cur.vfgQuality) { next.vfgQuality = cur.vfgQuality; held = true; }
            if (next.fgTier > cur.fgTier) { next.fgTier = cur.fgTier; held = true; }
            if (cur.fgLite && !next.fgLite) { next.fgLite = cur.fgLite; held = true; }
            if (next.sr && next.srQuality > cur.srQuality) { next.srQuality = cur.srQuality; c.srLevel = int(cur.srQuality); held = true; }
            if (held) {
                c.fgQuality = pm::CoreFgQuality(c.fgMethod, next);
                recTag(pm::kActKept); if (!m_capKeepLogged) { m_capKeepLogged = true; Log(std::format("Auto: delivery cap {}x still in force: no FG quality / VSR level raise at {}x for now [P461]", s.autoCap, cur.multiplier)); }
            }
        }
        // P461: a cap that just tightened lowers the multiplier alone (live, liveMultiplierOk): same method and upscaler,
        // a lower multiplier -> the applied FG quality and VSR level stay for this step (Decide is stateless and may pick others)
        // P464: also the upscaler (method, anime model, style), the cut guard's optical flow and the hold flags (CapStepKeepRunning)
        if (pm::CapJustTightened(s.autoCap, appliedS.autoCap) && next.multiplier > 1 && next.multiplier < cur.multiplier && next.fgBackend == cur.fgBackend &&
            next.sr == cur.sr) {
            pm::LivePlanOf(next, c, m_halfLiveMax);   // CAD-4d: the stepped graph keeps part B only while the running route varies k live
            const bool qual = next.vfgQuality != cur.vfgQuality || next.fgTier != cur.fgTier || next.fgLite != cur.fgLite || (next.sr && next.srQuality != cur.srQuality);
            if (qual) {
                recTag(pm::kActKept), Log(std::format("Auto: delivery cap {}x: the multiplier alone changes ({}x -> {}x); quality q{} t{} lite{} and VSR level {} kept as they run (the plan wanted q{} t{} lite{} level {}) [P461]",
                                s.autoCap, cur.multiplier, next.multiplier, cur.vfgQuality, cur.fgTier, cur.fgLite, cur.srQuality, next.vfgQuality, next.fgTier, next.fgLite, next.srQuality));
                next.vfgQuality = cur.vfgQuality; next.fgTier = cur.fgTier; next.fgLite = cur.fgLite;
                if (next.sr) { next.srQuality = cur.srQuality; c.srLevel = int(cur.srQuality); }
                c.fgQuality = pm::CoreFgQuality(c.fgMethod, cur);
            }
            const uint32_t wantM = next.srMethod, wantA = next.animeSrModel, wantG = next.cutGuard, wantH = next.holdFlags;
            const unsigned kept = pm::CapStepKeepRunning(cur, next);
            if (kept & 1u) KeepRunningSr();
            if (kept & 2u) c.guardFlow = (cur.cutGuard & 2u) != 0;
            if (kept & 4u) c.holdFlags = cur.holdFlags;
            if (kept) recTag(pm::kActKept), Log(std::format("Auto: delivery cap {}x: {}x -> {}x; kept as they run:{}{}{} [P464]", s.autoCap, cur.multiplier, next.multiplier,
                                      (kept & 1u) ? std::format(" upscaler m{} asr{} (the plan wanted m{} asr{})", cur.srMethod, cur.animeSrModel, wantM, wantA) : std::string(),
                                      (kept & 2u) ? std::format(" cut guard {} (wanted {})", cur.cutGuard, wantG) : std::string(),
                                      (kept & 4u) ? std::format(" holds {} (wanted {})", cur.holdFlags, wantH) : std::string()));
            if (qual || kept) { m_capKeepFor = s.autoCap; m_capKeepLogged = false; }
        }
        if (inputs) { std::lock_guard<std::mutex> lk(m_autoLock); m_appliedSettings = s; m_appliedDisplay = d; m_appliedSrc = { src.fps, src.nCad }; rateSeen = rateSerial; }
        if (inputs) m_ladAskActed = ladTickWord.costAsk;   // P690: the raised ask is taken as an input once (as the inputs above)
        if (inputsBase) { bool hdrFmt = false; { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); } SetItm(c, c.hdr && hdrFmt && !InputHdr()); m_sceneCll = InputHdr() && hdrFmt && !d.hdr; if (d.hdr) ConfigureMpcVr(); }   // the boost needs no rebuild
        // the display's reported peak changes with its mode (some monitors): re-applied when the reader's answer moved
        float pk = 0, fl = 0; const float was = dxgiPeak_, wasFull = dxgiFull_;
        ItmDisplay(pk, fl);
        if (was > 0 && (std::fabs(dxgiPeak_ - was) >= 1.0f || std::fabs(dxgiFull_ - wasFull) >= 1.0f)) {
            Log(std::format("display peak changed: DXGI MaxLuminance {:.0f} -> {:.0f}, MaxFullFrameLuminance {:.0f} -> {:.0f}", was, dxgiPeak_, wasFull, dxgiFull_));
            bool hdrFmt = false; { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); }
            SetItm(c, c.hdr && hdrFmt && !InputHdr());
            if (d.hdr) ConfigureMpcVr();
        }
        // round 10 ("Count the cost"): the route counted (armed and measured) or gone (the gate disarmed) since the choice
        // Auto last settled on: decided again now, not after the measured-cost path's waits (its 10 s on a graph, 20 s
        // between cost changes, the 5 % spare for an upgrade: on disarm the plan Auto made before the arm comes back). The
        // only hysteresis is the gate's own arm / disarm (pm::RouteWatch). Round 15a: a new multiplier no higher than the
        // graph's own is applied live (pushcore's live path, TryApplyLive: no drain, no rebuild); a higher one, or another
        // method, upscaler or holds, rebuilds (the drain and the reload). The disarm itself applies nothing (Due::Gone below).
        // Round 12: the counted term grew since (pm::RouteSeen::Due::Grew; src.route, from SourceInfo above, is already the
        // grown term): a lower multiplier applies now, whole (pm::RouteGrowthApplies; the user's "Allow the multiplier to
        // drop"); anything else waits for the measured-cost path below. A fixed Smoother stays the user's: no growth path.
        pm::RouteWatch rw; { std::lock_guard<std::mutex> lk(m_routeLock); rw = m_route; }
        // the frame generation part of a graph's settings as Decide's terms (method, multiplier, quality) for the growth rule
        auto FgOf = [](const PushCoreSettings& p) {
            pm::Choice x; x.multiplier = int(p.multiplier); x.fgMethod = MethodOf(p.fgBackend);
            x.fgQuality = pm::CoreFgQuality(x.fgMethod, p);
            return x;
        };
        pm::RouteSeen::Due routeKind = m_routeSeen.Check(rw);
        // P583 (E): an arm / disarm counts only once the gate's state held pm::kRouteDwellMs (it flapped every 2-7 s on 12-06);
        // until then nothing is taken and the measured-cost path's pacing applies. An input change still decides at once.
        if (const bool dwellOk = m_routeDwell.Settled(rw.Counted(), QpcMs(q));
            !dwellOk && !inputs && (routeKind == pm::RouteSeen::Due::Switch || routeKind == pm::RouteSeen::Due::Gone)) {
            recTag(pm::kActRouteDwell); if (!m_routeDwellLogged) { m_routeDwellLogged = true; Log(std::format("Auto: held-frame route {} {:.1f} s ago: counted for Auto after {:.0f} s in that state [P583]", rw.Counted() ? "armed" : "disarmed", (QpcMs(q) - m_routeDwell.sinceMs) / 1000.0, pm::kRouteDwellMs / 1000.0)); }
            routeKind = pm::RouteSeen::Due::None;
        } else if (dwellOk) m_routeDwellLogged = false;
        const bool routeCounted = rw.Counted();
        const bool routeDue = routeKind == pm::RouteSeen::Due::Switch;
        const bool routeGrew = routeKind == pm::RouteSeen::Due::Grew && s.smoother == pm::kAuto && !inputs;
        if (routeKind == pm::RouteSeen::Due::Grew && !routeGrew && !inputs) m_routeSeen.Take(rw);   // a fixed Smoother: nothing to decide
        const std::string routeWhy = routeDue ? (routeCounted ? std::format("held-frame route armed: its measured {:.1f} ms counted", pm::RouteMeanMs(src.route))
                                                              : std::string("held-frame route disarmed: its cost no longer counted"))
                                   : routeGrew ? std::format("held-frame route's measured work grew to {:.1f} ms", pm::RouteMeanMs(src.route)) : std::string();
        // round 12d (window 6, F2L): a growth applies any frame generation step-down Decide now asks for, whatever moved
        // with it (the learned costs too): an attribution check (12c) left 10x running late for 15 s while both the term
        // and the costs said it did not fit, waiting for the paced measured-cost path. The churn of window 5 came from
        // readings of an unrefilled share window right after a reload, which RouteWatch now holds (12c)
        // P258: mid-play, a change of the hold flags alone would rebuild the graph (pushcore's live path rebuilds for them,
        // PushCoreGpu.cpp applySettingsLive: ~1.2 s of plain source frames). Outside an input change (settings, display,
        // rate) they are kept as they run and come with the next rebuild for another reason (an input change, a new file);
        // the parts that apply live (deband, the cut guard's strength, a lower multiplier) go the regular way below. Done
        // every tick, so neither the measured-cost path nor a route switch rebuilds for them later.
        // P260: through the seamless swap when one can be tried (pm::reload::HoldsOnlyRoute; a refused or failed swap keeps
        // them as they run: HoldsSwapRefused); kept as they run here when the swap is off or was refused since the last input
        bool holdsViaSwap = false;
        if (!inputs && HoldsOnlyRebuild(cur, next) &&
            pm::reload::HoldsOnlyRoute(m_cfg.seamlessReload, LegacyMode(), m_holdsSwapRefused) == pm::reload::HoldsStep::Swap) holdsViaSwap = true;
        else if (!inputs && HoldsOnlyRebuild(cur, next)) {
            const uint32_t wanted = next.holdFlags;
            next.holdFlags = cur.holdFlags;
            if (!m_holdsDeferredLogged) {
                m_holdsDeferredLogged = true;
                recTag(pm::kActKept), Log(std::format("Auto: holds {} -> {} need a graph rebuild: kept as they run until the next rebuild (no rebuild mid-play for them alone)", cur.holdFlags, wanted));
            }
        }
        const bool growStep = routeGrew && !SameGraph(next, cur) && pm::RouteGrowthApplies(FgOf(cur), FgOf(next));
        if (routeGrew && !growStep) {
            recTag(pm::kActReCost), Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation still fits {}x{}",
                            pm::RouteMeanMs(src.route), m_routeSeen.ms, cur.multiplier,
                            SameGraph(next, cur) ? "; the choice stays" : "; the rest of the new choice waits for the regular decide"));
            m_routeSeen.Take(rw);
        }
        // round 15a (the user's 29.97 anime: 5x -> 6x at a disarm, the route armed again 10 s later): the route disarmed since
        // the choice Auto settled on: that choice stays, nothing applies at once. The measured-cost path below may go up
        // later, counting the disarm as a cost change (its 20 s from here), and an arm again starts with the term this file
        // measured (RouteWatch::Remembered). A change of the inputs at the same tick takes the regular way below.
        if (routeKind == pm::RouteSeen::Due::Gone && !inputs && !nrDue) {   // W3c-2: a due NR switch-off goes on below
            pm::Choice running; { std::lock_guard<std::mutex> lk(m_autoLock); running = m_choice; }
            recTag(pm::kActRoute), LogChoice("held-frame route disarmed: its cost no longer counted; the choice stays", running);
            recTag(pm::kActRoute), Log("Auto: the disarm applies nothing at once: a higher multiplier waits for the measured-cost path (20 s after this cost change), an arm again counts this file's measured route cost at once");
            m_routeSeen.Take(rw);
            m_lastCostChangeQpc = q;
            continue;
        }
        // P583 (E): a route switch re-decides the multiplier only: FG quality, upscaler and holds stay as they run (unless an input
        // changed at the same tick); the measured-cost path may change them later, paced
        if (routeDue && !inputs && next.multiplier >= 2 && cur.multiplier >= 2 && next.fgBackend == cur.fgBackend) {
            PlanSettings kept = cur; const uint32_t pc = pm::PlanMult(cur.multiplier, cur.plan), pn = pm::PlanMult(next.multiplier, next.plan); const PlanSettings& pk = pm::NrDueRouteMultiplier(nrDue, pc, pn) == pn ? next : cur; kept.multiplier = pk.multiplier; kept.plan = pk.plan;   // W3c-3: no raise rides a due NR switch-off; CAD-3b8: picked on the plans, the picked graph with its plan
            if (!SameGraph(kept, next)) {
                recTag(pm::kActKept), Log(std::format("Auto ({}): only the multiplier is re-decided ({}x -> {}x{}); quality q{} t{} lite{}, VSR level {} and holds {} kept as they run (the plan wanted q{} t{} lite{} level {} holds {}) [P583]",
                                routeWhy, cur.multiplier, kept.multiplier, kept.multiplier != next.multiplier ? std::format("; the plan's {}x waits: Neural Rendering's switch-off at the scene cut changes nothing else", next.multiplier) : std::string(),
                                cur.vfgQuality, cur.fgTier, cur.fgLite, cur.srQuality, cur.holdFlags, next.vfgQuality, next.fgTier, next.fgLite, next.srQuality, next.holdFlags));
                KeepRunningSr();
                c.fgQuality = FgOf(cur).fgQuality; c.holdFlags = cur.holdFlags; pm::LivePlanOf(kept, c, m_halfLiveMax);   // CAD-3b8: the plan carried with the kept graph (CAD-4d: re-gated on the running route's live truth)
            }
            if (nrDue) { kept.nr = 0; c.nr = false; }   // W3c-2: the released NR switch-off rides along
            next = kept;
        }
        // W3c-2: a released NR switch-off with no input change, route switch or growth this tick: the running graph minus NR
        // only (P583 style), so it is no upgrade (IsUpgrade: nr on -> off, rest equal) and no lateral trade (equal ranks):
        // the 7682 / 7692 / 7723 gates do not hold it, and the freed cost comes later through the paced measured-cost path.
        // W3c-3: hold flags deferred by P258 do NOT ride this rebuild (kept = cur keeps the running ones): the release at the cut
        // changes only Neural Rendering (every on-screen change is noticed); they come with the next input change or new file
        if (nrDue && !inputs && !routeDue && !growStep) {
            PlanSettings kept = cur; kept.nr = 0;   // the running graph with its plan
            const pm::Choice f = FgOf(cur);
            KeepRunningSr();
            c.sr = cur.sr != 0; c.fgMethod = f.fgMethod; c.fgQuality = f.fgQuality; pm::LivePlanOf(kept, c, m_halfLiveMax); c.holdFlags = cur.holdFlags; c.nr = false;
            next = kept;
        }
        const bool planSame = SameGraph(next, cur);
        if (planSame) {
            // P690 (B2b-2a): Auto's view under the pending ask: the plan equals the running graph (no swap open, not the epoch it applied on)
            const int seenCode = ladTickWord.costPending ? ladTickWord.costAsk : 0;   // P694: + applied (an apply under this ask on this epoch)
            const bool heldNow = pm::LadderCostHeldNow(true, SameGraph(preHold, cur));   // P795: same only after the holds
            m_ladCostSeen = pm::LadderCostSeenPack({ ladTickWord.epoch, seenCode, pm::LadderCostSameNow(true, m_trSwapOpen.load(), ladTickWord.epoch, m_ladAppliedEpoch),
                                                     pm::LadderCostAppliedNow(ladTickWord.epoch, seenCode, m_ladAppliedEpoch, m_ladAppliedAsk), seenCode > 0 && heldNow });
            m_ladHeldAsk = seenCode > 0 && heldNow ? seenCode : 0;
            if (routeDue) recTag(pm::kActReCost), LogChoice((routeWhy + "; the choice stays").c_str(), c);
            if (routeKind != pm::RouteSeen::Due::None) m_routeSeen.Take(rw);
            std::lock_guard<std::mutex> lk(m_autoLock); m_choice = c; m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0);
            // R-RATE1: the graph this rate holds (steady, full groups): kept for a later return to this rate
            // P667: the tick's one ladder-word read. P718: the store revived (P667 had left it inside this comment, so the tick's exit
            // had become the store's condition) and gated as the restore is (P713: not under a cost ask or a latched hold)
            const pm::LadderSameGraphOut sg = pm::LadderSameGraphTick(inputs, rateSerial == rateSeen, pm::LadderLiveRungOn(ladTickWord.pos),
                                                                      ladTickWord.cap, ladTickWord.costAsk, m_ladMultHold.latched);
            if (sg.store) m_rateGraphs[rateKey] = { cur, c, s, d };
            if (sg.leave) continue;
        }
        // P809: a held lowering's hold ended with no input: lands as the lowered-ask input (read before the clear below; one tick)
        const bool heldEnd = pm::LadderHeldEndBypass(m_ladHeldAsk, ladTickWord.costAsk, ladTickWord.costPending, !planSame, inputs, m_ladSwapLatch);
        // P795: the plan differs from the running graph now: a held answer from an earlier tick is taken back (the pending timer runs again)
        m_ladHeldAsk = 0;
        if (uint64_t sv = m_ladCostSeen.load(), nv = pm::LadderCostSeenPack(pm::LadderCostSeenUnheld(pm::LadderCostSeenUnpack(sv))); nv != sv)
            m_ladCostSeen.compare_exchange_strong(sv, nv);   // never over a fresh ask's zero (the delivery side's P694 store)
        // a step-down for a grown term is never an upgrade (no "did not hold" check can bring the higher multiplier back)
        // P583 (E): a lateral trade (FG quality one way, VSR level the other, same multiplier and method) is no upgrade; it applies
        // only on an input change, a content settle, or while the running plan is over budget (admission level > 0 or rung 2)
        const bool lateral = !growStep && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr && cur.sr &&
                             LateralRank(cur) >= 0 && pm::LateralTrade(LateralRank(cur), LateralRank(next), int(cur.srQuality), int(next.srQuality));
        // over budget admits only the trade that lowers FG quality (a raise still needs an input change or a settle)
        const bool overNow = [&] { const pm::LadderWord lw = LadNow(); return lw.pos.level > 0 || lw.pos.rung2On; }() && LateralRank(next) < LateralRank(cur);
        if (lateral && !pm::LateralApplies(inputs || heldEnd, contentChange, overNow)) {
            if (m_lateralLoggedKey != GraphKey(next)) {
                m_lateralLoggedKey = GraphKey(next);
                recTag(pm::kActKept), Log(std::format("Auto: {} -> {} is a lateral trade (FG quality and VSR level move opposite ways): kept as it runs; only an input change, a content settle or over budget applies one [P583]", Narrow(GraphKey(cur)), Narrow(GraphKey(next))));
            }
            if (routeKind != pm::RouteSeen::Due::None) m_routeSeen.Take(rw);
            { std::lock_guard<std::mutex> lk(m_autoLock); m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0); }
            continue;
        }
        const bool up = !growStep && !lateral && IsUpgrade(cur, next);
        if (pm::AutoUpgradeHeldLadder(up, inputs || heldEnd, capOnlyInput || (askLowered && !inputsBase) || heldEnd, ladTickWord.pos)) { recTag(pm::kActKept); if (m_upHeldKey != GraphKey(next)) m_upHeldKey = GraphKey(next), Log(std::format("Auto: the plan {}x ({}) is an upgrade over the running {}x and waits while the FG ladder {}{}: kept as it runs until the ladder is back at full groups [P501/P667/P756]", next.multiplier, Narrow(GraphKey(next)), cur.multiplier, ladTickWord.pos.level > 0 ? std::format("is off full groups (level {})", ladTickWord.pos.level) : std::string(ladTickWord.pos.rung2On ? "carries the load on rung 2" : "runs the half-step"), inputs || heldEnd ? " (its only input, a cap or ask change, does not lift the hold)" : "")); continue; } else m_upHeldKey.clear();   // S3b: tagged every tick, logged once per held plan   // P756: + off full (level > 0), a cap-only input no bypass there   // P667: the half too (the lift comes as an input change)   // P501: no upgrade while rung 2 (the VFG fast model) carries the load
        // CAD-11: a plan whose swap was refused or failed waits for its back-off (pm::reload::SwapRetry), and after its last try
        // stays off (the running graph plays on); a display change is never held (it rebuilds in place)
        bool swapRetryDue = false;   // CAD-13: the dropped plan's back-off ran out: asked again (below: no measured-cost wait)
        if (const uint64_t key = std::hash<std::wstring>{}(GraphKey(next)); d == appliedD) {
            pm::reload::SwapRetry::Gate g; int tries = 0; { std::lock_guard<std::mutex> lk(m_autoLock); g = m_swapRetry.At(key, QpcMs(Qpc()), inputsBase && !capOnlyInput); tries = m_swapRetry.tries; }   // CAD-12: an input change starts the tries afresh (before the hold, so a held plan asked again applies)
            swapRetryDue = g == pm::reload::SwapRetry::Gate::Due;
            if (swapRetryDue) Log(std::format("Auto: the plan {} is asked again: its seamless swap was refused or failed {}x and the back-off ran out (try {} of {})", Narrow(GraphKey(next)), tries, tries + 1, pm::reload::SwapRetry::kTries));
            if (g == pm::reload::SwapRetry::Gate::Hold) {
                recTag(pm::kActKept);
                if (const uint64_t lk2 = key + uint64_t(tries); m_swapHeldLogged != lk2) m_swapHeldLogged = lk2, Log(std::format("Auto: the plan {} waits: its seamless swap was refused or failed {}x ({}); the running graph plays on", Narrow(GraphKey(next)), tries, tries >= pm::reload::SwapRetry::kTries ? "no further try until Auto plans something else" : "tried again after the back-off"));
                continue;
            }
        }
        if (!inputs && routeDue) {
            // the route's own switch (an upgrade back after the disarm still meets the "did not hold" check below)
            const auto it = up ? m_failedUpgrades.find(GraphKey(next)) : m_failedUpgrades.end();
            if (it != m_failedUpgrades.end() && QpcMs(q - it->second) < 300000.0) {
                recTag(pm::kActUpgradeFailed), Log(std::format("Auto ({}): the upgrade to {} did not hold within the last 5 minutes: the choice stays ({})", routeWhy, Narrow(GraphKey(next)), Narrow(GraphKey(cur))));
                m_routeSeen.Take(rw);
                continue;
            }
            m_lastCostChangeQpc = q;   // the measured-cost path waits its 20 s from this switch
        } else if (growStep) {
            recTag(pm::kActReCost), Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation steps down to {}x {} (was {}x {})",
                            pm::RouteMeanMs(src.route), m_routeSeen.ms, next.multiplier, Narrow(pm::QualityName(FgOf(next).fgMethod, FgOf(next).fgQuality)), cur.multiplier, Narrow(pm::QualityName(FgOf(cur).fgMethod, FgOf(cur).fgQuality))));
            m_lastCostChangeQpc = q;   // as the route's switch: the measured-cost path waits its 20 s from here
        } else if (nrDue && !inputs) {
            nrWhy = std::format("Neural Rendering {}: hand-drawn animation, off at the scene cut", Narrow(pm::NrPageLabel(pm::NrPageIndex(s.cleanUp, s.nrPreset))));
            m_lastCostChangeQpc = q;   // W3c-2: no measured-cost wait (the record names the NR cut)
        } else if (heldEnd) {
            ladWhy =std::format("the FG ladder's recovery: a held {} ask lowering lands now that Auto's hold ended (no measured-cost wait) [P809]", pm::LadderStepName(ladTickWord.costAsk + 1));
        } else if (!inputs && !swapRetryDue && !SameGraph(pm::GraphPart(next), pm::GraphPart(cur))) {
            // measured costs only (HDRC-2d7: a live-only difference, e.g. the display peak's 0 -> reading, costs nothing: never paced;
            // CAD-13: a due swap retry is not paced either)
            int64_t graphQpc;
            { std::lock_guard<std::mutex> lk(m_autoLock); graphQpc = m_graphQpc; }
            if (QpcMs(q - graphQpc) < 10000.0 || (m_lastCostChangeQpc && QpcMs(q - m_lastCostChangeQpc) < 20000.0)) continue;
            if (up) {
                if (c.predictedMs > c.budgetMs * 0.95) continue;
                if (auto it = m_failedUpgrades.find(GraphKey(next)); it != m_failedUpgrades.end() && QpcMs(q - it->second) < 300000.0) continue;
            }
            m_lastCostChangeQpc = q;
        }
        // OSD-M2: the one decision record names this switch for the log and the on-screen change line (no second chain)
        whyIn.routeDue = routeDue; whyIn.routeCounted = routeCounted; whyIn.growStep = growStep; whyIn.nrCut = nrDue; whyIn.heldEnd = heldEnd;
        whyIn.contentChange = contentChange; whyIn.contentClass = src.contentClass; whyIn.lateral = lateral; whyIn.up = up; whyIn.down = IsUpgrade(next, cur);
        const pm::AutoWhy rec = pm::AutoWhyOf(whyIn);
        const char* why = rec.dyn == pm::AutoWhyDyn::Route ? routeWhy.c_str() : rec.dyn == pm::AutoWhyDyn::Nr ? nrWhy.c_str() : rec.dyn == pm::AutoWhyDyn::Ladder ? ladWhy.c_str() : rec.log;
        OsdWhyIs(rec.osd, rec.what);
        if (up && !inputs && !heldEnd) { beforeUpgrade = cur; beforeUpgrade.nr = pm::NrRevertNr(nrHold.state, cur.nr != 0) ? cur.nr : 0; m_lastUpgradeQpc = q; m_lastUpgradeKey = GraphKey(next); } else m_lastUpgradeQpc = 0;   // W3c-3: a revert never turns NR back on after the cut
        { bool hdrFmt = false; { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); } SetItm(c, c.hdr && hdrFmt && !InputHdr()); }
        LogChoice(why, c); recTag(pm::kActApply, why);
        Log(std::format("Auto: applying {} (was {})", Narrow(GraphKey(next)), Narrow(GraphKey(cur))));
        if (m_ladSwapLatch && !ladAskQpc) ladAskQpc = Qpc();   // P607 (R-b): the swap was asked; it holds the latch until it opens / retires
        OsdBrief();
        m_routeSeen.Take(rw);
        // P690 (B2b-2a): an apply under the pending ask (its rebuild is outstanding: the delivery side waits on the 30 s timer)
        m_ladAppliedEpoch = ladTickWord.epoch;
        m_ladAppliedAsk = ladTickWord.costPending ? ladTickWord.costAsk : 0;   // P694: the applied bit (only an apply under the ask)
        m_ladCostSeen = pm::LadderCostSeenPack({ ladTickWord.epoch, m_ladAppliedAsk, false, m_ladAppliedAsk > 0 });
        { std::lock_guard<std::mutex> lk(m_autoLock); m_pending = next; m_applied = next; m_planUser = !pm::SameExceptCap(s, appliedS); if (swapRetryDue) m_swapRetry.Asked(std::hash<std::wstring>{}(GraphKey(next)), true); m_choice = c; m_pendingLadCap = pm::LadderCapCarried(ladCapRead.raw, ladCapRead.resolved); m_pendingLadEpoch = ladTickWord.epoch; m_pendingLadAsk = ladTickWord.costAsk; m_pendingLadPend = ladTickWord.costPending; m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0); }   // P765: + the plan's ask (the swap-start check)
        // P464: a change of the delivery cap alone is no reason to try the hold flags' swap again (the cap step kept them)
        const bool capOnly = s.autoCap != appliedS.autoCap && pm::SameExceptCap(s, appliedS) && d == appliedD;
        if (inputsBase && !capOnly) { m_holdsDeferredLogged = false; m_holdsSwapRefused = false; }
        if (!(d == appliedD)) m_noSwapOnce = true;   // P259: a display change rebuilds in place; CAD-10: a source frame-rate move swaps like a settings change (in place it cost ~1.5 s of source frames at a 24 -> 30 move)
        m_holdsOnlyPending = holdsViaSwap;
        m_settingsPending = true;
        SetEvent(m_hSubmit);
    }
}
