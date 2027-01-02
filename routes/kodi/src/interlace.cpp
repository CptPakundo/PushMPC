// interlace.cpp: interlaced and telecine input, measured in the first pictures
#include "adapter.h"

namespace pmkodi {

// the decoder's interlace flag (a prior only): AVFrame.flags from libavutil 58.7, interlaced_frame before
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
#define PM_INTERLACED(fr) (((fr)->flags & AV_FRAME_FLAG_INTERLACED) != 0)
#else
#define PM_INTERLACED(fr) ((fr)->interlaced_frame != 0)
#endif
namespace {
constexpr int kMeterBits = 8;   // the meters take 8-bit luma, deeper ones with their extra bits named
}

// Interlacing from the picture (the stream's field_order is a prior that says "look", never the verdict: encoders flag
// progressive pictures as interlaced, RC1 F6): the first packets decoded from the start, CombMeter on native luma;
// a still start that shows no motion counts as progressive. The 2:3 pulldown cadence on the same frames
// (interlace_verdict.h): telecined film combs 2 of 5 frames, which the combing alone calls progressive.
pushmpc::content::InterlaceMeter::Verdict IlProbe(InputSys* in, const AVStream* st, double& fps)
{
    using pushmpc::content::InterlaceMeter;
    if (in->fields.is) { fps = in->fields.fps; return *in->fields.is; }
    InterlaceMeter comb;
    pushmpc::content::IntervalMeter iv;   // the frame interval from the decoded timestamps (a "29.97" tag on a 24p body)
    // a stream flagged progressive gets a shorter look (the flag is only a prior)
    const bool flagged = st->codecpar->field_order == AV_FIELD_PROGRESSIVE;
    const int packets = flagged ? pushmpc::content::CombMeter::kProbeFlagged : pushmpc::content::CombMeter::kProbe;
    if (!ProbeFrames(in, packets, 0, [&] { return comb.verdict() == InterlaceMeter::kMeasuring; }, [&](const AVFrame* frm) {
        if (frm->best_effort_timestamp != AV_NOPTS_VALUE) iv.Push(double(frm->best_effort_timestamp) * av_q2d(st->time_base), false);
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(frm->format));
        if (!d || (d->flags & AV_PIX_FMT_FLAG_HWACCEL) || !frm->data[0]) return;
        // the meters' flag (it only breaks the tie on line-doubled frames): +1 the frame says interlaced,
        // 0 the stream states progressive (field_order), -1 otherwise (a missing flag is a default)
        const int flag = PM_INTERLACED(frm) ? 1 : flagged ? 0 : -1;
        if (d->comp[0].depth > kMeterBits) comb.Push(reinterpret_cast<const uint16_t*>(frm->data[0]), ptrdiff_t(frm->linesize[0] / 2), frm->width, frm->height, d->comp[0].depth - kMeterBits, flag);
        else comb.Push(static_cast<const uint8_t*>(frm->data[0]), ptrdiff_t(frm->linesize[0]), frm->width, frm->height, 0, flag);
    })) return InterlaceMeter::kMeasuring;
    comb.Finish();
    in->fields = { comb.verdict(), fps = iv.fps() };
    Log(ADDON_LOG_INFO, "interlacing measured: %d of %d moving frames combed (field order: top first on %d, bottom first on %d of %d judged frames) -> %s%s (field_order flag %d, a prior)",
        comb.combed(), comb.measured(), comb.comb().topFirst(), comb.comb().bottomFirst(), comb.comb().parityMeasured(),
        pushmpc::content::InterlaceVerdictName(comb.verdict()),
        !comb.still() ? "" : comb.doubledAmbiguous() ? " (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
                                                     : " (too little motion to tell: treated as progressive)",
        int(st->codecpar->field_order));
    return comb.verdict();
}

} // namespace pmkodi
