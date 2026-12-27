// decoder.cpp: FFmpeg's decoder, the hardware ones behind it, MediaCodec's hardware buffers
#include "../../../base/env.h"   // the one environment reader
#include "adapter.h"
#include <condition_variable>
#include <mutex>
#include <thread>
#if defined(__ANDROID__) && defined(PM_AHB)
#include "android/ahb_path.h"
#endif

namespace pmkodi {

namespace {
constexpr int kLogPackets = 3;
constexpr int kDeviceMs = 1500;   // the hardware decoder device has to answer within
constexpr int kKeyPackets = 1500;   // a film without a key picture in so many: the log says what it waits for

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
    if (!st->cv.wait_for(lk, std::chrono::milliseconds(kDeviceMs), [&] { return st->done; })) {
        st->abandoned = true;
        Log(ADDON_LOG_WARNING, "hardware decoder device: no answer in 1.5 s, software decoding");
        return false;
    }
    out = st->dev;
    return out != nullptr;
}

void TryHardware(CodecSys* sys)
{
#if defined(_WIN32)
    const AVHWDeviceType type = AV_HWDEVICE_TYPE_D3D11VA;
#elif defined(__APPLE__)
    const AVHWDeviceType type = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
#else
    const AVHWDeviceType type = AV_HWDEVICE_TYPE_VAAPI;
#endif
    if (pm_env("PUSHMPC_NO_HWDEC")) return;
    AVBufferRef* dev = nullptr;
#if defined(_WIN32)
    if (PcRoute(sys)) {   // decode onto pushcore's own device; none there (WARP): software frames, uploaded
        dev = PcRoute(sys)->HwDevice();
        if (!dev) return;
    } else
#endif
    if (!CreateHwDevice(type, dev)) return;
    for (int i = 0;; ++i) {
        const AVCodecHWConfig* c = avcodec_get_hw_config(sys->dec.ctx->codec, i);
        if (!c) break;
        if ((c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && c->device_type == type) {
            sys->dec.hwFmt = c->pix_fmt;
            sys->dec.ctx->hw_device_ctx = av_buffer_ref(dev);
            sys->dec.ctx->opaque = &sys->dec;
            sys->dec.ctx->get_format = [](AVCodecContext* ctx, const AVPixelFormat* fmts) {
                const auto* dec = static_cast<const Dec*>(ctx->opaque);
                for (const AVPixelFormat* f = fmts; *f != AV_PIX_FMT_NONE; ++f)
                    if (*f == dec->hwFmt) return *f;
                return fmts[0];   // the hardware cannot take this stream: software
            };
            sys->dec.hw = true;
            break;
        }
    }
    av_buffer_unref(&dev);
}
} // namespace

bool DecoderOpen(CodecSys* sys, const AVCodecParameters* par)
{
#if defined(__ANDROID__)
    // Android: MediaCodec (Kodi's probes never come here: hardware decoder instances are few)
#if defined(PM_AHB)
    if (Eng(sys) && Eng(sys)->IsGpu() && !Eng(sys)->Stands() && !Narrowed(sys->in)) {
        std::string why;
        auto ahb = std::make_unique<pmk::AhbDecoder>();
        if (ahb->Open(par, why)) {
            sys->dec.pictures = std::move(ahb);
            Log(ADDON_LOG_INFO, "decoder: MediaCodec into hardware buffers, imported into the GPU engine (zero copy)");
        } else {
            Log(ADDON_LOG_INFO, "decoder: no zero-copy MediaCodec path (%s)", why.c_str());
        }
    }
#endif
    if (!sys->dec.pictures) {
        const std::string name = std::string(avcodec_get_name(par->codec_id)) + "_mediacodec";
        if (const AVCodec* mc = avcodec_find_decoder_by_name(name.c_str())) {
            AVCodecContext* c = avcodec_alloc_context3(mc);
            avcodec_parameters_to_context(c, par);
            c->pkt_timebase = kUs;
            AVDictionary* o = nullptr;
            av_dict_set(&o, "ndk_codec", "1", 0);   // NDK MediaCodec: no Java VM needed
            if (avcodec_open2(c, mc, &o) >= 0) { sys->dec.ctx = c; sys->dec.hw = true; }
            else avcodec_free_context(&c);
            av_dict_free(&o);
        }
    }
#endif
    if (!sys->dec.pictures && !sys->dec.ctx) {
        const AVCodec* dec = avcodec_find_decoder(par->codec_id);
        if (!dec) return false;
        sys->dec.ctx = avcodec_alloc_context3(dec);
        avcodec_parameters_to_context(sys->dec.ctx, par);
        sys->dec.ctx->pkt_timebase = kUs;
        sys->dec.ctx->thread_count = 0;   // as many as there are cores
        TryHardware(sys);
        const int r = avcodec_open2(sys->dec.ctx, dec, nullptr);
        if (r < 0) {
            Log(ADDON_LOG_ERROR, "avcodec_open2: %s", FfErr(r).c_str());
            return false;
        }
    }
    sys->dec.frame = av_frame_alloc();
    sys->dec.sw = av_frame_alloc();
    sys->dec.pkt = av_packet_alloc();
    return true;
}
std::string DecoderName(const CodecSys* sys) { return sys->dec.pictures ? "MediaCodec (hardware buffers)" : sys->dec.ctx->codec->name; }
bool HwDecoding(const CodecSys* sys) { return sys->dec.hw; }
bool GpuFrames(const CodecSys* sys) { return sys->dec.gpuFrames; }
bool GpuLost(const CodecSys* sys) { return sys->dec.gpuFrames && Eng(sys) && Eng(sys)->Stands(); }

namespace {
void KeyFree(CodecSys* sys)
{
    if (!sys->dec.key) return;
    av_parser_close(sys->dec.key->parser); avcodec_free_context(&sys->dec.key->ctx); sys->dec.key.reset();
}
// the decoder begins in the middle of the film: the first packet it gets is a key picture's
bool KeyThere(CodecSys* sys, const DEMUX_PACKET& packet)
{
    Dec::Key& k = *sys->dec.key; uint8_t* data = nullptr; int size = 0;
    if (k.parser) {
        av_parser_parse2(k.parser, k.ctx, &data, &size, packet.pData, packet.iSize, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if (k.parser->key_frame != 1 && !(k.parser->key_frame < 0 && k.parser->pict_type == AV_PICTURE_TYPE_I)) {
            if (++k.packets == kKeyPackets) Log(ADDON_LOG_WARNING, "no key picture in %d packets: the last picture stays until there is one", kKeyPackets);
            return false;   // a decoder that began with this one would show broken pictures
        }
    }
    KeyFree(sys);
    return true;
}
// the engine that took the decoder's pictures on the graphics device stands, and nobody has their planes: the ordinary decoder brings the film's own from the next key picture on.
// Until then the last whole picture stays on the screen, as nothing is handed out (Emit)
void ToPlanes(CodecSys* sys)
{
    const AVCodecParameters* const par = FileVideo(sys->in)->codecpar;
    for (Out q; QueueTake(sys, q);) {}
    PrevDrop(sys);
    sys->dec.pictures.reset(); sys->dec.gpuFrames = false;   // a call that stands in Fill keeps it
    DecoderClose(sys);
    const bool open = DecoderOpen(sys, par);
    if (open) {
        sys->dec.key = std::make_unique<Dec::Key>(); Dec::Key& k = *sys->dec.key;
        k.parser = av_parser_init(par->codec_id); k.ctx = avcodec_alloc_context3(nullptr); avcodec_parameters_to_context(k.ctx, par);
        if (k.parser) k.parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    }
    Log(ADDON_LOG_WARNING, "the engine stands and has the decoder's pictures on the graphics device with it: the last picture stays until the film's next key picture, from there %s",
        open ? ("its own come from the decoder " + DecoderName(sys)).c_str() : "none come: no other decoder opens");
}
} // namespace

bool DecoderSend(CodecSys* sys, const DEMUX_PACKET& packet)
{
    if (sys->dec.pictures) {
        if (!packet.pData || packet.iSize <= 0) return true;
        return sys->dec.pictures->Send(packet.pData, packet.iSize, packet.pts == kNoPts ? -1 : int64_t(std::llround(packet.pts)));
    }
    if (!sys->dec.ctx) return false;
    if (sys->dec.drained) { avcodec_flush_buffers(sys->dec.ctx); sys->dec.drained = false; }
    if (!packet.pData || packet.iSize <= 0) return true;
    if (sys->dec.key && !KeyThere(sys, packet)) return true;
    if (sys->dec.packets++ < kLogPackets) Log(ADDON_LOG_DEBUG, "packet %d in (%d bytes)", sys->dec.packets, packet.iSize);
    av_packet_unref(sys->dec.pkt);
    sys->dec.pkt->data = packet.pData;
    sys->dec.pkt->size = packet.iSize;
    sys->dec.pkt->pts = packet.pts == kNoPts ? AV_NOPTS_VALUE : int64_t(std::llround(packet.pts));
    sys->dec.pkt->dts = packet.dts == kNoPts ? AV_NOPTS_VALUE : int64_t(std::llround(packet.dts));
    const int r = avcodec_send_packet(sys->dec.ctx, sys->dec.pkt);
    sys->dec.pkt->data = nullptr; sys->dec.pkt->size = 0;
    if (r == AVERROR(EAGAIN)) return false;   // Kodi keeps the packet and offers it again after GetPicture
    if (r < 0) Log(ADDON_LOG_DEBUG, "avcodec_send_packet: %s", FfErr(r).c_str());
    return true;
}

namespace {
constexpr int kEndPolls = 200;   // the end of the stream: polls of 2 ms for the hardware's last pictures

// a decoder's picture on the graphics device: into the engine's source slot, then the pictures of the previous one
void OnGpuFrame(CodecSys* sys, int64_t pts)
{
    const std::shared_ptr<pmk::HwPictures> hw = sys->dec.pictures;
    sys->dec.gpuFrames = true;
    if (!PicsReady(sys)) IoSetup(sys, hw->Width(), hw->Height(), hw->Bits());
    const bool contiguous = PaceFollows(sys, pts);
    const int cur = NextSlot(sys);
    std::string err;
    LateCheck(sys);
    const double t0 = pm::MonoS();
    const bool pushed = Eng(sys) && Eng(sys)->PushExternal([hw](void* ge, std::string& e2) { return hw->Fill(ge, e2); }, contiguous, PaceK(sys) > 1, err);
    LateWork(sys, t0);
    if (!pushed) WarnOnce(sys, "engine (hardware buffer): %s", err);
    if (GpuLost(sys)) return;   // the standing call may still read the picture
    hw->Release();
    const bool dup = HeldStep(sys, pts, contiguous, pushed);   // a repeat keeps the pair (cadence.h HeldCadence)
    PrevSet(sys, dup ? Prev(sys).slot : cur, pts);
}

VIDEOCODEC_RETVAL GetPictureHw(CodecSys* sys, VIDEOCODEC_PICTURE& picture, bool drain)
{
    if (drain) sys->dec.pictures->SendEnd();
    for (int spin = 0;; ++spin) {
        if (GpuLost(sys)) { ToPlanes(sys); return DecoderPicture(sys, picture); }
        if (Out q; QueueTake(sys, q)) { if (const auto r = Emit(sys, picture, q); r != VC_NONE) return r; continue; }
        int64_t pts = 0;
        bool eof = false;
        if (sys->dec.pictures->Receive(pts, eof)) { OnGpuFrame(sys, pts); continue; }
        if (drain && !eof && spin < kEndPolls) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
        if (LastFrame(sys)) continue;
        return drain ? VC_EOF : VC_BUFFER;
    }
}
} // namespace

VIDEOCODEC_RETVAL DecoderPicture(CodecSys* sys, VIDEOCODEC_PICTURE& picture)
{
    const bool drain = (picture.flags & VIDEOCODEC_PICTURE_FLAG_DRAIN) != 0;
    sys->frames.asked = pm::Mono100ns();
    if (sys->dec.pictures) return GetPictureHw(sys, picture, drain);
    if (!sys->dec.ctx) return VC_ERROR;
    for (;;) {
        if (Out q; QueueTake(sys, q)) return Emit(sys, picture, q);
#if defined(_WIN32)
        if (!PcOn(sys))   // pushcore's bridge takes the changes itself
#endif
        if (OptionsChanged(sys->in)) {   // every picture made so far is out, the last frame too
            if (LastFrame(sys)) continue;
            EngineAgain(sys);
        }
        const int r = avcodec_receive_frame(sys->dec.ctx, sys->dec.frame);
        if (r == 0) { OnFrame(sys, sys->dec.frame, sys->dec.sw); continue; }
        if (r == AVERROR(EAGAIN)) {
            if (drain && !sys->dec.drained) { avcodec_send_packet(sys->dec.ctx, nullptr); sys->dec.drained = true; continue; }
            if (!drain) return VC_BUFFER;
        }
        // end of the drained stream (or an error): the last held frame goes out alone, then the end
        if (LastFrame(sys)) continue;
        if (r == AVERROR_EOF || drain) { sys->dec.drained = true; return VC_EOF; }
        Log(ADDON_LOG_DEBUG, "avcodec_receive_frame: %s", FfErr(r).c_str());
        return VC_ERROR;
    }
}

AVFrame* ToCpu(AVFrame* f, AVFrame* sw)
{
    av_frame_unref(sw);
    if (av_hwframe_transfer_data(sw, f, 0) < 0) return nullptr;
    av_frame_copy_props(sw, f);
    return sw;
}

void DecoderFlush(CodecSys* sys)
{
    if (sys->dec.ctx) avcodec_flush_buffers(sys->dec.ctx);
    if (sys->dec.pictures) sys->dec.pictures->Flush();
    sys->dec.drained = false;
}
void DecoderCloseGpu(CodecSys* sys) { sys->dec.pictures.reset(); }
void DecoderClose(CodecSys* sys)
{
    KeyFree(sys);
    av_frame_free(&sys->dec.frame);
    av_frame_free(&sys->dec.sw);
    av_packet_free(&sys->dec.pkt);
    avcodec_free_context(&sys->dec.ctx);
}

} // namespace pmkodi
