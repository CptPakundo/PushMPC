// adapter.h: the Kodi add-on's two instances (the input stream, the decoder), their state and what their files offer.
//
// One struct per subject, and one file per struct: only that file names its members, everybody else calls one of its
// functions (a search for "sys->held." finds held_frames.cpp alone, "in->plan." engine_plan.cpp). The subjects the VLC
// filter has too carry the same names there (routes/vlc/src/adapter.h). Handles that leave their file for calls into the
// engine headers: Eng, PcRoute, AnimeSwitch.
#pragma once
#include "../../../platform/os/win.h"   // before Kodi's headers: they take back the names windows.h makes macros of (CreateDirectory)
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
#include "hls_list.h"
#include "hw_pictures.h"
#include "screen_hdr.h"
#include "tonemap.h"
#include "kodi_engine.h"
#include "../../../engines/gpu/grain_front.h"   // film grain removal in front of an engine
#include "../../../platform/os/status_file.h"
#include "../../../platform/store/settings_watch.h"
#include "../../../logic/measure/pacing.h"    // the one pacing record of every route
#include "../../../logic/picture/out_yuv.h"   // the matrix and range of the pictures handed out
#include "../../../logic/picture/recode.h"
#include "../../../logic/hdr/sdr_to_hdr10.h"
#include "../../../logic/auto/anime_sr.h"   // the anime upscalers: models, costs, Auto's pick
#include "../../../logic/auto/step/playing.h"   // the film that plays: is it late, what gives way, when that comes back
#include "../../../logic/content/content_detect.h"   // what the picture is, interlacing: measured, never from names or flags
#include "../../../engine/include/pushmpc/interlace_verdict.h"   // interlacing and telecine (2:3 pulldown) on the same frames
#include "pushmpc/content_model.h"   // the image model behind it (pmml; not on Android)
#include "win_anime_route.h"   // Auto's anime upscaler: the measured class through its DrawnPolicy; the Windows plan
#include "../../../logic/settings/core_wire.h"   // the add-on's setting ids and saved defaults (kKodi_<field>), FromKodi: a saved code as its row's value
#if defined(_WIN32)
#include "pushcore_route.h"
#endif

#include <algorithm>
#include <atomic>
#include "../../../base/clock.h"   // the one monotonic clock
#include "../../../base/opening.h"   // an engine opened beside the running one
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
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
enum H273 { kBt709 = 1, kBt2020 = 9, kPq = 16, kHlg = 18 };   // code points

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
    bool operator==(const Settings&) const = default;
    static Settings Read();
};
struct InSet { pm::ChangeWatch<Settings> own; std::optional<pm::StoredWatch> stored; bool changed = false; };   // the add-on's own settings, and PushMPC's
void OptionsRead(InputSys* in);
bool OptionsChanged(InputSys* in);   // the user changed one since they were read (it stays true until they are read again)
const Settings& Config(const InputSys* in);

// ---------------------------------------------------------------------------------------------------- the input stream

