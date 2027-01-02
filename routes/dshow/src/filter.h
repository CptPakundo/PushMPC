// The DirectShow filter's class: what it holds and what each part of it does; the bodies of more than one line are in .cpp files.
// Everything the class names comes in here, every macro it reads too (PM_HAVE_LAV): all files must see one and the same class.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <streams.h>
#include <dvdmedia.h>
#include <d3d9.h>
#include <dxva2api.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "ID3DVideoMemoryConfiguration.h"
#include "IMediaSideData.h"
#include <VersionHelpers.h>
#include <IVideoRenderer.h>                      // MPC Video Renderer's settings interface (live HDR settings)
#include "pushmpc/pushcore_abi.h"
#include "../../../logic/content/content_detect.h"   // what the picture is (class per shot), interlacing and the frame interval, measured
#include "pushmpc/interlace_verdict.h"           // interlacing and telecine (2:3 pulldown) on the same frames
#include "pushmpc/content_model.h"               // the optional image model behind ContentDetect (pmml, its own thread)
#include "pushmpc/artifact_meter.h"              // compression damage measured in the picture (shadow mode: logged, decides nothing)
#include "routes/dshow/src/PushMpcSettings.h"
#include "logic/vrr/policy.h"                      // pure VRR decisions shared with the portable routes
#include "logic/auto/decide_text.h"                // Decide: the plan (facts, costs, GPU table, methods, settings) and its notes' text
#include "logic/auto/step/plan.h"                  // the Auto tick's plan step
#include "logic/auto/step/given.h"                 // the film's breaks, the count it gave up
#include "logic/auto/step/failed.h"                // FailedEngines: an engine that failed twice in a film stays out
#include "logic/auto/step/gates.h"                 // the tick's gates and what it watches (RouteWatch, NrCutHost, ContentSettleGate)
#include "logic/auto/step/keeps.h"                 // what a delivery-cap step keeps as it runs
#include "logic/measure/step.h"                    // StepTracker: the source frame interval
#include "logic/measure/pacing.h"                  // CatchUp: a film behind its clock
#include "platform/gpu/nvidia/drs_profile.h"       // NvApiIo: the VRR module's driver reader
#include "platform/display/reader.h"               // QueryDisplay, DisplayReader, the host player and its window
#include "platform/ahead/seat.h"                    // the film read ahead of the player
#include "platform/core/core_film.h"           // what the running pictures cost, to and from the one store
#include "platform/os/live_show.h"            // what plays, for the app
#include "platform/os/runs_as.h"              // LeavesNow: a thread that a player's Stop waits for
#include "routes/dshow/src/osd_read.h"        // P814: the on-screen status text and its box layout; OSD-M7b: the Detail view's outside facts
#include "routes/dshow/src/osd_layer.h"       // the status text on the card, shared with osd_picture
#include "routes/dshow/src/PushMpcExtras.h"
#include "routes/dshow/src/PushMpcFastStart.h"
#include "routes/dshow/src/PushMpcPassConvert.h"       // pass-through CPU conversions (YUY2, RGB32) for renderers that refuse NV12 / P010
#include "routes/dshow/src/PushMpcReload.h"            // F-T1: the settings reload on its own thread, bounded, never beside a close
#include "logic/auto/step/admission.h"        // round 6: FG admission and a hold compose (HoldExcuse)
#include "routes/dshow/src/PushMpcSideTraceWire.h"     // the per-sample side data trace (PUSHMPC_SIDE_TRACE) and the Dolby Vision RPU rule
#include "logic/settings/core_fill.h"            // Neural Rendering's Auto presets: the dials to pushcore, SameGraph's NR part
#include "routes/dshow/src/PushMpcPacing.h"            // P71: the Deliver lead from the window's display, the late rule per pair
#include "routes/dshow/src/PushMpcRouteCost.h"         // the hosts' one reader of the route's measured work (with the mpv engine)
#include "routes/dshow/src/PushMpcHdrOut.h"
#include "logic/auto/step/types.h"               // State: the running graph's facts -> Decide's Running
#include "logic/settings/to_core.h"              // the one settings -> pushcore translation (ToCore)
#include "logic/hdr/sdr_curve.h"                 // SDR to HDR: the curve's numbers and its bright-scene limiter
#include "platform/store/settings_watch.h"     // what the user sets while a film plays
#include "platform/display/hdr_host.h"           // the player's screens: the HDR calibration pin and HDR10+ Gaming, one host object for every Windows host
#include "platform/display/dxgi_output.h"        // the display module's DXGI walk: the screen's reported luminance
#include "platform/renderer/mpcvr.h"             // MPC Video Renderer adapter: identity, proven layouts, session-only settings
#include "routes/dshow/src/config.h"
#include "routes/dshow/src/core_library.h"
#include "routes/dshow/src/exit_watch.h"
#include "routes/dshow/src/graph_life.h"         // OpenJob, TakeOpened
#include "routes/dshow/src/input_facts.h"        // the input type's facts and their one rule (connect and in-stream changes)
#include "routes/dshow/src/lav_settings.h"
#include "routes/dshow/src/log.h"
#include "routes/dshow/src/pins.h"
#include "routes/dshow/src/stream_colour.h"

// ------------------------------------------------------------------------------------------------ filter
struct ReadyItem {
    static constexpr int kEos = 3;
    CD3D11Sample* sample = nullptr; // AddRef'd
    REFERENCE_TIME start = 0, stop = 0;
    int kind = 0;                   // 0 real, 1 generated, 2 source (warm-up, reload, pass-through), 3 EOS marker
    uint64_t src = 0;
    uint32_t gen = 0;               // flush generation
    int64_t copiedQpc = 0;
};

// Everything made on the filter's own D3D11 device: it goes with that device, in one step (CPushMpcFilter::DropDevice)
struct OnDevice {
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<ID3D11DeviceContext4> m_ctx4;
    ComPtr<ID3D11DeviceContext> m_defRecv;
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_psRgb, m_psYuv;
    ComPtr<ID3D11ComputeShader> m_csRgb2Y410, m_csP0102Y410, m_csRgb2Y416, m_csP0102Y416;
    unsigned m_fmtOff = 0;   // bit per Fmt our device cannot draw (a refused shader, Y416 without a typed UAV): refused at connection
    ComPtr<ID3D11Buffer> m_cbSize;
    // P010 HDR output: written through plane UAVs into a scratch texture, then copied into the sample's decoder-bound texture
    struct P010Scratch { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11UnorderedAccessView> y, uv; UINT w = 0, h = 0; };
    P010Scratch m_scrCopier, m_scrRecv;   // one per drawing thread (copier, streaming thread)
    ComPtr<ID3D11ComputeShader> m_csRgb2P010Y, m_csRgb2P010UV, m_csP0102P010Y, m_csP0102P010UV;
    pm::OsdLayer m_osd;   // the status text on the card (t2, b5): the copier's thread
    ComPtr<ID3D11Buffer> m_cbVision;   // Colour vision assist (b6)
    ComPtr<ID3D11Buffer> m_cbSrc, m_cbDv, m_cbDvx;   // m_cbDvx: the exact Dolby Vision P5 reshaping (b4)
    ComPtr<ID3D11SamplerState> m_sampler;
    ComPtr<ID3D11Buffer> m_cb;
    ComPtr<ID3D11Texture2D> m_upload;
    ComPtr<ID3D11ShaderResourceView> m_uploadY, m_uploadUV;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11ShaderResourceView>> m_srvs;
    // the Auto limiter (output thread): statistics of each real frame on the GPU, read back a few frames later
    struct ItmLimiter {
        ComPtr<ID3D11Buffer> acc, staging[4]; ComPtr<ID3D11UnorderedAccessView> uav; ComPtr<ID3D11ComputeShader> cs;
        LONGLONG qpc[4] = {}; uint64_t written = 0, read = 0; bool failed = false;
    } m_lim;
    // GPU time of the output conversion (D3D11 timestamps): the HDR10 one (the SDR to HDR curve is fused into it) and, since
    // the cost study, the SDR draw into the renderer's sample too (sdr: what the last timed frames were; its own log wording)
    struct ConvTimer { ComPtr<ID3D11Query> disjoint[4], t0[4], t1[4]; uint64_t issued = 0, done = 0; bool open = false; std::vector<float> ms; LONGLONG lastLog = 0; bool sdr = false; } m_conv;
};

