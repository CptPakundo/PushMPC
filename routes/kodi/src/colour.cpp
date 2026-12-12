// colour.cpp: the main video's colour and HDR metadata, from the container or its first frame
#include "adapter.h"

namespace pmkodi {

namespace {
constexpr int kProbePackets = 200;

// the transfer of the first decoded frame, for files whose container does not say (the codec's own VUI may):
// reads from the start and seeks back
AVColorTransferCharacteristic ProbeTransfer(InputSys* in)
{
    AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;
    ProbeFrames(in, kProbePackets, 1, [&] { return trc == AVCOL_TRC_UNSPECIFIED; }, [&](const AVFrame* frm) {
        trc = frm->color_trc;
        in->colour.prim = frm->color_primaries; in->colour.space = frm->colorspace;
        if (const AVFrameSideData* sd = av_frame_get_side_data(frm, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA)) {
            if (!in->colour.hasMdm) { in->colour.mdm = *reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data); in->colour.hasMdm = true; in->colour.mdmFromFrame = true; }
        }
        if (const AVFrameSideData* sd = av_frame_get_side_data(frm, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL)) {
            if (!in->colour.hasCll) { in->colour.cll = *reinterpret_cast<const AVContentLightMetadata*>(sd->data); in->colour.hasCll = true; }
        }
        if (trc == AVCOL_TRC_UNSPECIFIED) trc = AVCOL_TRC_RESERVED0;   // decoded, and really unspecified
    });
    return trc == AVCOL_TRC_RESERVED0 ? AVCOL_TRC_UNSPECIFIED : trc;
}
} // namespace

void ColourMeasure(InputSys* in, const AVStream* st, int bits)
{
    const AVCodecParameters* p = st->codecpar;
    AVColorTransferCharacteristic trc = p->color_trc;
    if (const AVPacketSideData* sd = av_packet_side_data_get(p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_MASTERING_DISPLAY_METADATA)) {
        in->colour.mdm = *reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data); in->colour.hasMdm = true;
    }
    if (const AVPacketSideData* sd = av_packet_side_data_get(p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_CONTENT_LIGHT_LEVEL)) {
        in->colour.cll = *reinterpret_cast<const AVContentLightMetadata*>(sd->data); in->colour.hasCll = true;
    }
    // the first frame tells what the container does not: the transfer, and for HDR the mastering display / light level
    if (Config(in)[ks::kKodi_enable] && bits > 8 && (trc == AVCOL_TRC_UNSPECIFIED || (IsHdrTransfer(trc) && (!in->colour.hasMdm || !in->colour.hasCll)))) {
        const AVColorTransferCharacteristic probed = ProbeTransfer(in);
        if (trc == AVCOL_TRC_UNSPECIFIED) trc = probed;
    }
    in->colour.trc = trc;
    if (in->colour.prim == AVCOL_PRI_UNSPECIFIED) in->colour.prim = p->color_primaries;
    if (in->colour.space == AVCOL_SPC_UNSPECIFIED) in->colour.space = p->color_space;
    if (in->colour.hasMdm || in->colour.hasCll)
        Log(ADDON_LOG_INFO, "hdr metadata: mastering %s (max %.1f, min %.4f cd/m2)%s, MaxCLL %u, MaxFALL %u", in->colour.hasMdm ? "yes" : "no",
            in->colour.hasMdm && in->colour.mdm.has_luminance ? av_q2d(in->colour.mdm.max_luminance) : 0.0, in->colour.hasMdm && in->colour.mdm.has_luminance ? av_q2d(in->colour.mdm.min_luminance) : 0.0,
            in->colour.mdmFromFrame ? " from the first frame" : "", in->colour.hasCll ? in->colour.cll.MaxCLL : 0u, in->colour.hasCll ? in->colour.cll.MaxFALL : 0u);
    Log(ADDON_LOG_INFO, "colour: %s, %s, %s, %s range%s", av_color_transfer_name(trc), av_color_primaries_name(in->colour.prim),
        av_color_space_name(in->colour.space), av_color_range_name(p->color_range), trc != p->color_trc ? " (transfer from the first frame)" : "");
}

AVColorTransferCharacteristic Transfer(const InputSys* in) { return in->colour.trc; }
int Matrix(const InputSys* in, int fallback) { return in->colour.space != AVCOL_SPC_UNSPECIFIED ? int(in->colour.space) : fallback; }
bool WidePrimaries(const InputSys* in, int matrix)
{
    return in->colour.prim == AVCOL_PRI_BT2020 || (in->colour.prim == AVCOL_PRI_UNSPECIFIED && matrix == kBt2020);
}
double PeakNits(const InputSys* in) { return in->colour.hasMdm && in->colour.mdm.has_luminance ? av_q2d(in->colour.mdm.max_luminance) : 0.0; }

void ColourInfo(const InputSys* in, bool main, const AVCodecParameters* p, kodi::addon::InputstreamInfo& info)
{
    info.SetColorSpace(static_cast<INPUTSTREAM_COLORSPACE>(main ? in->colour.space : p->color_space));
    info.SetColorRange(static_cast<INPUTSTREAM_COLORRANGE>(p->color_range));
    info.SetColorPrimaries(static_cast<INPUTSTREAM_COLORPRIMARIES>(main ? in->colour.prim : p->color_primaries));
    info.SetColorTransferCharacteristic(static_cast<INPUTSTREAM_COLORTRC>(main ? in->colour.trc : p->color_trc));
    if (main && in->colour.hasMdm && in->colour.mdm.has_primaries) {
        kodi::addon::InputstreamMasteringMetadata md;
        // FFmpeg orders the primaries R, G, B
        md.SetPrimaryR_ChromaticityX(av_q2d(in->colour.mdm.display_primaries[0][0])); md.SetPrimaryR_ChromaticityY(av_q2d(in->colour.mdm.display_primaries[0][1]));
        md.SetPrimaryG_ChromaticityX(av_q2d(in->colour.mdm.display_primaries[1][0])); md.SetPrimaryG_ChromaticityY(av_q2d(in->colour.mdm.display_primaries[1][1]));
        md.SetPrimaryB_ChromaticityX(av_q2d(in->colour.mdm.display_primaries[2][0])); md.SetPrimaryB_ChromaticityY(av_q2d(in->colour.mdm.display_primaries[2][1]));
        md.SetWhitePoint_ChromaticityX(av_q2d(in->colour.mdm.white_point[0])); md.SetWhitePoint_ChromaticityY(av_q2d(in->colour.mdm.white_point[1]));
        if (in->colour.mdm.has_luminance) { md.SetLuminanceMax(av_q2d(in->colour.mdm.max_luminance)); md.SetLuminanceMin(av_q2d(in->colour.mdm.min_luminance)); }
        info.SetMasteringMetadata(md);
    }
    if (main && in->colour.hasCll) {
        kodi::addon::InputstreamContentlightMetadata cl;
        cl.SetMaxCll(in->colour.cll.MaxCLL);
        cl.SetMaxFall(in->colour.cll.MaxFALL);
        info.SetContentLightMetadata(cl);
    }
}

} // namespace pmkodi
