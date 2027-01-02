// engine_test: the Vulkan zero-copy route (vulkan_backend.cpp) with frames on a Vulkan device this test makes, as FFmpeg's
// hwupload would hand them to vf_pushmpc: NV12 as two images (R8 luma, R8G8 chroma), one timeline semaphore per frame.
// A moving box at x4 with a timestamp discontinuity: every output comes out (Dedup's held-back lookahead included), in
// pushcore order, real frames exact, no pair across the gap (the engine output contract's row portable-vulkan-zc/nv12,
// engine_output.h); then the files that switch between 24p and 30p (TestCadences). Included by mpv_engine_test.cpp (Pic, CHECK_MSG); runs
// only when asked (PUSHMPC_TEST_GPU=1, or PUSHMPC_TEST_VULKAN=1 with a CPU Vulkan device such as lavapipe).
#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include "../../platform/os/live_show.h"   // what the app hears
#include <mutex>
#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace vkzc {

struct Vk {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem{};
    std::string name;
#define PFN(n) PFN_##n n = nullptr;
    PFN(vkDestroyInstance) PFN(vkEnumeratePhysicalDevices) PFN(vkGetPhysicalDeviceProperties) PFN(vkGetPhysicalDeviceQueueFamilyProperties)
    PFN(vkGetPhysicalDeviceMemoryProperties) PFN(vkGetPhysicalDeviceFeatures2) PFN(vkCreateDevice) PFN(vkGetDeviceProcAddr)
    PFN(vkDestroyDevice) PFN(vkGetDeviceQueue) PFN(vkCreateImage) PFN(vkDestroyImage) PFN(vkGetImageMemoryRequirements) PFN(vkAllocateMemory)
    PFN(vkFreeMemory) PFN(vkBindImageMemory) PFN(vkCreateBuffer) PFN(vkDestroyBuffer) PFN(vkGetBufferMemoryRequirements) PFN(vkBindBufferMemory)
    PFN(vkMapMemory) PFN(vkUnmapMemory) PFN(vkCreateSemaphore) PFN(vkDestroySemaphore) PFN(vkWaitSemaphores) PFN(vkSignalSemaphore) PFN(vkGetSemaphoreCounterValue) PFN(vkCreateCommandPool)
    PFN(vkDestroyCommandPool) PFN(vkAllocateCommandBuffers) PFN(vkBeginCommandBuffer) PFN(vkEndCommandBuffer) PFN(vkResetCommandBuffer)
    PFN(vkCmdPipelineBarrier) PFN(vkCmdCopyBufferToImage) PFN(vkCmdCopyImageToBuffer) PFN(vkQueueSubmit) PFN(vkQueueWaitIdle) PFN(vkDeviceWaitIdle)
#undef PFN
};

inline std::mutex& QueueLock() { static std::mutex m; return m; }
inline void LockQ(void*, uint32_t, uint32_t) { QueueLock().lock(); }
inline void UnlockQ(void*, uint32_t, uint32_t) { QueueLock().unlock(); }

