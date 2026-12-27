// SPDX-License-Identifier: GPL-3.0-or-later
// engines/gpu/gpu_grain.h: grain removal on Vulkan. GrainPasses runs the plan (logic/picture/grain_plan.h) with the shaders every target shares
// (engine/shaders/grain_*.hlsl) into the caller's command buffers, on pictures the caller has on the card. GrainStream keeps a stream's raw pictures there and
// makes the centre among them, for its two users behind the front stage (engines/grain/front.h): the Vulkan engine out of its slots and into them
// (gpu_engine_grain.cpp), and OpenGrain for luma pictures in normal memory. A device that cannot is told at the open, in words.
#pragma once
#include "vk_context.h"
#include "../grain/front.h"
#include "../grain/cost.h"
#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace pmvs::gpu {

// "" or what of the plan this device cannot run, in words: its limits against what the shaders' own code asks for and the plan's sizes
std::string GrainUnfit(const VkPhysicalDeviceLimits& limits, const pm::grain::Plan& plan);
// ... and its picture formats as well; for a plan that is asked before any store of samples is known, both
std::string GrainCannot(const Context& ctx, const pm::grain::Plan& plan, bool wide, bool narrow);

// this device as the figures of removal name it: the one stage, inside the Vulkan engine and in front of the others
pm::grain::Home HomeOf(const DeviceInfo& d);
// what removal takes on it (cost.h TakesOn); a software device nobody measured: 0
pm::GrainMs GrainOn(const DeviceInfo& d, int w, int h, const pm::grain::Wish& wish, std::string& why);
pm::GrainMs::Back BackOn(const DeviceInfo& d, int w, int h, const pm::grain::Wish& wish, double removal, std::string& why);   // ... and laying it again over a finished picture of w x h

class GrainPasses {
public:
    struct Luma { VkImage image; VkImageView view; };   // a caller's luma picture in layout GENERAL; the view is R8_UINT or R16_UINT, as the Storage has 1 or 2 bytes a sample
    GrainPasses() = default;
    ~GrainPasses() { close(); }
    GrainPasses(const GrainPasses&) = delete; GrainPasses& operator=(const GrainPasses&) = delete;
    // places: how many centres may be on their way at once
    bool open(std::shared_ptr<Context> ctx, uint32_t w, uint32_t h, const pm::grain::Storage& store, int places, std::string& why, bool share = false);   // share: with the count of what goes (grain_plan.h)
    void close();   // nothing recorded may be running any more
    // One centre: luma = the caller's pictures in the plan's order (kBefore, kCentre, kAfter, kShown); place: whose centre before has finished. The caller keeps what it
    // wrote before apart from this by a barrier. split: hands on what is recorded so far and gives the buffer to go on in, so a player that shares the card is not held up
    bool record(VkCommandBuffer cb, int place, const std::array<Luma, pm::grain::kOwn>& luma, const pm::grain::MergeConsts& merge, pm::grain::Work work,
                const std::function<VkCommandBuffer()>& split, std::string& why);
    VkBuffer share() const { return plan_.share ? data(plan_.share) : VK_NULL_HANDLE; }   // ShareWords, after a merged one; null: not asked for
    // for who looks at what each step leaves: the plan (with `split` set on every step, split is called after each) and its own pictures and buffers
    pm::grain::Plan& plan() { return plan_; }
    VkImage picture(uint16_t id) const { return own_[id].picture.img; }
    VkBuffer data(uint16_t id) const { return own_[id].data.buf; }
    size_t splits() const;                                                 // the most times a centre calls split
    static void ToGeneral(VkCommandBuffer cb, VkImage image);              // a new picture into the layout everything here uses
    static void Barrier(VkCommandBuffer cb, VkPipelineStageFlags then = 0, VkAccessFlags use = 0);   // what was written may be read and written; `then`, `use`: by whom else

private:
    struct Own { Image picture; Buffer data; };
    struct Pipe { VkDescriptorSetLayout set = VK_NULL_HANDLE; VkPipelineLayout layout = VK_NULL_HANDLE; VkPipeline run = VK_NULL_HANDLE; };
    bool make(pm::grain::Shader s, std::string& why);
    bool fill(std::string& why);
    std::shared_ptr<Context> ctx_; pm::grain::Plan plan_; bool wide_ = true;
    std::vector<Own> own_; std::array<Pipe, size_t(pm::grain::Shader::Count)> pipes_{};
    Buffer consts_; std::vector<VkDeviceSize> constsAt_; VkDeviceSize mergeStep_ = 0;   // each place's MergeConsts, then the plan's
    std::vector<VkDescriptorPool> sets_;
};

// A stream's pictures on the card: the raw ones a centre needs, the picture made of them, and the count of what each centre lost on its way back. For each picture: begin, the
// caller's copy into raw(place), centre where there is one, then sent with the number its last part signals. One thread calls it
class GrainStream {
public:
    static constexpr int kJobs = 3;   // one running, one whose count is still to be read, one being recorded
    ~GrainStream() { close(); }
    bool open(std::shared_ptr<Context> ctx, uint32_t w, uint32_t h, const pm::grain::Storage& store, std::string& why, bool share = false);
    void close();   // nothing recorded may be running any more
    const Image& raw(int place) const { return raw_[place]; }
    const Image& made() const { return made_; }
    size_t splits() const { return passes_.splits(); }
    int turn() const { return next_; }                            // whose job this picture is, of kJobs ...
    uint64_t busy() const { return jobs_[next_].value; }          // ... and what has to be done before it may begin
    void begin(VkCommandBuffer cb);
    bool centre(VkCommandBuffer cb, const pm::grain::Remover::Centre& c, const std::function<VkCommandBuffer()>& split, std::string& why);   // split: GrainPasses::record's; the count goes into its last buffer
    void sent(uint64_t value);
    pm::grain::ShareWords took(int turn) const { return jobs_[turn].words.map ? *static_cast<const pm::grain::ShareWords*>(jobs_[turn].words.map) : pm::grain::ShareWords{}; }   // of the centre that job made, once it is done and until its turn comes again

private:
    struct Job { Buffer words; uint64_t value = 0; };   // words: ShareWords, where they are asked for
    std::shared_ptr<Context> ctx_; Image raw_[pm::grain::Remover::kPlaces], made_; Job jobs_[kJobs];
    int next_ = 0; bool fresh_ = true; GrainPasses passes_;
};

// the front stage's Remover on this device; null with the reason. share: GrainPasses::open's
std::unique_ptr<pm::grain::Remover> OpenGrain(std::shared_ptr<Context> ctx, uint32_t w, uint32_t h, const pm::grain::Storage& store, std::string& why, bool share = false);

// engine/shaders/grain_back_luma.hlsl, which lays grain over a finished picture: its code and its entry (gpu_engine_back.cpp)
struct LumaShader { std::span<const uint32_t> code; const char* entry; };
LumaShader GrainBackLuma();

}  // namespace pmvs::gpu
