// The GPU scene-cut guard (nvl_gpuguard.h). Host side of PushFPS's PushMpcCutGuard (GPL-3.0, PushMPC's patch) for the
// Slang-compiled CUDA kernels.
#include "nvl_gpuguard.h"
#include <cstring>

#ifdef PMVS_NVL_GPU_GUARD
extern "C" const unsigned char nvl_guard_sc_fatbin[];
#endif

namespace pmvs::nvl {

namespace {
// Slang's CUDA prelude: ByteAddressBuffer / RWByteAddressBuffer = { uint32_t* data; size_t sizeInBytes; }
struct ByteBuf { uint64_t data = 0; uint64_t bytes = 0; };
struct ScGlobals { uint64_t constants; ByteBuf previous, current, flags; };
static_assert(sizeof(ByteBuf) == 16 && sizeof(ScGlobals) == 8 + 3 * 16, "Slang binding layout");
uint32_t F(float v) { uint32_t u; std::memcpy(&u, &v, 4); return u; }
}

bool GpuGuard::Built()
{
#ifdef PMVS_NVL_GPU_GUARD
    return true;
#else
    return false;
#endif
}

bool GpuGuard::Cu(CUresult r, const char* what, std::string& err)
{
    if (r == CUDA_SUCCESS) return true;
    err = std::string("cut guard: ") + what + ": CUDA " + m_cu->Error(r);
    return false;
}

bool GpuGuard::Open(CudaApi& cu, CUstream stream, uint32_t width, uint32_t height, bool tenBit, std::string& err)
{
    Close();
    m_cu = &cu; m_stream = stream; m_w = width; m_h = height; m_tenBit = tenBit;
#ifndef PMVS_NVL_GPU_GUARD
    err = "this build has no GPU cut guard (no slangc at build time): the CPU guard runs";
    return false;
#else
    if (!Cu(cu.cuModuleLoadData(&m_sc, nvl_guard_sc_fatbin), "load VfgShotChange", err) || !Cu(cu.cuModuleGetFunction(&m_scMain, m_sc, "main_0"), "VfgShotChange main", err)
        || !Cu(cu.cuModuleGetGlobal(&m_scGlobals, &m_scGlobalsSize, m_sc, "SLANG_globalParams"), "VfgShotChange globals", err)) { Close(); return false; }
    if (m_scGlobalsSize != sizeof(ScGlobals)) {
        err = "cut guard: Slang's binding layout is not the expected one (" + std::to_string(m_scGlobalsSize) + " bytes)";
        Close(); return false;
    }
    if (!Cu(cu.cuMemAlloc(&m_scConst, kConstants * 4), "constants", err) || !Cu(cu.cuMemAlloc(&m_results, kResultBytes), "results", err)
        || !Cu(cu.cuMemsetD8Async(m_results, 0, kResultBytes, stream), "clear results", err)
        || !Cu(cu.cuMemHostAlloc(&m_count, 8, CU_MEMHOSTALLOC_PORTABLE), "count", err)) { Close(); return false; }
    std::memset(m_count, 0, 8);
    m_ready = true;
    return true;
#endif
}

void GpuGuard::Close()
{
    if (m_cu) {
        for (CUdeviceptr* p : { &m_scConst, &m_results }) if (*p) { m_cu->cuMemFree(*p); *p = 0; }
        if (m_count) { m_cu->cuMemFreeHost(m_count); m_count = nullptr; }
        if (m_sc) { m_cu->cuModuleUnload(m_sc); m_sc = nullptr; }
    }
    m_ready = false;
}

uint64_t GpuGuard::Cuts() const { return m_count ? *static_cast<volatile uint32_t*>(m_count) : 0; }

bool GpuGuard::Test(CUdeviceptr previous, CUdeviceptr current, size_t pitch, unsigned parity, bool compare, std::string& err)
{
    if (!m_ready) { err = "cut guard not open"; return false; }
    const uint64_t frameBytes = uint64_t(pitch) * m_h;
    const Params& p = params;
    // PushMpcCutGuard::record's constants
    const uint32_t c[kConstants] = { m_w, m_h, uint32_t(pitch), m_tenBit ? 1u : 0u, parity & 1u, compare ? 1u : 0u,
        F(p.cutSad), F(p.cutHistogram), F(p.replacementSad), F(p.replacementHistogram), F(p.flashSad), F(p.flashHistogram),
        F(p.baselineAttack), F(p.baselineRelease), F(p.holdSad), F(p.barLuma), p.barTaps, p.features,
        F(p.areaX0), F(p.areaY0), F(p.areaX1), F(p.areaY1), F(p.barChangeBins), F(p.barPicture), p.barPersist, F(p.scoreThreshold), 0u };   // the last, ahead: nothing reads a film ahead here yet
    const ScGlobals g{ m_scConst, { previous, frameBytes }, { current, frameBytes }, { m_results, kResultBytes } };
    return Cu(m_cu->cuMemcpyHtoDAsync(m_scConst, c, sizeof(c), m_stream), "constants", err)
        && Cu(m_cu->cuMemcpyHtoDAsync(m_scGlobals, &g, sizeof(g), m_stream), "bindings", err)
        && Cu(m_cu->cuLaunchKernel(m_scMain, 1, 1, 1, 256, 1, 1, 0, m_stream, nullptr, nullptr), "pair test", err)
        && Cu(m_cu->cuMemcpyDtoHAsync(m_count, m_results + 48, 4, m_stream), "cut count", err);
}

} // namespace pmvs::nvl
