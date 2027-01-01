// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode on the portable GPU engine (engines/gpu, Vulkan): the captured picture goes to the GPU
// once (host memory: one copy into a staging buffer; a linear dma-buf: imported, no copy), the conversion to YUV, the
// motion search and the cut guard run there, generated (and NIS / FSR1 upscaled) frames go from the engine's buffer
// straight into the window (Export), never through host memory.
#pragma once
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "cap_core.h"
#include "cap_source.h"
#include "cap_vk.h"
#include "gpu_backend.h"
#include "gpu_engine.h"
#include "../../../engines/grain/cost.h"   // MayTake

namespace pmc {

struct GpuRequest {
    int w = 0, h = 0;              // the captured picture (even)
    int outW = 0, outH = 0;        // the window (the upscaling target); 0 = no upscaling
    std::string upscaler = "auto"; // auto | nis | fsr | off
    bool hostOut = false;          // outputs read back into host memory (the dump, tests) instead of Export
    int bits = 8;                  // 8 (BT.709 SDR) or 10 (pq: an HDR capture, BT.2020 PQ): the engine's own 16-bit path
    bool pq = false;
    double fps = 0, hz = 0;        // the film's rate (0: not seen yet, judged as a film is planned) and the screen's
    int smoother = PM_SMOOTHER_AUTO;
    int hudLock = -1;              // HUD Lock: pushmpc::hud::Mode (0 off, 1 on, 2 auto; --hud-lock); -1 = the setting (HudLock, default Auto)
    std::function<void(const std::string&)> log, detail;   // what the user should know of the running engine; every line of the grain meter (empty: nobody asked)
};

class GpuPipeline {
public:
    ~GpuPipeline();
    bool Open(Vk& vk, const GpuRequest& r, std::string& desc, std::string& err);
    // a captured frame; its release runs once the GPU has read it
    bool Add(uint64_t idx, bool discontinuity, SourceFrame& f, std::string& err);
    std::vector<uint64_t> Frames() const;
    std::vector<uint64_t> Discontinuities() const;
    // the picture of this pick into the screen's acquired image (the engine's submission waits for the acquire and
    // signals the screen's render semaphore), or into host memory (hostOut)
    bool Show(const Pick& p, Screen* screen, I420* host, std::string& err);
    // runs the releases of frames the GPU has read
    void Poll();
    bool Idle() { Poll(); return m_pending.empty() && m_eng.use_count() <= 1; }   // nobody reads a picture of it or into it any more
    int OutW() const { return m_outW; }
    int OutH() const { return m_outH; }
    std::optional<pm::PortableAsk> Plan(const std::string& preset, int vrr) const { return m_eng ? PlanAsk(pmvs::gpu::PlanCosts(*m_eng), m_h, vrr, preset) : std::nullopt; }   // grain removal counts in it
    bool OtherAt(double fps) const;   // for a film of that rate Auto's enlarging would go, or come back: this engine cannot, its pictures have one size
    int Later() const { return m_eng ? m_eng->Later() : 0; }   // Timeline::later
    void Rate(double fps) { if (m_eng) m_eng->GrainMay(pm::grain::MayTake(fps, m_preset)); }   // HostPipeline::Rate
    pm::live::Lack GrainLack() const { return m_eng ? m_eng->GrainLack() : pm::live::Lack{}; }
    pm::live::Lack LargerLack() const { return m_eng ? m_eng->Larger().lack : pm::live::Lack{}; }
    uint64_t Generated() const { return m_generated; }
    uint64_t Cuts() const { return m_cuts; }
    std::string Stats() const;
private:
    struct Entry { uint64_t idx = 0; bool alone = false; int slot = -1, pair = -1; bool estimated = false, cut = false; };   // alone: no pair ends in it
    struct Upload { VBuf staging; VkDescriptorSet set = VK_NULL_HANDLE, setImg = VK_NULL_HANDLE; uint64_t ticket = 0; };
    struct Pending { uint64_t ticket = 0; std::function<void()> release; };
    Entry* Find(uint64_t idx);
    bool Pair(Entry& e, std::string& err);   // its motion from the entry before, begun once
    bool Settle(Entry& e, std::string& err);
    void Trim();
    bool RecordConvert(VkCommandBuffer cb, const pmvs::gpu::Engine::PlanarDesc& d, VkBuffer src, VkDeviceSize srcBytes, int pitchPx, int offPx, int w, int h, PixFmt fmt, Upload& u, std::string& err);
    Vk* m_vk = nullptr;
    std::shared_ptr<pmvs::gpu::Engine> m_eng; pmvs::gpu::Config m_asked;   // asked: what it was set up with, before it judged the enlarging
    VPipe m_conv;
    VkDescriptorPool m_dpool = VK_NULL_HANDLE;
    Upload m_up[3];
    int m_upNext = 0;
    std::map<uint64_t, VBuf> m_dmabufs;   // imported dma-bufs by inode (PipeWire reuses a few buffers)
    std::deque<Entry> m_q;
    std::deque<Pending> m_pending;
    int m_w = 0, m_h = 0, m_outW = 0, m_outH = 0;
    bool m_hostOut = false, m_dmabufFailed = false, m_pq = false;
    int m_bits = 8; std::string m_preset;
    uint64_t m_generated = 0, m_cuts = 0, m_dmabufFrames = 0, m_hostFrames = 0;
};

} // namespace pmc
