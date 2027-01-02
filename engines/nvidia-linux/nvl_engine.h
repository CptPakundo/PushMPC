// pushmpc.Enhance, backend "nvidia" on Linux: the CUDA engine. One blocking CUDA stream carries everything in order
// (VideoSuperRes queues part of its work on the legacy default stream, which orders only against blocking streams:
// PushFPS VfxSrBackend's finding), so no host wait sits between the stages:
//
//   source planes -> pinned upload slot (CPU copy) -> device planes (async) -> packed RGB (kernel)
//     -> RTX VSR (VideoSuperRes) -> RTX Video HDR (TrueHDR, SDR source on an HDR output) -> enhanced[s % 2]
//   per generated frame j of the pair (s - 1, s): VFG (FrameIndex j of FrameMultiplier k) -> 4:2:0 (kernel)
//     -> pinned output slot (async readback) -> event;   a cut pair: enhanced[A] -> 4:2:0 instead (A held)
//     HUD Lock (nvl_hudlock.h, on unless off): each real frame B updates the lock state against A before the pair's
//     frames are made; each generated frame is composed from A (after VFG / the warp and the cut guard's hold), then 4:2:0
//   the real frame s: enhanced[s % 2] -> 4:2:0 -> pinned output slot -> event
//
// The caller (nvl_backend.h) polls the slots' events in presentation order and copies finished slots into
// VapourSynth frames, so the GPU works ahead while earlier frames are handed out (the pipeline holds 4K output rates
// with the copies overlapped). Linux only (libcuda through nvl_cuda.h, the runtime through nvl_vfx.h).
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "nvl_ampere.h"
#include "nvl_auto.h"
#include "nvl_colour.h"
#include "nvl_cuda.h"
#include "nvl_gpuguard.h"
#include "nvl_hudlock.h"
#include "nvl_nvof.h"
#include "nvl_vfx.h"
#include "../../logic/measure/live_cost.h"   // what the pictures cost: FilmRows

