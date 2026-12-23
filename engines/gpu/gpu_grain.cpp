// SPDX-License-Identifier: GPL-3.0-or-later
// gpu_grain.cpp: the grain plan on Vulkan (gpu_grain.h): it makes the plan's pictures, buffers, constants and shaders and does its steps
#include "gpu_grain.h"
#include <algorithm>
#include <cstring>
#include <map>
#include <utility>
#include "../../base/clock.h"
#include "grain_spv.h"   // spv/: the rows of grain_shaders.inc, made by grain_spv.cmake

namespace pmvs::gpu {

namespace gr = pm::grain;

namespace {
// ---- the shaders ----
struct Code { std::span<const uint32_t> words; const char* entry; };
Code CodeOf(gr::Shader s, bool wide)   // wide: luma of 2 bytes a sample; the format of a picture that is written is part of the code
{
    static constexpr Code kAll[][2] = {
#define PM_GRAIN_SHADER(name, file, entry, define) {{kSpv_##name##_r8ui, #entry}, {kSpv_##name##_r16ui, #entry}},
#include "../../logic/picture/grain_shaders.inc"
#undef PM_GRAIN_SHADER
    };
    return kAll[size_t(s)][wide];
}
// what a shader asks of a device, read out of its own code: the threads of a group and the memory they share
struct Needs { uint32_t threads[3] = {1, 1, 1}; uint64_t shared = 0; };
Needs NeedsOf(std::span<const uint32_t> code)
{
    enum Op : uint32_t { ExecutionMode = 16, TypeInt = 21, TypeFloat, TypeVector, TypeArray = 28, TypePointer = 32, Constant = 43, Variable = 59 };   // the SPIR-V specification's numbers
    enum : uint32_t { LocalSize = 17, Workgroup = 4, kHead = 5, kOpMask = 0xffff, kByte = 8 };
    Needs n; std::map<uint32_t, uint64_t> bytes, number;
    for (size_t at = kHead; at < code.size(); at += std::max(1u, code[at] >> 16)) { const uint32_t* w = &code[at];
        switch (w[0] & kOpMask) {
        case ExecutionMode: if (w[2] == LocalSize) std::copy_n(&w[3], std::size(n.threads), n.threads); break;
        case TypeInt: case TypeFloat: bytes[w[1]] = w[2] / kByte; break;
        case TypeVector: bytes[w[1]] = bytes[w[2]] * w[3]; break;
        case Constant: number[w[2]] = w[3]; break;
        case TypeArray: bytes[w[1]] = bytes[w[2]] * number[w[3]]; break;
        case TypePointer: bytes[w[1]] = w[2] == Workgroup ? bytes[w[3]] : 0; break;
        case Variable: if (w[3] == Workgroup) n.shared += bytes[w[1]]; break;
        default: break;
        } }
    return n;
}
constexpr VkImageSubresourceRange kWhole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
constexpr uint32_t kTextureAt = 1, kOutputAt = 9;   // where the registers t0 and u0 lie among a set's bindings (b0 is 0): grain_spv.cmake's shifts
VkDescriptorType KindOf(const gr::Plan& p, const gr::Use& u)
{
    return p.res[u.id].form == gr::Form::Data ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : u.how == gr::How::Texture ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
}
uint32_t BindingOf(const gr::Use& u) { return u.slot + (u.how == gr::How::Texture ? kTextureAt : kOutputAt); }
VkFormat FormatOf(gr::Form f) { return f == gr::Form::R32F ? VK_FORMAT_R32_SFLOAT : f == gr::Form::RG32F ? VK_FORMAT_R32G32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT; }
template <class F> void EachStep(const gr::Plan& p, F f) { for (gr::Work w : {gr::Work::Watch, gr::Work::Merge}) for (const gr::Step& s : gr::StepsOf(p, w)) if (s.what == gr::Do::Run) f(s); }
bool Ok(VkResult r, const char* what, std::string& why) { if (r != VK_SUCCESS) why = std::string(what) + " failed (" + std::to_string(int(r)) + ")"; return r == VK_SUCCESS; }
VkCommandBuffer Started(VkCommandBuffer cb)
{
    VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; b.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cb, &b); return cb;
}
}  // namespace

