// gpu_test, module "grain": grain removal on Vulkan (engines/gpu/gpu_grain.h) behind the front stage (engines/grain/front.h), on the drawn truth set
// (tests/support/grain_scene.h): every rule of the set and within one code of the processor's reference; a clean film comes back byte for byte; a device that
// cannot is off, with words. Other sizes and grains: gpu_test --tool grain <width> <height> <bits> <grain>, which also says where a picture leaves the reference;
// in which step it does: --tool grain_steps
//   Module "grain_front": the same set through a route whose engine has no removal of its own (machine learning: cleaned.h in front of MlBackend, a plain blend in the
// network's place), pulled as VapourSynth pulls it. Other sizes and grains: --tool grain_front <width> <height> <bits> <grain> <x>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "../../engines/ml/ml_backend.h"   // first: it sets how HUD Lock's rule compiles
#include "../../engines/gpu/gpu_grain.h"
#include "../../routes/vapoursynth/src/cleaned.h"
#include "../contract/logic_test.h"
#include "../support/grain_steps.h"

namespace gr = pm::grain; namespace gs = grain_scene; using namespace pmvs::gpu;

static std::shared_ptr<Context> Card(std::string& why) { DeviceRequest r; r.allowCpu = true; return Context::Get(r, why); }

// the scene through the front stage and the card; the judge has every picture
static gs::Judge OnCard(const gs::Scene& scene, int threads, std::string& why, const std::function<void(int, const uint8_t*)>& look = {})
{
    gs::Judge judge(scene, threads); const int last = gs::Scene::pictures() - 1; auto card = OpenGrain(Card(why), uint32_t(scene.width()), uint32_t(scene.height()), scene.store(), why); if (!card) return judge;
    gr::Front front(uint32_t(scene.width()), uint32_t(scene.height()), scene.store(), std::move(card), [](const std::string&) {});
    double sd[gr::kBands]; gs::Scene::levels(scene.grain(), sd); front.pin(sd); std::vector<uint8_t> out(scene.pitch() * size_t(scene.height()));
    for (int i = 0; i <= last; ++i) { const auto before = front.next({scene.raw(i)}); if (before == gr::Front::Before::None) continue;
        const bool clean = before == gr::Front::Before::Cleaned && front.cleaned({out.data(), scene.pitch()}); if (clean && look) look(i - 1, out.data());
        judge.take(i - 1, clean ? out.data() : scene.drawn(i - 1), scene.pitch()); }
    judge.take(last, scene.drawn(last), scene.pitch()); why = front.off() ? front.why() : ""; return judge;
}

