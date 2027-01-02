// pictures.cpp: planes: the decoded pictures, conversions in and out
#include "adapter.h"

namespace pmkodi {

namespace {
constexpr int kP010Shift = 6;   // 10 bits in the high end of 16
constexpr int kBits10 = 10, kBits12 = 12;
} // namespace

void Planes::Alloc(int w, int h, int bytes)
{
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    stride[0] = ptrdiff_t(w) * bytes; stride[1] = stride[2] = ptrdiff_t(cw) * bytes;
    buf.assign(size_t(stride[0] * h + stride[1] * ch * 2), 0);
    data[0] = buf.data(); data[1] = data[0] + stride[0] * h; data[2] = data[1] + stride[1] * ch;
}
pm_yuv Planes::Yuv() const
{
    pm_yuv y{};
    for (int i = 0; i < kPlanes; ++i) { y.data[i] = data[i]; y.stride[i] = stride[i]; }
    return y;
}
pm_yuv_out Planes::YuvOut() const
{
    pm_yuv_out y{};
    for (int i = 0; i < kPlanes; ++i) { y.data[i] = data[i]; y.stride[i] = stride[i]; }
    return y;
}

void PicsOpen(CodecSys* sys)
{
    sys->pics.force8 = Force8Bit(sys->in);
    sys->pics.toneMap = ToneMap(sys->in);
    if (sys->pics.toneMap) sys->pics.tm.Configure(Transfer(sys->in) == AVCOL_TRC_SMPTE2084, PeakNits(sys->in), EngCfg(sys).threads);
}
void PicsClose(CodecSys* sys)
{
    if (sys->pics.sws) sws_freeContext(sys->pics.sws);
    if (sys->pics.swsOut) sws_freeContext(sys->pics.swsOut);
    if (sys->pics.swsHdr) sws_freeContext(sys->pics.swsHdr);
    sys->pics.sws = sys->pics.swsOut = sys->pics.swsHdr = nullptr;
}
bool PicsReady(const CodecSys* sys) { return !sys->pics.lent->pic[0].buf.empty(); }
void PicsAlloc(CodecSys* sys)
{
    if (sys->pics.sws) { sws_freeContext(sys->pics.sws); sys->pics.sws = nullptr; }
    if (sys->pics.swsOut) { sws_freeContext(sys->pics.swsOut); sys->pics.swsOut = nullptr; }
    sys->pics.lent = std::make_shared<Pics::Lent>(); sys->pics.packW = 0; sys->pics.curve.reset(); PicsNext(sys);
    for (auto& p : sys->pics.lent->pic) p.Alloc(WorkW(sys), WorkH(sys), WorkBps(sys));
    sys->pics.lent->gen.Alloc(WorkW(sys), WorkH(sys), WorkBps(sys));
    if (sys->pics.toneMap) sys->pics.hdrTmp.Alloc(WorkW(sys), WorkH(sys), 2);   // HDR to SDR's 16-bit planes: re-made with the size
    PicsLend(sys);
}
void PicsLend(CodecSys* sys) { if (Eng(sys)) Eng(sys)->Lends(sys->pics.lent); }
void PicsNext(CodecSys* sys) { sys->pics.curved = nullptr; }
void PicsStood(CodecSys* sys)
{
    PicsNext(sys);
    const auto its = std::exchange(sys->pics.lent, std::make_shared<Pics::Lent>()); Pics::Lent& now = *sys->pics.lent; sys->pics.packW = 0;
    for (size_t i = 0; i < std::size(now.pic); ++i) { now.pic[i].Alloc(WorkW(sys), WorkH(sys), WorkBps(sys)); std::copy(its->pic[i].buf.begin(), its->pic[i].buf.end(), now.pic[i].buf.begin()); }
    now.gen.Alloc(WorkW(sys), WorkH(sys), WorkBps(sys));
}
int PicsBits(const CodecSys* sys, const AVFrame* f)
{
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    return d && d->comp[0].depth > 8 && !sys->pics.toneMap && !sys->pics.force8 ? kBits10 : 8;   // swscale dithers 10 to 8 bits
}
const Planes& Pic(const CodecSys* sys, int i) { return sys->pics.lent->pic[i]; }
Planes& GenPlanes(CodecSys* sys) { return sys->pics.lent->gen; }
Planes& PackPlanes(CodecSys* sys, int ow, int oh)
{
        if (sys->pics.lent->packTmp.buf.empty() || sys->pics.packW != ow || sys->pics.packH != oh) { sys->pics.lent->packTmp.Alloc(ow, oh, 2); sys->pics.packW = ow; sys->pics.packH = oh; }
    return sys->pics.lent->packTmp;
}

namespace {
// Kodi 21, HDR with the setting on: the decoded frame (any 10/12-bit 4:2:0 layout, via swscale to planar 16-bit)
// tone-mapped into the engine's 8-bit SDR planes
void ToneMapPlanes(CodecSys* sys, const AVFrame* f, Planes& out)
{
    const AVPixelFormat want = AV_PIX_FMT_YUV420P10LE;
    const uint16_t* sp[3];
    ptrdiff_t ss[3];
    int bits = kBits10;
    if (AVPixelFormat(f->format) == want || AVPixelFormat(f->format) == AV_PIX_FMT_YUV420P12LE) {
        if (AVPixelFormat(f->format) == AV_PIX_FMT_YUV420P12LE) bits = kBits12;
        for (int i = 0; i < kPlanes; ++i) { sp[i] = reinterpret_cast<const uint16_t*>(f->data[i]); ss[i] = f->linesize[i]; }
    } else {
        sys->pics.swsHdr = sws_getCachedContext(sys->pics.swsHdr, WorkW(sys), WorkH(sys), AVPixelFormat(f->format), WorkW(sys), WorkH(sys), want, SWS_POINT, nullptr, nullptr, nullptr);
        if (!sys->pics.swsHdr) return;
        int ls[4] = {int(sys->pics.hdrTmp.stride[0]), int(sys->pics.hdrTmp.stride[1]), int(sys->pics.hdrTmp.stride[2]), 0};
        uint8_t* dst[4] = {sys->pics.hdrTmp.data[0], sys->pics.hdrTmp.data[1], sys->pics.hdrTmp.data[2], nullptr};
        sws_scale(sys->pics.swsHdr, f->data, f->linesize, 0, WorkH(sys), dst, ls);
        for (int i = 0; i < kPlanes; ++i) { sp[i] = reinterpret_cast<const uint16_t*>(sys->pics.hdrTmp.data[i]); ss[i] = sys->pics.hdrTmp.stride[i]; }
    }
    uint8_t* const dp[3] = {out.data[0], out.data[1], out.data[2]};
    sys->pics.tm.Run(sp, ss, pm::CodesOf(FileRange(sys->in), bits), WorkW(sys), WorkH(sys), dp, out.stride);
}

// FFmpeg's older names of full range 8 bit pictures say the range in the format: swscale would rewrite it by itself. The codes stay as they are
AVPixelFormat PlainFormat(int f)
{
    return f == AV_PIX_FMT_YUVJ420P ? AV_PIX_FMT_YUV420P : f == AV_PIX_FMT_YUVJ422P ? AV_PIX_FMT_YUV422P : f == AV_PIX_FMT_YUVJ444P ? AV_PIX_FMT_YUV444P : AVPixelFormat(f);
}
void ToPlanes(CodecSys* sys, const AVFrame* f, Planes& out)
{
    const AVPixelFormat format = PlainFormat(f->format);
    if (format == WorkFormat(sys)) {
        const int bytes = WorkBps(sys);
        for (int i = 0; i < kPlanes; ++i) {
            const int ph = i ? (WorkH(sys) + 1) / 2 : WorkH(sys), pw = (i ? (WorkW(sys) + 1) / 2 : WorkW(sys)) * bytes;
            av_image_copy_plane(out.data[i], int(out.stride[i]), f->data[i], f->linesize[i], pw, ph);
        }
        return;
    }
    sys->pics.sws = sws_getCachedContext(sys->pics.sws, WorkW(sys), WorkH(sys), format, WorkW(sys), WorkH(sys), WorkFormat(sys), SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sys->pics.sws) return;
    int ls[4] = {int(out.stride[0]), int(out.stride[1]), int(out.stride[2]), 0};
    uint8_t* dst[4] = {out.data[0], out.data[1], out.data[2], nullptr};
    sws_scale(sys->pics.sws, f->data, f->linesize, 0, WorkH(sys), dst, ls);
}
} // namespace

void PicsIn(CodecSys* sys, const AVFrame* f, int i)
{
    if (sys->pics.toneMap) ToneMapPlanes(sys, f, sys->pics.lent->pic[i]);
    else ToPlanes(sys, f, sys->pics.lent->pic[i]);
    if (sys->pics.toneMap) return;   // BT.709 in limited range already
    const pm::YuvColour from = { Matrix(sys->in), FileRange(sys->in) }, to = TakenFor(sys->in, OutW(sys), OutH(sys)); auto& a = sys->pics.anew;
    if (from.range == to.range && pm::Recode::SameShare(from.matrix, to.matrix)) return;
    if (!a || !(a->from == from && a->to == to) || a->bits != WorkBits(sys)) a.emplace(Pics::Anew{ from, to, WorkBits(sys), pm::Recode(from, to, WorkBits(sys), EngCfg(sys).threads) });
    a->run.Run(sys->pics.lent->pic[i].data, sys->pics.lent->pic[i].stride, WorkW(sys), WorkH(sys));
}

void CopyOut(const CodecSys* sys, const Planes& src, uint8_t* const dst[], const int ds[])
{
    for (int i = 0; i < kPlanes; ++i) {
        const int ph = i ? (WorkH(sys) + 1) / 2 : WorkH(sys), pw = (i ? (WorkW(sys) + 1) / 2 : WorkW(sys)) * WorkBps(sys);
        av_image_copy_plane(dst[i], ds[i], src.data[i], int(src.stride[i]), pw, ph);
    }
}
// once for each picture of the film, at the film's size: the pictures it stands in for are the same one, and an enlarged one has four times the samples and more
void CurveOut(CodecSys* sys, const Planes& src, uint8_t* const dst[], const int ds[], int ow, int oh)
{
    Pics& p = sys->pics; constexpr int kBytes = 2;
    if (!p.curve) {
        p.curveTmp.Alloc(WorkW(sys), WorkH(sys), kBytes);
        const float told = float(sys->in->shown->cll.MaxCLL);   // an engine without our curve: up to the light Kodi was told
        p.curve.emplace(sys->in->screen.curve ? *sys->in->screen.curve : pm::hdr::SdrCurveFor(told / pm::hdr::SdrCurve::kWhite, told, 0, false),
                        pm::YuvColour{ EngCfg(sys).matrix, OutRange(sys->in) }, EngCfg(sys).wide, WorkBits(sys), EngCfg(sys).threads);
    }
    if (&src == &GenPlanes(sys)) PicsNext(sys);   // the test path's made pictures, one after the other in the same planes
    if (std::exchange(p.curved, &src) != &src) {
        const uint8_t* const sp[] = { src.data[0], src.data[1], src.data[2] };
        (*p.curve)(sp, src.stride, WorkW(sys), WorkH(sys), p.curveTmp.data, p.curveTmp.stride);
    }
    if (ow != WorkW(sys) || oh != WorkH(sys)) return ScaleOut(sys, p.curveTmp, AV_PIX_FMT_YUV420P10LE, dst, ds, ow, oh);
    for (int i = 0; i < kPlanes; ++i) av_image_copy_plane(dst[i], ds[i], p.curveTmp.data[i], int(p.curveTmp.stride[i]), int(p.curveTmp.stride[i]), i ? (oh + 1) / 2 : oh);
}
void SeenLay(CodecSys* sys, const pm::vision::PlanesOf<uint8_t>& on, int ow, int oh, int bits, int shift)
{
    pmvs::portable::Seeing as = pmk::SeeingOf(EngCfg(sys), ow, oh); if (Hands10(sys)) as.film.codes = pm::HandedOut(0, 0, true), as.film.light = pm::Light::Pq;   // the curve's pictures
    auto& s = sys->pics.seen; if (!s || !(s->as.film == as.film) || s->as.w != ow || s->as.h != oh || s->bits != bits || s->shift != shift) s.emplace(Pics::SeenOver{ as, bits, shift, pmvs::portable::SeenLayer(as, bits, shift) });
    s->lays.over(on, ow, oh);
}
void ScaleOut(CodecSys* sys, const Planes& src, AVPixelFormat format, uint8_t* const dst[], const int ds[], int ow, int oh)
{
    sys->pics.swsOut = sws_getCachedContext(sys->pics.swsOut, WorkW(sys), WorkH(sys), format, ow, oh, format, SWS_LANCZOS, nullptr, nullptr, nullptr);
    const uint8_t* sp[4] = {src.data[0], src.data[1], src.data[2], nullptr};
    int sl[4] = {int(src.stride[0]), int(src.stride[1]), int(src.stride[2]), 0};
    int dl[4] = {ds[0], ds[1], ds[2], 0};
    if (sys->pics.swsOut) sws_scale(sys->pics.swsOut, sp, sl, 0, WorkH(sys), dst, dl);
}

// 8 bits as they are; 10, low in their words, into the high ones
void PackSemi(const VIDEOCODEC_PICTURE& picture, const Planes& src, int bits, int ow, int oh)
{
    const int ocw = (ow + 1) / 2, och = (oh + 1) / 2;
    const auto to = [&](int i, int row) { return picture.decodedData + picture.planeOffsets[i] + size_t(picture.stride[i]) * size_t(row); };
    const auto from = [&](int i, int row) { return src.data[i] + src.stride[i] * row; };
    if (bits <= 8) {
        for (int y = 0; y < oh; ++y) std::memcpy(to(0, y), from(0, y), size_t(ow));
        for (int y = 0; y < och; ++y) {
            const uint8_t *u = from(1, y), *v = from(2, y); uint8_t* const d = to(1, y);
            for (int x = 0; x < ocw; ++x) { d[2 * x] = u[x]; d[2 * x + 1] = v[x]; }
        }
        return;
    }
    const auto wide = [](const uint8_t* p) { return reinterpret_cast<const uint16_t*>(p); };
    for (int y = 0; y < oh; ++y) {
        const uint16_t* const s = wide(from(0, y)); uint16_t* const d = reinterpret_cast<uint16_t*>(to(0, y));
        for (int x = 0; x < ow; ++x) d[x] = uint16_t(s[x] << kP010Shift);
    }
    for (int y = 0; y < och; ++y) {
        const uint16_t *u = wide(from(1, y)), *v = wide(from(2, y)); uint16_t* const d = reinterpret_cast<uint16_t*>(to(1, y));
        for (int x = 0; x < ocw; ++x) { d[2 * x] = uint16_t(u[x] << kP010Shift); d[2 * x + 1] = uint16_t(v[x] << kP010Shift); }
    }
}

} // namespace pmkodi
