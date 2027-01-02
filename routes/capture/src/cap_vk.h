// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode: the Vulkan device capture mode owns (instance with the window system's surface, device with the
// swapchain and dma-buf import), shared with the portable GPU engine (pmvs::gpu::Context::Adopt), and the screen: a
// swapchain the present shader fills from a YUV buffer (the engine's output, or a picture from host memory), scaled to
// the window with the aspect ratio kept.
#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "volk.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "../../../logic/picture/colour_vision.h"
#include "../../../logic/status/status_box.h"   // the status text as a picture
#include "cap_core.h"
#include "vk_context.h"

namespace pmc {

struct VBuf { VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; VkDeviceSize size = 0; void* map = nullptr; };
struct VImg { VkImage i = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; VkImageView v = VK_NULL_HANDLE; int w = 0, h = 0; };
struct VPipe { VkDescriptorSetLayout dsl = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE; VkPipeline p = VK_NULL_HANDLE; };

class Vk {
public:
    ~Vk();
    // surfaceExts: the instance extensions of the window system (empty: no screen, tests)
    bool CreateInstance(const std::vector<const char*>& surfaceExts, std::string& err);
    bool CreateDevice(VkSurfaceKHR surface, const std::string& want, bool allowCpu, std::string& err);
    // the engine's context on this device (one per process)
    std::shared_ptr<pmvs::gpu::Context> EngineContext(std::string& why);

    bool Buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, VBuf& out, std::string& err);
    void Free(VBuf& b);
    bool Image(int w, int h, VkFormat f, VkImageUsageFlags usage, VImg& out, std::string& err);
    void Free(VImg& i);
    // numbers: the shader's constants 0, 1, ..., fixed in this pipeline
    bool Pipe(const uint32_t* code, size_t bytes, const std::vector<VkDescriptorType>& types, uint32_t push, VPipe& out, std::string& err, const std::vector<float>& numbers = {});
    void Free(VPipe& p);
    VkResult Submit(const VkSubmitInfo& si, VkFence fence);
    // a linear dma-buf as a storage buffer the shaders read (the fd stays the caller's)
    bool ImportDmabuf(int fd, VkDeviceSize size, VBuf& out, std::string& err);
    int MemType(uint32_t bits, VkMemoryPropertyFlags want) const;

    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    std::mutex qlock;
    std::string name;
    bool cpuDevice = false, dmabuf = false, surfaces = false;
    bool colorspaces = false;   // VK_EXT_swapchain_colorspace (HDR swapchains)
    // NVIDIA optical flow (VK_NV_optical_flow, RTX): its own queue family, handed to the engine (Context::Adopt)
    bool opticalFlow = false;
    uint32_t ofFamily = 0;
    VkQueue ofQueue = VK_NULL_HANDLE;
    VkPhysicalDeviceLimits limits{};
private:
    VkPhysicalDeviceMemoryProperties m_mem{};
    std::shared_ptr<pmvs::gpu::Context> m_ctx;
};

// where a planar 8-bit YUV 4:2:0 picture sits in a buffer (byte offsets and pitches)
// bits: 8 (a byte a sample) or 9..16 (little-endian 16-bit samples); pq: BT.2020 PQ content, else BT.709 SDR
struct YuvLayout { VkDeviceSize offY = 0, offU = 0, offV = 0; int pitchY = 0, pitchC = 0, w = 0, h = 0, cw = 0, ch = 0, bits = 8; bool pq = false; };

// the swapchain and the present shader
class Screen {
public:
    ~Screen();
    // hdr: an HDR10 swapchain (BT.2020 PQ, A2B10G10R10) when the surface offers one; Hdr() says what was made, HdrWhy() why not. No surface: no
    // window, the picture stays here (Read), packed for a window of the format `bare`
    bool Init(Vk* vk, VkSurfaceKHR surface, int w, int h, bool hdr, std::string& err, VkFormat bare = VK_FORMAT_UNDEFINED);
    bool Resize(int w, int h, std::string& err);
    int Width() const { return m_w; }
    int Height() const { return m_h; }
    // waits until this frame's resources are free (the previous use of the slot), then acquires the next image (the
    // screen's refresh). false + err on a failure; 0 = acquired, 1 = the swapchain must be made again (Resize)
    int Begin(std::string& err);
    // the status text over the next pictures, painted for this size in this output's signal (null = none); drawn by Record, at window pixels
    void Lay(std::shared_ptr<const pm::StatusPicture> p) { m_box = std::move(p); }
    // Colour vision assist over the next pictures, whoever made them, under the status text; as often as the caller likes, outside Begin and Present too. false: it cannot be drawn (err, said
    // once), and the pictures stay without it
    bool See(const pm::vision::Wish& w, std::string& err);
    // records the picture (yuv in buffer b, layout L) into cb: the present shader into this frame's image, its copy into
    // the swapchain image
    bool Record(VkCommandBuffer cb, VkBuffer b, const YuvLayout& L, std::string& err);
    // the semaphores of this frame for a submission the caller makes (the engine's Export)
    VkSemaphore AcquireSem() const;
    VkSemaphore RenderSem() const;
    // after the caller's submission: what to wait for before the slot is used again
    void SetWait(std::function<void()> wait);
    // nothing is shown for now: what the last pictures held (an engine and its buffers) goes back, once the card is done with them. As often as the caller likes
    void Rest();
    // a picture from host memory: upload, record, submit, present
    bool ShowHost(const I420& pic, std::string& err);
    // presents the acquired image (after the caller's submission signalled RenderSem). 1 = make the swapchain again
    int Present(std::string& err);
    // without a window: the packed texels of what ShowHost made, before Present
    bool Read(std::vector<uint32_t>& px, std::string& err);
    VkFormat Format() const { return m_format; }
    bool Hdr() const { return m_hdr; }
    const std::string& HdrWhy() const { return m_hdrWhy; }
    // SDR pictures in an HDR output: PQ's reference white (ITU-R BT.2408; Wayland's colour management gives PQ the same one),
    // which the compositor scales to the user's own SDR brightness
    static constexpr float kSdrWhite = 203.f;
private:
    bool MakeSwapchain(std::string& err);
    void DropSwapchain();
    void Idle();
    struct Slot {
        VkSemaphore acquire = VK_NULL_HANDLE;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VImg img;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VBuf upload, box;                    // box: the status text's bytes, of the parts with these serials, at this place
        uint64_t text = 0, graphs = 0;
        VkRect2D at{};
        std::function<void()> wait;
    };
    bool Box(Slot& s);   // m_box in this slot's buffer; false = nothing to show
    std::shared_ptr<const pm::StatusPicture> m_box;
    Vk* m_vk = nullptr;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkSwapchainKHR m_sc = VK_NULL_HANDLE;
    VkFormat m_format = VK_FORMAT_UNDEFINED;
    bool m_swapRB = false, m_hdrWanted = false, m_hdr = false;
    std::string m_hdrWhy;
    int m_w = 0, m_h = 0;
    std::vector<VkImage> m_images;
    std::vector<VkSemaphore> m_render;   // per swapchain image
    Slot m_slot[2];
    int m_cur = 0;
    uint32_t m_image = 0;
    VkCommandPool m_pool = VK_NULL_HANDLE;
    VkDescriptorPool m_dpool = VK_NULL_HANDLE;
    VPipe m_present, m_eyed;                                     // the picture; with the assist, for that wish in that kind of window
    struct Eyes { pm::vision::Wish wish; bool hdr = false; bool operator==(const Eyes&) const = default; } m_eyes;
    bool m_blind = false;                                        // ... which could not be made
};

} // namespace pmc
