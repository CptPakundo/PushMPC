// SPDX-License-Identifier: GPL-3.0-or-later
// Film grain put back by the portable GPU engine (Config::grain.back): over each finished picture where it lies in its output buffer, whatever made it and wherever it goes from there
// (LayBack). Which grain, and whose: engines/grain/back.h; the shader: engine/shaders/grain_back_luma.hlsl. What each film picture lost comes from the engine's own removal
// (gpu_engine_grain.cpp), or from who took it out before the picture came (Engine::GivesBack).
#include "engines/gpu/gpu_engine_impl.h"
#include "../../platform/store/engine_costs.h"
#include "gpu_grain.h"

namespace pmvs::gpu {

namespace gr = pm::grain;

struct Engine::Impl::BackStage {
    struct Film { gr::Lost lost; int turn = -1; uint64_t done = 0; gr::Back back; };   // turn: the stream's job that counted what went, not read yet; -1: back stands
    gr::Films<Film> films; Buffer tile; gr::Grid grid; bool made = false;              // the tile on the card, and what it was made for: written in the order of the queue, so no picture before it reads it any more
    gr::FilmTakes takes;
    BackStage(const DeviceInfo& on, int w, int h, bool wall) : takes(pm::CostHomeOf(pm::measure::Side::Card), HomeOf(on), w, h, wall, true) {}
};

void Engine::Impl::BackOpen()
{
    back = std::make_shared<BackStage>(ctx->Info(), outW, outH, !ctx->TimestampBits() || !ctx->Info().stampsBegin);
}
void Engine::Impl::BackFree() { if (back) ctx->Destroy(back->tile); back.reset(); }
void Engine::Impl::BackCame(int64_t at) { if (back) back->films.came(at); }
void Engine::Impl::BackLost(int64_t at, const gr::Lost& lost, int turn, uint64_t done) { if (auto* f = back ? back->films.of(at) : nullptr) f->is = { lost, turn, done, {} }; }
void Engine::Impl::BackGiven(int64_t at, const gr::Back& of) { if (auto* f = back ? back->films.of(at) : nullptr) f->is = { {}, -1, 0, of }; }
void Engine::Impl::BackTook(double ms) { if (back) back->takes.add(ms); }
void Engine::Impl::BackCount(int turn)
{
    if (back) back->films.each([&](BackStage::Film& f) { if (f.turn == turn) { f.back = f.lost.with(GrainCounted(turn)); f.turn = -1; } });
}

bool Engine::Impl::LayBack(Job*& j, int64_t shown, int out, std::string& err)
{
    auto* const f = back && !trial ? back->films.nearest(shown) : nullptr; if (!f) return true;
    if (f->is.turn >= 0) { if (!WaitValue(f->is.done, err)) return false; BackCount(f->is.turn); }   // the picture never hangs on how fast the card is
    const gr::Back& b = f->is.back; if (!b.any()) return true;
    const uint64_t made = Submit(*j, err); if (!made) return false;
    const gr::Grid grid = gr::GridOf(b, uint32_t(outW), uint32_t(outH)); std::vector<float> tile; if (!back->made || !(grid == back->grid)) tile = gr::GrainTile(grid);
    if (const VkDeviceSize bytes = tile.size() * sizeof(float); bytes > back->tile.size) {   // the first one, or a coarser film: nobody reads the old one any more
        if (!WaitValue(made, err)) return false;
        ctx->Destroy(back->tile); if (!ctx->CreateBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, back->tile, err)) return false;
    }
    bool ok = true; j = &Begin(err, ok, Job::kLay); if (!ok) return false;   // a job of its own: its time is no part of a made picture's. Behind a barrier for all before it
    if (!tile.empty()) {
        constexpr size_t kPart = 65536 / sizeof(float);   // what vkCmdUpdateBuffer takes at once
        for (size_t at = 0; at < tile.size(); at += kPart) vkCmdUpdateBuffer(j->cb, back->tile.buf, at * sizeof(float), std::min(kPart, tile.size() - at) * sizeof(float), &tile[at]);
        Barrier(j->cb); back->grid = grid; back->made = true;
    }
    const gr::LumaConsts c = gr::MakeLumaConsts(b, grid, f->at, uint32_t(outW), uint32_t(outH), gr::StorageOf(uint32_t(cfg.bits), uint32_t(OutFlags()) >> 8), size_t(pitchY));
    constexpr int kWords = 16, kRows = 8, kWord = 4;   // a group's threads (the shader's), bytes a word
    return Bind(*this, *j, PGrainBack).Buf(0, back->tile).Buf(1, extOut ? *extOut : readback, extOut ? 0 : outStride * VkDeviceSize(out), outStride).Run(&c, Groups(Groups(outW, kWord / bps), kWords), Groups(outH, kRows), err);
}

bool Engine::PutsBack() const { return m->back != nullptr; }
void Engine::GivesBack(int64_t at, const gr::Back& back) { m->BackGiven(at, back); }

}  // namespace pmvs::gpu
