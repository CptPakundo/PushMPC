// See film.h.
#include "film.h"
#include <windows.h>
#include <d3d11.h>
#include <vector>
#include "../../base/clock.h"
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "../../platform/gpu/adapter.h"
#include "small.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace pm::ahead {
namespace {
constexpr AVRational kUnit{ 1, int(kSecond) };
constexpr int kMostBroken = 200;    // pictures in a row that the decoder refuses: behind a seek some miss their references, so many are a broken film
constexpr int kThreads = 2;         // of the processor, where the card does not decode
constexpr int kHeldPictures = 5;    // decoder's pictures in use beyond its own: as many as are on their way to being small

struct Gone {
    void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
    void operator()(AVIOContext* p) const { av_freep(&p->buffer); avio_context_free(&p); }
    void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
    void operator()(AVPacket* p) const { av_packet_free(&p); }
    void operator()(AVFrame* p) const { av_frame_free(&p); }
    void operator()(AVBufferRef* p) const { av_buffer_unref(&p); }
    void operator()(SwsContext* p) const { sws_freeContext(p); }
};
template <class T> using Own = std::unique_ptr<T, Gone>;

// its own handle, which hinders nobody: the film can be renamed or deleted meanwhile
struct OwnFile { HANDLE h = INVALID_HANDLE_VALUE; double waitedMs = 0; };
int ReadBytes(void* file, uint8_t* to, int size)
{
    OwnFile& f = *static_cast<OwnFile*>(file);
    const double from = MonoMs(); DWORD got = 0;
    const bool ok = ReadFile(f.h, to, DWORD(size), &got, nullptr) != FALSE;
    f.waitedMs += MonoMs() - from;
    return !ok ? AVERROR(EIO) : got ? int(got) : AVERROR_EOF;
}
int64_t SeekBytes(void* file, int64_t to, int whence)
{
    const HANDLE h = static_cast<OwnFile*>(file)->h;
    LARGE_INTEGER n{}, at{};
    if (whence & AVSEEK_SIZE) return GetFileSizeEx(h, &n) ? n.QuadPart : -1;
    n.QuadPart = to;
    const int how = whence & ~AVSEEK_FORCE;
    return SetFilePointerEx(h, n, &at, how == SEEK_CUR ? FILE_CURRENT : how == SEEK_END ? FILE_END : FILE_BEGIN) ? at.QuadPart : -1;
}
int NoOther(AVFormatContext*, AVIOContext**, const char*, int, AVDictionary**) { return AVERROR(EPERM); }   // a list of other files or addresses: this program opens the film's own file and nothing else
AVPixelFormat OnTheCard(AVCodecContext* c, const AVPixelFormat* all)
{
    for (const AVPixelFormat* p = all; *p != AV_PIX_FMT_NONE; ++p) if (*p == AV_PIX_FMT_D3D11) return *p;
    return avcodec_default_get_format(c, all);
}
bool HasRoom(ID3D11Device* device) { uint64_t budget = 0, used = 0; return !VideoMemoryOfDevice(device, budget, used) || budget >= used + kVideoMemoryLeft; }   // a 4K decoder takes a quarter of that
Colours ColoursOf(const AVFrame& f, float peak)
{
    constexpr int kHdLines = 720, kHdWidth = 1280;
    Colours c;
    c.how = f.color_trc == AVCOL_TRC_SMPTE2084 ? Colours::How::Pq : f.color_trc == AVCOL_TRC_ARIB_STD_B67 ? Colours::How::Hlg : Colours::How::Sdr;
    c.full = f.color_range == AVCOL_RANGE_JPEG;
    if (peak > 0) c.peak = peak;
    switch (f.colorspace) {
    case AVCOL_SPC_BT709: c.matrix = Colours::Matrix::Bt709; break;
    case AVCOL_SPC_BT2020_NCL: case AVCOL_SPC_BT2020_CL: c.matrix = Colours::Matrix::Bt2020; break;
    case AVCOL_SPC_SMPTE170M: case AVCOL_SPC_BT470BG: c.matrix = Colours::Matrix::Bt601; break;
    case AVCOL_SPC_SMPTE240M: c.matrix = Colours::Matrix::Smpte240; break;
    case AVCOL_SPC_FCC: c.matrix = Colours::Matrix::Fcc; break;
    default: c.matrix = c.how != Colours::How::Sdr ? Colours::Matrix::Bt2020 : f.height >= kHdLines || f.width >= kHdWidth ? Colours::Matrix::Bt709 : Colours::Matrix::Bt601;   // not said: as players take it
    }
    return c;
}
}  // namespace