std::string GrainUnfit(const VkPhysicalDeviceLimits& l, const gr::Plan& plan)
{
    uint64_t group = 0, shared = 0, buffer = 0, side = 0; std::array<uint64_t, gr::kAxes> threads{}, groups{}; auto most = [](uint64_t& a, uint64_t b) { a = std::max(a, b); };
    EachStep(plan, [&](const gr::Step& s) { const Needs n = NeedsOf(CodeOf(s.shader, true).words); uint64_t all = 1;
        for (size_t k = 0; k < gr::kAxes; ++k) { all *= n.threads[k]; most(threads[k], n.threads[k]); most(groups[k], s.groups[k]); }
        most(group, all); most(shared, n.shared); });
    for (const gr::Resource& r : plan.res) if (r.form == gr::Form::Data) most(buffer, uint64_t(r.w) * r.h); else most(side, std::max(r.w, r.h));
    struct Need { const char* what; uint64_t has, needs; };
    for (const Need& n : {Need{"threads in a group", l.maxComputeWorkGroupInvocations, group}, {"bytes the threads of a group share", l.maxComputeSharedMemorySize, shared}, {"bytes in a buffer", l.maxStorageBufferRange, buffer},
                          {"pixels along a picture's side", l.maxImageDimension2D, side}}) if (n.has < n.needs) return std::string(n.what) + " " + std::to_string(n.has) + ", needed " + std::to_string(n.needs);
    for (size_t k = 0; k < gr::kAxes; ++k) if (l.maxComputeWorkGroupSize[k] < threads[k] || l.maxComputeWorkGroupCount[k] < groups[k]) return "threads or groups in one direction too few, needed " + std::to_string(threads[k]) + " and " + std::to_string(groups[k]);
    return "";
}

void GrainPasses::ToGeneral(VkCommandBuffer cb, VkImage image)
{
    VkImageMemoryBarrier m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; m.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT; m.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; m.image = image; m.subresourceRange = kWhole;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &m);
}

void GrainPasses::Barrier(VkCommandBuffer cb, VkPipelineStageFlags then, VkAccessFlags use)
{
    constexpr VkPipelineStageFlags here = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; m.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    m.dstAccessMask = m.srcAccessMask | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | use;
    vkCmdPipelineBarrier(cb, here, here | then, 0, 1, &m, 0, nullptr, 0, nullptr);
}

