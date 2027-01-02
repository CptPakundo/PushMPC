// The filter in a running DirectShow graph: start, stop, pause, run, seek, flush, end of stream, the filters around it, and Receive, which takes
// each source frame in (submitted to pushcore, or converted / copied through while there is none).
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/graph_life.h"
#include "routes/dshow/src/page_status.h"
#include "platform/core/bounded_core.h"   // EnginesAway
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

static constexpr int kChainMost = 6;                       // filters walked upstream
static constexpr double kDeferMostMs = 700.0;              // a deferred open waits at most this long for the first timestamps
static constexpr uint32_t kFirstLogged = 3;                // of a repeated event: this many lines, then one in a hundred
static constexpr uint32_t kDvUnusableMost = 48;            // frames in a row
static constexpr DWORD kLeaseWaitMs = 5;
static constexpr uint32_t kSubmitWaitUs = 30000;

HRESULT CPushMpcFilter::AlterQuality(Quality q)
{
    if (m_facts->mode == Mode::PassSys) return S_FALSE; // LAV's business
    m_qLateSum += q.Late; m_qN++;
    return S_OK;
}
HRESULT CPushMpcFilter::StartStreaming()
{
    m_stopReq = false; PlayerWaits(false); m_needPreroll = true; m_discNext = true; m_coreDisc = true; m_eos = false;
    OnClock();
    StartThreads();
    OpenScreens();
    return S_OK;
}
HRESULT CPushMpcFilter::StopStreaming()
{
    const int64_t q0 = Qpc();
    const pm::WhileWaiting stop([this](double ms) { return WaitsOn(ms); });
    LetTitleGo();
    StopThreads();
    if (m_late) AwaitCore(m_lateGen);   // a late reload is adopted only while this file plays: behind the stop the film takes the engine anew
    ReleaseLate();
    DrainCore(true);
    Log(std::format("StopStreaming: threads joined, pushcore drained in {:.1f} ms", QpcMs(Qpc() - q0)));
    return S_OK;
}
STDMETHODIMP CPushMpcFilter::Stop()
{
    const int64_t q0 = Qpc();
    Log("Stop requested");
    m_stopReq = true; PlayerWaits(true); m_stepMode = false; WakeAll(); m_displays.Cancel();
    HRESULT hr = CTransformFilter::Stop();
    RecRow("end", 0, nullptr, "end", "Stop done: the end mark (a reload running at Stop has ended or been abandoned)");   // R45: logs only; R49: kRecDraining = a drain Stop cut
    if (m_drainQpc.exchange(0)) Log("settings reload: its drain was cut by Stop: abandoned (the reload did not run; the request stays and drains afresh at the next run)");   // the threads are joined
    Log(std::format("Stop done in {:.1f} ms -> 0x{:08X}", QpcMs(Qpc() - q0), uint32_t(hr)));
    return hr;
}
STDMETHODIMP CPushMpcFilter::Pause()
{
    const FILTER_STATE was = m_State;
    if (REFERENCE_TIME film = 0, clock = 0; StreamNow(film, &clock)) { std::lock_guard<std::mutex> lk(m_catchLock); m_catchUp.Pauses(clock, int64_t(QpcMs(Qpc()) * 1e4)); }
    if (was == State_Stopped) m_osdFileSerial.fetch_add(1);   // P846: the status box's per-file counters start over
    if (was == State_Running) { m_stepMode = true; m_stepSkips = 0; m_pauseFromRunQpc = Qpc(); }
    Log(std::format("P419 Pause entry (from {}): {}", was == State_Stopped ? "stopped" : was == State_Running ? "running" : "paused", CopierWhere()));
    bool p419Busy = false;
    if (was == State_Running) { std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock); if (lk.owns_lock()) CloseRetired("the player paused"); else p419Busy = true; }
    if (p419Busy) Log("P419 Pause: the core lock was BUSY at entry (the retired graph is not closed now)");
    HRESULT hr = CTransformFilter::Pause();
    m_stopReq = false; PlayerWaits(false); m_ahead.Stands(false);
    WakeAll();
    Log(std::format("Pause (from {})", was == State_Stopped ? "stopped" : was == State_Running ? "running" : "paused"));
    if (was == State_Stopped && !m_graphLogged) { m_graphLogged = true; LogGraph(); }
    // a PushMPC player starts: once per process, the Plex proxy / libmpv swaps are re-checked after an app update
    // (hidden, not elevated; a UAC prompt only when one must go back in). Replaces the elevated logon tasks.
    if (was == State_Stopped) pm::PostLaunch([] { if (pm::MaybeRecheckRoutes()) Log("route re-check started (pushmpc-install.ps1 recheck)"); });   // S6a: never on the graph thread
    return hr;
}
std::wstring CPushMpcFilter::UpstreamChain()
{
    std::wstring s; IPin* p = m_pInput ? m_pInput->GetConnected() : nullptr; ComPtr<IPin> hold;
    for (int i = 0; p && i < kChainMost; ++i) {
        const ComPtr<IBaseFilter> f = FilterOf(p);
        if (!f) break;
        FILTER_INFO fi = {}; f->QueryFilterInfo(&fi); if (fi.pGraph) fi.pGraph->Release();
        s += (s.empty() ? L"" : L" <- ") + std::wstring(fi.achName);
        ComPtr<IEnumPins> e; ComPtr<IPin> in, up; p = nullptr;
        if (FAILED(f->EnumPins(&e))) break;
        while (e->Next(1, &in, nullptr) == S_OK) { PIN_DIRECTION d; in->QueryDirection(&d); if (d == PINDIR_INPUT && SUCCEEDED(in->ConnectedTo(&up)) && up) break; in.Reset(); }
        if (!up) break;
        hold = up; p = hold.Get();
    }
    return s.empty() ? std::wstring(L"(not connected)") : s;
}
void CPushMpcFilter::LogGraph()
{
    if (!m_pGraph) return;
    ComPtr<IEnumFilters> ef;
    if (FAILED(m_pGraph->EnumFilters(&ef))) return;
    ComPtr<IBaseFilter> f;
    while (ef->Next(1, &f, nullptr) == S_OK) {
        FILTER_INFO fi = {}; f->QueryFilterInfo(&fi); if (fi.pGraph) fi.pGraph->Release();
        CLSID cls = {}; f->GetClassID(&cls); wchar_t g[64] = {}; StringFromGUID2(cls, g, 64);
        std::wstring line = std::wstring(L"graph: ") + fi.achName + L" " + g;
        ComPtr<IEnumPins> ep;
        if (SUCCEEDED(f->EnumPins(&ep))) {
            ComPtr<IPin> p;
            while (ep->Next(1, &p, nullptr) == S_OK) {
                PIN_DIRECTION d = PINDIR_INPUT; p->QueryDirection(&d);
                ComPtr<IPin> peer; p->ConnectedTo(&peer);
                FILTER_INFO pf = {};
                if (const ComPtr<IBaseFilter> of = FilterOf(peer.Get())) { of->QueryFilterInfo(&pf); if (pf.pGraph) pf.pGraph->Release(); }
                line += std::wstring(d == PINDIR_INPUT ? L" | in<-" : L" | out->") + (peer ? pf.achName : L"(none)");
                p.Reset();
            }
        }
        LogW(line);
        f.Reset();
    }
}
STDMETHODIMP CPushMpcFilter::Run(REFERENCE_TIME t)
{
    HRESULT hr = CTransformFilter::Run(t);
    m_resumedQpc = Qpc(); m_gaveQpc = 0;
    m_osdResumeQpc.store(m_resumedQpc);   // P903: before the bump: the deliverer skips frames handed over before the resume
    m_osdRunSerial.fetch_add(1);   // P903: the deliverer restarts graph A (no single huge pause interval plotted)
    AdmPost(pm::step::PostGrace(pm::step::kParams.graceRun)); m_ahead.Stands(true);
    pm::step::PostBreak(m_breaks, pm::step::Broke::Stand);   // the film stood still: a count it gave up may come back here
    WakeAll();
    Log(std::format("Run (tStart {})", t));
    return hr;
}
HRESULT CPushMpcFilter::NewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate)
{
    Log(std::format("NewSegment start {:.3f} s rate {}", start / 1e7, rate));
    m_segQpc = Qpc(); m_segSamples = 0; m_segStart = start;
    // the playback rate (F9): the splitter's timestamps are divided by it, so the source interval is the measured
    // interval at 1.0x divided by the rate, set at once (one Auto decision per change, no estimate converging)
    const double r = rate > 0 ? rate : 1.0, was = m_rate.load();
    m_rate = r;
    RestartTracking();
    if (std::fabs(r - was) > 1e-6) {
        const double base = m_baseStepMs.load();
        RescaleSteps(base, was, r);
        m_rateQpc = Qpc();         // R-RATE1: the GPU timings of the next 3 s are not learned from
        m_rateSerial++;            // the Auto thread wakes on it (round 2, F9)
        pm::step::PostBreak(m_breaks, pm::step::Broke::Speed);   // FG admission re-decides at once against the new interval (round 2, F9)
        Log(std::format("playback rate {} -> {}: source interval {:.3f} ms ({:.3f} fps){}", was, r, base > 0 ? base / r : double(m_atpf) / 1e4 / r,
            base > 0 ? 1000.0 / (base / r) : 1e7 / double(m_atpf) * r, base > 0 ? "" : " (from the media type until the timestamps are measured)"));
    }
    ClearSeekStep("NewSegment");
    return CTransformFilter::NewSegment(start, stop, rate);
}
void CPushMpcFilter::ClearSeekStep(const char* why)
{
    if (!m_stepMode || !m_pauseFromRunQpc || QpcMs(Qpc() - m_pauseFromRunQpc) > 1000.0) return;
    m_stepMode = false;
    Log(std::format("{} {:.0f} ms after the pause: a seek, not a frame step: step mode off ({} generated frames skipped)", why, QpcMs(Qpc() - m_pauseFromRunQpc), m_stepSkips));
}
HRESULT CPushMpcFilter::BeginFlush()
{
    m_flushing = true; m_flushGen++;
    m_flushStartQpc = Qpc();
    ClearSeekStep("BeginFlush");
    RestartTracking();
    WakeAll();
    Log("BeginFlush");
    return CTransformFilter::BeginFlush(); // downstream first wakes a Deliver waiting inside MPC-VR
}
HRESULT CPushMpcFilter::EndFlush()
{
    const pm::WhileWaiting word([this](double ms) { return WaitsOn(ms); });
    {
        CAutoLock lck(&m_csReceive);
        // the copier returns every lease it holds when it sees the flush; the deliverer is out of Deliver
        const uint32_t gen = m_flushGen;
        for (int i = 0; i < 1000 && (m_copierAck.load() != gen || m_inDeliver) && m_threadsRunning; i++) Sleep(1);
        ClearReady();
        DrainCore(true);
        OnClock();
        m_eos = false; m_needPreroll = true; m_discNext = true; m_firstAfterFlush = true;
        { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); SubmitRestartLocked(); }   // the copier reads and resets the pts under the core lock
        pm::step::PostBreak(m_breaks, pm::step::Broke::Stand);
        SidePtsClear();
    }
    HRESULT hr = CTransformFilter::EndFlush(); // downstream EndFlush before anything new is delivered
    m_flushing = false;
    WakeAll();
    Log("EndFlush");
    return hr;
}
// the submit side starts over (a flush, a reload, a late take-over): the next submit posts a discontinuity and has no pts to compare
void CPushMpcFilter::SubmitRestartLocked()
{
    m_coreDisc = true; Rests(false); Tell({});
    m_lastSubmitPts = INT64_MIN;
}
void CPushMpcFilter::SidePtsClear()
{
    std::lock_guard<std::mutex> sl(m_sideLock);
    m_sideByPts.clear();
}
HRESULT CPushMpcFilter::EndOfStream()
{
    Log("EndOfStream from upstream");
    if (m_segQpc && m_segSamples.load() == 0) {
        // the decoder ended the video without one frame since the segment started: the audio plays on over a black
        // picture. Not ours to fix (no frame came in), but it must not be silent: say it in the log and the status.
        Log(std::format("WARNING: the video stream ended {:.0f} ms after NewSegment with NO video frame from upstream (audio may play on over a black picture); the upstream chain: {}",
            QpcMs(Qpc() - m_segQpc), Narrow(UpstreamChain())));
        SetStatus(L"the video decoder sent no frames (end of stream right after the start); see the log");
    }
    if (m_facts->mode == Mode::PassSys) return CTransformFilter::EndOfStream();
    m_eos = true;   // before the look: who takes the graph away meanwhile finds it
    if (m_facts->mode == Mode::Active) SetEvent(m_hSubmit); else EndsHere();
    return S_OK;
}

