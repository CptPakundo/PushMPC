// grain_meter.cpp: the grain stage's meter (grain.h): the tile capture, the worker's feed, its GPU align set, meter (c); and the stage's open and close
#include "engine/src/stages/grain.h"
#include "engine/src/stages/grain_passes.h"
#include "logic/picture/grain.h"   // the strength rule (GrainStrength x measured level)
#include "veyra/Log.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>

namespace pushmpc::core {

namespace sh = pushmpc::shaders::built;

bool GrainStage::open(Device11& device) {
    d11 = device.d11; imm = device.imm;
    return !grainMergeOn() || grainShaders(config_->stream.format == PUSHCORE_INPUT_NV12);
}

void GrainStage::close() {
    grainReset();
    if (gpuMeterAlignTest()) { gmA = Gm2State{}; gmF = Gm2State{}; gmADone = 0; gmFK0 = 0; }   // TEST ONLY (P515): the meter align set is rebuilt on the next capture
    d11.Reset(); imm.Reset();
}

void GrainStage::drain(bool deviceLost) {
    if (grainMeterCTest() && mc.ok && !deviceLost) {   // P728g TEST ONLY: meter (c) close drain: blocking maps of the ring (at most 4 slots, close only), then its worker
        const auto t0 = Clock::now(); const int n = mcPoll(mc, true);
        const bool done = !mc.wk || mc.wk->DrainFor(std::chrono::milliseconds(3000));
        veyra::log::info("pushcore", std::format("TEST ONLY meter (c) close drain (P728g): {} table(s) read back at close, worker drain {} after {} ms; delivered {} fed {} dropped {} refused {} misses {}",
            n, done ? "done" : "timed out (the open shot is dropped)", std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count(), mc.got, mc.fed, mc.dropped, mc.refused, mc.miss));
    }
    if (mcTiles() && mcT.ok && !deviceLost) {   // P790g TEST ONLY: the same close drain for the tile-local (c) instance
        const auto t0 = Clock::now(); const int n = mcPoll(mcT, true);
        const bool done = !mcT.wk || mcT.wk->DrainFor(std::chrono::milliseconds(3000));
        veyra::log::info("pushcore", std::format("TEST ONLY meter (c) tile-local close drain (P790g): {} table(s) read back at close, worker drain {} after {} ms; delivered {} fed {} dropped {} refused {} misses {}",
            n, done ? "done" : "timed out (the open shot is dropped)", std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count(), mcT.got, mcT.fed, mcT.dropped, mcT.refused, mcT.miss));
    }
    if (grainMeterCTest()) mc = McState{};   // P728g: the (c) worker goes with the stream (the shot clock restarts at shot 1)
    if (mcTiles()) mcT = McState{};   // P790g
    if (grainMeterKnob() && gmWorker) {   // TEST ONLY (P412; the product never waits at close): close waits up to 3 s for the worker to finish the shot in hand and log its table
        const auto t0 = Clock::now();
        const bool done = gmWorker->DrainFor(std::chrono::milliseconds(3000));
        veyra::log::info("pushcore", std::format("grain meter: close drain {} after {} ms", done ? "done" : "timed out (the open shot is dropped)",
                                                 std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()));
    }
}

bool GrainStage::gmRefuseOnce(uint64_t shot, uint64_t triplet) {
    static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GRAIN_WORKER_REFUSE")); if (!on) return false;
    const uint64_t k = (shot << 8) | (triplet & 0xff); if (std::find(gmRefused.begin(), gmRefused.end(), k) != gmRefused.end()) return false;
    gmRefused.push_back(k); veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {}: forced worker refusal (WORKER_REFUSE)", shot, triplet)); return true;
}
void GrainStage::gmEndState(uint64_t shot, int triplet, const std::string& st) { ++gmEnds;
    if (grainMeterKnob()) veyra::log::info("pushcore", std::format("grain meter end state: shot {} triplet {}: {} (at submit {}, {} end states)", shot, triplet, st, gmSubmits, gmEnds)); }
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
    if (newShot) { gmShotT0 = Clock::now(); const bool disc = (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0;
        for (auto& g : gmStage) if (g.state == 1) { gmEndState(g.shot, g.triplet, disc ? "released-at-discontinuity (cut short)" : "released-at-shot-end (cut short)"); g.state = 0; g.flows.reset(); }   // a triplet cut short is dropped
        std::string w; for (const auto& g : gmStage) if (g.state == 2 || g.state == kStageMapped) w += std::format(" staging {}:{}/{}", g.state, g.shot, g.triplet);   // P541 TEST ONLY
        for (int i = 0; i < kGmAFeedRing; ++i) if (gmAF[i].state) w += std::format(" feed {}:{}/{}", gmAF[i].state, gmAF[i].shot, gmAF[i].triplet);
        veyra::log::info("pushcore", std::format("grain meter: shot {} starts at submit {}; still waiting (state:shot/triplet):{}", gmClock.shot, gmSubmits, w.empty() ? " none" : w)); }
    gmm.epConsumed = gmm.epSeen;   // P529: the next merge's levels belong to this cut count (merge runs before capture in a submit)
    const uint64_t gmShot = gmClock.shot;
    // stagings the worker has taken: unmap
    for (auto& g : gmStage) if (g.state == kStageMapped && g.released.load(std::memory_order_acquire)) { imm->Unmap(g.tex.Get(), 0); g.state = 0; }
    // P532 TEST ONLY: the GPU meter feed ring (never-wait maps; flows attached to their staging when ready; a shot that ended first drops the triplet)
    if (gpuMeterFlowsFeed()) gmAFeedPoll(gmShot);
    if (mcTiles()) (void)mcPoll(mcT, false);   // P790g TEST ONLY: the tile-local (c) ring (DO_NOT_WAIT), every submit
    // the read-backs (before this frame's copy: never the staging being filled)
    for (auto& g : gmStage) {
        if (g.state != 2 || gmSubmits < g.lastCopy + 2) continue;
        if (g.feedEnt >= 0) continue;   // P532: its GPU flows are not read back yet
        if (gmSubmits >= g.lastCopy + 2 * gmReleaseN()) {   // P541 TEST ONLY: never read back (map never ready or held by the in-order rule): released
            gmEndState(g.shot, g.triplet, std::format("released-after-N (staging not read back {} submit(s) after its last copy, {} not ready; N {})", gmSubmits - g.lastCopy, g.misses, 2 * gmReleaseN()));
            g.state = 0; g.flows.reset(); ++gmSkipped; continue; }
        if (gpuMeterFlowsFeed()) { bool lower = false; for (const auto& c : gmStage) if (&c != &g && c.state == 2 && c.shot == g.shot && c.triplet < g.triplet) lower = true;
            if (lower) continue; }   // P532: with the feed on, triplets of a shot go to the worker in order
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = imm->Map(g.tex.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { ++g.misses; continue; }
        if (FAILED(hr)) { veyra::log::warn("pushcore", std::format("grain meter: Map failed 0x{:08x}, capture off", uint32_t(hr))); gmBroken = true; g.state = 0;
            gmEndState(g.shot, g.triplet, std::format("capture-off (Map failed 0x{:08x})", uint32_t(hr))); return; }   // P545: the end-state line on this branch too
        if (!gmWorker) gmWorker = std::make_unique<gm::Worker>([](const std::string& l) { veyra::log::info("pushcore", l); },
                                                               [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); });
        g.released.store(0);
        const bool hadFlows = g.flows != nullptr;   // P541 TEST ONLY
        const gm::Sample gmFmt = gmFormat == DXGI_FORMAT_P010 ? gm::Sample::P010 : gm::Sample::NV12;
        if (gmRefuseOnce(uint64_t(g.shot), uint64_t(g.triplet)) || !(gmSd   // P833g: SD stagings (W x 3H, stride H) go to SubmitSdRaw
                ? gmWorker->SubmitSdRaw(g.shot, g.triplet, static_cast<const uint8_t*>(m.pData), m.RowPitch, gmFmt, int(gmW), int(gmH), &g.released, g.t0)
                : gmWorker->Submit(g.shot, g.triplet, static_cast<const uint8_t*>(m.pData), m.RowPitch, gmFmt, &g.released,
                              g.flows, g.t0))) {   // P545: flows passed as a copy (a refused Submit drops its copy, the staging keeps its own)
            // P545 TEST ONLY: the worker has 4 triplets waiting: the staging stays waiting (state 2, never-wait) with its flows and is handed over
            // when the worker frees a slot; bounded by the release-after-N guard above (was: dropped as skipped-worker-full)
            imm->Unmap(g.tex.Get(), 0); ++g.misses;
            const uint64_t key = (g.shot << 8) | uint64_t(g.triplet & 0xff);
            if (gmFullKey != key) { gmFullKey = key; ++gmFullWaits;
                veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {}: the worker has {} triplets waiting; the staging waits (state 2) for a free slot, {} wait(s) so far", g.shot, g.triplet, gmSd ? gm::kSdTriplets : 4, gmFullWaits)); }
            continue;
        }
        g.flows.reset();
        ++gmRead;
        veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {} (frames {}-{} since the shot start) read back {} submit(s) after its last copy ({} not ready), {} read, {} skipped; to the worker",
            g.shot, g.triplet, (gmSd ? gm::SdCentre(g.triplet) : gm::kCentre[g.triplet]) - 1, (gmSd ? gm::SdCentre(g.triplet) : gm::kCentre[g.triplet]) + 1, gmSubmits - g.lastCopy, g.misses, gmRead, gmSkipped));
        g.state = kStageMapped;
        gmEndState(g.shot, g.triplet, hadFlows ? "to-the-worker (GPU flows attached)" : "to-the-worker (no GPU flows: CPU path)");
        // P502 TEST ONLY: PUSHMPC_TEST_GRAIN_METER_SYNC_MS=N: the submit waits up to N ms until the worker has measured every triplet
        // handed over (so the next capture finds a free staging and the shot's table exists from the next submit on). Unset: no wait.
        static const int syncMs = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_METER_SYNC_MS"); return e ? std::max(0, std::atoi(e)) : 0; }();
        if (syncMs > 0) {
            const auto t0 = Clock::now();
            const bool idle = gmWorker->WaitIdleFor(std::chrono::milliseconds(syncMs));
            veyra::log::info("pushcore", std::format("grain meter: sync wait {} after {} ms (shot {} triplet {})", idle ? "done" : "timed out",
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count(), g.shot, g.triplet));
        }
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
            veyra::log::warn("pushcore", std::format("grain meter: no staging texture for format {}, capture off", int(sd.Format))); gmBroken = true; return;
        }
        if (!sdNow && gpuMeterAlignTest()) {   // P515 TEST ONLY: the same stacked tiles (P833g: tile path only) in a DEFAULT texture with a luma SRV (R16_UINT for P010, R8_UINT for NV12)
            d.Usage = D3D11_USAGE_DEFAULT; d.CPUAccessFlags = 0; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = sd.Format == DXGI_FORMAT_P010 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R8_UINT; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
            for (auto& g : gmStage) if (FAILED(d11->CreateTexture2D(&d, nullptr, &g.dtex)) || FAILED(d11->CreateShaderResourceView(g.dtex.Get(), &rv, &g.dsrv))) {
                veyra::log::warn("pushcore", "TEST ONLY GPU meter align: no DEFAULT capture texture, the CPU meter align stays"); g.dtex.Reset(); g.dsrv.Reset(); }
        }
        if (sdNow) veyra::log::info("pushcore", std::format("grain meter capture on (SD, P833g): {}x{} (texture {}x{}) format {}, the full picture per slot, staging {}x{} (slot s at row s x {}); "
            "the active rect is found on the worker over each triplet; {} triplets at frames {}-{} ... {}-{} of each shot, {} staging textures",
            vw, vh, sd.Width, sd.Height, int(sd.Format), vw, gm::kSlots * vh, vh, gm::kSdTriplets, gm::SdCentre(0) - 1, gm::SdCentre(0) + 1,
            gm::SdCentre(gm::kSdTriplets - 1) - 1, gm::SdCentre(gm::kSdTriplets - 1) + 1, std::size(gmStage)));
        std::string at;
        if (!sdNow) for (int j = 0; j < gm::kTiles; ++j) { gm::TileOrigin(vw, vh, j, x, y); at += std::format(" ({},{})", x, y); }
        if (!sdNow) veyra::log::info("pushcore", std::format("grain meter capture on: {}x{} (texture {}x{}) format {}, 16 tiles 512x512 at (x,y){}; triplets at frames 3-5, 9-11, 15-17, 21-23 of each shot, {} staging textures",
            vw, vh, sd.Width, sd.Height, int(sd.Format), at, std::size(gmStage)));
        if (!sdNow && gpuMeterAlignTest() && gmAInit()) veyra::log::info("pushcore", std::format("TEST ONLY GPU meter align: the double align set is ready (RC {} RF {}); the GPU vs CPU meter align gate (P516..P518) runs on the first N triplets",
            pushmpc::grainmeter::ref::fe::kMeterRC, pushmpc::grainmeter::ref::fe::kMeterRF));
    }
    GmStage* g = nullptr;
    if (slot == 0) {
        for (auto& c : gmStage) if (c.state == 0) { g = &c; break; }
        if (!g) { ++gmSkipped;   // P537 TEST ONLY: this path was silent (only the counter)
            std::string ss; for (const auto& c : gmStage) ss += std::format(" {}:{}/{}", c.state, c.shot, c.triplet);
            veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {} skipped (no free capture staging; state/shot/triplet:{}) at submit {}, {} skipped", gmShot, t, ss, gmSubmits, gmSkipped));
            gmEndState(gmShot, t, "skipped-no-staging");
            return; }
        g->state = 1; g->shot = gmShot; g->triplet = t; g->misses = 0; g->flows.reset(); g->t0 = gmShotT0;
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
        if (g->dtex) imm->CopySubresourceRegion(g->dtex.Get(), 0, UINT((j % gm::kGrid) * gm::kTile), UINT(slot * 2048 + (j / gm::kGrid) * gm::kTile), 0, src, srcSub, &box);   // P515 TEST ONLY
    }
    g->lastCopy = gmSubmits;
    if (slot == gm::kSlots - 1) {   // P516/P517 TEST ONLY: the GPU vs CPU meter align gate (first N triplets); P520: with FLOWS=1 and no TILES only the feed
        g->state = 2;
        if (gpuMeterAlignTest() && g->dsrv) { const bool feed = gpuMeterFlowsFeed();
            if (gmADone < gmATriplets() && (!feed || gmATilesSet())) gmADrive(*g); else if (feed) gmAFeed(*g); }
    }
}
const std::vector<int>& GrainStage::gmATiles() { static const std::vector<int> v = [] { std::vector<int> r; const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TILES");
    if (!e || !*e) { r.push_back(kGmATile); return r; }
    if (std::string(e) == "all") { for (int j = 0; j < pushmpc::grainmeter::kGrid * pushmpc::grainmeter::kGrid; ++j) r.push_back(j); return r; }
    for (const char* p = e; *p;) { char* q = nullptr; const long v2 = std::strtol(p, &q, 10); if (q == p) { ++p; continue; }
        if (v2 >= 0 && v2 < pushmpc::grainmeter::kGrid * pushmpc::grainmeter::kGrid) r.push_back(int(v2)); p = q; }
    if (r.empty()) r.push_back(kGmATile); return r; }(); return v; }
