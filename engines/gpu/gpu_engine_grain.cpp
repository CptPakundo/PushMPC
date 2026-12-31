// SPDX-License-Identifier: GPL-3.0-or-later
// Film grain removal inside the portable GPU engine (Config::grain): the pictures are on the card already, so they go from their slot into the stream
// (gpu_grain.h GrainStream) and the centre goes back into its own slot, before its pyramid and its motion. What is a centre, how strong and which scene:
// the front stage every engine shares (engines/grain/front.h); the meter's pieces come off the card without a wait.
#include "engines/gpu/gpu_engine_impl.h"
#include "../../platform/os/quiet_thread.h"
#include "../../platform/store/engine_costs.h"
#include <cstdio>
#include <utility>
#include "gpu_grain.h"
#include "grain_front.h"   // where the card is too slow for it

namespace pmvs::gpu {

namespace gr = pm::grain; namespace meter = pushmpc::grainmeter;

struct Engine::Impl::GrainStage {
    class Card;
    Card* card = nullptr; gr::StreamFront front;               // the front owns the card. No card: the processor takes it out, of the pictures that come through normal memory
    std::shared_ptr<Context> on; struct Own { Buffer luma; uint64_t use = 0; } own[2]; int turn = 0; bool told = false;   // ... and their clean luma's way back into its slot; told: that one stayed on the card
    ~GrainStage() { for (Own& o : own) if (o.luma.buf) on->Destroy(o.luma); }   // the engine has waited for its jobs
    int slot = -1; uint64_t serial = 0;                        // the picture that waits for the one after it
    bool restart = true;
};

class Engine::Impl::GrainStage::Card final : public gr::Remover, public meter::Buffers {
    Impl& I;
public:
    Card(Impl& engine, const gr::Storage& store) : I(engine), film(pm::CostHomeOf(pm::measure::Side::Card), HomeOf(engine.ctx->Info()), engine.cfg.width, engine.cfg.height, !engine.ctx->TimestampBits() || !engine.ctx->Info().stampsBegin), st(store) {}
    ~Card() override { for (Tile& t : tiles_) I.ctx->Destroy(t.data); }   // the engine has waited for its jobs
    bool open(bool share, std::string& why) { return stream.open(I.ctx, uint32_t(I.cfg.width), uint32_t(I.cfg.height), st, why, share); }
    // the picture at hand and the job that records; a long centre ends jobs and begins others, so the job is asked for again behind it
    void at(int slot, Job& j) { slot_ = slot; job_ = &j; }
    Job* job() const { return job_; }   // null: the card took no more work
    void copy(const Image& from, const Image& to)
    {
        const VkImageSubresourceLayers one{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; const VkImageCopy c{ one, {}, one, {}, { uint32_t(I.cfg.width), uint32_t(I.cfg.height), 1 } };
        vkCmdCopyImage(job_->cb, from.img, VK_IMAGE_LAYOUT_GENERAL, to.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c); I.Barrier(job_->cb);
    }

    // ---- Remover ----
    bool take(int place, gr::Raw, const Centre* centre) override
    {
        if (!I.WaitValue(stream.busy(), why_)) return false;
        I.BackCount(stream.turn());
        place_ = place; if (centre && centre->work == gr::Work::Merge) job_->stage = Job::kGrain;   // a plain copy is no removal's time
        stream.begin(job_->cb); copy(I.slots[size_t(slot_)].y, stream.raw(place));
        return !centre || stream.centre(job_->cb, *centre, [this] { return more(); }, why_);
    }
    bool shown(gr::Shown) override { why_ = "the picture stays on the card"; return false; }
    const std::string& why() const override { return why_; }
    double ms() const override { return film.ms(); }
    meter::Buffers* tiles() override { return this; }

    // ---- the meter's buffers: read by the host once the job that copied into them is done ----
    bool Make(const meter::Layout& l, int count) override
    {
        width_ = l.BufferW(); row_ = size_t(width_) * gr::SampleBytes(st); samples_ = size_t(width_) * size_t(l.BufferH()); tiles_.resize(size_t(count));
        for (Tile& t : tiles_) if (!t.data.buf && !I.ctx->CreateBuffer(row_ * size_t(l.BufferH()), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, t.data, why_)) {
            if (I.cfg.grain.log) I.cfg.grain.log("grain removal: the grain cannot be measured (" + why_ + ")");
            return false; }
        return true;
    }
    void Copy(int buffer, const meter::Box* boxes, int n) override
    {
        VkBufferImageCopy r[meter::kTiles]{};
        for (int k = 0; k < n; ++k) {
            const meter::Box& b = boxes[k];
            r[k].bufferOffset = size_t(b.toY) * row_ + size_t(b.toX) * gr::SampleBytes(st); r[k].bufferRowLength = uint32_t(width_);
            r[k].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; r[k].imageOffset = { b.x, b.y, 0 }; r[k].imageExtent = { uint32_t(b.w), uint32_t(b.h), 1 };
        }
        Tile& t = tiles_[size_t(buffer)]; t.value = I.value + 1; t.codes = !finer();   // the job at hand is the next one handed on
        vkCmdCopyImageToBuffer(job_->cb, stream.raw(place_).img, VK_IMAGE_LAYOUT_GENERAL, t.data.buf, uint32_t(n), r);
    }
    Back Open(int buffer, const uint8_t*& data, size_t& pitch) override
    {
        Tile& t = tiles_[size_t(buffer)]; if (done() < t.value) return Back::NotYet;
        if (!std::exchange(t.codes, true)) { auto* v = static_cast<uint16_t*>(t.data.map); for (size_t k = 0; k < samples_; ++k) v[k] = gr::MeterCode(st, v[k]); }
        data = static_cast<const uint8_t*>(t.data.map); pitch = row_; return Back::Open;
    }
    void Close(int) override {}

    GrainStream stream; gr::FilmTakes film;

private:
    struct Tile { Buffer data; uint64_t value = 0; bool codes = true; };   // value: the job that copied into it last; codes: as the meter takes them
    bool finer() const { return gr::SampleBytes(st) == sizeof(uint16_t) && st.toCode != 1; }
    uint64_t done() const { uint64_t v = 0; return vkGetSemaphoreCounterValue(I.ctx->Dev(), I.timeline, &v) == VK_SUCCESS ? v : 0; }
    VkCommandBuffer more()   // what is recorded so far goes to the card, so a player that shares it is not held up
    {
        job_->part = true; bool ok = I.Submit(*std::exchange(job_, nullptr), why_) != 0; if (!ok) return VK_NULL_HANDLE;
        Job& next = I.Begin(why_, ok, Job::kGrain); if (!ok) return VK_NULL_HANDLE;
        job_ = &next; return next.cb;
    }
    gr::Storage st; std::string why_; int slot_ = -1, place_ = 0, width_ = 0; Job* job_ = nullptr; size_t row_ = 0, samples_ = 0; std::vector<Tile> tiles_;
};

void Engine::Impl::GrainOpen()
{
    grain.reset(); BackFree(); grainMs = {}; std::string noBack; const gr::Wish wish = GrainWish(ctx->Info(), cfg); const uint32_t w = uint32_t(cfg.width), h = uint32_t(cfg.height);
    const auto lays = [&](double before) {   // whether what goes is put back here, which removal then counts for it; before: what removal takes of the card's time already
        if (!wish.back) return false;
        grainMs.back = BackOn(ctx->Info(), outW, outH, wish, before, noBack); if (noBack.empty()) BackOpen(); return noBack.empty(); };
    const auto takes = [&](pm::GrainMs of) { of.back = grainMs.back; grainMs = of; };
    auto stage = std::make_shared<GrainStage>(); const gr::Storage store = gr::StorageOf(uint32_t(cfg.bits)); pm::GrainMs slow;   // slow: what it would take
    stage->front.open(w, h, store, wish, [&](std::string& why) -> std::unique_ptr<gr::Remover> {
        if (const pm::GrainMs there = GrainOn(ctx->Info(), cfg.width, cfg.height, wish, why); why.empty()) {
            auto card = std::make_unique<GrainStage::Card>(*this, store); if (!card->open(lays(there.ms), why)) { grainMs = {}; BackFree(); return nullptr; }
            takes(there); stage->card = card.get(); return card;
        } else slow = there;
        auto here = ElseProcessor(why, true, [&](std::string& no) -> std::unique_ptr<gr::Remover> {
            if (cfg.onCard) { no = "the pictures stay on the card"; return nullptr; }   // they never come through normal memory: to bring them there for it would cost what zero copy saves
            pm::GrainMs of; auto own = OpenOwn(w, h, store, wish, of, no); stage->on = ctx; slow = Nearer(slow, of);
            for (GrainStage::Own& o : stage->own) if (own && !ctx->CreateBuffer(size_t(w) * h * gr::SampleBytes(store), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, o.luma, no)) own = nullptr;
            return own; });
        if (std::string known; here) { lays(0); takes(portable::GrainOn(cfg.width, cfg.height, wish, known)); }
        return here;
    }, { pm::QuietThread, pm::HurryThread });
    if (stage->front.lack().why == "other") stage->front.lack(LackOf({ slow }));
    if (!wish.on) lays(wish.inFront);   // it has gone before the pictures come here
    stage->front.putBack(nullptr, noBack);
    grainLine = stage->front.line(); grainLack = stage->front.lack();
    if (stage->front.later()) grain = std::move(stage);
}

void Engine::Impl::GrainTook(double ms) { if (grain && grain->card) grain->card->film.add(ms); }
gr::ShareWords Engine::Impl::GrainCounted(int turn) const { return grain && grain->card ? grain->card->stream.took(turn) : gr::ShareWords{}; }

int Engine::Impl::GrainJobs() const { return !grain ? 0 : !grain->card ? 2 : GrainStream::kJobs * (int(grain->card->stream.splits()) + 2); }   // each centre's parts, its last one and its pyramid; the processor's: its luma and pyramid

// into the stream; with it the picture before may lose its grain and is made whole
bool Engine::Impl::GrainNext(int slot, bool& pyramid, std::string& err)
{
    GrainStage& g = *grain; Slot* was = g.slot >= 0 ? &slots[size_t(g.slot)] : nullptr;
    if (was && (!was->used || was->serial != g.serial || was->whole)) was = nullptr;   // gone, or used as it came
    if (!(g.card ? GrainNextThere(slot, was, err) : GrainNextHere(was, err)) || (was && !Whole(g.slot, err))) return false;
    pyramid = was != nullptr; g.slot = slot; g.serial = slots[size_t(slot)].serial;
    return true;
}

bool Engine::Impl::GrainNextThere(int slot, Slot* was, std::string& err)
{
    GrainStage& g = *grain; bool ok = true; Job& first = Begin(err, ok); if (!ok) return false;
    g.card->at(slot, first);
    const auto before = g.front.next({ {}, std::exchange(g.restart, false) });
    if (!g.card->job()) { err = g.front.why(); return false; }
    if (was && before == gr::Front::Before::Cleaned) { g.card->copy(g.card->stream.made(), was->y); was->cleaned = true; ++times.cleaned; }
    const int turn = g.card->stream.turn(); const uint64_t v = Submit(*g.card->job(), err); if (!v) return false;
    g.card->stream.sent(v); if (was && was->cleaned) BackLost(was->at, g.front.lost(), turn, v);
    return true;
}

// the processor takes it out: the picture before gets its clean luma from there, and its pyramid in the same job
bool Engine::Impl::GrainNextHere(Slot* was, std::string& err)
{
    GrainStage& g = *grain; bool ok = true;
    const bool here = hostLuma.data != nullptr; const auto before = here ? g.front.next({ .luma = hostLuma, .restart = std::exchange(g.restart, false) }) : gr::Front::Before::AsIs; g.restart = g.restart || !here;
    if (!here && !g.told) g.front.lack({ "onCard" });
    if (!here && !std::exchange(g.told, true) && cfg.grain.log) cfg.grain.log("grain removal: the decoder's pictures stay on the card here, where it is too slow for it, and the processor does not get them: they keep their grain");
    GrainStage::Own& own = g.own[g.turn]; const size_t row = size_t(cfg.width) * gr::SampleBytes(gr::StorageOf(uint32_t(cfg.bits)));
    if (!was || before != gr::Front::Before::Cleaned || !WaitValue(own.use, err) || !g.front.cleaned({ own.luma.map, row })) return true;
    Job& j = Begin(err, ok, GpuCalibration::Upload); if (!ok) return false;
    const VkBufferImageCopy all{ 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {}, { uint32_t(cfg.width), uint32_t(cfg.height), 1 } }; vkCmdCopyBufferToImage(j.cb, own.luma.buf, was->y.img, VK_IMAGE_LAYOUT_GENERAL, 1, &all); Barrier(j.cb);
    if (!Pyramid(j, *was, err) || !(own.use = was->lastUse = Submit(j, err))) return false;
    was->whole = was->cleaned = true; ++times.cleaned; g.turn ^= 1; BackGiven(was->at, g.front.back());
    return true;
}

int Engine::Later() const { return m->grain ? 1 : 0; }
void Engine::Restart() { if (m->grain) { m->grain->restart = true; m->grain->slot = -1; } m->CurveAnew(); }
void Engine::GrainMay(double ms) { if (m->grain) m->grain->front.may(ms); }
bool Engine::Cleaned(int slot) const { return slot >= 0 && slot < int(m->slots.size()) && m->slots[size_t(slot)].cleaned; }
pm::GrainMs Engine::GrainTakes() const { return m->grainMs; }
pm::live::Lack Engine::GrainLack() const { return m->grain ? m->grain->front.lack() : m->grainLack; }
std::string Engine::GrainLine() const { return m->grain ? m->grain->front.line() : m->grainLine; }

}  // namespace pmvs::gpu