// ---- container.cpp: Kodi's file layer under FFmpeg's demuxer: packets, seeks, times, chapters, fonts
struct KodiIo {
    kodi::vfs::CFile file;
    const std::atomic<bool>* stop = nullptr;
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
    std::string url;
    bool live = false;          // it runs while it is read: no length and no way back. Kodi is told so, and it stays on its one connection
    AVPacket* held = nullptr;   // read, and handed out after what goes in front of it: a stream change, the video's end
    std::deque<AVPacket*> ahead;   // what a look ahead read (ProbeFrames), in its order: the next ones of the film
    // the main video as far as it is read: its last packet's time (none: not read yet), where its newest picture stands still and where it ends (us), that its end or a pause was told; and the sound track that goes on
    // behind it: where it is, how far it went (us)
    struct Video { int64_t ts = AV_NOPTS_VALUE; double shown = 0, ends = 0; bool over = false, pause = false; int sound = -1; double at = 0, alone = 0; };
    Video video;
    bool failed = false;        // the last read did
    std::atomic<bool> stop{ false };   // the viewer stops it: nothing is waited for any more
};
std::string AddressName(const std::string& url);   // for the log
// opening one (LinkOpen), by its steps:
bool FileReach(InputSys* in, const std::string& url);  //   through Kodi's file layer
std::string FileHead(InputSys* in, size_t bytes);      //   its first ones, which stay the next ones
bool FileDemux(InputSys* in);                          //   taken apart by FFmpeg
bool FileWhole(InputSys* in);                          // ... or not at all: again from its first byte, where there is a way back out of the connection that is open, else out of another
void FileFonts(InputSys* in);   // MKV font attachments to where libass looks for them
void FileClose(InputSys* in);
const std::vector<unsigned int>& FileIds(const InputSys* in);
const AVStream* FileStream(const InputSys* in, int streamid);   // Kodi's id (from 1); nullptr: none
bool FileIsVideo(const InputSys* in, int streamid);             // the main video stream
const AVStream* FileVideo(const InputSys* in);                  // the main video stream (nullptr: none)
void FileEnable(InputSys* in, int streamid, bool enable);
void FileFlush(InputSys* in);
DEMUX_PACKET* FileRead(InputSys* in, kodi::addon::CInstanceInputStream& kodi);
bool FileSeek(InputSys* in, double timeMs, bool backwards, double& startpts);
bool FileLive(const InputSys* in);
int64_t FileDuration(const InputSys* in);   // us; 0 unknown, -1 no file
double FileBits(const InputSys* in);        // the main video's bits per second as H.264 would need them; 0 unknown
int FileChapters(const InputSys* in);
bool FileHasChapter(const InputSys* in, int ch);   // from 1
const char* FileChapterName(const InputSys* in, int ch);
int64_t FileChapterMs(const InputSys* in, int ch);
// a look at the first pictures: decodes the main video from the start while more() and at most `packets` packets, then
// rewinds; false: no decoder
bool ProbeFrames(InputSys* in, int packets, int threads, const std::function<bool()>& more, const std::function<void(const AVFrame*)>& frame);

void FileLeave(InputSys* in);   // what FFmpeg made of it goes, a connection stays

// ---- hls.cpp: an HLS list as the film
struct InList {
    bool is = false;
    std::string url, headers, server;   // behind the server's redirects; as the link names them ("|..."); scheme and host
    std::string whole, text;            // as it came; what FFmpeg reads for it: one quality of it alone
    size_t at = 0;
    std::vector<hls::Quality> best;     // none: the list has one, and does not say which
    size_t now = 0;
    double line = 0; int64_t largest = 0;   // what the line carries (bits a second), by the largest pieces so far
    bool locked = false, large = false; // encrypted; longer than hls::kMost
};
bool ListRead(InputSys* in);            // the open link; false: locked or large
AVIOContext* ListInto(InputSys* in, AVFormatContext* fmt, AVDictionary** options);
bool ListLighter(InputSys* in);         // the line does not carry the quality that was chosen: another is
double ListBits(const InputSys* in);