bool LoadFfmpeg(std::string& why)
{
    wchar_t self[MAX_PATH * 4]; GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
    const std::filesystem::path beside = std::filesystem::path(self).parent_path(), part = InstalledPart(L"runtime");
    for (const wchar_t* name : { L"avutil-61.dll", L"swresample-7.dll", L"swscale-10.dll", L"avcodec-63.dll", L"avformat-63.dll" }) {   // each after what it needs
        std::error_code ec; const auto path = (std::filesystem::exists(beside / name, ec) ? beside : part) / name;
        if (!LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) { why = "FFmpeg is not complete: " + stored::Text(path.filename()); return false; }
    }
    return true;
}

struct FilmReader::Body {
    OwnFile file;
    SmallMaker maker;
    Own<AVIOContext> bytes; Own<AVFormatContext> container; Own<AVCodecContext> decoder; Own<AVPacket> packet{ av_packet_alloc() }; Own<AVFrame> frame{ av_frame_alloc() };
    Own<SwsContext> scale; int scaleFrom[3] = {}; std::vector<uint8_t> planes;
    AVRational unit{ 1, 1 };
    Film film; std::string why; int stream = -1, broken = 0; float peak = 0; bool card = false, seenThere = false, hasPacket = false, last = false;   // seenThere: a picture came decoded on the card

    ~Body() { frame.reset(); decoder.reset(); container.reset(); bytes.reset(); if (file.h != INVALID_HANDLE_VALUE) CloseHandle(file.h); }
    bool No(std::string w) { why = std::move(w); return false; }
    int64_t Time(int64_t t) const { return av_rescale_q(t, unit, kUnit); }

    bool OpenDecoder(bool onCard)
    {
        const AVCodecParameters* const of = container->streams[stream]->codecpar;
        const AVCodec* codec = avcodec_find_decoder(of->codec_id);
        if (onCard && of->codec_id == AV_CODEC_ID_AV1) if (const AVCodec* own = avcodec_find_decoder_by_name("av1")) codec = own;   // the first one in the list decodes on the processor alone
        decoder.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
        if (!decoder || avcodec_parameters_to_context(decoder.get(), of) < 0) return No("no decoder for it");
        decoder->pkt_timebase = unit;
        if (onCard) {
            Own<AVBufferRef> device(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA));
            if (!device) return No("no decoding on the graphics card");
            auto* const d = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(device->data)->hwctx);
            d->device = maker.Device(); d->device->AddRef();
            if (av_hwdevice_ctx_init(device.get()) < 0) return No("no decoding on the graphics card");
            decoder->hw_device_ctx = device.release();
            decoder->get_format = OnTheCard; decoder->extra_hw_frames = kHeldPictures; decoder->thread_count = 1;
        } else {
            decoder->thread_count = kThreads; decoder->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        }
        return avcodec_open2(decoder.get(), codec, nullptr) >= 0 || No("the decoder did not open");
    }
    // a decoded picture on its way to being small
    bool Take()
    {
        AVFrame& f = *frame;
        const int64_t t = f.best_effort_timestamp != AV_NOPTS_VALUE ? f.best_effort_timestamp : f.pts;
        if (t == AV_NOPTS_VALUE) return true;   // nobody knows when it plays
        if (f.color_trc == AVCOL_TRC_UNSPECIFIED) f.color_trc = decoder->color_trc;
        if (f.colorspace == AVCOL_SPC_UNSPECIFIED) f.colorspace = decoder->colorspace;
        if (f.color_range == AVCOL_RANGE_UNSPECIFIED) f.color_range = decoder->color_range;
        Layout l{ f.width, f.height, DXGI_FORMAT_NV12, ColoursOf(f, peak) };
        if (f.format == AV_PIX_FMT_D3D11) {
            auto* const pictures = reinterpret_cast<ID3D11Texture2D*>(f.data[0]);
            D3D11_TEXTURE2D_DESC d{}; pictures->GetDesc(&d); l.format = d.Format; seenThere = true;
            return maker.Take(pictures, UINT(reinterpret_cast<uintptr_t>(f.data[1])), l, Time(t)) || No(maker.Why());
        }
        const AVPixFmtDescriptor* const d = av_pix_fmt_desc_get(AVPixelFormat(f.format));
        const bool ten = d && d->comp[0].depth > 8; const AVPixelFormat to = ten ? AV_PIX_FMT_P010LE : AV_PIX_FMT_NV12;
        l.format = ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        const auto [w, h] = SmallMaker::Middle(l);
        if (const int from[] = { f.width, f.height, f.format }; !scale || std::memcmp(from, scaleFrom, sizeof from)) {
            scale.reset(sws_getContext(f.width, f.height, AVPixelFormat(f.format), w, h, to, SWS_BICUBIC, nullptr, nullptr, nullptr)); std::memcpy(scaleFrom, from, sizeof from);
            if (!scale) return No("its pictures have a form that cannot be scaled");
        }
        const int row = w * (ten ? 2 : 1); planes.resize(size_t(row) * size_t(h) * 2);
        uint8_t* const out[] = { planes.data(), planes.data() + size_t(row) * size_t(h), nullptr, nullptr }; const int rows[] = { row, row, 0, 0 };
        return (sws_scale(scale.get(), f.data, f.linesize, 0, f.height, out, rows) == h && maker.Take(out[0], UINT(row), out[1], UINT(row), l, Time(t))) || No(maker.Why().empty() ? "scaling failed" : maker.Why());
    }
};

