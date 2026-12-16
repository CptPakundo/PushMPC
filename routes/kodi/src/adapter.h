// adapter.h: the Kodi add-on's two instances (the input stream, the decoder), their state and what their files offer.
//
// One struct per subject, and one file per struct: only that file names its members, everybody else calls one of its
// functions (a search for "sys->held." finds held_frames.cpp alone, "in->plan." engine_plan.cpp). The subjects the VLC
// filter has too carry the same names there (routes/vlc/src/adapter.h). Handles that leave their file for calls into the
// engine headers: Eng, PcRoute, AnimeSwitch.
#pragma once
#include <kodi/AddonBase.h>
#include <kodi/Filesystem.h>
#include <kodi/General.h>
#include <kodi/gui/General.h>   // GetVideoResolution: windowed or full screen; GetHWContext: Kodi's own D3D11 device
#include <kodi/addon-instance/Inputstream.h>
#include <kodi/addon-instance/VideoCodec.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include "cadence.h"
#include "android/ahb_path.h"
#include "tonemap.h"
#include "kodi_engine.h"
#include "../../../platform/os/live_show.h"
#include "../../../logic/measure/pacing.h"    // the one pacing record of every route
#include "../../../logic/auto/anime_sr.h"   // the anime upscalers: models, costs, Auto's pick
#include "../../../logic/auto/anime_keepup.h"   // ... whether Auto's pick keeps up here, what runs when not
#include "../../../logic/content/content_detect.h"   // what the picture is, interlacing: measured, never from names or flags
#include "../../../engine/include/pushmpc/interlace_verdict.h"   // interlacing and telecine (2:3 pulldown) on the same frames
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
#include "pushmpc/content_model.h"   // the image model behind it (pmml)
#endif
#include "win_anime_route.h"   // Auto's anime upscaler: the measured class through its DrawnPolicy; the Windows plan
#include "../../../logic/settings/core_wire.h"   // the add-on's setting ids and saved defaults (kKodi_<field>), FromKodi: a saved code as its row's value
#if defined(_WIN32)
#include "pushcore_route.h"
#endif

#include <algorithm>
#include "../../../base/clock.h"   // the one monotonic clock
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef PM_ADDON_VERSION
#define PM_ADDON_VERSION "0.0.0"
#endif
#ifndef PM_KODI22
#define PM_KODI22 0
#endif