LOGIC_MODULE(grain) {
    constexpr int kW = 768, kH = 512, kThreads = 4; std::string why; const auto ctx = Card(why);
    if (!ctx) { logic_test::Skip(lt_counts_, "no Vulkan device: " + why); return; }
    const uint64_t before = ctx->ValidationErrors(); const gr::Storage ten = gr::StorageOf(10), eight = gr::StorageOf(8);
    // what a device has to have: its own limits will do, the least that Vulkan promises will not, and a picture too large is refused at the open
    const gr::Plan plan = gr::MakePlan(kW, kH, ten); VkPhysicalDeviceLimits least = ctx->Limits(); least.maxComputeWorkGroupInvocations = 128;
    const std::string fits = GrainUnfit(ctx->Limits(), plan), threads = GrainUnfit(least, plan); least = ctx->Limits(); least.maxComputeSharedMemorySize = 16384; const std::string shared = GrainUnfit(least, plan);
    CHECK_MSG(fits.empty() && threads.find("128, needed 1024") != std::string::npos && shared.find("16384, needed 28480") != std::string::npos, "this device: '%s'; 128 threads: '%s'; 16 KB: '%s'", fits.c_str(), threads.c_str(), shared.c_str());
    CHECK(!OpenGrain(ctx, ctx->Limits().maxImageDimension2D + 8, 64, ten, why) && why.find("needed") != std::string::npos); std::printf("  a device that cannot: %s\n", why.c_str());
    for (const gr::Storage& store : {ten, eight}) {   // a clean film: the merge itself gives every byte back
        const gs::Scene clean(kW, kH, store, 0); auto card = OpenGrain(ctx, kW, kH, store, why); CHECK_MSG(card != nullptr, "%s", why.c_str()); if (!card) return;
        std::vector<uint8_t> out(clean.pitch() * kH); int same = 0;
        for (int i = 0; i < gs::kShot; ++i) { const gr::Remover::Centre c{{(i + 1) % 3, (i + 2) % 3, i % 3}, clean.merge(), gr::Work::Merge};
            CHECK_MSG(card->take(i % 3, clean.raw(i), i > 1 ? &c : nullptr), "%s", card->why().c_str()); if (i < 2) continue;
            same += card->shown({out.data(), clean.pitch()}) && !std::memcmp(out.data(), clean.drawn(i - 1), out.size()); }
        CHECK_MSG(same == gs::kShot - 2, "clean film: %d of %d pictures the same", same, gs::kShot - 2);
    }
    const gs::Scene film(kW, kH, ten, 5), small(kW, kH, eight, 5);   // the reference beside the first one only: it costs the processor seconds
    const auto a = OnCard(film, kThreads, why); CHECK_MSG(a.ok() && why.empty(), "%s %s", why.c_str(), a.text().c_str()); std::printf("%s", a.text().c_str());
    const auto b = OnCard(small, 0, why); CHECK_MSG(b.ok() && why.empty(), "%s %s", why.c_str(), b.text().c_str()); std::printf("%s", b.text().c_str());
    CHECK_EQ(ctx->ValidationErrors() - before, uint64_t(0));
}

// the scene through the pipeline, the front and the machine learning engine's own backend at x k: the judge has every real picture; said: what is wrong with the rest
static gs::Judge ThroughMl(const gs::Scene& scene, int k, int threads, bool on, std::string& said)
{
    using namespace pmvs;
    struct Blend final : pmml::Interpolator {   // the network's place: the middle of the two pictures it was given
        const pmml::Options o; std::vector<uint16_t> p[3]; explicit Blend(int w, int h) : o{ [&] { pmml::Options x; x.width = w; x.height = h; return x; }() } {}
        bool setPair(const pmml::Frame& a, const pmml::Frame& b, int, std::string*) override
        {
            for (int i = 0; i < 3; ++i) { const size_t n = size_t(i ? o.width / 2 : o.width) * size_t(i ? o.height / 2 : o.height); p[i].resize(n); for (size_t j = 0; j < n; ++j) p[i][j] = uint16_t((a.plane[i][j] + b.plane[i][j]) / 2); }
            return true;
        }
        bool render(float, const pmml::OutFrame& to, std::string*) override { for (int i = 0; i < 3; ++i) std::copy(p[i].begin(), p[i].end(), to.plane[i]); return true; }
        pmml::Stats stats() const override { return {}; }
        std::string describe() const override { return "a blend"; }
    };
    const int last = gs::Scene::pictures() - 1, w = scene.width(), h = scene.height(), bits = gr::SampleBytes(scene.store()) == 2 ? 10 : 8; const size_t luma = scene.pitch() * size_t(h), all = luma * 3 / 2;
    std::vector<std::vector<uint8_t>> film, outs; for (int i = 0; i <= last; ++i) { film.emplace_back(all); std::memcpy(film.back().data(), scene.drawn(i), luma);
        for (size_t j = luma; j < all; ++j) film.back()[j] = uint8_t(bits > 8 && j % 2 ? 1 : (j * 3 + size_t(i) * 5) % 251); }   // a colour of its own a picture
    auto planes = [&](auto& v, auto* p) { v.data[0] = p; v.data[1] = p + luma; v.data[2] = p + luma * 5 / 4; v.stride[0] = ptrdiff_t(scene.pitch()); v.stride[1] = v.stride[2] = ptrdiff_t(scene.pitch() / 2); };
    ml::MlBackend<int> be; Cleaned<int, ml::YuvView> clean; Pipeline<int> pipe; const Grid& grid = pipe.GridOf();
    be.interp = std::make_unique<Blend>(w, h); be.grid = &grid; be.bits = bits; be.hudLock = 0; clean.engine = &be;
    clean.source = [&](int64_t s, ml::YuvView& v) { if (s > last) return false; planes(v, std::as_const(film[size_t(s)]).data()); v.width = w; v.height = h; v.bits = bits; return true; };
    be.source = [&](int64_t s, ml::YuvView& v) { return clean.Picture(s, v); };
    be.alloc = [&](ml::YuvOut& o, int& f) { f = int(outs.size()); outs.emplace_back(all); planes(o, outs.back().data()); return true; };
    gr::Wish wish; wish.on = on; wish.levels.emplace(); gs::Scene::levels(scene.grain(), wish.levels->data());
    OpenGrainStage(clean.stage, uint32_t(w), uint32_t(h), scene.store(), { w, h, pm::grain::ShownAs::Films() }, pm::grain::OnDevice(wish, { .allowCpu = true }));
    pipe.Init(k, last + 1, 417083); pipe.Reset(); pipe.SetLookahead(clean.stage.later()); std::string err; clean.End(last + 1, err);
    gs::Judge judge(scene, threads); int wrong = 0, colour = 0, made = 0;
    for (int64_t n = 0; n <= int64_t(last) * k; ++n) {
        int64_t from, to; pipe.Requests(n, from, to); const auto r = pipe.Produce(n, from, clean, 10000); if (!r.ok || r.repeated) { ++wrong; if (!r.ok) said += r.err + "; "; continue; }
        const auto& o = outs[size_t(r.frame)]; const size_t s = size_t(n / k); if (n % k) { ++made; continue; }
        judge.take(int(s), o.data(), scene.pitch()); colour += std::memcmp(o.data() + luma, film[s].data() + luma, all - luma) != 0; }
    if (wrong || colour || made != last * (k - 1) || pipe.Count().offGrid) { char b[128]; std::snprintf(b, sizeof b, "%d outputs missing or repeated, %d with another colour, %d made; ", wrong, colour, made); said += b; }
    if (const std::string line = clean.stage.front.line(); on && scene.grain() > 0 ? line.rfind("grain removal: on, strength 0.50, ", 0) != 0 || !line.ends_with(" ms a picture") : line != (on ? "grain removal: on, strength 0.50" : "grain removal: off")) said += line;   // and how long a picture takes; a clean film's takes nothing
    return judge;
}