bool GrainPasses::open(std::shared_ptr<Context> ctx, uint32_t w, uint32_t h, const gr::Storage& store, int places, std::string& why)
{
    close(); ctx_ = std::move(ctx); wide_ = gr::SampleBytes(store) == sizeof(uint16_t); plan_ = gr::MakePlan(w, h, store);
    why = GrainUnfit(ctx_->Limits(), plan_);
    for (VkFormat f : {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, wide_ ? VK_FORMAT_R16_UINT : VK_FORMAT_R8_UINT})
        if (why.empty() && !ctx_->FormatOk(f, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) why = "no picture format " + std::to_string(int(f)) + " for shaders to read and write";
    if (!why.empty()) { why = ctx_->Info().name + ": " + why; return false; }
    for (const gr::Resource& r : plan_.res) { Own& o = own_.emplace_back(); if (r.form == gr::Form::Luma) continue;   // the caller's
        if (r.form == gr::Form::Data ? !ctx_->CreateBuffer(VkDeviceSize(r.w) * r.h, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false, o.data, why)
                                     : !ctx_->CreateImage(int(r.w), int(r.h), FormatOf(r.form), VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false, o.picture, why)) return false; }
    const VkDeviceSize step = std::max<VkDeviceSize>(ctx_->Limits().minUniformBufferOffsetAlignment, 1); VkDeviceSize all = 0;
    auto room = [&](size_t bytes) { const VkDeviceSize at = all; all += (bytes + step - 1) / step * step; return at; };
    mergeStep_ = (sizeof(gr::MergeConsts) + step - 1) / step * step; all = mergeStep_ * VkDeviceSize(places); constsAt_.assign(1, 0);
    for (size_t k = 1; k < plan_.consts.size(); ++k) constsAt_.push_back(room(plan_.consts[k].size()));
    if (!ctx_->CreateBuffer(all, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, consts_, why)) return false;
    for (size_t k = 1; k < plan_.consts.size(); ++k) std::memcpy(static_cast<std::byte*>(consts_.map) + constsAt_[k], plan_.consts[k].data(), plan_.consts[k].size());
    bool ok = true; uint32_t runs = 0, uses = 0;
    EachStep(plan_, [&](const gr::Step& s) { ok = ok && make(s.shader, why); ++runs; uses += uint32_t(s.uses.size()); });
    if (!ok) return false;
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, runs}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, uses}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, uses}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, uses}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; pool.maxSets = runs; pool.poolSizeCount = uint32_t(std::size(sizes)); pool.pPoolSizes = sizes;
    for (int k = 0; k < places; ++k) if (!Ok(vkCreateDescriptorPool(ctx_->Dev(), &pool, nullptr, &sets_.emplace_back()), "vkCreateDescriptorPool", why)) return false;
    return fill(why);
}

void GrainPasses::close()
{
    if (!ctx_) return;
    const VkDevice d = ctx_->Dev();
    for (Own& o : own_) { if (o.picture.img) ctx_->Destroy(o.picture); if (o.data.buf) ctx_->Destroy(o.data); }
    for (Pipe& p : pipes_) { if (p.run) vkDestroyPipeline(d, p.run, nullptr); if (p.layout) vkDestroyPipelineLayout(d, p.layout, nullptr); if (p.set) vkDestroyDescriptorSetLayout(d, p.set, nullptr); p = {}; }
    for (VkDescriptorPool s : sets_) vkDestroyDescriptorPool(d, s, nullptr);
    if (consts_.buf) ctx_->Destroy(consts_);
    own_.clear(); sets_.clear(); ctx_.reset();
}

// a shader's pipeline: its set is what the plan's steps bind for it (the same registers in every step)
bool GrainPasses::make(gr::Shader s, std::string& why)
{
    Pipe& p = pipes_[size_t(s)]; if (p.run) return true;
    const VkDevice d = ctx_->Dev(); const Code code = CodeOf(s, wide_);
    std::map<uint32_t, VkDescriptorType> kinds = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}}; EachStep(plan_, [&](const gr::Step& t) { if (t.shader == s) for (const gr::Use& u : t.uses) kinds[BindingOf(u)] = KindOf(plan_, u); });
    std::vector<VkDescriptorSetLayoutBinding> b; for (auto [at, kind] : kinds) b.push_back({at, kind, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; set.bindingCount = uint32_t(b.size()); set.pBindings = b.data();
    if (!Ok(vkCreateDescriptorSetLayout(d, &set, nullptr, &p.set), "vkCreateDescriptorSetLayout", why)) return false;
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; layout.setLayoutCount = 1; layout.pSetLayouts = &p.set;
    if (!Ok(vkCreatePipelineLayout(d, &layout, nullptr, &p.layout), "vkCreatePipelineLayout", why)) return false;
    VkShaderModuleCreateInfo m{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; m.codeSize = code.words.size_bytes(); m.pCode = code.words.data(); VkShaderModule mod = VK_NULL_HANDLE;
    if (!Ok(vkCreateShaderModule(d, &m, nullptr, &mod), code.entry, why)) return false;
    VkComputePipelineCreateInfo run{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO}; run.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, code.entry, nullptr}; run.layout = p.layout;
    const bool ok = Ok(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &run, nullptr, &p.run), code.entry, why);
    vkDestroyShaderModule(d, mod, nullptr); return ok;
}

