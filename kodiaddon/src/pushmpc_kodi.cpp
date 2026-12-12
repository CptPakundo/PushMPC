// inputstream.pushmpc: PushMPC frame generation inside Kodi's own VideoPlayer (Kodi 21 Omega, 22 Piers).
//
// How Kodi lets an add-on do this (Kodi source, xbmc/cores/VideoPlayer, 21.3-Omega and 22 Piers):
//   - CDVDFactoryInputStream asks every enabled inputstream add-on CInputStreamAddon::Supports(); with no ListItem
//     property it matches the file extension against addon.xml's @extension. So this add-on demuxes normal local files.
//   - A stream reported with INPUTSTREAM_FEATURE_DECODE gets externalInterfaces, and CDVDFactoryCodec::CreateVideoCodec
//     then creates CAddonVideoCodec on *this* add-on (IAddonInstance::CreateInstance on our inputstream instance).
//   - VideoPlayerVideo polls GetPicture until VC_BUFFER, so one packet may yield several pictures; each carries its own
//     pts, and RenderManager picks pictures by pts at the display rate.
// Audio and subtitle streams are reported without DECODE, so Kodi decodes, renders and passes them through as usual.
#include <kodi/AddonBase.h>
#include <kodi/Filesystem.h>
#include <kodi/General.h>
#include <kodi/gui/General.h>   // GetVideoResolution: windowed or full screen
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
#if defined(__ANDROID__) && defined(PM_AHB)
#include "gpu_engine.h"   // the engine type the hardware-buffer importer fills
#endif
#include "tonemap.h"
#include "kodi_engine.h"
#include "../../logic/auto/anime_sr.h"   // the anime upscalers: models, costs, Auto's pick
#include "../../filter/src/PushMpcAnimeKeepUp.h"   // ... whether Auto's pick keeps up here, what runs when not
#include "kodi_platform.h"
#include "../../pushmpc/include/pushmpc/content_detect.h"   // what the picture is, interlacing: measured, never from names or flags
#include "../../pushmpc/include/pushmpc/interlace_verdict.h"   // interlacing and telecine (2:3 pulldown) on the same frames
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
#include "pushmpc/content_model.h"   // the image model behind it (pmml)
#endif
#include "win_anime_route.h"   // Auto's anime upscaler: the measured class through its DrawnPolicy; the Windows plan
#include "../../pushmpc/include/pushmpc/pm_data_root.h"   // the data root from the names table; pm::MlRuntimeDirA
#include "../../logic/settings/core_wire.h"   // the add-on's setting ids and saved defaults (kKodi_<field>), FromKodi: a saved code as its row's value
#if defined(_WIN32)
#include <kodi/gui/General.h>   // GetHWContext: Kodi's own D3D11 device (logged next to pushcore's)
#include "pushcore_route.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <thread>
#if defined(__linux__)
#include <sys/stat.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#endif
#endif
#include <cstdlib>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

extern "C" double pm_display_hz(void);

#ifndef PM_ADDON_VERSION
#define PM_ADDON_VERSION "0.0.0"
#endif
#ifndef PM_KODI22
#define PM_KODI22 0
#endif
// the decoder's interlace flag (a prior only): AVFrame.flags from libavutil 58.7, interlaced_frame before
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
#define PM_INTERLACED(fr) (((fr)->flags & AV_FRAME_FLAG_INTERLACED) != 0)
#else
#define PM_INTERLACED(fr) ((fr)->interlaced_frame != 0)
#endif

namespace {

constexpr double kNoPts = double(STREAM_NOPTS_VALUE);
constexpr AVRational kUs{1, STREAM_TIME_BASE};

template<typename... Args>
void Log(ADDON_LOG level, const char* fmt, Args... args)
{
    kodi::Log(level, (std::string("PushMPC: ") + fmt).c_str(), args...);
}

std::string FfErr(int e)
{
    char b[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, b, sizeof(b));
    return b;
}

// ------------------------------------------------------------------------------------------- settings (add-on UI)
// the row's value of each of the add-on's settings (pm::settings::kKodi_<field>: Kodi id, row, saved default, codes), read once from
// the integer Kodi saved through pm::wire::FromKodi: no Kodi code goes past this reader
namespace ks = pm::settings;
// the row's value of an option word of a Kodi row (kKodiCodes_<field>); a word the Kodi row does not offer does not compile
consteval int Value(const ks::KodiRow& k, const char* w)
{
    int i = 0;
    for (; i < k.nCodes; ++i) { const char *a = k.codes[i].word, *b = w; while (*a && *a == *b) ++a, ++b; if (*a == *b) break; }
    return pm::wire::FromKodi(k, k.codes[i].saved);
}
struct Settings {
    int saved[ks::kCount] = {};
    bool readable = false;   // Kodi answered the read of "enabled"
    Settings() { for (const ks::KodiRow* k : ks::kKodi) saved[k->row] = pm::wire::FromKodi(*k, k->def); }
    int operator[](const ks::KodiRow& k) const { return saved[k.row]; }
    static Settings Read()
    {
        Settings s;
        for (const ks::KodiRow* k : ks::kKodi) if (k != &ks::kKodi_enable)
            s.saved[k->row] = pm::wire::FromKodi(*k, std::string_view(ks::kTable[k->row].ctype) == "bool" ? kodi::addon::GetSettingBoolean(k->id, k->def != 0) : kodi::addon::GetSettingInt(k->id, k->def));
        bool on = ks::kKodi_enable.def != 0;
        s.readable = kodi::addon::CheckSettingBoolean(ks::kKodi_enable.id, on);
        s.saved[ks::kKodi_enable.row] = on && s.readable;   // an unreadable switch is never taken as on
        return s;
    }
};

// ------------------------------------------------------------------------------------- Kodi VFS as an AVIOContext
// (local paths, smb://, nfs://, special:// ... all go through Kodi's own file layer)
struct KodiIo {
    kodi::vfs::CFile file;
    static int Read(void* opaque, uint8_t* buf, int size)
    {
        auto* io = static_cast<KodiIo*>(opaque);
        const ssize_t n = io->file.Read(buf, size_t(size));
        if (n < 0) return AVERROR(EIO);
        return n == 0 ? AVERROR_EOF : int(n);
    }
    static int64_t Seek(void* opaque, int64_t pos, int whence)
    {
        auto* io = static_cast<KodiIo*>(opaque);
        if (whence & AVSEEK_SIZE) return io->file.GetLength();
        whence &= ~AVSEEK_FORCE;
        return io->file.Seek(pos, whence);
    }
};

// does Kodi render with GLES (its GBM and some Wayland builds) rather than desktop GL
bool KodiUsesGles()
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (const char* e = std::getenv("PUSHMPC_KODI_DMABUF")) return e[0] == '1';
    FILE* m = std::fopen("/proc/self/maps", "r");
    if (!m) return false;
    bool gles = false, gl = false;
    char line[512];
    while (std::fgets(line, sizeof(line), m)) {
        if (std::strstr(line, "libGLESv2.so")) gles = true;
        if (std::strstr(line, "libGL.so") || std::strstr(line, "libOpenGL.so") || std::strstr(line, "libGLX.so")) gl = true;
    }
    std::fclose(m);
    return gles && !gl;
#else
    return false;
#endif
}

// codecs Kodi's CAddonVideoCodec::CopyToInitData accepts (else it refuses to open the add-on decoder):
// Kodi 21: h264, vp8, vp9, av1. Kodi 22: + hevc, rawvideo.
bool KodiAcceptsCodecName(AVCodecID id)
{
    switch (id) {
    case AV_CODEC_ID_H264: case AV_CODEC_ID_VP8: case AV_CODEC_ID_VP9: case AV_CODEC_ID_AV1: return true;
#if PM_KODI22
    case AV_CODEC_ID_HEVC: return true;
#endif
    default: return false;
    }
}

// the decoder name Kodi's avcodec_find_decoder_by_name() knows for a codec (descriptor names mostly match)
std::string KodiDecoderName(AVCodecID id)
{
    switch (id) {
    case AV_CODEC_ID_DTS: return "dca";
    case AV_CODEC_ID_HDMV_PGS_SUBTITLE: return "pgssub";
    case AV_CODEC_ID_DVD_SUBTITLE: return "dvdsub";
    case AV_CODEC_ID_DVB_SUBTITLE: return "dvbsub";
    case AV_CODEC_ID_MP3: return "mp3float";
    default: return avcodec_get_name(id);
    }
}

STREAMCODEC_PROFILE AudioProfile(const AVCodecParameters* p)
{
    if (p->codec_id == AV_CODEC_ID_DTS) {
        switch (p->profile) {
        case AV_PROFILE_DTS: return DTSCodecProfile;
        case AV_PROFILE_DTS_ES: return DTSCodecProfileES;
        case AV_PROFILE_DTS_96_24: return DTSCodecProfile9624;
        case AV_PROFILE_DTS_HD_HRA: return DTSCodecProfileHDHRA;
        case AV_PROFILE_DTS_HD_MA: return DTSCodecProfileHDMA;
        case AV_PROFILE_DTS_EXPRESS: return DTSCodecProfileHDExpress;
        default: return CodecProfileUnknown;
        }
    }
    if (p->codec_id == AV_CODEC_ID_AAC) {
        switch (p->profile) {
        case AV_PROFILE_AAC_MAIN: return AACCodecProfileMAIN;
        case AV_PROFILE_AAC_LOW: return AACCodecProfileLOW;
        case AV_PROFILE_AAC_HE: return AACCodecProfileHE;
        case AV_PROFILE_AAC_HE_V2: return AACCodecProfileHEV2;
        default: return CodecProfileUnknown;
        }
    }
    return CodecProfileUnknown;
}

bool IsHdrTransfer(AVColorTransferCharacteristic t) { return t == AVCOL_TRC_SMPTE2084 || t == AVCOL_TRC_ARIB_STD_B67; }

bool HasDolbyVision(const AVStream* st)
{
    const AVCodecParameters* p = st->codecpar;
    if (p->codec_tag == MKTAG('d', 'v', 'h', '1') || p->codec_tag == MKTAG('d', 'v', 'h', 'e')) return true;
    return av_packet_side_data_get(p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF) != nullptr;
}

double StreamFps(const AVStream* st, int& rate, int& scale)
{
    AVRational r = st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0 ? st->avg_frame_rate : st->r_frame_rate;
    if (r.num <= 0 || r.den <= 0) { rate = scale = 0; return 0.0; }
    rate = r.num; scale = r.den;
    return av_q2d(r);
}

// The hardware decoder device, created on a worker thread with a time limit: Kodi also creates add-on decoders on its
// GUI thread (stream-detail probes of HDR files, DVDFileInfo GetDetailsFromFrame), and a D3D11/DXGI device created on
// the thread that owns the window can wait for window messages that thread is not pumping. On timeout: software.
bool CreateHwDevice(AVHWDeviceType type, AVBufferRef*& out)
{
    struct State { std::mutex mu; std::condition_variable cv; bool done = false; AVBufferRef* dev = nullptr; bool abandoned = false; };
    auto st = std::make_shared<State>();
    std::thread([st, type] {
        AVBufferRef* dev = nullptr;
        if (av_hwdevice_ctx_create(&dev, type, nullptr, nullptr, 0) < 0) dev = nullptr;
        std::lock_guard<std::mutex> lk(st->mu);
        if (st->abandoned) { av_buffer_unref(&dev); return; }
        st->dev = dev; st->done = true; st->cv.notify_all();
    }).detach();
    std::unique_lock<std::mutex> lk(st->mu);
    if (!st->cv.wait_for(lk, std::chrono::milliseconds(1500), [&] { return st->done; })) {
        st->abandoned = true;
        Log(ADDON_LOG_WARNING, "hardware decoder device: no answer in 1.5 s, software decoding");
        return false;
    }
    out = st->dev;
    return out != nullptr;
}

class CPushVideoCodec;