FilmReader::FilmReader() : b_(new Body) {}
FilmReader::~FilmReader() = default;
const Film& FilmReader::TheFilm() const { return b_->film; }
int FilmReader::VideoStream() const { return b_->stream; }
std::string FilmReader::Why() const { return b_->why; }
bool FilmReader::OnCard() const { return b_->card; }
FilmReader::Took FilmReader::Waited() const { return { b_->file.waitedMs, b_->maker.WaitedMs() }; }

FilmReader::Opened FilmReader::Open(const std::wstring& path, uint64_t card)
{
    Body& b = *b_;
    const auto refused = [&](const char* why) { b.why = why; return Opened::Refused; };
    const auto failed = [&](std::string why) { b.why = std::move(why); return Opened::Failed; };
    // a film that somebody still writes (a recording, a download) ends elsewhere a moment later: only the player may follow it
    b.file.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (b.file.h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION) return refused("somebody still writes it");
    if (b.file.h != INVALID_HANDLE_VALUE) CloseHandle(b.file.h);
    b.file.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (b.file.h == INVALID_HANDLE_VALUE || GetFileType(b.file.h) != FILE_TYPE_DISK) return refused("not a file");
    constexpr int kBytes = 1 << 18;
    b.bytes.reset(avio_alloc_context(static_cast<uint8_t*>(av_malloc(kBytes)), kBytes, 0, &b.file, ReadBytes, nullptr, SeekBytes));
    AVFormatContext* f = avformat_alloc_context();
    if (!b.bytes || !f || !b.packet || !b.frame) return failed("no memory");
    f->pb = b.bytes.get(); f->flags |= AVFMT_FLAG_CUSTOM_IO; f->io_open = NoOther;
    if (avformat_open_input(&f, nullptr, nullptr, nullptr) < 0) return refused("not a film that FFmpeg knows");
    b.container.reset(f);
    if (avformat_find_stream_info(f, nullptr) < 0) return refused("no pictures found in it");
    b.stream = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (b.stream < 0) return refused("no pictures in it");
    for (unsigned i = 0; i < f->nb_streams; ++i) if (int(i) != b.stream) f->streams[i]->discard = AVDISCARD_ALL;
    const AVStream& s = *f->streams[b.stream]; const AVCodecParameters& p = *s.codecpar;
    const auto side = [&](AVPacketSideDataType t) { const AVPacketSideData* d = av_packet_side_data_get(p.coded_side_data, p.nb_coded_side_data, t); return d ? d->data : nullptr; };
    constexpr int kOwnColours = 5;
    if (const auto* dv = reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(side(AV_PKT_DATA_DOVI_CONF)); dv && dv->dv_profile == kOwnColours) return refused("Dolby Vision profile 5: its colours are not read");
    if (const auto* light = reinterpret_cast<const AVContentLightMetadata*>(side(AV_PKT_DATA_CONTENT_LIGHT_LEVEL)); light && light->MaxCLL) b.peak = float(light->MaxCLL);
    else if (const auto* screen = reinterpret_cast<const AVMasteringDisplayMetadata*>(side(AV_PKT_DATA_MASTERING_DISPLAY_METADATA)); screen && screen->has_luminance) b.peak = float(av_q2d(screen->max_luminance));
    b.unit = s.time_base;
    const AVRational unit{ 1, AV_TIME_BASE }, pace = s.avg_frame_rate.num > 0 ? s.avg_frame_rate : s.r_frame_rate;
    constexpr int64_t kUsual = 417'083;   // 23.976 pictures a second
    b.film.picture = pace.num > 0 && pace.den > 0 ? av_rescale_q(1, av_inv_q(pace), kUnit) : kUsual;
    b.film.start = s.start_time != AV_NOPTS_VALUE ? b.Time(s.start_time) : f->start_time != AV_NOPTS_VALUE ? av_rescale_q(f->start_time, unit, kUnit) : 0;
    const int64_t length = s.duration != AV_NOPTS_VALUE ? b.Time(s.duration) : f->duration != AV_NOPTS_VALUE ? av_rescale_q(f->duration, unit, kUnit) : 0;
    b.film.end = length > 0 ? b.film.start + length - b.film.picture : kForever;
    if (std::string why; !b.maker.Open(card, why)) return refused(why.c_str());
    b.card = b.maker.Decodes() && HasRoom(b.maker.Device()) && b.OpenDecoder(true);
    if (Small first; b.card) { b.card = Read(first) == Got::Picture && b.seenThere; if (b.card) Seek(b.film.start); }   // tried whole: what a card decodes it says with the first picture
    if (!b.card) {
        if (!b.OpenDecoder(false)) return refused("no decoder for it");
        Seek(b.film.start);
    }
    b.why = b.card ? "decoded on the graphics card" : "decoded on the processor";
    return Opened::Yes;
}

