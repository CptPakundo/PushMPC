// frame_buffers.cpp: Kodi's frame buffers: which kind its renderer shows, the engine writing into them in place
#include "../../../base/env.h"   // the one environment reader
#include "adapter.h"
#include "kodi_platform.h"
#if defined(__linux__)
#include <sys/stat.h>
#if !defined(__ANDROID__)
#include <unistd.h>
#endif
#endif
#include <cstdio>

namespace pmkodi {

#if defined(__linux__) && !defined(__ANDROID__)
namespace {
// does Kodi render with GLES (its GBM and some Wayland builds) rather than desktop GL
bool KodiUsesGles()
{
    if (const char* e = pm_env("PUSHMPC_KODI_DMABUF")) return e[0] == '1';
    FILE* m = std::fopen("/proc/self/maps", "r");
    if (!m) return false;
    bool gles = false, gl = false;
    char line[512];
    while (std::fgets(line, sizeof(line), m)) {
        if (std::strstr(line, "libGLESv2.so")) gles = true;
        if (std::strstr(line, "libGL.so") || std::strstr(line, "libOpenGL.so") || std::strstr(line, "libGLX.so")) gl = true;
    }
    std::fclose(m);
    return gles && !gl;
}
} // namespace
#endif

// Which frame buffers Kodi's renderer shows (Linux): dma-bufs only when Kodi can allocate them, its DRM-PRIME
// renderer is on (videoplayer.useprimedecoder, useprimerenderer = EGL) and the GPU's EGL imports the format
// (8-bit I420 as DRM YUV420, 10-bit as P010); else system memory. Planar 10-bit in system memory needs 16-bit
// textures in Kodi's GLES renderer (GL_EXT_texture_norm16); without them the pictures are dithered to 8 bits.
void BufsDecide(InputSys* in, int bits)
{
    in->bufs.dma = false;
    in->bufs.force8 = false;
#if defined(__linux__) && !defined(__ANDROID__)
    if (!KodiUsesGles()) {
        Log(ADDON_LOG_INFO, "frame buffers: system memory (Kodi renders with desktop GL)");
        return;
    }
    const bool ten = bits > 8 && !ToneMap(in);
    const bool gbm = pmk::KodiDrawsBy(pm_env("DISPLAY"), pm_env("WAYLAND_DISPLAY")) == pmk::KodiDraws::Gbm;
    std::string alloc, prime, fmt = "not checked";
    const bool hasAlloc = pmk::KodiHasDmaAllocator(gbm, alloc);
    const bool primeOn = pmk::KodiPrimeRendererOn(kodi::vfs::TranslateSpecialProtocol("special://profile/guisettings.xml"), prime);
    bool fmtOk = false;
    if (hasAlloc && primeOn && (!ten || PM_KODI22)) {   // Kodi 21 has no P010 frame format
        const pmk::EglCaps& caps = pmk::QueryEglCaps();
        const uint32_t fourcc = ten ? pmk::kDrmP010 : pmk::kDrmYuv420;
        fmtOk = caps.formatsKnown && caps.formats.count(fourcc) > 0;
        fmt = std::string(ten ? "P010 " : "YUV420 ") + (!caps.queried ? "unknown (" + caps.how + ")"
                                                     : !caps.formatsKnown ? "unknown (no dma-buf format query, " + caps.how + ")"
                                                     : fmtOk ? "imported (" + caps.how + ")" : "not imported (" + caps.how + ")");
    }
    if (const char* e = pm_env("PUSHMPC_KODI_DMABUF")) fmtOk = fmtOk || e[0] == '1';   // tests: trust the format
    in->bufs.dma = hasAlloc && primeOn && fmtOk;
    Log(ADDON_LOG_INFO, "frame buffers: %s (allocator %s; %s; EGL %s)", in->bufs.dma ? (ten ? "dma-buf, P010" : "dma-buf") : "system memory",
        alloc.c_str(), prime.c_str(), fmt.c_str());
    if (ten && !in->bufs.dma) {
        const pmk::EglCaps& caps = pmk::QueryEglCaps();
        in->bufs.force8 = !ShowsTenBit();
        Log(ADDON_LOG_INFO, "10-bit pictures: %s", in->bufs.force8 ? "dithered to 8 bits (Kodi's GLES renderer has no 16-bit textures here)"
                                                   : caps.norm16 > 0 ? "planar 10-bit (16-bit textures in Kodi's GLES renderer)"
                                                                     : "planar 10-bit (16-bit texture support not known)");
    }
#else
    (void)bits;
#endif
}

bool DmaBufs(const InputSys* in) { return in->bufs.dma; }
bool Packs10(const InputSys* in) { return in->bufs.packs10; }
bool Force8Bit(const InputSys* in) { return in->bufs.force8; }
bool ShowsTenBit()
{
#if defined(__linux__) && !defined(__ANDROID__)
    return !KodiUsesGles() || pm_env("PUSHMPC_KODI_NORM16") || pmk::QueryEglCaps().norm16 != 0;
#else
    return true;
#endif
}

bool EngineLayout(CodecSys* sys)
{
    if (!Eng(sys) || !Eng(sys)->IsGpu() || Test2x(sys)) return false;
    if (!sys->bufs.layoutKnown) { sys->bufs.layoutKnown = Eng(sys)->Layout(sys->bufs.layout); }
    return sys->bufs.layoutKnown;
}
bool EngineSemi(CodecSys* sys) { return EngineLayout(sys) && EngCfg(sys).semiPlanar && PM_KODI22; }
const pmk::OutLayout& Layout(const CodecSys* sys) { return sys->bufs.layout; }
uint64_t HostAlign(const CodecSys* sys, bool engineLayout)
{
    // never on a dma-buf: Kodi fixes its plane layout when it hands the buffer out (no aligned start)
    return engineLayout && !sys->bufs.hostOff && !sys->bufs.dmaOk ? Eng(sys)->HostAlignment() : 0;
}

namespace {
// Kodi's system-memory frame buffer as the engine's output (VK_EXT_external_memory_host): the picture starts on the
// next aligned address inside the buffer (planeOffsets move with it), and that aligned range is imported. Kodi's
// pool recycles its buffers for the life of this decoder, so the imports are cached by address and all released
// with the decoder, on Reset and on a size change (before Kodi can free a buffer).
int HostTarget(CodecSys* sys, VIDEOCODEC_PICTURE& picture, uint64_t align)
{
    const uintptr_t base = reinterpret_cast<uintptr_t>(picture.decodedData);
    const uintptr_t start = (base + align - 1) / align * align;
    const uint64_t size = (sys->bufs.layout.size + align - 1) / align * align;
    if (start + size > base + picture.decodedDataSize) return -1;
    const uint32_t pad = uint32_t(start - base);
    picture.planeOffsets[0] = pad;
    picture.planeOffsets[1] = pad + uint32_t(sys->bufs.layout.offU);
    if (picture.planeOffsets[2]) picture.planeOffsets[2] = pad + uint32_t(sys->bufs.layout.offV);
    const auto key = std::make_pair(uint64_t(start), size);
    auto it = sys->bufs.hostImports.find(key);
    if (it != sys->bufs.hostImports.end()) return it->second;
    std::string err;
    const int id = Eng(sys)->ImportHost(reinterpret_cast<void*>(start), size, err);
    if (id < 0) {
        Log(ADDON_LOG_INFO, "in-place output: Kodi's buffer cannot be imported here (%s): copy path", err.c_str());
        sys->bufs.hostOff = true;
        return -1;
    }
    if (sys->bufs.hostImports.empty()) Log(ADDON_LOG_INFO, "in-place output: the engine writes into Kodi's system-memory frame buffers");
    sys->bufs.hostImports[key] = id;
    return id;
}

// zero copy (Kodi 22 on Linux GBM/Wayland, GPU engine with dma-buf import): Kodi's frame buffers are dma-bufs
// (DRM-PRIME, get_frame_buffer_platform_handle); laid out like the engine's output, the engine writes into them
// directly. Anything unexpected switches to the copy path for good.
int ZeroCopyTarget(CodecSys* sys, const VIDEOCODEC_PICTURE& picture)
{
#if PM_KODI22 && defined(__linux__) && !defined(__ANDROID__)
    if (!sys->bufs.dmaOk || sys->bufs.zcOff || !EngineLayout(sys) || !Eng(sys)->CanImport() || pm_env("PUSHMPC_NO_ZERO_COPY")) return -1;
    VIDEOCODEC_PLATFORM_BUFFER pb{};
    if (!sys->kodi->GetFrameBufferPlatformHandle(picture.videoBufferHandle, pb) || pb.type != VIDEOCODEC_PLATFORM_BUFFER_DRM_PRIME || !pb.handle) {
        if (!sys->bufs.zcNoted) { Log(ADDON_LOG_INFO, "zero copy: Kodi's frame buffers are system memory here (X11 or no dma-buf allocator): copy path"); sys->bufs.zcNoted = true; }
        sys->bufs.zcOff = true;
        return -1;
    }
    const auto* d = static_cast<const KODI_DRM_FRAME_DESCRIPTOR*>(pb.handle);
    // Kodi's CVideoBufferDMA leaves the object size at 0: the dma-buf's own size
    uint64_t objSize = d->nb_objects >= 1 ? uint64_t(d->objects[0].size) : 0;
    if (!objSize && d->nb_objects >= 1 && d->objects[0].fd >= 0) {
        const off_t end = lseek(d->objects[0].fd, 0, SEEK_END);
        if (end > 0) objSize = uint64_t(end);
        lseek(d->objects[0].fd, 0, SEEK_SET);
    }
    // planar (3 planes: Y, U, V) or the engine's semi-planar P010 / NV12 (2 planes: Y, interleaved UV)
    const bool semi = EngineSemi(sys);
    const auto& L = d->layers[0];
    const bool layoutOk = d->nb_objects == 1 && d->objects[0].fd >= 0 && objSize >= sys->bufs.layout.size && d->nb_layers >= 1 &&
                          L.nb_planes == (semi ? 2 : kPlanes) && L.planes[0].offset == 0 && L.planes[1].offset == sys->bufs.layout.offU &&
                          (semi || L.planes[2].offset == sys->bufs.layout.offV) &&
                          int(L.planes[0].pitch) == sys->bufs.layout.pitchY && int(L.planes[1].pitch) == sys->bufs.layout.pitchC;
    if (!layoutOk) {
        const auto& P = d->layers[0].planes;
        Log(ADDON_LOG_WARNING, "zero copy: Kodi's dma-buf layout differs (objects %u size %llu, layers %u, planes %u, offsets %llu/%llu/%llu "
            "pitches %lld/%lld; engine size %llu offsets 0/%llu/%llu pitches %d/%d): copy path", d->nb_objects,
            static_cast<unsigned long long>(objSize), d->nb_layers, d->layers[0].nb_planes, static_cast<unsigned long long>(P[0].offset),
            static_cast<unsigned long long>(P[1].offset), static_cast<unsigned long long>(P[2].offset), static_cast<long long>(P[0].pitch),
            static_cast<long long>(P[1].pitch), static_cast<unsigned long long>(sys->bufs.layout.size), static_cast<unsigned long long>(sys->bufs.layout.offU),
            static_cast<unsigned long long>(sys->bufs.layout.offV), sys->bufs.layout.pitchY, sys->bufs.layout.pitchC);
        sys->bufs.zcOff = true;
        return -1;
    }
    const int fd = d->objects[0].fd;
    struct stat st{};
    if (fstat(fd, &st) != 0) { sys->bufs.zcOff = true; return -1; }
    const auto key = std::make_pair(uint64_t(st.st_dev), uint64_t(st.st_ino));
    auto it = sys->bufs.imports.find(key);
    if (it != sys->bufs.imports.end()) return it->second;
    std::string err;
    const int id = Eng(sys)->Import(fd, objSize, err);
    if (id < 0) {
        Log(ADDON_LOG_WARNING, "zero copy: import of Kodi's dma-buf failed (%s): copy path", err.c_str());
        sys->bufs.zcOff = true;
        return -1;
    }
    if (sys->bufs.imports.empty()) Log(ADDON_LOG_INFO, "zero copy: the engine writes into Kodi's dma-buf frame buffers");
    sys->bufs.imports[key] = id;
    return id;
#else
    (void)picture;
    return -1;
#endif
}
} // namespace

int InPlaceTarget(CodecSys* sys, VIDEOCODEC_PICTURE& picture, uint64_t hostAlign)
{
    if (sys->bufs.dmaOk && !sys->bufs.zcOff) return ZeroCopyTarget(sys, picture);
    return hostAlign ? HostTarget(sys, picture, hostAlign) : -1;   // may move planeOffsets to an aligned start
}
void InPlaceDone(CodecSys* sys) { ++sys->bufs.zeroCopied; }
void InPlaceOff(CodecSys* sys) { sys->bufs.zcOff = sys->bufs.hostOff = true; }
unsigned long long InPlaceCount(const CodecSys* sys) { return sys->bufs.zeroCopied; }

// Kodi on Wayland/GBM registers a dma-buf pool first in its buffer manager, so the add-on's frame buffers can be
// DRM-PRIME even though it asked for a CPU format. Only Kodi's DRM-PRIME renderer shows those (GLES, with
// videoplayer.useprimedecoder on); its other renderers show nothing or crash (desktop GL: Kodi issue 29344). So,
// unless the inputstream found that renderer (DecideFrameBuffers), the dma-buf pool is configured with a decoy size
// once (the manager reuses a pool only for the same format and size), and every real request then comes from a
// system-memory pool. A dma-buf that still arrives is given back and asked for again.
void CheckBufferPool(CodecSys* sys)
{
#if defined(__linux__) && !defined(__ANDROID__)   // Kodi 21 has the same dma-buf pool on Wayland/GBM
    if (sys->bufs.poolChecked) return;
    sys->bufs.poolChecked = true;
    // dma-bufs as the inputstream decided (allocator, Kodi's DRM-PRIME renderer, EGL format), and 10-bit only as the
    // engine's P010 (a planar 10-bit dma-buf depends on Kodi's libdrm and is not what its renderer is used to)
    sys->bufs.dmaOk = DmaBufs(sys->in) && (OutBits(sys) == 8 || EngineSemi(sys));
    Log(ADDON_LOG_INFO, "frame buffers: %s", sys->bufs.dmaOk ? "dma-buf allowed" : "system memory");
    if (sys->bufs.dmaOk) return;
    VIDEOCODEC_PICTURE d{};
    // always 8-bit I420, a format the dma-buf pool knows (DRM_FORMAT_YUV420): a 10-bit request may translate to no
    // fourcc there, which leaves the pool unconfigured (and Kodi stalls or crashes on its buffers)
    d.videoFormat = VIDEOCODEC_FORMAT_I420;
    d.width = 16; d.height = 16;
    d.stride[0] = 32; d.stride[1] = d.stride[2] = 16;
    constexpr uint32_t kDecoyU = 512, kDecoyV = 768;
    d.planeOffsets[0] = 0; d.planeOffsets[1] = kDecoyU; d.planeOffsets[2] = kDecoyV;
    d.decodedDataSize = 4096;   // never a real picture's size
    if (sys->kodi->GetFrameBuffer(d)) sys->kodi->ReleaseFrameBuffer(d.videoBufferHandle);
#else
    (void)sys;
#endif
}
bool KeepSysMemIfNeeded(CodecSys* sys, VIDEOCODEC_PICTURE& picture)
{
#if PM_KODI22 && defined(__linux__) && !defined(__ANDROID__)
    if (sys->bufs.dmaOk) return true;
    for (int attempt = 0; attempt < 2; ++attempt) {
        VIDEOCODEC_PLATFORM_BUFFER pb{};
        if (!sys->kodi->GetFrameBufferPlatformHandle(picture.videoBufferHandle, pb) || pb.type != VIDEOCODEC_PLATFORM_BUFFER_DRM_PRIME) return true;
        Log(ADDON_LOG_WARNING, "Kodi handed out a dma-buf frame buffer its renderer cannot take: asking for system memory");
        sys->kodi->ReleaseFrameBuffer(picture.videoBufferHandle);
        picture.videoBufferHandle = nullptr;
        picture.decodedDataSize += 4096;   // a size no dma-buf pool is configured for
        if (!sys->kodi->GetFrameBuffer(picture)) return false;
    }
    return true;
#else
    (void)picture;
    return true;
#endif
}

void ReleaseImports(CodecSys* sys)
{
    if (Eng(sys)) {
        for (auto& kv : sys->bufs.imports) Eng(sys)->ReleaseImport(kv.second);
        for (auto& kv : sys->bufs.hostImports) Eng(sys)->ReleaseImport(kv.second);
    }
    sys->bufs.imports.clear();
    sys->bufs.hostImports.clear();
    sys->bufs.layoutKnown = false;
}

} // namespace pmkodi
