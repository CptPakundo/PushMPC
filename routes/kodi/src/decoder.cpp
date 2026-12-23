// decoder.cpp: FFmpeg's decoder, the hardware ones behind it, MediaCodec's hardware buffers
#include "../../../base/env.h"   // the one environment reader
#include "adapter.h"
#include <condition_variable>
#include <mutex>
#include <thread>
#if defined(__ANDROID__) && defined(PM_AHB)
#include "gpu_engine.h"   // the engine type the hardware-buffer importer fills
#endif

namespace pmkodi {

namespace {
constexpr int kLogPackets = 3;
constexpr int kDeviceMs = 1500;   // the hardware decoder device has to answer within
bool HaveAhb(const CodecSys* sys)
{
    (void)sys;
#if defined(__ANDROID__) && defined(PM_AHB)
    return sys->dec.ahb != nullptr;
#else
    return false;
#endif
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
    if (Eng(sys) && Eng(sys)->IsGpu() && !Narrowed(sys->in)) {
        std::string why;
        auto ahb = std::make_unique<pmk::AhbDecoder>();
        if (ahb->Open(par, why)) {
            sys->dec.ahb = std::move(ahb);
            Log(ADDON_LOG_INFO, "decoder: MediaCodec into hardware buffers, imported into the GPU engine (zero copy)");
        } else {
            Log(ADDON_LOG_INFO, "decoder: no zero-copy MediaCodec path (%s)", why.c_str());
        }
    }
#endif
    if (!HaveAhb(sys)) {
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
    if (!HaveAhb(sys) && !sys->dec.ctx) {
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
std::string DecoderName(const CodecSys* sys) { return HaveAhb(sys) ? "MediaCodec (hardware buffers)" : sys->dec.ctx->codec->name; }
bool HwDecoding(const CodecSys* sys) { return sys->dec.hw; }
bool GpuFrames(const CodecSys* sys) { return sys->dec.gpuFrames; }

bool DecoderSend(CodecSys* sys, const DEMUX_PACKET& packet)
{
#if defined(__ANDROID__) && defined(PM_AHB)
    if (sys->dec.ahb) {
        if (!packet.pData || packet.iSize <= 0) return true;
        return sys->dec.ahb->Send(packet.pData, packet.iSize, packet.pts == kNoPts ? -1 : int64_t(std::llround(packet.pts)));
    }
#endif
    if (!sys->dec.ctx) return false;
    if (sys->dec.drained) { avcodec_flush_buffers(sys->dec.ctx); sys->dec.drained = false; }
    if (!packet.pData || packet.iSize <= 0) return true;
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

#if defined(__ANDROID__) && defined(PM_AHB)
namespace {
constexpr int kEndPolls = 200;   // the end of the stream: polls of 2 ms for MediaCodec's last frames

// a decoder frame on the GPU: imported into the engine's source slot, then the pictures of the previous frame
void OnGpuFrame(CodecSys* sys, AHardwareBuffer* buf, int64_t pts)
{
    sys->dec.gpuFrames = true;
    if (!PicsReady(sys)) IoSetup(sys, sys->dec.ahb->Width(), sys->dec.ahb->Height(), sys->dec.ahb->Bits());
    const bool contiguous = PaceFollows(sys, pts);
    const int cur = NextSlot(sys);
    std::string err;
    LateCheck(sys);
    const double t0 = pm::MonoS();
    if (Eng(sys)) Eng(sys)->SetMakes(PaceK(sys) > 1);
    const bool pushed = Eng(sys) && Eng(sys)->PushExternal([&](void* ge, std::string& e2) {
        return sys->dec.importer.Fill(*static_cast<pmvs::gpu::Engine*>(ge), buf, sys->dec.ahb->Width(), sys->dec.ahb->Height(), e2);
    }, contiguous, err);
    LateWork(sys, t0);
    sys->dec.ahb->Release();
    if (!pushed) WarnOnce(sys, "engine (hardware buffer): %s", err);
    const bool dup = HeldStep(sys, pts, contiguous, pushed);   // a repeat keeps the pair (cadence.h HeldCadence)
    PrevSet(sys, dup ? Prev(sys).slot : cur, pts);
}

VIDEOCODEC_RETVAL GetPictureAhb(CodecSys* sys, VIDEOCODEC_PICTURE& picture, bool drain)
{
    if (drain) sys->dec.ahb->SendEnd();
    for (int spin = 0;; ++spin) {
        if (Out q; QueueTake(sys, q)) return Emit(sys, picture, q);
        AHardwareBuffer* buf = nullptr;
        int64_t pts = 0;
        bool eof = false;
        if (sys->dec.ahb->Receive(buf, pts, eof)) { OnGpuFrame(sys, buf, pts); continue; }
        if (drain && !eof && spin < kEndPolls) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
        if (LastFrame(sys)) continue;
        return drain ? VC_EOF : VC_BUFFER;
    }
}
} // namespace
#endif

VIDEOCODEC_RETVAL DecoderPicture(CodecSys* sys, VIDEOCODEC_PICTURE& picture)
{
    const bool drain = (picture.flags & VIDEOCODEC_PICTURE_FLAG_DRAIN) != 0;
    sys->frames.asked = pm::Mono100ns();
#if defined(__ANDROID__) && defined(PM_AHB)
    if (sys->dec.ahb) return GetPictureAhb(sys, picture, drain);
#endif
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
#if defined(__ANDROID__) && defined(PM_AHB)
    if (sys->dec.ahb) sys->dec.ahb->Flush();
#endif
    sys->dec.drained = false;
}
void DecoderCloseGpu(CodecSys* sys)
{
#if defined(__ANDROID__) && defined(PM_AHB)
    sys->dec.ahb.reset();
#endif
    (void)sys;
}
void DecoderClose(CodecSys* sys)
{
    av_frame_free(&sys->dec.frame);
    av_frame_free(&sys->dec.sw);
    av_packet_free(&sys->dec.pkt);
    avcodec_free_context(&sys->dec.ctx);
}

} // namespace pmkodi
