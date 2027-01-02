// container.cpp: Kodi's file layer under FFmpeg's demuxer (local paths, smb://, nfs://, special:// ... all go through it)
#include "adapter.h"
#include "../../../logic/auto/plan_types.h"   // CodecEfficiency
#include "../../../logic/content/bit_rate.h"
extern "C" {
#include <libavutil/parseutils.h>
}

namespace pmkodi {

int KodiIo::Read(void* opaque, uint8_t* buf, int size)
{
    auto* io = static_cast<KodiIo*>(opaque);
    if (io->stop && *io->stop) return AVERROR_EXIT;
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
constexpr double kStillUs = 5e5;   // a picture that lasts longer stands still: from there on the film is quiet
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
int NextPacket(InputSys* in, AVPacket* pkt)
{
    if (in->file.ahead.empty()) return av_read_frame(in->file.fmt, pkt);
    av_packet_move_ref(pkt, in->file.ahead.front());
    av_packet_free(&in->file.ahead.front());
    in->file.ahead.pop_front();
    return 0;
}
void DropRead(InputSys* in)   // the film goes on at another place
{
    av_packet_free(&in->file.held);
    for (AVPacket*& p : in->file.ahead) av_packet_free(&p);
    in->file.ahead.clear();
}
// A word about the main video in its place behind the packets it is about (DecoderSend): an empty packet without a time. Kodi 21 and 22 hand it on in order and drop it with the others at a
// seek; a flag would be ahead of the seconds Kodi has read. Two words, each told once: its end, which has to be proven, since the decoder gives its references up for it; and a pause
// (recoveryPoint, which only Kodi's own decoder reads, and that one never gets a word), no more than a guess that nothing follows soon
DEMUX_PACKET* VideoWord(InputSys* in, kodi::addon::CInstanceInputStream& kodi, bool InFile::Video::* told)
{
    InFile::Video& v = in->file.video;
    DEMUX_PACKET* const word = v.over || v.*told || !PlanOurs(in) ? nullptr : kodi.AllocateDemuxPacket(0);
    if (!word) return nullptr;
    v.*told = true;
    word->iStreamId = in->file.videoIndex + 1; word->pts = word->dts = kNoPts; word->recoveryPoint = told == &InFile::Video::pause;
    return word;
}
// proven: the file has an index of all of the track's pictures (mp4, AVI), and the last of them is read
bool VideoIndexDone(const InputSys* in)
{
    if (!FileVideo(in) || in->file.video.over || in->file.video.ts == AV_NOPTS_VALUE) return false;
    AVStream* const st = in->file.fmt->streams[in->file.videoIndex]; const int n = avformat_index_get_entries_count(st);
    return st->nb_frames > 0 && n >= st->nb_frames && avformat_index_get_entry(st, n - 1)->timestamp <= in->file.video.ts;
}
// a sound track goes on without the video (one picture and a song, a screen recording in which nothing moves). The quiet is that track's own way since the last picture, without the jumps in it:
// behind a cut in a recording the sound may come first, at another time. True: it is long enough to say a word
bool VideoQuiet(InputSys* in, const AVPacket& p)
{
    constexpr double kQuiet = 2e6, kJump = 1e6;   // us; quiet: less than Kodi reads ahead (4 s, Kodi 21: 8 s)
    InFile::Video& v = in->file.video; const AVStream* const other = in->file.fmt->streams[p.stream_index];
    const double at = ToUs(in, p.pts, other->time_base);
    if (v.over || v.ts == AV_NOPTS_VALUE || at == kNoPts || other->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || (v.sound >= 0 && v.sound != p.stream_index)) return false;
    if (const double step = at - v.at; v.sound >= 0 && step > 0 && step <= kJump) v.alone += step;
    v.sound = p.stream_index; v.at = at;
    return v.alone >= kQuiet && at >= v.shown + kQuiet;
}
// proven: Matroska's word for how long this track lasts, from the file's zero
bool VideoLasted(const InputSys* in)
{
    constexpr double kSame = 5e5;   // us
    const AVDictionaryEntry* const lasts = av_dict_get(FileVideo(in)->metadata, "DURATION", nullptr, AV_DICT_IGNORE_SUFFIX); int64_t us = 0;
    return lasts && av_parse_time(&us, lasts->value, 1) >= 0 && double(us - in->file.startUs) < in->file.video.ends + kSame;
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

bool Local(const std::string& url) { return url.find("://") == std::string::npos || url.rfind("file://", 0) == 0 || url.rfind("special://", 0) == 0; }

// an address as a log may hold it: how it is asked, whom, and what kind of file. A name, a password or a token stands anywhere else in it (/live/<name>/<password>/1.ts)
std::string AddressName(const std::string& url)
{
    if (Local(url)) return url;
    constexpr size_t kEnding = 6;   // with its dot
    const size_t from = url.find("://") + 3, end = std::min(url.find_first_of("?|#", from), url.size()), path = std::min(url.find('/', from), end), at = url.substr(0, path).rfind('@');
    const size_t host = at == std::string::npos || at < from ? from : at + 1, dot = url.substr(0, end).find_last_of("./");
    const std::string ending = dot > path && dot < end && url[dot] == '.' && end - dot <= kEnding ? url.substr(dot, end - dot) : std::string();
    return url.substr(0, from) + url.substr(host, path - host) + "/*" + (ending.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", 1) == std::string::npos ? ending : std::string());
}

bool FileReach(InputSys* in, const std::string& url)
{
    in->file.url = url;
    // as Kodi's own file input opens files: Kodi's read cache only for network sources. Kodi also opens add-on inputs on its
    // GUI thread (stream-detail probes), where a cached seek can wait on the cache thread for good.
    const unsigned flags = ADDON_READ_TRUNCATED | ADDON_READ_BITRATE | ADDON_READ_CHUNKED | (Local(url) ? ADDON_READ_NO_CACHE : ADDON_READ_AUDIO_VIDEO);
    if (!in->file.io.file.OpenFile(url, flags)) {
        Log(ADDON_LOG_ERROR, "cannot open %s", AddressName(url).c_str());
        return false;
    }
    return true;
}
std::string FileHead(InputSys* in, size_t bytes)
{
    std::string head(bytes, '\0'); size_t have = 0;
    while (have < head.size()) { const ssize_t n = in->file.io.file.Read(head.data() + have, head.size() - have); if (n <= 0) break; have += size_t(n); }
    in->file.io.file.Seek(0, SEEK_SET);
    head.resize(have);
    return head;
}
bool FileDemux(InputSys* in)
{
    in->file.fmt = avformat_alloc_context();
    AVDictionary* options = nullptr;
    if (in->list.is) in->file.avio = ListInto(in, in->file.fmt, &options);
    else {
        constexpr int kIoBuf = 1 << 16;
        in->file.io.stop = &in->file.stop;
        in->file.avio = avio_alloc_context(static_cast<uint8_t*>(av_malloc(kIoBuf)), kIoBuf, 0, &in->file.io, &KodiIo::Read, nullptr, &KodiIo::Seek);
    }
    in->file.fmt->interrupt_callback = { [](void* stop) { return int(*static_cast<const std::atomic<bool>*>(stop)); }, &in->file.stop };
    in->file.fmt->pb = in->file.avio;
    in->file.fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    int r = in->list.is ? avformat_open_input(&in->file.fmt, in->list.url.c_str(), av_find_input_format("hls"), &options) : avformat_open_input(&in->file.fmt, in->file.url.c_str(), nullptr, nullptr);
    av_dict_free(&options);
    if (r < 0) {
        Log(ADDON_LOG_ERROR, "avformat_open_input: %s", FfErr(r).c_str());
        in->file.fmt = nullptr;
        return false;
    }
    r = avformat_find_stream_info(in->file.fmt, nullptr);
    if (r < 0) Log(ADDON_LOG_WARNING, "avformat_find_stream_info: %s", FfErr(r).c_str());
    in->file.startUs = in->file.fmt->start_time != AV_NOPTS_VALUE ? in->file.fmt->start_time : 0;
    in->file.videoIndex = av_find_best_stream(in->file.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (in->file.videoIndex >= 0 && in->file.fmt->streams[in->file.videoIndex]->disposition & AV_DISPOSITION_ATTACHED_PIC) in->file.videoIndex = -1;   // a song's cover is no film
    for (unsigned i = 0; i < in->file.fmt->nb_streams; ++i) {
        const AVMediaType t = in->file.fmt->streams[i]->codecpar->codec_type;
        if (Reported(t)) in->file.ids.push_back(i + 1);
        // reported streams start enabled, as with Kodi's own demuxer (stream-detail and thumbnail probes never enable any)
        in->file.fmt->streams[i]->discard = Reported(t) ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    // Kodi's file layer knows a way back where the server names a length and takes ranges; a list one where it has an end or keeps its first pieces
    in->file.live = in->list.is ? (in->file.fmt->ctx_flags & AVFMTCTX_UNSEEKABLE) != 0 : !Local(in->file.url) && in->file.fmt->duration <= 0 && !in->file.io.file.IoControlGetSeekPossible();
    if (in->file.live) Log(ADDON_LOG_INFO, "a live link: no length, no way back");
    return true;
}

void FileLeave(InputSys* in)
{
    DropRead(in);
    if (in->file.fmt) avformat_close_input(&in->file.fmt);
    if (in->file.avio) { av_freep(&in->file.avio->buffer); avio_context_free(&in->file.avio); }
    in->file.videoIndex = -1;
    in->file.ids.clear();
}
bool FileWhole(InputSys* in)
{
    FileLeave(in);
    if (in->file.io.file.Seek(0, SEEK_SET) == 0) return true;
    in->file.io.file.Close();
    return FileReach(in, in->file.url);
}
void FileClose(InputSys* in) { FileLeave(in); in->file.io.file.Close(); }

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
    if (!in->file.ahead.empty()) return;   // no seek came before (it drops them): the film is at its start, and what was read there is what comes next
    av_packet_free(&in->file.held);
    in->file.video = {};
    if (in->file.fmt) avformat_flush(in->file.fmt);
}

DEMUX_PACKET* FileRead(InputSys* in, kodi::addon::CInstanceInputStream& kodi)
{
    if (!in->file.fmt) return nullptr;
    if (HdrToTell(in)) {
        DEMUX_PACKET* const change = kodi.AllocateDemuxPacket(0);
        if (change) { change->iStreamId = DEMUX_SPECIALID_STREAMCHANGE; return change; }
    }
    if (VideoIndexDone(in)) if (DEMUX_PACKET* const end = VideoWord(in, kodi, &InFile::Video::over)) return end;
    const bool again = in->file.held != nullptr;
    AVPacket* pkt = again ? std::exchange(in->file.held, nullptr) : av_packet_alloc();
    for (bool have = again;; have = false) {
        const int r = have ? 0 : NextPacket(in, pkt);
        if (r < 0) {
            if (r != AVERROR_EOF) Log(ADDON_LOG_WARNING, "av_read_frame: %s", FfErr(r).c_str());
            if (r != AVERROR_EOF && !std::exchange(in->file.failed, true)) continue;   // a damaged place is read over; a second one in a row is the end
            av_packet_free(&pkt);
            return VideoWord(in, kodi, &InFile::Video::over);   // then nothing: the end of the stream
        }
        in->file.failed = false;
        const AVStream* st = in->file.fmt->streams[pkt->stream_index];
        const bool video = FileIsVideo(in, pkt->stream_index + 1);
        if (st->discard == AVDISCARD_ALL || (video && pkt->size <= 0)) { av_packet_unref(pkt); continue; }   // AVI: an empty packet says that the picture before it stays
        // Kodi chooses the decoder when a stream opens: the change goes in front of a key picture, which the new decoder starts from
        if (!again && video && (pkt->flags & AV_PKT_FLAG_KEY) && PlanAsked(in)) {
            in->file.ahead.push_front(pkt);
            DEMUX_PACKET* const change = PlanLate(in) ? kodi.AllocateDemuxPacket(0) : nullptr;
            if (change) { change->iStreamId = DEMUX_SPECIALID_STREAMCHANGE; return change; }
            pkt = av_packet_alloc();
            continue;
        }
        if (video) {
            const int64_t at = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts, shown = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : at;
            const InFile::Video was = std::exchange(in->file.video, {}); in->file.video.ts = at;
            if (at != AV_NOPTS_VALUE) { const double from = ToUs(in, shown, st->time_base), lasts = double(av_rescale_q(std::max<int64_t>(pkt->duration, 0), st->time_base, kUs)); in->file.video.shown = std::max(was.shown, from + std::min(lasts, kStillUs)); in->file.video.ends = std::max(was.ends, from + lasts); }
        } else if (VideoQuiet(in, *pkt)) {
            if (DEMUX_PACKET* const word = VideoWord(in, kodi, VideoLasted(in) ? &InFile::Video::over : &InFile::Video::pause)) { in->file.held = pkt; return word; }
        }
        if (in->file.reads++ == 0) Log(ADDON_LOG_DEBUG, "first packet read");
        DEMUX_PACKET* dp = kodi.AllocateDemuxPacket(pkt->size);
        if (!dp) { av_packet_free(&pkt); return nullptr; }
        if (pkt->size) std::memcpy(dp->pData, pkt->data, size_t(pkt->size));
        dp->iSize = pkt->size;
        dp->iStreamId = pkt->stream_index + 1;
        dp->recoveryPoint = video && PlanOurs(in) && (pkt->flags & AV_PKT_FLAG_KEY);   // for our decoder alone: Kodi's own takes it for leave to show what is not whole yet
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
    DropRead(in);
    in->file.video = {};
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

bool FileLive(const InputSys* in) { return in->file.live; }
int64_t FileDuration(const InputSys* in) { return !in->file.fmt ? -1 : in->file.fmt->duration > 0 ? in->file.fmt->duration : 0; }
double FileBits(const InputSys* in)
{
    const AVStream* st = FileVideo(in);
    if (!st) return 0;
    const AVCodecParameters* p = st->codecpar;
    const AVCodecTag* const tags[] = { avformat_get_riff_video_tags(), nullptr };   // the names Windows has for codecs, as CodecEfficiency reads them
    AVFormatContext* f = in->file.fmt;
    const double own = double(p->bit_rate);
    if (in->list.is) return ListBits(in) * pm::CodecEfficiency(av_codec_get_tag(tags, p->codec_id));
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

// The film's next packets, looked at ahead of the player. They stay (InFile::ahead) and no step back is made: a transport stream is sought by its decoding times, which lie before the first picture's, so
// "back to the start" landed behind it, one key picture late; and a live one cannot step back at all
bool ProbeFrames(InputSys* in, int packets, int threads, const std::function<bool()>& more, const std::function<void(const AVFrame*)>& frame)
{
    AVStream* st = in->file.fmt->streams[in->file.videoIndex];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) return false;
    AVCodecContext* ctx = avcodec_alloc_context3(dec);
    avcodec_parameters_to_context(ctx, st->codecpar);
    ctx->thread_count = threads;
    AVFrame* frm = av_frame_alloc();
    const AVDiscard saved = st->discard;
    st->discard = AVDISCARD_DEFAULT;
    if (avcodec_open2(ctx, dec, nullptr) >= 0) {
        for (size_t n = 0; n < size_t(packets) && more(); ++n) {
            if (n == in->file.ahead.size()) {
                AVPacket* p = av_packet_alloc();
                if (av_read_frame(in->file.fmt, p) < 0) { av_packet_free(&p); break; }
                in->file.ahead.push_back(p);
            }
            const AVPacket* const pkt = in->file.ahead[n];
            if (pkt->stream_index == in->file.videoIndex && avcodec_send_packet(ctx, pkt) >= 0)
                while (avcodec_receive_frame(ctx, frm) >= 0) {
                    frame(frm);
                    av_frame_unref(frm);
                }
        }
    }
    st->discard = saved;
    av_frame_free(&frm);
    avcodec_free_context(&ctx);
    return true;
}

} // namespace pmkodi