inline uint32_t MemType(const Vk& v, uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < v.mem.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (v.mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

// the device: Vulkan 1.2, a graphics + compute queue, every feature it has enabled (as FFmpeg enables what it can)
inline bool Open(Vk& v, bool allowCpu, std::string& why)
{
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (lib) v.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(lib, "vkGetInstanceProcAddr")));
#else
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (lib) v.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
#endif
    if (!v.gipa) { why = "no Vulkan loader"; return false; }
    auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(v.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    VkApplicationInfo ai{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    ai.pApplicationName = "engine_test"; ai.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &ai;
    if (!createInstance || createInstance(&ici, nullptr, &v.inst) != VK_SUCCESS) { why = "vkCreateInstance failed"; return false; }
#define LI(n) v.n = reinterpret_cast<PFN_##n>(v.gipa(v.inst, #n));
    LI(vkDestroyInstance) LI(vkEnumeratePhysicalDevices) LI(vkGetPhysicalDeviceProperties) LI(vkGetPhysicalDeviceQueueFamilyProperties)
    LI(vkGetPhysicalDeviceMemoryProperties) LI(vkGetPhysicalDeviceFeatures2) LI(vkCreateDevice) LI(vkGetDeviceProcAddr)
#undef LI
    uint32_t n = 0;
    v.vkEnumeratePhysicalDevices(v.inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    if (n) v.vkEnumeratePhysicalDevices(v.inst, &n, devs.data());
    int best = -1, bestScore = -1;
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceProperties p{};
        v.vkGetPhysicalDeviceProperties(devs[i], &p);
        if (VK_API_VERSION_MINOR(p.apiVersion) < 2 && VK_API_VERSION_MAJOR(p.apiVersion) == 1) continue;
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && !allowCpu) continue;
        const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (score > bestScore) { bestScore = score; best = int(i); }
    }
    if (best < 0) { why = "no usable Vulkan device"; return false; }
    v.phys = devs[size_t(best)];
    { VkPhysicalDeviceProperties p{}; v.vkGetPhysicalDeviceProperties(v.phys, &p); v.name = p.deviceName; }
    v.vkGetPhysicalDeviceMemoryProperties(v.phys, &v.mem);
    uint32_t qn = 0;
    v.vkGetPhysicalDeviceQueueFamilyProperties(v.phys, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> q(qn);
    v.vkGetPhysicalDeviceQueueFamilyProperties(v.phys, &qn, q.data());
    int fam = -1;
    for (uint32_t i = 0; i < qn && fam < 0; ++i) if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) fam = int(i);
    if (fam < 0) { why = v.name + ": no graphics + compute queue"; return false; }
    v.family = uint32_t(fam);
    VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceVulkan11Features f11{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
    f11.pNext = &f12;
    VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    f2.pNext = &f11;
    v.vkGetPhysicalDeviceFeatures2(v.phys, &f2);
    if (!f12.timelineSemaphore) { why = v.name + ": no timeline semaphores"; return false; }
    const float prio = 1.f;
    VkDeviceQueueCreateInfo qi{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qi.queueFamilyIndex = v.family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.pNext = &f2; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qi;
    if (v.vkCreateDevice(v.phys, &dci, nullptr, &v.dev) != VK_SUCCESS) { why = v.name + ": vkCreateDevice failed"; return false; }
#define LD(n) v.n = reinterpret_cast<PFN_##n>(v.vkGetDeviceProcAddr(v.dev, #n));
    LD(vkDestroyDevice) LD(vkGetDeviceQueue) LD(vkCreateImage) LD(vkDestroyImage) LD(vkGetImageMemoryRequirements) LD(vkAllocateMemory)
    LD(vkFreeMemory) LD(vkBindImageMemory) LD(vkCreateBuffer) LD(vkDestroyBuffer) LD(vkGetBufferMemoryRequirements) LD(vkBindBufferMemory)
    LD(vkMapMemory) LD(vkUnmapMemory) LD(vkCreateSemaphore) LD(vkDestroySemaphore) LD(vkWaitSemaphores) LD(vkSignalSemaphore) LD(vkGetSemaphoreCounterValue) LD(vkCreateCommandPool)
    LD(vkDestroyCommandPool) LD(vkAllocateCommandBuffers) LD(vkBeginCommandBuffer) LD(vkEndCommandBuffer) LD(vkResetCommandBuffer)
    LD(vkCmdPipelineBarrier) LD(vkCmdCopyBufferToImage) LD(vkCmdCopyImageToBuffer) LD(vkQueueSubmit) LD(vkQueueWaitIdle) LD(vkDeviceWaitIdle)
#undef LD
    v.vkGetDeviceQueue(v.dev, v.family, 0, &v.queue);
    VkCommandPoolCreateInfo pci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pci.queueFamilyIndex = v.family;
    if (v.vkCreateCommandPool(v.dev, &pci, nullptr, &v.pool) != VK_SUCCESS) { why = "vkCreateCommandPool failed"; return false; }
    VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cai.commandPool = v.pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    if (v.vkAllocateCommandBuffers(v.dev, &cai, &v.cb) != VK_SUCCESS) { why = "vkAllocateCommandBuffers failed"; return false; }
    return true;
}

// one NV12 frame (ten: P010): two images (R8 w x h, R8G8 w/2 x h/2; R16, R16G16), device memory, a timeline semaphore
struct Frame {
    bool ten = false;
    VkImage img[2] = {};
    VkDeviceMemory mem[2] = {};
    VkSemaphore sem = VK_NULL_HANDLE;
    uint64_t value = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};
inline bool MakeFrame(Vk& v, int w, int h, Frame& f, bool ten = false)
{
    f.ten = ten;
    for (int p = 0; p < 2; ++p) {
        VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ii.imageType = VK_IMAGE_TYPE_2D; ii.format = ten ? p ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R16_UNORM : p ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8_UNORM;
        ii.extent = { uint32_t(p ? w / 2 : w), uint32_t(p ? h / 2 : h), 1 }; ii.mipLevels = 1; ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (v.vkCreateImage(v.dev, &ii, nullptr, &f.img[p]) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        v.vkGetImageMemoryRequirements(v.dev, f.img[p], &mr);
        VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = mr.size; mai.memoryTypeIndex = MemType(v, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mai.memoryTypeIndex == UINT32_MAX) mai.memoryTypeIndex = MemType(v, mr.memoryTypeBits, 0);
        if (v.vkAllocateMemory(v.dev, &mai, nullptr, &f.mem[p]) != VK_SUCCESS || v.vkBindImageMemory(v.dev, f.img[p], f.mem[p], 0) != VK_SUCCESS) return false;
    }
    VkSemaphoreTypeCreateInfo st{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE; st.initialValue = 0;
    VkSemaphoreCreateInfo sci{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    sci.pNext = &st;
    return v.vkCreateSemaphore(v.dev, &sci, nullptr, &f.sem) == VK_SUCCESS;
}
inline void FreeFrame(Vk& v, Frame& f)
{
    for (int p = 0; p < 2; ++p) { if (f.img[p]) v.vkDestroyImage(v.dev, f.img[p], nullptr); if (f.mem[p]) v.vkFreeMemory(v.dev, f.mem[p], nullptr); }
    if (f.sem) v.vkDestroySemaphore(v.dev, f.sem, nullptr);
    f = Frame{};
}

// a host-visible staging buffer of NV12's size (tight rows)
struct Staging { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; uint8_t* map = nullptr; size_t size = 0; };
inline bool MakeStaging(Vk& v, size_t size, Staging& s)
{
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (v.vkCreateBuffer(v.dev, &bi, nullptr, &s.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr{};
    v.vkGetBufferMemoryRequirements(v.dev, s.buf, &mr);
    VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size; mai.memoryTypeIndex = MemType(v, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX || v.vkAllocateMemory(v.dev, &mai, nullptr, &s.mem) != VK_SUCCESS) return false;
    if (v.vkBindBufferMemory(v.dev, s.buf, s.mem, 0) != VK_SUCCESS) return false;
    void* p = nullptr;
    if (v.vkMapMemory(v.dev, s.mem, 0, size, 0, &p) != VK_SUCCESS) return false;
    s.map = static_cast<uint8_t*>(p); s.size = size;
    return true;
}

// buffer <-> frame on our queue (under the queue lock the engine shares), waited for. up: upload, and the frame's
// semaphore set to value + 1; down: read back (the frame is in GENERAL, its last writer already finished)
inline bool Transfer(Vk& v, Frame& f, Staging& s, int w, int h, bool up)
{
    std::lock_guard<std::mutex> lk(QueueLock());
    v.vkResetCommandBuffer(v.cb, 0);
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    v.vkBeginCommandBuffer(v.cb, &bi);
    VkImageMemoryBarrier b[2] = {};
    for (int p = 0; p < 2; ++p) {
        b[p].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b[p].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b[p].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        b[p].oldLayout = up ? VK_IMAGE_LAYOUT_UNDEFINED : f.layout; b[p].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b[p].srcQueueFamilyIndex = b[p].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b[p].image = f.img[p]; b[p].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    }
    v.vkCmdPipelineBarrier(v.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    VkBufferImageCopy r[2] = {};
    r[0].bufferOffset = 0; r[0].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; r[0].imageExtent = { uint32_t(w), uint32_t(h), 1 };
    r[1].bufferOffset = VkDeviceSize(w) * h * (f.ten ? 2 : 1); r[1].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; r[1].imageExtent = { uint32_t(w / 2), uint32_t(h / 2), 1 };
    for (int p = 0; p < 2; ++p) {
        if (up) v.vkCmdCopyBufferToImage(v.cb, s.buf, f.img[p], VK_IMAGE_LAYOUT_GENERAL, 1, &r[p]);
        else v.vkCmdCopyImageToBuffer(v.cb, f.img[p], VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &r[p]);
    }
    VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_HOST_READ_BIT;
    v.vkCmdPipelineBarrier(v.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    v.vkEndCommandBuffer(v.cb);
    VkTimelineSemaphoreSubmitInfo ts{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    const uint64_t sig = f.value + 1;
    ts.signalSemaphoreValueCount = 1; ts.pSignalSemaphoreValues = &sig;
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1; si.pCommandBuffers = &v.cb;
    if (up) { si.pNext = &ts; si.signalSemaphoreCount = 1; si.pSignalSemaphores = &f.sem; }
    if (v.vkQueueSubmit(v.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) return false;
    if (v.vkQueueWaitIdle(v.queue) != VK_SUCCESS) return false;
    if (up) f.value = sig;
    f.layout = VK_IMAGE_LAYOUT_GENERAL;
    return true;
}

inline pmeng_image Image(const Frame& f, int w, int h)
{
    pmeng_image im = pmSized<pmeng_image>();
    im.mem = PMENG_MEM_VULKAN; im.fmt = f.ten ? PMENG_FMT_P010 : PMENG_FMT_NV12; im.width = uint32_t(w); im.height = uint32_t(h);
    im.range = 1; im.matrix = 1; im.primaries = 1; im.transfer = 1;
    for (int p = 0; p < 2; ++p) {
        im.vk[p].image = reinterpret_cast<void*>(f.img[p]);
        im.vk[p].aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        im.vk[p].layout = int32_t(f.layout);
        im.vk[p].semaphore = reinterpret_cast<void*>(f.sem);
        im.vk[p].value = f.value;
    }
    im.vk_planes = 2;
    return im;
}

// a driver that refuses one of the engine's submissions: the engine finds its functions through these
namespace refusing {
inline PFN_vkGetInstanceProcAddr ofInstance = nullptr; inline PFN_vkGetDeviceProcAddr ofDevice = nullptr; inline PFN_vkQueueSubmit submits = nullptr;
inline int at = -1;   // so many are let through first; below 0: none is refused
inline VKAPI_ATTR VkResult VKAPI_CALL Submit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) { return at >= 0 && at-- == 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : submits(q, n, s, f); }
inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Device(VkDevice d, const char* name)
{
    const PFN_vkVoidFunction f = ofDevice(d, name); if (std::strcmp(name, "vkQueueSubmit")) return f;
    submits = reinterpret_cast<PFN_vkQueueSubmit>(f); return reinterpret_cast<PFN_vkVoidFunction>(Submit);
}
inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Instance(VkInstance i, const char* name)
{
    const PFN_vkVoidFunction f = ofInstance(i, name); if (std::strcmp(name, "vkGetDeviceProcAddr")) return f;
    ofDevice = reinterpret_cast<PFN_vkGetDeviceProcAddr>(f); return reinterpret_cast<PFN_vkVoidFunction>(Device);
}
}  // namespace refusing

} // namespace vkzc

// a submission of the engine's that the driver refuses, each one of a picture's in turn: the engine says that it took the picture (PMENG_OK) exactly where the picture's semaphore moves on, which is
// what the filter goes by (pmeng.h submit), and the next call tells the failure
static void TestTakenIn(logic_test::Counts& lt_counts_, const pmeng_api* api, vkzc::Vk& v, vkzc::Staging& stg, pmeng_device dev, bool allowCpu)
{
    using namespace vkzc;
    constexpr int kW = 160, kH = 90, kFilm = 4, kRefusedAt = 2, kMost = 16;
    refusing::ofInstance = v.gipa; dev.vk_get_instance_proc_addr = reinterpret_cast<void*>(&refusing::Instance);
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = kW; st.height = kH; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1; st.range = st.matrix = 1;
    int before = 0, behind = 0; bool all = false;   // refused: the submission that takes the picture in, one behind it; all: each was tried
    for (int n = 0; n < kMost && !all; ++n) {
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        void* const h = api->open(&dev, &st, (std::string("smoother=2\nforce_multiplier=2\n") + (allowCpu ? "vulkan_allow_cpu=1\n" : "")).c_str(), &out, err, sizeof(err)); CHECK_MSG(h, "a refused submission: open: %s", err); if (!h) return;
        std::vector<Frame> film(kFilm);
        for (int s = 0; s <= kRefusedAt; ++s) {
            Frame& f = film[size_t(s)]; CHECK_MSG(MakeFrame(v, kW, kH, f), "a refused submission: frame"); std::memset(stg.map, 60 + 40 * s, size_t(kW) * kH); std::memset(stg.map + size_t(kW) * kH, 128, size_t(kW) * kH / 2);
            CHECK_MSG(Transfer(v, f, stg, kW, kH, true), "a refused submission: upload");
            const pmeng_image im = Image(f, kW, kH); if (s == kRefusedAt) refusing::at = n;
            const int r = api->submit(h, &im, int64_t(s) * 41667, 0); const bool refused = s == kRefusedAt && refusing::at < 0; refusing::at = -1; const std::string why = api->last_error(h);
            v.vkDeviceWaitIdle(v.dev); uint64_t is = 0; v.vkGetSemaphoreCounterValue(v.dev, f.sem, &is); const bool taken = is == f.value + 1;
            CHECK_MSG((r == PMENG_OK) == taken && (taken || is == f.value), "picture %d, submission %d of it refused %d: the engine answers %d, its semaphore went from %llu to %llu (%s)", s, n, refused, r, (unsigned long long)f.value, (unsigned long long)is, why.c_str());
            int p; pmeng_out_info oi = pmSized<pmeng_out_info>(); while ((p = api->peek(h, &oi, 0)) == 1) api->skip(h);
            CHECK_MSG((r < 0 || p < 0) == refused && (p == 0 || *api->last_error(h)), "picture %d, submission %d of it refused %d: submit answers %d, the next call %d (%s)", s, n, refused, r, p, api->last_error(h));
            if (s == kRefusedAt) { all = !refused; ++(taken ? behind : before); }
        }
        api->close(h); v.vkDeviceWaitIdle(v.dev); for (Frame& f : film) FreeFrame(v, f);
    }
    std::printf("vulkan zero copy, a refused submission: %d before the picture is in, %d behind it\n", before, behind - 1);
    CHECK_MSG(all && before > 0 && behind > 1, "a refused submission: every one tried %d, %d before the picture is in, %d behind it", all, before, behind - 1);
}

static void TestVulkanZeroCopy(logic_test::Counts& lt_counts_, const pmeng_api* api, bool allowCpu)
{
    using namespace vkzc;
    eo::Scene c; c.cutTol = 3;   // the engine output contract's scene; NV12 through the GPU: the cut background within 3 codes
    const int W = c.w, H = c.h;
    Vk v;
    std::string why;
    if (!Open(v, allowCpu, why)) { logic_test::Skip(lt_counts_, "vulkan zero copy: " + why); if (v.dev) v.vkDestroyDevice(v.dev, nullptr); if (v.inst) v.vkDestroyInstance(v.inst, nullptr); return; }
    std::printf("vulkan zero copy: test device %s\n", v.name.c_str());
    Staging stg;
    CHECK_MSG(MakeStaging(v, size_t(std::max(W, grain_film::kW)) * std::max(H, grain_film::kH) * 3, stg), "vulkan zero copy: staging buffer");
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_VULKAN;
    dev.vk_instance = v.inst; dev.vk_physical_device = v.phys; dev.vk_device = v.dev;
    dev.vk_get_instance_proc_addr = reinterpret_cast<void*>(v.gipa);
    dev.vk_queue_family = v.family; dev.vk_queue_index = 0;
    dev.vk_lock_queue = LockQ; dev.vk_unlock_queue = UnlockQ;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = 24000; st.fps_den = 1001;
    pmeng_output out = pmSized<pmeng_output>();
    char err[512] = {};
    void* h = api->open(&dev, &st, "smoother=4\n", &out, err, sizeof(err));
    CHECK_MSG(h && std::strcmp(out.engine, "portable-vulkan") == 0, "vulkan zero copy: open: %s %s", h ? out.engine : "", err);
    std::vector<Pic> srcs;
    std::vector<Frame> frames;
    Frame dst;
    CHECK_MSG(MakeFrame(v, W, H, dst), "vulkan zero copy: output frame");
    eo::Judge j("mpv", GrainSet::on ? "portable-vulkan-zc/nv12+grain" : "portable-vulkan-zc/nv12", c, false);
    int outputs = 0;
    if (h) {
        std::printf("vulkan zero copy: %s | %s\n", out.engine, out.description);
        CHECK_GRAIN("vulkan zero copy", out.description);
        auto drain = [&]() {
            pmeng_out_info oi = pmSized<pmeng_out_info>();
            while (api->peek(h, &oi, 0) == 1) {
                const pmeng_image di = Image(dst, W, H);
                if (api->write(h, &di) != PMENG_OK) { CHECK_MSG(false, "vulkan zero copy: write: %s", api->last_error(h)); return; }
                // the engine signalled value + 1 and left the planes in GENERAL
                dst.value += 1; dst.layout = VK_IMAGE_LAYOUT_GENERAL;
                VkSemaphoreWaitInfo wi{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
                wi.semaphoreCount = 1; wi.pSemaphores = &dst.sem; wi.pValues = &dst.value;
                CHECK_MSG(v.vkWaitSemaphores(v.dev, &wi, 5000000000ull) == VK_SUCCESS, "vulkan zero copy: output %d not signalled", outputs);
                CHECK_MSG(Transfer(v, dst, stg, W, H, false), "vulkan zero copy: read back");
                Pic got(W, H, PMENG_FMT_NV12);
                std::memcpy(got.p[0].data(), stg.map, size_t(W) * H);
                std::memcpy(got.p[1].data(), stg.map + size_t(W) * H, size_t(W) * H / 2);
                ++outputs;
                const bool same = oi.source < srcs.size() && srcs[size_t(oi.source)].p[0] == got.p[0];   // luma: the chroma went through the GPU
                j.Out(oi.source, oi.subframe, same, [&](int x, int y) { return got.Y(x, y); });
            }
        };
        for (int s = 0; s < c.n; ++s) {
            srcs.emplace_back(W, H, PMENG_FMT_NV12);
            Pic& src = srcs.back();
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) src.SetY(x, y, eo::Luma(c, s, x, y));
            src.FillChroma(128);
            frames.emplace_back();
            Frame& f = frames.back();
            CHECK_MSG(MakeFrame(v, W, H, f), "vulkan zero copy: frame %d", s);
            std::memcpy(stg.map, src.p[0].data(), size_t(W) * H);
            std::memcpy(stg.map + size_t(W) * H, src.p[1].data(), size_t(W) * H / 2);
            CHECK_MSG(Transfer(v, f, stg, W, H, true), "vulkan zero copy: upload %d", s);
            const pmeng_image im = Image(f, W, H);
            j.Submitted(uint64_t(s));
            const int r = api->submit(h, &im, int64_t(s) * 41708, s == c.discAt ? PMENG_SUBMIT_DISCONTINUITY : 0u);
            CHECK_MSG(r == PMENG_OK, "vulkan zero copy: submit %d -> %d %s", s, r, api->last_error(h));
            f.value += 1;   // the engine signalled value + 1 when its import was done
            drain();
        }
        if (api->finish) CHECK_MSG(api->finish(h) == PMENG_OK, "vulkan zero copy: finish");
        drain();
        lt_counts_.failed += j.Verdict(api->pending(h));   // the count includes Dedup's held-back outputs at the discontinuity
        char sbuf[512]; api->stats(h, sbuf, sizeof(sbuf));
        std::printf("vulkan zero copy: %d outputs; %s\n", outputs, sbuf);
        api->close(h);
    }
    if (GrainSet::on) {   // a film whose picture is too small to be measured keeps its grain, and the app hears that from this engine itself: no stage stands in front of it (file_pace.h GrainWish)
        pmeng_stream wide = st; wide.width = 960; wide.height = 400; pmeng_output o = pmSized<pmeng_output>(); void* const g = api->open(&dev, &wide, "smoother=4\n", &o, err, sizeof(err)); std::string heard;
        const auto record = [] { std::string s; for (const auto& x : pm::live::List()) if (const auto r = pm::live::Read(x.text); r && r->player == pm::live::Program()) for (const auto& l : r->lacks) s += pm::live::LackText(l); return s; };
        for (const double until = pm::MonoMs() + 5000; g && (heard = record()).empty() && pm::MonoMs() < until;) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_MSG(g && heard == "GrainRemoval size 960.0 400.0", "vulkan zero copy, a film of 960x400 keeps its grain: the app hears '%s'; %s", heard.c_str(), g ? o.description : err);
        if (g) api->close(g);
    }
    {   // the cadence rows: a ring of source frames, one output frame (one queue: an upload comes after the engine's copy of the frame before)
        const int dw = GrainSet::on ? grain_film::kW : 160, dh = GrainSet::on ? grain_film::kH : 90;   // a film with grain has to be large enough to be measured
        std::vector<Frame> ring(9); size_t at = 0;
        for (Frame& f : ring) CHECK_MSG(MakeFrame(v, dw, dh, f), "vulkan zero copy: cadence frame");
        Frame& o = ring[8];
        const auto luma = [](const Pic& p) { return p.p[0].size(); };
        Door d; d.dev = dev; d.fmt = PMENG_FMT_NV12;
        d.in = [&](Pic& p) {
            at = (at + 1) % 8;
            std::memcpy(stg.map, p.p[0].data(), luma(p)); std::memcpy(stg.map + luma(p), p.p[1].data(), p.p[1].size());
            CHECK_MSG(Transfer(v, ring[at], stg, dw, dh, true), "vulkan zero copy: cadence upload");
            return Image(ring[at], dw, dh);
        };
        d.sent = [&] { ring[at].value += 1; };
        d.out = [&](Pic&) { return Image(o, dw, dh); };
        d.got = [&](Pic& p) {
            o.value += 1; o.layout = VK_IMAGE_LAYOUT_GENERAL;
            VkSemaphoreWaitInfo wi{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO }; wi.semaphoreCount = 1; wi.pSemaphores = &o.sem; wi.pValues = &o.value;
            CHECK_MSG(v.vkWaitSemaphores(v.dev, &wi, 5000000000ull) == VK_SUCCESS && Transfer(v, o, stg, dw, dh, false), "vulkan zero copy: cadence read back");
            std::memcpy(p.p[0].data(), stg.map, luma(p)); std::memcpy(p.p[1].data(), stg.map + luma(p), p.p[1].size());
        };
#ifdef _WIN32
        if (GrainSet::on) { TestGrainFilm(lt_counts_, api, allowCpu, d); TestGrainFilm(lt_counts_, api, allowCpu, d, "portable-vulkan", "smoother=2\nupscaler=off\n", true); }
        else
#endif
        TestCadences(lt_counts_, api, "portable-vulkan", allowCpu, d);
        TestTwosAtOne(lt_counts_, api, "portable-vulkan", allowCpu, d);
        v.vkDeviceWaitIdle(v.dev);
        for (Frame& f : ring) FreeFrame(v, f);
    }
    if (!GrainSet::on) {   // an ordinary film in HDR (mpv_engine_test_hdr.h): 8 bit in, 10 out, and 10 in
        constexpr int hw = mpv_hdr::W, hh = mpv_hdr::H; std::array<std::vector<Frame>, 2> rings; std::array<Frame, 2> to; size_t at = 0;
        for (const bool ten : { false, true }) { rings[ten].resize(8); for (Frame& f : rings[ten]) CHECK_MSG(MakeFrame(v, hw, hh, f, ten), "vulkan zero copy: HDR frame"); CHECK_MSG(MakeFrame(v, hw, hh, to[ten], ten), "vulkan zero copy: HDR output"); }
        const auto up = [&](Frame& f, const Pic& p) { std::memcpy(stg.map, p.p[0].data(), p.p[0].size()); std::memcpy(stg.map + p.p[0].size(), p.p[1].data(), p.p[1].size()); return Transfer(v, f, stg, hw, hh, true); };
        const auto door = [&](uint32_t in, uint32_t out) {
            Door d; d.dev = dev; d.fmt = in; std::vector<Frame>& ring = rings[in == PMENG_FMT_P010]; Frame& o = to[out == PMENG_FMT_P010];
            d.in = [&](Pic& p) { at = (at + 1) % ring.size(); CHECK_MSG(up(ring[at], p), "vulkan zero copy: HDR upload"); return Image(ring[at], hw, hh); };
            d.sent = [&] { ring[at].value += 1; };
            d.out = [&](Pic&) { return Image(o, hw, hh); };
            d.got = [&](Pic& p) {
                o.value += 1; o.layout = VK_IMAGE_LAYOUT_GENERAL; VkSemaphoreWaitInfo wi{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO }; wi.semaphoreCount = 1; wi.pSemaphores = &o.sem; wi.pValues = &o.value;
                CHECK_MSG(v.vkWaitSemaphores(v.dev, &wi, 5000000000ull) == VK_SUCCESS && Transfer(v, o, stg, hw, hh, false), "vulkan zero copy: HDR read back");
                std::memcpy(p.p[0].data(), stg.map, p.p[0].size()); std::memcpy(p.p[1].data(), stg.map + p.p[0].size(), p.p[1].size());
            };
            return d; };
        TestHdr(lt_counts_, api, "card, NV12", PMENG_FMT_NV12, allowCpu, door, true);
        TestHdr(lt_counts_, api, "card, P010", PMENG_FMT_P010, allowCpu, door, true);
        for (const uint32_t f : { PMENG_FMT_NV12, PMENG_FMT_P010 }) TestSeen(lt_counts_, api, f == PMENG_FMT_P010 ? "card, P010" : "card, NV12", "", f, door, allowCpu ? "vulkan_allow_cpu=1\n" : "");
        // x1: the decoder's signal comes late. With the limiter the call that takes the picture waits for it, since its light is read before it is drawn; without HDR it does not
        for (const bool hdr : { true, false }) {
            constexpr int kLateMs = 300; pmeng_stream s1 = pmSized<pmeng_stream>(); s1.width = hw; s1.height = hh; s1.fmt = PMENG_FMT_NV12; s1.fps_num = 24; s1.fps_den = 1; s1.range = s1.matrix = 1; pmeng_output o1 = pmSized<pmeng_output>();
            void* const x = api->open(&dev, &s1, (std::string("smoother=off\ntakes_hdr10=1\ndisplay_fps=24\ndisplay_fs=1\ndisplay_hdr=") + (hdr ? "1\ndisplay_peak=1000\n" : "0\n") + (allowCpu ? "vulkan_allow_cpu=1\n" : "")).c_str(), &o1, err, sizeof(err));
            CHECK_MSG(x && o1.multiplier == 1 && o1.hdr_output == (hdr ? 1u : 0u), "vulkan zero copy, the signal held back: open: %s", err); if (!x) continue;
            Pic p(hw, hh, PMENG_FMT_NV12); mpv_hdr::Fill(p); double took[3] = {};
            for (int s = 0; s < 3; ++s) {
                Frame& f = rings[0][size_t(s)]; CHECK_MSG(up(f, p), "vulkan zero copy: held back: upload"); const bool late = s == 1; if (late) ++f.value;   // nobody has signalled that one yet
                const pmeng_image im = Image(f, hw, hh); std::thread decoder([&, value = f.value] { if (!late) return; std::this_thread::sleep_for(std::chrono::milliseconds(kLateMs)); VkSemaphoreSignalInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO }; si.semaphore = f.sem; si.value = value; v.vkSignalSemaphore(v.dev, &si); });
                const double from = pm::MonoMs(); const int r = api->submit(x, &im, int64_t(s) * 41667, 0); took[s] = pm::MonoMs() - from; f.value += 1; decoder.join();
                CHECK_MSG(r == PMENG_OK, "vulkan zero copy, the signal held back: submit %d: %s", s, api->last_error(x));
                for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(x, &oi, 0) == 1;) api->skip(x);
            }
            api->close(x); std::printf("vulkan zero copy, x1, HDR %d: submits took %.1f, %.1f (its signal %d ms late), %.1f ms\n", hdr, took[0], took[1], kLateMs, took[2]);
            CHECK_MSG(hdr ? took[1] > kLateMs / 2 : took[1] < kLateMs / 2, "vulkan zero copy, x1, HDR %d, a signal %d ms late: %.1f ms", hdr, kLateMs, took[1]);
        }
        v.vkDeviceWaitIdle(v.dev);
        for (auto& ring : rings) for (Frame& f : ring) FreeFrame(v, f);
        for (Frame& f : to) FreeFrame(v, f);
    }
    v.vkDeviceWaitIdle(v.dev);
    if (!GrainSet::on) TestTakenIn(lt_counts_, api, v, stg, dev, allowCpu);
    FreeFrame(v, dst);
    for (Frame& f : frames) FreeFrame(v, f);
    if (stg.map) v.vkUnmapMemory(v.dev, stg.mem);
    if (stg.buf) v.vkDestroyBuffer(v.dev, stg.buf, nullptr);
    if (stg.mem) v.vkFreeMemory(v.dev, stg.mem, nullptr);
    v.vkDestroyCommandPool(v.dev, v.pool, nullptr);
    v.vkDestroyDevice(v.dev, nullptr);
    v.vkDestroyInstance(v.inst, nullptr);
}