class CPushMpcFilter : public CTransformFilter, public ISpecifyPropertyPages, protected OnDevice
{
public:
    DECLARE_IUNKNOWN
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr);
    CPushMpcFilter(LPUNKNOWN pUnk, HRESULT* phr);
    ~CPushMpcFilter() override;
    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP GetPages(CAUUID* pPages) override;

    CBasePin* GetPin(int n) override;
    CPushOutPin* Out() { return static_cast<CPushOutPin*>(m_pOutput); }
    CPushInPin* In() { return static_cast<CPushInPin*>(m_pInput); }

    // --- media types
    static bool ParseVideo(const AM_MEDIA_TYPE* mt, BITMAPINFOHEADER& bih, REFERENCE_TIME& atpf, DWORD& ctrl, DWORD& interlace, DWORD& arx, DWORD& ary, RECT* src = nullptr);
    HRESULT CheckInputType(const CMediaType* mt) override;
    OutFmt GuessOut(Fmt fmt) const, Shaped(Fmt fmt, UINT w, UINT h) const;
    // the input type's facts (input_facts.h): as they are; what a type makes of them (connect: from the defaults, else from the last); and their one writer
    pm::InputFacts InputIs() const { return { m_atpf, m_inCtrl, m_inArX, m_inArY, m_inStride, m_inW, m_inH, m_visW, m_visH, m_inP010 }; }
    static pm::InputFacts InputOf(const CMediaType& mt, const pm::InputFacts& was);
    void TakeInput(const CMediaType& mt, const pm::InputFacts& n);
    HRESULT CheckInputChange(const CMediaType* mt);
    static long BytesOf(const CMediaType& mt);   // one picture of this type
    void TypeArrived(const CMediaType& mt);      // the film goes on with this type, from the sample on that Receive holds (streaming.cpp)
    void LetOut();                               // what is inside pushcore goes out first, with the size and shape it was made for
    bool InputHdr() const { DXVA2_ExtendedFormat ex; ex.value = m_inCtrl; return (m_inCtrl & AMCONTROL_COLORINFO_PRESENT) && (ex.VideoTransferFunction == kTransPQ || ex.VideoTransferFunction == kTransHLG); }
    // the film's colours as this renderer takes them where the film says nothing: the core's, the warm-up's and the pass-through's
    pm::FilmColour FilmColours() const { return pm::Completed(ColourOfCtrl(m_inCtrl), pm::kMpcTakes, int(m_visW), int(m_visH)); }
    // declared first, so destroyed last: how long releasing the members (D3D11 device, textures, shaders) took
    struct TeardownTail {
        int64_t q = 0; HANDLE watch = nullptr;
        ~TeardownTail()
        {
            if (q) {
                Log(std::format("filter members released in {:.1f} ms", QpcMs(Qpc() - q)));
                // RC2 F2: re-armed here, so that every DLL loaded since the last open (an Auto rebuild, a method switch, the
                // property page) is initialised before the helper and its detach runs after the helper's at process exit
                if (ExitHelperArmed()) ArmExitHelper("re-armed at the end of the teardown");
                ExitMark("filter members released");
            }
            if (watch) { SetEvent(watch); CloseHandle(watch); }
        }
    } m_teardownTail;
    // --- Dolby Vision profile 5 (pushcore converts it; see DvP5)
    std::atomic<bool> m_dvP5 = false;          // the stream is a profile 5 base layer, converted per frame
    std::atomic<int> m_dvProfile{ 0 };   // OSD-M7b: the stream's Dolby Vision profile (read once at the connection; 0 = none / unknown)
    DvP5 m_dvCur;                 // the conversion of the latest source frame (the warm-up shaders use it)
    DvP5 m_dvLastGood;            // the last usable conversion (held for a frame whose RPU cannot be converted)
    uint32_t m_dvUnusable = 0;    // consecutive source frames whose RPU could not be converted
    bool CoreSupportsDvP5();
    // the signal pushcore converts a profile 5 base layer into, as PushFPS pins it (MediaFileSource: PQ, BT.2020 NCL,
    // BT.2020); IPT-PQ-C2 is full range by definition. UseDvP5: profile 5 on (m_dvP5's one writer) + that colour
    void UseDvP5();
    static DvP5 DvOf(IUnknown* sample);
    // Side data for frames converted from profile 5: the RPU is removed (they are HDR10 now; MPC-VR with "prefer
    // Dolby Vision" would otherwise reshape them a second time) and HDR10 static metadata from the RPU's level 6 is
    // added where the stream has none (mastering primaries: P3 D65, as level 6 has none)
    void ToP5Output(SideData& s) const;
    // Builds the media type for an output format. Pass-through formats copy the input type (with its colour info).
    void BuildMediaType(const OutFmt& f, CMediaType* pmt) const;
    // The colour description of the stream LAV decodes, from the type on LAV's own input (the splitter's VIDEOINFOHEADER2
    // or MPEG2VIDEOINFO): LAV's output type at connect time often has none (it attaches it to the first sample), but
    // the output format (SDR BGRA or HDR10 Y410/P010) must be chosen at connect time.
    DWORD UpstreamCtrl() const;
    // The colour description in the stream itself (HEVC SPS VUI in the splitter's type), or from a Dolby Vision
    // configuration record whose base layer signals HDR10 (compatibility id 1 or 6) or HLG (4); 0 = not found.
    DWORD UpstreamBitstreamCtrl() const;
    // A file measured interlaced (CheckInterlace) is reopened; when the decoder is LAV Video, its own double-rate
    // deinterlacer (one frame per field, forced: the picture said combed, whatever the flags say) gives this filter
    // 50/60p progressive frames, and frame generation runs on them instead of stepping aside. LAV's settings are taken
    // back to what they were when the input disconnects (a standalone LAV saves every change it is given). The mode:
    // YADIF, the best on average of the deinterlacers scored against 60p masters (deint-probe, run 46133199291:
    // 38.2 dB; bwdif 38.0, w3fdif 37.9). Returns true when LAV now deinterlaces.
    bool LavDeinterlace();
    void LavRestore();
    void UpstreamGone();   // the input was disconnected: the bitrate is probed again, LAV's deinterlacer back to the user's settings
    // OSD-M7c: the status line's facts from this source sample (streaming thread): HDR side data forwarded at all, HDR10+ (kept
    // once seen), the static values as m_hdrSide holds them (the source's latest, Dolby Vision level 6 merged in); OSD-M7d: LAV's
    // active decoder until it has one (ILAVVideoStatus)
    void NoteOsdSide(IMediaSample* pIn);
#if PM_HAVE_LAV
    // %LOCALAPPDATA%\PushMPC\lav-restore.txt: LAV's deinterlacing settings as they were before this filter changed them
    static std::wstring LavJournal();
    ComPtr<ILAVVideoSettings> UpstreamLav() const;
    // a journal left by a session that ended before LavRestore (a killed player): those values back into LAV (a
    // standalone LAV saves them), then the journal goes. Called whenever the input connects behind LAV
    void LavRecover(ILAVVideoSettings* lav);
#endif
    // Dolby Vision profile from the stream's configuration record (dvcC/dvvC/dvwC: version major, minor, then
    // profile(7) level(6) rpu(1) el(1) bl(1)) if the splitter's type carries it; -1 = not found.
    int UpstreamDvProfile() const;
    // The processed formats offered at connect time, in order, or the reason why the stream passes through.
    // HDR10 stream (PQ/HLG): Y410 (4:4:4), then P010 (4:2:0), then BGRA (PushFPS tone-maps to SDR). SDR: BGRA.
    // The format is fixed for the session: a later colour change on the first sample does not switch it (a runtime
    // type change into the stock renderer crashed it once); the content is converted into the connected signal.
    std::wstring Eligibility(std::vector<OutFmt>& fmts);
    HRESULT GetMediaType(int pos, CMediaType* pmt) override;
    // the processed P010 output is told from the pass-through type (both P010) by being the exact type offered
    bool IsOfferedP010H(const AM_MEDIA_TYPE* out) const;
    static pm::pass::Conv ConvOf(const AM_MEDIA_TYPE* out) { return out->subtype == MEDIASUBTYPE_YUY2 ? pm::pass::Conv::Yuy2 : out->subtype == MEDIASUBTYPE_RGB32 ? pm::pass::Conv::Rgb32 : pm::pass::Conv::None; }
    // the source picture in system memory: the decoder's own type, or one of the CPU conversions of it
    bool IsPassType(const AM_MEDIA_TYPE* out) const { return (out->subtype == m_inMt.subtype && !IsOfferedP010H(out)) || ConvOf(out) != pm::pass::Conv::None; }
    // the decoder's type turned into YUY2 or RGB32 (same size, frame rate, aspect ratio and interlace flags)
    void BuildConvType(pm::pass::Conv c, CMediaType* pmt) const;
    HRESULT CheckTransform(const CMediaType* in, const CMediaType* out) override;
    HRESULT SetMediaType(PIN_DIRECTION dir, const CMediaType* mt) override;

    // --- connection: the D3D11 handshake with MPC-VR (processed types), or pass-through
    HRESULT CompleteConnect(PIN_DIRECTION dir, IPin* pReceivePin) override;
    static std::wstring DownstreamName(IPin* p);
    HRESULT BreakConnect(PIN_DIRECTION dir) override;
    HRESULT GraphOnConnection(IPin* renderer, bool rendererNew);   // both pins hold a type: the running mode, the device and the open begin here, whichever pin was connected
    HRESULT DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* req) override;

    // --- quality messages from MPC-VR (every sample it schedules): kept as a lateness signal; in processed modes the
    //     filter handles quality itself (it drops late generated frames), so MPC-VR is told not to drop frames itself
    HRESULT AlterQuality(Quality q) override;

    // --- streaming state
    HRESULT StartStreaming() override;
    HRESULT StopStreaming() override;
    STDMETHODIMP Stop() override;
    STDMETHODIMP Pause() override;
    // the playback graph once per connection (filters, their CLSIDs and pin connections): what really sits upstream
    bool m_graphLogged = false;
    int64_t m_segQpc = 0; std::atomic<int> m_segSamples = 0; std::atomic<REFERENCE_TIME> m_segStart = 0;   // where the segment begins in the film
    // the filters upstream of our input, nearest first (LAV Video, then the splitter, ...)
    std::wstring UpstreamChain();
    void LogGraph();
    STDMETHODIMP Run(REFERENCE_TIME t) override;
    HRESULT NewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate) override;
    // A seek is Pause (from running) -> flush -> NewSegment -> Run within a few ms; a frame step has no flush. Step mode
    // from that Pause is dropped at the flush, so generated frames flow again right after the seek (RC1 F2: ~330 ms of
    // real frames only after every seek). A pause by the user that is followed by a seek much later keeps step mode,
    // so frame steps after it still show real frames.
    void ClearSeekStep(const char* why);
    HRESULT BeginFlush() override;
    HRESULT EndFlush() override;
    HRESULT EndOfStream() override;

    HRESULT Receive(IMediaSample* pIn) override;

