// container.cpp: Kodi's file layer under FFmpeg's demuxer (local paths, smb://, nfs://, special:// ... all go through it)
#include "adapter.h"
#include "../../../logic/auto/plan_types.h"   // CodecEfficiency
#include "../../../logic/content/bit_rate.h"

namespace pmkodi {

int KodiIo::Read(void* opaque, uint8_t* buf, int size)
{
    auto* io = static_cast<KodiIo*>(opaque);
    const ssize_t n = io->file.Read(buf, size_t(size));
    if (n < 0) return AVERROR(EIO);
    return n == 0 ? AVERROR_EOF : int(n);
}
int64_t KodiIo::Seek(void* opaque, int64_t pos, int whence)
{
    auto* io = static_cast<KodiIo*>(opaque);
    if (whence & AVSEEK_SIZE) return io->file.GetLength();
    whence &= ~AVSEEK_FORCE;
    return io->file.Seek(pos, whence);
}

namespace {
constexpr int kMsUs = 1000;   // a millisecond in us
bool Reported(AVMediaType t) { return t == AVMEDIA_TYPE_VIDEO || t == AVMEDIA_TYPE_AUDIO || t == AVMEDIA_TYPE_SUBTITLE; }
double ToUs(const InputSys* in, int64_t ts, AVRational tb)
{
    if (ts == AV_NOPTS_VALUE) return kNoPts;
    return double(av_rescale_q(ts, tb, kUs) - in->file.startUs);
}
const AVChapter* Chapter(const InputSys* in, int ch)
{
    return !in->file.fmt || ch < 1 || unsigned(ch) > in->file.fmt->nb_chapters ? nullptr : in->file.fmt->chapters[ch - 1];
}
void Rewind(InputSys* in)
{
    av_seek_frame(in->file.fmt, -1, in->file.fmt->start_time != AV_NOPTS_VALUE ? in->file.fmt->start_time : 0, AVSEEK_FLAG_BACKWARD);
    avformat_flush(in->file.fmt);
}
} // namespace

// MKV font attachments, as Kodi's own demuxer handles them (DVDDemuxFFmpeg.cpp, AVMEDIA_TYPE_ATTACHMENT): written to
// special://temp/fonts/, the folder libass loads when Kodi opens the subtitle stream, so styled subtitles keep their fonts
void FileFonts(InputSys* in)
{
    static const char* kFontTypes[] = {"application/x-truetype-font", "application/vnd.ms-opentype", "application/x-font-ttf",
                                       "application/x-font", "application/font-sfnt", "font/collection", "font/otf", "font/sfnt", "font/ttf"};
    const std::string dir = "special://temp/fonts/";
    int written = 0;
    for (unsigned i = 0; i < in->file.fmt->nb_streams; ++i) {
        const AVStream* st = in->file.fmt->streams[i];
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

bool FileOpen(InputSys* in, const std::string& url)
{
    // as Kodi's own file input opens files: Kodi's read cache only for network sources. Kodi also opens add-on inputs on its
    // GUI thread (stream-detail probes), where a cached seek can wait on the cache thread for good.
    const bool local = url.find("://") == std::string::npos || url.rfind("file://", 0) == 0 || url.rfind("special://", 0) == 0;
    const unsigned flags = ADDON_READ_TRUNCATED | ADDON_READ_BITRATE | ADDON_READ_CHUNKED | (local ? ADDON_READ_NO_CACHE : ADDON_READ_AUDIO_VIDEO);
    if (!in->file.io.file.OpenFile(url, flags)) {
        Log(ADDON_LOG_ERROR, "cannot open %s", url.c_str());
        return false;
    }
    constexpr int kIoBuf = 1 << 16;
    auto* buf = static_cast<uint8_t*>(av_malloc(kIoBuf));
    in->file.avio = avio_alloc_context(buf, kIoBuf, 0, &in->file.io, &KodiIo::Read, nullptr, &KodiIo::Seek);
    in->file.fmt = avformat_alloc_context();
    in->file.fmt->pb = in->file.avio;
    in->file.fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    int r = avformat_open_input(&in->file.fmt, url.c_str(), nullptr, nullptr);
    if (r < 0) {
        Log(ADDON_LOG_ERROR, "avformat_open_input: %s", FfErr(r).c_str());
        in->file.fmt = nullptr;
        return false;
    }
    r = avformat_find_stream_info(in->file.fmt, nullptr);
    if (r < 0) Log(ADDON_LOG_WARNING, "avformat_find_stream_info: %s", FfErr(r).c_str());
    in->file.startUs = in->file.fmt->start_time != AV_NOPTS_VALUE ? in->file.fmt->start_time : 0;
    in->file.videoIndex = av_find_best_stream(in->file.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    for (unsigned i = 0; i < in->file.fmt->nb_streams; ++i) {
        const AVMediaType t = in->file.fmt->streams[i]->codecpar->codec_type;
        if (Reported(t)) in->file.ids.push_back(i + 1);
        // reported streams start enabled, as with Kodi's own demuxer (stream-detail and thumbnail probes never enable any)
        in->file.fmt->streams[i]->discard = Reported(t) ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    in->file.url = url;
    return true;
}

void FileClose(InputSys* in)
{
    av_packet_free(&in->file.held);
    if (in->file.fmt) avformat_close_input(&in->file.fmt);
    if (in->file.avio) { av_freep(&in->file.avio->buffer); avio_context_free(&in->file.avio); }
    in->file.io.file.Close();
}

const std::vector<unsigned int>& FileIds(const InputSys* in) { return in->file.ids; }
const AVStream* FileStream(const InputSys* in, int streamid)
{
    return !in->file.fmt || streamid < 1 || unsigned(streamid) > in->file.fmt->nb_streams ? nullptr : in->file.fmt->streams[streamid - 1];
}
bool FileIsVideo(const InputSys* in, int streamid) { return streamid - 1 == in->file.videoIndex; }
const AVStream* FileVideo(const InputSys* in) { return in->file.fmt && in->file.videoIndex >= 0 ? in->file.fmt->streams[in->file.videoIndex] : nullptr; }
void FileEnable(InputSys* in, int streamid, bool enable)
{
    if (FileStream(in, streamid)) in->file.fmt->streams[streamid - 1]->discard = enable ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
}
void FileFlush(InputSys* in)
{
    av_packet_free(&in->file.held);
    if (in->file.fmt) avformat_flush(in->file.fmt);
}

DEMUX_PACKET* FileRead(InputSys* in, kodi::addon::CInstanceInputStream& kodi)
{
    if (!in->file.fmt) return nullptr;
    const bool again = in->file.held != nullptr;
    AVPacket* pkt = again ? std::exchange(in->file.held, nullptr) : av_packet_alloc();
    for (bool have = again;; have = false) {
        const int r = have ? 0 : av_read_frame(in->file.fmt, pkt);
        if (r < 0) {
            av_packet_free(&pkt);
            if (r != AVERROR_EOF) Log(ADDON_LOG_WARNING, "av_read_frame: %s", FfErr(r).c_str());
            return nullptr;   // end of stream
        }
        const AVStream* st = in->file.fmt->streams[pkt->stream_index];
        if (st->discard == AVDISCARD_ALL) { av_packet_unref(pkt); continue; }
        // Kodi chooses the decoder when a stream opens: the change goes in front of a key picture, which the new decoder starts from
        if (!again && FileIsVideo(in, pkt->stream_index + 1) && (pkt->flags & AV_PKT_FLAG_KEY) && PlanLate(in)) {
            DEMUX_PACKET* change = kodi.AllocateDemuxPacket(0);
            if (change) { change->iStreamId = DEMUX_SPECIALID_STREAMCHANGE; in->file.held = pkt; return change; }
        }
        if (in->file.reads++ == 0) Log(ADDON_LOG_DEBUG, "first packet read");
        DEMUX_PACKET* dp = kodi.AllocateDemuxPacket(pkt->size);
        if (!dp) { av_packet_free(&pkt); return nullptr; }
        if (pkt->size) std::memcpy(dp->pData, pkt->data, size_t(pkt->size));
        dp->iSize = pkt->size;
        dp->iStreamId = pkt->stream_index + 1;
        dp->pts = ToUs(in, pkt->pts, st->time_base);
        dp->dts = ToUs(in, pkt->dts, st->time_base);
        dp->duration = pkt->duration > 0 ? double(av_rescale_q(pkt->duration, st->time_base, kUs)) : 0.0;
        av_packet_free(&pkt);
        return dp;
    }
}

bool FileSeek(InputSys* in, double timeMs, bool backwards, double& startpts)
{
    if (!in->file.fmt) return false;
    Log(ADDON_LOG_DEBUG, "seek to %.0f ms", timeMs);
    // Kodi calls the seek with no startpts (CDVDDemuxClient::SeekTime from DVDFileInfo's stream-detail and thumbnail
    // probes passes nullptr) and the dev kit binds *nullptr to this reference: never write through it then. The
    // check lives in another translation unit so the compiler cannot assume a reference is never null.
    double* const out = pmk::NonNull(&startpts) ? &startpts : nullptr;
    if (timeMs <= 0 && in->file.reads == 0) { if (out) *out = 0; return true; }   // nothing read yet: already at the start
    av_packet_free(&in->file.held);
    const int64_t target = int64_t(timeMs * 1000.0) + in->file.startUs;
    const int r = av_seek_frame(in->file.fmt, -1, target, backwards ? AVSEEK_FLAG_BACKWARD : 0);
    if (r < 0) {
        Log(ADDON_LOG_WARNING, "seek to %.0f ms: %s", timeMs, FfErr(r).c_str());
        return false;
    }
    Log(ADDON_LOG_DEBUG, "seek done");
    if (out) *out = timeMs * 1000.0;
    return true;
}

int64_t FileDuration(const InputSys* in) { return !in->file.fmt ? -1 : in->file.fmt->duration > 0 ? in->file.fmt->duration : 0; }
double FileBits(const InputSys* in)
{
    const AVStream* st = FileVideo(in);
    if (!st) return 0;
    const AVCodecParameters* p = st->codecpar;
    const AVCodecTag* const tags[] = { avformat_get_riff_video_tags(), nullptr };   // the names Windows has for codecs, as CodecEfficiency reads them
    AVFormatContext* f = in->file.fmt;
    const double own = double(p->bit_rate);
    const double bits = own > pm::content::kLeastBits ? own : pm::content::FileVideoBits(f->pb ? double(avio_size(f->pb)) : 0, double(FileDuration(in)) / AV_TIME_BASE);
    return bits * pm::CodecEfficiency(av_codec_get_tag(tags, p->codec_id));
}
bool FileHasChapter(const InputSys* in, int ch) { return Chapter(in, ch) != nullptr; }
int FileChapters(const InputSys* in) { return in->file.fmt ? int(in->file.fmt->nb_chapters) : 0; }
const char* FileChapterName(const InputSys* in, int ch)
{
    const AVChapter* c = Chapter(in, ch);
    const AVDictionaryEntry* t = c ? av_dict_get(c->metadata, "title", nullptr, 0) : nullptr;
    return t ? t->value : nullptr;
}
int64_t FileChapterMs(const InputSys* in, int ch)
{
    const AVChapter* c = Chapter(in, ch);
    return c ? (av_rescale_q(c->start, c->time_base, kUs) - in->file.startUs) / kMsUs : 0;
}

bool ProbeFrames(InputSys* in, int packets, int threads, const std::function<bool()>& more, const std::function<void(const AVFrame*)>& frame)
{
    AVStream* st = in->file.fmt->streams[in->file.videoIndex];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) return false;
    AVCodecContext* ctx = avcodec_alloc_context3(dec);
    avcodec_parameters_to_context(ctx, st->codecpar);
    ctx->thread_count = threads;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frm = av_frame_alloc();
    const AVDiscard saved = st->discard;
    st->discard = AVDISCARD_DEFAULT;
    if (avcodec_open2(ctx, dec, nullptr) >= 0) {
        for (int n = 0; n < packets && more(); ++n) {
            if (av_read_frame(in->file.fmt, pkt) < 0) break;
            if (pkt->stream_index == in->file.videoIndex && avcodec_send_packet(ctx, pkt) >= 0)
                while (avcodec_receive_frame(ctx, frm) >= 0) {
                    frame(frm);
                    av_frame_unref(frm);
                }
            av_packet_unref(pkt);
        }
    }
    st->discard = saved;
    Rewind(in);
    av_frame_free(&frm);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    return true;
}

} // namespace pmkodi
