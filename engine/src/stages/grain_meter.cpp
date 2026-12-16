// grain_meter.cpp: the grain stage's meter (grain.h): the tile capture and the worker's feed; and the stage's open and close
#include "engine/src/stages/grain.h"
#include "engine/src/stages/grain_passes.h"
#include "veyra/Log.h"
#include <algorithm>
#include <format>

namespace pushmpc::core {

bool GrainStage::open(Device11& device) {
    d11 = device.d11; imm = device.imm;
    return !grainOn() || grainShaders(config_->stream.format == PUSHCORE_INPUT_NV12);
}

void GrainStage::close() {
    grainReset();
    d11.Reset(); imm.Reset();
}

void GrainStage::gmTell(bool none) {
    if (gmNoLevels.exchange(none, std::memory_order_relaxed) == none) return;
    veyra::log::info("pushcore", std::format("grain meter: shot {}: {}", gmClock.shot, none ? "no grain levels measured, the picture keeps its grain" : "its levels are known again"));
}

void GrainStage::grainMeterCapture(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint32_t submitFlags) {
    namespace gm = pushmpc::grainmeter;
    if (sd.Format != DXGI_FORMAT_NV12 && sd.Format != DXGI_FORMAT_P010) return;   // luma = the first plane, 1 or 2 bytes a sample
    // the visible picture (the decoder's texture may be padded, e.g. 2176 rows for 2160): the stream's size, before the driver's VSR
    const int vw = int(std::min<uint32_t>(sd.Width, quick_->active() ? *quickW_ : config_->stream.width)), vh = int(std::min<uint32_t>(sd.Height, quick_->active() ? *quickH_ : config_->stream.height));
    ++gmSubmits;
    // the shot: the first frame, a discontinuity or a cut the guard counted (it counts a few frames late)
    // P528: + the merge cut flag (counted once, on the w0 side). P530: deduped (a cut both sources saw within 8 submits counts once)
    const uint64_t guardNow = cutsSeen_->load(std::memory_order_relaxed); uint64_t absorbed = 0;
    const uint64_t cuts = gmDedupe.Next(guardNow, gmMergeCuts, (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, &absorbed);
    if (absorbed) veyra::log::info("pushcore", std::format("grain meter: {} cut(s) absorbed (guard and merge flag within {} submits) | guard {} merge {} effective {} absorbed total {}",
        absorbed, pushmpc::grainmeter::CutDedupe::N, guardNow, gmMergeCuts, cuts, gmDedupe.absorbed));
    bool newShot = false;
    const uint64_t k = gmClock.Next((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, cuts, &newShot);
    if (newShot) { gmShotT0 = Clock::now();
        for (auto& g : gmStage) if (g.state == 1 || g.state == 2) g.state = 0;   // the shot before it: a triplet cut short, and a full one not handed over yet
        if (gmWorker) gmWorker->Only(gmClock.shot);
        std::string w; for (const auto& g : gmStage) if (g.state == kStageMapped) w += std::format(" staging {}:{}/{}", g.state, g.shot, g.triplet);
        veyra::log::info("pushcore", std::format("grain meter: shot {} starts at submit {}; still waiting (state:shot/triplet):{}", gmClock.shot, gmSubmits, w.empty() ? " none" : w)); }
    gmm.epConsumed = gmm.epSeen;   // P529: the next merge's levels belong to this cut count (merge runs before capture in a submit)
    const uint64_t gmShot = gmClock.shot;
    // a shot without levels is said: the one before ended so, or all that is read of this one (frame 44 is the last of either schedule) is measured and gave none
    if (newShot && gmShot > 1 && !gmAnswered) gmTell(true);
    gmAnswered = gmWorker && gmWorker->Answered(gmShot);
    if (gmAnswered) gmTell(false);
    else if (k > uint64_t(gm::SdCentre(gm::kSdTriplets - 1) + 1) && std::none_of(std::begin(gmStage), std::end(gmStage), [](const GmStage& g) { return g.state == 1 || g.state == 2; })
             && (!gmWorker || gmWorker->WaitIdleFor(std::chrono::milliseconds(0)))) gmTell(true);
    // stagings the worker has taken: unmap
    for (auto& g : gmStage) if (g.state == kStageMapped && g.released.load(std::memory_order_acquire)) { imm->Unmap(g.tex.Get(), 0); g.state = 0; }
    // the read-backs (before this frame's copy: never the staging being filled)
    for (auto& g : gmStage) {
        if (g.state != 2 || gmSubmits < g.lastCopy + 2) continue;
        if (gmSubmits >= g.lastCopy + 2 * kReleaseN) { g.state = 0; ++gmSkipped; continue; }   // P541: never read back (map never ready): released
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = imm->Map(g.tex.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { ++g.misses; continue; }
        if (FAILED(hr)) { veyra::log::warn("pushcore", std::format("grain meter: Map failed 0x{:08x}, capture off", uint32_t(hr))); gmBroken = true; gmTell(true); g.state = 0; return; }
        if (!gmWorker) gmWorker = std::make_unique<gm::Worker>([](const std::string& l) { veyra::log::info("pushcore", l); },
                                                               [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); });
        g.released.store(0);
        const gm::Sample gmFmt = gmFormat == DXGI_FORMAT_P010 ? gm::Sample::P010 : gm::Sample::NV12;
        if (!(gmSd   // P833g: SD stagings (W x 3H, stride H) go to SubmitSdRaw
                ? gmWorker->SubmitSdRaw(g.shot, g.triplet, static_cast<const uint8_t*>(m.pData), m.RowPitch, gmFmt, int(gmW), int(gmH), &g.released, g.t0)
                : gmWorker->Submit(g.shot, g.triplet, static_cast<const uint8_t*>(m.pData), m.RowPitch, gmFmt, &g.released, g.t0))) {
            // P545: the worker has 4 triplets waiting: the staging stays waiting (state 2) and is handed over when the worker frees a slot;
            // bounded by the release-after-N guard above
            imm->Unmap(g.tex.Get(), 0); ++g.misses;
            const uint64_t key = (g.shot << 8) | uint64_t(g.triplet & 0xff);
            if (gmFullKey != key) { gmFullKey = key; ++gmFullWaits;
                veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {}: the worker has {} triplets waiting; the staging waits (state 2) for a free slot, {} wait(s) so far", g.shot, g.triplet, gmSd ? gm::kSdTriplets : 4, gmFullWaits)); }
            continue;
        }
        ++gmRead;
        veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {} (frames {}-{} since the shot start) read back {} submit(s) after its last copy ({} not ready), {} read, {} skipped; to the worker",
            g.shot, g.triplet, (gmSd ? gm::SdCentre(g.triplet) : gm::kCentre[g.triplet]) - 1, (gmSd ? gm::SdCentre(g.triplet) : gm::kCentre[g.triplet]) + 1, gmSubmits - g.lastCopy, g.misses, gmRead, gmSkipped));
        g.state = kStageMapped;
    }
    int t = -1;
    const bool sdNow = gm::IsSd(vw, vh);   // P833g (SD R3a): tested BEFORE the tile path (720x576 passes TileOrigin); SD = 14 triplets, frames 3..44
    const int slot = sdNow ? gm::SdSlotOf(k, t) : gm::SlotOf(k, t);
    if (slot < 0) return;
    int x = 0, y = 0;
    if (sdNow) { if ((vw | vh) & 1) return; }   // NV12 / P010 copies need an even box and an even slot row: odd SD sizes are not captured
    else if (!gm::TileOrigin(vw, vh, 0, x, y)) return;   // under 512 in a dimension: no capture
    if (sd.Format != gmFormat || uint32_t(vw) != gmW || uint32_t(vh) != gmH) {   // a new stream format: new staging textures
        gmResetStages();
        gmFormat = sd.Format; gmW = uint32_t(vw); gmH = uint32_t(vh); gmSd = sdNow;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = gm::kGrid * gm::kTile; d.Height = gm::kSlots * gm::kGrid * gm::kTile; d.MipLevels = 1; d.ArraySize = 1; d.Format = sd.Format;
        if (sdNow) { d.Width = UINT(vw); d.Height = UINT(gm::kSlots * vh); }   // P833g: SD staging W x 3H, slot s at row SdSlotRow(s, H)
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& g : gmStage) if (FAILED(d11->CreateTexture2D(&d, nullptr, &g.tex))) {
            veyra::log::warn("pushcore", std::format("grain meter: no staging texture for format {}, capture off", int(sd.Format))); gmBroken = true; gmTell(true); return;
        }
        if (sdNow) veyra::log::info("pushcore", std::format("grain meter capture on (SD, P833g): {}x{} (texture {}x{}) format {}, the full picture per slot, staging {}x{} (slot s at row s x {}); "
            "the active rect is found on the worker over each triplet; {} triplets at frames {}-{} ... {}-{} of each shot, {} staging textures",
            vw, vh, sd.Width, sd.Height, int(sd.Format), vw, gm::kSlots * vh, vh, gm::kSdTriplets, gm::SdCentre(0) - 1, gm::SdCentre(0) + 1,
            gm::SdCentre(gm::kSdTriplets - 1) - 1, gm::SdCentre(gm::kSdTriplets - 1) + 1, std::size(gmStage)));
        std::string at;
        if (!sdNow) for (int j = 0; j < gm::kTiles; ++j) { gm::TileOrigin(vw, vh, j, x, y); at += std::format(" ({},{})", x, y); }
        if (!sdNow) veyra::log::info("pushcore", std::format("grain meter capture on: {}x{} (texture {}x{}) format {}, 16 tiles 512x512 at (x,y){}; triplets at frames 3-5, 9-11, 15-17, 21-23 of each shot, {} staging textures",
            vw, vh, sd.Width, sd.Height, int(sd.Format), at, std::size(gmStage)));
    }
    GmStage* g = nullptr;
    if (slot == 0) {
        for (auto& c : gmStage) if (c.state == 0) { g = &c; break; }
        if (!g) { ++gmSkipped;
            std::string ss; for (const auto& c : gmStage) ss += std::format(" {}:{}/{}", c.state, c.shot, c.triplet);
            veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {} skipped (no free capture staging; state/shot/triplet:{}) at submit {}, {} skipped", gmShot, t, ss, gmSubmits, gmSkipped));
            return; }
        g->state = 1; g->shot = gmShot; g->triplet = t; g->misses = 0; g->t0 = gmShotT0;
    } else {
        for (auto& c : gmStage) if (c.state == 1 && c.shot == gmShot && c.triplet == t) { g = &c; break; }
        if (!g) return;   // its first frame found no free staging (skipped)
    }
    if (sdNow) {   // P833g (SD R3a): one copy of the full SD picture per slot, at row SdSlotRow(slot, H) (the worker crops it to the triplet's active rect)
        const D3D11_BOX box{ 0, 0, 0, UINT(vw), UINT(vh), 1 };
        imm->CopySubresourceRegion(g->tex.Get(), 0, 0, UINT(gm::SdSlotRow(slot, vh)), 0, src, srcSub, &box);
    }
    else for (int j = 0; j < gm::kTiles; ++j) {
        gm::TileOrigin(vw, vh, j, x, y);
        const D3D11_BOX box{ UINT(x), UINT(y), 0, UINT(x + gm::kTile), UINT(y + gm::kTile), 1 };
        imm->CopySubresourceRegion(g->tex.Get(), 0, UINT((j % gm::kGrid) * gm::kTile), UINT(slot * 2048 + (j / gm::kGrid) * gm::kTile), 0, src, srcSub, &box);
    }
    g->lastCopy = gmSubmits;
    if (slot == gm::kSlots - 1) g->state = 2;
}

}  // namespace pushmpc::core