namespace pmvs::nvl {

// what Probe found (once per process)
struct GpuInfo {
    bool driver = false;          // libcuda loaded and cuInit succeeded
    int device = 0, major = 0, minor = 0, driverVersion = 0;   // driverVersion: of the CUDA it brings, which several drivers share
    std::string driverNumber;     // the driver's own, and what was measured or tried with it goes by that (where the system does not say it: CUDA's)
    size_t memBytes = 0;
    std::string name, why;        // why: no driver / no device
    pm::gpu::Arch arch = ArchOf(0, 0, "");   // the GPU table's row (family, card factor fallback, label)
    bool runtime = false;         // the Video Effects runtime folder has the core libraries
    std::string runtimeDir, runtimeWhy;
    Caps caps;
};
// device: -1 = $PUSHMPC_CUDA_DEVICE, else 0. runtimeDir: "" = DefaultRuntimeDir(). selfTest: the Ampere self-test result
// (-1 unknown/not run, 0 failed, 1 passed): set by the caller (nvl_selftest.h) before the caps are final.
GpuInfo ProbeGpu(int device, const std::string& runtimeDir);

struct EngineConfig {
    int srcW = 0, srcH = 0, bits = 8;
    bool srcHdr = false;          // PQ / HLG source (stays HDR; R'G'B' in its own transfer)
    pm::Light light = pm::Light::Sdr;   // how the film holds light, for Colour vision assist (plan.seen)
    std::optional<pm::YuvColour> as;   // the outputs' matrix and range; none: limited BT.2020 (HDR output) or BT.709, as VapourSynth and mpv tag them
    Plan plan;                    // k, VFG quality, VSR level / quality, output size, RTX Video HDR
    float hdrPeak = 1000;         // RTX Video HDR peak luminance (cd/m2, 400..2000)
    bool ampere = false;          // the RTX 30 compatibility (Install before VFG loads)
    int slots = 0;                // pinned output slots (0 = Auto: 2k + 2, at most 18)
    int targetH = 0;              // the height asked for (FlowAt)
    bool deviceOut = false;       // outputs stay in device memory as NV12 / P010 (the decoder's CUDA frames: CopyOut)
    // the same engine: the assist is no part of it, a kept one takes another wish with its next picture (Engine::See)
    bool operator==(const EngineConfig& o) const
    {
        return srcW == o.srcW && srcH == o.srcH && bits == o.bits && srcHdr == o.srcHdr && as == o.as && plan.k == o.plan.k && plan.vfgQuality == o.plan.vfgQuality && plan.vsr == o.plan.vsr
            && plan.vsrQuality == o.plan.vsrQuality && plan.outW == o.plan.outW && plan.outH == o.plan.outH && plan.hdr == o.plan.hdr && hdrPeak == o.hdrPeak && ampere == o.ampere
            && plan.nvof == o.plan.nvof && plan.hudLock == o.plan.hudLock && plan.areas == o.plan.areas && plan.way == o.plan.way && deviceOut == o.deviceOut && targetH == o.targetH;
    }
};

// a source frame as VapourSynth hands it out (planar 4:2:0)
struct SrcView { const uint8_t* data[3] = {}; ptrdiff_t stride[3] = {}; int width = 0, height = 0, bits = 8; InFormat fmt; };
// a finished output frame in pinned host memory (4:2:0, 8 or 10 bits in 16-bit words)
struct OutView { const uint8_t* data[3] = {}; size_t pitch[3] = {}; int width = 0, height = 0, bits = 8; };
// a decoder's CUDA frame (FFmpeg AV_PIX_FMT_CUDA, NVDEC's NV12 / P010) in the decoder's own context: the source of
// UploadDevice (ready once `stream` has run), or the destination of CopyOut
struct DevFrame {
    CUcontext ctx = nullptr; CUstream stream = nullptr;
    CUdeviceptr y = 0, uv = 0; size_t yPitch = 0, uvPitch = 0;
    int width = 0, height = 0; bool p010 = false;
    InFormat fmt;                 // the source's colour (input only)
};

// HUD Lock on the GPU (nvl_hudlock.h), and the areas left alone, which its compose fills with it or without: the state, the weights and the count of one frame size, the host cadence and the
// Auto gate. The engine runs it on its enhanced frames; the self-test (HudSelfTestRun) on the rule's golden sequence.
class HudGpu {
public:
    // module: holds nvl_hud_update / _weight / _compose; exact: built without multiply-add contraction
    bool Init(CudaApi& cu, CUstream stream, CUmodule module, bool exact, int mode, const pm::areas::List& areas, int w, int h, bool tenBit, unsigned outputMode, std::string& err);
    void Free();
    bool Ready() const { return m_cu != nullptr; }
    bool Exact() const { return m_exact; }
    int Mode() const { return m_mode; }
    bool Locking() const { return Ready() && m_gate.Composing(); }
    bool Composing() const { return Locking() || (Ready() && m_filling); }
    unsigned GateState() const { return Ready() ? m_gate.State() : 0u; }
    const HudCadence& Cadence() const { return m_cad; }
    // real frame `cur` (B) after `prev` (A): the update, the weights when composing or counting (always: allWeights),
    // the count every 4th frame (read back one sample later without a wait); all queued on the stream
    bool Update(CUdeviceptr cur, size_t curPitch, CUdeviceptr prev, size_t prevPitch, bool reset, std::string& err, bool allWeights = false);
    // a generated frame in place, from the held real frame A; the hold flags / frames as ToSlot's; locked: with the lock's weights (else the areas alone)
    bool Compose(CUdeviceptr dst, size_t dstPitch, CUdeviceptr held, size_t heldPitch, bool locked, std::string& err,
                 CUdeviceptr holdFlag = 0, CUdeviceptr alt = 0, size_t altPitch = 0, CUdeviceptr holdFlag2 = 0, CUdeviceptr alt2 = 0, size_t alt2Pitch = 0);
    CUdeviceptr StateBuffer() const { return m_state; }     // HudCell per pixel, w * h
    CUdeviceptr WeightBuffer() const { return m_weight; }   // float per pixel, w * h

private:
    bool Launch(CUfunction f, void** args, std::string& err);
    CudaApi* m_cu = nullptr;
    CUstream m_stream = nullptr;
    CUfunction m_update = nullptr, m_weightFn = nullptr, m_compose = nullptr;
    CUdeviceptr m_state = 0, m_weight = 0, m_count = 0;
    unsigned* m_host = nullptr;        // pinned: the count's two sums
    CUevent m_countDone = nullptr;
    HudCadence m_cad;
    hud::AutoGate m_gate{ hud::kOff };   // pushcore's Auto gate, polled on the cadence's counts
    int m_mode = hud::kOff;
    HudAreas m_areas{}; bool m_filling = false;   // the areas left alone; there are some
    int m_w = 0, m_h = 0; bool m_ten = false, m_exact = false; unsigned m_outputMode = 0;
};
// the HUD Lock kernels on this GPU against the rule (hud::Lock) on its golden sequence: exact mismatch counts and the
// golden hash (needs only the driver). 1 = everything matches, 0 = a mismatch or a failure, -1 = not in this build;
// exact: the module built without multiply-add contraction ran (only it promises zero mismatches)
int HudSelfTestRun(const GpuInfo& g, std::string& report, bool& exact);

class Engine {
public:
    ~Engine();
    bool Open(const GpuInfo& gpu, const EngineConfig& cfg, std::string& err);
    const EngineConfig& Config() const { return m_cfg; }
    bool OutTenBit() const { return m_outBits > 8; }
    bool OutHdr() const { return m_outHdr; }
    // Colour vision assist over every picture from the next one on, real, made and held, in the step that writes it (ToSlot); film: how the film holds light. Off: that step is the one without it. Sees: it is laid (not where this build's kernels lack it)
    void See(const pm::vision::Wish& wish, pm::Light film);
    bool Sees() const { return m_cfg.plan.seen.On(); }
    int Slots() const { return int(m_slots.size()); }
    int FreeSlots() const;
    std::string Describe() const { return m_desc; }

