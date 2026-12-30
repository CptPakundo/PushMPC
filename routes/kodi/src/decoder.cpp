// decoder.cpp: FFmpeg's decoder, the hardware ones behind it, MediaCodec's hardware buffers
#include "../../../base/env.h"   // the one environment reader
#include "adapter.h"
#if defined(__ANDROID__) && defined(PM_AHB)
#include "android/ahb_path.h"
#endif

namespace pmkodi {

namespace {
constexpr int kLogPackets = 3;
constexpr size_t kFew = 32;   // packets kept for a pause: twice what FFmpeg's threads hold
constexpr int kThreadsMost = 16;   // FFmpeg's own bound where it is told 0
constexpr int kDeviceMs = 1500;   // the hardware decoder device has to answer within
constexpr int kKeyPackets = 1500;   // a film without a key picture in so many: the log says what it waits for

// The hardware decoder device, created on a thread of its own with a time limit: Kodi also creates add-on decoders on its
// GUI thread (stream-detail probes of HDR files, DVDFileInfo GetDetailsFromFrame), and a D3D11/DXGI device created on
// the thread that owns the window can wait for window messages that thread is not pumping. On timeout: software, for the next
// films at once as long as that call stands; the add-on stays loaded, since the thread is in it.
bool CreateHwDevice(AVHWDeviceType type, AVBufferRef*& out)
{
    struct Device { AVBufferRef* dev = nullptr; ~Device() { av_buffer_unref(&dev); } };
    using Calls = pm::BoundedEngine<Device, AVBufferRef*>;
    constexpr const char* kName = "hardware decoder device"; std::string why;
    const auto software = [&] { Log(ADDON_LOG_WARNING, "hardware decoder device: no answer (%s), software decoding", why.c_str()); return false; };
    if (Calls::Away(kName, why)) return software();
    Calls device({ kName }, 0, [](const std::string&, bool) {}, std::make_unique<Device>(), nullptr, kDeviceMs);
    if (!device.Do("open the decoder's device", why, [type](Device& d, AVBufferRef*&) { if (av_hwdevice_ctx_create(&d.dev, type, nullptr, nullptr, 0) < 0) d.dev = nullptr; })) return software();
    (void)device.Do("hand it over", why, [](Device& d, AVBufferRef*& to) { to = std::exchange(d.dev, nullptr); });
    out = device.Stands() ? nullptr : device.Has();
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
    if (Eng(sys) && Eng(sys)->IsGpu() && !Eng(sys)->Stands() && !Rewritten(sys->in)) {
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
        // as many as there are cores: each keeps a picture back until it gets another packet, so in a slow film (a picture a second to a song) only as many as wait a second together
        const double fps = PlanFpsOrFilm(sys->in);
        sys->dec.ctx->thread_count = fps < kThreadsMost ? std::max(1, int(fps)) : 0;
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
void KeyWait(CodecSys* sys)   // from here on
{
    const AVCodecParameters* const par = FileVideo(sys->in)->codecpar;
    KeyFree(sys);
    sys->dec.key = std::make_unique<Dec::Key>(); Dec::Key& k = *sys->dec.key;
    k.parser = av_parser_init(par->codec_id); k.ctx = avcodec_alloc_context3(nullptr); avcodec_parameters_to_context(k.ctx, par);
    if (k.parser) k.parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
}
// the engine that took the decoder's pictures on the graphics device stands, and nobody has their planes: the ordinary decoder brings the film's own from the next key picture on.
// Until then the last whole picture stays on the screen, as nothing is handed out (Emit)
void ToPlanes(CodecSys* sys)
{
    for (Out q; QueueTake(sys, q);) {}
    PrevDrop(sys); HeldReset(sys);
    sys->dec.pictures.reset(); sys->dec.gpuFrames = false;   // a call that stands in Fill keeps it
    DecoderClose(sys);
    const bool open = DecoderOpen(sys, FileVideo(sys->in)->codecpar);
    if (open) KeyWait(sys);
    Log(ADDON_LOG_WARNING, "the engine stands and has the decoder's pictures on the graphics device with it: the last picture stays until the film's next key picture, from there %s",
        open ? ("its own come from the decoder " + DecoderName(sys)).c_str() : "none come: no other decoder opens");
}

int Offer(CodecSys* sys, uint8_t* data, int size, double pts, double dts)
{
    av_packet_unref(sys->dec.pkt);
    sys->dec.pkt->data = data;
    sys->dec.pkt->size = size;
    sys->dec.pkt->pts = pts == kNoPts ? AV_NOPTS_VALUE : int64_t(std::llround(pts));
    sys->dec.pkt->dts = dts == kNoPts ? AV_NOPTS_VALUE : int64_t(std::llround(dts));
    const int r = avcodec_send_packet(sys->dec.ctx, sys->dec.pkt);
    sys->dec.pkt->data = nullptr; sys->dec.pkt->size = 0;
    return r;
}
// a picture that was shown before the pause, once more: nobody hears of it
bool Twice(CodecSys* sys)
{
    const auto at = std::find(sys->dec.twice.begin(), sys->dec.twice.end(), sys->dec.frame->pts);
    if (at == sys->dec.twice.end()) return false;
    sys->dec.twice.erase(at); av_frame_unref(sys->dec.frame);
    return true;
}
// the video goes on, and the decoder had given everything out: it gets its few packets again, and has its references back
void FewAgain(CodecSys* sys)
{
    std::vector<Dec::Few> few = std::exchange(sys->dec.few, {});
    DecoderFlush(sys);
    if (few.empty()) return KeyWait(sys);   // behind an end, with too many: the last picture stays until there is a whole one
    for (const Dec::Few& p : few) sys->dec.twice.push_back(int64_t(std::llround(p.pts)));
    for (Dec::Few& p : few) while (Offer(sys, p.data.data(), int(p.data.size()) - AV_INPUT_BUFFER_PADDING_SIZE, p.pts, p.dts) == AVERROR(EAGAIN) && avcodec_receive_frame(sys->dec.ctx, sys->dec.frame) >= 0) Twice(sys);
    sys->dec.few = std::move(few);
}
void FewKeep(CodecSys* sys, const DEMUX_PACKET& packet)
{
    if (packet.recoveryPoint) { sys->dec.few.clear(); sys->dec.tooMany = false; }   // a key picture (FileRead)
    if (sys->dec.tooMany) return;
    if (packet.pts == kNoPts || sys->dec.few.size() == kFew) { sys->dec.few.clear(); sys->dec.tooMany = true; return; }
    sys->dec.few.push_back({ std::vector<uint8_t>(size_t(packet.iSize) + AV_INPUT_BUFFER_PADDING_SIZE), packet.pts, packet.dts });
    std::copy_n(packet.pData, packet.iSize, sys->dec.few.back().data.begin());
}
} // namespace

bool DecoderSend(CodecSys* sys, const DEMUX_PACKET& packet)
{
    if (!sys->dec.pictures && !sys->dec.ctx) return false;
    if (!packet.pData || packet.iSize <= 0) {   // the film's end, or a pause of its video
        if (sys->dec.ended) return true;
        if (packet.recoveryPoint && (sys->dec.pictures || sys->dec.few.empty())) return sys->dec.pause = true;
        if (sys->dec.pictures) sys->dec.pictures->SendEnd();
        else if (avcodec_send_packet(sys->dec.ctx, nullptr) == AVERROR(EAGAIN)) return false;   // Kodi offers it again after GetPicture
        return sys->dec.ended = true;
    }
    if (sys->dec.ended) FewAgain(sys);   // it goes on after all, and nobody sought
    if (sys->dec.key && !KeyThere(sys, packet)) return true;
    if (sys->dec.pictures)
        return sys->dec.pictures->Send(packet.pData, packet.iSize, packet.pts == kNoPts ? -1 : int64_t(std::llround(packet.pts)));
    if (sys->dec.packets++ < kLogPackets) Log(ADDON_LOG_DEBUG, "packet %d in (%d bytes)", sys->dec.packets, packet.iSize);
    const int r = Offer(sys, packet.pData, packet.iSize, packet.pts, packet.dts);
    if (r == AVERROR(EAGAIN)) return false;   // Kodi keeps the packet and offers it again after GetPicture
    FewKeep(sys, packet);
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
    (void)GrainOn(sys);   // never, for a picture that stays there: the log and the app hear it
    const bool contiguous = PaceFollows(sys, pts);
    const int cur = NextSlot(sys);
    std::string err;
    LateCheck(sys);
    const double t0 = pm::MonoS();
    const bool pushed = Eng(sys) && Eng(sys)->PushExternal([hw](void* ge, std::string& e2) { return hw->Fill(ge, e2); }, contiguous, PaceK(sys) > 1, err);
    LateWork(sys, t0);
    if (GpuLost(sys)) return;   // the standing call may still read the picture; it has its own line in the log (EngineLeft)
    if (!pushed) WarnOnce(sys, "engine (hardware buffer): %s", err);
    hw->Release();
    const bool dup = HeldStep(sys, pts, contiguous, pushed);   // a repeat keeps the pair (cadence.h HeldCadence)
    PrevSet(sys, dup ? Prev(sys).slot : cur, pts);
}

VIDEOCODEC_RETVAL GetPictureHw(CodecSys* sys, VIDEOCODEC_PICTURE& picture, bool drain)
{
    if (sys->dec.ended) sys->dec.pictures->SendEnd();   // once; again where MediaCodec had no room for it
    for (int spin = 0;; ++spin) {
        if (GpuLost(sys)) { ToPlanes(sys); return DecoderPicture(sys, picture); }
        if (Out q; QueueTake(sys, q)) { if (const auto r = Emit(sys, picture, q); r != VC_NONE) return r; continue; }
        int64_t pts = 0;
        bool eof = false;
        if (sys->dec.pictures->Receive(pts, eof)) { OnGpuFrame(sys, pts); continue; }
        if (drain && sys->dec.ended && !eof && spin < kEndPolls) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
        if ((sys->dec.pause || (sys->dec.ended && (eof || drain))) && LastFrame(sys)) continue;
        sys->dec.pause = false;
        return drain ? VC_EOF : VC_BUFFER;   // Kodi's reset asks until it hears VC_EOF
    }
}
} // namespace

VIDEOCODEC_RETVAL DecoderPicture(CodecSys* sys, VIDEOCODEC_PICTURE& picture)
{
    const bool drain = (picture.flags & VIDEOCODEC_PICTURE_FLAG_DRAIN) != 0;
    sys->frames.asked = pm::Mono100ns();
    if (sys->dec.pictures) return GetPictureHw(sys, picture, drain);
    if (!sys->dec.ctx) return drain ? VC_EOF : VC_ERROR;   // no decoder of ours opened: nothing comes any more, and Kodi's reset asks until it hears VC_EOF
    for (;;) {
        if (Out q; QueueTake(sys, q)) return Emit(sys, picture, q);
#if defined(_WIN32)
        if (!PcOn(sys))   // pushcore's bridge takes the changes itself
#endif
        if (HdrTurned(sys) || (OptionsChanged(sys->in) && !HdrEnds(sys))) {   // every picture made so far is out, the last frame too
            if (LastFrame(sys)) continue;
            EngineAgain(sys);
        }
        const int r = avcodec_receive_frame(sys->dec.ctx, sys->dec.frame);
        if (r == 0) { if (!Twice(sys)) OnFrame(sys, sys->dec.frame, sys->dec.sw); continue; }
        if (sys->dec.pause && LastFrame(sys)) continue;
        sys->dec.pause = false;
        if (r == AVERROR(EAGAIN)) return drain ? VC_EOF : VC_BUFFER;   // Kodi's reset asks until it hears VC_EOF
        // the film's end (or an error): the frame that waits for its successor goes out alone, then the end
        if (LastFrame(sys)) continue;
        if (r == AVERROR_EOF || drain) return VC_EOF;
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
    sys->dec.ended = sys->dec.pause = sys->dec.tooMany = false; sys->dec.few.clear(); sys->dec.twice.clear();
}
void DecoderCloseGpu(CodecSys* sys) { sys->dec.pictures.reset(); }
void DecoderClose(CodecSys* sys)
{
    KeyFree(sys);
    sys->dec.few.clear(); sys->dec.twice.clear();
    av_frame_free(&sys->dec.frame);
    av_frame_free(&sys->dec.sw);
    av_packet_free(&sys->dec.pkt);
    avcodec_free_context(&sys->dec.ctx);
}

} // namespace pmkodi
