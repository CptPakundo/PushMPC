// colour.cpp: the main video's colour and HDR metadata, from the container or its first frame
#include "adapter.h"
#include "../../../logic/hdr/mastering.h"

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
        if (!in->colour.first) in->colour.first = ProbeTransfer(in);
        if (trc == AVCOL_TRC_UNSPECIFIED) trc = *in->colour.first;
    }
    in->colour.trc = trc;
    if (in->colour.prim == AVCOL_PRI_UNSPECIFIED) in->colour.prim = p->color_primaries;
    if (in->colour.space == AVCOL_SPC_UNSPECIFIED) in->colour.space = p->color_space;
    in->colour.range = p->color_range;
    if (in->colour.space == AVCOL_SPC_UNSPECIFIED) {   // Kodi would go by the size of the picture it gets, and ours may be enlarged: named by the film's own, for both
        const pm::FilmColour c = pm::Completed({ int(in->colour.space), int(in->colour.prim), int(trc) }, pm::kKodiTakes, p->width, p->height);
        in->colour.space = AVColorSpace(c.matrix); in->colour.prim = AVColorPrimaries(c.primaries);
    }
    if (in->colour.hasMdm || in->colour.hasCll)
        Log(ADDON_LOG_INFO, "hdr metadata: mastering %s (max %.1f, min %.4f cd/m2)%s, MaxCLL %u, MaxFALL %u", in->colour.hasMdm ? "yes" : "no",
            in->colour.hasMdm && in->colour.mdm.has_luminance ? av_q2d(in->colour.mdm.max_luminance) : 0.0, in->colour.hasMdm && in->colour.mdm.has_luminance ? av_q2d(in->colour.mdm.min_luminance) : 0.0,
            in->colour.mdmFromFrame ? " from the first frame" : "", in->colour.hasCll ? in->colour.cll.MaxCLL : 0u, in->colour.hasCll ? in->colour.cll.MaxFALL : 0u);
    Log(ADDON_LOG_INFO, "colour: %s, %s, %s, %s range%s", av_color_transfer_name(trc), av_color_primaries_name(in->colour.prim),
        av_color_space_name(in->colour.space), av_color_range_name(p->color_range), trc != p->color_trc ? " (transfer from the first frame)" : "");
}

AVColorTransferCharacteristic Transfer(const InputSys* in) { return in->colour.trc; }
bool Wide(const InputSys* in, int matrix) { return in->colour.prim == AVCOL_PRI_BT2020 || (in->colour.prim == AVCOL_PRI_UNSPECIFIED && (matrix == AVCOL_SPC_BT2020_NCL || matrix == AVCOL_SPC_BT2020_CL)); }
int Matrix(const InputSys* in)
{
    const AVStream* st = in->colour.space == AVCOL_SPC_UNSPECIFIED ? FileVideo(in) : nullptr;
    return st ? pm::Completed({}, pm::kKodiTakes, st->codecpar->width, st->codecpar->height).matrix : int(in->colour.space);
}
double PeakNits(const InputSys* in) { return in->colour.hasMdm && in->colour.mdm.has_luminance ? av_q2d(in->colour.mdm.max_luminance) : 0.0; }

int FileRange(const InputSys* in)
{
    const AVStream* st = FileVideo(in);
    return st && st->codecpar->color_range == AVCOL_RANGE_JPEG ? pm::YuvColour::kFull : pm::YuvColour::kLimited;
}
pm::YuvColour TakenFor(const InputSys* in, int w, int h)
{
    if (PM_KODI22) return { Matrix(in), FileRange(in) };
    const pm::FilmColour c = pm::Completed({}, pm::kKodiTakes, w, h);
    return { c.matrix, c.range };
}
bool Rewritten(const InputSys* in)
{
    const pm::YuvColour to = TakenFor(in, PlanOutW(in), PlanOutH(in));
    return to.range != FileRange(in) || !pm::Recode::SameShare(to.matrix, Matrix(in));
}
int OutRange(const InputSys* in) { return TakenFor(in, 0, 0).range; }