LOGIC_MODULE(grain_front) {
    std::string why; if (!Card(why)) { logic_test::Skip(lt_counts_, "no Vulkan device: " + why); return; }
    for (const auto& [bits, grain, threads] : { std::tuple{ 10u, 5.0, 4 }, std::tuple{ 8u, 5.0, 0 }, std::tuple{ 10u, 0.0, 0 }, std::tuple{ 8u, 0.0, 0 } }) {   // the reference beside the first one only
        const gs::Scene film(768, 512, gr::StorageOf(bits), grain); std::string said; const auto j = ThroughMl(film, 2, threads, true, said);
        CHECK_MSG(j.ok() && said.empty(), "%s %s", said.c_str(), j.text().c_str()); std::printf("  through machine learning, x2: %s", j.text().c_str()); }
    const gs::Scene film(768, 512, gr::StorageOf(8), 5); std::string said; const auto off = ThroughMl(film, 2, 0, false, said);   // nobody asked: every picture as it came
    CHECK_MSG(off.all() && off.shot(0).all.in == off.shot(0).all.out && off.shot(3).all.in == off.shot(3).all.out && said.empty(), "removal off: %s %s", said.c_str(), off.text().c_str());
    // who asks whether it would run hears what the open then does, also of a device nobody measured (a software one: its cost is 0, and it is tried), and where nobody has the time
    for (const bool processor : { false, true }) for (const double fps : { 1.0, 1e6 }) {
        gr::Wish wish; wish.on = true; wish.fps = fps; wish = gr::OnDevice(wish, { .processor = processor, .allowCpu = true }); const auto asked = AskGrain(wish, { 768, 512 }, { 768, 512, pm::grain::ShownAs::Films() }); gr::StreamFront front; OpenGrainFront(front, 768, 512, gr::kNv12, { 768, 512, pm::grain::ShownAs::Films() }, wish);
        CHECK_MSG(asked.runs == (front.later() != 0) && std::string(asked.no.kind) == front.lack().why && (!processor || asked.runs == (fps == 1)), "%g a second, the processor named %d: asked %d '%s' %s; opened: %s", fps, processor, asked.runs, asked.no.kind, asked.why.c_str(), front.line().c_str()); }
}