// ---- link.cpp: who plays it: PushMPC, or Kodi's own player
struct InLink {
    enum class Who { kOurs, kKodi, kAgain } who = Who::kOurs;   // kKodi: Kodi's demuxer reads the bytes from us; kAgain: it is about to play the item anew
    double since = 0;
};
bool LinkOpen(InputSys* in, const std::string& url);
bool LinkOurs(const InputSys* in);
uint32_t LinkCan(const InputSys* in);   // INPUTSTREAM_SUPPORTS_...
DEMUX_PACKET* LinkWaits(InputSys* in, kodi::addon::CInstanceInputStream& kodi);   // kAgain
int LinkRead(InputSys* in, uint8_t* to, unsigned size);   // kKodi, this one and the next two
int64_t LinkSeek(InputSys* in, int64_t to, int whence);
int64_t LinkLength(const InputSys* in);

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
    AVColorRange range = AVCOL_RANGE_UNSPECIFIED;
    std::optional<AVColorTransferCharacteristic> first;   // the first frame's, where it was asked; once a film (InFields)
};
void ColourMeasure(InputSys* in, const AVStream* st, int bits);
AVColorTransferCharacteristic Transfer(const InputSys* in);
int Matrix(const InputSys* in);                 // the film's, H.273's code; Kodi's own where it does not say it
bool Wide(const InputSys* in, int matrix);      // the film's primaries are BT.2020's; where it does not say, by its matrix
double PeakNits(const InputSys* in);
int FileRange(const InputSys* in);    // the main video's: pm::YuvColour::kLimited or kFull
// what Kodi takes a picture of w x h of ours for: the film's own; Kodi 21 hears no word of an add-on's pictures: limited range, and the matrix of a film of that size that names none
pm::YuvColour TakenFor(const InputSys* in, int w, int h);
bool Rewritten(const InputSys* in);   // the film is something else than that: the decoded pictures are written anew (PicsIn), so every picture is what Kodi takes it for
int OutRange(const InputSys* in);     // the pictures'
void ShowHdr10(InputSys* in, const pm::YuvColour& as, double peakNits, double averageNits);   // they are HDR10 made from this ordinary video
// this Kodi takes HDR10 pictures from an add-on: a picture of its interface says its HDR type (Kodi 21's has no such word)
template <class Picture> constexpr bool TakesHdr10() { return requires(Picture p) { p.hdrType; }; }
void ColourInfo(const InputSys* in, bool main, const AVCodecParameters* p, kodi::addon::InputstreamInfo& info);

// ---- interlace.cpp: interlaced and telecine input, measured in the first pictures
struct InFields { std::optional<pushmpc::content::InterlaceMeter::Verdict> is; double fps = 0; };   // measured once a film: a setting does not change them, and a live link would stand while more of it is looked at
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
#if defined(_WIN32)
    bool kodiEnlarges = true;    // Auto leaves enlarging to Kodi's own renderer: its RTX / Intel Video Super Resolution is better than a shader of ours
#else
    bool kodiEnlarges = false;
#endif
    bool notLarger = false;      // Auto's enlarging was left out when the film opened: it stays so while it plays
    pmk::EngineCfg cfg;
    std::unique_ptr<pmk::IEngine> engine;
    pm::live::FileShowing live;   // what plays, for the app and the status text (service.py lays it); pushcore's host tells it itself
};
void PlanDecide(InputSys* in);    // at the open
bool PlanAsked(InputSys* in);     // a film plays with Kodi's decoder, and the user changed a setting
bool PlanLate(InputSys* in);      // ... then: is it ours from the film's next packet on, a key picture
void PlanPrepare(InputSys* in);   // at playback: the engine and its multiplier
void PlanAgain(InputSys* in);     // a second decoder on a stream Kodi was told is HDR10: the first one took the core's route, so it is planned and opened again
void PlanUserSet(InputSys* in);   // a setting the user changed while the film plays: read, planned and opened again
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
// what the app and the status text say of an engine of ours: at the plan and wherever another one takes its place (e null: none runs); and once one of its calls has not come back, with the log's line
void EngineRuns(InputSys* in, const pmk::IEngine* e, int w, int h, int outW, int outH, int k);
pmk::Left EngineLeft(InputSys* in);
void PlanOutput(InputSys* in, int k, int w, int h);       // pushcore's
void LogVideo(const InputSys* in, const AVCodecParameters* p, double hz);
std::string AnimeModelId(int model);                      // pmml's model id (anime_sr.h's table)
std::string PmmlRuntime();