    // the source frame into enhanced[parity] (upload, convert, VSR, HDR); queued on the stream
    bool Upload(const SrcView& v, int parity, std::string& err);
    // the same from the decoder's CUDA frame, device to device (no host copy; the decoder's context may differ)
    bool CanTakeDevice() const { return m_toSemiPacked && m_cu && m_cu->cuMemcpy3DPeerAsync; }
    bool UploadDevice(const DevFrame& v, int parity, std::string& err);
    // deviceOut: a ready slot into the caller's CUDA frame (NV12 for 8-bit output, P010 for 10-bit), synchronous
    bool CanWriteDevice() const { return m_cfg.deviceOut && m_toSemiOut && m_cu && m_cu->cuMemcpy3DPeer; }
    // a decoder's context is on `device` and the driver has the peer copies (checked before the engine opens)
    static bool ContextOnDevice(CUcontext ctx, int device, std::string& why);
    bool CopyOut(int slot, const DevFrame& d, std::string& err);
    // into a free output slot (returns its index, or -1): the VFG frame j of k of the pair (enhanced[1 - parity],
    // enhanced[parity]); newPair: the first subframe of a new pair (the inputs are rebound)
    int Generate(int parity, int j, int k, bool newPair, std::string& err);
    // the enhanced frame `parity` as an output (a real frame, or A held over a cut pair)
    int Emit(int parity, std::string& err);
    // slot state: 1 ready, 0 still running, -1 failed
    int Query(int slot);
    bool Wait(int slot, uint32_t timeoutMs);
    OutView View(int slot) const;
    void Release(int slot);
    // after a seek / reset: drain the stream, free every slot
    bool Drain(std::string& err);
    // the GPU cut guard (nvl_gpuguard.h): on when this build has it and it opened; Guard() tests the pair ending at
    // enhanced[parity]; generated frames then hold A on the GPU when the pair is a cut
    bool HasGpuGuard() const { return m_guard.Ready(); }
    bool Guard(int parity, bool compare, std::string& err);
    uint64_t GuardCuts() const { return m_guard.Cuts(); }
    // NVIDIA optical flow (the fast tier): both directions for the pair ending at enhanced[parity];
    // call after Upload, before Generate
    bool HasFlow() const { return m_of.Ready(); }
    bool Flow(int parity, std::string& err);
    // the film is over, its work done (after Drain): what its pictures cost goes into the one store. An engine that closes does it itself
    void EndFilm();
    // HUD Lock (cfg.plan.hudLock; frame generation only). The engine finds the pairs itself: a real frame's update runs
    // at the pair's first Generate (or the cut hold's Emit(1 - parity)); a real frame emitted without a pair (the
    // first, after a seek) starts the state over; Drain does too. Every generated frame is composed after its
    // generation and the cut guard's hold, before the 4:2:0 conversion. Off: no HUD Lock work at all.
    int HudMode() const { return m_hud.Ready() ? m_hud.Mode() : 0; }   // hud::Mode as running (off when not available)
    const std::string& HudWhy() const { return m_hudWhy; }              // why it is off although asked for ("" otherwise)
    // the stats: state 0 off, 1 composing, 4 Auto counting only; the count's last sample (locked, moving pixels)
    void HudStats(unsigned& state, unsigned& locked, unsigned& moving) const
    {
        state = m_hud.GateState(); locked = m_hud.Cadence().LockedPixels(); moving = m_hud.Cadence().MovingPixels();
    }
    // after Upload: the real frame's update now, with the caller's word on whether it forms a pair with the frame
    // before it (contiguous; false = the state starts over). Optional (without it the engine infers the pair from
    // the Generate / Emit calls that follow), but a caller that may emit B before the pair's generated frames calls it.
    bool HudPair(bool paired, std::string& err);
    // the line every route logs at open: "HUD Lock: auto|on|off" (and why it is off when it was asked for)
    std::string HudLogLine() const
    {
        std::string s = std::string("HUD Lock: ") + HudModeName(HudMode());
        if (!HudMode() && !m_hudWhy.empty()) s += " (" + m_hudWhy + ")";
        else if (HudMode() && !m_hud.Exact()) s += " (kernels with nvcc's contraction: this build has no nvl_hudlock.fatbin)";
        if (const std::string left = pm::areas::Words(m_cfg.plan.areas); !left.empty()) s += "; " + left + (m_hud.Composing() || m_cfg.plan.areas.unread ? "" : " (not running: " + m_hudWhy + ")");
        return s;
    }
    // the stats' words: "HUD Lock auto: state 4, locked 0, moving 123456" ("" when off)
    std::string HudStatsLine() const
    {
        if (!HudMode()) return {};
        unsigned st = 0, lk = 0, mv = 0;
        HudStats(st, lk, mv);
        return std::string("HUD Lock ") + HudModeName(HudMode()) + ": state " + std::to_string(st) + ", locked " + std::to_string(lk) + ", moving " + std::to_string(mv);
    }

private:
    struct Image { CUdeviceptr ptr = 0; size_t pitch = 0; void* desc = nullptr; int w = 0, h = 0; bool tenBit = false; };
    struct Slot { void* host = nullptr; size_t pitch[3] = {}; uint8_t* planes[3] = {}; CUevent done = nullptr; bool busy = false;
                  CUdeviceptr dev[2] = {}; size_t devPitch[2] = {}; int w = 0, h = 0; };   // deviceOut: NV12 / P010 in device memory
    // the source in the first stage's input or enhanced[parity], from planar (8 / 16-bit) or semi-planar device planes
    bool Convert(int parity, const CUdeviceptr planes[3], const size_t pitch[3], bool semi, bool wide, int shift, int bits, const InFormat& f, std::string& err);
    bool Cu(CUresult r, const char* what, std::string& err);
    bool Cv(NvCV_Status s, const char* what, std::string& err);
    bool MakeImage(Image& im, int w, int h, bool tenBit, std::string& err);
    void FreeImage(Image& im);
    // holdFlag: a device word; when non-zero at run time the slot gets `alt` instead (the GPU cut guard's hold)
    Seen m_seen{};                // the assist as the kernel reads it
    int ToSlot(const Image& im, std::string& err, CUdeviceptr holdFlag = 0, const Image* alt = nullptr, CUdeviceptr holdFlag2 = 0, const Image* alt2 = nullptr);
    bool Launch(CUfunction f, unsigned gx, unsigned gy, void** args, std::string& err);

