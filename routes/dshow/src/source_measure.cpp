// What the DirectShow route measures on the source while it plays: the frame interval from the time stamps, interlacing and pulldown, the content class
// and the compression damage from the picture, the file itself and the user's choice for its show; SourceInfo hands it to Auto.
#include "routes/dshow/src/source_measure.h"
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/graph_life.h"
#include "routes/dshow/src/page_status.h"
#include "routes/dshow/src/PushMpcShows.h"
#include <algorithm>
#include <cmath>
#include <iterator>

static constexpr UINT kGuessW = 1920, kGuessH = 1080;     // before the input type is known
static constexpr int kPriorsLogged = 3;                    // samples whose flags are logged
static constexpr UINT kLeastSide = 16;                     // pixels
static constexpr double kBackJumpS = 5.0;                  // the stream went back by more: sample again
static constexpr int kP010Shift = 6;                       // P010 holds its 10 bits in the high bits
static constexpr double kShotLogS = 5.0;

// files this MPC-HC process found interlaced (CheckInterlace): their next connection is the source format
std::mutex g_ilLock;
std::set<std::wstring> g_interlacedFiles;
std::set<std::wstring> g_telecineFiles;

// ------------------------------------------------------------------------------------------------ Auto
pm::Source CPushMpcFilter::SourceInfo()
{
    pm::Source s;
    s.w = m_visW ? m_visW.load() : kGuessW; s.h = m_visH ? m_visH.load() : kGuessH;
    const double step = m_planStepMs.load();
    s.fps = step > 1.0 ? 1000.0 / step : 1e7 / double(m_atpf > 0 ? m_atpf : kFrame24p) * (m_rate.load() > 0 ? m_rate.load() : 1.0);
    s.hdr = InputHdr();
    s.tenBit = m_inP010;
    // bits per pixel per frame at the measured frame rate (a "29.97" tag on a 24p body would make it 25 % low)
    s.bppEq = pm::BitsPerPixel(m_bitrate, s.w, s.h, step > 1.0 ? 1000.0 / m_baseStepMs.load() : 1e7 / double(m_atpf > 0 ? m_atpf : kFrame24p), m_fourcc);
    m_bppNow = s.bppEq;
    s.contentClass = m_contentClass.load(); s.contentConf = m_contentConf.load(); s.contentCg = m_contentCg.load();
    // the page may set this show's choice while it plays (PushMpcShows.h)
    if (!m_showKey.empty()) m_showChoice = int(pm::ShowValue(m_showKey, pm::settings::kTable[pm::settings::kRow_animMode]));
    s.showChoice = m_showChoice.load();
    { std::lock_guard<std::mutex> lk(m_routeLock); s.route = m_route.Term(); }
    s.nrCut = m_nrCut.load();   // W3c-2: the Auto tick's NR cut hold (the page's Decide agrees with the running plan)
    s.nCad = pm::SeenFps(m_cadMs, m_nCad, m_rate.load(), s.cad, std::size(s.cad));   // CAD-8: the seen cadences at the playback rate (fps = their fastest: m_planStepMs = StepTracker::Plan)
    return s;
}
// The input time (TS-1: StepTracker::In, the one check; out-of-step times logged at 1, 2, 4 ... with the hit rate) and the source frame
// interval from the timestamps (F8, F9): pm::StepTracker (logic/measure/step.h; tests/contract/pacing.cpp).
// The first value goes to OnSourceRateMeasured: while the open is still running and that interval changes Auto's
// choice, the open is redone for it (a reopen is ~0.7 s of source frames; the old way was the wrong graph, then a
// 2.8-s rebuild). Afterwards a rate change only divides by the new rate (NewSegment).
REFERENCE_TIME CPushMpcFilter::TrackPts(REFERENCE_TIME pts, bool timed, bool disc)
{
    if (m_trackReset.exchange(false)) m_tracker.Reset();
    const double rate = m_rate.load() > 0 ? m_rate.load() : 1.0;
    const double was = m_tracker.base;
    const long long prev = m_tracker.last;
    const auto in = m_tracker.In(pts, timed, disc, rate, m_atpf);
    if (in.replaced && !(m_tracker.replaced & (m_tracker.replaced - 1)))
        Log(std::format("input time {:.3f} ms out of step after {:.3f} ms (limit {:.0f} ms): shown at {:.3f} ms; {} of {} input times replaced",
            pts / 1e4, prev / 1e4, pm::StepTracker::kMaxGapMs / rate, in.pts / 1e4, m_tracker.replaced, m_tracker.inputs));
    { const size_t n = std::min<size_t>(m_tracker.seen.size(), 4); for (size_t i = 0; i < n; ++i) m_cadMs[i] = m_tracker.seen[i]; m_nCad = n; }   // the whole set each call (only a new stream replaces an entry: seen only grows within a stream); > 4: the first 4
    const auto ev = in.ev;
    if (ev == pm::StepTracker::None) return in.pts;
    if (ev == pm::StepTracker::First) m_tracker.SnapBase(m_atpf / 1e4);
    m_baseStepMs = m_tracker.base;
    m_ptsStepMs = m_tracker.Step(rate);
    m_planStepMs = m_tracker.Plan(rate);
    if (ev == pm::StepTracker::First) {
        Log(std::format("source frame interval {:.3f} ms ({:.3f} fps at {}x), the median of the first {} timestamp steps; the media type says {:.3f} fps",
            m_tracker.Step(rate), 1000.0 / m_tracker.Step(rate), rate, pm::StepTracker::kFirst, 1e7 / double(m_atpf)));
        OnSourceRateMeasured();
    } else {
        Log(std::format("source frame interval re-measured: {:.3f} ms at {}x ({} windows of {} steps off by more than 10 %; was {:.3f} ms); plan {:.3f} ms",
            m_tracker.Step(rate), rate, pm::StepTracker::kSustain, pm::StepTracker::kWindow, was / rate, m_tracker.Plan(rate)));
    }
    return in.pts;
}
// e04b (F9): the tracker's state has one writing file: a new segment or a flush (the tracker and the content worker see a
// discontinuity), a rate change (the measured steps divided by the new rate at once)
void CPushMpcFilter::RestartTracking() { m_trackReset = true; m_contentDisc = true; }
void CPushMpcFilter::RescaleSteps(double base, double was, double r) { if (base > 0) m_ptsStepMs = base / r, m_planStepMs = m_planStepMs.load() * was / r; }
// A new input type (SetMediaType): every measurement above starts again, in this order; the content worker is stopped first
void CPushMpcFilter::ResetSourceMeasures()
{
    m_ilDecided = false; m_ilSeen = m_ilCount = 0; m_comb.Reset();   // interlacing: measured in the picture (CheckInterlace)
    StopContent(); m_content.Reset(); m_contentClass = 0; m_contentConf = 0.f; m_contentCg = false; m_contentLogged = -1; m_cgFollowLogged = true; { std::lock_guard<std::mutex> g(m_settleMx); m_settle.Reset(); }
    RestartNrHold();   // W3c-2: the NR cut hold starts again (facts_builder.cpp; the Auto tick resets its NrCutHold)
    m_art.Reset(); m_artNext = -1; m_artSeq = 0; m_artLogT = kLongAgoMs; m_artSkipped = 0;   // the worker is stopped: safe
    m_baseStepMs = 0; m_ptsStepMs = 0; m_planStepMs = 0; m_tracker = pm::StepTracker{}; m_nCad = 0; m_pairCad = 0; m_trackReset = false;   // a new stream: measured again
}
void CPushMpcFilter::NewPicture()
{
    if (!m_ilDecided) { m_comb.Reset(); m_ilSeen = m_ilCount = 0; }
    m_contentDisc = true;
}
// the first measured interval: while pushcore is still opening, an Auto choice that differs from the open's is opened
// again for it (no rebuild right after activation); once active, the Auto thread re-decides once (its 3 % rule)
void CPushMpcFilter::OnSourceRateMeasured()
{
    if (m_facts->mode != Mode::Warmup || !m_openStarted || LegacyMode()) return;
    PlanSettings opened; double openFps = 0;   // what the open was planned as, and the source rate it was planned for
    { std::lock_guard<std::mutex> lk(m_autoLock); opened = m_applied; openFps = m_appliedSrc.fps; }
    if (openFps <= 0) return;
    const double fps = SourceInfo().fps;
    if (std::fabs(fps - openFps) / openFps <= pm::kFpsMovedFrac) return;
    const pm::Settings u = m_appliedSettings.Now();   // S36: the open's plan source (the owner the open filled), so SameGraph compares like with like
    const pm::Choice c = DecideNow(u, m_display);
    const PlanSettings next = ToCore(u, c, m_display);
    // HDRC-2d6: the graph's shape only (pm::GraphPart): a live-only difference (Veyra's HDR curve, its peak once the display's
    // reading lands, deband) stays as m_applied's difference and reaches pushcore live at the next decide tick (setSettings)
    if (pm::SameGraph(pm::GraphPart(next), pm::GraphPart(opened))) {
        { std::lock_guard<std::mutex> lk(m_autoLock); KeepOpenPlanLocked(fps, c); }
        Log(std::format("the timestamps say {:.3f} fps (the open used {:.3f}): the same choice, the open goes on", fps, openFps));
        return;
    }
    Log(std::format("the timestamps say {:.3f} fps, the open was for {:.3f} fps and Auto chooses differently ({} instead of {}): opened again now",
        fps, openFps, Narrow(GraphKey(next)), Narrow(GraphKey(opened))));
    // at once, alongside the running open (abandoned): measured 2.9 s to active; waiting for the first open to finish
    // and then reopening took 5.3 s (a measured alternative only: no commit ever set its flag, so it never ran; flag removed, e04b)
    CloseCore(true);
    StartOpen(nullptr);
}
// The file the graph plays, as its source filter names it; empty when none says
std::wstring CPushMpcFilter::FilmFile()
{
    std::wstring f;
    if (!m_pGraph) return f;
    ComPtr<IEnumFilters> e;
    if (FAILED(m_pGraph->EnumFilters(&e)) || !e) return f;
    ComPtr<IBaseFilter> b;
    while (f.empty() && e->Next(1, &b, nullptr) == S_OK) {
        ComPtr<IFileSourceFilter> fs;
        LPOLESTR name = nullptr;
        if (SUCCEEDED(b.As(&fs)) && SUCCEEDED(fs->GetCurFile(&name, nullptr)) && name) { f = name; CoTaskMemFree(name); }
        b.Reset();
    }
    return f;
}
std::wstring CPushMpcFilter::SourceFile()   // lower case, to tell files apart
{
    std::wstring f = FilmFile();
    for (auto& c : f) c = wchar_t(towlower(c));
    return f;
}
// Interlacing from the samples (F6): with AMINTERLACE_IsInterlaced on the type, LAV marks each sample: a progressive
// frame carries AM_VIDEO_FLAG_WEAVE, an interlaced one does not (it carries the field order, AM_VIDEO_FLAG_FIELD1FIRST),
// a single field has AM_VIDEO_FLAG_FIELD1/FIELD2. Decided on the first 8 samples (half or more interlaced: interlaced).
// Interlaced: no PushFPS (the frames are converted at the source rate meanwhile), the file is remembered for this
// MPC-HC process and MPC-HC reopens it, so the next connection takes the source format and MPC Video Renderer
// deinterlaces it (the connected output type never changes at run time).
void CPushMpcFilter::CheckInterlace(IMediaSample* pIn)
{
    // The flags are a prior only (logged): LAV's type flag and its per-sample weave / field flags come from the bitstream,
    // and encoders set them on progressive pictures too (RC1 F6: progressive SD XviD). The verdict is the picture's own
    // field combing on moving areas (CombMeter: 24 moving frames, half or more combed = interlaced).
    DWORD flags = 0; bool have = false;
    ComPtr<IMediaSample2> s2;
    if (SUCCEEDED(pIn->QueryInterface(__uuidof(IMediaSample2), (void**)&s2)) && s2) {
        AM_SAMPLE2_PROPERTIES pr = {};
        if (SUCCEEDED(s2->GetProperties(sizeof(pr), (BYTE*)&pr))) { flags = pr.dwTypeSpecificFlags; have = true; }
    }
    const bool field = (flags & AM_VIDEO_FLAG_FIELD_MASK) != 0;
    const bool il = have ? (field || !(flags & AM_VIDEO_FLAG_WEAVE)) : (m_typeIlFlags & AMINTERLACE_DisplayModeMask) != AMINTERLACE_DisplayModeWeaveOnly;
    if (m_ilSeen < kPriorsLogged) Log(std::format("sample {}: type interlace 0x{:X}, sample flags {} -> {} (a prior; the picture decides)", m_ilSeen, m_typeIlFlags,
                                      have ? std::format("0x{:X}", flags) : std::string("none"), il ? (field ? "a field" : "an interlaced frame") : "a progressive frame (weave)"));
    m_ilSeen++;
    if (il && m_typeInterlaced) m_ilCount++;
    BYTE* src = nullptr;
    if (FAILED(pIn->GetPointer(&src)) || !src || pIn->GetActualDataLength() < LONG(m_inStride * m_inH)) return;
    // and the 2:3 pulldown cadence on the same frames (interlace_verdict.h: telecined film combs 2 of 5 frames, which the
    // combing alone calls progressive; the verdict waits for both)
    using pushmpc::content::InterlaceMeter;
    // the meters' flag (it only breaks the tie on line-doubled frames that a 1-line-per-field roll shares with a doubled
    // progressive scroll): +1 only when the type says interlaced and the sample is an interlaced frame or a field; else -1
    // (unknown). Never 0: LAV marks every sample once the type flag is on, and the weave flag it puts on a progressive
    // sample cannot be told from a default. A wrong call sticks either way (an interlaced verdict is remembered for the
    // process), but a wrong progressive one also runs frame generation on combed frames for the whole file; the +1 can be
    // wrong too (encoders flag progressive pictures interlaced, RC1 F6), costing frame generation, not the picture
    const int flag = have && m_typeInterlaced && il ? 1 : -1;
    InterlaceMeter::Verdict v = m_inP010 ? m_comb.Push(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), 8, flag)
                                         : m_comb.Push(src, ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 0, flag);
    // the give-up after kGiveUp samples (~10 s), counted here with the samples the meter never got (unreadable or short
    // ones), so it can come before the meter's own: the verdict is then what the meters decided so far (Finish: telecine
    // when the cadence says so, interlaced when the combing does), and progressive only without either (a still
    // picture shows no combing whatever its fields; line-doubled frames left unjudged: doubled-ambiguous)
    if (v == InterlaceMeter::kMeasuring) {
        if (m_ilSeen < InterlaceMeter::kGiveUp) return;
        v = m_comb.Finish();
    }
    m_ilDecided = true;
    if (v != InterlaceMeter::kInterlaced && v != InterlaceMeter::kTelecine) {
        Log(std::format("progressive (measured): {} of {} moving frames combed (field order: top first on {}, bottom first on {} of {} judged frames){}; flags said {} of {} samples interlaced",
                        m_comb.combed(), m_comb.measured(), m_comb.comb().topFirst(), m_comb.comb().bottomFirst(), m_comb.comb().parityMeasured(),
                        !m_comb.still() ? ""
                        : m_comb.doubledAmbiguous()
                            ? " (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
                            : " (too little motion to tell: treated as progressive)", m_ilCount, m_ilSeen));
        return;
    }
    const std::wstring file = SourceFile();
    if (v == InterlaceMeter::kTelecine) {
        // film carried in a TV signal: no frame generation from its combed pictures. The player shows the file as it
        // does without PushMPC (its renderer's own deinterlacing, if any): the file is reopened as the source format
        // (Eligibility: never through LAV's double-rate deinterlacer, which would make the film judder); without a
        // reopen (PotPlayer) the source frames go on at the source rate. Remembered for this process, as interlaced
        const auto& cd = m_comb.cadence();
        if (!file.empty()) { std::lock_guard<std::mutex> lk(g_ilLock); g_telecineFiles.insert(file); }
        const std::wstring why = std::format(L"film in a TV signal (2:3 pulldown measured: {} of {} moving frames combed, on phases {}-{} of the cycle of five, {})",
                                             cd.combed(), cd.measured(), cd.phase(), (cd.phase() + 1) % 5, cd.topFieldFirst() ? L"top field first" : L"bottom field first");
        LogW(L"telecine: " + why + L": no frame generation from its combed pictures");
        m_veto.Bump();
        const bool reopen = !file.empty() && pm::HostCanReopen(pm::HostPlayer());
        const bool converting = m_facts->mode == Mode::Warmup || m_facts->mode == Mode::Active || m_facts->mode == Mode::PassD3D;   // not the plain pass-through
        if (m_facts->mode == Mode::Warmup || m_facts->mode == Mode::Active) {
            CloseCore();
            Fallback(why + (reopen ? std::wstring(L"; ") + pm::HostName() + L" reopens the file and shows it as it does without PushMPC" : std::wstring()));
        }
        if (converting && !(reopen && RequestReopen())) SetStatus(L"no PushMPC (the source frames at the source rate): " + why);
        return;
    }
    if (!file.empty()) { std::lock_guard<std::mutex> lk(g_ilLock); g_interlacedFiles.insert(file); }
    const std::wstring why = std::format(L"interlaced input (field combing measured on {} of {} moving frames; field order: top first on {}, bottom first on {} of {} judged frames)",
                                         m_comb.combed(), m_comb.measured(), m_comb.comb().topFirst(), m_comb.comb().bottomFirst(), m_comb.comb().parityMeasured());
    LogW(L"interlaced: " + why);