// =================================================================================================== the inputstream
class CPushInputStream : public kodi::addon::CInstanceInputStream
{
public:
    explicit CPushInputStream(const kodi::addon::IInstanceInfo& instance) : CInstanceInputStream(instance) {}
    ~CPushInputStream() override { Close(); }

    ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance, KODI_ADDON_INSTANCE_HDL& hdl) override;

    void GetCapabilities(kodi::addon::InputstreamCapabilities& caps) override
    {
        caps.SetMask(INPUTSTREAM_SUPPORTS_IDEMUX | INPUTSTREAM_SUPPORTS_ITIME | INPUTSTREAM_SUPPORTS_SEEK |
                     INPUTSTREAM_SUPPORTS_PAUSE | INPUTSTREAM_SUPPORTS_ICHAPTER);
    }

    bool Open(const kodi::addon::InputstreamProperty& props) override
    {
        m_settings = Settings::Read();
        const std::string url = props.GetURL();
        m_path = url;
        Log(ADDON_LOG_INFO, "%s, Kodi API %s: opening %s", PM_ADDON_VERSION, PM_KODI22 ? "22" : "21", url.c_str());
        // as Kodi's own file input opens files: Kodi's read cache only for network sources. Kodi also opens add-on inputs on its
        // GUI thread (stream-detail probes), where a cached seek can wait on the cache thread for good.
        const bool local = url.find("://") == std::string::npos || url.rfind("file://", 0) == 0 || url.rfind("special://", 0) == 0;
        const unsigned flags = ADDON_READ_TRUNCATED | ADDON_READ_BITRATE | ADDON_READ_CHUNKED | (local ? ADDON_READ_NO_CACHE : ADDON_READ_AUDIO_VIDEO);
        if (!m_io.file.OpenFile(url, flags)) {
            Log(ADDON_LOG_ERROR, "cannot open %s", url.c_str());
            return false;
        }
        constexpr int kIoBuf = 1 << 16;
        auto* buf = static_cast<uint8_t*>(av_malloc(kIoBuf));
        m_avio = avio_alloc_context(buf, kIoBuf, 0, &m_io, &KodiIo::Read, nullptr, &KodiIo::Seek);
        m_fmt = avformat_alloc_context();
        m_fmt->pb = m_avio;
        m_fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
        int r = avformat_open_input(&m_fmt, url.c_str(), nullptr, nullptr);
        if (r < 0) {
            Log(ADDON_LOG_ERROR, "avformat_open_input: %s", FfErr(r).c_str());
            m_fmt = nullptr;
            return false;
        }
        r = avformat_find_stream_info(m_fmt, nullptr);
        if (r < 0) Log(ADDON_LOG_WARNING, "avformat_find_stream_info: %s", FfErr(r).c_str());
        m_startUs = m_fmt->start_time != AV_NOPTS_VALUE ? m_fmt->start_time : 0;
        m_videoIndex = av_find_best_stream(m_fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        for (unsigned i = 0; i < m_fmt->nb_streams; ++i) {
            const AVMediaType t = m_fmt->streams[i]->codecpar->codec_type;
            if (t == AVMEDIA_TYPE_VIDEO || t == AVMEDIA_TYPE_AUDIO || t == AVMEDIA_TYPE_SUBTITLE) m_ids.push_back(i + 1);
            // reported streams start enabled, as with Kodi's own demuxer (stream-detail and thumbnail probes never enable any)
            const bool reported = t == AVMEDIA_TYPE_VIDEO || t == AVMEDIA_TYPE_AUDIO || t == AVMEDIA_TYPE_SUBTITLE;
            m_fmt->streams[i]->discard = reported ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        }
        ExtractFonts();
        DecideVideo();
        return true;
    }

    void Close() override
    {
        if (m_fmt) avformat_close_input(&m_fmt);
        if (m_avio) { av_freep(&m_avio->buffer); avio_context_free(&m_avio); }
        m_io.file.Close();
    }

    bool IsRealTimeStream() override { return false; }

    bool GetStreamIds(std::vector<unsigned int>& ids) override { ids = m_ids; return !ids.empty(); }

    bool GetStream(int streamid, kodi::addon::InputstreamInfo& info) override
    {
        if (!m_fmt || streamid < 1 || unsigned(streamid) > m_fmt->nb_streams) return false;
        const AVStream* st = m_fmt->streams[streamid - 1];
        const AVCodecParameters* p = st->codecpar;
        info.SetPhysicalIndex(unsigned(streamid));
        if (const AVDictionaryEntry* lang = av_dict_get(st->metadata, "language", nullptr, 0)) info.SetLanguage(lang->value);
        if (const AVDictionaryEntry* title = av_dict_get(st->metadata, "title", nullptr, 0)) info.SetName(title->value);
        uint32_t flags = 0;
        if (st->disposition & AV_DISPOSITION_DEFAULT) flags |= INPUTSTREAM_FLAG_DEFAULT;
        if (st->disposition & AV_DISPOSITION_FORCED) flags |= INPUTSTREAM_FLAG_FORCED;
        if (st->disposition & AV_DISPOSITION_HEARING_IMPAIRED) flags |= INPUTSTREAM_FLAG_HEARING_IMPAIRED;
        if (st->disposition & AV_DISPOSITION_VISUAL_IMPAIRED) flags |= INPUTSTREAM_FLAG_VISUAL_IMPAIRED;
        if (st->disposition & AV_DISPOSITION_ORIGINAL) flags |= INPUTSTREAM_FLAG_ORIGINAL;
        if (st->disposition & AV_DISPOSITION_COMMENT) flags |= INPUTSTREAM_FLAG_COMMENT;
        info.SetFlags(flags);
        info.SetCodecFourCC(p->codec_tag);
        info.SetBitRate(uint32_t(p->bit_rate));
        if (p->extradata && p->extradata_size > 0) info.SetExtraData(p->extradata, size_t(p->extradata_size));

        if (p->codec_type == AVMEDIA_TYPE_VIDEO) {
            info.SetStreamType(INPUTSTREAM_TYPE_VIDEO);
            // DECODE (and on Kodi 21 its crypto session) only once VideoPlayer opened the stream: Kodi's thumbnail and
            // stream-detail probes never open streams, so they keep Kodi's own decoder (on Wayland a probe hands an add-on
            // decoder a dma-buf pool with no allocator behind it, which crashes Kodi). Kodi asks for the stream again after
            // OpenStream and takes the new codec, features and crypto session (CDVDDemuxClient::OpenStream, forceInit).
            const bool ours = streamid - 1 == m_videoIndex && m_decode && m_prepared;
            int rate = 0, scale = 0;
            StreamFps(st, rate, scale);
            if (ours) {
                int r2 = 0, s2 = 0;
                pmk::ReportedRate(rate, scale, m_k, r2, s2);
                rate = r2; scale = s2;
                info.SetFeatures(INPUTSTREAM_FEATURE_DECODE);
#if !PM_KODI22
                // Kodi 21 honours INPUTSTREAM_FEATURE_DECODE only inside its crypto-session branch
                // (InputStreamAddon.cpp, 21.3-Omega l.538-551; Kodi 22 moved it out). A crypto session on the video
                // stream is read by nothing but the video decoder, which is ours, and no packet carries crypto info.
                kodi::addon::StreamCryptoSession crypto;
                crypto.SetKeySystem(STREAM_CRYPTO_KEY_SYSTEM_CLEARKEY);
                crypto.SetSessionId("pushmpc");
                crypto.SetFlags(0);
                info.SetCryptoSession(crypto);
#endif
                // Kodi refuses to open an add-on decoder for codecs outside its short list (CopyToInitData); our decoder
                // takes the real codec from the demuxer, so such streams are announced under a name Kodi accepts.
                info.SetCodecName(KodiAcceptsCodecName(p->codec_id) ? KodiDecoderName(p->codec_id) : std::string("vp8"));
                info.SetCodecInternalName(std::string(avcodec_get_name(p->codec_id)) + " (PushMPC)");
                info.SetWidth(uint32_t(m_outW));
                info.SetHeight(uint32_t(m_outH));
            } else {
                info.SetCodecName(KodiDecoderName(p->codec_id));
                info.SetCodecInternalName(avcodec_get_name(p->codec_id));
                info.SetWidth(uint32_t(p->width));
                info.SetHeight(uint32_t(p->height));
            }
            info.SetCodecProfile(CodecProfileUnknown);
            info.SetFpsRate(unsigned(rate));
            info.SetFpsScale(unsigned(scale));
            const AVRational sar = st->sample_aspect_ratio.num ? st->sample_aspect_ratio : p->sample_aspect_ratio;
            if (p->height > 0)
                info.SetAspect(float(double(p->width) / p->height * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0)));
            const bool main = streamid - 1 == m_videoIndex;   // the main stream's colour may come from its first frame
            info.SetColorSpace(static_cast<INPUTSTREAM_COLORSPACE>(main ? m_space : p->color_space));
            info.SetColorRange(static_cast<INPUTSTREAM_COLORRANGE>(p->color_range));
            info.SetColorPrimaries(static_cast<INPUTSTREAM_COLORPRIMARIES>(main ? m_prim : p->color_primaries));
            info.SetColorTransferCharacteristic(static_cast<INPUTSTREAM_COLORTRC>(main ? m_trc : p->color_trc));
            if (main && m_hasMdm && m_mdm.has_primaries) {
                kodi::addon::InputstreamMasteringMetadata md;
                // FFmpeg orders the primaries R, G, B
                md.SetPrimaryR_ChromaticityX(av_q2d(m_mdm.display_primaries[0][0])); md.SetPrimaryR_ChromaticityY(av_q2d(m_mdm.display_primaries[0][1]));
                md.SetPrimaryG_ChromaticityX(av_q2d(m_mdm.display_primaries[1][0])); md.SetPrimaryG_ChromaticityY(av_q2d(m_mdm.display_primaries[1][1]));
                md.SetPrimaryB_ChromaticityX(av_q2d(m_mdm.display_primaries[2][0])); md.SetPrimaryB_ChromaticityY(av_q2d(m_mdm.display_primaries[2][1]));
                md.SetWhitePoint_ChromaticityX(av_q2d(m_mdm.white_point[0])); md.SetWhitePoint_ChromaticityY(av_q2d(m_mdm.white_point[1]));
                if (m_mdm.has_luminance) { md.SetLuminanceMax(av_q2d(m_mdm.max_luminance)); md.SetLuminanceMin(av_q2d(m_mdm.min_luminance)); }
                info.SetMasteringMetadata(md);
            }
            if (main && m_hasCll) {
                kodi::addon::InputstreamContentlightMetadata cl;
                cl.SetMaxCll(m_cll.MaxCLL);
                cl.SetMaxFall(m_cll.MaxFALL);
                info.SetContentLightMetadata(cl);
            }
        } else if (p->codec_type == AVMEDIA_TYPE_AUDIO) {
            info.SetStreamType(INPUTSTREAM_TYPE_AUDIO);
            info.SetCodecName(KodiDecoderName(p->codec_id));
            info.SetCodecInternalName(avcodec_get_name(p->codec_id));
            info.SetCodecProfile(AudioProfile(p));
            info.SetChannels(uint32_t(p->ch_layout.nb_channels));
            info.SetSampleRate(uint32_t(p->sample_rate));
            info.SetBlockAlign(uint32_t(p->block_align));
            info.SetBitsPerSample(uint32_t(p->bits_per_coded_sample ? p->bits_per_coded_sample : p->bits_per_raw_sample));
        } else if (p->codec_type == AVMEDIA_TYPE_SUBTITLE) {
            info.SetStreamType(INPUTSTREAM_TYPE_SUBTITLE);
            info.SetCodecName(KodiDecoderName(p->codec_id));
            info.SetCodecInternalName(avcodec_get_name(p->codec_id));
        } else {
            return false;
        }
        return true;
    }

    void EnableStream(int streamid, bool enable) override
    {
        if (!m_fmt || streamid < 1 || unsigned(streamid) > m_fmt->nb_streams) return;
        m_fmt->streams[streamid - 1]->discard = enable ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    bool OpenStream(int streamid) override
    {
        EnableStream(streamid, true);
        if (streamid - 1 == m_videoIndex) {
            m_playback = true;
            PrepareEngine();   // engine and benchmark only for playback, never in a probe
        }
        return true;
    }
    // VideoPlayer opens the streams it plays; Kodi's thumbnail and stream-detail probes never do
    bool Playback() const { return m_playback; }

    void DemuxReset() override {}
    void DemuxAbort() override {}
    void DemuxFlush() override { if (m_fmt) avformat_flush(m_fmt); }
    void DemuxSetSpeed(int) override {}

    DEMUX_PACKET* DemuxRead() override
    {
        if (!m_fmt) return nullptr;
        AVPacket* pkt = av_packet_alloc();
        for (;;) {
            const int r = av_read_frame(m_fmt, pkt);
            if (r < 0) {
                av_packet_free(&pkt);
                if (r != AVERROR_EOF) Log(ADDON_LOG_WARNING, "av_read_frame: %s", FfErr(r).c_str());
                return nullptr;   // end of stream
            }
            const AVStream* st = m_fmt->streams[pkt->stream_index];
            if (st->discard == AVDISCARD_ALL) { av_packet_unref(pkt); continue; }
            if (m_reads++ == 0) Log(ADDON_LOG_DEBUG, "first packet read");
            DEMUX_PACKET* dp = AllocateDemuxPacket(pkt->size);
            if (!dp) { av_packet_free(&pkt); return nullptr; }
            if (pkt->size) std::memcpy(dp->pData, pkt->data, size_t(pkt->size));
            dp->iSize = pkt->size;
            dp->iStreamId = pkt->stream_index + 1;
            dp->pts = ToUs(pkt->pts, st->time_base);
            dp->dts = ToUs(pkt->dts, st->time_base);
            dp->duration = pkt->duration > 0 ? double(av_rescale_q(pkt->duration, st->time_base, kUs)) : 0.0;
            av_packet_free(&pkt);
            return dp;
        }
    }

    bool DemuxSeekTime(double timeMs, bool backwards, double& startpts) override
    {
        if (!m_fmt) return false;
        Log(ADDON_LOG_DEBUG, "seek to %.0f ms", timeMs);
        // Kodi calls the seek with no startpts (CDVDDemuxClient::SeekTime from DVDFileInfo's stream-detail and thumbnail
        // probes passes nullptr) and the dev kit binds *nullptr to this reference: never write through it then. The
        // check lives in another translation unit so the compiler cannot assume a reference is never null.
        double* const out = pmk::NonNull(&startpts) ? &startpts : nullptr;
        if (timeMs <= 0 && m_reads == 0) { if (out) *out = 0; return true; }   // nothing read yet: already at the start
        const int64_t target = int64_t(timeMs * 1000.0) + m_startUs;
        const int r = av_seek_frame(m_fmt, -1, target, backwards ? AVSEEK_FLAG_BACKWARD : 0);
        if (r < 0) {
            Log(ADDON_LOG_WARNING, "seek to %.0f ms: %s", timeMs, FfErr(r).c_str());
            return false;
        }
        Log(ADDON_LOG_DEBUG, "seek done");
        if (out) *out = timeMs * 1000.0;
        return true;
    }

    bool GetTimes(kodi::addon::InputstreamTimes& times) override
    {
        if (!m_fmt) return false;
        times.SetStartTime(0);
        times.SetPtsStart(0);
        times.SetPtsBegin(0);
        times.SetPtsEnd(m_fmt->duration > 0 ? double(m_fmt->duration) : 0.0);
        return true;
    }
    int GetTotalTime() override { return m_fmt && m_fmt->duration > 0 ? int(m_fmt->duration / 1000) : -1; }

    // chapters are 1-based in Kodi's API; positions in milliseconds
    int GetChapterCount() override { return m_fmt ? int(m_fmt->nb_chapters) : 0; }
    int GetChapter() override { return -1; }   // VideoPlayer computes the current chapter from the play position
    const char* GetChapterName(int ch) override
    {
        if (!m_fmt || ch < 1 || unsigned(ch) > m_fmt->nb_chapters) return nullptr;
        const AVDictionaryEntry* t = av_dict_get(m_fmt->chapters[ch - 1]->metadata, "title", nullptr, 0);
        return t ? t->value : nullptr;
    }
    int64_t GetChapterPos(int ch) override
    {
        if (!m_fmt || ch < 1 || unsigned(ch) > m_fmt->nb_chapters) return 0;
        const AVChapter* c = m_fmt->chapters[ch - 1];
        return (av_rescale_q(c->start, c->time_base, kUs) - m_startUs) / 1000;
    }
    bool SeekChapter(int ch) override
    {
        if (!m_fmt || ch < 1 || unsigned(ch) > m_fmt->nb_chapters) return false;
        double start = 0;
        return DemuxSeekTime(double(GetChapterPos(ch)), true, start);   // a real variable: no null-reference case here
    }

    // for the videocodec instance (same process, same add-on)
    const AVCodecParameters* VideoPar() const { return m_fmt && m_videoIndex >= 0 ? m_fmt->streams[m_videoIndex]->codecpar : nullptr; }
    double VideoFrameUs() const { return m_fps > 0 ? 1e6 / m_fps : 0.0; }
    int K() const { return m_k; }
    const Settings& Config() const { return m_settings; }
    const pmk::EngineCfg& EngineConfig() const { return m_engineCfg; }
    bool ToneMap() const { return m_toneMap; }
    bool ToneMapPq() const { return m_trc == AVCOL_TRC_SMPTE2084; }
    double PeakNits() const { return m_hasMdm && m_mdm.has_luminance ? av_q2d(m_mdm.max_luminance) : 0.0; }
    // the engine opened (and calibrated) for Auto, handed over to the decoder once
    std::unique_ptr<pmk::IEngine> TakeEngine() { return std::move(m_engine); }
    int OutWidth() const { return m_outW; }
    int OutHeight() const { return m_outH; }
    bool DmaBufs() const { return m_dma; }
    bool Force8Bit() const { return m_force8; }
#if defined(_WIN32)
    // pushcore (Windows), opened for this stream, handed over to the decoder once
    std::unique_ptr<pmk::PushcoreRoute> TakePushcore() { return std::move(m_pc); }
    // Auto's anime upscaler on the pushcore route: the plain model AnimeAutoSwitch is armed with ("" none)
    const std::string& PcAnimeModel() const { return m_pcAnimeModel; }
#endif

    // Kodi tells the add-on the screen size before Open (CInputStreamAddon::DetectScreenResolution)
    void SetVideoResolution(unsigned int width, unsigned int height) override { m_screenW = int(width); m_screenH = int(height); }
    void SetVideoResolution(unsigned int width, unsigned int height, unsigned int, unsigned int) override
    {
        m_screenW = int(width); m_screenH = int(height);
    }

private:
    double ToUs(int64_t ts, AVRational tb) const
    {
        if (ts == AV_NOPTS_VALUE) return kNoPts;
        return double(av_rescale_q(ts, tb, kUs) - m_startUs);
    }

    // the upscaler and output size: Auto = NIS to the screen on the GPU engine, except on Windows, where Kodi's DXVA
    // renderer can run RTX / Intel Video Super Resolution on the add-on's pictures (better than any shader upscaler)
    // Kodi full screen (Auto: no window composition per shown frame), on every platform: Kodi's own rendering resolution
    // (kodi::gui::GetVideoResolution) is RES_WINDOW (15) in windowed mode, RES_DESKTOP (16) and up full screen
    static constexpr int kKodiResWindow = 15;
    static int KodiFullscreen() { const int r = kodi::gui::GetVideoResolution(); return r < 0 ? -1 : r != kKodiResWindow ? 1 : 0; }
    void DecideUpscale(const AVStream* st, pmk::EngineCfg& c, std::string& why) const
    {
        const AVCodecParameters* p = st->codecpar;
        int mode = m_settings[ks::kKodi_kodiUpscale];   // the upscale row's value (Value: by its word)
        // the anime upscaler (pmml: ArtCNN / CuNNy / AnimeSR, Setup's anime models): asked for (Anime), or Auto once the decoder
        // MEASURES drawn animation (ContentDetect and its DrawnPolicy; prepared here as animeAutoModel, switched by the decoder) when the
        // picture is enlarged; the engine then runs at its output size (anime_sr_engine.h)
        const bool autoAnime = mode == Value(ks::kKodi_kodiUpscale, "Auto");
        std::string hdrNote;
        if (mode == Value(ks::kKodi_kodiUpscale, "Anime") || autoAnime) {
            const std::string rt = PmmlRuntime();
            const AVCodecParameters* q = st->codecpar;
            const bool bigger = m_screenW > q->width * 11 / 10 || m_screenH > q->height * 11 / 10;
            // Auto on HDR: the add-on's engines feed the model the decoded planes (PQ / HLG code values, not the SDR
            // pictures it is trained on): left out there (content_detect.h AutoAnimeSrTakesTransfer)
            const int tr = m_trc == AVCOL_TRC_SMPTE2084 ? 16 : m_trc == AVCOL_TRC_ARIB_STD_B67 ? 18 : 1;
            const bool hdrOut = autoAnime && !pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::CodedPlanes, tr);
            if (hdrOut && !rt.empty()) hdrNote = "; no anime upscaler on an HDR source here (it would see PQ / HLG code values)";
            if (!rt.empty() && bigger && q->height <= 1080 && !hdrOut) {
                // pinned (Anime) with no model inside the share: the lightest one, over the budget (pinned values win)
                const auto pick = pm::PickAnimeSrOrLightest(unsigned(q->width), unsigned(q->height), unsigned(std::max(m_screenW, q->width)), unsigned(std::max(m_screenH, q->height)),
                                                            m_fps > 0 ? m_fps : 23.976, false, 1.0, nullptr, -1, mode == Value(ks::kKodi_kodiUpscale, "Anime"));
#if defined(_WIN32)
                // Windows: in the add-on, the anime upscaler would turn Kodi's Video Super Resolution off for the whole
                // stream (win_anime_route.h); this route (no pushcore) keeps Kodi's scaler, the anime upscaler is a setting
                if (pick.model >= 0 && autoAnime) {
                    pmk::WinAnimeIn wi;
                    wi.srcW = q->width; wi.srcH = q->height; wi.screenW = m_screenW; wi.screenH = m_screenH;
                    wi.autoModel = AnimeModelId(pick.model);
                    why = pmk::PlanWindowsAnime(wi).why;
                    mode = 0;
                } else
#endif
                if (pick.model >= 0 && autoAnime) {
                    // Auto: prepared only; the plain route below runs until the picture is measured as drawn (always a
                    // plain model here: the decoder's AnimeAutoSwitch picks a variant only where the DrawnPolicy allows it)
                    c.animeAutoModel = pmk::AnimeModelPlain(AnimeModelId(pick.model));
                    c.pmmlRuntime = rt;
                    const AVRational sar0 = st->sample_aspect_ratio.num ? st->sample_aspect_ratio : q->sample_aspect_ratio;
                    const double dar0 = double(q->width) / q->height * (sar0.num > 0 && sar0.den > 0 ? av_q2d(sar0) : 1.0);
                    int ow = m_screenW, oh = int(std::lround(m_screenW / dar0));
                    if (oh > m_screenH) { oh = m_screenH; ow = int(std::lround(m_screenH * dar0)); }
                    c.animeAutoOutW = ow & ~1; c.animeAutoOutH = oh & ~1;
                    // the plain route upscales to that same size from the start (NIS), so switching the anime model on or off
                    // later never changes the decoder's output size (AnimeAutoConfig)
                    if (m_screenW > 0) mode = Value(ks::kKodi_kodiUpscale, "NIS");
                    why = "upscaling: NIS to the screen; the anime upscaler takes over once the picture is measured as drawn animation";
                } else if (pick.model >= 0) {
                    const std::wstring id = pm::AnimeSrModel(pick.model).id;
                    c.animeModel.assign(id.begin(), id.end());
                    c.pmmlRuntime = rt;
                    why = "upscaling: anime upscaler " + std::string(pick.note.begin(), pick.note.end()) + (mode == Value(ks::kKodi_kodiUpscale, "Anime") ? " (your setting)" : " (Auto, animation)");
                    if (m_screenW > 0) { mode = Value(ks::kKodi_kodiUpscale, "NIS"); }   // NIS from its output to the screen when that is still larger
                }
            } else if (mode == Value(ks::kKodi_kodiUpscale, "Anime")) {
                why = rt.empty() ? "upscaling: anime upscaler: pmml's runtime with the anime models is not installed" : "upscaling: anime upscaler: the picture is not enlarged";
                mode = Value(ks::kKodi_kodiUpscale, "Auto");
            }
            if (mode == Value(ks::kKodi_kodiUpscale, "Anime")) mode = Value(ks::kKodi_kodiUpscale, "Auto");
        }
#if defined(_WIN32)
        if (mode == Value(ks::kKodi_kodiUpscale, "Auto")) { if (why.empty()) why = "upscaling: Kodi's video scaler (Windows: RTX / Intel Video Super Resolution when enabled in Kodi)" + hdrNote; return; }
#endif
        if (mode == Value(ks::kKodi_kodiUpscale, "Auto")) mode = Value(ks::kKodi_kodiUpscale, "NIS");
        if (mode == Value(ks::kKodi_kodiUpscale, "Kodi") || mode == Value(ks::kKodi_kodiUpscale, "X2")) { why = mode == Value(ks::kKodi_kodiUpscale, "Kodi") ? "upscaling: Kodi's video scaler (your setting)" : "upscaling: x2 in the add-on (test)"; return; }
        if (m_screenW <= 0 || m_screenH <= 0) { why = "upscaling: screen size unknown: Kodi's video scaler"; return; }
        const AVRational sar = st->sample_aspect_ratio.num ? st->sample_aspect_ratio : p->sample_aspect_ratio;
        const double dar = double(p->width) / p->height * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0);
        int ow = m_screenW, oh = int(std::lround(m_screenW / dar));
        if (oh > m_screenH) { oh = m_screenH; ow = int(std::lround(m_screenH * dar)); }
        ow &= ~1; oh &= ~1;
        if (ow <= p->width * 11 / 10 && oh <= p->height * 11 / 10) { why = "upscaling: the screen is not larger than the video: none"; return; }
        c.upscaler = mode == Value(ks::kKodi_kodiUpscale, "FSR") ? 2 : 1;
        // square pixels at the output: the upscaler also undoes anamorphic storage
        c.outWidth = ow; c.outHeight = oh;
        why = std::string("upscaling: ") + (mode == Value(ks::kKodi_kodiUpscale, "FSR") ? "FSR1" : "NIS") + " to " + std::to_string(ow) + "x" + std::to_string(oh) +
              (m_settings[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "Auto") ? " (Auto)" : " (your setting)") + hdrNote;
    }

    // pmml's model id of an anime upscaler (anime_sr.h's table)
    static std::string AnimeModelId(int model)
    {
        const std::wstring id = pm::AnimeSrModel(model).id;
        return std::string(id.begin(), id.end());
    }

    // pmml's runtime with the anime models: pm::MlRuntimeFolder's one order (no settings reader here: off Windows no stored rank)
    static std::string PmmlRuntime() { return pm::MlRuntimeDirA(pm::AnimeSrMarks()); }

    // MKV font attachments, as Kodi's own demuxer handles them (DVDDemuxFFmpeg.cpp, AVMEDIA_TYPE_ATTACHMENT): written to
    // special://temp/fonts/, the folder libass loads when Kodi opens the subtitle stream, so styled subtitles keep their fonts
    void ExtractFonts()
    {
        static const char* kFontTypes[] = {"application/x-truetype-font", "application/vnd.ms-opentype", "application/x-font-ttf",
                                           "application/x-font", "application/font-sfnt", "font/collection", "font/otf", "font/sfnt", "font/ttf"};
        const std::string dir = "special://temp/fonts/";
        int written = 0;
        for (unsigned i = 0; i < m_fmt->nb_streams; ++i) {
            const AVStream* st = m_fmt->streams[i];
            if (st->codecpar->codec_type != AVMEDIA_TYPE_ATTACHMENT || !st->codecpar->extradata || st->codecpar->extradata_size <= 0) continue;
            const AVDictionaryEntry* mime = av_dict_get(st->metadata, "mimetype", nullptr, 0);
            bool font = st->codecpar->codec_id == AV_CODEC_ID_TTF || st->codecpar->codec_id == AV_CODEC_ID_OTF;
            for (const char* t : kFontTypes) if (mime && std::strcmp(mime->value, t) == 0) font = true;
            const AVDictionaryEntry* name = av_dict_get(st->metadata, "filename", nullptr, 0);
            if (!font || !name || !*name->value) continue;
            std::string fn = name->value;
            for (char& ch : fn) if (std::strchr("/\\:*?\"<>|", ch)) ch = '_';   // a legal file name, as Kodi makes it
            if (written == 0) kodi::vfs::CreateDirectory(dir);
            kodi::vfs::CFile out;
            if (out.OpenFileForWrite(dir + fn, true)) {
                if (out.Write(st->codecpar->extradata, size_t(st->codecpar->extradata_size)) == st->codecpar->extradata_size) ++written;
                out.Close();
            }
        }
        if (written) Log(ADDON_LOG_INFO, "fonts: %d attachment(s) written for the subtitles", written);
    }

    // the transfer of the first decoded frame, for files whose container does not say (the codec's own VUI may):
    // reads from the start and seeks back
    AVColorTransferCharacteristic ProbeTransfer()
    {
        AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;
        AVStream* st = m_fmt->streams[m_videoIndex];
        const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!dec) return trc;
        AVCodecContext* ctx = avcodec_alloc_context3(dec);
        avcodec_parameters_to_context(ctx, st->codecpar);
        ctx->thread_count = 1;
        AVPacket* pkt = av_packet_alloc();
        AVFrame* frm = av_frame_alloc();
        const AVDiscard saved = st->discard;
        st->discard = AVDISCARD_DEFAULT;
        if (avcodec_open2(ctx, dec, nullptr) >= 0) {
            for (int n = 0; n < 200 && trc == AVCOL_TRC_UNSPECIFIED; ++n) {
                if (av_read_frame(m_fmt, pkt) < 0) break;
                if (pkt->stream_index == m_videoIndex && avcodec_send_packet(ctx, pkt) >= 0)
                    while (avcodec_receive_frame(ctx, frm) >= 0) {
                        trc = frm->color_trc;
                        m_prim = frm->color_primaries; m_space = frm->colorspace;
                        if (const AVFrameSideData* sd = av_frame_get_side_data(frm, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA)) {
                            if (!m_hasMdm) { m_mdm = *reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data); m_hasMdm = true; m_mdmFromFrame = true; }
                        }
                        if (const AVFrameSideData* sd = av_frame_get_side_data(frm, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL)) {
                            if (!m_hasCll) { m_cll = *reinterpret_cast<const AVContentLightMetadata*>(sd->data); m_hasCll = true; }
                        }
                        if (trc == AVCOL_TRC_UNSPECIFIED) trc = AVCOL_TRC_RESERVED0;   // decoded, and really unspecified
                        av_frame_unref(frm);
                    }
                av_packet_unref(pkt);
            }
        }
        if (trc == AVCOL_TRC_RESERVED0) trc = AVCOL_TRC_UNSPECIFIED;
        st->discard = saved;
        av_seek_frame(m_fmt, -1, m_fmt->start_time != AV_NOPTS_VALUE ? m_fmt->start_time : 0, AVSEEK_FLAG_BACKWARD);
        avformat_flush(m_fmt);
        av_frame_free(&frm);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        return trc;
    }

    // Interlacing from the picture (the stream's field_order is a prior that says "look", never the verdict: encoders flag
    // progressive pictures as interlaced, RC1 F6): up to maxPackets decoded from the start, CombMeter on native luma;
    // a still start that shows no motion counts as progressive. The 2:3 pulldown cadence on the same frames
    // (interlace_verdict.h): telecined film combs 2 of 5 frames, which the combing alone calls progressive. The demuxer is
    // rewound afterwards, as ProbeTransfer does.
    pushmpc::content::InterlaceMeter::Verdict ProbeCombing(int maxPackets)
    {
        using pushmpc::content::InterlaceMeter;
        InterlaceMeter comb;
        pushmpc::content::IntervalMeter iv;   // the frame interval from the decoded timestamps (a "29.97" tag on a 24p body)
        AVStream* st = m_fmt->streams[m_videoIndex];
        const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!dec) return InterlaceMeter::kMeasuring;
        AVCodecContext* ctx = avcodec_alloc_context3(dec);
        avcodec_parameters_to_context(ctx, st->codecpar);
        ctx->thread_count = 0;
        AVPacket* pkt = av_packet_alloc();
        AVFrame* frm = av_frame_alloc();
        const AVDiscard saved = st->discard;
        st->discard = AVDISCARD_DEFAULT;
        if (avcodec_open2(ctx, dec, nullptr) >= 0) {
            for (int n = 0; n < maxPackets && comb.verdict() == InterlaceMeter::kMeasuring; ++n) {
                if (av_read_frame(m_fmt, pkt) < 0) break;
                if (pkt->stream_index == m_videoIndex && avcodec_send_packet(ctx, pkt) >= 0)
                    while (avcodec_receive_frame(ctx, frm) >= 0) {
                        if (frm->best_effort_timestamp != AV_NOPTS_VALUE) iv.Push(double(frm->best_effort_timestamp) * av_q2d(st->time_base), false);
                        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(frm->format));
                        if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL) && frm->data[0]) {
                            // the meters' flag (it only breaks the tie on line-doubled frames): +1 the frame says interlaced,
                            // 0 the stream states progressive (field_order), -1 otherwise (a missing flag is a default)
                            const int flag = PM_INTERLACED(frm) ? 1 : st->codecpar->field_order == AV_FIELD_PROGRESSIVE ? 0 : -1;
                            if (d->comp[0].depth > 8) comb.Push(reinterpret_cast<const uint16_t*>(frm->data[0]), ptrdiff_t(frm->linesize[0] / 2), frm->width, frm->height, d->comp[0].depth - 8, flag);
                            else comb.Push(static_cast<const uint8_t*>(frm->data[0]), ptrdiff_t(frm->linesize[0]), frm->width, frm->height, 0, flag);
                        }
                        av_frame_unref(frm);
                    }
                av_packet_unref(pkt);
            }
        }
        st->discard = saved;
        av_seek_frame(m_fmt, -1, m_fmt->start_time != AV_NOPTS_VALUE ? m_fmt->start_time : 0, AVSEEK_FLAG_BACKWARD);
        avformat_flush(m_fmt);
        m_probeFps = iv.fps();
        comb.Finish();
        Log(ADDON_LOG_INFO, "interlacing measured: %d of %d moving frames combed (field order: top first on %d, bottom first on %d of %d judged frames) -> %s%s (field_order flag %d, a prior)",
            comb.combed(), comb.measured(), comb.comb().topFirst(), comb.comb().bottomFirst(), comb.comb().parityMeasured(),
            pushmpc::content::InterlaceVerdictName(comb.verdict()),
            !comb.still() ? "" : comb.doubledAmbiguous() ? " (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
                                                         : " (too little motion to tell: treated as progressive)",
            int(st->codecpar->field_order));
        av_frame_free(&frm);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        return comb.verdict();
    }

    // does PushMPC decode the main video stream, and at which multiplier
    void DecideVideo()
    {
        m_decode = false;
        m_k = 1;
        if (m_videoIndex < 0) return;
        const AVStream* st = m_fmt->streams[m_videoIndex];
        const AVCodecParameters* p = st->codecpar;
        int rate = 0, scale = 0;
        m_fps = StreamFps(st, rate, scale);
        std::string why;
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(p->format));
        const int bits = d ? d->comp[0].depth : 8;
        AVColorTransferCharacteristic trc = p->color_trc;
        if (const AVPacketSideData* sd = av_packet_side_data_get(p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_MASTERING_DISPLAY_METADATA)) {
            m_mdm = *reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data); m_hasMdm = true;
        }
        if (const AVPacketSideData* sd = av_packet_side_data_get(p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_CONTENT_LIGHT_LEVEL)) {
            m_cll = *reinterpret_cast<const AVContentLightMetadata*>(sd->data); m_hasCll = true;
        }
        // the first frame tells what the container does not: the transfer, and for HDR the mastering display / light level
        if (m_settings[ks::kKodi_enable] && bits > 8 && (trc == AVCOL_TRC_UNSPECIFIED || (IsHdrTransfer(trc) && (!m_hasMdm || !m_hasCll)))) {
            const AVColorTransferCharacteristic probed = ProbeTransfer();
            if (trc == AVCOL_TRC_UNSPECIFIED) trc = probed;
        }
        m_trc = trc;
        if (m_prim == AVCOL_PRI_UNSPECIFIED) m_prim = p->color_primaries;
        if (m_space == AVCOL_SPC_UNSPECIFIED) m_space = p->color_space;
        if (m_hasMdm || m_hasCll)
            Log(ADDON_LOG_INFO, "hdr metadata: mastering %s (max %.1f, min %.4f cd/m2)%s, MaxCLL %u, MaxFALL %u", m_hasMdm ? "yes" : "no",
                m_hasMdm && m_mdm.has_luminance ? av_q2d(m_mdm.max_luminance) : 0.0, m_hasMdm && m_mdm.has_luminance ? av_q2d(m_mdm.min_luminance) : 0.0,
                m_mdmFromFrame ? " from the first frame" : "", m_hasCll ? m_cll.MaxCLL : 0u, m_hasCll ? m_cll.MaxFALL : 0u);
        Log(ADDON_LOG_INFO, "colour: %s, %s, %s, %s range%s", av_color_transfer_name(trc), av_color_primaries_name(m_prim),
            av_color_space_name(m_space), av_color_range_name(p->color_range), trc != p->color_trc ? " (transfer from the first frame)" : "");
        if (!m_settings[ks::kKodi_enable]) why = m_settings.readable ? "off in the add-on settings" : "Kodi could not read the add-on settings";
        else if (!avcodec_find_decoder(p->codec_id)) why = std::string("no decoder for ") + avcodec_get_name(p->codec_id);
        else if (HasDolbyVision(st)) why = "Dolby Vision: Kodi's own decoder keeps it";
        else if (IsHdrTransfer(trc) && PM_KODI22 && !m_settings[ks::kKodi_kodiHdr]) why = "HDR is off in the add-on settings";
        else if (IsHdrTransfer(trc) && !PM_KODI22 && !m_settings[ks::kKodi_kodiHdr21Sdr])
            why = "HDR: Kodi 21 cannot take HDR pictures from an add-on (frame generation in SDR is an add-on setting)";
        // every stream is measured; a stream flagged progressive gets a shorter look (the flag is only a prior)
        else if (const auto il = ProbeCombing(p->field_order == AV_FIELD_PROGRESSIVE ? pushmpc::content::CombMeter::kProbeFlagged : pushmpc::content::CombMeter::kProbe);
                 il == pushmpc::content::InterlaceMeter::kInterlaced || il == pushmpc::content::InterlaceMeter::kTelecine)
            why = il == pushmpc::content::InterlaceMeter::kTelecine ? "film in a TV signal (2:3 pulldown measured): Kodi plays it as it does without PushMPC"
                                                                    : "interlaced (field combing measured): Kodi deinterlaces it";
        else if (p->width < 16 || p->height < 16) why = "picture too small";
        // the frame rate the decoded timestamps show wins over the container's tag (measured while probing above)
        if (why.empty() && m_probeFps > 1.0 && (m_fps <= 0 || std::fabs(m_probeFps - m_fps) / m_probeFps > 0.05)) {
            Log(ADDON_LOG_INFO, "frame rate measured from the timestamps: %.3f fps (the stream says %.3f)", m_probeFps, m_fps);
            m_fps = m_probeFps;
        }
        // its own check: chained onto the frame-rate branch, a >10-bit stream with a measured rate skipped the refusal
        if (why.empty() && bits > 10) why = "more than 10 bits per sample";
        if (!why.empty()) {
            Log(ADDON_LOG_INFO, "video stays with Kodi's decoder: %s", why.c_str());
            return;
        }
        m_decode = true;
        m_toneMap = !PM_KODI22 && IsHdrTransfer(trc);   // only reached with the setting on
        if (m_toneMap) Log(ADDON_LOG_INFO, "HDR on Kodi 21: tone-mapped to SDR BT.709 for frame generation (add-on setting)");
        m_bits = bits;
        m_outW = p->width; m_outH = p->height;
    }

    // Which frame buffers Kodi's renderer shows (Linux): dma-bufs only when Kodi can allocate them, its DRM-PRIME
    // renderer is on (videoplayer.useprimedecoder, useprimerenderer = EGL) and the GPU's EGL imports the format
    // (8-bit I420 as DRM YUV420, 10-bit as P010); else system memory. Planar 10-bit in system memory needs 16-bit
    // textures in Kodi's GLES renderer (GL_EXT_texture_norm16); without them the pictures are dithered to 8 bits.
    void DecideFrameBuffers(int bits)
    {
        m_dma = false;
        m_force8 = false;
#if defined(__linux__) && !defined(__ANDROID__)
        if (!KodiUsesGles()) {
            Log(ADDON_LOG_INFO, "frame buffers: system memory (Kodi renders with desktop GL)");
            return;
        }
        const bool ten = bits > 8 && !m_toneMap;
        const bool gbm = !std::getenv("WAYLAND_DISPLAY") && !std::getenv("DISPLAY");
        std::string alloc, prime, fmt = "not checked";
        const bool hasAlloc = pmk::KodiHasDmaAllocator(gbm, alloc);
        const bool primeOn = pmk::KodiPrimeRendererOn(kodi::vfs::TranslateSpecialProtocol("special://profile/guisettings.xml"), prime);
        bool fmtOk = false;
        if (hasAlloc && primeOn && (!ten || PM_KODI22)) {   // Kodi 21 has no P010 frame format
            const pmk::EglCaps& caps = pmk::QueryEglCaps();
            const uint32_t fourcc = ten ? pmk::kDrmP010 : pmk::kDrmYuv420;
            fmtOk = caps.formatsKnown && caps.formats.count(fourcc) > 0;
            fmt = std::string(ten ? "P010 " : "YUV420 ") + (!caps.queried ? "unknown (" + caps.how + ")"
                                                         : !caps.formatsKnown ? "unknown (no dma-buf format query, " + caps.how + ")"
                                                         : fmtOk ? "imported (" + caps.how + ")" : "not imported (" + caps.how + ")");
        }
        if (const char* e = std::getenv("PUSHMPC_KODI_DMABUF")) fmtOk = fmtOk || e[0] == '1';   // tests: trust the format
        m_dma = hasAlloc && primeOn && fmtOk;
        Log(ADDON_LOG_INFO, "frame buffers: %s (allocator %s; %s; EGL %s)", m_dma ? (ten ? "dma-buf, P010" : "dma-buf") : "system memory",
            alloc.c_str(), prime.c_str(), fmt.c_str());
        if (ten && !m_dma) {
            const pmk::EglCaps& caps = pmk::QueryEglCaps();
            m_force8 = caps.norm16 == 0 && !std::getenv("PUSHMPC_KODI_NORM16");
            Log(ADDON_LOG_INFO, "10-bit pictures: %s", m_force8 ? "dithered to 8 bits (Kodi's GLES renderer has no 16-bit textures here)"
                                                       : caps.norm16 > 0 ? "planar 10-bit (16-bit textures in Kodi's GLES renderer)"
                                                                         : "planar 10-bit (16-bit texture support not known)");
        }
#else
        (void)bits;
#endif
    }

    // VideoPlayer opened the main video stream: Kodi's frame-buffer path, the engine and its multiplier
    void PrepareEngine()
    {
        if (m_prepared || !m_decode || m_videoIndex < 0) return;
        m_prepared = true;
        const AVStream* st = m_fmt->streams[m_videoIndex];
        const AVCodecParameters* p = st->codecpar;
        const int bits = m_bits;
        std::string why;
        DecideFrameBuffers(bits);
        m_engineCfg = pmk::EngineCfg{};
        m_engineCfg.width = p->width; m_engineCfg.height = p->height; m_engineCfg.bits = bits > 8 && !m_toneMap && !m_force8 ? 10 : 8;
        m_engineCfg.threads = m_settings[ks::kKodi_portableThreads]; m_engineCfg.quality = m_settings[ks::kKodi_portableQuality];
        m_engineCfg.backend = m_settings[ks::kKodi_kodiEngine] == Value(ks::kKodi_kodiEngine, "Core") ? 0 : m_settings[ks::kKodi_kodiEngine];   // Core: pushcore (Windows), then the engines' Auto
#if defined(__ANDROID__) && defined(PM_AHB)
        m_engineCfg.external = true;   // decoder frames straight into the engine (AImageReader hardware buffers)
#endif
#if PM_KODI22 && defined(_WIN32)
        m_engineCfg.semiPlanar = true;   // NV12 / P010: the DXVA renderer uploads them with a plain copy
#endif
        if (m_dma && m_engineCfg.bits > 8) m_engineCfg.semiPlanar = true;   // 10-bit dma-bufs as P010 (DRM_FORMAT_P010)
        std::string upWhy, engWhy;
        const double hz = m_settings[ks::kKodi_kodiDisplayHz] > 0 ? double(m_settings[ks::kKodi_kodiDisplayHz]) : pm_display_hz();
#if defined(_WIN32)
        if (TryPushcore(st, bits, hz, engWhy)) return;
#endif
        m_engineCfg.srcFps = m_fps; m_engineCfg.displayHz = hz; m_engineCfg.smoother = m_settings[ks::kKodi_smoother];
        m_engineCfg.matrix = m_space != AVCOL_SPC_UNSPECIFIED ? int(m_space) : (p->height >= 600 ? 1 : 6);
        m_engineCfg.fullRange = p->color_range == AVCOL_RANGE_JPEG;
        m_engineCfg.hudLock = m_settings[ks::kKodi_hudLock];
        m_engineCfg.hdr = IsHdrTransfer(m_trc) && !m_toneMap;
        DecideUpscale(st, m_engineCfg, upWhy);
        m_engineCfg.fullscreen = KodiFullscreen();
        m_engine = pmk::OpenEngine(m_engineCfg, engWhy);
        if (!m_engine) {
            why = "no engine (" + engWhy + "): x1";
        } else if (m_engine->FixedK() > 0) {   // the NVIDIA engine: its own Auto plan, fixed for the stream
            m_k = std::max(1, m_engine->DecideK(m_settings[ks::kKodi_smoother], m_fps, hz, why));
        } else if (m_settings[ks::kKodi_smoother] >= 9) {
            m_k = std::min(m_settings[ks::kKodi_smoother], m_engine->MaxK());
            why = "x" + std::to_string(m_k) + (m_k < m_settings[ks::kKodi_smoother] ? " (your setting x" + std::to_string(m_settings[ks::kKodi_smoother]) +
                  ", this engine's highest)" : " (your setting)");
        } else {
            m_k = std::max(1, m_engine->DecideK(m_settings[ks::kKodi_smoother], m_fps, hz, why));
            // Auto upscaling only where the GPU keeps up: one upscaled frame must fit the same budget as Auto's
            // multiplier (60 % of a source frame); else Kodi's scaler, and the multiplier is decided again without it
            const double frameMs = 1000.0 / (m_fps > 0 ? m_fps : 23.976);
            const double upMs = m_engine->Stats().genMs;
            if (m_settings[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "Auto") && m_engineCfg.upscaler && m_engine->IsGpu() && upMs > 0.6 * frameMs) {
                char b[160];
                std::snprintf(b, sizeof(b), "; Auto dropped it: an upscaled frame takes %.1f ms here (budget %.1f ms)", upMs, 0.6 * frameMs);
                upWhy += b;
                m_engine.reset();
                m_engineCfg.upscaler = 0; m_engineCfg.outWidth = 0; m_engineCfg.outHeight = 0;
                std::string why2;
                m_engine = pmk::OpenEngine(m_engineCfg, why2);
                m_k = m_engine ? std::max(1, m_engine->DecideK(m_settings[ks::kKodi_smoother], m_fps, hz, why)) : 1;
            }
        }
        if (m_engine) m_k = std::clamp(m_k, 1, std::max(1, m_engine->MaxK()));
        const int up = m_settings[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "X2") ? 2 : 1;
        m_outW = m_engine ? m_engine->OutWidth() * up : p->width * up;
        m_outH = m_engine ? m_engine->OutHeight() * up : p->height * up;
        if (m_engine && !m_engine->IsGpu() && m_engineCfg.upscaler) upWhy += "; the CPU engine has no upscaler: Kodi's video scaler";
        Log(ADDON_LOG_INFO, "video: %s %dx%d %d-bit %.3f fps, display %.2f Hz, screen %dx%d", avcodec_get_name(p->codec_id), p->width,
            p->height, bits, m_fps, hz, m_screenW, m_screenH);
        Log(ADDON_LOG_INFO, "engine: %s%s", m_engine ? m_engine->Describe().c_str() : "none", engWhy.empty() ? "" : (" [" + engWhy + "]").c_str());
        Log(ADDON_LOG_INFO, "HUD Lock: %s", m_engineCfg.hudLock == 1 ? "on" : m_engineCfg.hudLock == 0 ? "off" : "auto");
        Log(ADDON_LOG_INFO, "%s; output %dx%d", upWhy.c_str(), m_outW, m_outH);
        Log(ADDON_LOG_INFO, "multiplier: %s", why.c_str());
    }