// the layouts, and the first contents of what is never written, or kept from centre to centre
bool GrainPasses::fill(std::string& why)
{
    const VkDevice d = ctx_->Dev(); VkCommandPool pool = VK_NULL_HANDLE; VkFence done = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.queueFamilyIndex = ctx_->Family(); VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    bool ok = Ok(vkCreateCommandPool(d, &pi, nullptr, &pool), "vkCreateCommandPool", why) && Ok(vkCreateFence(d, &fi, nullptr, &done), "vkCreateFence", why);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
    if (ok && (ok = Ok(vkAllocateCommandBuffers(d, &ai, &cb), "vkAllocateCommandBuffers", why))) {
        Started(cb);
        for (size_t k = gr::kOwn; k < own_.size(); ++k) { const gr::Resource& r = plan_.res[k]; const Own& o = own_[k];
            if (o.picture.img) {
                const VkClearColorValue zero{}; ToGeneral(cb, o.picture.img);
                vkCmdClearColorImage(cb, o.picture.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &kWhole);
            } else if (r.init.empty()) vkCmdFillBuffer(cb, o.data.buf, 0, VK_WHOLE_SIZE, 0);
            else vkCmdUpdateBuffer(cb, o.data.buf, 0, r.init.size() * sizeof(float), r.init.data()); }
        Barrier(cb); vkEndCommandBuffer(cb);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
        ok = Ok(ctx_->Submit(si, done), "vkQueueSubmit", why) && Ok(vkWaitForFences(d, 1, &done, VK_TRUE, UINT64_MAX), "vkWaitForFences", why);
    }
    if (done) vkDestroyFence(d, done, nullptr);
    if (pool) vkDestroyCommandPool(d, pool, nullptr);
    return ok;
}

size_t GrainPasses::splits() const { return size_t(std::count_if(plan_.steps.begin(), plan_.steps.end(), [](const gr::Step& s) { return s.split; })); }
void GrainPasses::restart(VkCommandBuffer cb) const { vkCmdFillBuffer(cb, words(), 0, VK_WHOLE_SIZE, 0); Barrier(cb); }