// ---- screen_hdr.cpp: SDR to HDR on our own engines (pushcore's has its own word, InPc): is this film handed out as HDR10, has Kodi switched the screen to it, the way back.
// What Kodi was told decides what goes out, whatever the engine makes: told HDR10, every picture is HDR10 (output_stage.cpp)
struct InScreen {
    pmk::ScreenHdr is;                         // the screen, as asked before the engine opened
    std::optional<pm::hdr::SdrCurve> curve;    // by which the engine shows the film (none: not by our own)
    pm::live::Lack lack;                       // why it is not shown in HDR though it was asked for
    int decoders = 0;                          // of ours, that have this film
    bool plays = false;                        // one had it: Kodi was told its colours
    std::atomic<bool> left{ false };           // the rest of the film goes out as it is
    std::atomic<bool> tell{ false };           // ... which Kodi has still to hear
#if defined(_WIN32)
    bool own = false;                          // the add-on shows a setting of its own for it here (settings.json: Linux alone)
#else
    bool own = true;
#endif
    std::function<pmk::ScreenHdr()> ask;       // the screen, for a plan; a test gives its own
    std::function<int(const pmvs::DrmAt&)> on;   // ... and while HDR goes out: is it on (HdrWatch)
    std::function<void()> rest;                // ... and when it goes out no more: nobody asks (none: nothing runs for on)
    InScreen();
};
void ScreenAsk(InputSys* in);                  // for the engine to open: its cfg
void ScreenTell(InputSys* in);                 // the engine is open: what Kodi is told of its pictures, and the app of HDR that does not run
bool ToldHdr10(const InputSys* in);
bool ToldOrdinary(const InputSys* in);          // ... of ordinary pictures, for a film that plays: no engine makes HDR10 of it any more
void HdrLeave(InputSys* in, const std::string& why, pm::live::Lack lack = {});   // why: for the log; lack: for the app, its row is known here (none: nobody misses it)
bool HdrToTell(InputSys* in);                  // true once: Kodi has to ask for the streams again
bool HdrToldNew(const InputSys* in);           // Kodi makes another decoder only to tell the colours: the one that runs goes on with them (Reconfigure)

// ---- frame_buffers.cpp: Kodi's frame buffers: which kind its renderer shows, the engine writing into them in place
struct InBufs {
    bool dma = false;      // Kodi's dma-buf frame buffers reach a renderer that shows them
    bool force8 = false;   // 10-bit sources as dithered 8-bit (Kodi's GLES renderer without 16-bit textures)
#if PM_KODI22 && defined(_WIN32)
    bool packs10 = true;   // 10-bit pictures the processor writes: P010, what Kodi's DXVA renderer takes with a plain copy
#else
    bool packs10 = false;  // ... planar
#endif
};
void BufsDecide(InputSys* in, int bits);
bool DmaBufs(const InputSys* in);
bool Force8Bit(const InputSys* in);
bool Packs10(const InputSys* in);
bool ShowsTenBit();   // Kodi's renderer takes planar 10 bit pictures (not known: it is taken to)

// ---- pushcore_path.cpp: PushMPC's core through pm_pushcore.dll (Windows)
#if defined(_WIN32)
struct InPc {
    std::string animeModel;   // Auto's anime upscaler on the pushcore route (the plain model; "" none): AnimeAutoSwitch is armed with it where the user's preset takes it
    std::unique_ptr<pmk::PushcoreRoute> route;
};
bool PcPrepare(InputSys* in, const AVStream* st, int bits, double hz, std::string& engWhy);
#endif

struct InputSys {
#if defined(_WIN32)
    InPc pc;
#endif
    Settings settings;
    InSet set;
    InFile file;
    InList list;
    InLink link;
    InBufs bufs;
    InColour colour;                  // the main video's
    std::optional<InColour> shown;    // what Kodi is told in its place, where the pictures handed out have another. It was told: whatever is planned again in the film goes by it
    InFields fields;
    InPlan plan;
    InScreen screen;
    std::atomic<uint64_t> breaks{ 0 };   // the playing speed and the pauses Kodi told of, for the late rule (step/given.h); its player thread posts them
    std::atomic<int> speed{ 1000 };      // Kodi's word for it: 1000 the film's own, 0 a pause; the same thread writes it
};
void PlanSpeed(InputSys* in, int speed);
double PlayingSpeed(const InputSys* in);   // 1: the film's own; 0: a pause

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