#if defined(_WIN32)
    // Windows: pushcore (VFG / DLSS-G on RTX, PushFlow, FSR FG, AMD FRC) through pm_pushcore.dll, first in Auto; it
    // decides the multiplier with PushMPC's own Auto rules and settings. The picture keeps the source size (Kodi's DXVA
    // renderer upscales, with RTX / Intel Video Super Resolution when switched on in Kodi), unless Auto's anime upscaler
    // can run: then pushcore's own upscaler runs to the screen size for the whole stream (Video Super Resolution while
    // the picture is not drawn, the anime upscaler while it is: win_anime_route.h), also at x1 (Smoother off or nothing
    // to gain) since that is the only place it can run without losing Video Super Resolution. With the bridge's ABI 3
    // Auto's drawn treatment (held frames, line art, sign hold, the anime deband preset) follows the measured class too.
    // What it cannot take (Kodi 21 HDR tone-mapped to SDR, a shader upscaler chosen, the CPU / GPU engine
    // chosen) goes to the engines below.
    bool TryPushcore(const AVStream* st, int bits, double hz, std::string& engWhy)
    {
        const AVCodecParameters* p = st->codecpar;
        const int e = m_settings[ks::kKodi_kodiEngine], up = m_settings[ks::kKodi_kodiUpscale];
        if (e == Value(ks::kKodi_kodiEngine, "Core")) m_engineCfg.backend = 0;   // pushcore only, else Auto's engines
        if (!(e == Value(ks::kKodi_kodiEngine, "Auto") || e == Value(ks::kKodi_kodiEngine, "Core")) || m_toneMap || (up != Value(ks::kKodi_kodiUpscale, "Auto") && up != Value(ks::kKodi_kodiUpscale, "Kodi"))) return false;
        // Auto's anime upscaler for this source (pmml's runtime, a model that fits, a picture that is enlarged)
        pmk::WinAnimeIn wi;
        wi.srcW = p->width; wi.srcH = p->height; wi.screenW = m_screenW; wi.screenH = m_screenH; wi.upscaleSet = up != Value(ks::kKodi_kodiUpscale, "Auto");
        const AVRational sar0 = st->sample_aspect_ratio.num ? st->sample_aspect_ratio : p->sample_aspect_ratio;
        wi.dar = double(p->width) / std::max(1, p->height) * (sar0.num > 0 && sar0.den > 0 ? av_q2d(sar0) : 1.0);
        if (up == Value(ks::kKodi_kodiUpscale, "Auto") && m_screenW > 0 && p->height <= 1080 && (m_screenW > p->width * 11 / 10 || m_screenH > p->height * 11 / 10) && !PmmlRuntime().empty()) {
            const auto pick = pm::PickAnimeSr(unsigned(p->width), unsigned(p->height), unsigned(std::max(m_screenW, p->width)), unsigned(std::max(m_screenH, p->height)),
                                              m_fps > 0 ? m_fps : 23.976, false, 1.0, nullptr, -1);
            if (pick.model >= 0) wi.autoModel = AnimeModelId(pick.model);
        }
        wi.pushcore = true; wi.pushcoreSr = pmk::PushcoreRoute::BridgeHasAbi3();
        const pmk::WinAnimePlan plan = pmk::PlanWindowsAnime(wi);
        const bool sr = plan.route == pmk::WinUpscale::PushcoreSr;
        if (!pmk::PushcoreWorth(m_settings[ks::kKodi_smoother] == Value(ks::kKodi_smoother, "Off"), plan)) return false;   // Smoother off and nothing for pushcore to upscale
        if (void* hc = kodi::gui::GetHWContext()) Log(ADDON_LOG_INFO, "Kodi renders on: %s", pmk::AdapterOfContext(hc).c_str());
        pmk::PcConfig c;
        c.width = p->width; c.height = p->height; c.bits = bits > 8 ? 10 : 8;
        int rate = 0, scale = 0;
        StreamFps(st, rate, scale);
        if (rate > 0 && scale > 0) { c.fpsNum = rate; c.fpsDen = scale; }
        const bool uhd = p->width >= 3200 || p->height >= 1800;
        c.matrix = m_space != AVCOL_SPC_UNSPECIFIED ? int(m_space) : (p->width >= 1024 || p->height >= 600 ? (uhd && bits > 8 ? 9 : 1) : 6);
        c.transfer = m_trc == AVCOL_TRC_SMPTE2084 ? 16 : m_trc == AVCOL_TRC_ARIB_STD_B67 ? 18 : 1;
        c.primaries = m_prim == AVCOL_PRI_BT2020 || (m_prim == AVCOL_PRI_UNSPECIFIED && c.matrix == 9) ? 9 : 1;
        c.range = p->color_range == AVCOL_RANGE_JPEG ? 2 : 1;
        c.smoother = m_settings[ks::kKodi_smoother];   // Auto (PushMPC's Smoother setting), Off, 2..16: pushcore clamps it and reports its k
        c.hudLock = m_settings[ks::kKodi_hudLock];     // Steady logos: Auto (PushMPC's HudLock setting), On, Off
        c.displayHz = hz;
        c.warp = std::getenv("PUSHMPC_KODI_WARP") != nullptr;
        c.sr = sr; c.outW = plan.outW; c.outH = plan.outH;
        c.animeModel = -1;   // Video Super Resolution until the picture is measured as drawn (AnimeAutoSwitch)
        // Auto's drawn treatment (held frames: the decoder takes a pair's frames late) follows the measured class: off
        // until the picture is measured as drawn (the decoder's PushcoreContentGate); PUSHMPC_KODI_DRAWN=1 on from here
        c.drawn = pmk::KodiDrawnOverride(std::getenv("PUSHMPC_KODI_DRAWN")) == 1;
        pmk::PushcoreRoute::SetLog([](const std::string& l) { Log(ADDON_LOG_INFO, "%s", l.c_str()); });
        auto pc = std::make_unique<pmk::PushcoreRoute>();
        std::string why;
        if (!pc->Open(c, why)) {
            engWhy = "pushcore: " + why;
            Log(ADDON_LOG_INFO, "pushcore not used: %s", why.c_str());
            return false;
        }
        std::string upNote;
        if (sr && !pmk::PushcoreAnimeAllowed(pc->Upscales(), pc->SrMethod(), unsigned(p->height))) {
            // pushcore's upscaler is the driver's Video Super Resolution here and the source is DVD size or below: it
            // stays first (the rule every player follows, content_detect.h); the anime model is not armed. Opened only
            // for it (Smoother off): Kodi's own renderer runs the same Video Super Resolution, so pushcore is not needed
            upNote = "; the anime upscaler " + plan.autoModel + " is a candidate: Video Super Resolution stays first at DVD size and below (" +
                     std::to_string(p->height) + " lines)";
            if (m_settings[ks::kKodi_smoother] == Value(ks::kKodi_smoother, "Off") || pc->K() <= 1) {   // no frame generation either (also Auto at x1)
                engWhy = "pushcore: only its upscaler was wanted" + upNote;
                Log(ADDON_LOG_INFO, "pushcore not used:%s", upNote.c_str() + 1);
                return false;
            }
        }
        std::string stepWhy;
        if (sr && upNote.empty() && !pc->AnimeStepOk(stepWhy)) {
            // the user's Auto preset (the MPC filter's rule, methods.h GivesWay): Prefer smoothness keeps the
            // higher frame generation step with the driver's Video Super Resolution; Prefer visuals (the default) arms
            // the anime model as before. Only Auto's own model comes here (Kodi's upscaler pins return above)
            upNote = "; the anime upscaler " + plan.autoModel + " is a candidate: " + stepWhy;
            if (m_settings[ks::kKodi_smoother] == Value(ks::kKodi_smoother, "Off") || pc->K() <= 1) {   // cannot be (a step was lost), kept for the same shape
                engWhy = "pushcore: only its upscaler was wanted" + upNote;
                Log(ADDON_LOG_INFO, "pushcore not used:%s", upNote.c_str() + 1);
                return false;
            }
        }
        m_pc = std::move(pc);
        m_k = m_pc->K();
        m_outW = m_pc->OutWidth(); m_outH = m_pc->OutHeight();
        m_pcAnimeModel = sr && upNote.empty() ? plan.autoModel : std::string();
        Log(ADDON_LOG_INFO, "video: %s %dx%d %d-bit %.3f fps, display %.2f Hz, screen %dx%d", avcodec_get_name(p->codec_id), p->width,
            p->height, bits, m_fps, hz, m_screenW, m_screenH);
        Log(ADDON_LOG_INFO, "engine: pushcore: %s", m_pc->Describe().c_str());
        const std::string upWhy = up == Value(ks::kKodi_kodiUpscale, "Kodi") ? std::string("upscaling: Kodi's video scaler (your setting)") : plan.why + upNote;
        Log(ADDON_LOG_INFO, "%s; output %dx%d", upWhy.c_str(), m_outW, m_outH);
        Log(ADDON_LOG_INFO, "multiplier: x%d (pushcore, PushMPC's Auto and settings)%s", m_k,
            m_pc->Held() ? "; held drawings re-timed by pushcore (its pictures come up to 14 frames later)" : "");
        return true;
    }
    std::string m_pcAnimeModel;   // Auto's anime upscaler on the pushcore route (the plain model; "" none)
    std::unique_ptr<pmk::PushcoreRoute> m_pc;