LOGIC_TOOL(grain_front)
{
    if (argc < 5) { std::printf("gpu_test --tool grain_front <width> <height> <bits> <grain> <x>\n"); return 2; }
    const gs::Scene scene(std::atoi(argv[0]), std::atoi(argv[1]), gr::StorageOf(uint32_t(std::atoi(argv[2]))), std::atof(argv[3])); std::string said; const auto j = ThroughMl(scene, std::atoi(argv[4]), 8, true, said);
    std::printf("%s%s\n", j.text().c_str(), said.c_str()); return j.ok() && said.empty() ? 0 : 1;
}

LOGIC_TOOL(grain)
{
    if (argc < 4) { std::printf("gpu_test --tool grain <width> <height> <bits> <grain>\n"); return 2; }
    const gs::Scene scene(std::atoi(argv[0]), std::atoi(argv[1]), gr::StorageOf(uint32_t(std::atoi(argv[2]))), std::atof(argv[3])); std::string why;
    gr::Reference ref(uint32_t(scene.width()), uint32_t(scene.height()), scene.store(), 8); std::vector<uint8_t> want(scene.pitch() * size_t(scene.height()));
    const auto j = OnCard(scene, 8, why, [&](int i, const uint8_t* got) {   // the samples off the reference: how many, how far, in which corner to corner, and the farthest
        if (gs::Scene::border(i)) return;
        ref.run({scene.raw(i - 1), scene.raw(i), scene.raw(i + 1)}, {want.data(), scene.pitch()}, scene.merge(), scene.work());
        int n = 0, most = 0, fx = 0, fy = 0, x0 = scene.width(), y0 = scene.height(), x1 = 0, y1 = 0;
        for (int y = 0; y < scene.height(); ++y) for (int x = 0; x < scene.width(); ++x) { const size_t row = size_t(y) * scene.pitch();
            const int off = std::abs(int(scene.sample(got + row, size_t(x))) - int(scene.sample(want.data() + row, size_t(x)))); if (!off) continue;
            ++n; x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y); if (off > most) { most = off; fx = x; fy = y; } }
        if (n) std::printf("  picture %d: %d samples off the reference, most %d codes, at %d,%d; all of them in %d,%d to %d,%d\n", i, n, most, fx, fy, x0, y0, x1, y1);
    });
    std::printf("%s%s%s", j.text().c_str(), why.c_str(), why.empty() ? "" : "\n"); return j.ok() && why.empty() ? 0 : 1;
}