// ---- anime_switch.cpp: Auto's anime upscaler: follows the measured class; the late film (step/film.h), for pushcore's pictures too
// an engine opened beside the running one: the first of the models asked for that opened at the same output size (e empty: none, why)
struct AnimeOpened { std::unique_ptr<pmk::IEngine> e; pmk::EngineCfg cfg; std::string why; };
struct Anime {
    pm::Opening<AnimeOpened> opening;
    std::function<void(AnimeOpened)> opened;   // what its end means (AnimeFollow, LateCheck), on the codec's thread
    pm::step::PlayingFilm film;  // whether the film keeps up on the engines route (pushcore's bridge has its own)
    pm::step::Breaks taken;      // what of InputSys.breaks was told on
    pmk::AnimeAutoSwitch sw;     // follows the measured class and its DrawnPolicy
};
void AnimeOpen(CodecSys* sys, bool anew);
void AnimeClose(CodecSys* sys);                   // an engine that still opens beside the running one is dropped
pmk::AnimeAutoSwitch& AnimeSwitch(CodecSys* sys);
void AnimeFollow(CodecSys* sys, int cls, bool cg);
pm::step::PlayingFilm& Plays(CodecSys* sys);
void LateCheck(CodecSys* sys);                    // after each source frame: is the film late, what gives way
void LateWork(CodecSys* sys, double fromS);       // engine work done since then (pm::MonoS)
const char* FilmBroke(CodecSys* sys);             // another playing speed or a pause since it was asked last, in words; null: none

// ---- decoder.cpp: FFmpeg's decoder, the hardware ones behind it, MediaCodec's hardware buffers. Kodi drains it in mid-film too (a stream change, packets that are late, before a
// reset): a drain hands out what is ready and ends nothing, or every picture up to the next key picture would be lost. The film's end is a packet of its own
struct Dec {
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* sw = nullptr;
    AVPacket* pkt = nullptr;
    AVPixelFormat hwFmt = AV_PIX_FMT_NONE;
    bool hw = false;
    bool ended = false;       // the film's end came in (container.cpp VideoWord): the pictures the decoder still had come out, and it takes no packet before a flush
    bool gpuFrames = false;   // frames reach the engine on the GPU (no CPU planes: real pictures come from the engine)
    std::shared_ptr<pmk::HwPictures> pictures;   // ... they come from here, and ctx stays empty
    struct Key { AVCodecParserContext* parser = nullptr; AVCodecContext* ctx = nullptr; int packets = 0; };
    bool pause = false;       // the video pauses: the picture that waits for its successor goes out, the decoder keeps what it has
    // the packets since the last key picture (or a flush), as long as they are few: then the decoder can give everything out in a pause, and is fed them again when the video goes on
    struct Few { std::vector<uint8_t> data; double pts = 0, dts = 0; };
    std::vector<Few> few; bool tooMany = false;
    std::vector<int64_t> twice;   // the times of their pictures, which were shown already
    std::unique_ptr<Key> key;   // begun in the middle of the film: a decoder takes nothing before a key picture
    int packets = 0;
};
bool DecoderOpen(CodecSys* sys, const AVCodecParameters* par);
std::string DecoderName(const CodecSys* sys);
bool HwDecoding(const CodecSys* sys);
bool GpuFrames(const CodecSys* sys);
bool GpuLost(const CodecSys* sys);        // ... and the engine that has them stands: nobody has the film's pictures until the decoder brings planes again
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
    bool realFromEngine = false, test2x = false;
    int w = 0, h = 0, bits = 8, outW = 0, outH = 0;
};
void IoOpen(CodecSys* sys);
void EngineOpen(CodecSys* sys, bool anew = true);   // what the plan opened, handed to the decoder: engine, anime model, multiplier. anew: nothing of what a late film gave up is kept
void EngineAgain(CodecSys* sys);   // ... once more, in the running one's place, when the user changed a setting or HDR has ended
void IoClose(CodecSys* sys);
pmk::IEngine* Eng(const CodecSys* sys);
const pmk::EngineCfg& EngCfg(const CodecSys* sys);
int WorkW(const CodecSys* sys);
int WorkH(const CodecSys* sys);
int WorkBits(const CodecSys* sys);
int WorkBps(const CodecSys* sys);
int OutBits(const CodecSys* sys);   // of the pictures handed out
AVPixelFormat WorkFormat(const CodecSys* sys);
int OutW(const CodecSys* sys);
int OutH(const CodecSys* sys);
bool RealFromEngine(const CodecSys* sys);   // the film's own pictures come out of the engine too: enlarged, as HDR10 or with Colour vision assist
bool Test2x(const CodecSys* sys);
void IoSetup(CodecSys* sys, int w, int h, int bits);   // pictures of this size and depth from here on
void IoFit(CodecSys* sys, int w, int h, int bits);     // ... when they changed
void SwapEngine(CodecSys* sys, std::unique_ptr<pmk::IEngine> e, const pmk::EngineCfg& c2);