#endif

    Settings m_settings;
    KodiIo m_io;
    AVIOContext* m_avio = nullptr;
    AVFormatContext* m_fmt = nullptr;
    int64_t m_startUs = 0;
    int m_videoIndex = -1;
    std::vector<unsigned int> m_ids;
    bool m_decode = false;
    int m_k = 1;
    double m_fps = 0;
    double m_probeFps = 0;   // measured by ProbeCombing from the decoded timestamps
    int m_screenW = 0, m_screenH = 0, m_outW = 0, m_outH = 0;
    std::string m_path;   // the stream's URL (opened by FFmpeg; never used to classify the content)
    uint64_t m_reads = 0;
    AVColorTransferCharacteristic m_trc = AVCOL_TRC_UNSPECIFIED;
    bool m_toneMap = false;
    bool m_playback = false, m_prepared = false;
    int m_bits = 8;
    bool m_dma = false;      // Kodi's dma-buf frame buffers reach a renderer that shows them (DecideFrameBuffers)
    bool m_force8 = false;   // 10-bit sources as dithered 8-bit (Kodi's GLES renderer without 16-bit textures)
    AVColorPrimaries m_prim = AVCOL_PRI_UNSPECIFIED;
    AVColorSpace m_space = AVCOL_SPC_UNSPECIFIED;
    AVMasteringDisplayMetadata m_mdm{};
    AVContentLightMetadata m_cll{};
    bool m_hasMdm = false, m_hasCll = false, m_mdmFromFrame = false;
    pmk::EngineCfg m_engineCfg;
    std::unique_ptr<pmk::IEngine> m_engine;
};

// ===================================================================================================== the decoder
class CPushVideoCodec : public kodi::addon::CInstanceVideoCodec
{
public:
    CPushVideoCodec(const kodi::addon::IInstanceInfo& instance, CPushInputStream* in)
        : CInstanceVideoCodec(instance), m_in(in) {}
    ~CPushVideoCodec() override { Log(ADDON_LOG_DEBUG, "decoder closing"); Teardown(); Log(ADDON_LOG_DEBUG, "decoder closed"); }

    bool Open(const kodi::addon::VideoCodecInitdata&) override
    {
        const AVCodecParameters* par = m_in ? m_in->VideoPar() : nullptr;
        if (!par) return false;
        // probes (thumbnails, stream details) never open the stream and get Kodi's own decoder; should one still ask us
        if (!m_in->Playback()) { Log(ADDON_LOG_INFO, "a probe asked for the add-on's decoder: declined"); return false; }
        m_force8 = m_in->Force8Bit();
        m_cfg = m_in->EngineConfig();
        m_animeAuto.Arm(m_cfg.animeAutoModel);   // "" (nothing prepared): disarmed
        m_engine = m_in->TakeEngine();
#if defined(_WIN32)
        m_pc = m_in->TakePushcore();
        m_pcReopened = false;
        if (m_pc && m_pc->Upscales()) m_animeAuto.Arm(m_in->PcAnimeModel());   // pushcore's upscaler: VSR <-> the anime model
        if (m_pc) m_pcGate.SetDrawn(m_pc->Drawn(), pmk::KodiDrawnOverride(std::getenv("PUSHMPC_KODI_DRAWN")));
#endif
        const bool playback = m_in->Playback();
        const AVCodec* dec = nullptr;
#if defined(__ANDROID__)
        // Android: MediaCodec for playback (Kodi's probes decode in software: hardware decoder instances are few)
        if (playback) {
#if defined(PM_AHB)
            if (m_engine && m_engine->IsGpu()) {
                std::string why;
                auto ahb = std::make_unique<pmk::AhbDecoder>();
                if (ahb->Open(par, why)) {
                    m_ahb = std::move(ahb);
                    Log(ADDON_LOG_INFO, "decoder: MediaCodec into hardware buffers, imported into the GPU engine (zero copy)");
                } else {
                    Log(ADDON_LOG_INFO, "decoder: no zero-copy MediaCodec path (%s)", why.c_str());
                }
            }
#endif
            if (!HaveAhb()) {
                const std::string name = std::string(avcodec_get_name(par->codec_id)) + "_mediacodec";
                if (const AVCodec* mc = avcodec_find_decoder_by_name(name.c_str())) {
                    AVCodecContext* c = avcodec_alloc_context3(mc);
                    avcodec_parameters_to_context(c, par);
                    c->pkt_timebase = kUs;
                    AVDictionary* o = nullptr;
                    av_dict_set(&o, "ndk_codec", "1", 0);   // NDK MediaCodec: no Java VM needed
                    if (avcodec_open2(c, mc, &o) >= 0) { m_ctx = c; dec = mc; m_hw = true; }
                    else avcodec_free_context(&c);
                    av_dict_free(&o);
                }
            }
        }
#endif
        if (!HaveAhb() && !m_ctx) {
            dec = avcodec_find_decoder(par->codec_id);
            if (!dec) return false;
            m_ctx = avcodec_alloc_context3(dec);
            avcodec_parameters_to_context(m_ctx, par);
            m_ctx->pkt_timebase = kUs;
            m_ctx->thread_count = playback ? 0 : 2;
            if (playback) TryHardware();
            const int r = avcodec_open2(m_ctx, dec, nullptr);
            if (r < 0) {
                Log(ADDON_LOG_ERROR, "avcodec_open2: %s", FfErr(r).c_str());
                return false;
            }
        }
        m_frame = av_frame_alloc();
        m_sw = av_frame_alloc();
        m_pkt = av_packet_alloc();
        m_k = m_kOpen = std::max(1, m_in->K());
        // held frames (animation on twos, threes, fours: cadence.h HeldCadence); PUSHMPC_DEDUP=0 turns it off
        if (m_engine) m_engine->SetDedup(DedupWanted());
        m_frameUs = m_in->VideoFrameUs();
        AnimeKeepUpOpen();
        m_test2x = m_in->Config()[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "X2");
        m_toneMap = m_in->ToneMap();
        if (m_toneMap) m_tm.Configure(m_in->ToneMapPq(), m_in->PeakNits());
        Log(ADDON_LOG_INFO, "decoder %s%s, x%d, output %dx%d", HaveAhb() ? "MediaCodec (hardware buffers)" : dec->name, m_hw ? " (hardware)" : "",
            m_k, m_in->OutWidth(), m_in->OutHeight());
        if (Pc()) Log(ADDON_LOG_INFO, "pushcore route: %s", m_hw ? "decoder frames straight into pushcore (D3D11, no copy)" : "software decoding, frames uploaded to pushcore");
        return true;
    }