namespace pmkodi {

constexpr double kNoPts = double(STREAM_NOPTS_VALUE);
constexpr AVRational kUs{1, STREAM_TIME_BASE};
constexpr int kPlanes = 3;             // Y, U, V
constexpr double kFilmFps = 23.976;    // a stream that names no rate
constexpr int kUhdWidth = 3200, kUhdHeight = 1800;   // from here an untagged 10-bit picture counts as BT.2020
constexpr int kHdWidth = 1024, kHdHeight = 600;      // from here an untagged picture counts as BT.709, below as BT.601
enum H273 { kBt709 = 1, kBt601 = 6, kBt2020 = 9, kPq = 16, kHlg = 18 };   // code points

template<typename... Args>
void Log(ADDON_LOG level, const char* fmt, Args... args)
{
    kodi::Log(level, (std::string("PushMPC: ") + fmt).c_str(), args...);
}
inline std::string FfErr(int e)
{
    char b[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, b, sizeof(b));
    return b;
}
inline bool IsHdrTransfer(AVColorTransferCharacteristic t) { return t == AVCOL_TRC_SMPTE2084 || t == AVCOL_TRC_ARIB_STD_B67; }
inline int CodePoint(AVColorTransferCharacteristic t) { return t == AVCOL_TRC_SMPTE2084 ? kPq : t == AVCOL_TRC_ARIB_STD_B67 ? kHlg : kBt709; }

struct InputSys;
struct CodecSys;

// ---- options.cpp: the add-on's settings
// the row's value of each of the add-on's settings (pm::settings::kKodi_<field>: Kodi id, row, saved default, codes), read once from
// the integer Kodi saved through pm::wire::FromKodi: no Kodi code goes past this reader
namespace ks = pm::settings;
using pm::wire::Value;   // the row's value of an option word of a Kodi row; a word the Kodi row does not offer does not compile
struct Settings {
    int saved[ks::kCount] = {};
    bool readable = false;   // Kodi answered the read of "enabled"
    Settings() { for (const ks::KodiRow* k : ks::kKodi) pm::wire::FromKodi(*k, k->def, saved[k->row]); }   // every Kodi default is legal (generator)
    int operator[](const ks::KodiRow& k) const { return saved[k.row]; }
    static Settings Read();
};
void OptionsRead(InputSys* in);
const Settings& Config(const InputSys* in);

// ---------------------------------------------------------------------------------------------------- the input stream

// ---- container.cpp: Kodi's file layer under FFmpeg's demuxer: packets, seeks, times, chapters, fonts
struct KodiIo {
    kodi::vfs::CFile file;
    static int Read(void* opaque, uint8_t* buf, int size);
    static int64_t Seek(void* opaque, int64_t pos, int whence);
};
struct InFile {
    KodiIo io;
    AVIOContext* avio = nullptr;
    AVFormatContext* fmt = nullptr;
    int64_t startUs = 0;
    int videoIndex = -1;
    std::vector<unsigned int> ids;
    uint64_t reads = 0;
};
bool FileOpen(InputSys* in, const std::string& url);
void FileClose(InputSys* in);
const std::vector<unsigned int>& FileIds(const InputSys* in);
const AVStream* FileStream(const InputSys* in, int streamid);   // Kodi's id (from 1); nullptr: none
bool FileIsVideo(const InputSys* in, int streamid);             // the main video stream
const AVStream* FileVideo(const InputSys* in);                  // the main video stream (nullptr: none)
void FileEnable(InputSys* in, int streamid, bool enable);
void FileFlush(InputSys* in);
DEMUX_PACKET* FileRead(InputSys* in, kodi::addon::CInstanceInputStream& kodi);
bool FileSeek(InputSys* in, double timeMs, bool backwards, double& startpts);
int64_t FileDuration(const InputSys* in);   // us; 0 unknown, -1 no file
int FileChapters(const InputSys* in);
bool FileHasChapter(const InputSys* in, int ch);   // from 1
const char* FileChapterName(const InputSys* in, int ch);
int64_t FileChapterMs(const InputSys* in, int ch);
// a look at the first pictures: decodes the main video from the start while more() and at most `packets` packets, then
// rewinds; false: no decoder
bool ProbeFrames(InputSys* in, int packets, int threads, const std::function<bool()>& more, const std::function<void(const AVFrame*)>& frame);

// ---- stream_info.cpp: a stream as Kodi wants it described
double StreamFps(const AVStream* st, int& rate, int& scale);
double DisplayAspect(const AVStream* st);
bool StreamInfo(const InputSys* in, int streamid, kodi::addon::InputstreamInfo& info);

// ---- colour.cpp: the main video's colour and HDR metadata, from the container or its first frame
struct InColour {
    AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;
    AVColorPrimaries prim = AVCOL_PRI_UNSPECIFIED;
    AVColorSpace space = AVCOL_SPC_UNSPECIFIED;
    AVMasteringDisplayMetadata mdm{};
    AVContentLightMetadata cll{};
    bool hasMdm = false, hasCll = false, mdmFromFrame = false;
};
void ColourMeasure(InputSys* in, const AVStream* st, int bits);
AVColorTransferCharacteristic Transfer(const InputSys* in);
int Matrix(const InputSys* in, int fallback);   // H.273
bool WidePrimaries(const InputSys* in, int matrix);
double PeakNits(const InputSys* in);
void ColourInfo(const InputSys* in, bool main, const AVCodecParameters* p, kodi::addon::InputstreamInfo& info);

// ---- interlace.cpp: interlaced and telecine input, measured in the first pictures
pushmpc::content::InterlaceMeter::Verdict IlProbe(InputSys* in, const AVStream* st, double& fps);   // fps: from the timestamps

// ---- engine_plan.cpp: does PushMPC decode the main video, with which engine, size and multiplier
struct InPlan {
    bool decode = false;
    bool playback = false, prepared = false;
    int k = 1;
    double fps = 0;
    int bits = 8;
    bool toneMap = false;
    int screenW = 0, screenH = 0, outW = 0, outH = 0;
    pmk::EngineCfg cfg;
    std::unique_ptr<pmk::IEngine> engine;
    pm::live::Showing live;   // what plays, for the app; pushcore's host tells it itself
};
void PlanDecide(InputSys* in);    // at the open
void PlanPrepare(InputSys* in);   // at playback: the engine and its multiplier
void PlanScreen(InputSys* in, int w, int h);
bool Playback(const InputSys* in);
bool PlanOurs(const InputSys* in);   // decoded by PushMPC, the engine is there
int PlanK(const InputSys* in);
double PlanFrameUs(const InputSys* in);
double PlanFpsOrFilm(const InputSys* in);
bool ToneMap(const InputSys* in);
int PlanOutW(const InputSys* in);
int PlanOutH(const InputSys* in);
int ScreenW(const InputSys* in);
int ScreenH(const InputSys* in);
bool Enlarged(const AVCodecParameters* p, int w, int h);   // by more than a tenth
const pmk::EngineCfg& EngineConfig(const InputSys* in);
std::unique_ptr<pmk::IEngine> TakeEngine(InputSys* in);   // opened (and calibrated) for Auto, handed to the decoder once
void PlanOutput(InputSys* in, int k, int w, int h);       // pushcore's
void LogVideo(const InputSys* in, const AVCodecParameters* p, double hz);
std::string AnimeModelId(int model);                      // pmml's model id (anime_sr.h's table)
std::string PmmlRuntime();

// ---- frame_buffers.cpp: Kodi's frame buffers: which kind its renderer shows, the engine writing into them in place
struct InBufs {
    bool dma = false;      // Kodi's dma-buf frame buffers reach a renderer that shows them
    bool force8 = false;   // 10-bit sources as dithered 8-bit (Kodi's GLES renderer without 16-bit textures)
};
void BufsDecide(InputSys* in, int bits);
bool DmaBufs(const InputSys* in);
bool Force8Bit(const InputSys* in);

// ---- pushcore_path.cpp: PushMPC's core through pm_pushcore.dll (Windows)
#if defined(_WIN32)
struct InPc {
    std::string animeModel;   // Auto's anime upscaler on the pushcore route (the plain model AnimeAutoSwitch is armed with; "" none)
    std::unique_ptr<pmk::PushcoreRoute> route;
};
bool PcPrepare(InputSys* in, const AVStream* st, int bits, double hz, std::string& engWhy);
#endif

struct InputSys {
#if defined(_WIN32)
    InPc pc;
#endif
    Settings settings;
    InFile file;
    InBufs bufs;
    InColour colour;
    InPlan plan;
};

// --------------------------------------------------------------------------------------------------------- the decoder

// one picture in the engine's layout: planar 4:2:0, 8 bits or 16-bit containers
struct Planes {
    std::vector<uint8_t> buf;
    uint8_t* data[kPlanes] = {};
    ptrdiff_t stride[kPlanes] = {};
    void Alloc(int w, int h, int bytes);
    pm_yuv Yuv() const;
    pm_yuv_out YuvOut() const;
};
// a picture on its way out; current: the newest frame (end of the clip); pc: the pushcore ring slice holding it (-1: our
// planes / the engine)
struct Out { pmk::Slot slot; int pic = 0; bool current = false; int pc = -1; };

// ---- content_measure.cpp: what the picture is
struct Content {
    pushmpc::content::ContentDetector det;
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    std::unique_ptr<pushmpc::content::ContentModel> model;   // the image model's thread, gone with the decoder
    double modelNext = -1;
#endif
    int cls = 0;
    bool cg = false;
};
void ContentMeasure(CodecSys* sys, const Planes& pl, int64_t ptsUs, bool disc);
void ContentSet(CodecSys* sys, int cls, bool cg);   // measured elsewhere: on the GPU, by pushcore's bridge
void ContentClass(const CodecSys* sys, int& cls, bool& cg);

// ---- anime_switch.cpp: Auto's anime upscaler: follows the measured class, steps back where it does not keep up
struct Anime {
    pm::AnimeKeepUp late;        // it keeps up on the engines route (anime_keepup.h)
    bool lastPushed = false;     // the last frame reached the engine (its anime time is this frame's)
    pmk::AnimeAutoSwitch sw;     // follows the measured class and its DrawnPolicy
};
void AnimeOpen(CodecSys* sys);
pmk::AnimeAutoSwitch& AnimeSwitch(CodecSys* sys);
void AnimeFollow(CodecSys* sys, int cls, bool cg);
void AnimeLateCheck(CodecSys* sys);               // the model's time on the last frame
void AnimePushed(CodecSys* sys, bool pushed);
void AnimeRestart(CodecSys* sys);                 // a seek, a new engine: the warm-up again

// ---- decoder.cpp: FFmpeg's decoder, the hardware ones behind it, MediaCodec's hardware buffers
struct Dec {
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* sw = nullptr;
    AVPacket* pkt = nullptr;
    AVPixelFormat hwFmt = AV_PIX_FMT_NONE;
    bool hw = false;
    bool drained = false;
    bool gpuFrames = false;   // frames reach the engine on the GPU (no CPU planes: real pictures come from the engine)
#if defined(__ANDROID__) && defined(PM_AHB)
    std::unique_ptr<pmk::AhbDecoder> ahb;
    pmk::AhbImporter importer;
#endif
    int packets = 0;
};
bool DecoderOpen(CodecSys* sys, const AVCodecParameters* par);
std::string DecoderName(const CodecSys* sys);
bool HwDecoding(const CodecSys* sys);
bool GpuFrames(const CodecSys* sys);
bool DecoderSend(CodecSys* sys, const DEMUX_PACKET& packet);
VIDEOCODEC_RETVAL DecoderPicture(CodecSys* sys, VIDEOCODEC_PICTURE& picture);
void DecoderFlush(CodecSys* sys);
void DecoderCloseGpu(CodecSys* sys);
void DecoderClose(CodecSys* sys);
AVFrame* ToCpu(AVFrame* f, AVFrame* sw);   // a hardware frame copied into sw (nullptr: no picture)

// ---- engine_io.cpp: the engine, and the size and depth it works in
struct Io {
    pmk::EngineCfg cfg;
    std::unique_ptr<pmk::IEngine> eng;
    bool upscaled = false, test2x = false;
    int w = 0, h = 0, bits = 8, outW = 0, outH = 0;
};
void IoOpen(CodecSys* sys);
void IoClose(CodecSys* sys);
pmk::IEngine* Eng(const CodecSys* sys);
const pmk::EngineCfg& EngCfg(const CodecSys* sys);
int WorkW(const CodecSys* sys);
int WorkH(const CodecSys* sys);
int WorkBits(const CodecSys* sys);
int WorkBps(const CodecSys* sys);
AVPixelFormat WorkFormat(const CodecSys* sys);
int OutW(const CodecSys* sys);
int OutH(const CodecSys* sys);
bool Upscaled(const CodecSys* sys);
bool Test2x(const CodecSys* sys);
void IoSetup(CodecSys* sys, int w, int h, int bits);   // pictures of this size and depth from here on
void IoFit(CodecSys* sys, int w, int h, int bits);     // ... when they changed
void SwapEngine(CodecSys* sys, std::unique_ptr<pmk::IEngine> e, const pmk::EngineCfg& c2);
bool SameOutput(const CodecSys* sys, const pmk::IEngine& e);

// ---- pictures.cpp: planes: the decoded pictures, conversions in and out
struct Pics {
    Planes pic[2], gen, packTmp, hdrTmp;
    int packW = 0, packH = 0;
    SwsContext *sws = nullptr, *swsOut = nullptr, *swsHdr = nullptr;
    pmk::ToneMapper tm;
    bool toneMap = false, force8 = false;
};
void PicsOpen(CodecSys* sys);
void PicsClose(CodecSys* sys);
bool PicsReady(const CodecSys* sys);
void PicsAlloc(CodecSys* sys);
int PicsBits(const CodecSys* sys, const AVFrame* f);   // the engine's depth for this frame
const Planes& Pic(const CodecSys* sys, int i);
Planes& GenPlanes(CodecSys* sys);
Planes& PackPlanes(CodecSys* sys, int ow, int oh);
void PicsIn(CodecSys* sys, const AVFrame* f, int i);   // a decoded frame into the engine's planes
void CopyOut(const CodecSys* sys, const Planes& src, uint8_t* const dst[], const int ds[]);
void ScaleOut(CodecSys* sys, const Planes& src, uint8_t* const dst[], const int ds[], int ow, int oh);
void PackSemi(const CodecSys* sys, const VIDEOCODEC_PICTURE& picture, const Planes& src, int ow, int oh);
void PackP010(const CodecSys* sys, const VIDEOCODEC_PICTURE& picture, int ow, int oh);

// ---- pace.cpp: the multiplier and the frame time
struct Pace {
    int k = 1;
    int kOpen = 1;   // as decided at the open: a swapped engine is clamped from it (a swap back restores it)
    double frameUs = 0;
};
void PaceOpen(CodecSys* sys);
int PaceK(const CodecSys* sys);
void PaceSet(CodecSys* sys, int k);
void PaceClamp(CodecSys* sys, int maxK);
double PaceFrameUs(const CodecSys* sys);      // 0: unknown
double PaceInterval(const CodecSys* sys);     // ... a film's then
bool PaceFollows(const CodecSys* sys, int64_t pts);   // directly after the last frame

// ---- frame_buffers.cpp (above), the decoder's side
struct Bufs {
    pmk::OutLayout layout;
    std::map<std::pair<uint64_t, uint64_t>, int> imports, hostImports;
    bool zcOff = false, zcNoted = false, poolChecked = false, dmaOk = false, hostOff = false, layoutKnown = false;
    unsigned long long zeroCopied = 0;
};
bool EngineLayout(CodecSys* sys);   // the GPU engine's layout for Kodi's picture (planar, or NV12 / P010 when set up for it)
bool EngineSemi(CodecSys* sys);
const pmk::OutLayout& Layout(const CodecSys* sys);
uint64_t HostAlign(const CodecSys* sys, bool engineLayout);   // host import possible: the buffer's alignment (0: not)
int InPlaceTarget(CodecSys* sys, VIDEOCODEC_PICTURE& picture, uint64_t hostAlign);   // the imported Kodi buffer, or -1
void InPlaceDone(CodecSys* sys);
void InPlaceOff(CodecSys* sys);
unsigned long long InPlaceCount(const CodecSys* sys);
void CheckBufferPool(CodecSys* sys);
bool KeepSysMemIfNeeded(CodecSys* sys, VIDEOCODEC_PICTURE& picture);
void ReleaseImports(CodecSys* sys);

// ---- pushcore_path.cpp (above), the decoder's side
#if defined(_WIN32)
struct Pc {
    std::unique_ptr<pmk::PushcoreRoute> route;
    // AllOut: a picture waiting for pushcore (pc: its ring slice once in; fallback: the decoded frame of its pair)
    struct Pend { pmk::Slot s; int pic = 0; int fallback = -1; int pc = -1; int age = 0; };
    std::deque<Pend> pend;
    int prev = -1;                    // the ring slice of the previous frame (-1: none)
    pmk::PushcoreContentGate gate;    // when the measured class goes to pushcore (win_anime_route.h)
    pm::AnimeKeepUp animeMiss;
    bool reopened = false;            // the one reopen at the drawn verdict was tried (P431; PcContent)
};
void PcOpen(CodecSys* sys);
void PcKeepUpOpen(CodecSys* sys);
pmk::PushcoreRoute* PcRoute(const CodecSys* sys);
bool PcOn(const CodecSys* sys);
void PcFrame(CodecSys* sys, AVFrame* frame, AVFrame* sw);
void PcLast(CodecSys* sys);          // the clip's last frame
void PcContent(CodecSys* sys, int cls, bool cg);
void PcDropWaiting(CodecSys* sys);
void PcFlush(CodecSys* sys);
void PcClose(CodecSys* sys);
#else
inline bool PcOn(const CodecSys*) { return false; }
#endif

// ---- held_frames.cpp: repeats of a drawing (animation on twos, threes, fours)
struct Held { pmk::HeldCadence cad; };
bool DedupWanted(const CodecSys* sys);
bool HeldStep(CodecSys* sys, int64_t pts, bool contiguous, bool pushed);   // the last frame's pictures go out; true: pts repeats it
void HeldDrain(CodecSys* sys);
void HeldReset(CodecSys* sys);
void HeldClose(CodecSys* sys);

// ---- frames.cpp: the way of one picture through the decoder, the frame that waits for its successor, the counters
struct PrevFrame { bool have = false; int slot = 0; int64_t pts = 0; };
struct Frames {
    PrevFrame prev;
    std::deque<Out> queue;
    pm_pacing_run pacing{};   // the pictures handed to Kodi; its add-on interface tells no clock, so the due time is not known
    int64_t asked = 0;        // Kodi's request for the picture on its way out
    unsigned long long generated = 0;
    bool warned = false;
};
const PrevFrame& Prev(const CodecSys* sys);
int NextSlot(const CodecSys* sys);
void PrevSet(CodecSys* sys, int slot, int64_t pts);
void PrevDrop(CodecSys* sys);
int64_t FramePts(const CodecSys* sys, const AVFrame* f);
void Queue(CodecSys* sys, const Out& o);
bool QueueTake(CodecSys* sys, Out& o);
void OnFrame(CodecSys* sys, AVFrame* frame, AVFrame* sw);
bool LastFrame(CodecSys* sys);             // the end: the waiting frame goes out; false: none waits
void FramesGenerated(CodecSys* sys);
bool FramesOut(CodecSys* sys, const pmk::Slot& s);   // a picture went out; true: time for a status line
void FramesCounts(const CodecSys* sys, unsigned long long& out, unsigned long long& generated);
void WarnOnce(CodecSys* sys, const char* fmt, const std::string& err);
void Flush(CodecSys* sys);

// ---- output_stage.cpp: a queued picture into Kodi's frame buffer
VIDEOCODEC_RETVAL Emit(CodecSys* sys, VIDEOCODEC_PICTURE& picture, const Out& q);

struct CodecSys {
    kodi::addon::CInstanceVideoCodec* kodi = nullptr;
    InputSys* in = nullptr;
    Content content;
    Anime anime;
    Dec dec;
    Io io;
    Pics pics;
    Bufs bufs;
    Pace pace;
#if defined(_WIN32)
    Pc pc;
#endif
    Held held;
    Frames frames;
};

} // namespace pmkodi