bool FilmReader::Seek(int64_t t)
{
    Body& b = *b_;
    const int64_t at = av_rescale_q(std::max(t, b.film.start), kUnit, b.unit);   // before its start some files cannot be sought
    const bool found = av_seek_frame(b.container.get(), b.stream, at, AVSEEK_FLAG_BACKWARD) >= 0 || avformat_seek_file(b.container.get(), b.stream, std::numeric_limits<int64_t>::min(), at, at, 0) >= 0;
    avcodec_flush_buffers(b.decoder.get());
    if (b.hasPacket) av_packet_unref(b.packet.get());
    b.hasPacket = b.last = false; b.broken = 0;
    b.maker.Forget();
    return found;
}

Got FilmReader::Read(Small& out)
{
    Body& b = *b_;
    for (;;) {
        if (b.maker.Due(b.last)) { if (b.maker.Give(out)) return Got::Picture; b.why = b.maker.Why(); return Got::Failed; }
        const int r = avcodec_receive_frame(b.decoder.get(), b.frame.get());
        if (r == 0) {
            b.broken = 0;
            const bool ok = b.Take(); av_frame_unref(b.frame.get());
            if (!ok) return Got::Failed;
            continue;
        }
        if (r == AVERROR_EOF) { b.last = true; if (!b.maker.Due(true)) return Got::End; continue; }
        if (r != AVERROR(EAGAIN)) { if (++b.broken > kMostBroken) { b.why = "too many damaged pictures"; return Got::Failed; } continue; }
        if (!b.hasPacket) {
            if (av_read_frame(b.container.get(), b.packet.get()) < 0) { avcodec_send_packet(b.decoder.get(), nullptr); continue; }
            b.hasPacket = true;
        }
        if (b.packet->stream_index == b.stream && avcodec_send_packet(b.decoder.get(), b.packet.get()) == AVERROR(EAGAIN)) continue;   // the decoder is full: once more after its next picture
        av_packet_unref(b.packet.get()); b.hasPacket = false;
    }
}

}  // namespace pm::ahead