    bool Reconfigure(const kodi::addon::VideoCodecInitdata&) override { return true; }

    bool AddData(const DEMUX_PACKET& packet) override
    {
#if defined(__ANDROID__) && defined(PM_AHB)
        if (m_ahb) {
            if (!packet.pData || packet.iSize <= 0) return true;
            return m_ahb->Send(packet.pData, packet.iSize, packet.pts == kNoPts ? -1 : int64_t(std::llround(packet.pts)));
        }
#endif
        if (!m_ctx) return false;
        if (m_drained) { avcodec_flush_buffers(m_ctx); m_drained = false; }
        if (!packet.pData || packet.iSize <= 0) return true;
        if (m_packets++ < 3) Log(ADDON_LOG_DEBUG, "packet %d in (%d bytes)", m_packets, packet.iSize);
        av_packet_unref(m_pkt);
        m_pkt->data = packet.pData;
        m_pkt->size = packet.iSize;
        m_pkt->pts = packet.pts == kNoPts ? AV_NOPTS_VALUE : int64_t(std::llround(packet.pts));
        m_pkt->dts = packet.dts == kNoPts ? AV_NOPTS_VALUE : int64_t(std::llround(packet.dts));
        const int r = avcodec_send_packet(m_ctx, m_pkt);
        m_pkt->data = nullptr; m_pkt->size = 0;
        if (r == AVERROR(EAGAIN)) return false;   // Kodi keeps the packet and offers it again after GetPicture
        if (r < 0) Log(ADDON_LOG_DEBUG, "avcodec_send_packet: %s", FfErr(r).c_str());
        return true;
    }

    VIDEOCODEC_RETVAL GetPicture(VIDEOCODEC_PICTURE& picture) override
    {
        const bool drain = (picture.flags & VIDEOCODEC_PICTURE_FLAG_DRAIN) != 0;
#if defined(__ANDROID__) && defined(PM_AHB)
        if (m_ahb) return GetPictureAhb(picture, drain);
#endif
        if (!m_ctx) return VC_ERROR;
        for (;;) {
            if (!m_queue.empty()) return Emit(picture);
            const int r = avcodec_receive_frame(m_ctx, m_frame);
            if (r == 0) { OnFrame(); continue; }
            if (r == AVERROR(EAGAIN)) {
                if (drain && !m_drained) { avcodec_send_packet(m_ctx, nullptr); m_drained = true; continue; }
                if (!drain) return VC_BUFFER;
            }
            // end of the drained stream (or an error): the last held frame goes out alone, then the end
            if (m_havePrev) {
#if defined(_WIN32)
                if (Pc()) {   // pushcore: the last frame (from pushcore where it hands every picture out), then the end
                    if (m_pc->AllOut()) { m_pend.push_back(Pend{pmk::Slot{m_prevPts, 0.f, true, true}, m_prevSlot, m_prevPc}); DrainPc(true); }
                    else m_queue.push_back(Out{pmk::Slot{m_prevPts, 0.f, true, true}, m_prevSlot, true, m_prevPc});
                    m_havePrev = false;
                    continue;
                }
#endif
                for (const pmk::Slot& s : m_held.Drain()) m_queue.push_back(Out{s, m_prevSlot, true, m_prevPc});   // with held repeats
                m_havePrev = false;
                continue;
            }
            if (r == AVERROR_EOF || drain) { m_drained = true; return VC_EOF; }
            Log(ADDON_LOG_DEBUG, "avcodec_receive_frame: %s", FfErr(r).c_str());
            return VC_ERROR;
        }
    }

#if defined(__ANDROID__) && defined(PM_AHB)
    VIDEOCODEC_RETVAL GetPictureAhb(VIDEOCODEC_PICTURE& picture, bool drain)
    {
        if (drain) m_ahb->SendEnd();
        for (int spin = 0;; ++spin) {
            if (!m_queue.empty()) return Emit(picture);
            AHardwareBuffer* buf = nullptr;
            int64_t pts = 0;
            bool eof = false;
            if (m_ahb->Receive(buf, pts, eof)) { OnGpuFrame(buf, pts); continue; }
            if (drain && !eof && spin < 200) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
            if (m_havePrev) { for (const pmk::Slot& s : m_held.Drain()) m_queue.push_back(Out{s, m_prevSlot, true}); m_havePrev = false; continue; }
            return drain ? VC_EOF : VC_BUFFER;
        }
    }
    // a decoder frame on the GPU: imported into the engine's source slot, then the pictures of the previous frame
    void OnGpuFrame(AHardwareBuffer* buf, int64_t pts)
    {
        m_gpuFrames = true;
        if (m_pic[0].buf.empty()) Setup(m_ahb->Width(), m_ahb->Height(), m_ahb->Bits());
        const bool contiguous = m_havePrev && pmk::Contiguous(m_prevPts, pts, m_frameUs);
        std::string err;
        const bool pushed = m_engine && m_engine->PushExternal([&](void* ge, std::string& e2) {
            return m_importer.Fill(*static_cast<pmvs::gpu::Engine*>(ge), buf, m_ahb->Width(), m_ahb->Height(), e2);
        }, contiguous, err);
        m_ahb->Release();
        if (!pushed && !m_warned) { Log(ADDON_LOG_WARNING, "engine (hardware buffer): %s", err.c_str()); m_warned = true; }
        const bool dup = pushed && m_engine->LastDup();   // held frames: a repeat keeps the pair (cadence.h HeldCadence)
        {
            const bool pair = pushed && m_engine->HavePair();
            for (const pmk::Slot& s : m_held.Next(pts, dup, contiguous, m_k, pair)) m_queue.push_back(Out{s, m_prevSlot, s.newest});
        }
        if (!dup) m_prevSlot = m_havePrev ? 1 - m_prevSlot : 0;
        m_prevPts = pts;
        m_havePrev = true;
    }
#endif

    const char* GetName() override { return "pushmpc"; }

    void Reset() override
    {
        Log(ADDON_LOG_DEBUG, "decoder reset");
        ReleaseImports();
        if (m_ctx) avcodec_flush_buffers(m_ctx);
#if defined(__ANDROID__) && defined(PM_AHB)
        if (m_ahb) m_ahb->Flush();
#endif
        m_drained = false;
        m_queue.clear();
        m_havePrev = false;
        m_held.Reset();
        if (m_engine) m_engine->Forget();
        m_animeLate.Restart();   // a seek: the warm-up again (PushMpcAnimeKeepUp.h)
        m_lastPushed = false;    // ... and no pre-seek time fed with a post-seek timestamp
#if defined(_WIN32)
        if (m_pc) { m_pc->Flush(); m_animeMiss.Restart(PcGrace()); }
        m_pend.clear();
#endif
    }

private:
    struct Planes {  // one picture in the engine's layout: planar 4:2:0, 8 bits or 16-bit containers
        std::vector<uint8_t> buf;
        uint8_t* data[3] = {};
        ptrdiff_t stride[3] = {};
        void Alloc(int w, int h, int bytes)
        {
            const int cw = (w + 1) / 2, ch = (h + 1) / 2;
            stride[0] = ptrdiff_t(w) * bytes; stride[1] = stride[2] = ptrdiff_t(cw) * bytes;
            buf.assign(size_t(stride[0] * h + stride[1] * ch * 2), 0);
            data[0] = buf.data(); data[1] = data[0] + stride[0] * h; data[2] = data[1] + stride[1] * ch;
        }
    };
    // current: the newest frame (end of the clip); pc: the pushcore ring slice holding the picture (-1: m_pic / engine)
    struct Out { pmk::Slot slot; int pic = 0; bool current = false; int pc = -1; };

    void TryHardware()
    {
#if defined(_WIN32)
        const AVHWDeviceType type = AV_HWDEVICE_TYPE_D3D11VA;
#elif defined(__APPLE__)
        const AVHWDeviceType type = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
#else
        const AVHWDeviceType type = AV_HWDEVICE_TYPE_VAAPI;
#endif
        if (std::getenv("PUSHMPC_NO_HWDEC")) return;
        AVBufferRef* dev = nullptr;
#if defined(_WIN32)
        if (m_pc) {   // decode onto pushcore's own device; none there (WARP): software frames, uploaded
            dev = m_pc->HwDevice();
            if (!dev) return;
        } else
#endif
        if (!CreateHwDevice(type, dev)) return;
        for (int i = 0;; ++i) {
            const AVCodecHWConfig* c = avcodec_get_hw_config(m_ctx->codec, i);
            if (!c) break;
            if ((c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && c->device_type == type) {
                m_hwFmt = c->pix_fmt;
                m_ctx->hw_device_ctx = av_buffer_ref(dev);
                m_ctx->opaque = this;
                m_ctx->get_format = [](AVCodecContext* ctx, const AVPixelFormat* fmts) {
                    auto* self = static_cast<CPushVideoCodec*>(ctx->opaque);
                    for (const AVPixelFormat* f = fmts; *f != AV_PIX_FMT_NONE; ++f)
                        if (*f == self->m_hwFmt) return *f;
                    return fmts[0];   // the hardware cannot take this stream: software
                };
                m_hw = true;
                break;
            }
        }
        av_buffer_unref(&dev);
    }

    // a decoded frame: convert it to the engine's layout, push it, and queue the pictures of the previous frame
#if defined(_WIN32)
    // pushcore: the decoded frame (its D3D11 texture, or planes uploaded) into pushcore and the ring; then the pictures
    // of the previous frame: itself, and the generated frames pushcore delivered for the pair (the real frame where one
    // is missing, never a stale picture). A frame pushcore could not take stays in m_pic (the CPU copy path).
    // Where every picture comes from pushcore (its upscaler, or the drawn treatment) the pictures wait in m_pend until
    // pushcore hands them out (with held-frame re-timing up to Lag() source frames later), then go out in order.
    void OnFramePc()
    {
        AVFrame* f = m_frame;
        int64_t pts = f->best_effort_timestamp;
        if (pts == AV_NOPTS_VALUE) pts = m_havePrev ? m_prevPts + int64_t(m_frameUs > 0 ? m_frameUs : 41708) : 0;
        // the CPU planes at the frame's size (a frame pushcore cannot take falls back to them); a new size: no pair across it
        const int bits = m_pc->TenBit() ? 10 : 8;
        if (m_pic[0].buf.empty() || f->width != m_w || f->height != m_h || bits != m_bits) Setup(f->width, f->height, bits);
        const bool contiguous = m_havePrev && pmk::Contiguous(m_prevPts, pts, m_frameUs);
        const int cur = m_havePrev ? 1 - m_prevSlot : 0;
        std::string err;
        int slot = -1;
        bool planes = false;
        if (f->format == AV_PIX_FMT_D3D11 && f->hw_frames_ctx) {
            void* tex = f->data[0];
            const unsigned slice = unsigned(reinterpret_cast<intptr_t>(f->data[1]));
            slot = m_pc->PushTexture(tex, slice, pts, contiguous, err);
            if (slot >= 0) MeasurePcGpu(tex, slice, pts, !contiguous);
            else {   // keep it on the CPU
                av_frame_unref(m_sw);
                if (av_hwframe_transfer_data(m_sw, f, 0) < 0) { av_frame_unref(m_frame); return; }   // no picture at all: drop it
                av_frame_copy_props(m_sw, f);
                f = m_sw;
            }
        }
        if (slot < 0 && !f->hw_frames_ctx) {
            ToPlanes(f, m_pic[cur]);
            planes = true;
            if (err.empty()) {
                pm_yuv src{};
                for (int i = 0; i < 3; ++i) { src.data[i] = m_pic[cur].data[i]; src.stride[i] = m_pic[cur].stride[i]; }
                slot = m_pc->PushPlanes(src, pts, contiguous, err);
            }
        }
        av_frame_unref(m_frame);
        av_frame_unref(m_sw);
        if (planes) MeasureContent(m_pic[cur], pts, !contiguous);   // the class itself goes to OnContentPc
        if (!err.empty() && !m_warned) { Log(ADDON_LOG_WARNING, "pushcore: %s", err.c_str()); m_warned = true; }
        if (m_havePrev) {
            const bool pair = slot >= 0 && m_prevPc >= 0;
            const std::vector<pmk::Slot> slots = pmk::SlotsForPair(m_prevPts, pts, m_k, contiguous, pair);
            if (m_pc->AllOut()) {
                for (const pmk::Slot& s : slots) m_pend.push_back(Pend{s, m_prevSlot, m_prevPc});
            } else {
                std::vector<int64_t> want;
                for (const pmk::Slot& s : slots) if (!s.real) want.push_back(s.pts);
                std::vector<int> got;
                if (!want.empty()) m_pc->Collect(want, double(pts - m_prevPts), got);
                size_t j = 0;
                for (const pmk::Slot& s : slots) {
                    int pc = m_prevPc;
                    if (!s.real) { const int g = got[j++]; if (g >= 0) { pc = g; ++m_generated; } }
                    m_queue.push_back(Out{s, m_prevSlot, false, pc});
                }
            }
        }
        if (m_pc->AllOut()) DrainPc(false);
        m_prevSlot = cur;
        m_prevPc = slot;
        m_prevPts = pts;
        m_havePrev = true;
    }
    // AllOut: route what pushcore has finished into the pending pictures, then give out (in order) every picture that is
    // in, or that waited longer than pushcore may hold it (the decoded frame of its pair stands in, enlarged if need be)
    void DrainPc(bool all)
    {
        std::vector<int64_t> want;
        std::vector<int> got;
        std::vector<size_t> idx;
        for (size_t i = 0; i < m_pend.size(); ++i)
            if (m_pend[i].pc < 0) { want.push_back(m_pend[i].s.pts); got.push_back(-1); idx.push_back(i); }
        const double frameUs = m_frameUs > 0 ? m_frameUs : 41708.0;
        const int lag = m_pc->Lag();
        if (!want.empty()) {
            // no re-timing: wait for this pair as before (2.5 source frames); re-timing: only what is finished, unless the
            // oldest picture is about to be given up
            const double full = std::clamp(2.5 * frameUs / 1000.0, 40.0, 250.0);
            const bool due = m_pend.front().pc < 0 && m_pend.front().age >= lag;
            const double waitMs = all || lag == 0 || due ? full : 0.0;
            m_pc->CollectInto(want, int64_t(frameUs / double(std::max(1, m_k)) / 2.0), waitMs, got);
            for (size_t j = 0; j < idx.size(); ++j) if (got[j] >= 0) m_pend[idx[j]].pc = got[j];
        }
        for (Pend& p : m_pend) ++p.age;
        while (!m_pend.empty()) {
            const Pend p = m_pend.front();
            // pushcore hands its pictures out in order: one still missing while a later one is in will not come
            bool laterIn = false;
            for (size_t i = 1; i < m_pend.size() && !laterIn; ++i) laterIn = m_pend[i].pc >= 0;
            if (p.pc < 0 && !all && p.age <= lag && !laterIn) break;
            m_pend.pop_front();
            if (!p.s.real) m_pc->Count(p.pc >= 0);
            if (!p.s.real || m_pc->AllOut()) AnimeMissCheck(p.pc >= 0, p.s.pts);
            if (!p.s.real && p.pc >= 0) ++m_generated;
            m_queue.push_back(Out{p.s, p.pic, false, p.pc >= 0 ? p.pc : p.fallback});
        }
    }
    // Auto's anime upscaler inside pushcore that does not keep up (its cost was a prior, card 1.0; PushMpcAnimeKeepUp.h):
    // the pictures expected from pushcore over 3 s of source time; the grace after an update (a warm reload drops the
    // pictures in flight, the model may load on the first frames) starts at pushcore's first delivered picture and lasts
    // pushcore's lag + 3 source frames of pictures. A trip: Video Super Resolution, then the model again after the
    // back-off (a picture carries no time, so trips are transient until the kMaxTrips-th; no step down here: the bridge
    // reports no model time). When pushcore does not take the change, the trip does not count and the model keeps running.
    int PcGrace() const { return (m_pc->Lag() + 3) * std::max(1, m_pc->AllOut() ? m_k : m_k - 1); }
    void AnimeMissCheck(bool delivered, int64_t ptsUs)
    {
        if (m_pc->AnimeModel() < 0 || m_animeAuto.Running().empty()) return;   // VSR runs: nothing to count
        const double now = NowS(), frameMs = (m_frameUs > 0 ? m_frameUs : 41708.0) / 1000.0;
        const pm::AnimeKeepUp::Trip trip = m_animeMiss.FeedPicture(delivered, double(ptsUs) / 1e6, frameMs, now);
        if (trip == pm::AnimeKeepUp::Trip::None) return;
        const std::string was = m_animeAuto.Running();
        char counts[200];
        std::snprintf(counts, sizeof(counts), "%d of the last %d pictures (%.1f s) missed", m_animeMiss.LastLate(), m_animeMiss.LastSeen(), m_animeMiss.LastWindowS());
        std::string why;
        const bool ok = m_pc->Update(m_contentCls, m_contentCg, -1, m_pc->Drawn(), why);
        if (!ok) {
            m_animeMiss.Defer(now);
            Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s, and pushcore did not switch back (%s): it keeps running; %s", was.c_str(), counts, why.c_str(),
                m_animeMiss.GaveUp() ? "not checked again" : ("checked again in " + std::to_string(int(m_animeMiss.LastWaitS())) + " s").c_str());
            return;
        }
        m_animeMiss.Restart(PcGrace());
        m_animeAuto.Pause();
        Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s: Video Super Resolution for %.0f s, then the model again (trip %d, %s); %s", was.c_str(), counts,
            m_animeMiss.LastWaitS(), m_animeMiss.Trips(), trip == pm::AnimeKeepUp::Trip::Real ? "the long wait" : "transient", m_pc->Describe().c_str());
    }
    pm::AnimeKeepUp m_animeMiss;
    bool m_pcReopened = false;   // the one reopen at the drawn verdict was tried (P431; OnContentPc)
    // ContentDetect on the decoder's texture, on the GPU (pushcore_route.h MeasureTexture: only the cells and the image
    // model's thumbnail come back)
    void MeasurePcGpu(void* tex, unsigned slice, int64_t ptsUs, bool disc)
    {
        int cls = 0; bool cg = false;
        if (!m_pc->MeasureTexture(tex, slice, ptsUs, disc, !m_cfg.fullRange, cls, cg)) return;
        m_contentCls = cls; m_contentCg = cg;
        OnContentPc(cls, cg);
    }
    // the measured class on the pushcore route: Auto's anime upscaler (AnimeAutoSwitch, at most once per 30 s) and the
    // drawn treatment (the class itself, at most once per 10 s), both through the bridge's settings update (warm reload:
    // the frames in flight are dropped, the decoded frames stand in for them)
    void OnContentPc(int cls, bool cg)
    {
        if (!m_pc) return;
        const double now = NowS();
        if (m_animeAuto.Paused() && m_animeMiss.RetryDue(now)) {
            m_animeAuto.Resume();
            Log(ADDON_LOG_INFO, "anime upscaler (Auto): tried again after the wait (trip %d of %d so far)", m_animeMiss.Trips(), pm::AnimeKeepUp::kMaxTrips);
        }
        std::string running;
        if (m_pc->AnimeModel() >= 0) { const std::wstring w = pm::AnimeSrModel(m_pc->AnimeModel()).id; running.assign(w.begin(), w.end()); }
        pmk::PushcoreContentGate::Ask a = m_pcGate.Update(cls, cg, now, m_animeAuto, m_pc->Upscales(), running);
        if (!a.update) return;
        std::string why;
        if (a.switched && !a.model.empty() && m_pc->AnimeModel() < 0 && !m_pcReopened && m_pc->CanReopenDrawn()) {
            // P431: the first switch-on goes through the bridge's one reopen at the drawn verdict, so the anime upscaler
            // runs at the frame generation step the user's Auto preset budgets for it (lower-only), not at the open's step
            // (budgeted for Video Super Resolution), which an update would keep. Later switches stay on the update.
            m_pcReopened = true;
            const int kWas = m_k;
            const int r = m_pc->ReopenDrawn(cls, cg, a.drawn, why);
            if (r == 0) {
                m_k = m_pc->K();   // as SwapEngine: the multiplier follows the engine mid-stream
                m_pcGate.Done(a, true, now, m_animeAuto);
                m_animeMiss.Restart(PcGrace(), true);   // the pictures pending at the old step are dropped, as at a seek
                std::string bridgeModel;
                if (m_pc->AnimeModel() >= 0) { const std::wstring w = pm::AnimeSrModel(m_pc->AnimeModel()).id; bridgeModel.assign(w.begin(), w.end()); }
                Log(ADDON_LOG_INFO, "anime upscaler (Auto) on at the drawn verdict (measured %s%s): pushcore reopened once, x%d -> x%d, model %s%s (%s); %s",
                    pushmpc::content::ClassName(cls), cg ? ", rendered 3D CG" : "", kWas, m_k, bridgeModel.empty() ? "none" : bridgeModel.c_str(),
                    bridgeModel == a.model ? "" : (" in place of " + a.model).c_str(), why.c_str(), m_pc->Describe().c_str());
                if (a.drawnChanged)
                    Log(ADDON_LOG_INFO, "pushcore: held drawings %s", m_pc->Held() ? "re-timed from here (pictures up to 14 frames later)" : "not re-timed");
                return;
            }
            // not reopened: the open's settings keep running at the open's step; Auto's anime upscaler stays off for
            // this stream (1: Auto runs none here, e.g. Prefer smoothness keeps Video Super Resolution; < 0: refused or
            // rolled back). The rest of the verdict (the class, the drawn treatment) still goes through the update.
            m_animeAuto.Disarm();
            Log(r == 1 ? ADDON_LOG_INFO : ADDON_LOG_WARNING, "anime upscaler (Auto): not turned on at the drawn verdict (%s %d: %s); x%d keeps running%s",
                r == 1 ? "kept" : "reopen failed,", r, why.c_str(), m_k, r == -2 ? "; pushcore did not come back with the open's settings" : "");
            if (r <= -2) return;   // pushcore's state is not the open's: no update on top of it
            a.switched = false; a.model = running;
        }
        const int model = a.model.empty() ? -1 : pm::AnimeSrModelIndex(std::wstring(a.model.begin(), a.model.end()));
        const bool ok = m_pc->Update(cls, cg, model, a.drawn, why);
        m_pcGate.Done(a, ok, now, m_animeAuto);
        if (ok) m_animeMiss.Restart(PcGrace(), true);   // the reload dropped the pictures in flight; the model may load on the first frames
        if (ok && a.drawnChanged)
            Log(ADDON_LOG_INFO, "pushcore: held drawings %s (measured %s)%s", m_pc->Held() ? "re-timed from here (pictures up to 14 frames later)" : "no longer re-timed",
                pushmpc::content::ClassName(cls), m_pc->Held() ? "" : "; every picture stays pushcore's");
        if (ok) Log(ADDON_LOG_INFO, "pushcore: content %s%s -> %s", pushmpc::content::ClassName(cls), cg ? " (rendered 3D CG)" : "", m_pc->Describe().c_str());
        else Log(ADDON_LOG_WARNING, "pushcore: content %s%s not applied: %s", pushmpc::content::ClassName(cls), cg ? " (rendered 3D CG)" : "", why.c_str());
    }
    bool Pc() const { return m_pc != nullptr; }