// ------------------------------------------------------------------------------------------------ Receive (streaming thread)
void CPushMpcFilter::SetPassStride(UINT widthPixels)
{
    m_outStride = widthPixels * UINT(m_passConv != pm::pass::Conv::None ? pm::pass::BytesPerPixel(m_passConv) : m_inP010 ? 2 : 1);
}
// another picture goes on to the renderer: its type and its buffers are agreed anew, as between a decoder and its renderer. false: it does not take it (yet); its last picture stands, and the next one asks again
bool CPushMpcFilter::PassPicture()
{
    CMediaType mt(m_inMt);
    if (m_passConv != pm::pass::Conv::None) BuildConvType(m_passConv, &mt);
    const HRESULT hr = Out()->Renew(mt, BytesOf(mt));
    if (const bool was = std::exchange(m_passRefused, FAILED(hr)); m_passRefused && !was) {
        Log(std::format("pass-through: the renderer does not take the film's new picture ({}x{}): 0x{:08X}", m_inW, m_inH, uint32_t(hr)));
        SetStatus(L"pass-through: the film's picture has another size now, and the renderer does not take it");
    } else if (was && !m_passRefused) SayPass();
    return !m_passRefused;
}
HRESULT CPushMpcFilter::PassSysmem(IMediaSample* pIn, bool timed, REFERENCE_TIME t0, REFERENCE_TIME t1)   // t0, t1: TrackPts's output time
{
    const bool renewed = m_passNext == PassNext::Picture;
    if (renewed && !PassPicture()) return S_OK;
    IMediaSample* out = nullptr;
    HRESULT hr = m_pOutput->GetDeliveryBuffer(&out, timed ? &t0 : nullptr, timed ? &t1 : nullptr, 0);
    if (renewed) m_passNext = FAILED(hr) || !out ? PassNext::Words : PassNext::Nothing;   // without a buffer now: the type goes with the next picture
    if (FAILED(hr) || !out) return S_OK; // stopping or flushing
    AM_MEDIA_TYPE* omt = nullptr;
    if (out->GetMediaType(&omt) == S_OK && omt) {
        // the renderer asked for another stride (MPC-VR's CalcImageSize / QueryAccept)
        BITMAPINFOHEADER b; REFERENCE_TIME a; DWORD c, il, ax, ay;
        if (ParseVideo(omt, b, a, c, il, ax, ay)) {
            SetPassStride(UINT(b.biWidth));
            Out()->SetMt(CMediaType(*omt));
            Log(std::format("pass-through: downstream stride now {} bytes", m_outStride));
        }
        DeleteMediaType(omt);
    } else if (renewed) out->SetMediaType(&m_pOutput->CurrentMediaType());
    BYTE *src = nullptr, *dst = nullptr;
    pIn->GetPointer(&src); out->GetPointer(&dst);
    const UINT rows = m_inH * 3 / 2, rowBytes = m_inW * (m_inP010 ? 2 : 1);
    const bool converted = m_passConv != pm::pass::Conv::None;   // the renderer takes YUY2 / RGB32 only: converted on the CPU
    const long need = long(m_outStride) * long(converted ? m_inH : rows);
    if (src && dst && out->GetSize() >= need && pIn->GetActualDataLength() >= long(m_inStride * rows)) {
        if (m_passConv == pm::pass::Conv::Yuy2) pm::pass::ToYuy2(src, m_inStride, int(m_inW), int(m_inH), m_inP010, dst, m_outStride);
        else if (converted) pm::pass::ToRgb32(src, m_inStride, int(m_inW), int(m_inH), m_inP010, FilmColours().matrix == pm::YuvColour::kBt709, dst, m_outStride);
        else if (m_outStride == m_inStride) memcpy(dst, src, size_t(m_inStride) * rows);
        else for (UINT y = 0; y < rows; y++) memcpy(dst + size_t(y) * m_outStride, src + size_t(y) * m_inStride, std::min(rowBytes, m_outStride));
        out->SetActualDataLength(need);
    }
    if (m_passNext == PassNext::Words) {
        // the upstream type changed (colour description, shape): passed on, with the stride the downstream buffers have
        m_passNext = PassNext::Nothing;
        CMediaType mt(m_inMt);
        if (converted) BuildConvType(m_passConv, &mt);
        BITMAPINFOHEADER* bih = mt.formattype == FORMAT_VideoInfo2 ? &((VIDEOINFOHEADER2*)mt.pbFormat)->bmiHeader
            : mt.formattype == FORMAT_VideoInfo ? &((VIDEOINFOHEADER*)mt.pbFormat)->bmiHeader : nullptr;
        if (bih) bih->biWidth = LONG(m_outStride / UINT(converted ? pm::pass::BytesPerPixel(m_passConv) : m_inP010 ? 2 : 1));
        IPin* peer = m_pOutput->GetConnected();
        const HRESULT qa = peer ? peer->QueryAccept(&mt) : E_FAIL;
        Log(std::format("pass-through: upstream type change passed on: downstream QueryAccept -> 0x{:08X}", uint32_t(qa)));
        if (qa == S_OK) { out->SetMediaType(&mt); Out()->SetMt(mt); }
    }
    if (timed) out->SetTime(&t0, &t1); else out->SetTime(nullptr, nullptr);
    REFERENCE_TIME m0, m1;
    if (SUCCEEDED(pIn->GetMediaTime(&m0, &m1))) out->SetMediaTime(&m0, &m1);
    out->SetSyncPoint(pIn->IsSyncPoint() == S_OK);
    out->SetDiscontinuity(pIn->IsDiscontinuity() == S_OK);
    out->SetPreroll(pIn->IsPreroll() == S_OK);
    // side data (HDR, Dolby Vision) goes along when the downstream sample can hold it
    ComPtr<IMediaSideData> sIn, sOut;
    if (SUCCEEDED(pIn->QueryInterface(__uuidof(IMediaSideData), (void**)&sIn)) && SUCCEEDED(out->QueryInterface(__uuidof(IMediaSideData), (void**)&sOut))) {
        for (const GUID* g : kSideGuids) { const BYTE* p = nullptr; size_t n = 0; if (SUCCEEDED(sIn->GetSideData(*g, &p, &n)) && p && n) sOut->SetSideData(*g, p, n); }
    }
    hr = m_pOutput->Deliver(out);
    out->Release();
    m_delivered++;
    return hr;
}

