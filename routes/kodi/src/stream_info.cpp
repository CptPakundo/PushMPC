// stream_info.cpp: a stream as Kodi wants it described: codec, profile, size, rate, flags
#include "adapter.h"

namespace pmkodi {

namespace {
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
} // namespace

double StreamFps(const AVStream* st, int& rate, int& scale)
{
    AVRational r = st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0 ? st->avg_frame_rate : st->r_frame_rate;
    if (r.num <= 0 || r.den <= 0) { rate = scale = 0; return 0.0; }
    rate = r.num; scale = r.den;
    return av_q2d(r);
}
double DisplayAspect(const AVStream* st)
{
    const AVCodecParameters* p = st->codecpar;
    const AVRational sar = st->sample_aspect_ratio.num ? st->sample_aspect_ratio : p->sample_aspect_ratio;
    return double(p->width) / std::max(1, p->height) * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0);
}

bool StreamInfo(const InputSys* in, int streamid, kodi::addon::InputstreamInfo& info)
{
    const AVStream* st = FileStream(in, streamid);
    if (!st) return false;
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
        const bool ours = FileIsVideo(in, streamid) && PlanOurs(in);
        int rate = 0, scale = 0;
        StreamFps(st, rate, scale);
        if (ours) {
            int r2 = 0, s2 = 0;
            pmk::ReportedRate(rate, scale, PlanK(in), r2, s2);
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
            info.SetWidth(uint32_t(PlanOutW(in)));
            info.SetHeight(uint32_t(PlanOutH(in)));
        } else {
            info.SetCodecName(KodiDecoderName(p->codec_id));
            info.SetCodecInternalName(avcodec_get_name(p->codec_id));
            info.SetWidth(uint32_t(p->width));
            info.SetHeight(uint32_t(p->height));
        }
        info.SetCodecProfile(CodecProfileUnknown);
        info.SetFpsRate(unsigned(rate));
        info.SetFpsScale(unsigned(scale));
        if (p->height > 0) info.SetAspect(float(DisplayAspect(st)));
        ColourInfo(in, FileIsVideo(in, streamid), p, info);   // the main stream's colour may come from its first frame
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

} // namespace pmkodi