LOGIC_TOOL(grain_steps)   // where an engine leaves the reference: tests/support/grain_steps.h
{
    if (argc < gs::Steps::kWords) { std::printf("gpu_test %s\n", gs::Steps::kUse); return 2; }
    const gs::Scene scene(std::atoi(argv[0]), std::atoi(argv[1]), gr::StorageOf(uint32_t(std::atoi(argv[2]))), std::atof(argv[3])); const int centre = std::atoi(argv[4]); const uint32_t w = uint32_t(scene.width()), h = uint32_t(scene.height());
    std::string why; const auto ctx = Card(why); GrainPasses card; if (!ctx || !card.open(ctx, w, h, scene.store(), 1, why)) { std::printf("%s\n", why.c_str()); return 2; }
    gr::Plan& plan = card.plan(); for (gr::Step& s : plan.steps) s.split = true;
    const VkDevice d = ctx->Dev(); Image luma[gr::kOwn]; Buffer host; std::array<GrainPasses::Luma, gr::kOwn> given; VkCommandPool pool = VK_NULL_HANDLE; VkFence done = VK_NULL_HANDLE; VkCommandBuffer cb[2]{};   // the steps, the looks
    auto start = [](VkCommandBuffer c) { VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(c, &b); GrainPasses::Barrier(c); return c; };
    auto finish = [&](VkCommandBuffer c) { GrainPasses::Barrier(c, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT); vkEndCommandBuffer(c); VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &c;
        return ctx->Submit(si, done) == VK_SUCCESS && vkWaitForFences(d, 1, &done, VK_TRUE, UINT64_MAX) == VK_SUCCESS && vkResetFences(d, 1, &done) == VK_SUCCESS; };
    auto move = [&](uint16_t id, size_t size, bool up) {   // a resource between the card and `host`
        const gr::Resource& r = plan.res[id]; const VkCommandBuffer c = start(cb[1]); const VkBufferImageCopy all{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {r.w, r.h, 1}}; const VkBufferCopy run{0, 0, size};
        const VkImage image = r.form == gr::Form::Data ? VK_NULL_HANDLE : id < gr::kOwn ? luma[id].img : card.picture(id);
        if (image) { if (up) vkCmdCopyBufferToImage(c, host.buf, image, VK_IMAGE_LAYOUT_GENERAL, 1, &all); else vkCmdCopyImageToBuffer(c, image, VK_IMAGE_LAYOUT_GENERAL, host.buf, 1, &all); }
        else if (up) vkCmdCopyBuffer(c, host.buf, card.data(id), 1, &run); else vkCmdCopyBuffer(c, card.data(id), host.buf, 1, &run);
        return finish(c); };
    gs::Steps* steps_ = nullptr; gs::Steps steps(scene, centre, plan, [&](uint16_t id, uint8_t* to) { const size_t size = steps_->bytes(id); const bool ok = move(id, size, false); std::memcpy(to, host.map, size); return ok; },
                                                 [&](uint16_t id, const uint8_t* from) { const size_t size = steps_->bytes(id); std::memcpy(host.map, from, size); return move(id, size, true); }); steps_ = &steps; steps.options(argc, argv);
    size_t most = 0; for (size_t k = 0; k < plan.res.size(); ++k) most = std::max(most, steps.bytes(uint16_t(k)));
    bool ok = ctx->CreateBuffer(most, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, host, why); const VkFormat f = gr::SampleBytes(scene.store()) == sizeof(uint16_t) ? VK_FORMAT_R16_UINT : VK_FORMAT_R8_UINT;
    for (Image& i : luma) ok = ok && ctx->CreateImage(int(w), int(h), f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, i, why);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = ctx->Family(); const VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    ok = ok && vkCreateCommandPool(d, &pi, nullptr, &pool) == VK_SUCCESS && vkCreateFence(d, &fi, nullptr, &done) == VK_SUCCESS;
    if (ok) { VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.commandBufferCount = uint32_t(std::size(cb)); ok = vkAllocateCommandBuffers(d, &ai, cb) == VK_SUCCESS; }
    if (!ok) { std::printf("no place on the card: %s\n", why.c_str()); return 2; }
    { const VkCommandBuffer c = start(cb[1]); for (const Image& i : luma) GrainPasses::ToGeneral(c, i.img); ok = finish(c); }
    for (uint16_t k = 0; k < gr::kOwn; ++k) { given[k] = {luma[k].img, luma[k].view}; if (k < gr::kShown) { std::memcpy(host.map, scene.drawn(centre - 1 + k), steps.bytes(k)); ok = ok && move(k, steps.bytes(k), true); } }
    ok = ok && card.record(start(cb[0]), 0, given, scene.merge(), scene.work(), [&]() -> VkCommandBuffer { return finish(cb[0]) && steps.after(plan.steps[steps.taken()]) ? start(cb[0]) : VK_NULL_HANDLE; }, why); vkEndCommandBuffer(cb[0]);
    std::printf("%s%s%s\n", steps.text().c_str(), ok ? "" : "failed ", why.c_str()); ctx->WaitIdle();
    for (Image& i : luma) ctx->Destroy(i);
    ctx->Destroy(host); vkDestroyFence(d, done, nullptr); vkDestroyCommandPool(d, pool, nullptr); return ok ? 0 : 1;
}