private:
    static constexpr int kRing = 8;
    static constexpr double kLongAgoMs = -1e18;
    static constexpr REFERENCE_TIME kFrame24p = pm::kFrame24p;
    enum class Mode { None, PassSys, Warmup, Active, PassD3D };

    // --- device and helpers
    // any hardware adapter (PushMPC 0.6: NVIDIA, AMD and Intel; what each can run comes from pushcore_capabilities)
    static bool HasHardwareAdapter();
    // the GPU's capabilities (once per adapter): luid 0 = before our device exists (the first hardware adapter)
    void EnsureGpu(uint64_t luid);
    void StrikeGpuLocked(uint32_t caps, const std::wstring& why);   // drawing.cpp: m_gpu's other write (a method that did not start, an upscaler that stopped)
    // The display's own reported peak, full-frame and minimum luminance of the output showing MPC-HC's window (the display
    // reader's latest answer; before its first one, which only the connection can be, read here; 0 = not reported);
    // false = no peak. OSD-M7e: the values used (the user's Display peak replaces the reported one) go to the stats overlay
    bool ItmDisplay(float& peak, float& fullFrame);
    float dxgiPeak_ = 0.0f, dxgiFull_ = 0.0f; std::atomic<std::shared_ptr<pm::hdr::ScreenHost>> m_screens;   // m_screens: null while it has nothing to do
    void OpenScreens(); void CloseScreens();   // at every start of the stream; at the filter's end
    void TellTitle(); void LetTitleGo();       // with every sample PushMPC works on; when the stream stops
    std::shared_ptr<pm::hdr::Title> m_title;   // under the receive lock
    pm::DisplayReader m_displays{ [](std::function<void()> f) { fs::Detach(std::move(f)); } };   // runs from the input connection to its end
    // MPC Video Renderer's HDR settings for an HDR display (user-approved, ManageMpcVr = 1, the default): its local tone
    // mapping on, type Spline (7), HdrDisplayNits = the display peak (the user's Display peak, else DXGI); one tone mapping,
    // only above the display's peak. What the user had set, also since, is kept in HKCU\Software\PushMPC\MpcVrBackup (uninstall puts
    // back the tone mapping on/off and type, never HdrDisplayNits). MPC-VR reads them at start: next playback.
    void ConfigureMpcVr();
    // PushMPC's SDR to HDR curve for this choice: the peak from the display (clamped to
    // 300-1500; not reported: 600), paper white min(203, 0.45 x peak), M = High min(5, peak / paper white), Medium 3.2,
    // Low 2.0 (never above peak / paper white), Off 1; the limiter's frame-average target 0.6 x the full-frame luminance
    // (not reported: 0.5 x peak). Logged when it changes; the HDR10 static metadata of the output follows it.
    // on: SDR shown as HDR10 (PushMPC's curve, or RTX Video HDR in pushcore: then only the limiter is ours)
    void SetItm(const pm::Choice& c, bool active);
    bool HdrLightFor(const pm::Choice& c, bool displayHdr);   // SetItm + the per-scene MaxCLL flag; true = an HDR connection
    HRESULT CreateDevice(UINT preferredIndex);
    HRESULT EnsureUpload();
    HRESULT Upload(IMediaSample* pIn);
    CD3D11Sample* GetFree(const OutFmt& f, bool streaming);
    void Draw(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11PixelShader* ps, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b);
    void DrawSource(CD3D11Sample* s);
    void SetYuvConstants(ID3D11DeviceContext* def, bool hdrToSdr);
    void SetComputeConstants(ID3D11DeviceContext* def, CD3D11Sample* s, bool sdrIn, bool srcSdr, bool made);   // made: a picture of the core's, the status text goes on it
    // --- pushcore
    void StartOpen(IMediaSample* first);
    bool ShouldDeferOpen(const pm::Settings& u);   // S37: the open's one snapshot
    bool m_openDeferred = false;    // F8 (round 2): the open waits for the measured frame rate
    int64_t m_deferQpc = 0;
    void DrainCore(bool flush);
    void CloseCore(bool openAgain = false);   // openAgain: the next StartOpen opens again
    void CloseBeside(const char* what);
    bool TryActivate(REFERENCE_TIME pts);
    uint32_t Fallback(const std::wstring& why);   // returns the adoption veto's generation it set (always bumps it)
    uint32_t Fault(const std::wstring& why);      // the running graph failed: m_faulted, then the fallback
    void GraphBegins() { m_faulted = false; m_deviceLostSeen = false; }   // an open starts, or a late reload's graph takes over: the fault was the graph's before
    bool SyncRunningInfo();                       // under m_coreLock, m_core runs: m_oi follows a new generation of it; false = no read
    uint32_t GiveUpGraph(const std::wstring& why);   // the running graph gives nothing any more: the source pictures from here on, its close on a thread of its own
    bool LeaveStanding();                         // no lock held
    std::mutex m_leaveLock;                       // who decides what becomes of the running graph: one that stands, another picture, a rebuild's end. Before the open job's lock and m_coreLock; Stop never takes it
    void AwaitCore(uint32_t veto);                // the film goes on with its own pictures since that veto, and takes the engine again as soon as it can be had
    void TakeAgain();
    pm::step::FailedEngines<int> m_stood;         // by the film's number (m_osdFileSerial)
    std::atomic<uint32_t> m_leftGen = 0;          // the adoption veto's generation since which the film waits for a call to come back, to take the engine then; 0 = it does not
    bool WaitsOn(double ms) const;                // for a WhileWaiting (base/bounded_calls.h) on each thread that calls the core
    std::atomic<int64_t> m_stopQpc = 0;           // since when a Stop or a close waits for this filter's threads; 0 = none does
    void PlayerWaits(bool yes) { m_stopQpc = !yes ? 0 : m_stopQpc ? m_stopQpc.load() : Qpc(); }
    void SwapOff(const char* why);                // under m_coreLock: no swap and no quick phase any more
    PushCore* TakeRetired(bool& swapOld);         // under m_coreLock: the idle graph is the caller's to close (swapOld: a swap's old graph)
    void RequestOutSize(UINT w, UINT h, const char* why);   // the size, and the film's shape: the format stays the connected one
    void SetOutFmt(const OutFmt& f);   // the one writer of m_outFmt, under m_fmtLock (graph_life.cpp)
    OutFmt OutFmtNow() { std::lock_guard<std::mutex> lk(m_fmtLock); return m_outFmt; }
    bool DeviceGone();
    void DropDevice() { static_cast<OnDevice&>(*this) = OnDevice{}; }
    void GraphEnds();   // the threads that use the graph stop, the graph closes, the next connection opens one
    void DeviceLost(int where, const std::string& what);
    bool RequestReopen(bool user = false);   // user: for a setting he changed, not for a fault: not counted
    bool LogInto(FILE*& f, const wchar_t* name, const char* head);
    // --- threads
    void StartThreads();
    void StopThreads();
    void WakeAll() { if (m_hWake) SetEvent(m_hWake); if (m_hLease) SetEvent(m_hLease); if (m_hSubmit) SetEvent(m_hSubmit); m_readyCv.notify_all(); }
    void PushReady(const ReadyItem& it) { std::lock_guard<std::mutex> lk(m_readyLock); m_ready.push_back(it); m_readyCv.notify_all(); }
    void EndsHere() { if (m_eos.exchange(false)) PushReady(ReadyItem{ nullptr, 0, 0, ReadyItem::kEos, 0, m_flushGen.load(), Qpc() }); }   // the film's last picture is handed on or lost: the end goes behind it, once
    void ClearReady();
    void AckFlush(uint32_t gen);   // the copier saw the flush of this generation (EndFlush waits for it)
    size_t ReadySize() { std::lock_guard<std::mutex> lk(m_readyLock); return m_ready.size(); }
    ID3D11ShaderResourceView* SrvFor(ID3D11Texture2D* t);
    void SrvsClear();   // a graph went: its textures' views go
    void CopierLoop();
    pm::reload::HealthStep Verdict(pm::reload::CopierHealth& of, REFERENCE_TIME lastSubmit);
    void DelivererLoop();
    bool WaitUntil(REFERENCE_TIME due, uint32_t gen);
    bool StreamNow(REFERENCE_TIME& t, REFERENCE_TIME* clock = nullptr);   // the film's time: the graph's (clock), less what the film plays behind it
    std::mutex m_catchLock; pm::measure::CatchUp m_catchUp;   // a start and a seek begin on the clock again
    bool m_behind = false;                        // Receive's: the log has said that it is behind the clock
    std::atomic<int64_t> m_gaveQpc = 0;           // when Receive was done with the last picture: from here on the source is waited for
    bool SkipsLate(REFERENCE_TIME pts, int64_t cameQpc);
    void OnClock() { std::lock_guard<std::mutex> lk(m_catchLock); m_catchUp = {}; m_gaveQpc = 0; m_behind = false; }
    void AdmissionTick();
    void DoReload();
    bool TryApplyLive(int64_t t0);
    // the drain before a rebuild (copier thread; DrainBeforeReload, pm::reload::DrainVerdict)
    bool DrainBeforeReload(bool& live);   // live: the live path took the change: no reload follows
    std::atomic<int64_t> m_drainQpc = 0;          // when this reload's drain started (0 = none); the copier writes it, Stop after the join; the trace reads it (R49)
    REFERENCE_TIME m_drainLastPts = INT64_MIN;    // the last source frame given to pushcore when it started
    uint64_t m_drainFrom = 0;                     // pushcore's pending frames then
    // F-T1 follow-up: a reload abandoned after 20 s that later succeeds is adopted (AdoptLate, on the copier) while this
    // file still plays on the source frames; given up at Stop, close and a lost device
    // m_late and m_lateGen belong to the copier (and to whoever runs after the copier was joined)
    std::shared_ptr<pm::reload::Late> m_late;
    uint32_t m_lateGen = 0;                       // the adoption veto's generation the late slot was kept with
    pm::reload::Veto m_veto;                      // bumped by every fallback, a lost device, an interlaced verdict
    std::atomic<int64_t> m_lateAdoptQpc = 0;      // when a late reload was taken over (Auto re-arms its upgrade check)
    pm::reload::Hooks ReloadHooks();
    void AdoptLate();
    void ReleaseLate() { if (m_late) { pm::reload::ReleaseLate(m_late, m_api, ReloadHooks()); m_late.reset(); } }
    // --- Auto (PushMpcAuto.h): decided at connect/open, re-evaluated once a second on its own thread
    bool LegacyMode() const { return !m_rt.dataDir.empty(); }
    pm::Source SourceInfo();
    void ProbeBitrate();
    pm::Choice DecideNow(const pm::Settings& s, const pm::Display& d);
    // what runs now, for every plan (the Auto loop's tick passes its own read of the word); m_autoLock held
    using PlanSettings = pm::PlanSettings;
    // What a decision reads of the graph and of what was learned, one read under m_autoLock for the Auto tick's plan and for DecideNow
    struct PlanRead { pm::Costs costs; pm::Gpu g; PlanSettings applied; bool active = false, rung2Avail = false; uint32_t fgRun = 0; };
    PlanRead PlanReadLocked() const { return { m_film.costs, m_gpu, m_applied, m_facts->mode == Mode::Active, m_rung2Avail.load(), m_fgRun }; }
    pm::step::GraphFacts GraphNow() const { return { m_facts->mode == Mode::Active, m_facts->reloading, m_settingsPending, m_faulted }; }   // a09 1171: the route read and the apply guard
    PlanSettings ToCore(const pm::Settings& s, const pm::Choice& c, const pm::Display& d); void AskCore(const PlanSettings& ps) { if (m_core) m_api->setSettings(m_core, &ps); m_asked = ps; }   // CAD-3b9: the ONE ask (m_coreLock), m_asked = the ask the core got (CAD-3b10: Receive's per-pair k sets a copy and puts m_asked back)
    void PublishNotes(const pm::Settings& s, const pm::Choice& c);
    void LogChoice(const char* why, const pm::Choice& c);
    void StartAuto();
    void StopAuto();
    void ShowChoiceOnce();
    void AutoLoop();
    void LearnCosts(const std::string& preset);
    void UseGpu(const pm::Gpu& g);
    pm::Costs PlannedCosts();
    void LoadLearned();
    void SaveLearned();
    void StartWatcher();
    void StopWatcher();
    void WatcherLoop();
    int LeadUs();
    REFERENCE_TIME PairStep(REFERENCE_TIME pts, int kind, uint32_t& k);   // P71: the pair's own span (VFR), else the median step; CAD-4b: k = the pair's k (0 = none)
    HRESULT PassSysmem(IMediaSample* pIn, bool timed, REFERENCE_TIME t0, REFERENCE_TIME t1);

    Config m_cfg;
    Runtime m_rt; void ResolveRt();   // e04b: m_rt's one writer (connection.cpp); each caller keeps its own guard
    // R9: the facts the admission tick reads have one owner (pm::step::Facts); read as m_facts->x, a writer runs its row (m_facts.Run)
    using TickFacts = pm::step::Facts<Mode, PushCore*>; using FactsChange = TickFacts::Change; using FactsBy = pm::step::Writer;   // R14: a site runs its row of pm::step::kWriters
    TickFacts m_facts; uint32_t m_factsSeen = 0, m_factsLogged = 0;   // the tick's view of the gate; the writer rows logged as run (delivery thread only)
    std::wstring m_passWhy, m_lastRefusal;
    std::vector<OutFmt> m_offered;   // processed formats offered at connect time, in order
    ComPtr<IBaseFilter> m_down;      // the renderer (processed mode): its state is checked before each Deliver
    CMediaType m_offeredP010H;       // the exact P010 HDR10 type offered (told from the P010 pass-through type)
    bool m_loggedNoColour = false;
    // device
    void Dispatch(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11ComputeShader* cs, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr);
    double m_osdTargetMs = 0.0; OsdGraphResetKeys m_osdGraphKeys;   // deliverer only: the graphs' last non-zero target, reset keys (file, seek, resume)
    std::atomic<uint32_t> m_osdRunSerial = 0;   // P903: bumped by Run(): pause -> resume restarts the graphs
    std::atomic<int64_t> m_osdResumeQpc = 0;    // P903: Run()'s QPC, stored before the bump (frames handed over before it are not fed)
    // the change line (Auto loop only): the shown state before the switch, its reason, until when it shows
    pm::OsdWhy m_osdWhy = pm::OsdWhy::None; std::wstring m_osdWhyNote;   // the next change's reason, until ComposeOsd hands it on
    void OsdWhyIs(pm::OsdWhy w, std::wstring note = {}) { m_osdWhy = w; m_osdWhyNote = std::move(note); }
    pm::OsdVersions m_osdVer; bool m_osdVerRead = false;
    std::wstring m_osdFgVer, m_osdSrVer; int m_osdVerFor = -1;   // the loaded DLL's version for the running method (read on a method change)
    // line 2, once per session: PushMPC, the engine (manifest / EngineName), the core's version string, the adapter's driver
    void ReadOsdVersions();
    // the running method's own DLL version: the module this process loaded (never a guess from a folder); read again only when the
    // method changes, and while not yet loaded (a module lookup, no file read until it is there)
    static std::wstring LoadedDllVersion(const wchar_t* name);
    void ReadOsdMethodVersions(const pm::OsdState& st);
    // the OSD's lines for this Auto tick (osd.cpp): the facts the Auto loop measured in
    void ComposeOsd(const pm::Settings& s, const pm::Choice& c, const pm::Display& d, const pm::Source& src, const PushCoreSettings& applied,
                    const pm::Gpu& labelGpu, int64_t q, double fps, const pm::OsdNowItem& osdPicture);
    pm::live::Showing m_live;   // what plays: the box's rows, and the app's record
    void LayOsd(ID3D11DeviceContext* def, const OutFmt& f, bool compute);
    pm::vision::Wish VisionNow() const; void SetVision(ID3D11DeviceContext* def, const OutFmt& f);   // Colour vision assist, by the settings in play
    void SayOff(const std::wstring& why);   // any thread
    void ApplyMpcVrLive(DWORD nits);
    pm::mpcvr::VpSession<Settings_t, ComPtr<IVideoRenderer>> m_rendererVp;   // its video processor off for our format, this session
    void SetDvConstants(ID3D11DeviceContext* def);
    HRESULT EnsureScratch(P010Scratch& s, UINT w, UINT h);
    void DispatchP010(ID3D11DeviceContext* def, CD3D11Sample* s, P010Scratch& scr, bool fromRgb, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr);
    std::mutex m_srvLock;
    // formats
    CMediaType m_inMt;
    std::atomic<bool> m_inP010 = false; bool m_inInterlaced = false;   // like m_visW, m_visH: the streaming thread changes it while the film plays, Auto and the status text read it
    bool m_coreToneMap = false;   // HDR source on an SDR display: PushMPC tone-maps (BGRA connection), decided at connect time
    UINT m_inW = 0, m_inH = 0, m_inStride = 0, m_outStride = 0; std::atomic<UINT> m_visW = 0, m_visH = 0;
    DWORD m_inCtrl = 0, m_inArX = 0, m_inArY = 0;
    REFERENCE_TIME m_atpf = kFrame24p;
    std::mutex m_fmtLock;
    OutFmt m_outFmt;          // what new output samples are drawn as (the type MPC-VR is switched to on the next one)
    OutFmt m_deliveredFmt;    // the type of the last delivered sample (the connection's type before the first)
    std::atomic<double> m_rate = 1.0;
    // the source frame interval (F8/F9): measured from the timestamps (median of the first steps, at 1.0x), divided
    // by the playback rate; m_ptsStepMs = m_baseStepMs / m_rate (cur) is what delivery uses; m_planStepMs = the tracker's Plan (the
    // shortest sustained interval, CAD-1 part A) is what the source rate and FG admission use
    std::atomic<double> m_baseStepMs = 0;
    std::atomic<bool> m_trackReset = false;
    std::atomic<uint32_t> m_rateSerial = 0;
    std::atomic<int64_t> m_rateQpc = 0;   // when the playback rate last changed
    // R-RATE1: the graph each playback rate ran last (Auto's own choice, held), with what it was decided for: a rate change
    // back to a rate seen before takes that graph again instead of a decision on costs learned at the other rate
    struct RateGraph { PushCoreSettings graph; pm::Choice choice; pm::Settings settings; pm::Display display; };
    std::map<int, RateGraph> m_rateGraphs;   // key: the rate in hundredths; Auto thread only
    pm::step::LostUpscalers m_lostSr;        // Auto thread only
    pm::step::GrainKept m_grainKept;   // Auto thread only
    pm::StepTracker m_tracker;        // streaming thread only
    std::atomic<double> m_cadMs[4] = {}; std::atomic<size_t> m_nCad = 0; std::atomic<double> m_pairCad = 0;   // CAD-3b5: the tracker's seen intervals at 1.0x (one writer: TrackPts; reader pm::SeenFps, SourceInfo from B2); m_pairCad: the cadence the last matched pair played at (pm::PairOf; 0 on a new stream)
    REFERENCE_TIME TrackPts(REFERENCE_TIME pts, bool timed, bool disc);
    void OnSourceRateMeasured();
    void RestartNrHold();             // a new file: the NR cut hold starts again (facts_builder.cpp, the Auto tick's file)
    void ResetSourceMeasures();       // SetMediaType: every source measurement starts again (source_measure.cpp)
    void NewPicture();                // the film goes on in another size: what was measured in the old pictures is not held against the new ones
    void RestartTracking(); void RescaleSteps(double base, double was, double r);   // the tracker's writes (source_measure.cpp)
    // interlacing (F6): the type's flag only says the stream MAY be interlaced; the samples' flags decide
    bool m_typeInterlaced = false, m_ilDecided = false;
    DWORD m_typeIlFlags = 0;
    uint32_t m_ilSeen = 0, m_ilCount = 0;
    void CheckInterlace(IMediaSample* pIn);
    std::wstring FilmFile(), SourceFile();
    // the film read ahead of the player (ahead.cpp)
    void AheadTick(const PushCoreStats& st, bool saving);
    void AheadAsk(REFERENCE_TIME t, bool follows, PushCoreSubmitTiming& timing);
    void AheadSaw();
    pm::ahead::Seat m_ahead; std::wstring m_filmFile; std::string m_aheadSaid; uint32_t m_aheadLook = 0;   // m_filmFile: of this connection
    int64_t m_pauseFromRunQpc = 0;
    SideData m_hdrSide;       // HDR10 static metadata of the source (the default for processed samples)
    pm::OsdSeen m_osdSide;    // OSD-M7c/d: the outside facts the status line shows (NoteOsdSide per source sample; the renderer poll)
    std::mutex m_sideLock;
    std::map<REFERENCE_TIME, SideData> m_sideByPts; // per submitted source frame: all its side data (see CopierLoop)
    bool m_sideChecked = false;
    // pushcore
    std::mutex m_coreLock;
    const PushCoreApi* m_api = nullptr;
    PushCore* m_core = nullptr;
    // what the running graph said of itself last, asked at most every kToldMs by the threads that call it anyway: the delivery thread reads the copy and never waits for a call. m_toldLock is
    // held for the copying alone
    static constexpr double kToldMs = 40, kRestMs = 100;
    struct Copy { PushCore* of = nullptr; bool ok = false; int64_t at = 0; PushCoreStats st = { sizeof(PushCoreStats) }; };
    std::mutex m_toldLock; Copy m_told;
    int64_t PicturesInside(double olderMs = kToldMs);   // under m_coreLock: asks again when the copy is older; -1 = it does not say
    void Tell(const Copy& c) { std::lock_guard<std::mutex> lk(m_toldLock); m_told = c; }
    Copy Told() { std::lock_guard<std::mutex> lk(m_toldLock); return m_told; }
    std::atomic<bool> m_rests = false;            // nothing is inside the running graph: the copier sleeps until a picture goes in, and asks every kRestMs all the same
    void Rests(bool yes) { m_rests = yes; }
    PushCoreOutputInfo m_oi = pmSized<PushCoreOutputInfo>();
    std::shared_ptr<OpenJob> m_job;
    // a graph beside the running one (the fast start's full graph, a settings swap's new one) and its take-over at a source frame; under
    // m_coreLock but Busy(): Auto and reloads wait until the graph that is expected took over and the old one retired
    pm::ChangeOver m_over;
    int64_t m_quickQpc = 0;
    bool m_sizeAfterHandover = false;          // the full graph's output size differs (Receive asks downstream for it)
    // output health (pm::reload::Health, the copier's one verdict): Receive writes m_firstInQpc / m_held, the copier m_health;
    // m_shownUpTo (Receive raises it, lock-free): the last source frame shown instead of the graph's output (a later copy drops)
    std::atomic<int64_t> m_firstInQpc = 0; std::atomic<bool> m_held = false; std::atomic<uint8_t> m_health = 0;
    std::atomic<REFERENCE_TIME> m_shownUpTo = INT64_MIN;
    PushCore* m_retired = nullptr;   // the quick graph (or a swap's old graph) after the handover, idle until CloseRetired (under m_coreLock)
    // P291: the idle quick graph parked through a seamless swap (pm::ParkedGraph, PushMpcAdmission.h; under m_coreLock):
    // released after the swap's retire (RetireOld), or here with the retired slot
    pm::ParkedGraph<PushCore> m_parkedQuick;
    // P302 (P299 review 6b): after a swap the retired slot holds the swap's old graph, not a quick graph: the lines name it
    bool m_retiredSwapOld = false, m_parkedSwapOld = false;
    static const char* IdleGraphName(bool swapOld) { return swapOld ? "the previous swap's old graph" : "the quick graph"; }
    void CloseRetired(const char* why);
    bool VideoMemoryShort();
    bool QuickStartWanted(const PushCoreSettings& ps, std::string& why);
    void TryHandover(REFERENCE_TIME pts, const PushCoreSubmitTiming& t);   // under m_coreLock
    int64_t NoteGraphChanged();                                            // a new graph runs: Auto's timings start again; returns its start time (graph_life.cpp)
    void SubmitRestartLocked(); void SidePtsClear();                       // the submit side starts over (under m_coreLock) / the side map clears (streaming.cpp)
    void ReloadTakesOver(const PushCoreOutputInfo& oi, const char* why);   // a reload's graph takes over: its output info, views, output size, count, legacy signature
    void ReloadDone(const wchar_t* how, const wchar_t* late = L"");        // a settings change runs (rebuilt, swapped or live): counted, the status says it
    void NoteSettingsSig();                                                // the legacy session as the running graph has it: what WatcherLoop compares with
    void ClearHeldBack();                                                  // nothing held back any more (under m_coreLock, graph_life.cpp)
    void RetireOld(const char* why);                                       // under m_coreLock
    // P259, seamless settings reload (pm::reload::SwapVerdict): the new graph opens on its own thread while the running one keeps playing
    int64_t m_swapQpc = 0;
    uint32_t m_swapMult = 0;                   // the new graph's multiplier: m_facts->mult changes once the old graph sent its last frame
    PlanSettings m_swapPs = {};            // the settings the new graph opens with
    std::atomic<bool> m_noSwapOnce = false;    // the next settings rebuild tears down (display change, step back with no generated frames)
    PlanSettings m_runSettings = {}, m_asked = {};   // what the running graph was built with (put back on it while a swap builds); m_asked: what the core was last given (AskCore, seeded at start / handover)
    bool m_haveRunSettings = false;
    PlanSettings RunsAsAsked();                // takes m_coreLock: the running graph was built with, or took live, what the core was last asked (a later swap puts it back)
    PushCoreStreamInfo m_si = {};              // the stream as opened (a swap opens with the same)
    bool TryStartSwap(bool noSwap);                                        // copier, after the live path said rebuild
    void DropPlan(bool swapFailed);                                        // m_coreLock held: the plan goes, the running graph plays on (P765, CAD-11)
    void AdoptOpenPlanLocked(const pm::Settings& u, const pm::Choice& c, const PlanSettings& ps); void DropPlanLocked(bool swapFailed);   // e04b: the Auto plan state's owner (facts_builder.cpp), m_autoLock held
    void UpdateDisplay(const pm::Display& d);   // e04b: m_display + m_leadHz together, takes m_autoLock (facts_builder.cpp)
    void KeepOpenPlanLocked(double fps, const pm::Choice& c); PlanSettings HoldsKeptLocked(decltype(PushCoreSettings::holdFlags) running);   // e04b: the same owner, m_autoLock held
    std::atomic<double> m_retryWaitEndMs = 0.0;   // S6b: m_swapRetry.WaitEndMs(), stored under m_autoLock at every write of m_swapRetry; the delivery thread's lock-free copy
    pm::step::SwapRetry m_swapRetry; uint64_t m_swapHeldLogged = 0; std::atomic<bool> m_planUser = false;   // CAD-12: m_planUser = the pending plan carries the user's own setting change (pm::reload::SwapKeepsRunning)       // CAD-11 (under m_autoLock): the refused / failed swap's plan, its tries and back-off
    bool m_swapDrainErrLogged = false;         // P260: a failed pushcore_drain on the swap's old graph was logged (under m_coreLock)
    std::atomic<bool> m_holdsOnlyPending = false;   // P260: the pending change is Auto's hold flags alone (a refused swap keeps them as they run)
    std::atomic<bool> m_holdsSwapRefused = false;   // P260: a holds-only swap was refused since the last input change: holds wait for the next rebuild
    bool HoldsSwapRefused();                   // copier, no lock held: a refused holds-only swap; true = the rest went live
    // P260 (under m_coreLock): the swap's old graph after the handover: its queued source frames go to its graph (never the
    // running graph: the drain gate would stop its source frames); an error is logged once per swap, nothing faults
    void SwapDrainOld();
    void AbandonSwap(const char* why, bool retryAsRebuild);                // under m_coreLock: the graph that opens is given up, then:
    void SwapAbandoned(const char* why, bool retryAsRebuild);              // the swap ended without a take-over
    static pm::SpawnFn DetachSpawn() { return [](std::function<void()> f) { fs::Detach(std::move(f)); }; }
    static void CloseAsync(const PushCoreApi* api, PushCore* core, const char* what, DWORD delayMs = 0);
    bool m_openStarted = false;
    // fast start (PushMpcFastStart.h): work that every connection needs, started at the input connection on other threads
    bool m_prewarmed = false;
    // our D3D11 device, created at the input connection on the first hardware adapter; CreateDevice takes it when MPC-VR
    // asks for that same adapter (~70 ms less at the output connection)
    struct SpecDevice { std::mutex lock; std::condition_variable cv; bool done = false; ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; LUID luid = {}; double ms = 0; };
    std::shared_ptr<SpecDevice> m_spec;
    void FastStartKick();
    // the open's display: an answer for where the window is now, so the first plan is right (it waits only while there is none; DisplayReader::Now)
    pm::Display DisplayForPlan();
    void Prewarm();
    std::atomic<bool> m_faulted = false, m_deviceLostSeen = false;
    std::string m_openError;
    Opened OpenFinished(); // the file's graph, once its open ended (graph_life.h TakeOpened)
    bool m_firstAfterFlush = false;   // Receive and EndFlush only (both under m_csReceive)
    static uint32_t PlanMult(const PushCoreOutputInfo& oi, const PlanSettings& run) { return pm::PlanMult(oi.multiplier, run.plan); }   // run = the settings that graph was asked for
    int64_t m_openQpc = 0;
    std::atomic<int64_t> m_lastCoreOutQpc = 0, m_activeQpc = 0, m_flushStartQpc = 0;   // lastCoreOut: the last pushcore frame copied for delivery (output health: lastOut); active / flushStart: written and read on several threads
    int m_capKeepFor = 0; bool m_capKeepLogged = false;   // P461: the cap whose step kept the quality / VSR level (Auto loop)
    std::atomic<uint64_t> m_breaks = 0;      // the film's breaks (given.h): posted by the streaming calls and StartOver, never cleared; each reader keeps what it has acted on
    REFERENCE_TIME m_lastSubmitPts = INT64_MIN;
    std::atomic<double> m_ptsStepMs = 0, m_planStepMs = 0, m_uploadMs = 0, m_submitMs = 0;   // upload / submit: Receive adds, the stats log reads
    uint64_t m_inFrames = 0;
    uint32_t m_reloads = 0;
    // threads
    std::thread m_copier, m_deliverer, m_watcher;
    std::atomic<bool> m_quit = false, m_stopReq = false, m_flushing = false, m_eos = false, m_needPreroll = true, m_threadsRunning = false, m_inDeliver = false;
    std::atomic<bool> m_reloadWanted = false, m_discNext = true, m_coreDisc = true;   // m_coreDisc: any thread posts, Receive takes it (submit)
    std::atomic<uint32_t> m_flushGen = 0, m_copierAck = 0;
    std::atomic<uint64_t> m_delivered = 0, m_uploads = 0, m_skippedIngest = 0;   // uploads / skipped: Receive counts, the stats log and the OSD read
    HANDLE m_hWake = nullptr, m_hLease = nullptr, m_hSubmit = nullptr, m_hTimer = nullptr, m_hWatchStop = nullptr;
    std::mutex m_readyLock;
    std::condition_variable m_readyCv;
    // P419 (log-only): the copier's breadcrumb (stage + qpc + frame pts) and the core lock's last blocking taker (source line and file,
    // thread, qpc), read by the deliverer ("copier stuck"), StopThreads and Pause. The log shows the number: 1 loop top, 2 core lock wait
    // (poll), 3 SwapDrainOld + pushcore_poll; per frame 4 GetFree, 5 core lock wait, 6 ctx4->Wait, 7 draw / dispatch, 8 pushcore_presented,
    // 9 side data + PushReady, 12 discard-check lock (before 4); 10 the 1-s stats block, 11 idle wait, 14 reload.
    enum CopierStage { kCpTop = 1, kCpPollLock, kCpPoll, kCpGetFree, kCpDrawLock, kCpFence, kCpDraw, kCpPresented, kCpReady, kCpStats, kCpIdle, kCpDiscard, kCpReload = 14 };
    std::atomic<int> m_cpStage{ 0 }; std::atomic<int64_t> m_cpStageQpc{ 0 }, m_cpPts{ 0 }; bool m_cpStuckLogged = false;
    std::atomic<int> m_coSite{ 0 }; std::atomic<uint32_t> m_coTid{ 0 }; std::atomic<int64_t> m_coQpc{ 0 };
    void CpStage(int st) { m_cpStage.store(st, std::memory_order_relaxed); m_cpStageQpc.store(Qpc(), std::memory_order_relaxed); }
    void CoreOwn(int line, CodeFile f = __builtin_FILE()) { m_coSite.store(line, std::memory_order_relaxed); for (int i = 0; i < 2; ++i) m_coFile[i].store(f.w[i], std::memory_order_relaxed); m_coTid.store(GetCurrentThreadId(), std::memory_order_relaxed); m_coQpc.store(Qpc(), std::memory_order_relaxed); }
    std::string CopierWhere();
    // slow-step threshold; TEST ONLY: PUSHMPC_TEST_STALL_LOG_MS lowers it (0 = every step logs)
    static constexpr double kStallLogMs = 20.0;   // NO SOURCE yet: measure (P419's log-only choice); the core's copy: core_state.h kP419SlowMs
    static double StallLogMs() { static const double t = [] { const char* e = pm_env("PUSHMPC_TEST_STALL_LOG_MS"); return e && *e ? std::atof(e) : kStallLogMs; }(); return t; }
    std::deque<ReadyItem> m_ready;
    std::wstring m_settingsSig;
    std::mutex m_sigLock;
    FILE* m_csv = nullptr;   // the Frame log's two files: each on its own thread, written while the setting is on (LogInto)
    FILE* m_gpuCsv = nullptr;
    pm::SettingsWatch m_offWatch;   // the film was opened with PushMPC switched off: on again?
    HRESULT m_lastDeliverHr = S_OK;
    int64_t m_resumedQpc = 0;
    std::atomic<bool> m_stepMode = false; // paused from playing: deliver real frames only (frame step)
    uint64_t m_stepSkips = 0;
    // delivery statistics and admission (deliverer thread)
    std::atomic<int64_t> m_qLateSum = 0, m_qN = 0;
    std::atomic<uint64_t> m_delReal = 0, m_delGen = 0, m_delSrc = 0, m_dropGen = 0, m_dropReal = 0, m_lateDelivered = 0;   // the deliverer counts; Auto loop and OSD read
    std::atomic<uint64_t> m_lateDeliveredRaw = 0;   // P370: generated frames late by the old stamp (after Deliver returns)
    // P836 (the status box's Detailed + stats): when each output frame's Deliver started (a ring the Auto loop reads), the
    // output queue's depth then, and the renderer's own drawn / dropped counters at its last IQualProp read (-1 = not read)
    static constexpr uint32_t kFtRing = 1024;
    std::array<std::atomic<int64_t>, kFtRing> m_ftQpc{};
    std::atomic<uint32_t> m_ftN = 0;
    std::atomic<int> m_osdQueue = -1;
    std::atomic<long long> m_rdrDrawn = -1, m_rdrDropped = -1; std::atomic<bool> m_probeHeld = false;   // OSD-T3: this instance holds the present probe
    // P846: per file (bumped when the graph starts from Stopped): the Auto loop re-takes its baselines (the counters themselves are
    // never zeroed: the deliverer's IQualProp deltas and the Auto loop's late sums are unsigned differences of them)
    std::atomic<uint32_t> m_osdFileSerial = 0;
    uint32_t m_osdFileSeen = ~0u, m_osdFtBase = 0;              // Auto loop only
    std::atomic<uint64_t> m_heldOnTime = 0;         // P370: of those, started on time and held <= 1.5 refreshes by the renderer (P368 rule)
    uint64_t m_admRawAtLast = 0, m_admHeldAtLast = 0;   // P370: both counts at the last admission window
    // P376: the held-on-time rule's safety net (delivery thread; m_heldNetOn mirrors it for the counting and the Auto thread)
    pm::HeldShareNet m_heldNet; std::atomic<bool> m_heldNetOn = false; int64_t m_heldNetQpc = 0; uint64_t m_heldNetRawAt = 0, m_heldNetHeldAt = 0;
    std::atomic<bool> m_qpPollReq = false;   // P370: read the renderer's IQualProp now (an arm / disarm, log-only)
    // a05: the admission tick's grace windows (delivery thread only). Other threads post (pm::step::Posted: a new graph, a grace at least n);
    // the tick top takes the posts
    int m_admGrace = 2;
    std::atomic<uint64_t> m_admPosted = 0;
    void AdmPost(const pm::step::Posted& p, bool nextGraph = false) { pm::step::PostAdd(m_admPosted, p, pm::LadderUnpack(m_ladWord.load()).epoch + (nextGraph ? 1u : 0u)); }   // R2: keyed by the graph word it belongs to (nextGraph: the word this writer moves to after the post)
    // P659: the ladder's published state is ONE word (pm::LadderWord: graph epoch, cap, level, half, rung 2). Writers: the
    // admission tick (LadderStore: compare-exchange against the word it read) and the copier's new graph (NewGraph: epoch + 1).
    // The read-only views below keep the old names for the readers (a write through them does not compile)
    std::atomic<uint64_t> m_ladWord = 0;
    uint64_t m_ladSeen = 0;   // the admission tick's view of m_ladWord (delivery thread only)
    struct LadView {
        const std::atomic<uint64_t>* w; int (*get)(uint64_t);
        int load() const { return get(w->load()); }
        operator int() const { return load(); }
    };
    LadView m_fgLevel{ &m_ladWord, [](uint64_t v) { return pm::LadderUnpack(v).pos.level; } };
    // P497 (the filter ladder, rung 2): level 0 on the VFG fast model (sent as level 3, rate held) and whether the core
    // reports it loaded (pm::Rung2Available; polled by AdmissionTick, read by the submit under m_coreLock)
    LadView m_rung2On{ &m_ladWord, [](uint64_t v) { return pm::LadderUnpack(v).pos.rung2On ? 1 : 0; } };
    std::atomic<bool> m_rung2Avail = false;
    // P659 (critic): readers that combine fields take them from ONE load of the word
    pm::LadderWord LadNow() const { return pm::LadderUnpack(m_ladWord.load()); }
    int64_t m_lateLoadT0 = 0;    // P504 TEST ONLY: the first admission tick that saw a delivered generated frame
    // P498 (c): a new graph (swap retire, quick retire, handover, live multiplier, reload) starts on the normal model at full
    // groups like every other admission state; rung 2 availability is re-read from the new graph's next locked window
    // P659: one atomic step: epoch + 1, rung 2 / half / cap cleared, the level set (level < 0 keeps it: handover without a change)
    void NewGraph(FactsChange&, pm::step::Graph site, int level, int grace = -1, int cap = 0);   // R1: the site's row (pm::step::kGraphRules) says what starts over; grace: the new graph's, where the row sets it; cap: the one a live apply carried (the row's carry)
    // P699 (orchestrator 12-06): the per-frame-cost step's live landing keeps the FG graph: the epoch only (no ladder reset, rung 2
    // availability, the half-dead flag, the carried cap and the half's evenness kept); Auto republishes its next cost code
    std::atomic<uint32_t> m_ladEpochOnlyTo = 0;
    void StartOver(); void LadderEpochOnly(FactsChange&);
    std::atomic<uint32_t> m_ladWakeSerial = 0;   // P745: bumped at every ladder new graph / epoch-only landing; wakes Auto's tick (as m_rateSerial does)
    std::atomic<int64_t> m_ladLandQpc = 0;       // P749: the last landing's clock (stored before the serial bump)
    uint32_t m_ladHoldLogged = 0;                // P749: delivery thread: the landing serial the hold line was logged for (once per landing)
    // P640 (part 8b-1): the ladder state on the delivery thread; the cap and the half flag are published (in m_ladWord) for the Auto tick
    // P497: the last change into or out of rung 2; P508: the last return from rung 2 and the re-trips since; P756: the last cost-ask lowering and the re-asks soon after one
    pm::step::Rungs m_rungs;
    std::atomic<bool> m_ladderReset = false;     // P645: NewGraph's request, consumed at the admission tick top
    // P663: the half-step's sources (pm::LadderHalfSrc; k = the running GRAPH k, m_halfGraphK). Auto publishes what only it knows (written every Auto tick after the
    // display and source are read); the delivery tick caches its last locked stats (its stats call runs only with the lock)
    std::atomic<bool> m_autoOwnsMult = false;    // Auto: s.smoother == pm::kAuto (a pinned multiplier never half-steps)
    std::atomic<int> m_halfEvenFor = 0;          // Auto: the applied ask's graph k whose next lower multiplier is even on the display, 0 = none
    // P676 (B1): Auto's next per-frame-cost cap code (pm::LadderCostNext: a cheaper plan at the running multiplier, method and
    // quality), 0 = none / pinned / not running FG. Written every Auto tick; the deliverer does not read it yet (B2: RungAvail.cost)
    // S18 (DR-P1 P3): ONE publish {pubFor (P749: the landing serial Auto read at the top of the tick), the policy handle, its next code}
    // (pm::LadderPub); F-c: the handle starts at the settings row's default policy; S8c: the graph build seeds the handle from
    // m_appliedSettings before any delivery tick; the graph thread zeroes only the code
    std::atomic<uint64_t> m_ladPub{ pm::LadderPubPack({ 0, pm::policy::Default().h, 0 }) };
    uint32_t m_autoWalkWas = pm::kNoWalk;        // S18: Auto thread: the handle of its last tick (a move clears its reading of the ask)
    void LadPubEdit(const std::function<void(pm::LadderPub&)>& f) { uint64_t v = m_ladPub.load(); for (;;) { pm::LadderPub p = pm::LadderPubUnpack(v); f(p); if (m_ladPub.compare_exchange_weak(v, pm::LadderPubPack(p))) return; } }
    // CAD-22: Auto's Decide without the ladder cap plans a k above the cap (measured costs, its budget margin): the half's lift fits.
    // Written every Auto tick (false with no cap); the way back up reads it, in the film and at a break: full groups, or the half with its cap (pm::step::PlanUp, PlanFlush)
    std::atomic<bool> m_ladLiftFits = false;
    // P683 (B2b-1): the cost rung's memory beyond a new graph (delivery thread; re-seeds m_rungs.ctl after every reset); a source change
    // (CompleteConnect on the input pin) raises the clear, consumed at the next admission tick top
    pm::LadderCostMem m_ladCostMem;
    std::atomic<uint16_t> m_anewTaken = 0;       // Breaks.anew as the admission tick last cleared the memory for it
    bool AnewWaits() const { return pm::step::BreaksOf(m_breaks.load()).anew != m_anewTaken; }
    bool FreshGraph() const { return AnewWaits() || m_planUser; }   // the next film or the user's own change: its graph starts at full groups
    std::atomic<bool> m_ladMultHoldClear = false;   // P707: a new source clears Auto's multiplier hold at once (consumed by Auto)
    // P690 (B2b-2a): Auto's view under the ask (pm::LadderCostSeen, written by the Auto thread, read by the delivery tick) + the epoch Auto
    // last applied on (Auto thread only; -1 = none): no "same" on it (the in-place / live apply clears the settings flag before the epoch moves)
    std::atomic<uint64_t> m_ladCostSeen = 0;
    int64_t m_ladAppliedEpoch = -1;
    int m_ladAppliedAsk = 0;   // P694: the pending cost ask that apply was made under (0 = none; Auto thread, with m_ladAppliedEpoch)
    int m_ladAskActed = 0;   // P690: the cost ask Auto last took as an input (Auto thread; follows a lower ask down silently)
    int m_ladHeldAsk = 0;    // P795: the pending ask Auto last answered "same only after the holds" (Auto thread; the swap latch does not yield to it)
    void LadCostRemember() { m_ladCostMem = pm::LadderCostMemOf(m_rungs.ctl, m_ladCostMem, pm::LadderUnpack(m_ladSeen).epoch); }
    std::atomic<int> m_halfLiveMax = 0, m_halfGraphK = 0; int m_halfPlanK = 0; bool m_halfHandover = false; bool m_halfStatsOk = false; uint32_t m_halfStatsEpoch = 0;   // delivery thread: the last locked stats
    int m_ladHalfPub = 0;   // delivery thread: the last published half (prevHalf, P667)
    std::atomic<int> m_capAtLastLiveApply = 0;   // P667: the ladder cap the last live multiplier change carried (copier; NewGraph, by its row)
    int m_pendingLadCap = 0; uint32_t m_pendingLadEpoch = 0;   // P667 (m_autoLock, with m_pending): the ladder cap that apply carried + the word's epoch
    int m_pendingLadAsk = 0; bool m_pendingLadPend = false;   // P765 (m_autoLock, with m_pending): the word's cost ask + pending bit the plan was made under
    std::atomic<uint32_t> m_planDropSerial = 0;   // P765: bumped when the copier drops a plan at the swap start (Auto's next tick clears its apply state)
    // the one store (P498 d: the submit never sees level 0 with rung 2 off in between): rung 2 turning on is stored before the level
    // (level 1 -> rung 2), otherwise the level first (rung 2 -> level 1); then half/cap
    // P648 (the level owner): the tick writes only what it changed against its own view (m_rungs.ctl.pos, re-read from the atomics at
    // every tick top), each by compare-exchange; a lost exchange = the copier wrote a new graph in between: its values stay, nothing
    // is published, and the reset is raised again so the next tick top starts from the atomics and republishes zeros
    // P659 (review p653 findings 1-3): ONE compare-exchange of the whole word against m_ladSeen (read at the tick top): a new graph
    // in between (epoch bumped, even with the same values: no ABA) fails it, nothing is published, m_rungs.ctl keeps its old view and
    // the reset is raised again; the caller skips the step's bookkeeping and log on false
    bool LadderStore(const pm::LadderCtl& c);
    std::atomic<double> m_leadHz{ 0.0 };   // P71: exact refresh of the window's display (LeadUs); 0 = not read yet
    pm::step::Breaks m_brkLooked, m_brkTaken;    // delivery thread: the breaks the admission tick last saw, and those its step has acted on
    std::atomic<uint32_t> m_ladBreaks = 0;       // ... those (every kind), for the Auto loop
    std::atomic<uint32_t> m_ladGaveBack = 0;     // so often the ladder gave a count back while the film played, and
    std::atomic<double> m_onTimeMs = 0;          // on time with time to spare for so long, as the ladder last saw it: for Auto's own count (given.h CountHad)
    int64_t m_admQpc = 0;
    pm::step::Evidence m_ev; pm::step::Pace m_pace;   // the stepper's state on the delivery thread (logic/auto/step/window.h)
    uint64_t m_admGenPresented = 0, m_admGenLate = 0, m_admGenDropped = 0;
    int RecFlags() const { return (m_cfg.admission ? pm::kRecAdmOn : 0) | (m_facts->reloading ? pm::kRecReloading : 0) | (m_facts->mode == Mode::Active ? pm::kRecActive : 0) | (m_State == State_Running ? pm::kRecRunning : 0) | (m_drainQpc ? pm::kRecDraining : 0) | pm::kRecCapture2; }   // S2a; S2d: every record row says its capture
    void RecRow(const char* ev, int flags, const double* dec, const char* action, const char* why) {   // a record row that is no window: the Auto tick's plan row, Stop's end mark (R45)
        pm::AdmCsvRow r; pm::AdmRec x; x.ev = ev; x.flags = RecFlags() | flags; x.ladWord = m_ladWord.load(); r.qpcMs = QpcMs(Qpc()); r.level = m_fgLevel.load(); r.mult = m_facts->mult.load(); r.refreshHz = m_leadHz.load(); x.dec = dec; pm::AdmRecWrite(m_admCsv, r, x, action, why); }
    // P324: admission windows in a row whose try-lock of m_coreLock failed (pm::step::TickEntry, delivery thread only)
    int m_admBusyRun = 0;
    bool m_admLastSwapOpen = false, m_admLastOldAttached = false;
    uint32_t m_admLastPlan = 0;   // CAD-5: the running plan at the last locked tick (a busy window keeps it; a change = straddle)
    // P343 (trace only): the cost figures of the last window that had the lock (the busy-lock fallback's trace names them)
    double m_admLastPredictedFull = -1, m_admLastBudget = -1; int64_t m_admLastLockedQpc = 0;
    // P351: when those cost figures were taken (a locked window whose stats call succeeded; their age limits the busy-lock
    // fallback's swap excuse, PushMpcAdmission.h BusyLockSwapExcuse) and the fallback's last logged path (-1 = none yet
    // in this busy run)
    int64_t m_admLastCostQpc = 0; int m_admBusyPathLogged = -1;
    int64_t m_admLastSwapQpc = 0;
    // round 6: windows with a hold compose in them while the measured cost fits (PushMpcAdmission.h): their late generated
    // frames, counted apart (Auto's delivery check takes them out); the route's measured work in the last prediction
    pm::HoldExcuse m_holdExcuse;
    uint32_t m_admExcuseLogs = 0;
    uint32_t m_admSwapLogs = 0, m_admSwapWins = 0;   // P278: the swap's excused windows (lines logged, windows), per swap
    uint64_t m_admSwapLate = 0;                      // P278: late generated frames excused in this swap
    // P282: the swap admission trace (trace only; behaviour keeps reading m_facts->swap under m_coreLock): the swap's open state
    // and times mirrored in atomics, so a tick whose try-lock is busy is still traced; two trace histories of the normal
    // rules without the swap excuse (PushMpcAdmission.h AdmShadow), seeded at the swap's first traced window
    std::atomic<bool> m_trSwapOpen = false;
    std::atomic<int64_t> m_trSwapQpc = 0, m_trHandoverQpc = 0, m_trEndQpc = 0;
    std::atomic<uint32_t> m_trSwapId = 0;
    std::atomic<bool> m_trQuick = false;   // P289: the traced span is a quick start's overlap (quick handover -> quick retire)
    uint32_t m_trSeenId = 0, m_trLines = 0;
    uint32_t m_admOverlapCapLoggedId = 0;   // P302: the overlap cap line, once per handover
    uint32_t m_admHoldCapLoggedId = 0;      // P729: the swap hold cap line, once per swap
    bool m_trRetired = false;
    pm::AdmShadow m_trBuilt, m_trDesigned;
    void SwapTraceEnd() { if (m_trSwapOpen.exchange(false)) { m_trEndQpc = Qpc(); MarkTeardown("the swap or quick start ended (retire or abandon)"); } }   // the swap ends (retire or abandon)
    void SwapEnd(FactsChange& ch) { ch.swap = false; SwapTraceEnd(); }   // under m_coreLock: no swap is open any more (retired, abandoned, closed)
    void SwapEnd() { m_facts.Run(FactsBy::SwapEnd, [&](char, FactsChange& ch) { SwapEnd(ch); }); }
    PushCore* TakeOld() { PushCore* o = m_over.TakeOld(); m_facts.Run(FactsBy::OldGone, [](char, FactsChange& ch) { ch.old = nullptr; }); return o; }   // under m_coreLock: the old graph is the caller's to close
    void SetMode(Mode m) { m_facts.Run(FactsBy::Mode, [&](char, FactsChange& ch) { ch.mode = m; }); }
    void SetReloading(bool on) { m_facts.Run(FactsBy::Reloading, [&](char, FactsChange& ch) { ch.reloading = on; }); }
    // P455: the screen-confirmed step-down gate (PushMpcAdmission.h ScreenGate; delivery thread only, except the teardown stamp)
    // P460: the screen evidence for Auto's delivery check (pushed on the delivery thread; the atomics are what the Auto loop reads)
    pm::LogGate m_keptGate;            // late, and nothing given up: the reason at most every 30 s
    uint64_t m_admCuts = 0;            // scene cuts seen up to the last window
    pm::measure::KeepingUp m_keeps;    // the real pictures in time (decides only where no made ones are left)
    std::atomic<int64_t> m_lastTeardownQpc = 0;   // a retire, quick handover, idle / parked graph close: no step-down for kScrTeardownMs
    int m_admQpDrawn = -1, m_admQpDropped = -1;   // the renderer's counts at the last admission window (-1 = no baseline)
    int64_t m_admQpQpc = 0;                       // when they were read
    int m_admQpState = -1;                        // -1 = not tried yet, 0 = the renderer has no IQualProp (today's rule decides), 1 = available
    uint64_t m_scrSuspicionsHeld = 0;
    pm::ScrCounters m_scrCnt;                     // P456: the renderer's counts per window, stuck / reset detection, the stream's fallback
    uint64_t m_admDelAtLast = 0;                  // P456: m_delivered at the last window (did this filter deliver frames?)
    int m_scrLastLevel = -1; uint32_t m_scrLastMult = 0;   // P456: level / multiplier at the last window (a change inside the window = straddle)
    FILE* m_admCsv = nullptr; int64_t m_admCsvFlushQpc = 0;   // P455: one line per admission window (filter-adm-<pid>.csv)
    void MarkTeardown(const char* what);
    // P282 (A5): MPC-VR Deliver calls over 8 ms (rate cap: 20 per swap span, 1 per second outside it)
    uint32_t m_dlvSlowSpanLines = 0, m_dlvSlowSpanId = 0;
    int64_t m_dlvSlowLastQpc = 0;
    bool m_warnedSdrIntoY410 = false;
    enum class PassNext { Nothing, Words, Picture } m_passNext = PassNext::Nothing;   // what of the film's new type the renderer has yet to hear (pass-through): its words alone, or another picture
    bool PassPicture(); bool m_passRefused = false; void SayPass();   // SayPass: why the film passes through, as the status text
    pm::pass::Conv m_passConv = pm::pass::Conv::None;   // pass-through converted on the CPU (YUY2 / RGB32), else the decoder's type
    void SetPassStride(UINT widthPixels);   // the one writer of m_outStride: the pass-through output's row bytes (streaming.cpp)
    int64_t m_csvFlushQpc = 0;
    // Auto
    std::mutex m_autoLock;               // the members below
    pm::Choice m_choice; bool m_haveChoice = false;
    PlanSettings m_applied = {}, m_pending = {};
    pm::InPlay m_appliedSettings; pm::Display m_display, m_appliedDisplay; pm::AppliedSource m_appliedSrc;   // CAD-7: fps + seen-cadence count of the applied plan (pm::SourceMoved)
    pm::CoreFilm m_film{ int64_t(QpcFreq()) }; bool m_learnedLoaded = false;   // what this film's pictures cost, and its plans count with (m_autoLock)
    const pm::CoreFilm::Seen& m_filmSeen = m_film.seen(); const std::shared_ptr<pm::CoreNotes> m_notes = m_film.account.notes;   // any thread: when it began, is the card shared; the threads' own work
    int64_t m_graphQpc = 0;
    std::atomic<bool> m_settingsPending = false;
    std::atomic<double> m_debandMsNow = -1.0;   // pushcore's measured deband pass (median), < 0 = off / not measured
    std::atomic<int> m_animeSrModelNow = -1;
    std::thread m_autoThread; HANDLE m_hAutoStop = nullptr;
    int64_t m_lastCostChangeQpc = 0, m_lastUpgradeQpc = 0;
    std::map<std::wstring, int64_t> m_failedUpgrades; // graph key -> when an upgrade to it failed (admission stepped down)
    std::wstring m_lastUpgradeKey;
    double m_bitrate = -1; DWORD m_fourcc = 0; std::wstring m_bitrateHow; bool m_bitrateProbed = false;
    std::wstring m_gpuName; std::string m_gpuDriver;
    double m_gpuMsNow = -1;
    pm::Gpu m_gpu; bool m_gpuKnown = false; uint64_t m_gpuLuid = 0;   // pushcore_capabilities (m_gpu under m_autoLock)
    // PushMPC's SDR to HDR curve (set by SetItm; the output thread reads it for cbuffer S)
    struct Itm : pm::hdr::SdrCurve {   // the curve's numbers (logic/hdr/sdr_curve.h) and what this route made of them
        bool on = false; float peak = 1000.0f, fullFrame = 0.0f; bool reported = false; pm::HdrBoost boost = pm::HdrBoost::Off;
        bool limit = true;   // the bright-scene limiter
        bool rtx = false;    // the limiter on RTX Video HDR's output (on = false then; gain = 1: g up to 1)
        bool operator==(const Itm&) const = default;
    };
    Itm m_itm; std::mutex m_itmLock; SideData m_itmSide;   // m_itmSide: the HDR10 static metadata of the curve's output
    std::atomic<bool> m_itmOn = false;
    std::atomic<bool> m_rtxLim = false;     // the limiter on RTX Video HDR's output
    std::atomic<bool> m_hlgOut = false;     // HLG source in an HDR10 output: explicit 1000 cd/m2 metadata
    std::atomic<bool> m_sceneCll = false;   // HDR source, SDR display: per-sample MaxCLL from HDR10+ / Dolby Vision L1
    // Scene-adaptive tone mapping on an SDR display: MPC-VR's Metadata mode follows each sample's MaxCLL, so it is set from
    // the scene peak (HDR10+ window 0 maxscl x 10000, or Dolby Vision L1 max_pq), clamped to the static MaxCLL / mastering
    // peak and to at least 100 cd/m2. Nothing changes on an HDR display (passthrough).
    static void SceneMaxCll(SideData& sd, double sceneNits = 0.0);
    pm::hdr::CurveLimiter m_itmLim;         // the limiter's gain, from the real frames' statistics
    void ItmLimit(ID3D11ShaderResourceView* srv, CD3D11Sample* s, bool real, bool hdrIn);
    void ItmLimitRestart();   // drawing.cpp: a new graph's limiter starts from the user's k
    void ConvBegin(bool sdr); void ConvEnd();
    std::atomic<bool> m_ladSwapLatch = false;   // P603: the swap behind the live rung (written by the Auto loop)
    std::atomic<uint32_t> m_fgRun = PUSHCORE_FG_NONE; uint32_t m_srRun = PUSHCORE_SR_METHOD_NONE; bool m_cutGuardRun = false; std::wstring m_fgRunNote;   // what pushcore runs
    uint32_t m_subtitleState = 0, m_subtitlePixels = 0;   // PushFPS Subtitle Hold as pushcore reports it (PushCoreStats)
    uint32_t m_hudState = 0, m_hudPixels = 0;             // Live HUD Lock ("Steady logos") as pushcore reports it (PushCoreStats)
    // Animation Auto from the picture only: ContentDetect's class (fed on the streaming thread from every input sample).
    // The show key only addresses the user's own choice.
    // round 10: the armed route's measured work as Decide counts it (Auto thread -> SourceInfo; m_routeLock: SourceInfo runs
    // under m_autoLock too); m_routeSeen = what of it the choice Auto last settled on counted (Auto thread only; round 12:
    // its generation too, so a term that grew after it was counted is decided again)
    pm::RouteWatch m_route;
    pm::RouteSeen m_routeSeen;
    pm::RouteDwell m_routeDwell;                  // P583: the route's arm / disarm counts after pm::kRouteDwellMs in that state (Auto thread)
    bool m_routeDwellLogged = false;              // P583: the dwell wait was logged for this state (Auto thread)
    std::wstring m_lateralLoggedKey, m_upHeldKey; // P583: the lateral trade kept last logged; S3b: the upgrade held off full last logged (Auto thread)
    std::mutex m_routeLock;
    pushmpc::content::ContentDetector m_content;     // streaming thread only
    pushmpc::content::InterlaceMeter m_comb;         // streaming thread only (combing + 2:3 cadence)