// A type that comes while the film plays. LAV attaches its final one to the first sample: the stride, and the colour description it found in the
// bitstream (HDR10/HLG transfer, BT.2020); in a stream the picture itself may become another one.
void CPushMpcFilter::TypeArrived(const CMediaType& mt)
{
    const pm::FilmColour was = FilmColours();
    const pm::InputFacts next = InputOf(mt, InputIs());
    const pm::InputChange now = pm::InputChangeOf(InputIs(), next);
    if (m_facts->mode == Mode::Active && (now.picture || now.shape)) LetOut();   // the pictures inside are drawn by what they were made from
    const Mode mode = m_facts->mode;
    TakeInput(mt, next);
    DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;
    Log(std::format("input sample media type change: {} {}x{} (visible {}x{}), stride {}, colour {} (range {} matrix {} primaries {} transfer {})", m_inP010 ? "P010" : "NV12", m_inW, m_inH, m_visW.load(), m_visH.load(), m_inStride,
        m_inCtrl ? "present" : "absent", (int)ex.NominalRange, (int)ex.VideoTransferMatrix, (int)ex.VideoPrimaries, (int)ex.VideoTransferFunction));
    if (mode == Mode::PassSys) {
        if (now.picture) m_passNext = PassNext::Picture;
        else if (m_passNext == PassNext::Nothing && (now.shape || (now.colour && m_passConv == pm::pass::Conv::None))) m_passNext = PassNext::Words;   // a converted picture's colours stay as they were
        return;
    }
    // pushcore's graph is made for one picture and one description of its colours. Another picture needs another graph, and the film's own pictures come meanwhile, as at its start;
    // so does an open that began from the connection's type, where LAV names no colours yet, and is for a film of other ones
    const bool opening = mode == Mode::Warmup && m_openStarted;
    std::unique_lock<std::mutex> one(m_leaveLock);   // a rebuild that ends now takes over before this, or not at all (DoReload)
    if ((now.picture && (opening || mode == Mode::Active)) || (now.colour && opening && !pm::ShownAlike(was, FilmColours()))) {
        CloseBeside("pushcore (the film's picture before)");
        Log(now.picture ? "the film's picture is another one: pushcore is opened again for it" : "the early open was for a film of other colours: abandoned, opened again for the colour description that came");
        if (mode == Mode::Active) { SetMode(Mode::Warmup); SetStatus(L"opening pushcore (source frames shown meanwhile)"); }
    }
    if (now.picture) { const OutFmt g = GuessOut(OutFmtNow().fmt); RequestOutSize(g.w, g.h, "the film's new picture"); NewPicture(); }
    else if (now.shape) { const OutFmt g = OutFmtNow(); RequestOutSize(g.w, g.h, "the film's new shape"); }
    one.unlock();
    if (now.colour && (mode == Mode::Warmup || mode == Mode::Active)) {
        // the output format stays the connected one (no runtime format change into MPC-VR): an HDR stream
        // in an SDR connection is tone-mapped by PushFPS, an SDR stream in an HDR10 one is put into PQ BT.2020
        const OutFmt cur = OutFmtNow();
        if (InputHdr() != IsHdrFmt(cur.fmt))
            Log(std::format("the stream is {} but the connection is {}: kept; {}", InputHdr() ? "HDR" : "SDR", cur.Str(),
                InputHdr() ? "PushFPS tone-maps it to SDR" : "the SDR picture is carried as PQ BT.2020 (SDR white 203 cd/m2)"));
    }
    if (m_facts->mode == Mode::Warmup && (now.picture || now.colour) && (m_sideChecked || !InputHdr())) StartOpen(nullptr);   // HDR's first sample: Receive opens with its side data
}
// Streaming thread: no source frame goes in before the last one's pictures were drawn for the renderer. As the drain before a rebuild (DrainBeforeReload), with the same end to the wait
void CPushMpcFilter::LetOut()
{
    const int64_t q0 = Qpc();
    pm::reload::DrainStep v = pm::reload::DrainStep::Wait;
    struct HeldOff { std::atomic<bool>& h; ~HeldOff() { h = false; } } heldOff{ m_held };
    while (v == pm::reload::DrainStep::Wait && !m_flushing && !m_stopReq && !m_quit && m_facts->mode == Mode::Active && !m_facts->reloading && !m_health) {
        REFERENCE_TIME now = 0;
        const bool clock = StreamNow(now);
        {
            std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock);
            if (lk.owns_lock()) v = pm::reload::DrainVerdict(m_core && m_api->drain, m_core && m_api->drain ? m_api->drain(m_core, 1) : PUSHCORE_ERROR, clock, now, m_lastSubmitPts, m_atpf);
        }
        if (v != pm::reload::DrainStep::Wait) break;
        m_held = true; Rests(false); SetEvent(m_hSubmit);
        WaitForSingleObject(m_hLease, kLeaseWaitMs);
    }
    { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core && m_api->drain) (void)m_api->drain(m_core, 0); m_coreDisc = true; }
    Log(std::format("the pictures inside pushcore {} ({:.0f} ms)", v == pm::reload::DrainStep::Reload ? "came out first" : "did not all come out", QpcMs(Qpc() - q0)));
}
// a source frame that comes too late is not processed while that brings the film back on the clock (pm::measure::CatchUp)
bool CPushMpcFilter::SkipsLate(REFERENCE_TIME pts, int64_t cameQpc)
{
    REFERENCE_TIME film = 0, clock = 0, next = 0;
    if (!StreamNow(film, &clock)) return false;
    const auto units = [](int64_t qpc) { return int64_t(QpcMs(qpc) * 1e4); };
    const int64_t real = units(Qpc()), gave = m_gaveQpc, waited = gave ? units(cameQpc - gave) : 0; bool skip = false, sound = false;
    { std::lock_guard<std::mutex> lk(m_catchLock); skip = m_catchUp.Skip(clock, real, waited, pts, m_atpf); next = clock - m_catchUp.Behind(clock, real); sound = m_catchUp.ForSound(); }
    if (skip && (m_skippedIngest++ < kFirstLogged || m_skippedIngest % 100 == 0))
        Log(std::format("catch-up: source frame {:.3f} s skipped, {:.1f} ms late ({} so far)", pts / 1e7, (film - pts) / 1e4, m_skippedIngest.load()));
    if (next < film) {
        AdmPost(pm::step::PostGrace(pm::step::kParams.graceSeek));   // what was late up to here says nothing of this PC
        Log(std::format("{}, {:.1f} ms late: the film plays {:.4f} ms behind the clock from here on{}", sound ? std::format("the source gave nothing for {:.0f} ms", waited / 1e4) : "the source gives pictures no faster than they play", (film - pts) / 1e4, (clock - next) / 1e4,
            sound ? ", less what the clock stands for the sound" : ""));
    }
    if (next == clock && m_behind) Log("the film is back on the clock");
    m_behind = next < clock;
    return skip;
}
HRESULT CPushMpcFilter::Receive(IMediaSample* pIn)
{
    ++m_segSamples;
    if (m_flushing || m_stopReq) return S_OK;
    const int64_t cameQpc = Qpc();
    struct Done { std::atomic<int64_t>& q; ~Done() { q = Qpc(); } } done{ m_gaveQpc };
    const pm::WhileWaiting word([this](double ms) { return WaitsOn(ms); });
    CMediaType type; bool comes = In()->TakeAgreed(type);
    if (AM_MEDIA_TYPE* pmt = nullptr; pIn->GetMediaType(&pmt) == S_OK && pmt) { type = *pmt; comes = true; DeleteMediaType(pmt); }
    if (comes) TypeArrived(type);
    // the input samples are recycled by LAV: their side data is cleared once this frame is done
    struct ClearSideOnExit {
        IMediaSample* s;
        ~ClearSideOnExit() { ComPtr<IPushMpcSideClear> c; if (SUCCEEDED(s->QueryInterface(__uuidof(IPushMpcSideClear), (void**)&c))) c->ClearSide(); }
    } clearSide{ pIn };
    m_inFrames++;
    REFERENCE_TIME rtStart = 0, rtStop = 0;
    const bool timed = SUCCEEDED(pIn->GetTime(&rtStart, &rtStop));
    const REFERENCE_TIME rawStart = rtStart;   // as the upstream gave it (the side trace's src column)
    rtStart = TrackPts(rtStart, timed, pIn->IsDiscontinuity() == S_OK);   // the one input-time check, pass-through included (TS-2)
    if (m_facts->mode == Mode::PassSys && !m_cfg.enable && m_offWatch.Look([] { return UserSettings(); }) && m_offWatch.Last().enable) {
        Log("PushMPC was switched on while the film plays: the connection was made without it");
        RequestReopen(true);
    }
    if (m_facts->mode == Mode::PassSys) return PassSysmem(pIn, timed, rtStart, rtStart + (rtStop - rawStart));
    if (m_openDeferred && !m_openStarted && m_facts->mode == Mode::Warmup && (m_baseStepMs.load() > 0 || QpcMs(Qpc() - m_deferQpc) >= kDeferMostMs)) {
        Log(std::format("deferred open starts {:.0f} ms later: {}", QpcMs(Qpc() - m_deferQpc),
            m_baseStepMs.load() > 0 ? std::format("{:.3f} fps measured", SourceInfo().fps) : std::string("no timestamps yet (700 ms), the media type's rate is used")));
        StartOpen(nullptr);
    }
    if (!m_ilDecided) CheckInterlace(pIn);
    MeasureContent(pIn, rtStart, pIn->IsDiscontinuity() == S_OK);
    TakeAgain();
    TellTitle();

    if (!m_sideChecked) {
        m_sideChecked = true;
        SideData all; all.CopyFrom(pIn, true);
        { SideData hs; hs.CopyFrom(pIn, false); std::lock_guard<std::mutex> sl(m_sideLock); m_hdrSide = std::move(hs); }
        Log(std::format("first sample: side data {}{}{}{}", all.m.empty() ? "none" : "", all.m.count(IID_MediaSideDataHDR) ? "HDR mastering " : "",
            all.m.count(IID_MediaSideDataHDR10Plus) ? "HDR10+ " : "", all.m.count(IID_MediaSideDataDOVIMetadataV2) ? "Dolby Vision RPU" : ""));
        if (all.m.count(IID_MediaSideDataDOVIMetadataV2) || all.m.count(IID_MediaSideDataDOVIRPU)) {
            if (m_dvP5 || !InputHdr()) {
                // Profile 5 (IPT-PQ-C2 base, no HDR10 picture): converted per frame by pushcore from the RPU, as
                // PushFPS's own player does, then processed as HDR10 into the connection made at connect time.
                if (!m_dvP5 && CoreSupportsDvP5()) {
                    const bool restart = m_openStarted;
                    UseDvP5();
                    if (restart) CloseCore(true);
                    Log(std::format("Dolby Vision profile 5 found at the first sample: converted by pushcore into the connected {}{}", OutFmtNow().Str(),
                        restart ? "; the early open (SDR) was abandoned" : ""));
                } else if (!m_dvP5) {
                    Fallback(L"Dolby Vision profile 5 found at the first sample and this pushcore.dll has no profile 5 conversion: "
                             L"shown converted as plain YCbCr (wrong colours)");
                }
                if (m_dvP5) {
                    SideData p5 = all;
                    ToP5Output(p5);
                    std::lock_guard<std::mutex> sl(m_sideLock);   // the copier copies m_hdrSide under it
                    if (!m_hdrSide.m.count(IID_MediaSideDataHDR) && p5.m.count(IID_MediaSideDataHDR)) {
                        m_hdrSide.m[IID_MediaSideDataHDR] = p5.m[IID_MediaSideDataHDR];
                        if (p5.m.count(IID_MediaSideDataHDRContentLightLevel)) m_hdrSide.m[IID_MediaSideDataHDRContentLightLevel] = p5.m[IID_MediaSideDataHDRContentLightLevel];
                        Log("HDR10 static metadata taken from the RPU's level 6");
                    }
                }
            } else {
                // Profile 8.1 / 7 (HDR10 base layer): processed as HDR10; the RPU goes on every output sample (a
                // generated frame carries its real frame's), so MPC-VR's own Dolby Vision handling (reshaping, L1/L2
                // trims, with "prefer Dolby Vision") applies to the processed frames as it would to the decoded ones;
                // without "prefer Dolby Vision" MPC-VR plays the HDR10 base with its static metadata, as stock does.
                // Profile 8.4 (HLG base): pushcore turns the HLG picture into HDR10 PQ, which the RPU does not describe:
                // it is removed from those output samples (pm::OutputSideRule in the copier).
                DXVA2_ExtendedFormat exb; exb.value = m_inCtrl;
                Log(exb.VideoTransferFunction == kTransHLG
                    ? "Dolby Vision RPU with an HLG base layer: processed as HDR10 (HLG converted to PQ), the RPU is removed from the HDR10 output samples"
                    : "Dolby Vision RPU with an HDR10 base layer: processed as HDR10, the RPU is passed on every sample");
            }
        }
        if (m_facts->mode == Mode::Warmup && InputHdr()) StartOpen(pIn);
    } else {
        // HDR10 static metadata may arrive later or change: the latest goes on the processed samples
        SideData hs; hs.CopyFrom(pIn, false);
        if (!hs.m.empty()) { std::lock_guard<std::mutex> sl(m_sideLock); if (hs.m != m_hdrSide.m) { m_hdrSide = hs; Log("HDR side data updated from the source"); } }
    }
    NoteOsdSide(pIn);
    if (m_dvP5) {
        // this frame's conversion (pushcore gets it with the submit; the warm-up shaders use it too)
        m_dvCur = DvOf(pIn);
        if ((!m_dvCur.active || !m_dvCur.usable) && m_dvLastGood.active && m_dvLastGood.usable) {
            // hold the last good conversion (a scene with an MMR chroma mapping, a broken RPU) instead of skipping frames
            if (m_dvUnusable++ < kFirstLogged || m_dvUnusable % 100 == 0)
                Log(std::format("Dolby Vision profile 5: frame without a usable RPU conversion ({}): the last good conversion is held ({} in a row)",
                    !m_dvCur.active ? "no colour block" : m_dvCur.unsupported ? "unsupported mapping (MMR)" : "unusable curve", m_dvUnusable));
            m_dvCur = m_dvLastGood;
        } else if (!m_dvCur.active || !m_dvCur.usable) {
            // none seen yet: PushFPS's player refuses such a frame rather than showing it unconverted: the frame is skipped
            if (m_dvUnusable++ < kFirstLogged || m_dvUnusable % 100 == 0)
                Log(std::format("Dolby Vision profile 5: frame without a usable RPU conversion ({}): skipped ({} in a row)",
                    !m_dvCur.active ? "no colour block" : m_dvCur.unsupported ? "unsupported mapping (MMR)" : "unusable curve", m_dvUnusable));
            if (m_dvUnusable >= kDvUnusableMost && m_facts->mode != Mode::PassD3D) Fallback(L"Dolby Vision profile 5 RPU cannot be converted (48 frames in a row)");
            if (m_facts->mode != Mode::PassD3D) return S_OK;
        } else {
            m_dvUnusable = 0;
            m_dvLastGood = m_dvCur;
        }
    }

    const bool taken = SUCCEEDED(Upload(pIn));
    if (DeviceGone()) { DeviceLost(2, "D3D11 device removed"); return S_OK; }   // whatever plays: opening, the engine's pictures or the film's own
    if (!taken) return S_OK;

    if (m_cfg.simulateLostSec && m_facts->mode == Mode::Active && !m_deviceLostSeen && QpcMs(Qpc() - m_activeQpc) >= m_cfg.simulateLostSec * 1000.0) {
        DeviceLost(m_cfg.simulateLostMode == 2 ? 2 : 1, "simulated");
    }
    if (m_facts->mode == Mode::Warmup && m_openStarted && m_cfg.paceWarmup) {
        // fast start: while the graph opens, the source frames are taken just ahead of the clock (LAV would decode ~0.4 s
        // ahead into our queue): the first generated frames then show right after the open, not after the queued frames
        for (int i = 0; i < 100 && !m_flushing && !m_stopReq && !m_quit; ++i) {
            REFERENCE_TIME now = 0;
            if (!StreamNow(now) || rtStart - now <= 2 * m_atpf) break;
            if (!m_job) break;
            { std::lock_guard<std::mutex> lk(m_job->lock); if (m_job->done) break; }
            Sleep(4);
        }
    }
    if (const Opened o = m_facts->mode == Mode::Warmup ? OpenFinished() : Opened::NotYet; o != Opened::NotYet) {
        if (o == Opened::Runs && TryActivate(rtStart)) {
            m_coreDisc = true;
            SetMode(Mode::Active);
            AdmPost(pm::step::PostGrace(pm::step::kParams.graceStart)); // 2 s: the first GPU batches after activation run cold (one measured 47 ms against a 38 ms budget)
            RequestOutSize(m_oi.width, m_oi.height, "pushcore output size");
            if (const OutFmt cur = OutFmtNow(); bool(m_oi.hdrOutput) != IsHdrFmt(cur.fmt)) Log(std::format("pushcore output is {} into {}: converted", m_oi.hdrOutput ? "HDR10" : "SDR", cur.Str()));
            if (m_cfg.watch && LegacyMode()) StartWatcher();
            StartAuto();
        } else {
            std::string e;
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); e = m_openError; }
            if (m_job->away) AwaitCore(Fallback(pm::live::kLeft));   // a call of an earlier film
            else Fallback(L"pushcore open failed: " + Widen(e));
        }
    }
    if (m_facts->mode == Mode::Active && !m_facts->reloading) {
        // back-pressure: the graph accepts a source frame once the outputs of the one two before are returned; it leaves
        // when the copier's output health shows source frames (one read per pass decides the path below too)
        struct HeldOff { std::atomic<bool>& h; ~HeldOff() { h = false; } } heldOff{ m_held };
        int can = 0; uint8_t health = 0;
        for (;;) {
            { const int64_t q = Qpc(); pm::reload::StampOwed(m_firstInQpc, m_lastCoreOutQpc, q); }   // output health: owed from here, every pass
            if (m_flushing || m_stopReq || m_quit || m_facts->mode != Mode::Active) return S_OK;
            if (m_facts->reloading) break;
            health = m_health.load();
            {
                // try-lock: a reload holds the core lock for seconds, and the source frames are shown meanwhile
                std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock);
                if (!lk.owns_lock()) { if (health) break; WaitForSingleObject(m_hLease, 1); continue; }
                if (!m_core) return S_OK;
                can = TestStuckOpen() && m_over.Expects(pm::ChangeOver::Kind::Change) ? 0 : m_api->canSubmit(m_core);
            }
            if (health || can) break;
            m_held = true;
            WaitForSingleObject(m_hLease, m_State == State_Running ? kLeaseWaitMs : DWORD(kRestMs));   // a film that stands still gives no picture back
        }
        m_held = false;
        // a rebuild started while this frame waited (round 5: with the drain before a rebuild this frame always waits
        // through it), or no output is owed too long: it is shown as a source frame below, not lost; a graph that takes it
        // still gets it (it can resume), one that does not starts its next pair fresh
        const bool showSrc = health != 0, toSource = m_facts->reloading || showSrc;
        int submitErr = PUSHCORE_OK;
        std::string submitErrText;
        if (showSrc && !can) m_coreDisc = true;
        else if (!m_facts->reloading) {
            if (!showSrc && SkipsLate(rtStart, cameQpc)) { m_coreDisc = true; return S_OK; }
            REFERENCE_TIME now = 0;
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (!m_core) return S_OK;
            const bool posted = m_coreDisc.exchange(false), disc = posted || pIn->IsDiscontinuity() == S_OK || rtStart <= m_lastSubmitPts;
            PushCoreSubmitTiming t = { sizeof(t), INT64_MIN, kSubmitWaitUs, m_cfg.admission ? pm::LadderSentWord(m_ladWord.load(), m_rung2Avail.load()) : 0 };   // P497: rung 2 = 3 where available; P498 (d), P659: one read of the word
            const double rate = m_rate.load() > 0 ? m_rate.load() : 1.0;   // the pair ENDING here runs at k (part B only: plan 0 -> 0, the struct as before)
            t.pairMultiplier = uint32_t(pm::PairOf(m_pairCad, m_tracker, !disc && m_lastSubmitPts != INT64_MIN ? (rtStart - m_lastSubmitPts) / 1e4 * rate : 0, rate, m_runSettings.plan, m_planStepMs, m_runSettings.multiplier).k);
            if (m_dvP5 && m_dvCur.active) {
                t.dvP5Active = 1;
                memcpy(t.dvP5YccToRgb, m_dvCur.ycc, sizeof(t.dvP5YccToRgb));
                memcpy(t.dvP5LmsToRgb, m_dvCur.lms, sizeof(t.dvP5LmsToRgb));
                memcpy(t.dvP5Curve, m_dvCur.curve, sizeof(t.dvP5Curve));
                if (m_dvCur.exact) { t.dvP5Exact = 1; memcpy(t.dvP5ExactCurve, m_dvCur.exactCurve, sizeof(t.dvP5ExactCurve)); }
            }
            if (m_cfg.admission && StreamNow(now)) t.streamNow100ns = now;
            AheadAsk(rtStart, !disc && m_lastSubmitPts != INT64_MIN, t);
            const int64_t q0 = Qpc();
            const int r = m_api->submit(m_core, m_upload.Get(), 0, rtStart, disc ? PUSHCORE_SUBMIT_DISCONTINUITY : 0, &t);
            m_submitMs += QpcMs(Qpc() - q0);
            if (r != PUSHCORE_OK) {
                submitErr = r; if (posted) m_coreDisc = true;   // a failed submit keeps the posted discontinuity
                submitErrText = m_api->lastError(m_core);
            } else {
            if (disc && m_firstAfterFlush) {
                // P71: a seek while playing gets no Run (its two grace windows): the first groups after the flush run cold
                // (pushcore keeps their timings out of the costs, cold_groups.h); their late frames are no evidence for a
                // step down. Armed here, not at EndFlush: the 250 ms windows would run out before the first delivery.
                AdmPost(pm::step::PostGrace(pm::step::kParams.graceSeek));
                Log(std::format("first submit after flush: pts {:.3f} s, {:.1f} ms after BeginFlush", rtStart / 1e7, QpcMs(Qpc() - m_flushStartQpc)));
            }
            m_firstAfterFlush = false;
            m_lastSubmitPts = rtStart; Rests(false); AheadSaw();
            if (m_over.Busy()) TryHandover(rtStart, t);
            (void)PicturesInside(0);   // a copy from before this picture would say that nothing is inside
            {
                // this source frame's side data (HDR10 static, HDR10+ dynamic, Dolby Vision RPU) for its outputs
                SideData sd; sd.CopyFrom(pIn, true);
                if (FILE* tf = pm::SideTraceFile()) pm::TraceSide(tf, "in", rtStart, &rawStart, sd.m);   // as the decoder gave it
                if (m_dvP5) ToP5Output(sd);
                std::lock_guard<std::mutex> sl(m_sideLock);
                if (sd.m.empty()) sd = m_hdrSide;
                sd.pairK = t.pairMultiplier;   // CAD-4b: pacing divides this pair's span by the k it was sent
                m_sideByPts[rtStart] = std::move(sd);
                while (m_sideByPts.size() > 32) m_sideByPts.erase(m_sideByPts.begin());
            }
            SetEvent(m_hSubmit);
            }
        }
        if (showSrc && rtStart > m_shownUpTo) m_shownUpTo = rtStart;   // atomic, no lock: this early leave never waits on a reload
        if (m_sizeAfterHandover) {
            m_sizeAfterHandover = false;
            RequestOutSize(m_oi.width, m_oi.height, "the full graph's output size");
        }
        if (submitErr != PUSHCORE_OK) {
            Log(std::format("submit failed {}: {}", submitErr, submitErrText));
            if (submitErr == PUSHCORE_DEVICE_LOST) DeviceLost(1, submitErrText);
            else if (submitErr == PUSHCORE_ERROR && !LeaveStanding()) Fault(L"pushcore error: " + Widen(submitErrText));
        }
        if (!toSource) return S_OK;
    }
    // warm-up, reload, fallback: the source frame at the source rate (converted, or copied in the source format)
    (void)SkipsLate(rtStart, cameQpc);   // the film's own pictures go by the same time; none of them costs enough to be left out
    CD3D11Sample* s = GetFree(OutFmtNow(), true);
    if (!s) return S_OK;
    DrawSource(s);
    s->side.CopyFrom(pIn, true); // the source frame's own side data, all of it
    if (m_dvP5) ToP5Output(s->side);
    if (VisionNow().On()) ApplyOutputSide(s->side, pm::OutputSideRule(m_dvP5 ? pm::DvIn::P5 : pm::DvIn::NotP5, false, false, true), m_oi);   // as the core's pictures beside it
    if (FILE* tf = pm::SideTraceFile()) pm::TraceSide(tf, "src", rtStart, &rawStart, s->side.m);
    ReadyItem it{ s, rtStart, rtStart + m_atpf, 2, m_inFrames, m_flushGen.load(), Qpc() };
    PushReady(it);
    return S_OK;
}