#else
    bool Pc() const { return false; }
#endif

    void OnFrame()
    {
#if defined(_WIN32)
        if (m_pc) { OnFramePc(); return; }
#endif
        AVFrame* f = m_frame;
        if (f->hw_frames_ctx) {
            av_frame_unref(m_sw);
            if (av_hwframe_transfer_data(m_sw, m_frame, 0) < 0) { av_frame_unref(m_frame); return; }
            av_frame_copy_props(m_sw, m_frame);
            f = m_sw;
        }
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
        const int bits = d && d->comp[0].depth > 8 && !m_toneMap && !m_force8 ? 10 : 8;   // swscale dithers 10 to 8 bits
        if (m_pic[0].buf.empty() || f->width != m_w || f->height != m_h || bits != m_bits) Setup(f->width, f->height, bits);
        int64_t pts = f->best_effort_timestamp;
        if (pts == AV_NOPTS_VALUE) pts = m_havePrev ? m_prevPts + int64_t(m_frameUs > 0 ? m_frameUs : 41708) : 0;

        const int cur = m_havePrev ? 1 - m_prevSlot : 0;
        if (m_toneMap) ToneMapPlanes(f, m_pic[cur]);
        else ToPlanes(f, m_pic[cur]);
        av_frame_unref(m_frame);
        av_frame_unref(m_sw);

        bool contiguous = m_havePrev && pmk::Contiguous(m_prevPts, pts, m_frameUs);
        MeasureContent(m_pic[cur], pts, !contiguous);
        // the anime model's time on the last frame, before this one is pushed: a swapped engine then gets this frame
        if (m_lastPushed) AnimeLateCheck(m_prevPts);
        contiguous = contiguous && m_havePrev;   // a new engine (class switch, lateness) has no previous frame
        bool pushed = false;
        if (m_engine && (m_k > 1 || m_upscaled)) {
            pm_yuv src{};
            for (int i = 0; i < 3; ++i) { src.data[i] = m_pic[cur].data[i]; src.stride[i] = m_pic[cur].stride[i]; }
            std::string err;
            pushed = m_engine->Push(src, contiguous, err);
            if (!pushed && !m_warned) { Log(ADDON_LOG_WARNING, "engine: %s", err.c_str()); m_warned = true; }
        }
        m_lastPushed = pushed;
        const bool dup = pushed && m_engine->LastDup();   // held frames: a repeat keeps the pair and m_pic[m_prevSlot]
        {
            const bool pair = pushed && m_engine->HavePair();
            for (const pmk::Slot& s : m_held.Next(pts, dup, contiguous, m_k, pair)) m_queue.push_back(Out{s, m_prevSlot, s.newest});
        }
        if (!dup) m_prevSlot = cur;
        m_prevPts = pts;
        m_havePrev = true;
    }

    // ContentDetect on the decoded planes (the cell grid costs ~0.5 ms at 1080p); Auto's anime upscaler follows the measured
    // class through its DrawnPolicy (win_anime_route.h AnimeAutoSwitch): on once the picture is drawn animation (rendered
    // 3D CG too, never a denoise + sharpen model there), off again when a later shot is measured as something else (the
    // class itself needs 2 s of margin to change; the engine is reopened at most once per 30 s)
    void MeasureContent(const Planes& pl, int64_t ptsUs, bool disc)
    {
        using namespace pushmpc::content;
        if (disc) m_content.Discontinuity();
        if (pl.buf.empty() || !pl.data[0]) return;
        const Cells c = m_bits > 8
            ? CellsFromYuv(reinterpret_cast<const uint16_t*>(pl.data[0]), ptrdiff_t(pl.stride[0] / 2), reinterpret_cast<const uint16_t*>(pl.data[1]), reinterpret_cast<const uint16_t*>(pl.data[2]),
                           ptrdiff_t(pl.stride[1] / 2), m_w, m_h, m_bits, !m_cfg.fullRange)
            : CellsFromYuv(static_cast<const uint8_t*>(pl.data[0]), ptrdiff_t(pl.stride[0]), static_cast<const uint8_t*>(pl.data[1]), static_cast<const uint8_t*>(pl.data[2]),
                           ptrdiff_t(pl.stride[1]), m_w, m_h, 8, !m_cfg.fullRange);
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
        {   // the image model: a thumbnail about once a second on its own thread
            const double t = double(ptsUs) / 1e6;
            if (!m_contentModel) m_contentModel = std::make_unique<ContentModel>([](const std::string& m) { Log(ADDON_LOG_INFO, "%s", m.c_str()); });
            double p, pt;
            double pc; if (m_contentModel->Take(p, pt, pc)) m_content.SetImageEvidence(p, pt, pc);
            if (!m_contentModel->Failed() && (m_contentModelNext < 0 || t >= m_contentModelNext || t < m_contentModelNext - 5.0)) {
                m_contentModelNext = t + 1.0;
                auto in = m_bits > 8
                    ? ClipInput(reinterpret_cast<const uint16_t*>(pl.data[0]), ptrdiff_t(pl.stride[0] / 2), reinterpret_cast<const uint16_t*>(pl.data[1]), reinterpret_cast<const uint16_t*>(pl.data[2]),
                                ptrdiff_t(pl.stride[1] / 2), m_w, m_h, m_bits, !m_cfg.fullRange)
                    : ClipInput(static_cast<const uint8_t*>(pl.data[0]), ptrdiff_t(pl.stride[0]), static_cast<const uint8_t*>(pl.data[1]), static_cast<const uint8_t*>(pl.data[2]),
                                ptrdiff_t(pl.stride[1]), m_w, m_h, 8, !m_cfg.fullRange);
                if (!in.empty()) m_contentModel->Offer(std::move(in), t);
            }
        }
#endif
        if (!m_content.Push(c, double(ptsUs) / 1e6)) return;
        const State& st = m_content.Current();
        if (st.cls != m_contentCls || st.cg != m_contentCg) {
            m_contentCls = st.cls; m_contentCg = st.cg;
            Log(ADDON_LOG_INFO, "content: %s%s (%.0f %%), measured in the picture at %.1f s", ClassName(st.cls), st.cg ? " (rendered 3D CG)" : "",
                100.0 * st.confidence, double(ptsUs) / 1e6);
        }
        // every measured state goes to the switch (a change held back by its 30 s limit is made by a later one)
#if defined(_WIN32)
        if (Pc()) { OnContentPc(st.cls, st.cg); return; }
#endif
        const double now = NowS();
        if (!Pc() && m_animeAuto.Paused() && m_animeLate.RetryDue(now)) {
            if (m_animeAuto.SteppedDown()) m_animeLate.ModelChanged();   // back from the cheaper model
            m_animeAuto.Resume();
            Log(ADDON_LOG_INFO, "anime upscaler (Auto): tried again after the wait (trip %d of %d so far)", m_animeLate.Trips(), pm::AnimeKeepUp::kMaxTrips);
        }
        if (!m_animeAuto.Armed() || Pc() || m_cfg.external || !m_engine) return;
        if (!m_animeAuto.Update(st.cls, st.cg, now)) return;
        pmk::EngineCfg c2 = pmk::AnimeAutoConfig(m_cfg, !m_animeAuto.Next().empty());
        c2.animeModel = m_animeAuto.Next();
        std::string why;
        auto e = pmk::OpenEngine(c2, why);
        if (!e) { Log(ADDON_LOG_WARNING, "anime upscaler (Auto) not switched: %s", why.c_str()); m_animeAuto.Disarm(); return; }
        if (e->OutWidth() != m_engine->OutWidth() || e->OutHeight() != m_engine->OutHeight()) {   // never resize mid-stream
            Log(ADDON_LOG_WARNING, "anime upscaler (Auto) not switched: output %dx%d would replace %dx%d", e->OutWidth(), e->OutHeight(), m_engine->OutWidth(), m_engine->OutHeight());
            m_animeAuto.Disarm(); return;
        }
        m_animeAuto.Commit(now);
        const bool want = !c2.animeModel.empty();
        SwapEngine(std::move(e), c2);
        Log(ADDON_LOG_INFO, "anime upscaler (Auto): %s, measured %s%s", want ? c2.animeModel.c_str() : "off", ClassName(st.cls), st.cg ? " (rendered 3D CG)" : "");
    }

    // a new engine at the same output size (the anime model on / off / cheaper): the output size and the multiplier as
    // that engine can run them, no pair across the swap, the anime model's warm-up again
    void SwapEngine(std::unique_ptr<pmk::IEngine> e, const pmk::EngineCfg& c2)
    {
        m_engine = std::move(e); m_cfg = c2;
        m_k = std::clamp(m_kOpen, 1, std::max(1, m_engine->MaxK()));   // from the open's k: a swap back restores it
        m_engine->SetDedup(DedupWanted());                              // held-frame repair on the new engine too
        m_upscaled = m_engine->OutWidth() != m_w || m_engine->OutHeight() != m_h;
        m_outW = (m_upscaled ? m_engine->OutWidth() : m_w) * (m_test2x ? 2 : 1);
        m_outH = (m_upscaled ? m_engine->OutHeight() : m_h) * (m_test2x ? 2 : 1);
        m_havePrev = false;
        m_lastPushed = false;
        m_animeLate.Restart();
    }

    // Auto's anime upscaler that does not keep up here (its cost was a prior, card 1.0; PushMpcAnimeKeepUp.h): fed the
    // model's time on each source frame. A trip: the plain route at the same output size (a real one: a cheaper ranked
    // model priced on the model's on-time speed, when one fits and opens), then the stream's own model again after the
    // back-off. When nothing else opens at the same size, the trip does not count and the model keeps running.
    bool DedupWanted() const { return m_k > 1 && !(std::getenv("PUSHMPC_DEDUP") && std::getenv("PUSHMPC_DEDUP")[0] == '0'); }
    void AnimeLateCheck(int64_t ptsUs)
    {
        if (!m_engine || m_animeAuto.Running().empty() || m_frameUs <= 0) return;
        const double ms = m_engine->AnimeMs(), frameMs = m_frameUs / 1000.0, now = NowS();
        const pm::AnimeKeepUp::Trip trip = m_animeLate.FeedMs(ms, frameMs, double(ptsUs) / 1e6, now);
        if (trip == pm::AnimeKeepUp::Trip::None) return;
        const std::string was = m_animeAuto.Running();
        char counts[200];
        std::snprintf(counts, sizeof(counts), "%d of the last %d frames (%.1f s) over a source frame (median of those %.1f ms of %.1f)", m_animeLate.LastLate(),
                      m_animeLate.LastSeen(), m_animeLate.LastWindowS(), m_animeLate.LastMedianMs(), frameMs);
        int next = -1;
        if (trip == pm::AnimeKeepUp::Trip::Real)
            next = pm::AnimeSrStepDown(pm::AnimeSrModelIndex(std::wstring(was.begin(), was.end())), m_animeLate.OnTimeMs(), unsigned(m_w), unsigned(m_h),
                                       unsigned(m_engine->OutWidth()), unsigned(m_engine->OutHeight()), 1000.0 / frameMs);
        // the cheaper model, else (or when it does not open) the plain route, at the same output size
        std::string why;
        std::unique_ptr<pmk::IEngine> e;
        pmk::EngineCfg c2;
        std::vector<int> tries;
        if (next >= 0) tries.push_back(next);
        tries.push_back(-1);
        for (const int m : tries) {
            c2 = pmk::AnimeAutoConfig(m_cfg, m >= 0);
            c2.animeModel = m >= 0 ? PmmlModelId(m) : std::string();
            std::string w;
            e = pmk::OpenEngine(c2, w);
            if (e && (e->OutWidth() != m_engine->OutWidth() || e->OutHeight() != m_engine->OutHeight())) { e.reset(); w = "another output size"; }
            if (e) break;
            why += (why.empty() ? "" : "; ") + (m >= 0 ? c2.animeModel : std::string("the plain route")) + ": " + w;
        }
        if (!e) {
            m_animeLate.Defer(now);
            Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s, but nothing else opened (%s): it keeps running; %s", was.c_str(), counts, why.c_str(),
                m_animeLate.GaveUp() ? "not checked again" : ("checked again in " + std::to_string(int(m_animeLate.LastWaitS())) + " s").c_str());
            return;
        }
        SwapEngine(std::move(e), c2);
        const char* kind = trip == pm::AnimeKeepUp::Trip::Real ? "the long wait" : "transient";
        if (!c2.animeModel.empty()) {
            m_animeAuto.StepDown(c2.animeModel, now);
            m_animeLate.ModelChanged();
            Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s: the cheaper %s for %.0f s, then %s again (trip %d, %s)", was.c_str(), counts, c2.animeModel.c_str(),
                m_animeLate.LastWaitS(), was.c_str(), m_animeLate.Trips(), kind);
        } else {
            m_animeAuto.Pause();
            Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s: the plain route for %.0f s (%s), then the model again (trip %d, %s)", was.c_str(), counts,
                m_animeLate.LastWaitS(), next >= 0 ? ("the cheaper " + PmmlModelId(next) + " did not open: " + why).c_str() : "no cheaper model fits",
                m_animeLate.Trips(), kind);
        }
    }

    static double NowS() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
    static std::string PmmlModelId(int model) { const std::wstring w = pm::AnimeSrModel(model).id; return std::string(w.begin(), w.end()); }
    // the guards at the open (PushMpcAnimeKeepUp.h): a new stream
    void AnimeKeepUpOpen()
    {
        m_animeLate.NewModel();
#if defined(_WIN32)
        if (m_pc) { m_animeMiss.NewModel(); m_animeMiss.Restart(PcGrace()); }
#endif
    }

    void Setup(int w, int h, int bits)
    {
        if (m_sws) { sws_freeContext(m_sws); m_sws = nullptr; }
        if (m_swsOut) { sws_freeContext(m_swsOut); m_swsOut = nullptr; }
        m_w = w; m_h = h; m_bits = bits;
        const int bytes = bits > 8 ? 2 : 1;
        for (auto& p : m_pic) p.Alloc(w, h, bytes);
        m_gen.Alloc(w, h, bytes);
        ReleaseImports();
#if defined(_WIN32)
        if (Pc()) {   // pushcore's output: the source size, or its upscaler's fixed size
            m_upscaled = m_pc->Upscales(); m_outW = m_pc->OutWidth(); m_outH = m_pc->OutHeight(); m_havePrev = false; m_pend.clear(); return;
        }
#endif
        if (!m_engine || w != m_cfg.width || h != m_cfg.height || bits != m_cfg.bits) {
            // the stream changed size or depth mid-way (rare): a new engine for the new pictures
            m_cfg.width = w; m_cfg.height = h; m_cfg.bits = bits;
            m_engine.reset();
            std::string why;
            m_engine = pmk::OpenEngine(m_cfg, why);
            if (!m_engine) { Log(ADDON_LOG_ERROR, "engine: %s", why.c_str()); m_k = 1; }
        }
        m_upscaled = m_engine && (m_engine->OutWidth() != w || m_engine->OutHeight() != h);
        m_outW = (m_upscaled ? m_engine->OutWidth() : w) * (m_test2x ? 2 : 1);
        m_outH = (m_upscaled ? m_engine->OutHeight() : h) * (m_test2x ? 2 : 1);
        m_havePrev = false;
    }

    AVPixelFormat EngineFmt() const { return m_bits > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P; }

    // Kodi 21, HDR with the setting on: the decoded frame (any 10/12-bit 4:2:0 layout, via swscale to planar 16-bit)
    // tone-mapped into the engine's 8-bit SDR planes
    void ToneMapPlanes(const AVFrame* f, Planes& out)
    {
        const AVPixelFormat want = AV_PIX_FMT_YUV420P10LE;
        const uint16_t* sp[3];
        ptrdiff_t ss[3];
        int bits = 10;
        if (AVPixelFormat(f->format) == want || AVPixelFormat(f->format) == AV_PIX_FMT_YUV420P12LE) {
            if (AVPixelFormat(f->format) == AV_PIX_FMT_YUV420P12LE) bits = 12;
            for (int i = 0; i < 3; ++i) { sp[i] = reinterpret_cast<const uint16_t*>(f->data[i]); ss[i] = f->linesize[i]; }
        } else {
            if (m_hdrTmp.buf.empty()) m_hdrTmp.Alloc(m_w, m_h, 2);
            m_swsHdr = sws_getCachedContext(m_swsHdr, m_w, m_h, AVPixelFormat(f->format), m_w, m_h, want, SWS_POINT, nullptr, nullptr, nullptr);
            if (!m_swsHdr) return;
            int ls[4] = {int(m_hdrTmp.stride[0]), int(m_hdrTmp.stride[1]), int(m_hdrTmp.stride[2]), 0};
            uint8_t* dst[4] = {m_hdrTmp.data[0], m_hdrTmp.data[1], m_hdrTmp.data[2], nullptr};
            sws_scale(m_swsHdr, f->data, f->linesize, 0, m_h, dst, ls);
            for (int i = 0; i < 3; ++i) { sp[i] = reinterpret_cast<const uint16_t*>(m_hdrTmp.data[i]); ss[i] = m_hdrTmp.stride[i]; }
        }
        uint8_t* const dp[3] = {out.data[0], out.data[1], out.data[2]};
        m_tm.Run(sp, ss, bits, m_w, m_h, dp, out.stride, m_cfg.threads);
    }

    void ToPlanes(const AVFrame* f, Planes& out)
    {
        if (AVPixelFormat(f->format) == EngineFmt()) {
            const int bytes = m_bits > 8 ? 2 : 1;
            for (int i = 0; i < 3; ++i) {
                const int ph = i ? (m_h + 1) / 2 : m_h, pw = (i ? (m_w + 1) / 2 : m_w) * bytes;
                av_image_copy_plane(out.data[i], int(out.stride[i]), f->data[i], f->linesize[i], pw, ph);
            }
            return;
        }
        m_sws = sws_getCachedContext(m_sws, m_w, m_h, AVPixelFormat(f->format), m_w, m_h, EngineFmt(), SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!m_sws) return;
        int ls[4] = {int(out.stride[0]), int(out.stride[1]), int(out.stride[2]), 0};
        uint8_t* dst[4] = {out.data[0], out.data[1], out.data[2], nullptr};
        sws_scale(m_sws, f->data, f->linesize, 0, m_h, dst, ls);
    }

    VIDEOCODEC_RETVAL Emit(VIDEOCODEC_PICTURE& picture)
    {
        const Out q = m_queue.front();
        m_queue.pop_front();
#if defined(_WIN32)
        if (q.pc >= 0 && m_pc) return EmitPc(picture, q);
#endif
        const pmk::Slot& s = q.slot;
        const int bytes = m_bits > 8 ? 2 : 1;
        const int ow = m_outW, oh = m_outH, ocw = (ow + 1) / 2, och = (oh + 1) / 2;
        // The picture's layout, one of three:
        //  - engine: the GPU engine's own output layout (planar, or NV12 / P010 on Windows with Kodi 22, the DXVA
        //    renderer's copy-only formats), so the engine can write into Kodi's buffer in place: a dma-buf (Linux
        //    GBM/Wayland with a GLES renderer) or Kodi's system memory imported as host memory; else its readback is
        //    copied straight into the buffer;
        //  - P010 packed on the CPU (Windows, Kodi 22, the CPU engine);
        //  - plain planar (Kodi 21, the CPU engine elsewhere, the x2 test path).
        const bool semi = EngineSemi();
        const bool engineLayout = EngineLayout();
#if PM_KODI22
        const bool p010Cpu = !engineLayout && Windows() && m_bits > 8;
        picture.videoFormat = semi ? (m_bits > 8 ? VIDEOCODEC_FORMAT_P010 : VIDEOCODEC_FORMAT_NV12)
                              : p010Cpu ? VIDEOCODEC_FORMAT_P010 : m_bits > 8 ? VIDEOCODEC_FORMAT_YUV420P10 : VIDEOCODEC_FORMAT_I420;
#else
        const bool p010Cpu = false;
        picture.videoFormat = m_bits > 8 ? VIDEOCODEC_FORMAT_YUV420P10 : VIDEOCODEC_FORMAT_I420;
#endif
        picture.width = uint32_t(ow);
        picture.height = uint32_t(oh);
        CheckBufferPool(picture);   // before the layout: dma-bufs only where Kodi's renderer takes them
        // host import never on a dma-buf: Kodi fixes its plane layout when it hands the buffer out (no aligned start)
        const uint64_t hostAlign = engineLayout && !m_hostOff && !m_dmaOk ? m_engine->HostAlignment() : 0;
        picture.planeOffsets[0] = 0;
        picture.stride[0] = uint32_t(ow * bytes);
        if (engineLayout) {
            picture.stride[0] = uint32_t(m_layout.pitchY);
            picture.stride[1] = uint32_t(m_layout.pitchC);
            picture.stride[2] = semi ? 0 : uint32_t(m_layout.pitchC);
            picture.planeOffsets[1] = uint32_t(m_layout.offU);
            picture.planeOffsets[2] = semi ? 0 : uint32_t(m_layout.offV);
            // host import: room to start the picture on an aligned address inside Kodi's buffer
            picture.decodedDataSize = size_t(m_layout.size + (hostAlign ? 2 * hostAlign : 0));
        } else if (p010Cpu) {
            picture.stride[1] = uint32_t(ocw * 4);
            picture.stride[2] = 0;
            picture.planeOffsets[1] = picture.stride[0] * uint32_t(oh);
            picture.planeOffsets[2] = 0;
            picture.decodedDataSize = size_t(picture.planeOffsets[1]) + size_t(picture.stride[1]) * size_t(och);
        } else {
            picture.stride[1] = picture.stride[2] = uint32_t(ocw * bytes);
            picture.planeOffsets[1] = picture.stride[0] * uint32_t(oh);
            picture.planeOffsets[2] = picture.planeOffsets[1] + picture.stride[1] * uint32_t(och);
            picture.decodedDataSize = size_t(picture.planeOffsets[2]) + size_t(picture.stride[2]) * size_t(och);
        }
        picture.pts = s.pts;
        if (!GetFrameBuffer(picture)) { Log(ADDON_LOG_WARNING, "Kodi gave no frame buffer"); return VC_ERROR; }
        if (!KeepSysMemIfNeeded(picture)) return VC_ERROR;
        int zc = -1;   // the imported Kodi buffer the engine writes into, or -1
        if (engineLayout) {
            if (DmaPath()) zc = ZeroCopyTarget(picture);
            else if (hostAlign) zc = HostTarget(picture, hostAlign);   // may move planeOffsets to an aligned start
        }
        uint8_t* dst[4] = {};
        int ds[3] = {};
        if (p010Cpu) {
            if (m_packTmp.buf.empty() || m_packW != ow || m_packH != oh) { m_packTmp.Alloc(ow, oh, 2); m_packW = ow; m_packH = oh; }
            for (int i = 0; i < 3; ++i) { dst[i] = m_packTmp.data[i]; ds[i] = int(m_packTmp.stride[i]); }
        } else {
            for (int i = 0; i < 3; ++i) { dst[i] = picture.decodedData + picture.planeOffsets[i]; ds[i] = int(picture.stride[i]); }
            if (semi) { dst[2] = nullptr; ds[2] = 0; }
        }
        pm_yuv_out kodiOut{};
        for (int i = 0; i < 3; ++i) { kodiOut.data[i] = dst[i]; kodiOut.stride[i] = ds[i]; }
        std::string err;
        bool done = false;
        const Planes* srcp = &m_pic[q.pic];
        if (zc >= 0) {
            done = s.real ? m_engine->RealInto(q.current, zc, err) : m_engine->GenerateInto(s.t, zc, err);
            if (done) { ++m_zeroCopied; if (!s.real) ++m_generated; }
            else { Log(ADDON_LOG_WARNING, "in-place output failed (%s): copy path from now on", err.c_str()); m_zcOff = m_hostOff = true; err.clear(); }
        }
        if (done) {
        } else if (!s.real && m_engine) {
            if (!m_test2x) {
                done = m_engine->Generate(s.t, kodiOut, err);   // the engine's readback straight into Kodi's buffer
                if (done) ++m_generated;
            } else {
                pm_yuv_out g{};
                for (int i = 0; i < 3; ++i) { g.data[i] = m_gen.data[i]; g.stride[i] = m_gen.stride[i]; }
                if (m_engine->Generate(s.t, g, err)) { srcp = &m_gen; ++m_generated; }
            }
        } else if (s.real && m_engine && ((m_upscaled && !m_test2x) || semi || m_gpuFrames)) {
            done = m_engine->Real(q.current, kodiOut, err);   // through the engine: upscaled, or in its NV12 / P010 layout
        }
        if (!err.empty() && !m_warned) { Log(ADDON_LOG_WARNING, "engine: %s", err.c_str()); m_warned = true; }
        if (!done) {
            if (semi) {
                // the engine could not give this picture: the source frame packed on the CPU (rare: an engine error)
                PackSemi(picture, srcp, ow, oh);
            } else if (!m_test2x && !m_upscaled) {
                for (int i = 0; i < 3; ++i) {
                    const int ph = i ? (m_h + 1) / 2 : m_h, pw = (i ? (m_w + 1) / 2 : m_w) * bytes;
                    av_image_copy_plane(dst[i], ds[i], srcp->data[i], int(srcp->stride[i]), pw, ph);
                }
            } else {
                m_swsOut = sws_getCachedContext(m_swsOut, m_w, m_h, EngineFmt(), ow, oh, EngineFmt(), SWS_LANCZOS, nullptr, nullptr, nullptr);
                const uint8_t* sp[4] = {srcp->data[0], srcp->data[1], srcp->data[2], nullptr};
                int sl[4] = {int(srcp->stride[0]), int(srcp->stride[1]), int(srcp->stride[2]), 0};
                int dl[4] = {ds[0], ds[1], ds[2], 0};
                if (m_swsOut) sws_scale(m_swsOut, sp, sl, 0, m_h, dst, dl);
            }
        }
        if (p010Cpu) PackP010(picture, ow, oh);
        ++m_emitted;
        Log(ADDON_LOG_DEBUG, "out pts=%lld real=%d t=%.3f", static_cast<long long>(s.pts), s.real ? 1 : 0, double(s.t));
        if ((m_emitted % 600) == 0 && m_engine) {
            const pmk::EngineStats st = m_engine->Stats();
            Log(ADDON_LOG_INFO, "%llu pictures out (%llu generated, %llu written in place), cuts %llu, motion %.1f ms, generated frame %.1f ms",
                static_cast<unsigned long long>(m_emitted), static_cast<unsigned long long>(m_generated),
                static_cast<unsigned long long>(m_zeroCopied), static_cast<unsigned long long>(st.cuts), st.meMs, st.genMs);
        }
        return VC_PICTURE;
    }