// declared as MPC-HC's are (routes/dshow/src/hdr_light.cpp): the usual convention for SDR shown as HDR10, P3-D65 mastering at the curve's peak
void ShowHdr10(InputSys* in, const pm::YuvColour& as, double peakNits, double averageNits)
{
    constexpr int kUnit = 10000;          // of the chromaticities and of the light, cd/m2
    const auto set = [](AVRational (&q)[2], const pm::hdr::Xy& at) { q[0] = av_make_q(int(std::lround(at.x * kUnit)), kUnit); q[1] = av_make_q(int(std::lround(at.y * kUnit)), kUnit); };
    const pm::hdr::Primaries& p3 = pm::hdr::kMasterP3;
    const pm::hdr::HdrLight light = pm::hdr::DeclaredLight(peakNits, averageNits);
    InColour c;
    c.trc = AVCOL_TRC_SMPTE2084; c.prim = AVCOL_PRI_BT2020; c.space = AVColorSpace(as.matrix); c.range = AVColorRange(as.range);
    set(c.mdm.display_primaries[0], p3.r); set(c.mdm.display_primaries[1], p3.g); set(c.mdm.display_primaries[2], p3.b); set(c.mdm.white_point, pm::hdr::kD65);
    c.mdm.max_luminance = av_make_q(int(light.peak), 1); c.mdm.min_luminance = av_make_q(int(std::lround(pm::hdr::kMinNonZero * kUnit)), kUnit);
    c.mdm.has_primaries = c.mdm.has_luminance = 1;
    c.cll.MaxCLL = light.peak; c.cll.MaxFALL = light.average;
    c.hasMdm = c.hasCll = true;
    in->shown = c;
    Log(ADDON_LOG_INFO, "SDR to HDR: shown as HDR10, peak %u cd/m2, frame average %u", light.peak, light.average);
}

void ColourInfo(const InputSys* in, bool main, const AVCodecParameters* p, kodi::addon::InputstreamInfo& info)
{
    const InColour& c = in->shown && !in->screen.left ? *in->shown : in->colour;
    info.SetColorSpace(static_cast<INPUTSTREAM_COLORSPACE>(main ? c.space : p->color_space));
    info.SetColorRange(static_cast<INPUTSTREAM_COLORRANGE>(main ? c.range : p->color_range));
    info.SetColorPrimaries(static_cast<INPUTSTREAM_COLORPRIMARIES>(main ? c.prim : p->color_primaries));
    info.SetColorTransferCharacteristic(static_cast<INPUTSTREAM_COLORTRC>(main ? c.trc : p->color_trc));
    if (main && c.hasMdm && c.mdm.has_primaries) {
        kodi::addon::InputstreamMasteringMetadata md;
        // FFmpeg orders the primaries R, G, B
        md.SetPrimaryR_ChromaticityX(av_q2d(c.mdm.display_primaries[0][0])); md.SetPrimaryR_ChromaticityY(av_q2d(c.mdm.display_primaries[0][1]));
        md.SetPrimaryG_ChromaticityX(av_q2d(c.mdm.display_primaries[1][0])); md.SetPrimaryG_ChromaticityY(av_q2d(c.mdm.display_primaries[1][1]));
        md.SetPrimaryB_ChromaticityX(av_q2d(c.mdm.display_primaries[2][0])); md.SetPrimaryB_ChromaticityY(av_q2d(c.mdm.display_primaries[2][1]));
        md.SetWhitePoint_ChromaticityX(av_q2d(c.mdm.white_point[0])); md.SetWhitePoint_ChromaticityY(av_q2d(c.mdm.white_point[1]));
        if (c.mdm.has_luminance) { md.SetLuminanceMax(av_q2d(c.mdm.max_luminance)); md.SetLuminanceMin(av_q2d(c.mdm.min_luminance)); }
        info.SetMasteringMetadata(md);
    }
    if (main && c.hasCll) {
        kodi::addon::InputstreamContentlightMetadata cl;
        cl.SetMaxCll(c.cll.MaxCLL);
        cl.SetMaxFall(c.cll.MaxFALL);
        info.SetContentLightMetadata(cl);
    }
}

} // namespace pmkodi