// ---- pictures.cpp: planes: the decoded pictures, conversions in and out
struct Pics {
    struct Lent { Planes pic[2], gen, packTmp; };   // what an engine reads and fills: held by it too while one of its calls stands (kodi_engine.h Lends)
    std::shared_ptr<Lent> lent = std::make_shared<Lent>();
    Planes hdrTmp, curveTmp;
    std::optional<pm::hdr::SdrToHdr10> curve;
    struct SeenOver { pmvs::portable::Seeing as; int bits, shift; pmvs::portable::SeenLayer lays; }; std::optional<SeenOver> seen;
    const Planes* curved = nullptr;   // the film's picture that lies in curveTmp with the curve (none: another came since)
    int packW = 0, packH = 0;
    SwsContext *sws = nullptr, *swsOut = nullptr, *swsHdr = nullptr;
    pmk::ToneMapper tm;
    bool toneMap = false, force8 = false;
    struct Anew { pm::YuvColour from, to; int bits; pm::Recode run; }; std::optional<Anew> anew;   // where Rewritten
};
void PicsOpen(CodecSys* sys);
void PicsClose(CodecSys* sys);
bool PicsReady(const CodecSys* sys);
void PicsAlloc(CodecSys* sys);
void PicsLend(CodecSys* sys);                          // to the engine that runs now
void PicsNext(CodecSys* sys);                          // another picture of the film is there
void PicsStood(CodecSys* sys);                         // ... whose call stands and may still write: the planes stay with it, the film goes on in others
int PicsBits(const CodecSys* sys, const AVFrame* f);   // the engine's depth for this frame
const Planes& Pic(const CodecSys* sys, int i);
Planes& GenPlanes(CodecSys* sys);
Planes& PackPlanes(CodecSys* sys, int ow, int oh);
void PicsIn(CodecSys* sys, const AVFrame* f, int i);   // a decoded frame into the engine's planes
void CopyOut(const CodecSys* sys, const Planes& src, uint8_t* const dst[], const int ds[]);
void SeenLay(CodecSys* sys, const pm::vision::PlanesOf<uint8_t>& on, int ow, int oh, int bits, int shift);   // Colour vision assist over a finished picture that its engine has not laid it over
void CurveOut(CodecSys* sys, const Planes& src, uint8_t* const dst[], const int ds[], int ow, int oh);   // ... as HDR10: planar, 10 bit
void ScaleOut(CodecSys* sys, const Planes& src, AVPixelFormat format, uint8_t* const dst[], const int ds[], int ow, int oh);
void PackSemi(const VIDEOCODEC_PICTURE& picture, const Planes& src, int bits, int ow, int oh);   // planes of the picture's size into Kodi's NV12 (8 bits) or P010, wherever its rows lie