#if PM_HAVE_LAV
    if (m_lav) {   // combed even with LAV's deinterlacer on: no second reopen, the source frames go on
        m_veto.Bump();
        if (m_facts->mode == Mode::Warmup || m_facts->mode == Mode::Active) { CloseCore(); Fallback(why + L" (LAV Video's deinterlacer was on)"); }
        return;
    }
#endif
    m_veto.Bump();   // never taken over again by a late reload, whatever the mode now
    if (m_facts->mode == Mode::Warmup || m_facts->mode == Mode::Active) {
        CloseCore();
        Fallback(why + (file.empty() || !pm::HostCanReopen(pm::HostPlayer()) ? std::wstring() : std::wstring(L"; ") + pm::HostName() + L" reopens the file so that MPC Video Renderer deinterlaces it"));
        if (!file.empty() && !RequestReopen()) SetStatus(L"no PushMPC (source frames converted by the filter, not deinterlaced): " + why);
    } else if (m_facts->mode == Mode::PassD3D) {
        // already on the source frames (a fallback, a reload past its bound): the reopen still lets the renderer deinterlace
        if (!file.empty() && !RequestReopen()) SetStatus(L"no PushMPC (source frames converted by the filter, not deinterlaced): " + why);
    }
}
// ContentDetect on every input sample (streaming thread): the luma / chroma cell grid of the system-memory sample
// (NV12 or P010, ~0.5 ms at 1080p), its timestamp; the class goes to Auto through m_contentClass (no names, no flags)
void CPushMpcFilter::MeasureContent(IMediaSample* pIn, REFERENCE_TIME pts, bool disc)
{
    const bool d = m_contentDisc.exchange(false) || disc;
    BYTE* src = nullptr;
    if (FAILED(pIn->GetPointer(&src)) || !src || pIn->GetActualDataLength() < LONG(m_inStride * m_inH * kHalfRows420 / 2) || m_inW < kLeastSide || m_inH < kLeastSide) return;
    const int64_t began = Qpc();
    using namespace pushmpc::content;
    const bool limited = true;   // LAV's NV12 / P010 output is video range
    ContentJob job;
    job.t = double(pts) / 1e7; job.disc = d;
    job.cells = m_inP010
        ? CellsFromYuv(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), reinterpret_cast<const uint16_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint16_t*>(nullptr),
                       ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), 16, limited)
        : CellsFromYuv(static_cast<const uint8_t*>(src), ptrdiff_t(m_inStride), static_cast<const uint8_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint8_t*>(nullptr),
                       ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 8, limited);
    // the artifact meter's lines (shadow mode), ~6 a second, only while a bitrate-keyed rule is on Auto: nothing otherwise
    if (m_artInPlay.load(std::memory_order_relaxed) && (m_artNext < 0 || job.t >= m_artNext || job.t < m_artNext - kBackJumpS)) {
        using pushmpc::artifacts::ArtifactMeter;
        m_artNext = job.t + 1.0 / ArtifactMeter::kSampleHz;
        job.tiles = m_inP010 ? ArtifactMeter::Sample(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), kP010Shift, 10, job.t, m_artSeq++)
                             : ArtifactMeter::Sample(static_cast<const uint8_t*>(src), ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 0, 8, job.t, m_artSeq++);
    }
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    {   // the image model's evidence: a 224x224 thumbnail about once a second, run on the model's own thread
        if (!m_contentModel) m_contentModel = std::make_unique<pushmpc::content::ContentModel>([this](const std::string& m) { Log(m); });
        if (!m_contentModel->Failed() && (m_contentModelNext < 0 || job.t >= m_contentModelNext || job.t < m_contentModelNext - kBackJumpS)) {
            m_contentModelNext = job.t + 1.0;
            auto in = m_inP010
                ? ClipInput(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), reinterpret_cast<const uint16_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint16_t*>(nullptr),
                            ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), 16, limited)
                : ClipInput(static_cast<const uint8_t*>(src), ptrdiff_t(m_inStride), static_cast<const uint8_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint8_t*>(nullptr),
                            ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 8, limited);
            if (!in.empty()) m_contentModel->Offer(std::move(in), job.t);
        }
    }