#if PM_HAVE_LAV
    ComPtr<ILAVVideoSettings> m_lav;                 // the decoder told to deinterlace (LavDeinterlace); restored at disconnect
    struct { LAVDeintMode mode; LAVSWDeintModes sw; LAVDeintOutput swOut; LAVHWDeintModes hwMode; LAVDeintOutput hwOut; } m_lavWas{};
#endif
    std::atomic<int> m_contentClass = 0;
    std::atomic<bool> m_contentDisc = false;
    std::atomic<float> m_contentConf = 0.f;
    std::atomic<bool> m_contentCg = false;   // drawn and rendered 3D CG (DrawnPolicy kPolicyDrawnCg)
    bool m_contentStill = false, m_contentStillLogged = false; uint32_t m_contentStillFrom = 0;   // ContentLoop only: a still stretch is running (log)
    double m_contentStillT = 0, m_contentStillLogT = kLongAgoMs;   // ContentLoop only: when the running still stretch began; when one was last logged
    std::mutex m_settleMx; pm::ContentSettleGate m_settle;   // P264: how settled the class is (content thread pushes, Auto thread evaluates)
    uint64_t m_settleLogged[2] = { 0, 0 };        // the class change (gate stamp) last logged as withheld / passed (Auto thread)
    int m_planContent = 0;                        // the class key (class * 2 + CG) the running plan was decided with (Auto thread, m_autoLock)
    bool m_holdsDeferredLogged = false;           // the hold change kept for the next rebuild was logged (Auto thread)
    int m_contentLogged = -1;
    double m_contentLoggedT = 0;                  // stream time of the last logged class change (content thread)
    bool m_cgFollowLogged = true;                 // the 3D-rendered reading ~8 s into this class stretch was logged (content thread)
    // The artifact meter (artifact_meter.h), shadow mode (audit B12): the four bitrate-keyed Auto rules (Clean up, HDR
    // boost, the VSR style, deband) still decide from bppEq; the meter's per-shot scores are only logged beside what the
    // bitrate rule says, for calibration. Sampled lines a few times a second on the streaming thread (only while one of
    // those settings is on Auto: m_artInPlay, set by the Auto tick), measured on the content worker.
    std::atomic<bool> m_artInPlay = false;
    // W3c-2: Neural Rendering Auto's cut hold (pm::NrCutHold, run in the Auto tick): the meter's cut-closed shots (content
    // worker), the hold's state for SourceInfo (the page's Decide), a new file's reset (streaming thread -> the Auto tick)
    std::atomic<uint64_t> m_nrMeterCuts = 0;
    std::atomic<int> m_nrCut = 0;
    std::atomic<bool> m_nrNewFile = false;
    std::atomic<double> m_bppNow = -1.0;          // bppEq as SourceInfo saw it last (the log line's "bpp rule says")
    double m_artNext = -1; uint32_t m_artSeq = 0;  // streaming thread
    pushmpc::artifacts::ArtifactMeter m_art;       // content worker only
    double m_artLogT = kLongAgoMs; int m_artSkipped = 0;
    void LogArtifacts(const pushmpc::artifacts::Shot& shot);
    void MeasureContent(IMediaSample* pIn, REFERENCE_TIME pts, bool disc);
    // ContentDetect runs on its own thread (~8 ms a 1080p frame, up to ~27 ms when a window is evaluated, measured): the
    // streaming thread only makes the cell grid and hands it over (a full queue drops frames: a discontinuity there)
    struct ContentJob { pushmpc::content::Cells cells; double t = 0; bool disc = false; pushmpc::artifacts::Tiles tiles; double ms = 0; };   // ms: what its cells and lines took
    std::mutex m_cdMx; std::condition_variable m_cdCv; std::deque<ContentJob> m_cdQueue; std::thread m_cdThread; bool m_cdStop = false;
    void ContentLoop();
    void StopContent() { pm::LeavesNow(m_cdThread); { std::lock_guard<std::mutex> lk(m_cdMx); m_cdStop = true; } m_cdCv.notify_all(); if (m_cdThread.joinable()) m_cdThread.join(); m_cdStop = false; m_cdQueue.clear(); }
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    std::unique_ptr<pushmpc::content::ContentModel> m_contentModel;   // created at the first sample, gone with the filter
    double m_contentModelNext = -1;
#endif
    bool m_showLooked = false;
    std::wstring m_showKey;                     // round 5: this file's show (PushMpcShows.h), empty = none
    std::atomic<int> m_showChoice = -1;
    bool m_heldLogged = false;
    std::atomic<uint64_t> m_coFile[2]{};   // CoreOwn: the name of the file its line is in (CodeFile)
};