// ---- between_films.cpp: the processor's engine, measured while nothing plays (service.py asks for it)
void BetweenStop();                    // a film opens: what is measured ends
void BetweenAsk(const CodecSys* sys);   // an engine closes: a film under Auto says what it ran with, until this version of the engine is measured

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
void PacePair(CodecSys* sys, int64_t pts);    // the portable engines: the count of the pair ending at this picture, before its push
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
    int early = -1;                   // the newest frame's own (real) picture, where pushcore handed it out at once: its place comes with the next frame
    double from = 0;                  // since when we work on the frame that came last, or wait for its pictures (pm::MonoS)
    uint64_t stood = 0;               // real pictures the decoded frame stood in for
    int prev = -1;                    // the ring slice of the previous frame (-1: none)
    bool prevOut = false;             // ... and whether pushcore hands that frame's own picture out: not where it was pushed before every picture came from there
    pmk::PushcoreContentGate gate;    // when the measured class goes to pushcore (win_anime_route.h)
    bool busySaid = false;            // the log has said that pushcore did not take a picture in time
    bool reopened = false;            // the one reopen at the drawn verdict was tried (P431; PcContent)
};
void PcOpen(CodecSys* sys);
pmk::PushcoreRoute* PcRoute(const CodecSys* sys);
bool PcOn(const CodecSys* sys);
void PcLook(CodecSys* sys, double ms);   // what finding out what a picture is took, for pushcore's account
void PcFrame(CodecSys* sys, AVFrame* frame, AVFrame* sw);
void PcLast(CodecSys* sys);          // the clip's last frame
void PcContent(CodecSys* sys, int cls, bool cg);
void PcDropWaiting(CodecSys* sys);
void PcFlush(CodecSys* sys);
void PcClose(CodecSys* sys);
#else
inline bool PcOn(const CodecSys*) { return false; }
inline void PcLook(CodecSys*, double) {}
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
    // film grain removal in front of an engine without its own (pmk::IEngine::Grain): a picture waits here, as the engine takes it, for the one after it
    struct Waiting { std::vector<uint8_t> planes; int64_t pts = 0; };
    pm::grain::Stage<Waiting> grain;
    struct GrainFor { bool on = false, back = false; double strength = 0; int w = 0, h = 0, bits = 0; const void* engine = nullptr; int shownW = 0, shownH = 0; bool cannot = false, hdr = false; bool operator==(const GrainFor&) const = default; } grainFor;   // what it was opened for; engine: where grain goes back, the one it was opened beside, which may put it back itself, over a picture of shownW x shownH; hdr: the pictures are shown so, which takes of the time that is left for it
};
const PrevFrame& Prev(const CodecSys* sys);
int NextSlot(const CodecSys* sys);
bool GrainOn(CodecSys* sys);   // whether each picture waits there for the next one; where it cannot, the log and the app hear why
// film grain put back: the engine hears of the output it makes next; and it is laid over an output's luma where that lies, unless the engine did (IEngine::Laid)
bool GrainInEngine(CodecSys* sys);   // the engine does: the film's own pictures go through it too, so they have the same grain as those between them
void GrainShows(CodecSys* sys, int64_t pts);
void GrainLay(CodecSys* sys, const pm::grain::Shown& luma, int w, int h, const pm::grain::Storage& store, int64_t pts);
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

// ---- screen_hdr.cpp (above), the decoder's side
struct Hdr {
    bool has = false;       // it has the film (InScreen.decoders)
    bool told = false;      // this decoder's pictures are HDR10 for Kodi
    bool turned = false;    // ... no more, and the engine has not followed yet
    pmk::HdrWatch watch;
};
void HdrPlays(CodecSys* sys);             // the decoder takes the film
void HdrOver(CodecSys* sys);              // it gives the film back
void HdrRecoloured(CodecSys* sys);        // Kodi shows the pictures from here on in the colours told last
bool HdrTurned(const CodecSys* sys);      // the engine has to follow (EngineAgain)
bool HdrEnds(CodecSys* sys);              // a changed setting waits: the film is on its way back, or that setting sends it there
bool Hands10(const CodecSys* sys);
void HdrLook(CodecSys* sys);              // with every picture handed out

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
    Hdr hdr;
};

} // namespace pmkodi
