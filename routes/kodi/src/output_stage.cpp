// output_stage.cpp: a queued picture into Kodi's frame buffer
#include "adapter.h"

namespace pmkodi {

namespace {
#if defined(_WIN32)
// a pushcore ring picture read back into Kodi's buffer: NV12 / P010 on Kodi 22 (the DXVA renderer's single-copy
// formats), planar on Kodi 21
VIDEOCODEC_RETVAL EmitPc(CodecSys* sys, VIDEOCODEC_PICTURE& picture, const Out& q)
{
    const pmk::Slot& s = q.slot;
    const pmk::PushcoreRoute& route = *PcRoute(sys);
    const int bytes = route.OutTenBit() ? 2 : 1;
    const int w = OutW(sys), h = OutH(sys), cw = w / 2, ch = h / 2;
#if PM_KODI22
    const bool semi = true;
    picture.videoFormat = route.OutTenBit() ? VIDEOCODEC_FORMAT_P010 : VIDEOCODEC_FORMAT_NV12;
    if (route.Hdr()) picture.hdrType = VIDEOCODEC_HDR_TYPE_HDR10;
#else
    const bool semi = false;
    picture.videoFormat = route.OutTenBit() ? VIDEOCODEC_FORMAT_YUV420P10 : VIDEOCODEC_FORMAT_I420;
#endif
    picture.width = uint32_t(w);
    picture.height = uint32_t(h);
    picture.planeOffsets[0] = 0;
    picture.stride[0] = uint32_t(w * bytes);
    picture.planeOffsets[1] = picture.stride[0] * uint32_t(h);
    if (semi) {
        picture.stride[1] = uint32_t(cw * 2 * bytes);
        picture.stride[2] = 0;
        picture.planeOffsets[2] = 0;
        picture.decodedDataSize = size_t(picture.planeOffsets[1]) + size_t(picture.stride[1]) * size_t(ch);
    } else {
        picture.stride[1] = picture.stride[2] = uint32_t(cw * bytes);
        picture.planeOffsets[2] = picture.planeOffsets[1] + picture.stride[1] * uint32_t(ch);
        picture.decodedDataSize = size_t(picture.planeOffsets[2]) + size_t(picture.stride[2]) * size_t(ch);
    }
    picture.pts = s.pts;
    if (!sys->kodi->GetFrameBuffer(picture)) { Log(ADDON_LOG_WARNING, "Kodi gave no frame buffer"); return VC_ERROR; }
    uint8_t* const dst[3] = {picture.decodedData + picture.planeOffsets[0], picture.decodedData + picture.planeOffsets[1],
                             semi ? nullptr : picture.decodedData + picture.planeOffsets[2]};
    const int ds[3] = {int(picture.stride[0]), int(picture.stride[1]), int(picture.stride[2])};
    std::string err;
    if (!(q.pc < 0 ? PcRoute(sys)->Stand(Pic(sys, q.pic).Yuv(), dst, ds, semi, err) : PcRoute(sys)->Read(q.pc, dst, ds, semi, err))) WarnOnce(sys, "pushcore readback: %s", err);
    const bool status = FramesOut(sys, s);
    unsigned long long out = 0, generated = 0;
    FramesCounts(sys, out, generated);
    if (status)
        Log(ADDON_LOG_INFO, "%llu pictures out, pushcore delivered %llu generated frames (%llu missing: the real frame shown)",
            out, static_cast<unsigned long long>(PcRoute(sys)->Delivered()),
            static_cast<unsigned long long>(PcRoute(sys)->Missed()));
    return VC_PICTURE;
}
#endif
} // namespace

VIDEOCODEC_RETVAL Emit(CodecSys* sys, VIDEOCODEC_PICTURE& picture, const Out& q)
{
#if defined(_WIN32)
    if (PcRoute(sys)) return EmitPc(sys, picture, q);   // the film's own picture where pushcore took none or gave none too: a film has one format
#endif
    if (GpuLost(sys)) return VC_NONE;
    const pmk::Slot& s = q.slot;
    // what Kodi was told goes out: HDR10 from an engine that makes it, else the film's own picture with the curve; ordinary pictures never from an engine that makes HDR10
    const bool ten = Hands10(sys), gives = Eng(sys) && bool(Eng(sys)->Hdr()) == ten;
    const int bits = OutBits(sys), bytes = bits > 8 ? 2 : 1;
    const int ow = OutW(sys), oh = OutH(sys), ocw = (ow + 1) / 2, och = (oh + 1) / 2;
    // The picture's layout, one of three:
    //  - engine: the GPU engine's own output layout (planar, or NV12 / P010 on Windows with Kodi 22, the DXVA
    //    renderer's copy-only formats), so the engine can write into Kodi's buffer in place: a dma-buf (Linux
    //    GBM/Wayland with a GLES renderer) or Kodi's system memory imported as host memory; else its readback is
    //    copied straight into the buffer;
    //  - P010 packed on the CPU (Windows, Kodi 22, the CPU engine);
    //  - plain planar (Kodi 21, the CPU engine elsewhere, the x2 test path).
    const bool engineLayout = gives && EngineLayout(sys);
    const bool semi = engineLayout && EngineSemi(sys);
    const bool p010Cpu = !engineLayout && Packs10(sys->in) && bits > 8;
#if PM_KODI22
    picture.videoFormat = semi ? (bits > 8 ? VIDEOCODEC_FORMAT_P010 : VIDEOCODEC_FORMAT_NV12)
                          : p010Cpu ? VIDEOCODEC_FORMAT_P010 : bits > 8 ? VIDEOCODEC_FORMAT_YUV420P10 : VIDEOCODEC_FORMAT_I420;
    if (ten) picture.hdrType = VIDEOCODEC_HDR_TYPE_HDR10;
#else
    picture.videoFormat = bits > 8 ? VIDEOCODEC_FORMAT_YUV420P10 : VIDEOCODEC_FORMAT_I420;
#endif
    picture.width = uint32_t(ow);
    picture.height = uint32_t(oh);
    CheckBufferPool(sys);   // before the layout: dma-bufs only where Kodi's renderer takes them
    const uint64_t hostAlign = HostAlign(sys, engineLayout);
    picture.planeOffsets[0] = 0;
    picture.stride[0] = uint32_t(ow * bytes);
    if (engineLayout) {
        picture.stride[0] = uint32_t(Layout(sys).pitchY);
        picture.stride[1] = uint32_t(Layout(sys).pitchC);
        picture.stride[2] = semi ? 0 : uint32_t(Layout(sys).pitchC);
        picture.planeOffsets[1] = uint32_t(Layout(sys).offU);
        picture.planeOffsets[2] = semi ? 0 : uint32_t(Layout(sys).offV);
        // host import: room to start the picture on an aligned address inside Kodi's buffer
        picture.decodedDataSize = size_t(Layout(sys).size + (hostAlign ? 2 * hostAlign : 0));
    } else if (p010Cpu) {
        picture.stride[1] = uint32_t(ocw * 4);
        picture.stride[2] = 0;
        picture.planeOffsets[1] = picture.stride[0] * uint32_t(oh);
        picture.planeOffsets[2] = 0;
        picture.decodedDataSize = size_t(picture.planeOffsets[1]) + size_t(picture.stride[1]) * size_t(och);
    } else {
        picture.stride[1] = picture.stride[2] = uint32_t(ocw * bytes);
        picture.planeOffsets[1] = picture.stride[0] * uint32_t(oh);
        picture.planeOffsets[2] = picture.planeOffsets[1] + picture.stride[1] * uint32_t(och);
        picture.decodedDataSize = size_t(picture.planeOffsets[2]) + size_t(picture.stride[2]) * size_t(och);
    }
    picture.pts = s.pts;
    if (!sys->kodi->GetFrameBuffer(picture)) { Log(ADDON_LOG_WARNING, "Kodi gave no frame buffer"); return VC_ERROR; }
    if (!KeepSysMemIfNeeded(sys, picture)) return VC_ERROR;
    const int zc = engineLayout ? InPlaceTarget(sys, picture, hostAlign) : -1;   // the imported Kodi buffer the engine writes into, or -1
    uint8_t* dst[4] = {};
    int ds[3] = {};
    const auto inPlanes = [&] { const Planes& pack = PackPlanes(sys, ow, oh); for (int i = 0; i < kPlanes; ++i) { dst[i] = pack.data[i]; ds[i] = int(pack.stride[i]); } };   // written there, packed into the picture then
    if (p010Cpu) {
        inPlanes();
    } else {
        for (int i = 0; i < kPlanes; ++i) { dst[i] = picture.decodedData + picture.planeOffsets[i]; ds[i] = int(picture.stride[i]); }
        if (semi) { dst[2] = nullptr; ds[2] = 0; }
    }
    pm_yuv_out kodiOut{};
    for (int i = 0; i < kPlanes; ++i) { kodiOut.data[i] = dst[i]; kodiOut.stride[i] = ds[i]; }
    std::string err;
    bool done = false;
    const Planes* srcp = &Pic(sys, q.pic);
    GrainShows(sys, s.pts);
    const double t0 = pm::MonoS(); const bool stood = Eng(sys) && Eng(sys)->Stands();
    if (zc >= 0) {
        done = s.real ? Eng(sys)->RealInto(q.current, zc, err) : Eng(sys)->GenerateInto(s.t, zc, err);
        if (done) { InPlaceDone(sys); if (!s.real) FramesGenerated(sys); }
        else { Log(ADDON_LOG_WARNING, "in-place output failed (%s): copy path from now on", err.c_str()); InPlaceOff(sys); err.clear(); }
    }
    if (done || !gives) {
    } else if (!s.real) {
        if (!Test2x(sys)) {
            done = Eng(sys)->Generate(s.t, kodiOut, err);   // the engine's readback straight into Kodi's buffer
            if (done) FramesGenerated(sys);
        } else {
            const Planes& gen = GenPlanes(sys);
            if (Eng(sys)->Generate(s.t, gen.YuvOut(), err)) { srcp = &gen; FramesGenerated(sys); }
        }
    } else if (((RealFromEngine(sys) && !Test2x(sys)) || semi || GpuFrames(sys) || GrainInEngine(sys))) {
        done = Eng(sys)->Real(q.current, kodiOut, err);   // through the engine: upscaled, or in its NV12 / P010 layout
    }
    LateWork(sys, t0);
    if (!err.empty() && !Eng(sys)->Stands()) WarnOnce(sys, "engine: %s", err);
    if (Eng(sys) && !stood && Eng(sys)->Stands()) { PicsStood(sys); return Emit(sys, picture, q); }   // it may still write into this picture too: Kodi never gets it back, and the film takes another
    if (!done && GpuFrames(sys) && srcp == &Pic(sys, q.pic)) { sys->kodi->ReleaseFrameBuffer(picture.videoBufferHandle); return VC_NONE; }   // the engine gave none, and there are no planes of the film's own
    if (!done) {   // the film's own picture, where the engine changes nothing of it (x1) or did not give one (an error), as large as the others. Changed on the way, it is written in planes first where the engine's layout is packed
        const bool asItIs = !ten && !Test2x(sys) && !RealFromEngine(sys);
        if (semi && !asItIs) inPlanes();
        if (ten) CurveOut(sys, *srcp, dst, ds, ow, oh);
        else if (!asItIs) ScaleOut(sys, *srcp, WorkFormat(sys), dst, ds, ow, oh);
        else if (!semi) CopyOut(sys, *srcp, dst, ds);
        if (semi) PackSemi(picture, asItIs ? *srcp : PackPlanes(sys, ow, oh), bits, ow, oh);
    }
    if (!ten && !(done && Eng(sys)->Laid()) && zc < 0) {   // Kodi's own memory: its rows; a picture still to be packed: where it is made
        const pm::grain::Storage packed = bits > 8 ? pm::grain::kP010 : pm::grain::kNv12;
        if (semi) GrainLay(sys, { picture.decodedData + picture.planeOffsets[0], picture.stride[0] }, ow, oh, packed, s.pts);
        else GrainLay(sys, { dst[0], size_t(ds[0]) }, ow, oh, pm::grain::StorageOf(uint32_t(WorkBits(sys))), s.pts);
    }
    if (EngCfg(sys).vision.On() && !(done && Eng(sys)->LaysSeen())) {   // last, over whatever made the picture, also one that stands in for the engine's
        constexpr int kP010Shift = 6; uint8_t* const colours = picture.decodedData + picture.planeOffsets[1];
        if (semi) SeenLay(sys, { picture.decodedData + picture.planeOffsets[0], ptrdiff_t(picture.stride[0]), colours, colours + bytes, ptrdiff_t(picture.stride[1]), 2 }, ow, oh, bits, bits > 8 ? kP010Shift : 0);
        else SeenLay(sys, { dst[0], ds[0], dst[1], dst[2], ds[1] }, ow, oh, bits, 0);
    }
    if (p010Cpu) PackSemi(picture, PackPlanes(sys, ow, oh), bits, ow, oh);
    HdrLook(sys);
    const bool status = FramesOut(sys, s);
    if (status && Eng(sys)) {
        unsigned long long out = 0, generated = 0;
        FramesCounts(sys, out, generated);
        const pmk::EngineStats st = Eng(sys)->Stats();
        Log(ADDON_LOG_INFO, "%llu pictures out (%llu generated, %llu written in place), cuts %llu, motion %.1f ms, generated frame %.1f ms",
            out, generated,
            InPlaceCount(sys), static_cast<unsigned long long>(st.cuts), st.meMs, st.genMs);
    }
    return VC_PICTURE;
}

} // namespace pmkodi