void GrainStage::gmADrive(GmStage& st) {
    namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe;
    static_assert(kGm2C == gm::kTile, "the chain's crop size is the meter tile");
    ++gmADone;
    if (!gmAInit() || !st.dsrv || !st.tex) return;
    const uint32_t C = kGm2C;
    static const std::string dump = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_DUMP"); return e ? std::string(e) : std::string(); }();
    // the CPU side: the three tiles converted as Worker::Convert, then the meter's own phasecorr + align
    D3D11_MAPPED_SUBRESOURCE m{};
    if (const HRESULT hr = imm->Map(st.tex.Get(), 0, D3D11_MAP_READ, 0, &m); FAILED(hr)) {
        veyra::log::warn("pushcore", std::format("TEST ONLY GPU meter align: staging Map failed 0x{:08x}, no gate", uint32_t(hr))); return; }
    const bool nv = gmFormat == DXGI_FORMAT_NV12; const size_t bpp = nv ? 1 : 2;
    const std::vector<int>& tiles = gmATiles(); std::vector<std::array<fe::Img, kTriplet>> ims(tiles.size());
    for (size_t ti = 0; ti < tiles.size(); ++ti) for (int s = 0; s < gm::kSlots; ++s) {
        const int j = tiles[ti]; fe::Img& o = ims[ti][s]; o.H = o.W = gm::kTile; o.v.resize(size_t(gm::kTile) * gm::kTile);
        const size_t y0 = size_t(s) * 2048 + size_t(j / gm::kGrid) * gm::kTile, x0 = size_t(j % gm::kGrid) * gm::kTile * bpp;
        for (int y = 0; y < gm::kTile; ++y) { const uint8_t* p = static_cast<const uint8_t*>(m.pData) + (y0 + y) * m.RowPitch + x0; float* q = o.v.data() + size_t(y) * gm::kTile;
            for (int x = 0; x < gm::kTile; ++x) { if (nv) q[x] = float(uint32_t(p[x]) << 2); else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); q[x] = float(u >> 6); } } }
    }
    imm->Unmap(st.tex.Get(), 0);
    if (nv) { veyra::log::info("pushcore", "TEST ONLY GPU meter align: NV12 capture, the GA_NV12 set is not built yet, no gate"); return; }
    ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
    imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, kSrvSlots, oldSrv); imm->CSGetUnorderedAccessViews(0, 8, oldUav);
    D3D11_TEXTURE2D_DESC sd{}; sd.Width = C; sd.Height = C; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_R32G32_FLOAT; sd.SampleDesc = {1, 0};
    sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> rb; bool ok = SUCCEEDED(d11->CreateTexture2D(&sd, nullptr, &rb));
    std::shared_ptr<gm::TripFlows> feedFl; if (gpuMeterFlowsFeed() && tiles.size() == size_t(gm::kTiles)) feedFl = std::make_shared<gm::TripFlows>(gm::kTiles);   // P520
    for (size_t ti = 0; ti < tiles.size() && ok; ++ti) {
    const int j = tiles[ti]; const std::array<fe::Img, kTriplet>& im = ims[ti];
    int seed[2][2] = {}; double gap[2] = {}; std::vector<float> cpu; cpu.reserve(size_t(4) * C * C); std::vector<double> es[2];
    using clk = std::chrono::steady_clock; auto ms = [](clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };   // P518: per-tile wall clock (info)
    const auto tC0 = clk::now();
    for (int k = 0; k < 2; ++k) {   // frontUnit's order: neighbour 0 = slot 0, neighbour 1 = slot 2
        const fe::Img& N = im[k == 0 ? 0 : 2]; const auto s = fe::phasecorr(im[1], N, &gap[k]); seed[k][0] = s.first; seed[k][1] = s.second;
        std::vector<fe::Rec> rec; const auto f = fe::align(im[1], N, s.first, s.second, fe::kMeterRC, fe::kMeterRF, rec, &es[k]);
        for (size_t i = 0; i < f.first.size(); ++i) { cpu.push_back(f.first[i]); cpu.push_back(f.second[i]); }
    }
    const auto tC1 = clk::now();
    // the GPU side: gm2Chain on gmA from the DEFAULT copy, origin = the tile in each slot; CS state saved / restored as gm2Run
    ID3D11ShaderResourceView* const src[3] = {st.dsrv.Get(), st.dsrv.Get(), st.dsrv.Get()};
    const unsigned ty = unsigned((j / gm::kGrid) * gm::kTile), tx = unsigned((j % gm::kGrid) * gm::kTile);
    const unsigned oy[3] = {2048 + ty, ty, 2 * 2048 + ty}, ox[3] = {tx, tx, tx};   // crop 0 = centre (slot 1), 1 = slot 0, 2 = slot 2
    bool nullSeed = false;   // P518: true = gm2Chain's GPU-seed path (seed = nullptr: ci2 / px2 read Sd from the seed stage)
    auto chain = [&](Gm2State& gs, int rf, std::vector<float>& out) {
        Gm2Tex* fl[2] = {}; gs.next = 0; gm2Chain(gs, src, oy, ox, nullptr, nullSeed ? nullptr : seed, rf, fl);
        out.clear(); out.reserve(size_t(4) * C * C);
        for (int n = 0; n < 2 && ok && !gs.broken; ++n) { imm->CopyResource(rb.Get(), fl[n]->t.Get()); D3D11_MAPPED_SUBRESOURCE mp{};
            if (FAILED(imm->Map(rb.Get(), 0, D3D11_MAP_READ, 0, &mp))) { ok = false; break; }
            for (uint32_t y = 0; y < C; ++y) { const float* r = reinterpret_cast<const float*>(static_cast<const uint8_t*>(mp.pData) + size_t(y) * mp.RowPitch); out.insert(out.end(), r, r + 2 * C); }
            imm->Unmap(rb.Get(), 0); }
    };
    const auto tG0 = clk::now();
    std::vector<float> gpu, gpu4, gpuF; if (ok) chain(gmA, fe::kMeterRF, gpu); const size_t k0 = gmA.next; const auto tG1 = clk::now(); if (ok) chain(gmA, 4, gpu4);
    // P518: the GPU seed on gmA (codes from dsrv at the tile origin -> GaQuarterMean -> the double phasecorr kernels -> Sd), read back and
    // compared with fe::phasecorr; its textures come from gmA's pool after the chain's (k0), so the pool order stays the same every tile
    int gsd[2][2] = {}; double ggp[2] = {}; bool gOk = false; std::vector<float> gpuN; double tS = 0, tN = 0;
    if (ok && gmA.pcGpu && !gmA.broken) {
        namespace gq = pushmpc::grainmerge; const auto tS0 = clk::now(); const UINT n = C / 4; gmA.next = k0;
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        Gm2Tex* qm[3] = {};
        for (int k = 0; k < kTriplet; ++k) {
            gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.OY = oy[k]; c.OX = ox[k]; Gm2Tex& o = gm2Mk(gmA, C, C, DXGI_FORMAT_R32_FLOAT);
            imm->UpdateSubresource(gmA.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(gmA.ci.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbA.GetAddressOf());
            { ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, src[k]}; ID3D11UnorderedAccessView* uv[1] = {o.u.Get()};
              imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch(Groups(C), Groups(C), 1);
              ++gmPD; ++gmPU; gmPG += uint64_t(Groups(C)) * (Groups(C));
              imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
            gq::AlignConsts cq = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(gmA, C / 4, C / 4, DXGI_FORMAT_R32_FLOAT);
            imm->UpdateSubresource(gmA.cbA.Get(), 0, nullptr, &cq, 0, 0); imm->CSSetShader(gmA.qm.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbA.GetAddressOf());
            { ID3D11ShaderResourceView* sv[1] = {o.s.Get()}; ID3D11UnorderedAccessView* uv[1] = {m.u.Get()};
              imm->CSSetShaderResources(0, 1, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch(Groups(C / 4), Groups(C / 4), 1);
              ++gmPD; ++gmPU; gmPG += uint64_t(Groups(C / 4)) * (Groups(C / 4));
              imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
            qm[k] = &m;
        }
        auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
            const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gmA.cbP.Get(), 0, nullptr, cb, 0, 0);
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); };
        for (int k = 0; k < 2; ++k) {   // as gm2Run: a = the centre means, b = the neighbour's (k = 0: slot 0, k = 1: slot 2)
            ID3D11ShaderResourceView* sv[4] = {qm[0]->s.Get(), qm[1 + k]->s.Get(), gmA.winS.Get(), gmA.twS.Get()};
            ID3D11UnorderedAccessView* uv[3] = {gmA.pcBU.Get(), gmA.pcMnU.Get(), gmA.sdU[k].Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kPassUavs, uv, nullptr);
            pc(gmA.pcMean.Get(), 0, 0, 0, 2, 1); pc(gmA.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
            pc(gmA.pcFft.Get(), 0, 0, 0, n, 2); pc(gmA.pcFft.Get(), 0, 1, 0, n, 2);
            pc(gmA.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
            pc(gmA.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gmA.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
            pc(gmA.pcArg.Get(), 0, 0, 0, 1, 1);
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, kPassUavs, nuu, nullptr);
            imm->CopyResource(gmA.sdSt[k].Get(), gmA.sdB[k].Get());
        }
        gOk = true; for (int k = 0; k < 2 && gOk; ++k) { D3D11_MAPPED_SUBRESOURCE mp{};
            if (FAILED(imm->Map(gmA.sdSt[k].Get(), 0, D3D11_MAP_READ, 0, &mp))) { gOk = false; break; }
            uint32_t u[4]; std::memcpy(u, mp.pData, 16); imm->Unmap(gmA.sdSt[k].Get(), 0); gsd[k][0] = int(u[0]); gsd[k][1] = int(u[1]); std::memcpy(&ggp[k], &u[2], 8); }
        const auto tS1 = clk::now(); tS = ms(tS0, tS1);
        if (gOk) { nullSeed = true; chain(gmA, fe::kMeterRF, gpuN); nullSeed = false; }   // the null-seed path: ci2 / px2 read Sd (t4)
        tN = ms(tS1, clk::now());
        if (feedFl && gOk && ok && !gmA.broken && gpuN.size() == size_t(4) * C * C) gmAFlowsOf(gpuN, gsd, ggp, (*feedFl)[size_t(j)]);   // P520: the worker's GPU flows
    }
    if (ok && !gmF.init && !gmF.broken) { gmF.meter = true; gmF.alignDbl = false; gm2Init(gmF); }
    if (ok && gmF.init && !gmF.broken) chain(gmF, fe::kMeterRF, gpuF);
    if (!ok || gmA.broken || gpu.size() != cpu.size() || gpu4.size() != cpu.size()) { veyra::log::warn("pushcore", std::format("TEST ONLY GPU meter align: tile {}: the GPU run or its read-back failed, no gate", j)); ok = false; break; }
    auto ndiff = [&](const std::vector<float>& a) { size_t n = 0; for (size_t i = 0; i < a.size(); ++i) n += std::memcmp(&a[i], &cpu[i], 4) != 0; return n; };
    size_t moved = 0; for (size_t i = 0; i < gpu.size(); ++i) moved += gpu[i] != float(seed[(i / 2) / (size_t(C) * C)][i % 2]);
    const bool sdEq = gsd[0][0] == seed[0][0] && gsd[0][1] == seed[0][1] && gsd[1][0] == seed[1][0] && gsd[1][1] == seed[1][1];
    const std::string sdl = !gOk ? std::string("GPU seed: n/a") : std::format("GPU seed slot 0 {} {} slot 2 {} {}: {} (gap bits {}); null-seed (GPU seed) chain vs CPU align: {} differ",
        gsd[0][0], gsd[0][1], gsd[1][0], gsd[1][1], sdEq ? "EQUAL" : "DIFFER",
        std::memcmp(ggp, gap, sizeof gap) == 0 ? std::string("equal") : std::format("differ: GPU {} {} CPU {} {}", ggp[0], ggp[1], gap[0], gap[1]),
        gpuN.size() == cpu.size() ? std::format("{}", ndiff(gpuN)) : std::string("n/a"));
    std::string edge; for (int k = 0; k < 2; ++k) { edge += k ? " | slot 2:" : " slot 0:"; for (double e : es[k]) edge += std::format(" {:.2f}", e); }
    veyra::log::info("pushcore", std::format("TEST ONLY GPU meter align gate: shot {} triplet {} tile {}: seeds slot 0 {} {} slot 2 {} {}; GPU (double, RF {}) vs CPU align: {} of {} floats differ; "
        "negative control RF 4: {} differ, float kernels: {} differ; values off the seed: {}; CPU search-edge % per level (3..0):{}; {}; ms CPU {:.1f} GPU RF8 chain {:.1f} GPU seed {:.1f} null-seed chain {:.1f}", st.shot, st.triplet, j, seed[0][0], seed[0][1], seed[1][0], seed[1][1],
        fe::kMeterRF, ndiff(gpu), gpu.size(), ndiff(gpu4), gpuF.size() == cpu.size() ? std::format("{}", ndiff(gpuF)) : std::string("n/a"), moved, edge, sdl, ms(tC0, tC1), ms(tG0, tG1), tS, tN));
    if (gOk && gpuN.size() == size_t(4) * C * C) {   // P521 G3m: fe::frontUnit(full) vs fe::frontUnitFlows(GPU seed, null-seed flows, full), every output bitwise
        gm::TileFlows tf; gmAFlowsOf(gpuN, gsd, ggp, tf);   // a separate copy: frontUnitFlows moves its flows out (feedFl stays intact)
        const fe::Unit u0 = fe::frontUnit(im[1], im[0], im[2], true); const fe::Unit u1 = fe::frontUnitFlows(im[1], im[0], im[2], tf.seed, tf.gap, tf.fl, true);
        auto cnt = [](const auto& x, const auto& y) -> size_t { if (x.size() != y.size()) return std::max<size_t>(1, std::max(x.size(), y.size()));
            size_t n = 0; for (size_t i = 0; i < x.size(); ++i) n += std::memcmp(&x[i], &y[i], sizeof x[i]) != 0; return n; };
        auto all = [&](const fe::Unit& x, const fe::Unit& y, std::string* txt) {
            const std::vector<int> sx{x.seed[0][0], x.seed[0][1], x.seed[1][0], x.seed[1][1]}, sy{y.seed[0][0], y.seed[0][1], y.seed[1][0], y.seed[1][1]};
            const std::vector<double> gx{x.pcgap[0], x.pcgap[1]}, gy{y.pcgap[0], y.pcgap[1]};
            const std::pair<const char*, size_t> f[] = {{"seed", cnt(sx, sy)}, {"gap", cnt(gx, gy)}, {"fb", cnt(x.fb, y.fb)}, {"em", cnt(x.em, y.em)}, {"fm", cnt(x.fm, y.fm)},
                {"pb", cnt(x.pb, y.pb)}, {"ge", cnt(x.ge, y.ge)}, {"lvl", cnt(x.lvl, y.lvl)}, {"S", cnt(x.S, y.S)}, {"Avg", cnt(x.Avg.v, y.Avg.v)}, {"W0", cnt(x.W[0].v, y.W[0].v)},
                {"W1", cnt(x.W[1].v, y.W[1].v)}, {"hpG", cnt(x.hpG.v, y.hpG.v)}, {"fl", cnt(x.fl[0][0], y.fl[0][0]) + cnt(x.fl[0][1], y.fl[0][1]) + cnt(x.fl[1][0], y.fl[1][0]) + cnt(x.fl[1][1], y.fl[1][1])}};
            size_t n = 0; for (const auto& [nm, c] : f) { n += c; if (txt) *txt += std::format(" {} {}", nm, c); } return n; };
        std::string txt; const size_t nd = all(u0, u1, &txt);
        fe::Unit pert = u0; size_t np = 0; if (!pert.W[0].v.empty()) { uint32_t b; std::memcpy(&b, &pert.W[0].v[777], 4); b ^= 1u; std::memcpy(&pert.W[0].v[777], &b, 4); np = all(u0, pert, nullptr); }
        const size_t nid = all(u0, u0, nullptr);
        veyra::log::info("pushcore", std::format("TEST ONLY GPU meter align G3m: shot {} triplet {} tile {}: frontUnit (CPU, full) vs frontUnitFlows (GPU seed, null-seed flows, full): {} differ "
            "(per field:{}); sizes fb {} em {} S {} hpG {}; self-test identity {} differ, perturbed copy (1 bit of W0) {} differ", st.shot, st.triplet, j, nd, txt, u0.fb.size(), u0.em.size(), u0.S.size(), u0.hpG.v.size(), nid, np));
    }
    const std::string base = gmATilesSet() ? dump + std::format(".s{}.p{}.t{}", st.shot, st.triplet, j) : dump;
    if (!dump.empty()) for (const auto& [ext, v] : {std::pair<const char*, const std::vector<float>*>{".gpu", &gpu}, {".cpu", &cpu}, {".gpu4", &gpu4}, {".gpuf", &gpuF}, {".gpun", &gpuN}}) {
        if (FILE* f = std::fopen((base + ext).c_str(), "wb")) { std::fwrite(v->data(), 4, v->size(), f); std::fclose(f); } }
    }   // tiles
    if (feedFl) { int n = 0; for (const auto& f : *feedFl) n += f.ok; st.flows = feedFl;
        veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: {} of {} tiles' flows (GPU seed + null-seed chain, from the gate) go to the worker", st.shot, st.triplet, n, gm::kTiles)); }
    imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, kSrvSlots, oldSrv); imm->CSSetUnorderedAccessViews(0, 8, oldUav, nullptr);
    for (auto* v : oldSrv) if (v) v->Release();
    for (auto* v : oldUav) if (v) v->Release();
}
// P520: a chain read-back (fy, fx per pixel, neighbour slot 0 then slot 2, C x C each) + the GPU seeds -> the worker's per-tile flows
void GrainStage::gmAFlowsOf(const std::vector<float>& v, const int sd[2][2], const double gp[2], pushmpc::grainmeter::TileFlows& o) {
    const size_t n = v.size() / 4;
    for (int k = 0; k < 2; ++k) { o.seed[k][0] = sd[k][0]; o.seed[k][1] = sd[k][1]; o.gap[k] = gp[k]; o.fl[k][0].resize(n); o.fl[k][1].resize(n);
        const float* p = v.data() + size_t(k) * 2 * n; for (size_t i = 0; i < n; ++i) { o.fl[k][0][i] = p[2 * i]; o.fl[k][1][i] = p[2 * i + 1]; } }
    o.ok = true;
}
void GrainStage::gmAFeedFree(GmAFeedEnt& e) {
    if (e.th.joinable()) e.th.join();
    if (e.state >= 2 && e.fl) imm->Unmap(e.fl.Get(), 0);
    e.state = 0; e.stage = -1; e.triplet = -1; e.out.reset(); e.done.store(0); e.misses = 0;
}
const std::vector<int>& GrainStage::gmAFeedDrop() { static const std::vector<int> r = [] { std::vector<int> r; const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS_DROP");
        for (const char* p = e ? e : ""; *p;) { char* q = nullptr; const long v2 = std::strtol(p, &q, 10); if (q == p) { ++p; continue; } r.push_back(int(v2)); p = q; } return r; }(); return r; }
std::string GrainStage::gmPNm(int g) { static constexpr const char* kk[6] = {"me (1 group)", "ca (candidates)", "warp", "block sums", "pick", "md"};
    static constexpr const char* m2[8] = {"m2 crop copies + seed codes + quarter means", "m2 phasecorr seed (GPU)", "m2 warp (2 neighbours)", "m2 merge pass 0", "m2 merge pass 1", "m2 merge pass 2", "m2 merge pass 3", "m2 end"};
    return g < kMarks ? std::string(kGmPName[g]) : g < kGmPN ? std::format("L{} {}", (g - kMarks) / kLevelSteps, kk[(g - kMarks) % kLevelSteps]) : std::string(m2[std::clamp(g - kGmPN, 0, kMarkEnd)]); }
void GrainStage::gmPMark(int grp) {
    if (!gmProfE) return; GmAFeedEnt& e = *gmProfE;
    if (e.pn >= e.pq.size()) { D3D11_QUERY_DESC qt{D3D11_QUERY_TIMESTAMP, 0}; ComPtr<ID3D11Query> q; if (FAILED(d11->CreateQuery(&qt, &q))) { gmProfE = nullptr; e.pn = 0; return; }
        e.pq.push_back(q); e.pg.push_back(0); e.pc.push_back({}); }
    imm->End(e.pq[e.pn].Get()); e.pg[e.pn] = grp; e.pc[e.pn] = {gmPD, gmPCp, gmPU, gmPG}; ++e.pn;
}
void GrainStage::gmAFeed(GmStage& st) {
    namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe; namespace gq = pushmpc::grainmerge;
    if (gmFormat != DXGI_FORMAT_P010 && mcTiles() && !mcTNv12Logged) { mcTNv12Logged = true; veyra::log::info("pushcore", "TEST ONLY meter (c) tile-local (P790g): off on NV12 (no GPU feed there); meter (a) stays on the CPU"); }
    if (gmFormat != DXGI_FORMAT_P010 || !gmAInit() || !st.dsrv || !gmA.pcGpu || gmA.broken) return;   // NV12: the GA_NV12 set is not built yet
    // P521 TEST ONLY controls (read once, default off): PUSHMPC_TEST_GPU_METER_FLOWS_WRONG=rf4 (the feed chain at RF 4) | zero (flows 0, seeds kept);
    // PUSHMPC_TEST_GPU_METER_FLOWS_DROP=<tile list> (those tiles get no flows: the worker's CPU fallback). P532: applied at the unpack (rf4 at the record).
    const int wrong = gmAFeedWrong();
    // P541 TEST ONLY: PUSHMPC_TEST_GPU_METER_FLOAT=1 (every triplet) | alt (odd triplets): the chain on the P517 float-kernel control set gmF
    // (the align set without GA_DOUBLE; phasecorr seed kernels unchanged), decision data only; unset = gmA (double), unchanged
    const int fm = gmAFeedFloat(); const bool flt = fm == 1 || (fm == 2 && (st.triplet & 1));
    if (flt && !gmF.init && !gmF.broken) { gmF.meter = true; gmF.alignDbl = false; gm2Init(gmF); }
    if (flt && (!gmF.init || gmF.broken || !gmF.pcGpu)) { veyra::log::info("pushcore", "TEST ONLY GPU meter flows: CONTROL float set not available, no GPU flows"); return; }
    Gm2State& G = flt ? gmF : gmA; size_t& K0 = flt ? gmFK0 : gmAK0;
    const auto t0 = Clock::now(); const uint32_t C = kGm2C;
    int ei = -1; for (int i = 0; i < kGmAFeedRing; ++i) if (gmAF[i].state == 0) { ei = i; break; }
    if (ei < 0) { veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: no free feed ring entry, no GPU flows (the worker's CPU path)", st.shot, st.triplet)); return; }
    GmAFeedEnt& e = gmAF[ei];
    bool ok = true;
    if (!e.fl) { D3D11_TEXTURE2D_DESC sd{}; sd.Width = C * 2 * gm::kGrid; sd.Height = C * gm::kGrid; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_R32G32_FLOAT; sd.SampleDesc = {1, 0};
        sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ok = SUCCEEDED(d11->CreateTexture2D(&sd, nullptr, &e.fl)); }
    if (ok && !e.sd) { D3D11_BUFFER_DESC bd{}; bd.ByteWidth = UINT(16 * 2 * gm::kTiles); bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ok = SUCCEEDED(d11->CreateBuffer(&bd, nullptr, &e.sd)); }
    if (!ok) { e.fl.Reset(); e.sd.Reset(); veyra::log::warn("pushcore", "TEST ONLY GPU meter flows: no feed ring staging, no GPU flows"); return; }
    ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
    imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, kSrvSlots, oldSrv); imm->CSGetUnorderedAccessViews(0, 8, oldUav);
    ID3D11ShaderResourceView* const src[3] = {st.dsrv.Get(), st.dsrv.Get(), st.dsrv.Get()};
    ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
    int nRec = 0;
    bool qRec = false;   // P537 TEST ONLY: timestamp pair around the 16-tile chain (read in gmAFeedPoll with DONOTFLUSH)
    if (!e.qOn) {
        if (!e.qd) { D3D11_QUERY_DESC qdd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt{D3D11_QUERY_TIMESTAMP, 0};
            if (FAILED(d11->CreateQuery(&qdd, &e.qd)) || FAILED(d11->CreateQuery(&qt, &e.q0)) || FAILED(d11->CreateQuery(&qt, &e.q1))) { e.qd.Reset(); e.q0.Reset(); e.q1.Reset(); } }
        if (e.qd) { imm->Begin(e.qd.Get()); imm->End(e.q0.Get()); qRec = true; }
    }
    const bool prof = qRec && gmProfOn(); const int nT = gmProfOn() ? gmProfTiles() : gm::kTiles;   // P545 TEST ONLY
    if (prof) { gmProfE = &e; e.pn = 0; e.pTiles = nT; gmPD = gmPCp = gmPU = gmPG = 0; }
    for (int j = 0; j < nT && !G.broken; ++j) {
        const unsigned ty = unsigned((j / gm::kGrid) * gm::kTile), tx = unsigned((j % gm::kGrid) * gm::kTile);
        const unsigned oy[3] = {2048 + ty, ty, 2 * 2048 + ty}, ox[3] = {tx, tx, tx};   // crop 0 = centre (slot 1), 1 = slot 0, 2 = slot 2
        if (K0 == 0) { gmPMark(kMarkWarmUp); GmAFeedEnt* pe = std::exchange(gmProfE, nullptr);
            const int z[2][2] = {}; Gm2Tex* f0[2] = {}; G.next = 0; gm2Chain(G, src, oy, ox, nullptr, z, fe::kMeterRF, f0); K0 = G.next; gmProfE = pe; }
        gmPMark(0);
        const UINT n = C / 4; G.next = K0; Gm2Tex* qm[3] = {};
        for (int k = 0; k < kTriplet; ++k) {   // as gmADrive (P518): codes at the tile origin -> GaQuarterMean
            gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.OY = oy[k]; c.OX = ox[k]; Gm2Tex& o = gm2Mk(G, C, C, DXGI_FORMAT_R32_FLOAT);
            imm->UpdateSubresource(G.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(G.ci.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbA.GetAddressOf());
            { ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, src[k]}; ID3D11UnorderedAccessView* uv[1] = {o.u.Get()};
              imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch(Groups(C), Groups(C), 1);
              ++gmPD; ++gmPU; gmPG += uint64_t(Groups(C)) * (Groups(C));
              imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
            gq::AlignConsts cq = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(G, C / 4, C / 4, DXGI_FORMAT_R32_FLOAT);
            imm->UpdateSubresource(G.cbA.Get(), 0, nullptr, &cq, 0, 0); imm->CSSetShader(G.qm.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbA.GetAddressOf());
            { ID3D11ShaderResourceView* sv[1] = {o.s.Get()}; ID3D11UnorderedAccessView* uv[1] = {m.u.Get()};
              imm->CSSetShaderResources(0, 1, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch(Groups(C / 4), Groups(C / 4), 1);
              ++gmPD; ++gmPU; gmPG += uint64_t(Groups(C / 4)) * (Groups(C / 4));
              imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
            qm[k] = &m;
        }
        auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
            const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(G.cbP.Get(), 0, nullptr, cb, 0, 0);
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); ++gmPD; ++gmPU; gmPG += uint64_t(gx) * gy; };
        for (int k = 0; k < 2; ++k) {
            gmPMark(1);
            ID3D11ShaderResourceView* sv[4] = {qm[0]->s.Get(), qm[1 + k]->s.Get(), G.winS.Get(), G.twS.Get()};
            ID3D11UnorderedAccessView* uv[3] = {G.pcBU.Get(), G.pcMnU.Get(), G.sdU[k].Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kPassUavs, uv, nullptr);
            pc(G.pcMean.Get(), 0, 0, 0, 2, 1); pc(G.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
            pc(G.pcFft.Get(), 0, 0, 0, n, 2); pc(G.pcFft.Get(), 0, 1, 0, n, 2);
            pc(G.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
            pc(G.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(G.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
            pc(G.pcArg.Get(), 0, 0, 0, 1, 1);
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, kPassUavs, nuu, nullptr);
            gmPMark(2);
            const D3D11_BOX sb{0, 0, 0, 16, 1, 1};   // P532: this tile's seed k into the ring entry (byte offset (2 j + k) x 16), no Map
            imm->CopySubresourceRegion(e.sd.Get(), 0, UINT(16 * (2 * j + k)), 0, 0, G.sdB[k].Get(), 0, &sb); ++gmPCp;
        }
        Gm2Tex* f2[2] = {}; G.next = 0; gm2Chain(G, src, oy, ox, nullptr, nullptr, wrong == 1 ? 4 : fe::kMeterRF, f2);   // null seed: ci2 / px2 read Sd (P521: rf4 = the wrong-flows control)
        if (G.broken) break;
        gmPMark(10);
        for (int k = 0; k < 2; ++k) {   // P532: flow k of tile j at x = ((j % 4) * 2 + k) * C, y = (j / 4) * C, no Map
            imm->CopySubresourceRegion(e.fl.Get(), 0, UINT(((j % gm::kGrid) * 2 + k) * C), UINT((j / gm::kGrid) * C), 0, f2[k]->t.Get(), 0, nullptr); ++gmPCp; }
        if (mcTiles() && mcTilesReady())   // P790g TEST ONLY: flow k of tile j into the (c) flow atlas cell ((j % 4) * 512, (j / 4) * 512)
            for (int k = 0; k < 2; ++k) imm->CopySubresourceRegion(mcT.ta[1 + k].t.Get(), 0, UINT((j % gm::kGrid) * C), UINT((j / gm::kGrid) * C), 0, f2[k]->t.Get(), 0, nullptr);
        ++nRec;
    }
    if (mcTiles() && mcT.ok && nRec == gm::kTiles && !G.broken) mcTileRun(st);   // P790g TEST ONLY: warps + (c) passes on the atlas (binds its own CS state)
    if (prof) { gmPMark(kMarkChainEnd); gmProfE = nullptr; }
    if (qRec) { imm->End(e.q1.Get()); imm->End(e.qd.Get()); e.qOn = true; e.qShot = st.shot; e.qTriplet = st.triplet; e.qFloat = flt; }
    gmTsWatch = kWatchCalls; gmTsRec = gmSubmits;   // P537 TEST ONLY: time this submit() call and the next 4
    imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, kSrvSlots, oldSrv); imm->CSSetUnorderedAccessViews(0, 8, oldUav, nullptr);
    for (auto* v : oldSrv) if (v) v->Release();
    for (auto* v : oldUav) if (v) v->Release();
    if (nRec != gm::kTiles) { veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: {} after {} tile(s), no GPU flows", st.shot, st.triplet,
        nT < gm::kTiles ? "PROFILE tile limit (CONTROL)" : "GPU chain broken", nRec)); return; }
    e.state = 1; e.shot = st.shot; e.triplet = st.triplet; e.stage = int(&st - gmStage); e.rec = gmSubmits; e.mapAt = 0; e.misses = 0; e.mapMs = 0; e.nOk = 0; e.out.reset(); e.done.store(0);
    e.recMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    st.feedEnt = ei; st.flows.reset();
    std::string ctl = wrong == 1 ? "; CONTROL wrong flows rf4" : wrong == 2 ? "; CONTROL wrong flows zero" : "";
    if (fm) ctl += flt ? "; CONTROL float chain" : "; double chain (float control alt)";
    if (!gmAFeedDrop().empty()) { ctl += "; CONTROL dropped tiles"; for (int t : gmAFeedDrop()) ctl += std::format(" {}", t); }
    veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: 16 tiles recorded into feed ring entry {} at submit {} (never-wait, ring of {}); submit-thread record {:.3f} ms{}",
        st.shot, st.triplet, ei, gmSubmits, kGmAFeedRing, e.recMs, ctl));
}
// P532 TEST ONLY: the feed ring's never-wait maps (called each submit before the capture read-backs; gmShot = the current shot)
void GrainStage::gmAFeedPoll(uint64_t gmShot) {
    namespace gm = pushmpc::grainmeter;
    for (int i = 0; i < kGmAFeedRing; ++i) {
        GmAFeedEnt& e = gmAF[i];
        if (e.qOn) {   // P537 TEST ONLY: the feed chain's GPU time, never-wait
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{}; UINT64 a = 0, b = 0;
            if (imm->GetData(e.qd.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                imm->GetData(e.q0.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && imm->GetData(e.q1.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
                e.qOn = false;
                veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed chain GPU time {:.3f} ms ({}; freq {}), read at submit {}; chain {}",
                    e.qShot, e.qTriplet, (dj.Frequency && b >= a) ? double(b - a) * 1000.0 / double(dj.Frequency) : -1.0, dj.Disjoint ? "DISJOINT, invalid" : "valid", dj.Frequency, gmSubmits, e.qFloat ? "float" : "double"));
                if (e.pn >= 2 && dj.Frequency) {   // P545 TEST ONLY: per-pass profile (intervals between marks, attributed to the earlier mark's group)
                    std::vector<UINT64> ts(e.pn); bool ok = true;
                    for (size_t i = 0; i < e.pn && ok; ++i) ok = imm->GetData(e.pq[i].Get(), &ts[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
                    if (ok) {
                        double ms[kGmPN] = {}; uint64_t cnt[kGmPN][4] = {}; int nm[kGmPN] = {}; double tot = 0;
                        for (size_t i = 0; i + 1 < e.pn; ++i) { const int gI = std::clamp(e.pg[i], 0, kGmPN - 1); const double d = ts[i + 1] >= ts[i] ? double(ts[i + 1] - ts[i]) * 1000.0 / double(dj.Frequency) : 0.0;
                            ms[gI] += d; tot += d; ++nm[gI]; for (int c = 0; c < 4; ++c) cnt[gI][c] += e.pc[i + 1][c] - e.pc[i][c]; }
                        const double head = ts[0] >= a ? double(ts[0] - a) * 1000.0 / double(dj.Frequency) : 0.0, tail = b >= ts[e.pn - 1] ? double(b - ts[e.pn - 1]) * 1000.0 / double(dj.Frequency) : 0.0;
                        for (int gI = 0; gI < kGmPN; ++gI) if (nm[gI] && gI != kMarkChainEnd)
                            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter profile: shot {} triplet {} chain {} tiles {}: group {} | {} | GPU {:.3f} ms | share {:.1f} % | dispatches {} | copies+clears {} | cb updates {} | thread groups {} | intervals {}",
                                e.qShot, e.qTriplet, e.qFloat ? "float" : "double", e.pTiles, gI, gmPNm(gI), ms[gI], tot > 0 ? 100.0 * ms[gI] / tot : 0.0, cnt[gI][0], cnt[gI][1], cnt[gI][2], cnt[gI][3], nm[gI]));
                        veyra::log::info("pushcore", std::format("TEST ONLY GPU meter profile: shot {} triplet {} chain {} tiles {}: SUM {:.3f} ms over {} marks; head {:.3f} ms, tail {:.3f} ms; chain {:.3f} ms",
                            e.qShot, e.qTriplet, e.qFloat ? "float" : "double", e.pTiles, tot, e.pn, head, tail, b >= a ? double(b - a) * 1000.0 / double(dj.Frequency) : -1.0));
                    } else veyra::log::info("pushcore", std::format("TEST ONLY GPU meter profile: shot {} triplet {}: marks not ready with the pair, no profile", e.qShot, e.qTriplet));
                }
                e.pn = 0;
            }
        }
        if (e.state == 0) continue;
        GmStage* st = (e.stage >= 0 && e.stage < int(std::size(gmStage))) ? &gmStage[e.stage] : nullptr;
        if (!st || st->feedEnt != i || st->state != 2 || st->shot != e.shot || st->triplet != e.triplet) {   // its staging was dropped or reused
            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed ring entry {} freed (its staging is gone)", e.shot, e.triplet, i));
            if (st && st->feedEnt == i) st->feedEnt = -1;
            gmAFeedFree(e); continue;
        }
        if (e.state == 1 && e.shot != gmShot) {   // the shot ended before the map succeeded: never feed its flows (or its triplet) into a later shot
            ++gmAFDropped;
            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {} DROPPED: the shot ended (now shot {}) before its flows were read back ({} submit(s) after the record, {} not ready); {} dropped",
                e.shot, e.triplet, gmShot, gmSubmits - e.rec, e.misses, gmAFDropped));
            gmEndState(e.shot, e.triplet, "dropped-shot-ended");
            st->feedEnt = -1; st->state = 0; st->flows.reset(); gmAFeedFree(e); continue;
        }
        if (e.state == 1 && gmSubmits >= e.rec + gmReleaseN()) {   // P541 TEST ONLY: its map never succeeded: free the entry, the staging goes on (CPU path)
            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed ring entry {} released after {} submit(s) ({} not ready, N {}); the staging goes on without GPU flows",
                e.shot, e.triplet, i, gmSubmits - e.rec, e.misses, gmReleaseN()));
            st->feedEnt = -1; st->flows.reset(); gmAFeedFree(e); continue;
        }
        if (e.state == 2 && gmSubmits >= e.rec + gmReleaseN() && gmSubmits == e.rec + gmReleaseN())   // P541 TEST ONLY: one waiting line (the unpack always finishes)
            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed ring entry {} still unpacking {} submit(s) after the record", e.shot, e.triplet, i, gmSubmits - e.rec));
        if (e.state == 1) {
            if (gmSubmits <= e.rec) continue;
            const auto t0 = Clock::now();
            D3D11_MAPPED_SUBRESOURCE mf{}, ms{};
            HRESULT hr = imm->Map(e.fl.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mf);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { ++e.misses; e.mapMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); continue; }
            if (SUCCEEDED(hr)) {
                const HRESULT h2 = imm->Map(e.sd.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &ms);
                if (h2 == DXGI_ERROR_WAS_STILL_DRAWING) { imm->Unmap(e.fl.Get(), 0); ++e.misses; e.mapMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); continue; }
                if (FAILED(h2)) { imm->Unmap(e.fl.Get(), 0); hr = h2; }
            }
            if (FAILED(hr)) {
                veyra::log::warn("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed Map failed 0x{:08x}, no GPU flows (the worker's CPU path)", e.shot, e.triplet, uint32_t(hr)));
                st->feedEnt = -1; e.state = 0; gmAFeedFree(e); continue;
            }
            std::array<uint32_t, 4 * 2 * gm::kTiles> seeds{}; std::memcpy(seeds.data(), ms.pData, sizeof(seeds)); imm->Unmap(e.sd.Get(), 0);
            e.state = 2; e.mapAt = gmSubmits; e.done.store(0);
            const uint8_t* base = static_cast<const uint8_t*>(mf.pData); const size_t pitch = mf.RowPitch; const int wrong = gmAFeedWrong(); const std::vector<int> drop = gmAFeedDrop();
            GmAFeedEnt* ep = &e;
            e.th = std::thread([ep, base, pitch, seeds, wrong, drop] {   // the unpack, off the submit thread (the entry stays mapped until it is done)
                const uint32_t C = kGm2C; auto fl = std::make_shared<gm::TripFlows>(gm::kTiles); int nOk = 0;
                std::vector<float> v; v.reserve(size_t(4) * C * C);
                for (int j = 0; j < gm::kTiles; ++j) {
                    int gsd[2][2] = {}; double ggp[2] = {};
                    for (int k = 0; k < 2; ++k) { const uint32_t* u = seeds.data() + 4 * (2 * j + k); gsd[k][0] = int(u[0]); gsd[k][1] = int(u[1]); std::memcpy(&ggp[k], &u[2], 8); }
                    v.clear();
                    for (int k = 0; k < 2; ++k) { const size_t x0 = size_t((j % gm::kGrid) * 2 + k) * C * 8, y0 = size_t(j / gm::kGrid) * C;
                        for (uint32_t y = 0; y < C; ++y) { const float* r = reinterpret_cast<const float*>(base + (y0 + y) * pitch + x0); v.insert(v.end(), r, r + 2 * C); } }
                    if (wrong == 2) std::fill(v.begin(), v.end(), 0.0f);   // P521 TEST ONLY: the zero-flows control (seeds kept)
                    if (std::find(drop.begin(), drop.end(), j) != drop.end()) continue;   // P521 TEST ONLY: this tile falls back to the CPU in the worker
                    gmAFlowsOf(v, gsd, ggp, (*fl)[size_t(j)]); ++nOk;
                }
                ep->out = fl; ep->nOk = nOk; ep->done.store(1, std::memory_order_release);
            });
            e.mapMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            continue;   // attached at a later submit, when the unpack is done
        }
        if (e.state == 2 && e.done.load(std::memory_order_acquire)) {
            const auto t0 = Clock::now();
            e.th.join(); imm->Unmap(e.fl.Get(), 0); e.state = kFeedUnpacked;
            st->flows = std::move(e.out); st->feedEnt = -1;
            const double attMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: {} of {} tiles' flows (GPU seed + null-seed chain, feed only) go to the worker; "
                "mapped {} submit(s) after the record ({} not ready), attached {} submit(s) after the record (unpacked off the submit thread); "
                "submit-thread time in the feed {:.3f} ms (record {:.3f} + map {:.3f} + attach {:.3f})",
                e.shot, e.triplet, e.nOk, gm::kTiles, e.mapAt - e.rec, e.misses, gmSubmits - e.rec, e.recMs + e.mapMs + attMs, e.recMs, e.mapMs, attMs));
            e.state = 0; gmAFeedFree(e);
        }
    }
}
// P728g TEST ONLY: deliver ring slots oldest first; block = false: DO_NOT_WAIT (a slot still drawing stops the walk), true: close-time blocking map
int GrainStage::mcPoll(McState& mc, bool block) {   // P790g: the instance is a parameter (mc = frame-wide, mcT = tile-local); logic unchanged
    namespace gm = pushmpc::grainmeter; int n = 0;
    if (!mc.ok) return 0;
    for (;;) {
        int s = -1; for (int i = 0; i < 4; ++i) if (mc.busy[i] && (s < 0 || mc.rf[i] < mc.rf[s])) s = i;
        if (s < 0) break;
        D3D11_MAPPED_SUBRESOURCE m{}; const HRESULT hr = imm->Map(mc.ring[s].Get(), 0, D3D11_MAP_READ, block ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) break;
        mc.busy[s] = false; if (FAILED(hr)) { ++mc.miss; continue; }
        gm::McDerive(static_cast<const double*>(m.pData), *mc.dv); imm->Unmap(mc.ring[s].Get(), 0); ++mc.got; ++n;
        std::string fate = "not fed (dump frame, no triplet)";
        if (mc.rt[s] >= 0 && mc.rs[s] < mc.lastShot) { ++mc.dropped; fate = std::format("dropped (shot {} older than shot {})", mc.rs[s], mc.lastShot); }
        else if (mc.rt[s] >= 0 && mc.wk) {
            std::vector<gm::ref::Block> b; b.reserve(size_t(mc.dv->nflat));
            for (int i = 0; i < kMcBlocks; ++i) if (mc.dv->flat[i]) b.push_back({mc.dv->pb[i], mc.dv->fm[i], mc.dv->ge[i], mc.dv->lvl[i], int64_t(gm::kCentre[mc.rt[s]]), int64_t(i / kMcTileBlocks)});
            if (mc.wk->SubmitBlocks(mc.rs[s], mc.rt[s], std::move(b), mc.rt0[s])) { ++mc.fed; mc.lastShot = mc.rs[s]; fate = std::format("fed shot {} triplet {}", mc.rs[s], mc.rt[s]); }
            else { ++mc.refused; fate = "refused (worker full)"; }
        }
        veyra::log::info("pushcore", std::format("TEST ONLY meter (c) host derivation (P723g): frame {} flat {} fnv {:08x}; delivered {} misses {}; P728g {} {}; fed {} dropped {} refused {}",
            mc.rf[s], mc.dv->nflat, gm::McFnv(*mc.dv), mc.got, mc.miss, block ? "close drain" : "ring", fate, mc.fed, mc.dropped, mc.refused));
    }
    return n;
}
// P790g: mcRun split into mcInit (kernels, buffers, textures of one instance; once per size) + the passes; the tile instance mcT also gets
// McWarpT / McGcT and its 5 atlases. Returns the instance's ok.
bool GrainStage::mcInit(McState& mc, uint32_t W, uint32_t H) {
    namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
    if (!mc.tried || mc.w != W || mc.h != H) {
        mc = McState{}; mc.tried = true; mc.w = W; mc.h = H;
        D3D11_FEATURE_DATA_DOUBLES fdd{};
        if (FAILED(d11->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) || !fdd.DoublePrecisionFloatShaderOps) {
            if (!mcNoDoublesLogged) veyra::log::info("pushcore", "TEST ONLY meter (c): this GPU has no double-precision shader support, so meter (c) stays off and the grain levels keep coming from meter (a)");
            mcNoDoublesLogged = true; return false; }
        const bool nv = gmm.nv12, tl = &mc == &mcT; HRESULT hr = S_OK;   // P790g TEST ONLY: tl = the tile-local instance, with its own kernels
        std::vector<pushmpc::shaders::Want> l{{&mc.avg, nv ? &sh::McAvg_NV12 : &sh::McAvg}, {&mc.gh, &sh::McGH}, {&mc.gv, &sh::McGV}, {&mc.hp, &sh::McHp}, {&mc.blk, nv ? &sh::McBlock_NV12 : &sh::McBlock}};
        if (tl) l.insert(l.end(), {{&mc.wt, nv ? &sh::McWarpT_NV12 : &sh::McWarpT}, {&mc.gct, &sh::McGcT}});
        if (const char* e = pushmpc::shaders::Create(d11.Get(), l, hr)) { veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table: {} failed 0x{:08x}, off", e, uint32_t(hr))); return false; }
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::McConsts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(d11->CreateBuffer(&bd, nullptr, &mc.cb))) return false;
        D3D11_BUFFER_DESC rb{}; rb.ByteWidth = kMcBlocks * kMcBlockWords * 8; rb.Usage = D3D11_USAGE_DEFAULT; rb.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        rb.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; rb.StructureByteStride = 8;
        if (FAILED(d11->CreateBuffer(&rb, nullptr, &mc.rec)) || FAILED(d11->CreateUnorderedAccessView(mc.rec.Get(), nullptr, &mc.recU))) return false;
        for (auto& r : mc.ring) { D3D11_BUFFER_DESC d{}; d.ByteWidth = kMcBlocks * kMcBlockWords * 8; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(d11->CreateBuffer(&d, nullptr, &r))) return false; }
        mc.dv = std::make_unique<gm::McDerived>();
        for (auto& x : mc.t) { D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R32_FLOAT; d.SampleDesc = {1, 0};
            d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(d11->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(d11->CreateShaderResourceView(x.t.Get(), nullptr, &x.s)) || FAILED(d11->CreateUnorderedAccessView(x.t.Get(), nullptr, &x.u))) return false;
            x.w = W; x.h = H; }
        for (int i = 0; tl && i < kTileTex; ++i) { Gm2Tex& x = mc.ta[i]; D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc = {1, 0};
            d.Format = i == 0 ? DXGI_FORMAT_R32_UINT : i < kTileFlowEnd ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32_FLOAT;   // FA / FB: the feed flows' format (copied in)
            d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (i == 1 || i == 2 ? 0u : UINT(D3D11_BIND_UNORDERED_ACCESS));
            if (FAILED(d11->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(d11->CreateShaderResourceView(x.t.Get(), nullptr, &x.s))
                || ((i == 0 || i > 2) && FAILED(d11->CreateUnorderedAccessView(x.t.Get(), nullptr, &x.u)))) return false;
            x.w = W; x.h = H; }
        mc.ok = true; veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table (P712g): on, {}x{}, 16 tiles x 400 blocks{}", W, H,
            tl ? "; P790g TILE-LOCAL atlas of 16 cells of 512 (meter (a)'s tiles, seeds and feed flows; warp clamped at each tile's edge)" : ""));
    }
    return mc.ok;
}
// P790g TEST ONLY: in gmAFeed after the 16-tile loop (the flow atlases filled): the centre slot as codes (McGcT), the two neighbours warped per
// cell (McWarpT, slot 0 = t-1 with FA, slot 2 = t+1 with FB), then the (c) passes on the atlas into mcT's ring tagged with the staging's shot/triplet.
// Dump: with PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP set, the triplet whose centre index equals DUMP_FRAME (prefix + ".tiles").
void GrainStage::mcTileRun(GmStage& st) {
    namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
    constexpr uint32_t A = 2048; gq::McConsts c{}; c.W = A; c.H = A;
    ID3D11ShaderResourceView* const nul[7] = {}; ID3D11UnorderedAccessView* const nuu[5] = {};
    auto one = [&](ID3D11ComputeShader* cs, uint32_t row, ID3D11ShaderResourceView* fa, ID3D11UnorderedAccessView* u0, ID3D11UnorderedAccessView* u4) {
        c.pad0 = row; imm->UpdateSubresource(mcT.cb.Get(), 0, nullptr, &c, 0, 0);
        ID3D11ShaderResourceView* sv[4] = {st.dsrv.Get(), nullptr, nullptr, fa}; ID3D11UnorderedAccessView* uv[5] = {u0, nullptr, nullptr, nullptr, u4};
        imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, mcT.cb.GetAddressOf()); imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kTileTex, uv, nullptr);
        imm->Dispatch(A / 8, A / 8, 1); imm->CSSetShaderResources(0, kSrvSlots, nul); imm->CSSetUnorderedAccessViews(0, kTileTex, nuu, nullptr); };
    one(mcT.gct.Get(), 2048, nullptr, nullptr, mcT.ta[0].u.Get());
    one(mcT.wt.Get(), 0, mcT.ta[1].s.Get(), mcT.ta[3].u.Get(), nullptr);
    one(mcT.wt.Get(), 4096, mcT.ta[2].s.Get(), mcT.ta[4].u.Get(), nullptr);
    static const char* mdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");
    const bool dumpNow = !mcTDumped && mdp && *mdp && st.triplet >= 0 && st.triplet < gm::kTriplets && uint64_t(gm::kCentre[st.triplet]) == gmm.dumpFrame;
    if (dumpNow) mcTDumped = true;   // P800g: once (was every shot's matching triplet: a blocking read-back per shot)
    const std::string pre = dumpNow ? std::string(mdp) + ".tiles" : std::string();
    mcRun(mcT, mcT.ta[0].s.Get(), mcT.ta[3].s.Get(), mcT.ta[4].s.Get(), mcT.ta[1].s.Get(), mcT.ta[2].s.Get(), A, A, dumpNow ? pre.c_str() : nullptr, gmSubmits, st.shot, st.triplet,
          st.triplet >= 0 && st.triplet < gm::kTriplets ? uint64_t(gm::kCentre[st.triplet]) : 0, true);
    if (!dumpNow) return;
    // P818g TEST ONLY (dump frame only): the self-test's inputs, blocking read-back. <prefix>.gc/.fa/.fb/.w0/.w1.raw = mcT.ta[0..4] (Gc codes R32_UINT,
    // FA / FB flows R32G32_FLOAT (x = fy, y = fx), W0 / W1 R32_FLOAT); <prefix>.stage.raw = the capture stage's luma plane (slot 0 = t-1 rows 0-2047,
    // slot 1 = centre 2048-4095, slot 2 = t+1 4096-6143; P010 2 bytes, NV12 1 byte). Each file: u32 w, h, DXGI format, bytes per pixel, then h packed rows.
    bool ok = true;
    auto rb = [&](ID3D11Texture2D* t, uint32_t bpp, const char* ext) {
        if (!t) { ok = false; return; }
        D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> sx; D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(d11->CreateTexture2D(&d, nullptr, &sx))) { ok = false; return; }
        imm->CopyResource(sx.Get(), t); if (FAILED(imm->Map(sx.Get(), 0, D3D11_MAP_READ, 0, &m))) { ok = false; return; }
        const uint32_t hd[4] = {d.Width, d.Height, uint32_t(d.Format), bpp}; const size_t rw = size_t(d.Width) * bpp;
        std::vector<uint8_t> v(16 + rw * d.Height); std::memcpy(v.data(), hd, 16);
        for (uint32_t y = 0; y < d.Height; ++y) std::memcpy(v.data() + 16 + size_t(y) * rw, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, rw);
        imm->Unmap(sx.Get(), 0);
        if (FILE* f = std::fopen((pre + ext).c_str(), "wb")) { ok = std::fwrite(v.data(), 1, v.size(), f) == v.size() && ok; std::fclose(f); } else ok = false; };
    rb(mcT.ta[0].t.Get(), 4, ".gc.raw"); rb(mcT.ta[1].t.Get(), 8, ".fa.raw"); rb(mcT.ta[2].t.Get(), 8, ".fb.raw");
    rb(mcT.ta[3].t.Get(), 4, ".w0.raw"); rb(mcT.ta[4].t.Get(), 4, ".w1.raw"); rb(st.dtex.Get(), gmFormat == DXGI_FORMAT_P010 ? 2u : 1u, ".stage.raw");
    veyra::log::info("pushcore", std::format("TEST ONLY tile-dump inputs (P818g) of shot {} triplet {}: {}", st.shot, st.triplet, ok ? "written" : "FAILED"));
}
void GrainStage::mcRun(McState& mc, ID3D11ShaderResourceView* g, ID3D11ShaderResourceView* w0, ID3D11ShaderResourceView* w1, ID3D11ShaderResourceView* f0, ID3D11ShaderResourceView* f1,
           uint32_t W, uint32_t H, const char* dump, uint64_t frame, uint64_t shot, int trip, uint64_t idx, bool cells) {
    namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
    if (W < uint32_t(gm::kTile) || H < uint32_t(gm::kTile)) return;
    if (!mcInit(mc, W, H)) return;
    if (!mc.wk) { mc.t0 = Clock::now(); mc.wk = std::make_unique<gm::Worker>([](const std::string& l) { veyra::log::info("pushcore", "meter (c): " + l); },
                                                              [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); }); }
    veyra::log::info("pushcore", std::format("TEST ONLY meter (c) dispatch (P728g): centre {} shot {} index {} triplet {} ({})", frame, shot, idx, trip,
        grainMeterOn() ? "shot clock" : "no shot clock: one shot from the stream start"));
    gq::McConsts c{}; c.W = W; c.H = H; const double third = 1.0 / 3.0; std::memcpy(c.TH, &third, 8);
    for (int j = 0; j < gm::kTiles; ++j) { int x = 0, y = 0; gm::TileOrigin(int(W), int(H), j, x, y); c.TO[j][0] = uint32_t(x); c.TO[j][1] = uint32_t(y);
        if (cells) { c.TO[j][0] = uint32_t((j % gm::kGrid) * gm::kTile); c.TO[j][1] = uint32_t((j / gm::kGrid) * gm::kTile); } }   // P790g: the atlas cell of tile j
    auto taps = [&](double sg) { int n = 0; float k[32] = {}; gq::GaussTaps(sg, k, n); c.NT = uint32_t(n); c.R = uint32_t(n / 2); for (int i = 0; i < 16; ++i) c.KT[i][0] = i < n ? k[i] : 0.0f;
        imm->UpdateSubresource(mc.cb.Get(), 0, nullptr, &c, 0, 0); };
    ID3D11ShaderResourceView* const nul[7] = {}; ID3D11UnorderedAccessView* const nuu[4] = {};
    auto go = [&](ID3D11ComputeShader* cs, std::array<ID3D11ShaderResourceView*, kSrvSlots> sv, std::array<ID3D11UnorderedAccessView*, 4> uv, UINT gx, UINT gy) {
        imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, mc.cb.GetAddressOf()); imm->CSSetShaderResources(0, kSrvSlots, sv.data()); imm->CSSetUnorderedAccessViews(0, 4, uv.data(), nullptr);
        imm->Dispatch(gx, gy, 1); imm->CSSetShaderResources(0, kSrvSlots, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr); };
    const UINT gx = Groups(W), gy = Groups(H);
    Gm2Tex& A = mc.t[0]; Gm2Tex& D0 = mc.t[1]; Gm2Tex& D1 = mc.t[2]; Gm2Tex& T = mc.t[3]; Gm2Tex& G15 = mc.t[4]; Gm2Tex& G20 = mc.t[5];
    Gm2Tex& Q = mc.t[6]; Gm2Tex& P0 = mc.t[7]; Gm2Tex& P1 = mc.t[8];
    taps(kFineSigma);
    go(mc.avg.Get(), {g, w0, w1}, {A.u.Get(), D0.u.Get(), D1.u.Get()}, gx, gy);
    auto gauss = [&](Gm2Tex& in, Gm2Tex& out) { go(mc.gh.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, in.s.Get()}, {T.u.Get()}, gx, gy);
        go(mc.gv.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, T.s.Get()}, {out.u.Get()}, gx, gy); };
    gauss(A, G15);
    taps(2.0);
    gauss(A, G20);
    gauss(D0, Q); go(mc.hp.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, D0.s.Get(), Q.s.Get()}, {P0.u.Get()}, gx, gy);
    gauss(D1, Q); go(mc.hp.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, D1.s.Get(), Q.s.Get()}, {P1.u.Get()}, gx, gy);
    go(mc.blk.Get(), {g, P0.s.Get(), P1.s.Get(), f0, f1, G15.s.Get(), G20.s.Get()}, {nullptr, nullptr, nullptr, mc.recU.Get()}, kMcBlocks / 64, 1);
    ++mc.runs;
    { int s = -1; for (int i = 0; i < 4 && s < 0; ++i) if (!mc.busy[i]) s = i;   // P723g: queue this frame's table; no free slot = a miss
      if (s < 0) ++mc.miss; else { imm->CopyResource(mc.ring[s].Get(), mc.rec.Get()); mc.busy[s] = true; mc.rf[s] = frame; mc.rs[s] = shot; mc.rt[s] = trip;
        mc.rt0[s] = grainMeterOn() && gmShotT0 != Clock::time_point{} ? gmShotT0 : mc.t0; } }
    if (!dump) return;
    // TEST ONLY blocking read-back: <prefix>.mc.bin = kMcBlocks records x 11 doubles (gx1 gy1 gx2 gy2 sp se sl f0y f0x f1y f1x), tile-major (j, by, bx);
    // <prefix>.mcavg.f32 = Avg, <prefix>.mcp0.f32 = P0 (full frame, float32) for localising a G-BIT miss
    bool ok = true; const std::string pre = dump;
    auto wr = [&](const char* ext, const void* p, size_t n) { if (FILE* f = std::fopen((pre + ext).c_str(), "wb")) { ok = ok && std::fwrite(p, 1, n, f) == n; std::fclose(f); } else ok = false; };
    { D3D11_BUFFER_DESC d{}; d.ByteWidth = kMcBlocks * kMcBlockWords * 8; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ComPtr<ID3D11Buffer> st;
      D3D11_MAPPED_SUBRESOURCE m{};
      if (FAILED(d11->CreateBuffer(&d, nullptr, &st))) ok = false;
      else { imm->CopyResource(st.Get(), mc.rec.Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) ok = false; else { wr(".mc.bin", m.pData, kMcBlocks * kMcBlockWords * 8);
          // P723g: the same host derivation on the blocking read; <prefix>.mcd.bin = the McDerived struct bytes (em f64[kMcBlocks], flat u8[kMcBlocks], fm f32[kMcBlocks],
          // pb ge lvl f64[kMcBlocks] each, thr f64[16], nflat i32 + padding)
          auto dd = std::make_unique<gm::McDerived>(); gm::McDerive(static_cast<const double*>(m.pData), *dd); imm->Unmap(st.Get(), 0);
          wr(".mcd.bin", dd.get(), sizeof(gm::McDerived));
          veyra::log::info("pushcore", std::format("TEST ONLY meter (c) host derivation dump (P723g) of frame {}: flat {} fnv {:08x} size {}", frame, dd->nflat, gm::McFnv(*dd), sizeof(gm::McDerived))); } } }
    for (int k = 0; k < 2 && ok; ++k) { Gm2Tex& x = k == 0 ? A : P0; D3D11_TEXTURE2D_DESC d{}; x.t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st; D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(d11->CreateTexture2D(&d, nullptr, &st))) { ok = false; break; }
        imm->CopyResource(st.Get(), x.t.Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) { ok = false; break; }
        std::vector<uint8_t> v(size_t(W) * 4 * H); for (uint32_t y = 0; y < H; ++y) std::memcpy(v.data() + size_t(y) * W * 4, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, W * 4);
        imm->Unmap(st.Get(), 0); wr(k == 0 ? ".mcavg.f32" : ".mcp0.f32", v.data(), v.size()); }
    veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table dump (P712g) of centre frame {}: {}", frame, ok ? "written" : "FAILED"));
}

}  // namespace pushmpc::core