#endif
    job.ms = QpcMs(Qpc() - began);
    std::lock_guard<std::mutex> lk(m_cdMx);
    if (!m_cdThread.joinable()) m_cdThread = std::thread([this] { ContentLoop(); });
    if (m_cdQueue.size() >= 8) { m_cdQueue.clear(); job.disc = true; }   // the detector fell behind: a gap
    m_cdQueue.push_back(std::move(job));
    m_cdCv.notify_all();
}
void CPushMpcFilter::ContentLoop()
{
    using namespace pushmpc::content;
    while (true) {
        ContentJob job;
        {
            std::unique_lock<std::mutex> lk(m_cdMx);
            m_cdCv.wait(lk, [&] { return m_cdStop || !m_cdQueue.empty(); });
            if (m_cdStop) return;
            job = std::move(m_cdQueue.front()); m_cdQueue.pop_front();
        }
        const pm::NotedWork look{ m_notes, pm::measure::element::PictureLook, job.ms };
        if (job.disc) {   // a seek or a detector gap: ContentDetect, the artifact meter and the settle gate's span start again
            m_content.Discontinuity(); m_art.Discontinuity();
            std::lock_guard<std::mutex> g(m_settleMx); m_settle.Reset();
        }
        // the artifact meter (shadow mode): its own cut test on the sampled lines (ContentDetector's cut is private)
        if (job.tiles.ok() && m_art.Push(job.tiles)) {
            LogArtifacts(m_art.LastShot());
            // W3c-2: a shot closed by a scene cut (one shorter than the meter's kMinFrames closes none: not counted)
            if (m_art.LastShot().endedByCut) m_nrMeterCuts.fetch_add(1);
        }
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
        double p, pt;
        double pc; if (m_contentModel && m_contentModel->Take(p, pt, pc)) m_content.SetImageEvidence(p, pt, pc);
#endif
        if (!m_content.Push(job.cells, job.t)) continue;
        const State& st = m_content.Current();
        m_contentConf = st.confidence;
        {   // pm::ContentSettleGate: one vote per evaluated window with motion (a still window carries no evidence)
            std::lock_guard<std::mutex> g(m_settleMx);
            m_settle.Push(st.cls * 2 + (st.cg ? 1 : 0), st.drawnShare, st.imageDrawn, !st.still);
        }
        // still stretches (black, a logo, a title card, a slow fade): one line once a stretch lasts 4 windows (2 s) and
        // one when it ends; at most one stretch logged per 10 s (held-frame anime makes many short still stretches)
        if (st.still) {
            if (!m_contentStill) { m_contentStill = true; m_contentStillLogged = false; m_contentStillFrom = st.stillWindows; m_contentStillT = job.t; }
            if (!m_contentStillLogged && st.stillWindows - m_contentStillFrom + 1 >= 4 && job.t - m_contentStillLogT >= 10.0) {
                m_contentStillLogged = true; m_contentStillLogT = job.t;
                Log(std::format("content: still picture since {:.1f} s (almost no motion): windows skipped, no evidence until it moves{}", m_contentStillT,
                                st.imageEvidence ? " (with the image model)" : " (hand-built cues only)"));
            }
        } else if (m_contentStill) {
            m_contentStill = false;
            if (m_contentStillLogged)
                Log(std::format("content: moving again at {:.1f} s after {} still windows; judged fresh (as after a scene cut)", job.t, st.stillWindows - m_contentStillFrom + 1));
        }
        if (st.cls != m_contentClass.load()) m_contentClass = st.cls;   // the Auto thread re-decides on its next tick (<= 1 s)
        m_contentCg = st.cg;
        if (st.cls * 2 + (st.cg ? 1 : 0) != m_contentLogged) {
            m_contentLogged = st.cls * 2 + (st.cg ? 1 : 0);
            Log(std::format("content: {}{} ({:.0f} %), measured in the picture at {:.1f} s; drawn probability {:.2f}, evidence {:.1f}{}; class changes so far {}; {}",
                            ClassName(st.cls), st.cg ? " (rendered 3D CG)" : "", 100.0 * st.confidence, job.t, st.drawnShare, st.logOdds, st.imageEvidence ? " (with the image model)" : " (hand-built cues only)", st.changes, CgReadingText(st)));
            m_contentLoggedT = job.t; m_cgFollowLogged = st.cls == kUnknown;
        } else if (!m_cgFollowLogged && std::fabs(job.t - m_contentLoggedT) >= 8.0) {   // once a class stretch: the CG evidence builds after the change
            m_cgFollowLogged = true;
            Log(std::format("content: still {}{} at {:.1f} s; {}", ClassName(st.cls), st.cg ? " (rendered 3D CG)" : "", job.t, CgReadingText(st)));
        }
    }
}
// One line per shot (at most one every 5 s of stream time; the shots in between are counted), beside what the bitrate
// rule decides today. Shadow mode: nothing reads these scores.
void CPushMpcFilter::LogArtifacts(const pushmpc::artifacts::Shot& sh)
{
    if (!sh.valid) return;
    if (sh.t1 >= m_artLogT && sh.t1 - m_artLogT < kShotLogS) { ++m_artSkipped; return; }
    const double bpp = m_bppNow.load(), low = pm::policy::NumberOf(m_appliedSettings.Now().preset, pm::policy::Num::LowBitrate);
    const std::string rule = bpp < 0 ? std::string("unknown (bitrate unknown)")
        : std::format("{} ({:.3f} bits per pixel, threshold {:.2f})", bpp <= low ? "on" : "off", bpp, low);
    const pushmpc::artifacts::Shot st = m_art.Stream();
    Log(std::format("artifacts (measured, shadow): shot {:.1f}-{:.1f} s ({} frames{}): block {:.2f} ring {:.2f} band {:.3f} detail {:.3f} (grain {:.2f}), "
                    "confidence {:.2f}/{:.2f}/{:.2f}/{:.2f}; stream so far block {:.2f} ring {:.2f} band {:.3f} detail {:.3f} ({} shots{}); bpp rule says {}",
                    sh.t0, sh.t1, sh.frames, sh.endedByCut ? ", cut" : "", sh.block, sh.ring, sh.band, sh.detail, sh.noise,
                    sh.confBlock, sh.confRing, sh.confBand, sh.confDetail, st.block, st.ring, st.band, st.detail, m_art.shots(),
                    m_artSkipped ? std::format(", {} not logged", m_artSkipped) : std::string(), rule));
    m_artLogT = sh.t1; m_artSkipped = 0;
}
// The user's own animation-mode choice for this show (a preference store addressed by the series folder; nothing is
// detected from the path: the picture's class comes from ContentDetect)
void CPushMpcFilter::ShowChoiceOnce()
{
    if (m_showLooked) return;
    m_showLooked = true;
    m_showKey = pm::ShowKeyFor(SourceFile());
    if (!m_showKey.empty()) {
        m_showChoice = int(pm::ShowValue(m_showKey, pm::settings::kTable[pm::settings::kRow_animMode]));
        pm::SetCurrentShow(m_showKey);
        if (m_showChoice.load() >= 0) Log(std::format("animation mode: the user's choice for this show is {}", m_showChoice.load()));
    }
}