bool GrainPasses::record(VkCommandBuffer cb, int place, const std::array<Luma, gr::kOwn>& luma, const gr::MergeConsts& merge, gr::Work work, const std::function<VkCommandBuffer()>& split, std::string& why)
{
    const VkDevice d = ctx_->Dev(); const VkDescriptorPool pool = sets_[size_t(place)]; vkResetDescriptorPool(d, pool, 0);
    std::memcpy(static_cast<std::byte*>(consts_.map) + mergeStep_ * VkDeviceSize(place), &merge, sizeof merge);
    for (const gr::Step& s : gr::StepsOf(plan_, work)) {
        if (s.what == gr::Do::Copy) {
            const VkImageSubresourceLayers one{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; const VkImageCopy c{one, {}, one, {}, {plan_.w, plan_.h, 1}};
            vkCmdCopyImage(cb, luma[s.uses[0].id].image, VK_IMAGE_LAYOUT_GENERAL, luma[s.uses[1].id].image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        } else if (s.what == gr::Do::Clear) vkCmdFillBuffer(cb, own_[s.uses[0].id].data.buf, 0, s.groups[0] * sizeof(uint32_t), 0);
        else {
            const Pipe& p = pipes_[size_t(s.shader)]; VkDescriptorSet set = VK_NULL_HANDLE;
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; ai.descriptorPool = pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &p.set;
            if (!Ok(vkAllocateDescriptorSets(d, &ai, &set), "vkAllocateDescriptorSets", why)) return false;
            constexpr size_t kMost = 16; VkDescriptorBufferInfo data[kMost]; VkDescriptorImageInfo picture[kMost]; VkWriteDescriptorSet w[kMost]; uint32_t n = 0;
            auto bind = [&](uint32_t at, VkDescriptorType kind) { w[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, at, 0, 1, kind, &picture[n], &data[n], nullptr}; ++n; };
            data[n] = {consts_.buf, s.consts ? constsAt_[s.consts] : mergeStep_ * VkDeviceSize(place), plan_.consts[s.consts].size()}; bind(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            for (const gr::Use& u : s.uses) {
                data[n] = {own_[u.id].data.buf, 0, VK_WHOLE_SIZE}; picture[n] = {VK_NULL_HANDLE, u.id < gr::kOwn ? luma[u.id].view : own_[u.id].picture.view, VK_IMAGE_LAYOUT_GENERAL}; bind(BindingOf(u), KindOf(plan_, u)); }
            vkUpdateDescriptorSets(d, n, w, 0, nullptr);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.run); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(cb, s.groups[0], s.groups[1], s.groups[2]);
        }
        Barrier(cb);
        if (s.split && split && !(cb = split())) { why = "the steps could not be handed on"; return false; }
    }
    return true;
}

// ---- a stream's pictures ----
bool GrainStream::open(std::shared_ptr<Context> ctx, uint32_t w, uint32_t h, const gr::Storage& store, std::string& why)
{
    close(); ctx_ = std::move(ctx); if (!passes_.open(ctx_, w, h, store, kJobs, why)) return false;
    const VkFormat f = gr::SampleBytes(store) == sizeof(uint16_t) ? VK_FORMAT_R16_UINT : VK_FORMAT_R8_UINT;
    constexpr VkImageUsageFlags both = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    for (Image* i : {&raw_[0], &raw_[1], &raw_[2], &made_}) if (!ctx_->CreateImage(int(w), int(h), f, both, false, *i, why)) return false;
    for (Job& j : jobs_) if (!ctx_->CreateBuffer(sizeof(gr::CutWords), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, j.words, why)) return false;
    return true;
}

void GrainStream::close()
{
    passes_.close(); if (!ctx_) return;
    for (Image* i : {&raw_[0], &raw_[1], &raw_[2], &made_}) if (i->img) ctx_->Destroy(*i);
    for (Job& j : jobs_) { if (j.words.buf) ctx_->Destroy(j.words); j = {}; }
    next_ = 0; given_ = last_ = 0; fresh_ = true; restart_ = false; ctx_.reset();
}

void GrainStream::begin(VkCommandBuffer cb)
{
    if (std::exchange(fresh_, false)) for (const Image* i : {&raw_[0], &raw_[1], &raw_[2], &made_}) GrainPasses::ToGeneral(cb, i->img);
    GrainPasses::Barrier(cb);   // after everything of the jobs before: they share the pictures
    if (std::exchange(restart_, false)) passes_.restart(cb);
    jobs_[next_].centre = false;
}

bool GrainStream::centre(VkCommandBuffer cb, const gr::Remover::Centre& c, const std::function<VkCommandBuffer()>& split, std::string& why)
{
    std::array<GrainPasses::Luma, gr::kOwn> luma; for (size_t k = 0; k < c.places.size(); ++k) luma[k] = {raw_[c.places[k]].img, raw_[c.places[k]].view};
    luma[gr::kShown] = {made_.img, made_.view};
    if (!passes_.record(cb, next_, luma, c.merge, c.work, [&] { return cb = split(); }, why)) return false;
    const VkBufferCopy words{0, 0, sizeof(gr::CutWords)}; vkCmdCopyBuffer(cb, passes_.words(), jobs_[next_].words.buf, 1, &words);
    GrainPasses::Barrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT); return jobs_[next_].centre = true;
}

void GrainStream::sent(uint64_t value) { jobs_[next_].value = last_ = value; next_ = (next_ + 1) % kJobs; }

bool GrainStream::counted(uint64_t done, gr::CutWords& words)
{
    const Job* newest = nullptr; for (const Job& j : jobs_) if (j.centre && j.value > given_ && j.value <= done && (!newest || j.value > newest->value)) newest = &j;
    if (!newest) return false;
    given_ = newest->value; std::memcpy(&words, newest->words.map, sizeof words); return true;
}

// ---- behind the front stage: pictures up, the centre, its picture and its counts down ----
namespace {
class GrainCard final : public gr::Remover {
public:
    ~GrainCard() override
    {
        std::string e; if (time_) wait(value_, e);
        const VkDevice d = ctx_->Dev(); stream_.close();
        for (Job& j : jobs_) { if (j.up.buf) ctx_->Destroy(j.up); if (j.down.buf) ctx_->Destroy(j.down); }
        for (int i = 0; time_ && i < GrainStream::kJobs; ++i) read(i);
        if (stamps_) vkDestroyQueryPool(d, stamps_, nullptr);
        if (pool_) vkDestroyCommandPool(d, pool_, nullptr);
        if (time_) vkDestroySemaphore(d, time_, nullptr);
    }
    bool open(std::shared_ptr<Context> ctx, uint32_t w, uint32_t h, const gr::Storage& store, std::string& why)
    {
        ctx_ = std::move(ctx); w_ = w; h_ = h; row_ = size_t(w) * gr::SampleBytes(store);
        if (!stream_.open(ctx_, w, h, store, why)) return false;
        const VkDevice d = ctx_->Dev();
        VkSemaphoreTypeCreateInfo kind{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO}; kind.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE; VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; si.pNext = &kind;
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = ctx_->Family();
        if (!Ok(vkCreateSemaphore(d, &si, nullptr, &time_), "vkCreateSemaphore", why) || !Ok(vkCreateCommandPool(d, &pi, nullptr, &pool_), "vkCreateCommandPool", why)) return false;
        const uint32_t bits = ctx_->TimestampBits(); const bool begins = bits && ctx_->Info().stampsBegin;
        if (begins) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = 2 * GrainStream::kJobs;
            if (!Ok(vkCreateQueryPool(d, &qi, nullptr, &stamps_), "vkCreateQueryPool", why)) return false;
            mask_ = bits >= 64 ? ~0ull : (1ull << bits) - 1;
        }
        film_.emplace(HomeOf(ctx_->Info()), int(w), int(h), !begins);
        for (Job& j : jobs_) { j.cb.resize(stream_.splits() + 1);
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool_; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = uint32_t(j.cb.size());
            if (!Ok(vkAllocateCommandBuffers(d, &ai, j.cb.data()), "vkAllocateCommandBuffers", why) || !ctx_->CreateBuffer(row_ * h, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, j.up, why)
                || !ctx_->CreateBuffer(row_ * h, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, j.down, why)) return false; }
        return true;
    }
    bool take(int place, gr::Raw picture, const Centre* centre) override
    {
        const int turn = stream_.turn(); Job& j = jobs_[turn]; if (!wait(stream_.busy(), why_)) return false;
        read(turn); j.timed = centre && stamps_;
        for (uint32_t y = 0; y < h_; ++y) std::memcpy(static_cast<std::byte*>(j.up.map) + y * row_, static_cast<const std::byte*>(picture.data) + y * picture.pitch, row_);
        size_t part = 0; VkCommandBuffer cb = Started(j.cb[part]);
        auto send = [&](uint64_t done) {   // what is recorded so far; done: the job's number with the last part, 0 before it
            vkEndCommandBuffer(cb); VkTimelineSemaphoreSubmitInfo t{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO}; t.signalSemaphoreValueCount = 1; t.pSignalSemaphoreValues = &done;
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cb; if (done) { si.pNext = &t; si.signalSemaphoreCount = 1; si.pSignalSemaphores = &time_; }
            return Ok(ctx_->Submit(si, VK_NULL_HANDLE), "vkQueueSubmit", why_); };
        const auto stamp = [&](uint32_t which) { if (j.timed) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, stamps_, uint32_t(turn) * 2 + which); };
        if (j.timed) vkCmdResetQueryPool(cb, stamps_, uint32_t(turn) * 2, 2);
        stream_.begin(cb); stamp(0);
        const VkBufferImageCopy whole{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {w_, h_, 1}};
        vkCmdCopyBufferToImage(cb, j.up.buf, stream_.raw(place).img, VK_IMAGE_LAYOUT_GENERAL, 1, &whole); GrainPasses::Barrier(cb);
        const bool picked = centre && centre->work == gr::Work::Merge;
        if (centre) {
            if (!stream_.centre(cb, *centre, [&]() -> VkCommandBuffer { if (!send(0)) return VK_NULL_HANDLE; return cb = Started(j.cb[++part]); }, why_)) return false;
            if (picked) vkCmdCopyImageToBuffer(cb, stream_.made().img, VK_IMAGE_LAYOUT_GENERAL, j.down.buf, 1, &whole);
            GrainPasses::Barrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        }
        stamp(1); j.sent = pm::MonoMs();
        if (!send(value_ + 1)) { j.timed = false; return false; }
        stream_.sent(++value_); picture_ = picked ? turn : -1; return true;
    }
    bool shown(gr::Shown to) override
    {
        if (picture_ < 0) why_ = "no picture was merged"; if (picture_ < 0 || !wait(value_, why_)) return false;
        if (!stamps_) film_->add(pm::MonoMs() - jobs_[picture_].sent);
        for (uint32_t y = 0; y < h_; ++y) std::memcpy(static_cast<std::byte*>(to.data) + y * to.pitch, static_cast<const std::byte*>(jobs_[picture_].down.map) + y * row_, row_);
        return true;
    }
    bool counted(gr::CutWords& words) override
    {
        uint64_t done = 0; return time_ && vkGetSemaphoreCounterValue(ctx_->Dev(), time_, &done) == VK_SUCCESS && stream_.counted(done, words);
    }
    void restart() override { stream_.restart(); }
    const std::string& why() const override { return why_; }
    double ms() const override { return film_ ? film_->ms() : 0; }

private:
    struct Job { std::vector<VkCommandBuffer> cb; Buffer up, down; bool timed = false; double sent = 0; };   // timed: its two time stamps are on their way; sent: when, ms
    void read(int turn)   // its job is done
    {
        Job& j = jobs_[turn]; uint64_t t[2] = {};
        if (std::exchange(j.timed, false) && vkGetQueryPoolResults(ctx_->Dev(), stamps_, uint32_t(turn) * 2, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            film_->add(double(((t[1] & mask_) - (t[0] & mask_)) & mask_) * double(ctx_->Limits().timestampPeriod) / 1e6);
    }
    bool wait(uint64_t v, std::string& why) const
    {
        constexpr uint64_t kTooLong = 10'000'000'000;   // ns: the engine's own limit (gpu_engine.cpp WaitValue)
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO}; wi.semaphoreCount = 1; wi.pSemaphores = &time_; wi.pValues = &v;
        return Ok(vkWaitSemaphores(ctx_->Dev(), &wi, kTooLong), "vkWaitSemaphores", why);
    }
    std::shared_ptr<Context> ctx_; uint32_t w_ = 0, h_ = 0; size_t row_ = 0; std::string why_;
    VkSemaphore time_ = VK_NULL_HANDLE; VkCommandPool pool_ = VK_NULL_HANDLE;
    VkQueryPool stamps_ = VK_NULL_HANDLE; uint64_t mask_ = 0; std::optional<GrainFilm> film_;   // a queue that does not tell when a job began: the wall's time until the picture is there (shown)
    Job jobs_[GrainStream::kJobs]; int picture_ = -1; uint64_t value_ = 0;   // picture_: whose job holds the picture made last
    GrainStream stream_;
};
}  // namespace

std::unique_ptr<gr::Remover> OpenGrain(std::shared_ptr<Context> ctx, uint32_t w, uint32_t h, const gr::Storage& store, std::string& why)
{
    if (!ctx) { why = "no Vulkan device"; return nullptr; }
    auto card = std::make_unique<GrainCard>(); if (!card->open(std::move(ctx), w, h, store, why)) return nullptr;
    return card;
}

}  // namespace pmvs::gpu