#if defined(_WIN32)
    // a pushcore ring picture read back into Kodi's buffer: NV12 / P010 on Kodi 22 (the DXVA renderer's single-copy
    // formats), planar on Kodi 21
    VIDEOCODEC_RETVAL EmitPc(VIDEOCODEC_PICTURE& picture, const Out& q)
    {
        const pmk::Slot& s = q.slot;
        const int bytes = m_bits > 8 ? 2 : 1;
        const int w = m_outW, h = m_outH, cw = w / 2, ch = h / 2;
#if PM_KODI22
        const bool semi = true;
        picture.videoFormat = m_bits > 8 ? VIDEOCODEC_FORMAT_P010 : VIDEOCODEC_FORMAT_NV12;
#else
        const bool semi = false;
        picture.videoFormat = m_bits > 8 ? VIDEOCODEC_FORMAT_YUV420P10 : VIDEOCODEC_FORMAT_I420;
#endif
        picture.width = uint32_t(w);
        picture.height = uint32_t(h);
        picture.planeOffsets[0] = 0;
        picture.stride[0] = uint32_t(w * bytes);
        picture.planeOffsets[1] = picture.stride[0] * uint32_t(h);
        if (semi) {
            picture.stride[1] = uint32_t(cw * 2 * bytes);
            picture.stride[2] = 0;
            picture.planeOffsets[2] = 0;
            picture.decodedDataSize = size_t(picture.planeOffsets[1]) + size_t(picture.stride[1]) * size_t(ch);
        } else {
            picture.stride[1] = picture.stride[2] = uint32_t(cw * bytes);
            picture.planeOffsets[2] = picture.planeOffsets[1] + picture.stride[1] * uint32_t(ch);
            picture.decodedDataSize = size_t(picture.planeOffsets[2]) + size_t(picture.stride[2]) * size_t(ch);
        }
        picture.pts = s.pts;
        if (!GetFrameBuffer(picture)) { Log(ADDON_LOG_WARNING, "Kodi gave no frame buffer"); return VC_ERROR; }
        uint8_t* const dst[3] = {picture.decodedData + picture.planeOffsets[0], picture.decodedData + picture.planeOffsets[1],
                                 semi ? nullptr : picture.decodedData + picture.planeOffsets[2]};
        const int ds[3] = {int(picture.stride[0]), int(picture.stride[1]), int(picture.stride[2])};
        std::string err;
        if (!m_pc->Read(q.pc, dst, ds, semi, err) && !m_warned) { Log(ADDON_LOG_WARNING, "pushcore readback: %s", err.c_str()); m_warned = true; }
        ++m_emitted;
        Log(ADDON_LOG_DEBUG, "out pts=%lld real=%d t=%.3f", static_cast<long long>(s.pts), s.real ? 1 : 0, double(s.t));
        if ((m_emitted % 600) == 0)
            Log(ADDON_LOG_INFO, "%llu pictures out, pushcore delivered %llu generated frames (%llu missing: the real frame shown)",
                static_cast<unsigned long long>(m_emitted), static_cast<unsigned long long>(m_pc->Delivered()),
                static_cast<unsigned long long>(m_pc->Missed()));
        return VC_PICTURE;
    }