    CudaApi* m_cu = nullptr;
    VfxApi m_vfx;
    GpuInfo m_gpu;
    EngineConfig m_cfg;
    CUcontext m_ctx = nullptr;
    CUstream m_stream = nullptr;
    CUmodule m_module = nullptr;
    CUfunction m_toPacked8 = nullptr, m_toPacked16 = nullptr, m_toYuv = nullptr, m_toYuvSeen = nullptr, m_toGray = nullptr, m_warp = nullptr;
    CUfunction m_toSemiPacked = nullptr, m_toSemiOut = nullptr;   // the decoder's CUDA frames in / out (optional)
    CUdeviceptr m_devIn[2] = {}; size_t m_devInPitch[2] = {};      // its NV12 / P010 copied into this context
    void* m_vsr = nullptr; void* m_vsrNext = nullptr; void* m_hdr = nullptr; void* m_vfg = nullptr;
    void* m_vfgLib = nullptr;
    AmpereCompat m_ampere;
    GpuGuard m_guard;
    OpticalFlow m_of;
    bool m_flowFresh = false;       // the flow of the current pair was computed
    // what the film's work costs: one pair of events on the stream per kind of work, read when the next of its kind comes and the card is past them (no
    // wait: while one is under way the next goes without a time)
    struct Span { CUevent from = nullptr, to = nullptr; bool open = false; };
    std::map<pm::measure::Element, Span> m_spans;
    std::optional<pm::measure::FilmRows> m_film;
    void Read(pm::measure::Element e, Span& s);
    template <class Does> bool Timed(pm::measure::Element e, std::string& err, Does&& does);
    // device buffers
    CUdeviceptr m_srcPlane[3] = {}; size_t m_srcPitch[3] = {};
    Image m_packed, m_vsrVia, m_vsrOut, m_hdrOut, m_enh[2], m_vfgOut;
    CUdeviceptr m_yuv[3] = {}; size_t m_yuvPitch[3] = {};
    // pinned upload ring
    struct Up { void* host = nullptr; CUevent done = nullptr; bool used = false; };
    Up m_up[2]; int m_upNext = 0;
    size_t m_upPlaneBytes[3] = {}, m_upPitch[3] = {};
    std::vector<Slot> m_slots;
    int m_outBits = 8; pm::YuvColour m_as; bool m_outHdr = false, m_packedTenBit = false, m_enhTenBit = false;
    std::string m_desc;
    bool m_open = false;
    // HUD Lock
    HudGpu m_hud;
    CUmodule m_hudModule = nullptr;   // nvl_hudlock.fatbin (exact kernels) when this build has it, else the kernels' own copy
    std::string m_hudWhy;
    bool m_hudPending = false, m_hudReset = true; int m_hudParity = 0;   // an uploaded real frame waits for its update
    bool HudStep(bool paired, std::string& err);
    // RTX VSR by the plan's way: once; in two steps (m_vsrVia between them); past the output and back (m_vsrVia, then nvl_shrink)
    bool OpenSr(std::string& what, std::string& err);
    bool MakeVsr(void*& effect, const Image& in, const Image& out, std::string& err);
    bool RunSr(std::string& err);
    CUfunction m_shrink = nullptr; CUdeviceptr m_linear = 0;   // the kernel, and what each code is in linear light (LinearTable)
};

} // namespace pmvs::nvl