#endif

    static bool Windows()
    {
#if defined(_WIN32)
        return true;
#else
        return false;
#endif
    }
    // the GPU engine's layout for Kodi's picture (planar, or NV12 / P010 when the engine was set up for it)
    bool EngineLayout()
    {
        if (!m_engine || !m_engine->IsGpu() || m_test2x) return false;
        if (!m_layoutKnown) { m_layoutKnown = m_engine->Layout(m_layout); }
        return m_layoutKnown;
    }
    bool EngineSemi() { return EngineLayout() && m_cfg.semiPlanar && PM_KODI22; }
    bool DmaPath() const { return m_dmaOk && !m_zcOff; }

    // Kodi's system-memory frame buffer as the engine's output (VK_EXT_external_memory_host): the picture starts on the
    // next aligned address inside the buffer (planeOffsets move with it), and that aligned range is imported. Kodi's
    // pool recycles its buffers for the life of this decoder, so the imports are cached by address and all released
    // with the decoder, on Reset and on a size change (before Kodi can free a buffer).
    int HostTarget(VIDEOCODEC_PICTURE& picture, uint64_t align)
    {
        const uintptr_t base = reinterpret_cast<uintptr_t>(picture.decodedData);
        const uintptr_t start = (base + align - 1) / align * align;
        const uint64_t size = (m_layout.size + align - 1) / align * align;
        if (start + size > base + picture.decodedDataSize) return -1;
        const uint32_t pad = uint32_t(start - base);
        picture.planeOffsets[0] = pad;
        picture.planeOffsets[1] = pad + uint32_t(m_layout.offU);
        if (picture.planeOffsets[2]) picture.planeOffsets[2] = pad + uint32_t(m_layout.offV);
        const auto key = std::make_pair(uint64_t(start), size);
        auto it = m_hostImports.find(key);
        if (it != m_hostImports.end()) return it->second;
        std::string err;
        const int id = m_engine->ImportHost(reinterpret_cast<void*>(start), size, err);
        if (id < 0) {
            Log(ADDON_LOG_INFO, "in-place output: Kodi's buffer cannot be imported here (%s): copy path", err.c_str());
            m_hostOff = true;
            return -1;
        }
        if (m_hostImports.empty()) Log(ADDON_LOG_INFO, "in-place output: the engine writes into Kodi's system-memory frame buffers");
        m_hostImports[key] = id;
        return id;
    }

    // a source frame (engine layout planar) into Kodi's NV12 / P010 picture on the CPU
    void PackSemi(const VIDEOCODEC_PICTURE& picture, const Planes* src, int ow, int oh)
    {
        const int ocw = (ow + 1) / 2, och = (oh + 1) / 2;
        const int sh = m_bits > 8 ? 16 - m_bits : 0;
        uint8_t* y = picture.decodedData + picture.planeOffsets[0];
        uint8_t* uv = picture.decodedData + picture.planeOffsets[1];
        for (int r = 0; r < oh && r < m_h; ++r) {
            if (m_bits > 8) {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(src->data[0] + src->stride[0] * r);
                uint16_t* d = reinterpret_cast<uint16_t*>(y + size_t(picture.stride[0]) * size_t(r));
                for (int x = 0; x < ow && x < m_w; ++x) d[x] = uint16_t(s[x] << sh);
            } else {
                std::memcpy(y + size_t(picture.stride[0]) * size_t(r), src->data[0] + src->stride[0] * r, size_t(std::min(ow, m_w)));
            }
        }
        for (int r = 0; r < och && r < (m_h + 1) / 2; ++r)
            for (int x = 0; x < ocw && x < (m_w + 1) / 2; ++x) {
                if (m_bits > 8) {
                    const uint16_t* u = reinterpret_cast<const uint16_t*>(src->data[1] + src->stride[1] * r);
                    const uint16_t* v = reinterpret_cast<const uint16_t*>(src->data[2] + src->stride[2] * r);
                    uint16_t* d = reinterpret_cast<uint16_t*>(uv + size_t(picture.stride[1]) * size_t(r));
                    d[2 * x] = uint16_t(u[x] << sh); d[2 * x + 1] = uint16_t(v[x] << sh);
                } else {
                    uint8_t* d = uv + size_t(picture.stride[1]) * size_t(r);
                    d[2 * x] = src->data[1][src->stride[1] * r + x]; d[2 * x + 1] = src->data[2][src->stride[2] * r + x];
                }
            }
    }

    // zero copy (Kodi 22 on Linux GBM/Wayland, GPU engine with dma-buf import): Kodi's frame buffers are dma-bufs
    // (DRM-PRIME, get_frame_buffer_platform_handle); laid out like the engine's output, the engine writes into them
    // directly. Anything unexpected switches to the copy path for good.
    bool ZeroCopyLayout()
    {
#if PM_KODI22 && defined(__linux__) && !defined(__ANDROID__)
        if (!m_dmaOk || m_zcOff || !EngineLayout() || !m_engine->CanImport() || std::getenv("PUSHMPC_NO_ZERO_COPY")) return false;
        return true;
#else
        return false;
#endif
    }
    int ZeroCopyTarget(const VIDEOCODEC_PICTURE& picture)
    {
#if PM_KODI22 && defined(__linux__) && !defined(__ANDROID__)
        if (!ZeroCopyLayout()) return -1;
        VIDEOCODEC_PLATFORM_BUFFER pb{};
        if (!GetFrameBufferPlatformHandle(picture.videoBufferHandle, pb) || pb.type != VIDEOCODEC_PLATFORM_BUFFER_DRM_PRIME || !pb.handle) {
            if (!m_zcNoted) { Log(ADDON_LOG_INFO, "zero copy: Kodi's frame buffers are system memory here (X11 or no dma-buf allocator): copy path"); m_zcNoted = true; }
            m_zcOff = true;
            return -1;
        }
        const auto* d = static_cast<const KODI_DRM_FRAME_DESCRIPTOR*>(pb.handle);
        // Kodi's CVideoBufferDMA leaves the object size at 0: the dma-buf's own size
        uint64_t objSize = d->nb_objects >= 1 ? uint64_t(d->objects[0].size) : 0;
        if (!objSize && d->nb_objects >= 1 && d->objects[0].fd >= 0) {
            const off_t end = lseek(d->objects[0].fd, 0, SEEK_END);
            if (end > 0) objSize = uint64_t(end);
            lseek(d->objects[0].fd, 0, SEEK_SET);
        }
        // planar (3 planes: Y, U, V) or the engine's semi-planar P010 / NV12 (2 planes: Y, interleaved UV)
        const bool semi = EngineSemi();
        const auto& L = d->layers[0];
        const bool layoutOk = d->nb_objects == 1 && d->objects[0].fd >= 0 && objSize >= m_layout.size && d->nb_layers >= 1 &&
                              L.nb_planes == (semi ? 2 : 3) && L.planes[0].offset == 0 && L.planes[1].offset == m_layout.offU &&
                              (semi || L.planes[2].offset == m_layout.offV) &&
                              int(L.planes[0].pitch) == m_layout.pitchY && int(L.planes[1].pitch) == m_layout.pitchC;
        if (!layoutOk) {
            const auto& P = d->layers[0].planes;
            Log(ADDON_LOG_WARNING, "zero copy: Kodi's dma-buf layout differs (objects %u size %llu, layers %u, planes %u, offsets %llu/%llu/%llu "
                "pitches %lld/%lld; engine size %llu offsets 0/%llu/%llu pitches %d/%d): copy path", d->nb_objects,
                static_cast<unsigned long long>(objSize), d->nb_layers, d->layers[0].nb_planes, static_cast<unsigned long long>(P[0].offset),
                static_cast<unsigned long long>(P[1].offset), static_cast<unsigned long long>(P[2].offset), static_cast<long long>(P[0].pitch),
                static_cast<long long>(P[1].pitch), static_cast<unsigned long long>(m_layout.size), static_cast<unsigned long long>(m_layout.offU),
                static_cast<unsigned long long>(m_layout.offV), m_layout.pitchY, m_layout.pitchC);
            m_zcOff = true;
            return -1;
        }
        const int fd = d->objects[0].fd;
        struct stat st{};
        if (fstat(fd, &st) != 0) { m_zcOff = true; return -1; }
        const auto key = std::make_pair(uint64_t(st.st_dev), uint64_t(st.st_ino));
        auto it = m_imports.find(key);
        if (it != m_imports.end()) return it->second;
        std::string err;
        const int id = m_engine->Import(fd, objSize, err);
        if (id < 0) {
            Log(ADDON_LOG_WARNING, "zero copy: import of Kodi's dma-buf failed (%s): copy path", err.c_str());
            m_zcOff = true;
            return -1;
        }
        if (m_imports.empty()) Log(ADDON_LOG_INFO, "zero copy: the engine writes into Kodi's dma-buf frame buffers");
        m_imports[key] = id;
        return id;
#else
        (void)picture;
        return -1;
#endif
    }
    // Kodi on Wayland/GBM registers a dma-buf pool first in its buffer manager, so the add-on's frame buffers can be
    // DRM-PRIME even though it asked for a CPU format. Only Kodi's DRM-PRIME renderer shows those (GLES, with
    // videoplayer.useprimedecoder on); its other renderers show nothing or crash (desktop GL: Kodi issue 29344). So,
    // unless the inputstream found that renderer (DecideFrameBuffers), the dma-buf pool is configured with a decoy size
    // once (the manager reuses a pool only for the same format and size), and every real request then comes from a
    // system-memory pool. A dma-buf that still arrives is given back and asked for again.
    void CheckBufferPool(const VIDEOCODEC_PICTURE& real)
    {
#if defined(__linux__) && !defined(__ANDROID__)   // Kodi 21 has the same dma-buf pool on Wayland/GBM
        if (m_poolChecked) return;
        m_poolChecked = true;
        // dma-bufs as the inputstream decided (allocator, Kodi's DRM-PRIME renderer, EGL format), and 10-bit only as the
        // engine's P010 (a planar 10-bit dma-buf depends on Kodi's libdrm and is not what its renderer is used to)
        m_dmaOk = m_in->DmaBufs() && (m_bits == 8 || EngineSemi());
        Log(ADDON_LOG_INFO, "frame buffers: %s", m_dmaOk ? "dma-buf allowed" : "system memory");
        if (m_dmaOk) return;
        VIDEOCODEC_PICTURE d{};
        // always 8-bit I420, a format the dma-buf pool knows (DRM_FORMAT_YUV420): a 10-bit request may translate to no
        // fourcc there, which leaves the pool unconfigured (and Kodi stalls or crashes on its buffers)
        d.videoFormat = VIDEOCODEC_FORMAT_I420;
        (void)real;
        d.width = 16; d.height = 16;
        d.stride[0] = 32; d.stride[1] = d.stride[2] = 16;
        d.planeOffsets[0] = 0; d.planeOffsets[1] = 512; d.planeOffsets[2] = 768;
        d.decodedDataSize = 4096;   // never a real picture's size
        if (GetFrameBuffer(d)) ReleaseFrameBuffer(d.videoBufferHandle);
#else
        (void)real;
#endif
    }
    bool KeepSysMemIfNeeded(VIDEOCODEC_PICTURE& picture)
    {
#if PM_KODI22 && defined(__linux__) && !defined(__ANDROID__)
        if (m_dmaOk) return true;
        for (int attempt = 0; attempt < 2; ++attempt) {
            VIDEOCODEC_PLATFORM_BUFFER pb{};
            if (!GetFrameBufferPlatformHandle(picture.videoBufferHandle, pb) || pb.type != VIDEOCODEC_PLATFORM_BUFFER_DRM_PRIME) return true;
            Log(ADDON_LOG_WARNING, "Kodi handed out a dma-buf frame buffer its renderer cannot take: asking for system memory");
            ReleaseFrameBuffer(picture.videoBufferHandle);
            picture.videoBufferHandle = nullptr;
            picture.decodedDataSize += 4096;   // a size no dma-buf pool is configured for
            if (!GetFrameBuffer(picture)) return false;
        }
        return true;
#else
        (void)picture;
        return true;
#endif
    }

    void ReleaseImports()
    {
        if (m_engine) {
            for (auto& kv : m_imports) m_engine->ReleaseImport(kv.second);
            for (auto& kv : m_hostImports) m_engine->ReleaseImport(kv.second);
        }
        m_imports.clear();
        m_hostImports.clear();
        m_layoutKnown = false;
    }

    // planar 10-bit (low bits) into Kodi's P010 buffer (high bits, U and V interleaved)
    void PackP010(const VIDEOCODEC_PICTURE& picture, int ow, int oh)
    {
        const int ocw = (ow + 1) / 2, och = (oh + 1) / 2;
        for (int y = 0; y < oh; ++y) {
            const uint16_t* s = reinterpret_cast<const uint16_t*>(m_packTmp.data[0] + m_packTmp.stride[0] * y);
            uint16_t* d = reinterpret_cast<uint16_t*>(picture.decodedData + picture.planeOffsets[0] + size_t(picture.stride[0]) * size_t(y));
            for (int x = 0; x < ow; ++x) d[x] = uint16_t(s[x] << 6);
        }
        for (int y = 0; y < och; ++y) {
            const uint16_t* u = reinterpret_cast<const uint16_t*>(m_packTmp.data[1] + m_packTmp.stride[1] * y);
            const uint16_t* v = reinterpret_cast<const uint16_t*>(m_packTmp.data[2] + m_packTmp.stride[2] * y);
            uint16_t* d = reinterpret_cast<uint16_t*>(picture.decodedData + picture.planeOffsets[1] + size_t(picture.stride[1]) * size_t(y));
            for (int x = 0; x < ocw; ++x) { d[2 * x] = uint16_t(u[x] << 6); d[2 * x + 1] = uint16_t(v[x] << 6); }
        }
    }

    void Teardown()
    {
        if (m_held.Repeats()) Log(ADDON_LOG_INFO, "held frames: %llu repeats waited for the next drawing, %llu stills",
                                  static_cast<unsigned long long>(m_held.Repeats()), static_cast<unsigned long long>(m_held.Stills()));
        if (m_zeroCopied) Log(ADDON_LOG_INFO, "zero copy: %llu pictures written in place", static_cast<unsigned long long>(m_zeroCopied));
        ReleaseImports();
#if defined(__ANDROID__) && defined(PM_AHB)
        m_ahb.reset();
#endif
#if defined(_WIN32)
        if (m_pc) Log(ADDON_LOG_INFO, "pushcore: %llu generated frames delivered, %llu missing (the real frame shown)",
                      static_cast<unsigned long long>(m_pc->Delivered()), static_cast<unsigned long long>(m_pc->Missed()));
#endif
        m_engine.reset();
        if (m_sws) sws_freeContext(m_sws);
        if (m_swsOut) sws_freeContext(m_swsOut);
        if (m_swsHdr) sws_freeContext(m_swsHdr);
        m_sws = m_swsOut = m_swsHdr = nullptr;
        av_frame_free(&m_frame);
        av_frame_free(&m_sw);
        av_packet_free(&m_pkt);
        avcodec_free_context(&m_ctx);
    }

    CPushInputStream* m_in = nullptr;
    pushmpc::content::ContentDetector m_content;   // what the picture is (decoder thread)
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    std::unique_ptr<pushmpc::content::ContentModel> m_contentModel;   // the image model's thread, gone with the decoder
    double m_contentModelNext = -1;
#endif
    int m_contentCls = 0;
    bool m_contentCg = false;
    pm::AnimeKeepUp m_animeLate;        // Auto's anime upscaler keeps up on the engines route (PushMpcAnimeKeepUp.h)
    bool m_lastPushed = false;          // the last frame reached the engine (its anime time is this frame's)
    pmk::AnimeAutoSwitch m_animeAuto;   // Auto's anime upscaler: follows the measured class and its DrawnPolicy
    AVCodecContext* m_ctx = nullptr;
    AVFrame* m_frame = nullptr;
    AVFrame* m_sw = nullptr;
    AVPacket* m_pkt = nullptr;
    AVPixelFormat m_hwFmt = AV_PIX_FMT_NONE;
    bool m_hw = false;
    bool m_drained = false;
    SwsContext* m_sws = nullptr;
    SwsContext* m_swsOut = nullptr;
    SwsContext* m_swsHdr = nullptr;
    pmk::ToneMapper m_tm;
    bool m_toneMap = false;
    pmk::EngineCfg m_cfg;
    std::unique_ptr<pmk::IEngine> m_engine;
    bool HaveAhb() const
    {
#if defined(__ANDROID__) && defined(PM_AHB)
        return m_ahb != nullptr;
#else
        return false;
#endif
    }
    bool m_gpuFrames = false;   // frames reach the engine on the GPU (no CPU planes: real pictures come from the engine)
#if defined(__ANDROID__) && defined(PM_AHB)
    std::unique_ptr<pmk::AhbDecoder> m_ahb;
    pmk::AhbImporter m_importer;
#endif
    bool m_upscaled = false, m_test2x = false, m_warned = false;
    int m_w = 0, m_h = 0, m_bits = 8, m_k = 1, m_outW = 0, m_outH = 0;
    int m_kOpen = 1;   // the multiplier as decided at the open: a swapped engine is clamped from it (a swap back restores it)
    bool m_force8 = false;
    double m_frameUs = 0;
    Planes m_pic[2];
    Planes m_gen;
    Planes m_packTmp;
    Planes m_hdrTmp;
    pmk::OutLayout m_layout;
    std::map<std::pair<uint64_t, uint64_t>, int> m_imports;
    bool m_zcOff = false, m_zcNoted = false, m_poolChecked = false, m_dmaOk = false, m_hostOff = false, m_layoutKnown = false;
    std::map<std::pair<uint64_t, uint64_t>, int> m_hostImports;
    unsigned long long m_zeroCopied = 0;
    int m_packW = 0, m_packH = 0;
    int m_prevSlot = 0;
    int64_t m_prevPts = 0;
    bool m_havePrev = false;
    int m_prevPc = -1;   // the pushcore ring slice of the previous frame (-1: none)
#if defined(_WIN32)
    std::unique_ptr<pmk::PushcoreRoute> m_pc;
    // AllOut: a picture waiting for pushcore (pc: its ring slice once in; fallback: the decoded frame of its pair)
    struct Pend { pmk::Slot s; int pic = 0; int fallback = -1; int pc = -1; int age = 0; };
    std::deque<Pend> m_pend;
    pmk::PushcoreContentGate m_pcGate;   // when the measured class goes to pushcore (win_anime_route.h)
#endif
    pmk::HeldCadence m_held;   // held frames: the pictures per source frame (cadence.h)
    std::deque<Out> m_queue;
    unsigned long long m_emitted = 0, m_generated = 0;
    int m_packets = 0;
};

ADDON_STATUS CPushInputStream::CreateInstance(const kodi::addon::IInstanceInfo& instance, KODI_ADDON_INSTANCE_HDL& hdl)
{
    if (instance.IsType(ADDON_INSTANCE_VIDEOCODEC)) {
        hdl = new CPushVideoCodec(instance, this);
        return ADDON_STATUS_OK;
    }
    return ADDON_STATUS_NOT_IMPLEMENTED;
}

// ======================================================================================================= the add-on
class CPushAddon : public kodi::addon::CAddonBase
{
public:
    // Kodi loads an add-on's settings at the first read, without a lock, and opens a file it has not played before on two
    // threads at once (the player and its stream-detail probe): two first reads in Open() collided, and one thread died or
    // got default values, so a switched-off add-on processed the video. Create() runs under Kodi's instance lock, before
    // any instance exists: after this read every later one finds the settings loaded.
    ADDON_STATUS Create() override
    {
        const Settings s = Settings::Read();
        Log(ADDON_LOG_INFO, "settings loaded: %s", !s.readable ? "Kodi could not read them" : s[ks::kKodi_enable] ? "on" : "off");
        return ADDON_STATUS_OK;
    }
    ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance, KODI_ADDON_INSTANCE_HDL& hdl) override
    {
        if (instance.IsType(ADDON_INSTANCE_INPUTSTREAM)) {
            hdl = new CPushInputStream(instance);
            return ADDON_STATUS_OK;
        }
        return ADDON_STATUS_NOT_IMPLEMENTED;
    }
};

} // namespace

ADDONCREATOR(CPushAddon)
