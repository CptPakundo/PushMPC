// PushCoreGrainStage.inl: the grain removal stage of struct PushCore (tile capture + meter worker feed, the residual-weighted merge, its GPU
// align / phasecorr seed / median, meter (c)). Included INSIDE struct PushCore (PushCoreGpu.cpp) as a move-only split (GRAIN-S2); it uses the
// core's members (d11, imm, settings, ...) directly. Next step: a standalone stage type with an explicit interface (see notes).
    // ---- the ONE switch: PushCoreSettings.grainRemoval ----
    // 1 (On) and 2 (Auto) run the same stage: the merge's levels are the meter's measured ones, so a shot without grain evidence (or not measured
    // yet) passes through unchanged. Never on the quick-start graph (it ends before a shot's first table). The TEST knobs only override.
    bool grainOn() const { return haveSettings && settings.grainRemoval != 0 && !quickGraph; }
    int grainMergeMode() const { const int k = grainMergeKnob(); return k ? k : grainOn() ? 2 : 0; }
    bool grainMergeOn() const { return grainMergeMode() != 0; }
    bool grainMeterOn() const { return grainMeterKnob() || grainOn(); }
    bool grainMergeProduct() const { return grainMergeMode() == 2 && !grainMergeTileKnob(); }
    bool grainMergeTileOnly() const { return grainMergeTileKnob() || grainMergeProduct(); }
    bool grainMergeFull() const { return grainMergeFullKnob() || grainMergeProduct(); }
    bool grainMergeMedExact() const { return grainMergeMedKnob() || grainMergeProduct(); }
    void grainReset() {   // the stage as at open: at close, and when the setting goes off live
        gmResetStages();
        gmFormat = DXGI_FORMAT_UNKNOWN; gmW = gmH = 0; gmClock.Reset(); gmDedupe.Reset();
        gmm = GmmState{}; gm2 = Gm2State{}; gmShaders = GmShaders{};   // drops what is not compiled yet
    }
    // ---- P384 (grain_meter_capture.h): the grain meter's tile capture ----
    // The 16 tiles of the source frames of up to 4 triplets per shot are copied (the caller's slice, before the deband) into
    // one of 3 staging textures (P533; was 2) (3 slots of 4 x 4 tiles stacked: 2048 x 6144, the source's format) and read back with
    // DO_NOT_WAIT from 2 submits after the triplet's last copy on. P386: the mapped staging goes to the meter's worker thread
    // (grain_meter.h), which checksums and converts it, releases it (unmapped here on a later submit) and runs the meter maths.
    struct GmStage { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11Texture2D> dtex; ComPtr<ID3D11ShaderResourceView> dsrv; /* P515 TEST ONLY: GPU meter align source (DEFAULT, luma SRV) */ int state = 0; /* 0 free, 1 filling, 2 waiting, 3 mapped (worker reading) */ uint64_t shot = 0; int triplet = -1; uint64_t lastCopy = 0; int misses = 0;
                     std::shared_ptr<pushmpc::grainmeter::TripFlows> flows; /* P520 TEST ONLY: this triplet's GPU flows for the worker */ Clock::time_point t0{}; /* P520: its shot's first frame */
                     int feedEnt = -1; /* P532 TEST ONLY: the GPU meter feed ring entry whose flows this staging waits for (-1 none) */
                     std::atomic<int> released{0}; GmStage() = default; GmStage& operator=(GmStage&&) = delete; };
    uint64_t gmFullKey = ~0ull, gmFullWaits = 0;   // P545 TEST ONLY: the last triplet logged as waiting for a worker slot; how many waited
    // P548 TEST ONLY: PUSHMPC_TEST_GRAIN_WORKER_REFUSE=1: the first Submit attempt of each triplet is treated as refused (Submit not called), so the
    // P545 worker-full path (the staging waits in state 2 with its flows) runs once per triplet. Unset: no change.
    std::vector<uint64_t> gmRefused;
    bool gmRefuseOnce(uint64_t shot, uint64_t triplet) {
        static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GRAIN_WORKER_REFUSE")); if (!on) return false;
        const uint64_t k = (shot << 8) | (triplet & 0xff); if (std::find(gmRefused.begin(), gmRefused.end(), k) != gmRefused.end()) return false;
        gmRefused.push_back(k); veyra::log::info("pushcore", std::format("grain meter: shot {} triplet {}: forced worker refusal (WORKER_REFUSE)", shot, triplet)); return true;
    }
    GmStage gmStage[3];   // P533: 3 (was 2): with the never-wait GPU feed a staging waits for its flows; at a real submit rate 2 skipped triplets (P533 PGSN)
    DXGI_FORMAT gmFormat = DXGI_FORMAT_UNKNOWN; uint32_t gmW = 0, gmH = 0; bool gmSd = false;   // P833g: gmSd = the stagings hold SD triplets (W x 3H, full picture per slot)
    pushmpc::grainmeter::ShotClock gmClock;   // reset at open and close (the first shot of a stream is shot 1)
    pushmpc::grainmeter::CutDedupe gmDedupe;   // P530 TEST ONLY: one cut seen by the guard and the merge flag starts one shot (reset with gmClock)
    uint64_t gmMergeCuts = 0;   // P528 TEST ONLY: cuts the merge's GPU cut flag found (w0 side, read back never-wait); monotonic, fed into gmClock with cutsSeen
    Clock::time_point gmShotT0{};   // P520: the current shot's first frame (the worker's time-to-table lines)
    std::unique_ptr<pushmpc::grainmeter::Worker> gmWorker;   // created at the first read-back
    uint64_t gmSubmits = 0, gmSkipped = 0, gmRead = 0; bool gmBroken = false;
    // P537 TEST ONLY: wall split of submit() for the call that records a GPU meter feed and the 4 after it (set by gmAFeed)
    int gmTsWatch = 0; uint64_t gmTsRec = 0, gmTsCall = 0; Clock::time_point gmTsCap0{}, gmTsCap1{}, gmTsPf0{}, gmTsRet{};
    // P541 TEST ONLY: one end-state line per capture triplet (to-the-worker | dropped-shot-ended | skipped-no-staging | skipped-worker-full |
    // released-at-shot-end | released-at-discontinuity | released-after-N | released-at-teardown); N = PUSHMPC_TEST_GRAIN_METER_RELEASE_N (default 24)
    uint64_t gmEnds = 0;
    void gmEndState(uint64_t shot, int triplet, const std::string& st) { ++gmEnds;
        if (grainMeterKnob()) veyra::log::info("pushcore", std::format("grain meter end state: shot {} triplet {}: {} (at submit {}, {} end states)", shot, triplet, st, gmSubmits, gmEnds)); }
    static uint64_t gmReleaseN() { static const uint64_t n = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_METER_RELEASE_N"); const int v = e ? std::atoi(e) : 24; return uint64_t(v > 0 ? v : 24); }(); return n; }
    void gmResetStages() {   // the worker first (it may read a mapped staging), then unmap and drop the textures
        for (auto& g : gmStage) if (g.tex && (g.state == 1 || g.state == 2))   // P541 TEST ONLY
            gmEndState(g.shot, g.triplet, std::format("released-at-teardown (staging state {}, feed entry {}, {} submit(s) after its last copy)", g.state, g.feedEnt, gmSubmits - g.lastCopy));
        gmWorker.reset();
        gmAFeedReset();   // P532: the feed ring (joins an unpack thread, unmaps)
        for (auto& g : gmStage) { g.feedEnt = -1; if (g.state == 3 && g.tex) imm->Unmap(g.tex.Get(), 0); g.tex.Reset(); g.dtex.Reset(); g.dsrv.Reset(); g.state = 0; g.shot = 0; g.triplet = -1; g.lastCopy = 0; g.misses = 0; g.released.store(0); g.flows.reset(); }
    }
    void grainMeterCapture(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint32_t submitFlags) {
        namespace gm = pushmpc::grainmeter;
        if (sd.Format != DXGI_FORMAT_NV12 && sd.Format != DXGI_FORMAT_P010) return;   // luma = the first plane, 1 or 2 bytes a sample
        // the visible picture (the decoder's texture may be padded, e.g. 2176 rows for 2160): the stream's size, before the driver's VSR
        const int vw = int(std::min<uint32_t>(sd.Width, qvsr.active() ? qvsrSrcW : stream.width)), vh = int(std::min<uint32_t>(sd.Height, qvsr.active() ? qvsrSrcH : stream.height));
        ++gmSubmits;
        // the shot: the first frame, a discontinuity or a cut the guard counted (it counts a few frames late)
        // P528: + the merge cut flag (counted once, on the w0 side). P530: deduped (a cut both sources saw within 8 submits counts once)
        const uint64_t guardNow = cutsSeen.load(std::memory_order_relaxed); uint64_t absorbed = 0;
        const uint64_t cuts = gmDedupe.Next(guardNow, gmMergeCuts, (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, &absorbed);
        if (absorbed) veyra::log::info("pushcore", std::format("grain meter: {} cut(s) absorbed (guard and merge flag within {} submits) | guard {} merge {} effective {} absorbed total {}",
            absorbed, pushmpc::grainmeter::CutDedupe::N, guardNow, gmMergeCuts, cuts, gmDedupe.absorbed));
        bool newShot = false;
        const uint64_t k = gmClock.Next((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, cuts, &newShot);
        if (newShot) { gmShotT0 = Clock::now(); const bool disc = (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0;
            for (auto& g : gmStage) if (g.state == 1) { gmEndState(g.shot, g.triplet, disc ? "released-at-discontinuity (cut short)" : "released-at-shot-end (cut short)"); g.state = 0; g.flows.reset(); }   // a triplet cut short is dropped
            std::string w; for (const auto& g : gmStage) if (g.state == 2 || g.state == 3) w += std::format(" staging {}:{}/{}", g.state, g.shot, g.triplet);   // P541 TEST ONLY
            for (int i = 0; i < kGmAFeedRing; ++i) if (gmAF[i].state) w += std::format(" feed {}:{}/{}", gmAF[i].state, gmAF[i].shot, gmAF[i].triplet);
            veyra::log::info("pushcore", std::format("grain meter: shot {} starts at submit {}; still waiting (state:shot/triplet):{}", gmClock.shot, gmSubmits, w.empty() ? " none" : w)); }
        gmm.epConsumed = gmm.epSeen;   // P529: the next merge's levels belong to this cut count (merge runs before capture in a submit)
        const uint64_t gmShot = gmClock.shot;
        // stagings the worker has taken: unmap
        for (auto& g : gmStage) if (g.state == 3 && g.released.load(std::memory_order_acquire)) { imm->Unmap(g.tex.Get(), 0); g.state = 0; }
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
            g.state = 3;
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
    // ---- P410 (PushCoreGrain.h): the grain merge on the frame path ----
    // The caller's raw slice (before the deband, P010 only) goes into an own 3-texture ring; from the 3rd frame on the 4 passes
    // run on luma with centre t = the previous frame and neighbours t-1 / t+1 = the frame before it / this frame, into a test
    // texture. NOT copied into the ingress slot yet (the direct path has no t+1 when t is handed over: the next step).
    // Levels: PUSHMPC_TEST_GRAIN_MERGE_SD (6 numbers, bands 64-192..704-940; default 2 2 3 3 4 4). PUSHMPC_TEST_GRAIN_MERGE_DUMP
    // (a file path): the 512x512 tile at (1184,554) (P556: PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY) of centre frame 4 is read back (DO_NOT_WAIT, later submits) and written there.
    struct GmmState {
        bool init = false, broken = false; uint32_t w = 0, h = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_P010; bool nv12 = false, m2Logged = false;   // P566 (N7): the stream format the set was built for (NV12 = the GM_NV12 shaders, R8_UINT views)
        ComPtr<ID3D11Texture2D> ring[3]; ComPtr<ID3D11ShaderResourceView> ringV[3];
        ComPtr<ID3D11Texture2D> tf[3]; ComPtr<ID3D11ShaderResourceView> tfs[3]; ComPtr<ID3D11UnorderedAccessView> tfu[3];
        ComPtr<ID3D11Texture2D> out; ComPtr<ID3D11UnorderedAccessView> outU; ComPtr<ID3D11Buffer> cb; ComPtr<ID3D11ComputeShader> cs[4];
        ComPtr<ID3D11Texture2D> stage; int stageState = 0; /* 0 none, 1 copied, 2 written */ int misses = 0;
        uint64_t frames = 0, runs = 0; int64_t centrePts = 0, prevPts = 0; double sd[6] = {2, 2, 3, 3, 4, 4}; std::string dump; uint64_t dumpFrame = 4;   // P502: PUSHMPC_TEST_GRAIN_MERGE_DUMP_FRAME
        uint32_t dx = 1184, dy = 554;   // P556 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY (the dump box origin; unset = 1184,554)
        bool sdPinned = false; int sdLogged = -1; int workLogged = -1;  /* P558 */   // P499: PUSHMPC_TEST_GRAIN_MERGE_SD set (pinned wins); the last logged meter state (-1 none, 0 off, 1 on)
        double sdLast[6] = {};   // P510: the levels last logged while on (a change while on is logged as "levels refined")
        ComPtr<ID3D11Texture2D> shown; ComPtr<ID3D11UnorderedAccessView> shownU; bool merged = false;   // P418: the centre frame with the merged luma (for its slot)
        ComPtr<ID3D11Texture2D> slotStage, origStage; int slotState = 0; int64_t slotPts = 0;   // P423: tile of the SHOWN slot + of the raw centre (P010) read back
        // P527: the cut statistic (GmCut -> 3 uints: active, changed vs w0, changed vs w1), read by GmV2 (t7); TEST ONLY staging ring for the levels log
        int cutGRaw = 0; ComPtr<ID3D11ComputeShader> csCut, csCutG; ComPtr<ID3D11Buffer> cutB, cutSt[8]; ComPtr<ID3D11ShaderResourceView> cutS; ComPtr<ID3D11UnorderedAccessView> cutU;
        int64_t cutTag[8] = {-1, -1, -1, -1, -1, -1, -1, -1}; uint64_t cutAt[8] = {}; int cutNext = 0; uint64_t cutDropped = 0;   // P528: unconditional ring (centre tag, merge index of the copy)
        // P529: GPU cut epoch (cutB element 3, GmEpoch); epSeen = the newest epoch read back, epConsumed = epSeen when the shot clock last ran (the host count
        // the levels belong to, cbuffer p0); cutU3 clears elements 0..2 only; per ring slot the host count and gate-enable this centre's merge used (log)
        ComPtr<ID3D11ComputeShader> csEp; ComPtr<ID3D11UnorderedAccessView> cutU3; uint32_t epSeen = 0, epConsumed = 0, epHost[8] = {}; bool epEn[8] = {};
        // P620g: cutPend = this centre's epoch + read-back copy wait for the FULL chain's post-warp statistic (cutPad / cutEpEn = what the copy records)
        bool cutPend = false, cutEpEnP = false, cutLogged = false; uint32_t cutPad = 0; uint64_t cutLate = 0;
    } gmm;
    // ---- the shader lists ----
    // Each set is declared once: its init creates it, and grainShadersSoon() has the store compile both in the background from the open on (the cut
    // statistic's first: the shot clock starts with it). Until a set is there the stage passes pictures through with the same one-frame hold, so the
    // switch-over changes neither order nor timing: from one held frame to the next the merged picture goes out in place of the raw one.
    struct GmShaders { std::shared_ptr<pushmpc::shaders::Batch> base, chain; bool nv12 = false, logged = false; uint64_t passed = 0; } gmShaders;
    static bool grainShadersNow() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_SHADERS_NOW", "1"); return on; }   // TEST ONLY: compiled at first use on the submit thread
    static constexpr const char* kGmPasses[4] = {"GmH1", "GmV1", "GmH2", "GmV2"};
    static std::vector<pushmpc::shaders::Want> gmBaseShaders(GmmState& g, bool nv) {   // P566 (N6/N7): NV12 = the same text with GM_NV12 (8-bit codes x4 in, round(q / 4) out)
        const char* src = pushmpc::grainmerge::kHlsl; const char* n12 = nv ? "GM_NV12" : nullptr;
        std::vector<pushmpc::shaders::Want> l{{src, "GmCut", {{n12, "1"}}, &g.csCut}, {src, "GmEpoch", {{n12, "1"}}, &g.csEp}};
        for (int i = 0; i < 4; ++i) l.push_back({src, kGmPasses[i], {{n12, "1"}}, &g.cs[i]});
        if (grainMergeCutG() && !nv) l.push_back({src, "GmCut", {{"GM_SHIFT", "1"}}, &g.csCutG});   // P632g TEST ONLY: the seed-shifted statistic (P010 only)
        return l;
    }
    bool d11Doubles() const {   // D3D11 doubles + extended doubles: the GA_DOUBLE kernels and the GPU phasecorr seed need both
        D3D11_FEATURE_DATA_DOUBLES fdd{}; D3D11_FEATURE_DATA_D3D11_OPTIONS fo{};
        return SUCCEEDED(d11->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) && fdd.DoublePrecisionFloatShaderOps
            && SUCCEEDED(d11->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &fo, sizeof fo)) && fo.ExtendedDoublesShaderInstructions;
    }
    void grainShadersSoon(bool nv) {
        if (!grainMergeOn() || (gmShaders.base && gmShaders.nv12 == nv)) return;
        gmShaders = GmShaders{}; gmShaders.nv12 = nv;
        Gm2State g; GmmState m; g.full = grainMergeFull();   // only the lists are used: nothing is created into these
        std::vector<pushmpc::shaders::Want> chain;
        if (grainMergeMode() == 2) { chain = gm2Shaders(g, nv); if (d11Doubles()) for (auto& w : gm2SeedShaders(g, nv)) chain.push_back(w); }
        if (grainShadersNow()) { gmShaders.base = gmShaders.chain = std::make_shared<pushmpc::shaders::Batch>(); return; }
        gmShaders.base = pushmpc::shaders::Soon("PushCoreGrain", gmBaseShaders(m, nv));
        gmShaders.chain = pushmpc::shaders::Soon("PushCoreGrain", chain);
    }
    bool gmBaseReady() const { return gmShaders.base && gmShaders.base->left == 0; }
    bool gmChainReady() const { return gmShaders.chain && gmShaders.chain->left == 0; }
    // P418: hold-one-frame on the direct path while the merge runs: frame t waits for t+1's submit, gets the merged
    // luma in its slot there and goes to the graph then (same pts/flags/timing). EOF/pause: poll hands it out unmerged after 250 ms;
    // seek/reload/close drop it. Counts in pendingOut().
    int64_t gmSkipPts = INT64_MIN;   // P664g: the frame whose merge already ran in the hold-off branch (its BUSY resubmit skips it)
    // P686g (route Q, TEST ONLY): q = the held frame entered on the queue path; it leaves into pendingIn (gmQOut), never straight to the graph
    struct GmHeld { bool on = false, debandPending = false, q = false; uint32_t slot = 0; uint64_t copyValue = 0, seq = 0; int64_t pts = 0; uint32_t flags = 0; bool haveTiming = false; PushCoreSubmitTiming timing{}; } gmHeld;
    int gmNoHoldSeen = 0;   // P637g TEST ONLY: non-warm-up submits counted for PUSHMPC_TEST_GRAIN_MERGE_NOHOLD
    uint64_t gmHeldMerged = 0, gmHeldPlain = 0, gmDebandHeldRuns = 0; bool gmNv12DebandLogged = false;   // P566; P567: deband runs on held frames
    uint64_t gmHeldEntered = 0, gmHeldDropped = 0, gmSwitchMerged = 0, gmSwitchCut = 0, gmBusySite[6] = {};   // P671g TEST ONLY: closed hold totals + BUSY per site (knob on)
    int64_t gmBusyPts = INT64_MIN; std::chrono::steady_clock::time_point gmBusyT0{};
    void gmHeldDrop(const char* why) {
        if (!gmHeld.on) return;
        veyra::log::info("pushcore", std::format("grain merge: held frame (pts {}) dropped: {}", gmHeld.pts, why));
        gmHeld = GmHeld{}; gmQPending = {}; gmSkipPts = INT64_MIN; ++gmHeldDropped;
    }
    uint64_t gmQHeldRefused = 0;   // P686g TEST ONLY: canSubmit refusals the q held frame decided (cap or slot)
    size_t gmQHeldN() const { return gmHeld.on && gmHeld.q ? 1u : 0u; }   // P686g: the q held frame (its test result is unread, its slot is live)
    // P686g (route Q): the q held frame goes into the queue (pendingIn) behind the frames before it; merged or as it is
    int gmQOut(bool merged, uint64_t copyValue) {
        if (gmHeld.debandPending && gmDebandHeld()) { if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held deband)")) return PUSHCORE_ERROR; copyValue = value11; }
        const GmHeld h = gmHeld; Pending p = gmQPending; gmHeld = GmHeld{}; gmQPending = {};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        if (!merged && grainMergeKnob())
            veyra::log::info("pushcore", std::format("grain merge: unmerged hold frame pts {} seq {} (its own discontinuity flag {}); unmerged {} so far (queue)", h.pts, h.seq, (h.flags & PUSHCORE_SUBMIT_DISCONTINUITY) ? 1 : 0, gmHeldPlain));
        p.copyValue = copyValue;
        pendingIn.push_back(p);
        return PUSHCORE_OK;
    }
    // P423: drain (seamless swap), reload, close: the held frame goes on unmerged when the graph slot is free, else it is dropped
    bool gmHeldHandOn(const char* why, bool dropIfBusy) {
        if (!gmHeld.on) return true;
        if (gmHeld.q) {   // P686g: into the queue, the drain pump takes it (no graph slot needed)
            veyra::log::info("pushcore", std::format("grain merge: {}: the held frame (pts {}) goes into the queue unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmQOut(false, gmHeld.copyValue) == PUSHCORE_OK;
        }
        if (graph && graph->nextFrameSlotAvailable()) {
            veyra::log::info("pushcore", std::format("grain merge: {}: the held frame (pts {}) goes on unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmHeldOut(false, gmHeld.copyValue, Clock::now()) == PUSHCORE_OK;
        }
        if (dropIfBusy) gmHeldDrop(std::format("{} (graph slot busy)", why).c_str());
        return false;
    }
    // P567 (N12): NV12 with the deband on and the hold: the held frame's slot holds the merged centre (or the raw frame) and the deband
    // has not run on it yet; it runs once now, on the slot, with the frame's pts, and the slot takes its output (merge first, then the deband).
    bool gmDebandHeld() {
        if (!gmHeld.on || !gmHeld.debandPending) return false;
        gmHeld.debandPending = false;
        if (!deband.ready()) return false;
        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
        if (!deband.run(imm.Get(), inSlots[gmHeld.slot].tex.Get(), 0, hd.Width, hd.Height, settings.debandStrength, gmHeld.pts)) return false;
        imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, deband.out(), 0, nullptr);
        ++gmDebandHeldRuns; return true;
    }
    D3D11_BOX gmShownToSlot() {   // the merged centre into the held frame's slot, then its deband when one is pending (N12); the box copied
        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
        const D3D11_BOX box{0, 0, 0, std::min(hd.Width, gmm.w) & ~1u, std::min(hd.Height, gmm.h) & ~1u, 1};
        imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, gmm.shown.Get(), 0, &box);
        gmDebandHeld();
        return box;
    }
    // a route switch: the held frame is merged now, with the frame that waits (its resubmit skips the merge) as its neighbour; false: the fence failed
    bool gmMergeHeldNow(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool& merged, uint64_t& cv) {
        const int64_t centre = gmm.prevPts;
        grainMergeRun(src, srcSub, sd, pts, submitFlags, true);
        gmSkipPts = pts;
        if (!gmm.merged || centre != gmHeld.pts) return true;
        gmShownToSlot();
        if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held merge)")) return false;
        cv = value11; merged = true;
        return true;
    }
    int gmHeldOut(bool merged, uint64_t copyValue, Clock::time_point t0) {
        if (gmHeld.q) return gmQOut(merged, copyValue);   // P686g: a queue-entered held frame never goes straight to the graph
        if (gmHeld.debandPending && gmDebandHeld()) { if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held deband)")) return PUSHCORE_ERROR; copyValue = value11; }   // P567 (N12): flush paths
        const GmHeld h = gmHeld; gmHeld = GmHeld{};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        if (!merged && grainMergeKnob())   // P675g TEST ONLY: which held frames went out unmerged
            veyra::log::info("pushcore", std::format("grain merge: unmerged hold frame pts {} seq {} (its own discontinuity flag {}); unmerged {} so far", h.pts, h.seq, (h.flags & PUSHCORE_SUBMIT_DISCONTINUITY) ? 1 : 0, gmHeldPlain));
        const int rc = processFrame(h.slot, copyValue, h.pts, h.flags, h.haveTiming ? &h.timing : nullptr, multiplier, 1, multiplier, h.seq, t0);
        if (rc == PUSHCORE_OK && heldDetecting()) detectorRead(h.seq);   // P664g (route E): the held-frame results up to the frame that left
        return rc;
    }
    // P423 (TEST ONLY): <dump>.slot / <dump>.orig = the 512x512 tile at (1184,554) of the SHOWN ingress slot after the merged copy
    // and of the raw centre frame: luma 512 rows of 512 u16, then chroma 256 rows of 512 u16 (Cb,Cr pairs). DO_NOT_WAIT.
    void gmSlotDump() {
        D3D11_MAPPED_SUBRESOURCE a{}, b{};
        HRESULT hr = imm->Map(gmm.slotStage.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &a);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
        if (FAILED(hr)) { gmm.slotState = 3; veyra::log::warn("pushcore", std::format("grain merge: slot tile Map failed 0x{:08x}", uint32_t(hr))); return; }
        if (FAILED(hr = imm->Map(gmm.origStage.Get(), 0, D3D11_MAP_READ, 0, &b))) { imm->Unmap(gmm.slotStage.Get(), 0); gmm.slotState = 3; return; }
        auto put = [&](const D3D11_MAPPED_SUBRESOURCE& m, const std::string& path) {
            bool ok = false;
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                ok = true; const auto* p = static_cast<const uint8_t*>(m.pData);
                const size_t bs = gmm.nv12 ? 1 : 2;   // P566: NV12 = 1 byte a sample
                for (int y = 0; y < 512; ++y) ok = ok && std::fwrite(p + size_t(y) * m.RowPitch, bs, 512, f) == 512;
                for (int y = 0; y < 256; ++y) ok = ok && std::fwrite(p + size_t(512 + y) * m.RowPitch, bs, 512, f) == 512;
                ok = std::fclose(f) == 0 && ok;
            }
            return ok;
        };
        const bool ok = put(a, gmm.dump + ".slot") && put(b, gmm.dump + ".orig");
        imm->Unmap(gmm.slotStage.Get(), 0); imm->Unmap(gmm.origStage.Get(), 0);
        gmm.slotState = 2;
        veyra::log::info("pushcore", std::format("grain merge: tile of the SHOWN slot of frame pts {} (+ raw centre) read back, written: {}", gmm.slotPts, ok ? "yes" : "NO"));
    }
    // P528 / P620g: this centre's cut buffer -> the read-back ring (unconditional: the shot clock needs every centre's flag); clears cutPend
    void cutCopy(uint64_t s) {
        const int k = gmm.cutNext; gmm.cutNext = (k + 1) % 8;
        if (gmm.cutTag[k] >= 0) { ++gmm.cutDropped; veyra::log::info("pushcore", std::format("grain merge cut: centre {} not read back (ring full), {} dropped", gmm.cutTag[k], gmm.cutDropped)); }
        imm->CopyResource(gmm.cutSt[k].Get(), gmm.cutB.Get()); gmm.cutTag[k] = int64_t(s - 1); gmm.cutAt[k] = s; gmm.epHost[k] = gmm.cutPad; gmm.epEn[k] = gmm.cutEpEnP;
        gmm.cutPend = false;
    }
    void grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool shownUsed) {
        namespace gq = pushmpc::grainmerge;
        gmm.merged = false;
        if (gmm.broken || (sd.Format != DXGI_FORMAT_P010 && sd.Format != DXGI_FORMAT_NV12)) return;   // P566 (N7): NV12 too
        const uint32_t vw = std::min<uint32_t>(sd.Width, qvsr.active() ? qvsrSrcW : stream.width), vh = std::min<uint32_t>(sd.Height, qvsr.active() ? qvsrSrcH : stream.height);
        auto bad = [&](const char* what, HRESULT hr) { veyra::log::warn("pushcore", std::format("grain merge: {} failed 0x{:08x}, merge off", what, uint32_t(hr))); gmm.broken = true; };
        HRESULT hr = S_OK;
        grainShadersSoon(sd.Format == DXGI_FORMAT_NV12);
        if (!gmBaseReady()) { ++gmShaders.passed; return; }
        if (!gmm.init || gmm.w != sd.Width || gmm.h != sd.Height || gmm.fmt != sd.Format) {
            gmm = GmmState{};
            gmm.fmt = sd.Format; gmm.nv12 = sd.Format == DXGI_FORMAT_NV12;
            const DXGI_FORMAT lv = gmm.nv12 ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT;   // the luma plane's view format
            if (gmm.nv12) {   // P566 (N8): typed-UAV support on this device, logged (the CreateUnorderedAccessView result below is the off switch)
                D3D11_FEATURE_DATA_FORMAT_SUPPORT f1{DXGI_FORMAT_NV12, 0}, r1{DXGI_FORMAT_R8_UINT, 0};
                D3D11_FEATURE_DATA_FORMAT_SUPPORT2 f2{DXGI_FORMAT_NV12, 0}, r2{DXGI_FORMAT_R8_UINT, 0};
                const HRESULT h1 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &f1, sizeof f1), h2 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &f2, sizeof f2);
                const HRESULT h3 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &r1, sizeof r1), h4 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &r2, sizeof r2);
                veyra::log::info("pushcore", std::format("grain merge NV12 typed UAV: NV12 typed-UAV {} typed-store {} (0x{:08x}/0x{:08x}) | R8_UINT typed-UAV {} typed-store {} (0x{:08x}/0x{:08x})",
                    SUCCEEDED(h1) && (f1.OutFormatSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "yes" : "no", SUCCEEDED(h2) && (f2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) ? "yes" : "no", uint32_t(h1), uint32_t(h2),
                    SUCCEEDED(h3) && (r1.OutFormatSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "yes" : "no", SUCCEEDED(h4) && (r2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) ? "yes" : "no", uint32_t(h3), uint32_t(h4)));
            }
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_SD")) { double v[6]; if (std::sscanf(e, "%lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) { for (int b = 0; b < 6; ++b) gmm.sd[b] = v[b]; gmm.sdPinned = true; } }
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP")) gmm.dump = e;
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP_FRAME")) gmm.dumpFrame = uint64_t(std::max(2, std::atoi(e)));   // P502 TEST ONLY (default 4)
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY")) { unsigned x = 0, y = 0; if (std::sscanf(e, "%u %u", &x, &y) == 2) { gmm.dx = x & ~1u; gmm.dy = y & ~1u; } }   // P556 TEST ONLY (even; the box must fit or nothing is dumped)
            if (const char* e = pushmpc::shaders::Create(d11.Get(), "PushCoreGrain", gmBaseShaders(gmm, gmm.nv12), hr)) return bad(e, hr);
            {   // P527: the cut statistic's 3-uint buffer (+ the read-back ring)
                D3D11_BUFFER_DESC cd{}; cd.ByteWidth = 16; cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &gmm.cutB))) return bad("cut buffer", hr);
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32_UINT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = 4;
                D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R32_UINT; uv.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; uv.Buffer.FirstElement = 0; uv.Buffer.NumElements = 4;
                if (FAILED(hr = d11->CreateShaderResourceView(gmm.cutB.Get(), &sv, &gmm.cutS)) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU))) return bad("cut views", hr);
                uv.Buffer.NumElements = 3; if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU3))) return bad("cut view 0..2", hr);   // P529
                { const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU.Get(), z); }   // P529: the epoch starts at 0 with the host count
                cd.Usage = D3D11_USAGE_STAGING; cd.BindFlags = 0; cd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                for (auto& st : gmm.cutSt) if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &st))) return bad("cut staging", hr);
            }
            D3D11_TEXTURE2D_DESC d{}; d.Width = sd.Width; d.Height = sd.Height; d.MipLevels = 1; d.ArraySize = 1; d.Format = gmm.fmt; d.SampleDesc = {1, 0};
            d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = lv; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
            for (int k = 0; k < 3; ++k) {
                if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.ring[k]))) return bad("ring texture", hr);
                if (FAILED(hr = d11->CreateShaderResourceView(gmm.ring[k].Get(), &rv, &gmm.ringV[k]))) return bad("ring luma view", hr);
            }
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;   // P418: the shown centre frame (P010, luma written by the last pass)
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.shown))) return bad("shown texture", hr);
            { D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = lv; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
              if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.shown.Get(), &uv, &gmm.shownU))) return bad("shown luma UAV", hr); }
            d.Width = vw; d.Height = vh; d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            for (int k = 0; k < 3; ++k) {
                if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.tf[k]))) return bad("temp texture", hr);
                if (FAILED(hr = d11->CreateShaderResourceView(gmm.tf[k].Get(), nullptr, &gmm.tfs[k])) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.tf[k].Get(), nullptr, &gmm.tfu[k]))) return bad("temp views", hr);
            }
            d.Format = lv; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.out)) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.out.Get(), nullptr, &gmm.outU))) return bad("output texture", hr);
            d.Width = 512; d.Height = 512; d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.stage))) return bad("staging texture", hr);
            d.Format = gmm.fmt;   // P423: P010 (P566: NV12) stagings for the shown slot's tile and the raw centre's tile
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.slotStage)) || FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.origStage))) return bad("slot staging", hr);
            D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::Consts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &gmm.cb))) return bad("constant buffer", hr);
            gmm.init = true; gmm.w = sd.Width; gmm.h = sd.Height;
            veyra::log::info("pushcore", std::format("grain merge on: {}x{} {} luma (texture {}x{}), levels {} {} {} {} {} {}, centre = the previous frame{}",
                vw, vh, gmm.nv12 ? "NV12 (8-bit, GM_NV12)" : "P010", sd.Width, sd.Height, gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5], gmm.dump.empty() ? std::string() : std::format(", tile ({},{}) of centre frame {} read back", gmm.dx, gmm.dy, gmm.dumpFrame)));
        }
        // the read-back of an earlier tile copy (never waits)
        if (gmm.stageState == 1) {
            D3D11_MAPPED_SUBRESOURCE m{};
            hr = imm->Map(gmm.stage.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) ++gmm.misses;
            else if (FAILED(hr)) return bad("Map", hr);
            else {
                bool ok = false;
                if (FILE* f = std::fopen(gmm.dump.c_str(), "wb")) {
                    ok = true;
                    for (int y = 0; y < 512; ++y) ok = ok && std::fwrite(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, gmm.nv12 ? 1 : 2, 512, f) == 512;   // P566: 1 byte a sample on NV12
                    ok = std::fclose(f) == 0 && ok;
                }
                imm->Unmap(gmm.stage.Get(), 0);
                gmm.stageState = 2;
                veyra::log::info("pushcore", std::format("grain merge: tile of centre frame {} (pts {}) read back {} submit(s) later ({} not ready), written: {}", gmm.dumpFrame, gmm.centrePts, gmm.misses + 1, gmm.misses, ok ? "yes" : "NO"));
            }
        }
        if (gmm.slotState == 1) gmSlotDump();   // P423
        if ((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) && gmm.frames) {   // a seek / new segment: the ring starts again (frame 0 = this one)
            veyra::log::info("pushcore", std::format("grain merge: discontinuity after {} frame(s), the count starts again", gmm.frames));
            gmm.frames = 0; if (gmm.stageState == 1) gmm.stageState = 0;
            for (auto& t : gmm.cutTag) t = -1;   // P528: a centre from before the reset never feeds the clock
            if (gmm.cutU) { const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU.Get(), z); } gmm.epSeen = gmm.epConsumed = 0;   // P529: epoch and host count reset together
        }
        const int i = int(gmm.frames % 3);
        imm->CopySubresourceRegion(gmm.ring[i].Get(), 0, 0, 0, 0, src, srcSub, nullptr);
        const uint64_t s = gmm.frames++;   // this frame; the centre is s - 1
        const int64_t centrePts = gmm.prevPts; gmm.prevPts = pts;
        if (s < 2) return;
        // P499 (2b-2): with the meter on and no pinned levels, gmm.sd = the meter's per-band published levels of the current shot (one
        // frame-wide vector, both arms); before that shot's table (frame ~23 + worker time), on another shot and on clip abstain: 0 (passthrough).
        // P551: the merge strength is not the level itself: pm::grain::MergeStrength below makes it GrainStrength (default 0.5) x the level.
        bool stLog = false;   // P551: log the strength + uploaded constants once per levels change
        if (!gmm.sdPinned && grainMeterOn()) {
            // P728g TEST ONLY: with PUSHMPC_TEST_GRAIN_METER_C=1 and meter (c) on, the levels come from meter (c)'s worker; otherwise meter (a)'s (HEAD)
            const McState& lc = mcTiles() ? mcT : mc;   // P790g TEST ONLY: the tile-local (c) instance with C_TILES=1
            // P800g: (c)'s worker only once its instance has run (frame-wide: ok, wk and the first run come from one mcRun call, so unchanged;
            // tile-local: a feed that never completes 16 tiles keeps meter (a)'s levels instead of an unfed worker's zeros)
            pushmpc::grainmeter::Worker* lw = (grainMeterCTest() && lc.ok && lc.runs > 0) ? lc.wk.get() : gmWorker.get();
            const bool on = lw && lw->Levels(gmClock.shot, gmm.sd);
            if (!lw) for (double& v : gmm.sd) v = 0;
            if (int(on) != gmm.sdLogged) {
                gmm.sdLogged = int(on);
                veyra::log::info("pushcore", std::format("grain merge: shot {} levels {} (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", gmClock.shot,
                    on ? "on" : "off (no table for this shot yet / abstain / clean)", gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
                for (int b = 0; b < 6; ++b) gmm.sdLast[b] = gmm.sd[b];
                stLog = true;
            } else if (on && !std::equal(gmm.sd, gmm.sd + 6, gmm.sdLast)) {   // P510: the 4th triplet refines the early (3-triplet) levels: a driver reads the final ones here
                for (int b = 0; b < 6; ++b) gmm.sdLast[b] = gmm.sd[b];
                veyra::log::info("pushcore", std::format("grain merge: shot {} levels refined (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", gmClock.shot,
                    gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
                stLog = true;
            }
        }
        {   // P525 TEST ONLY: one line per merge centre (shot, cuts, levels) for the cut gate; knob unset: nothing
            static const bool lvLog = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_LEVELS_LOG"); return e && *e == '1'; }();
            if (lvLog) veyra::log::info("pushcore", std::format("grain merge levels: centre {} shot {} k {} cutsSeen {} mergeCuts {} levels {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
                s - 1, gmClock.shot, gmClock.k, cutsSeen.load(std::memory_order_relaxed), gmMergeCuts, gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
        }
        double st[6]; pm::grain::MergeStrength(gmm.sd, settings.grainStrength, gmm.sdPinned || !grainMeterOn(), st);   // the merge's sD = GrainStrength x the meter level
        gq::Consts c = gq::MakeConsts(st, vw, vh);
        if (stLog) veyra::log::info("pushcore", std::format("grain merge strength: shot {} scale {:.17g} level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} | 3sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
            gmClock.shot, pm::grain::StrengthOf(settings.grainStrength), gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5],
            c.s2[0][3], c.s2[1][3], c.s2[2][3], c.s2[3][3], c.s2[4][3], c.s2[5][3], c.s2[0][2], c.s2[1][2], c.s2[2][2], c.s2[3][2], c.s2[4][2], c.s2[5][2]));
        const bool epEn = !gmm.sdPinned && grainMeterOn();   // P529: the epoch gate only when the levels come from the meter (pinned: shot-independent, the clock never runs)
        c.pad0 = gmm.epConsumed; c.pad1 = epEn ? 1u : 0u;
        imm->UpdateSubresource(gmm.cb.Get(), 0, nullptr, &c, 0, 0);
        const bool chainWait = grainMergeMode() == 2 && !gm2.init && !gm2.broken && !gmChainReady();   // its shaders still compile: this centre goes out as it is
        // the host's compute state is kept (the immediate context is the caller's)
        ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[8] = {}; ID3D11UnorderedAccessView* oldUav[4] = {};
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 8, oldSrv); imm->CSGetUnorderedAccessViews(0, 4, oldUav);
        imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());
        const UINT gx = (vw + 7) / 8, gy = (vh + 7) / 8;
        ID3D11ShaderResourceView* gt = gmm.ringV[(s - 1) % 3].Get(); ID3D11ShaderResourceView* w0 = gmm.ringV[(s - 2) % 3].Get(); ID3D11ShaderResourceView* w1 = gmm.ringV[s % 3].Get();
        {   // P527: the whole-frame cut statistic of this centre (no lag: the last pass reads it below as t7)
            static const bool cutLog = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_LEVELS_LOG"); return e && *e == '1'; }();
            // P528: earlier centres' flags, never waits (oldest first); a trip vs w0 is a cut the shot clock counts (one cut trips w0 on one centre only)
            for (int j = 0; j < 8; ++j) { const int k = (gmm.cutNext + j) % 8;
                if (gmm.cutTag[k] < 0) continue;
                D3D11_MAPPED_SUBRESOURCE m{};
                if (FAILED(imm->Map(gmm.cutSt[k].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
                const auto* u = static_cast<const uint32_t*>(m.pData); const uint32_t a = u[0], c0 = u[1], c1 = u[2], ep = u[3]; imm->Unmap(gmm.cutSt[k].Get(), 0);
                const bool f0 = gq::CutTrip(a, c0), f1 = gq::CutTrip(a, c1);
                if (ep > gmm.epSeen) { gmMergeCuts += ep - gmm.epSeen; gmm.epSeen = ep; }   // P529: from the GPU epoch (a dropped ring slot never leaves the host behind)
                if (cutLog || f0) veyra::log::info("pushcore", std::format("grain merge cut: centre {} active {} changed_w0 {} changed_w1 {} trip_w0 {} trip_w1 {} passthrough {} lag {} mergeCuts {} epoch {} host {} gated {}",
                    gmm.cutTag[k], a, c0, c1, int(f0), int(f1), int(f0 || f1), s - gmm.cutAt[k], gmMergeCuts, ep, gmm.epHost[k], int(gmm.epEn[k] && ep != gmm.epHost[k])));
                gmm.cutTag[k] = -1;
            }
            // P620g: the FULL product chain will run on this centre -> its post-warp statistic replaces this one (gate, epoch, read-back); this raw one
            // still feeds the =1 passes below (dump / the picture the chain then overwrites). CUT=raw or any other path: as HEAD.
            const bool defer = !chainWait && !grainMergeCutRaw() && grainMergeMode() == 2 && (shownUsed || !gmm.dump.empty()) && grainMergeFull() && !gm2.broken && (!gm2.init || gm2.full);   // not reached: the late fallback below
            // P632g TEST ONLY (CUT=g): the other centres read the neighbours at pixel + this centre's GPU phasecorr seed (P010, product mode, tile fits)
            const bool shift = !defer && !chainWait && grainMergeCutG() && gmm.csCutG && grainMergeMode() == 2 && gm2SeedOnly(s, vw, vh);
            if (grainMergeCutG() && !defer && !shift && ++gmm.cutGRaw <= 3) veyra::log::info("pushcore", std::format("grain merge cut guard (P632g): centre {}: CUT=g but no seed here (NV12 / small picture / no GPU seed / not mode 2): raw statistic ({} so far)", s - 1, gmm.cutGRaw));
            if (shift) imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());   // the seed stage bound its own constants
            const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU3.Get(), z);   // P529: elements 0..2 (the epoch stays)
            ID3D11ShaderResourceView* sv[3] = {gt, w0, w1}; ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()};
            ID3D11ShaderResourceView* nul[3] = {}; ID3D11UnorderedAccessView* nuu[4] = {};
            imm->CSSetShader(shift ? gmm.csCutG.Get() : gmm.csCut.Get(), nullptr, 0); imm->CSSetShaderResources(0, 3, sv); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
            ID3D11ShaderResourceView* old89[2] = {};
            if (shift) { imm->CSGetShaderResources(8, 2, old89); ID3D11ShaderResourceView* ss[2] = {gm2.sfS[0].Get(), gm2.sfS[1].Get()}; imm->CSSetShaderResources(8, 2, ss); }
            imm->Dispatch((vw + 15) / 16, (vh + 15) / 16, 1);
            if (shift) { imm->CSSetShaderResources(8, 2, old89); for (auto* v : old89) if (v) v->Release(); }
            if (!gmm.cutLogged) { gmm.cutLogged = true; veyra::log::info("pushcore", std::format("grain merge cut guard (P620g): statistic = {}", grainMergeCutRaw()
                ? "RAW neighbours everywhere (PUSHMPC_TEST_GRAIN_MERGE_CUT=raw)" : grainMergeCutG() ? "WARPED neighbours in the FULL chain; SEED-SHIFTED neighbours on the other centres (PUSHMPC_TEST_GRAIN_MERGE_CUT=g, P632g)"
                : "WARPED neighbours in the FULL chain (after the warp); raw neighbours on the other paths")); }
            if (!defer) { imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->Dispatch(1, 1, 1); }   // P529: the epoch (+1 on a trip vs w0)
            imm->CSSetShaderResources(0, 3, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
            gmm.cutPend = defer; gmm.cutPad = c.pad0; gmm.cutEpEnP = epEn;
            if (!defer) cutCopy(s);
        }
        auto pass = [&](int e, ID3D11ShaderResourceView* ti, ID3D11ShaderResourceView* t2, ID3D11UnorderedAccessView* to, ID3D11UnorderedAccessView* o) {
            ID3D11ShaderResourceView* sv[5] = {gt, w0, w1, ti, t2}; ID3D11UnorderedAccessView* uv[2] = {to, o};
            ID3D11ShaderResourceView* nul[5] = {}; ID3D11UnorderedAccessView* nuu[2] = {};
            imm->CSSetShader(gmm.cs[e].Get(), nullptr, 0); imm->CSSetShaderResources(0, 5, sv); imm->CSSetUnorderedAccessViews(0, 2, uv, nullptr); imm->Dispatch(gx, gy, 1);
            imm->CSSetShaderResources(0, 5, nul); imm->CSSetUnorderedAccessViews(0, 2, nuu, nullptr);
        };
        if (chainWait) ++gmShaders.passed;
        // P558 (bit-exact savings): gmm.out (the first last pass) is read only by the dump, so it runs only with the dump knob; all levels 0 =
        // passthrough (P525 ceiling: merge == centre byte for byte), so the shown centre stays the raw copy; the shown picture unused (no hold:
        // FG + held frames / quick VSR / ...): no merge at all. The ring, the cut statistic and the epoch above always run (the meter's shot clock).
        const bool needOut = !gmm.dump.empty();
        const bool zero = std::all_of(st, st + 6, [](double v) { return v == 0.0; });
        const bool needShown = (shownUsed && !chainWait) || needOut;
        if (needOut || (needShown && !zero)) {
            pass(0, nullptr, nullptr, gmm.tfu[0].Get(), nullptr);              // T1
            pass(1, gmm.tfs[0].Get(), nullptr, gmm.tfu[1].Get(), nullptr);     // T2 = (g, r0, r1)
            pass(2, gmm.tfs[1].Get(), nullptr, gmm.tfu[2].Get(), nullptr);     // T3
        }
        imm->CSSetShaderResources(7, 1, gmm.cutS.GetAddressOf());          // P527: the cut flag for both last passes (and the =2 crop merge)
        if (needOut) pass(3, gmm.tfs[2].Get(), gmm.tfs[1].Get(), nullptr, gmm.outU.Get());   // merged luma (dump only)
        if (needShown) {
            // P418: the centre frame as it is (chroma, padding), then the same last pass into its luma: the picture its slot gets
            imm->CopySubresourceRegion(gmm.shown.Get(), 0, 0, 0, 0, gmm.ring[(s - 1) % 3].Get(), 0, nullptr);
            if (!zero) pass(3, gmm.tfs[2].Get(), gmm.tfs[1].Get(), nullptr, gmm.shownU.Get());
            if (grainMergeMode() == 2 && gmm.nv12 && !gmm.m2Logged) { gmm.m2Logged = true; veyra::log::info("pushcore", "grain merge =2 on NV12 (8-bit, P655g): the chain runs with the GM_NV12 / GA_NV12 kernels on R8_UINT luma views; output = round(q / 4)"); }   // P655g (N10 + N13)
            if (grainMergeMode() == 2 && !chainWait) gm2Run(s, vw, vh);   // P452 TEST ONLY: the chain arm on the meter tile, pasted over the shown centre
        }
        if (gmm.cutPend) {   // P620g: the chain did not reach its post-warp statistic: the raw one (still in cutB) gets its epoch + read-back now
            ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()}; ID3D11UnorderedAccessView* nuu[4] = {};
            imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf()); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
            imm->Dispatch(1, 1, 1); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
            if (++gmm.cutLate <= 3) veyra::log::info("pushcore", std::format("grain merge cut guard (P620g): centre {}: the FULL chain did not run, raw statistic used ({} so far)", s - 1, gmm.cutLate));
            cutCopy(s);
        }
        {   // P558: one line when the work set changes (TEST ONLY knob path)
            const int ws = int(needOut) | int(needShown) << 1 | int(zero) << 2;
            if (ws != gmm.workLogged) { gmm.workLogged = ws; veyra::log::info("pushcore", std::format("grain merge work: dump pass {}, shown {}, levels {} (centre {})",
                needOut ? "on" : "off", needShown ? (zero ? "passthrough copy" : "merged") : "skipped (unused: no hold)", zero ? "all 0" : "on", s - 1)); }
        }
        gmm.merged = needShown;
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 8, oldSrv); imm->CSSetUnorderedAccessViews(0, 4, oldUav, nullptr);
        for (auto* v : oldSrv) if (v) v->Release();
        for (auto* v : oldUav) if (v) v->Release();
        ++gmm.runs;
        if (s - 1 == gmm.dumpFrame && !gmm.dump.empty() && gmm.stageState == 0 && vw >= gmm.dx + 512 && vh >= gmm.dy + 512) {
            const D3D11_BOX box{gmm.dx, gmm.dy, 0, gmm.dx + 512, gmm.dy + 512, 1};
            imm->CopySubresourceRegion(gmm.stage.Get(), 0, 0, 0, 0, gmm.out.Get(), 0, &box);
            gmm.stageState = 1; gmm.centrePts = centrePts;
        }
    }
    // ---- TEST ONLY (P452, R7b-5, PUSHMPC_TEST_GRAIN_MERGE=2): the chain arm on the meter tile (1184,554) 512 ----
    // The offline tools of P445/P449 (gpuchain, gpuwarp, gpuseed) on 512 crops of the 3 ring frames: GPU 4x4 means -> blocking read-back ->
    // PcSeedFromMeans (CPU, reference code) -> seeded neighbour -> 4-level align + 2 refine passes + pix -> GmWarp of the unseeded neighbour
    // crop -> the 4 merge passes with float Ws (GM_WSF) -> the crop's luma pasted over the shown centre at (1184,554) (outside: the =1 merge).
    // Needs PUSHMPC_TEST_GRAIN_MERGE_TILE=1 (the frame grid is R7b-6); without it =2 runs as =1 (logged once). The seed read-back WAITS
    // (the means of t+1 exist only from this submit on): a test-only stall, an open design point.
    struct Gm2Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> s; ComPtr<ID3D11UnorderedAccessView> u; uint32_t w = 0, h = 0; };
    struct Gm2Buf { ComPtr<ID3D11Buffer> b; ComPtr<ID3D11UnorderedAccessView> u; };
    struct Gm2State {
        bool init = false, broken = false, logged = false;
        float lastW = -1.0f;   // P551: the =2 crop's last uploaded band-3 sD (strength log once per change)
        ComPtr<ID3D11ComputeShader> gh, gv, bm, wb, bl, blS, pk, pkP16, pkP64, md, me, ca, fd, wc, px, qm, ci, warp, mf[4], cutW;   // P620g cutW = GmCut on float Ws
        // R7b-5e-2b (P476): the GPU phasecorr seed (kHlslPhaseCorr PC_TEX), only with D3D11 doubles + extended doubles; else the CPU seed
        bool pcGpu = false, sdPending = false; uint64_t sdFrame = 0;
        ComPtr<ID3D11ComputeShader> pcMean, pcPrep, pcFft, pcCross, pcArg, ci2, px2;
        ComPtr<ID3D11Buffer> cbP, winB, twB, pcB, pcMn, sdB[2], sdSt[2];
        ComPtr<ID3D11ShaderResourceView> winS, twS, sdS[2]; ComPtr<ID3D11UnorderedAccessView> pcBU, pcMnU, sdU[2];
        ComPtr<ID3D11ComputeShader> pcSub; ComPtr<ID3D11Buffer> sfB[2]; ComPtr<ID3D11ShaderResourceView> sfS[2]; ComPtr<ID3D11UnorderedAccessView> sfU[2];   // P641g TEST ONLY (CUT=g)
        ComPtr<ID3D11Buffer> cbA, cbM;
        ComPtr<ID3D11Texture2D> crop[3], outT, qs[3]; ComPtr<ID3D11ShaderResourceView> cropV[3]; ComPtr<ID3D11UnorderedAccessView> outU;
        Gm2Buf bq, cl, be, fm, gmd;
        // P514 (step 3a): the GA_DOUBLE align kernels (bit-exact vs the meter's CPU align, P512): Bq 8 B, Wd (C x C, 8 B) at u7, pc0/pc1 = the
        // double PEND bits, pad0 (HLSL pa0) = refine flag. Nothing sets it yet (the TEST ONLY meter driver of step 3b will); off = today's float arm.
        bool alignDbl = false, meter = false; Gm2Buf wd;   // P515: meter = the TEST ONLY GPU meter align set (gmA): align shaders + buffers only, alignDbl on
        std::deque<Gm2Tex> pool; size_t next = 0;
        uint64_t runs = 0;
        // P560 TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_FULL=1): the chain's picture size (default the 512 crop = kGm2C); full = the frame-wide arm, meS = the strided median stand-in
        uint32_t cw = 512, ch = 512; bool full = false, medLogged = false; uint64_t splits = 0; bool splitLogged = false;   /* P619g */ ComPtr<ID3D11ComputeShader> meS;
        // P584g TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_CROP_XY="x y"): the crop / seed-tile origin (unset = kGm2X, kGm2Y = today); set once before the first init
        uint32_t cx = 1184, cy = 554; bool cxySet = false;
        // P609g TEST ONLY: the FULLDUMP prefix while the dump frame's chain runs (else empty): gm2Chain appends every pick's Call to <prefix>.calls<n>.bin
        std::string callDump;
    } gm2, gmA;   // P515: gmA = the TEST ONLY GPU meter align set (PUSHMPC_TEST_GPU_METER_ALIGN=1; gmAInit), own shaders, buffers and pool
    static constexpr uint32_t kGm2X = 1184, kGm2Y = 554, kGm2C = 512;
    static constexpr int kGm2RC = 8, kGm2RF = 4;   // search radius at the coarsest level / the finer levels (gm2Run's rf, <= RC: Bq holds 17^2 offsets)
    // P515 (step 3b part 1, TEST ONLY): the meter path's align set: double kernels (bit-exact vs the meter's CPU align, P512), RC/RF = the meter's
    // (kMeterRC / kMeterRF). Created on first use under the knob; P516: gmADrive = the one-tile gate (origin, stacked-texture source, read-back).
    bool gmAInit() { if (gmA.init) return true; if (gmA.broken) return false; gmA.meter = true; gmA.alignDbl = true; return gm2Init(gmA); }
    Gm2Tex& gm2Mk(uint32_t w, uint32_t h, DXGI_FORMAT f) { return gm2Mk(gm2, w, h, f); }
    Gm2Tex& gm2Mk(Gm2State& g, uint32_t w, uint32_t h, DXGI_FORMAT f) {   // the same call order every frame -> the same textures
        if (g.next < g.pool.size()) return g.pool[g.next++];
        Gm2Tex& r = g.pool.emplace_back(); r.w = w; r.h = h; ++g.next;
        D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(d11->CreateTexture2D(&d, nullptr, &r.t)) || FAILED(d11->CreateShaderResourceView(r.t.Get(), nullptr, &r.s)) || FAILED(d11->CreateUnorderedAccessView(r.t.Get(), nullptr, &r.u))) g.broken = true;
        return r;
    }
    // the align + merge set. P515: g.meter = the TEST ONLY meter align set (no merge passes); g.alignDbl = the GA_DOUBLE kernels; g.full = with the frame-wide median
    // P655g (R3b / N10): an NV12 stream: GA_NV12 (GaCodesIn reads 8-bit luma, code << 2) and GM_NV12 (8-bit in x4, round(q / 4) out); P010 and the meter sets: neither
    std::vector<pushmpc::shaders::Want> gm2Shaders(Gm2State& g, bool nv) const {
        namespace gq = pushmpc::grainmerge;
        const char* al = g.alignDbl ? "GA_DOUBLE" : nv ? "GA_NV12" : nullptr; const char* mn = nv ? "GM_NV12" : nullptr;
        std::vector<pushmpc::shaders::Want> l;
        const struct { const char* ep; ComPtr<ID3D11ComputeShader>* o; } set[] = {{"GaGaussH", &g.gh}, {"GaGaussV", &g.gv}, {"GaBmean", &g.bm}, {"GaWarpBil", &g.wb},
            {"GaBlock", &g.bl}, {"GaPick", &g.pk}, {"GaMed3", &g.md}, {"GaMedian", &g.me}, {"GaCand", &g.ca}, {"GaField", &g.fd}, {"GaWarpBic", &g.wc},
            {"GaPix", &g.px}, {"GaQuarterMean", &g.qm}, {"GaCodesIn", &g.ci}};
        for (const auto& e : set) l.push_back({gq::kHlslAlign, e.ep, {{al, "1"}}, e.o});
        if (!g.alignDbl) {   // P562 B1 / P564 A2 (float set)
            l.push_back({gq::kHlslAlign, "GaBlockS", {{gmBlockPerturb() ? "GA_BLK_PERTURB" : nullptr, "1"}}, &g.blS});
            l.push_back({gq::kHlslAlign, "GaPickP", {{"GA_PK_L", "16"}}, &g.pkP16}); l.push_back({gq::kHlslAlign, "GaPickP", {{"GA_PK_L", "64"}}, &g.pkP64});
        }
        if (!g.meter) {
            l.push_back({gq::kHlsl, "GmWarp", {{mn, "1"}}, &g.warp});
            for (int i = 0; i < 4; ++i) l.push_back({gq::kHlsl, kGmPasses[i], {{"GM_WSF", "1"}, {mn, "1"}}, &g.mf[i]});
            l.push_back({gq::kHlsl, "GmCut", {{"GM_WSF", "1"}, {mn, "1"}}, &g.cutW});   // P620g
        }
        if (g.full) l.push_back({gq::kHlslAlign, "GaMedian", {{grainMergeMedExact() ? "GA_MED_EXACT" : "GA_MED_STRIDE", "1"}}, &g.meS});   // P560 / P588g
        return l;
    }
    std::vector<pushmpc::shaders::Want> gm2SeedShaders(Gm2State& g, bool nv) const {   // the GPU phasecorr seed (D3D11 doubles); P518: the double set's seeded kernels also GA_DOUBLE
        namespace gq = pushmpc::grainmerge;
        const char* sd = g.alignDbl ? "GA_DOUBLE" : nv ? "GA_NV12" : nullptr;
        std::vector<pushmpc::shaders::Want> l;
        const struct { const char* ep; ComPtr<ID3D11ComputeShader>* o; } set[] = {{"PcMean", &g.pcMean}, {"PcPrep", &g.pcPrep}, {"PcFft", &g.pcFft}, {"PcCross", &g.pcCross}, {"PcArg", &g.pcArg}, {"PcSub", &g.pcSub}};
        for (const auto& e : set) if (std::strcmp(e.ep, "PcSub") != 0 || grainMergeCutG()) l.push_back({gq::kHlslPhaseCorr, e.ep, {{"PC_TEX", "1"}}, e.o});   // P644g: PcSub only with CUT=g
        l.push_back({gq::kHlslAlign, "GaCodesIn", {{"GA_SD_SEED", "1"}, {sd, "1"}}, &g.ci2}); l.push_back({gq::kHlslAlign, "GaPix", {{"GA_SD_SEED", "1"}, {sd, "1"}}, &g.px2});
        return l;
    }
    static bool gmBlockPerturb() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_BLOCK_PERTURB", "1"); return on; }   // P564 TEST ONLY negative control
    bool gm2Init(Gm2State& g) {   // P515: the state is a parameter (gm2 = the =2 arm, float; gmA = the TEST ONLY meter align set, double)
        namespace gq = pushmpc::grainmerge;
        auto bad = [&](const char* what, HRESULT hr) { veyra::log::warn("pushcore", std::format("{}: {} failed 0x{:08x}, {} off", g.meter ? "TEST ONLY GPU meter align" : "grain merge =2", what, uint32_t(hr), g.meter ? "the CPU meter align stays" : "chain arm")); g.broken = true; return false; };
        HRESULT hr = S_OK;
        const bool dbl = d11Doubles(), nv = !g.meter && gmm.nv12;
        if (g.meter && !dbl) { veyra::log::info("pushcore", "TEST ONLY GPU meter align: no D3D11 (extended) doubles, the CPU meter align stays"); g.broken = true; return false; }
        const auto t0 = Clock::now();
        if (const char* e = pushmpc::shaders::Create(d11.Get(), "PushCoreGrain", gm2Shaders(g, nv), hr)) return bad(e, hr);
        const double shaderMs = msSince(t0);
        {   // P564 TEST ONLY: name the block-sum and pick kernels of this set (A/B runs self-evident)
            const bool bo = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_BLOCK_OLD"); return e && std::strcmp(e, "1") == 0; }();
            const bool po = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_PICK_OLD"); return e && std::strcmp(e, "1") == 0; }();
            veyra::log::info("pushcore", std::format("TEST ONLY grain align kernels ({}): block sums {}; pick {}", g.alignDbl ? "double meter set" : g.meter ? "float meter control set" : "float merge set",
                g.alignDbl ? "GaBlock (double)" : bo ? "GaBlock OLD (PUSHMPC_TEST_GRAIN_BLOCK_OLD=1; GaBlockS for none)" : gmBlockPerturb() ? "GaBlockS PERTURBED +1 ulp (PUSHMPC_TEST_GRAIN_BLOCK_PERTURB=1, negative control)" : "GaBlockS (group-shared, R 1..8; GaBlock above R 8)",
                g.alignDbl ? "GaPick (double)" : po ? "GaPick OLD serial (PUSHMPC_TEST_GRAIN_PICK_OLD=1)" : "GaPickP parallel at <= 16384 cells per dispatch (64 lanes at nn > 128, 16 at nn > 32); serial GaPick above 16384 cells and at R <= 2"));
        }
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::AlignConsts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &g.cbA))) return bad("align constants", hr);
        bd.ByteWidth = sizeof(gq::Consts); if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &g.cbM))) return bad("merge constants", hr);
        const uint32_t C = kGm2C, T = (g.cw / 8) * (g.ch / 8);   // P560: the chain's size (512 x 512 = the crop unless the FULL knob)
        auto mkb = [&](Gm2Buf& r, UINT n, UINT stride) { D3D11_BUFFER_DESC d{}; d.ByteWidth = n * stride; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; d.StructureByteStride = stride;
            return SUCCEEDED(hr = d11->CreateBuffer(&d, nullptr, &r.b)) && SUCCEEDED(hr = d11->CreateUnorderedAccessView(r.b.Get(), nullptr, &r.u)); };
        if (!mkb(g.bq, 289 * T, g.alignDbl ? 8 : 4) || (g.alignDbl && !mkb(g.wd, C * C, 8)) || !mkb(g.cl, T, 16) || !mkb(g.be, T, 16) || !mkb(g.fm, T, 8) || !mkb(g.gmd, 1, 8)) return bad("align buffers", hr);
        if (!g.meter) {   // P515: the meter set = the align shaders, constants and buffers (its source is the capture); P518: + the phasecorr objects below
        D3D11_TEXTURE2D_DESC d{}; d.Width = C; d.Height = C; d.MipLevels = 1; d.ArraySize = 1; d.Format = nv ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010; d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;   // P655g: NV12 crops = the luma plane as R8_UINT
        for (int k = 0; k < 3; ++k) if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.crop[k])) || FAILED(hr = d11->CreateShaderResourceView(g.crop[k].Get(), &rv, &g.cropV[k]))) return bad("crop", hr);
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        { D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
          if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.outT)) || FAILED(hr = d11->CreateUnorderedAccessView(g.outT.Get(), &uv, &g.outU))) return bad("crop out", hr); }
        d.Width = C / 4; d.Height = C / 4; d.Format = DXGI_FORMAT_R32_FLOAT; d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (int k = 0; k < 3; ++k) if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.qs[k]))) return bad("means staging", hr);
        }   // !g.meter
        {   // R7b-5e-2b (P476): the GPU seed iff doubles + extended doubles (and not PUSHMPC_TEST_GRAIN_MERGE_CPUSEED=1); any failure -> the CPU seed
            const char* ce = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_CPUSEED"); const bool forceCpu = !g.meter && ce && std::strcmp(ce, "1") == 0;
            const char* why = !dbl ? "no D3D11 (extended) doubles" : forceCpu ? "PUSHMPC_TEST_GRAIN_MERGE_CPUSEED=1" : nullptr;
            if (!why) {
                const int n = int(C / 4); std::vector<double> wtab, tw; gq::PcPhaseCorrTables(n, wtab, tw);
                auto mks = [&](ComPtr<ID3D11Buffer>& b, ComPtr<ID3D11ShaderResourceView>* s, ComPtr<ID3D11UnorderedAccessView>* u, UINT cnt, UINT stride, const void* init) {
                    D3D11_BUFFER_DESC bd2{}; bd2.ByteWidth = cnt * stride; bd2.Usage = init ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
                    bd2.BindFlags = (s ? D3D11_BIND_SHADER_RESOURCE : 0) | (u ? D3D11_BIND_UNORDERED_ACCESS : 0); bd2.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd2.StructureByteStride = stride;
                    D3D11_SUBRESOURCE_DATA sd{init, 0, 0};
                    return SUCCEEDED(hr = d11->CreateBuffer(&bd2, init ? &sd : nullptr, &b)) && (!s || SUCCEEDED(hr = d11->CreateShaderResourceView(b.Get(), nullptr, s->ReleaseAndGetAddressOf())))
                        && (!u || SUCCEEDED(hr = d11->CreateUnorderedAccessView(b.Get(), nullptr, u->ReleaseAndGetAddressOf()))); };
                D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DEFAULT; cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                D3D11_BUFFER_DESC sbd{}; sbd.ByteWidth = 16; sbd.Usage = D3D11_USAGE_STAGING; sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (const char* e = pushmpc::shaders::Create(d11.Get(), "PushCoreGrain", gm2SeedShaders(g, nv), hr)) why = e;
                else if (FAILED(hr = d11->CreateBuffer(&cbd, nullptr, &g.cbP))) why = "phasecorr constants";
                else if (!mks(g.winB, &g.winS, nullptr, UINT(n), 16, wtab.data()) || !mks(g.twB, &g.twS, nullptr, UINT(2 * (n - 1)), 16, tw.data())
                    || !mks(g.pcB, nullptr, &g.pcBU, UINT(3 * n * n), 16, nullptr) || !mks(g.pcMn, nullptr, &g.pcMnU, 2, 8, nullptr)
                    || !mks(g.sdB[0], &g.sdS[0], &g.sdU[0], 1, 16, nullptr) || !mks(g.sdB[1], &g.sdS[1], &g.sdU[1], 1, 16, nullptr)
                    || (grainMergeCutG() && (!mks(g.sfB[0], &g.sfS[0], &g.sfU[0], 1, 16, nullptr) || !mks(g.sfB[1], &g.sfS[1], &g.sfU[1], 1, 16, nullptr)))) why = "phasecorr buffers";   // P644g: sfB only with CUT=g
                else if (FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[0])) || FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[1]))) why = "seed staging";
                else g.pcGpu = true;
            }
            if (g.meter) veyra::log::info("pushcore", g.pcGpu ? std::string(g.alignDbl ? "TEST ONLY GPU meter align: the GPU seed objects are ready (double set)" : "TEST ONLY GPU meter align: the GPU seed objects are ready (float control set)")
                : std::format("TEST ONLY GPU meter align: no GPU seed objects: {} (0x{:08x})", why ? why : "?", uint32_t(hr)));
            else veyra::log::info("pushcore", g.pcGpu ? std::string("grain merge =2: the seed is the GPU phasecorr (double), no CPU wait")
                : std::format("grain merge =2: the seed is the CPU phasecorr (waits on the means): {} (0x{:08x})", why, uint32_t(hr)));
        }
        g.init = true;
        if (g.meter) return true;
        veyra::log::info("pushcore", std::format("grain merge: the chain starts after {} picture(s) passed through unchanged; its shaders: {:.0f} ms of compiling {}, {:.1f} ms to create here, {:.1f} ms with the rest of the setup",
            gmShaders.passed, gmShaders.base->compileMs + gmShaders.chain->compileMs, grainShadersNow() ? "in the background (TEST ONLY knob: all of it here instead)" : "in the background", shaderMs, msSince(t0)));
        veyra::log::info("pushcore", std::format("TEST ONLY PUSHMPC_TEST_GRAIN_MERGE=2: the chain arm (seed, GPU align, GPU warp, merge) on the tile ({},{}) {}; the rest of the centre frame as =1", g.cx, g.cy, C));
        return true;
    }
    bool gm2Init() { return gm2Init(gm2); }
    // P516 (step 3b part 2): the align chain factored out of gm2Run, on any state: seeded neighbour codes -> centre / neighbour pyramids ->
    // levels 3..0 -> 2 refine passes -> GaPix (+ seed) into fl[n] (C x C RG32, n = 0 / 1 = the neighbours src[1] / src[2]). src[k] + (oy[k], ox[k])
    // = the source of crop k (0 = centre); only GaCodesIn reads the origin. seed: the integer seeds in the constants, or null = the =2 arm's GPU
    // seed (Sd at t4, ci2 / px2). centre: the centre's unseeded codes if the caller has them (the =2 arm), else made here. The caller saves and
    // restores the CS state and sets g.next. The =2 arm (gm2) runs the same code, the same calls and pool order as before P516.
    // P588g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_MEDDUMP=path (FULL arm): the chain runs' Fm (the previous level's field) and Gm (the median candidate)
    // per neighbour and level (the first 40 runs), appended as {u32 n, l, PNY, PNX; float2 Fm[PNY*PNX]; float2 Gm} after the median dispatch (blocking Map: a test-only stall)
    void gm2MedDump(Gm2State& g, int n, int l, uint32_t pny, uint32_t pnx) {
        static const char* path = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_MEDDUMP"); static int left = 6 * 40;   // the first 40 chain runs (both neighbours, levels 2..0)
        if (!path || !*path || left <= 0) return; const bool say = left > 6 * 40 - 6; --left;
        const uint32_t N = pny * pnx; std::vector<uint32_t> rec{uint32_t(n), uint32_t(l), pny, pnx}; rec.resize(4 + 2 * N + 2);
        auto rd = [&](ID3D11Buffer* b, UINT bytes, void* dst) { D3D11_BUFFER_DESC d{}; d.ByteWidth = bytes; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Buffer> s; if (FAILED(d11->CreateBuffer(&d, nullptr, &s))) return false; D3D11_BOX bx{0, 0, 0, bytes, 1, 1};
            imm->CopySubresourceRegion(s.Get(), 0, 0, 0, 0, b, 0, &bx); D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(imm->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
            std::memcpy(dst, m.pData, bytes); imm->Unmap(s.Get(), 0); return true; };
        if (!rd(g.fm.b.Get(), N * 8, rec.data() + 4) || !rd(g.gmd.b.Get(), 8, rec.data() + 4 + 2 * N)) { veyra::log::warn("pushcore", "TEST ONLY grain median dump: read-back failed"); return; }
        if (FILE* f = std::fopen(path, "ab")) { std::fwrite(rec.data(), 4, rec.size(), f); std::fclose(f); }
        if (say) veyra::log::info("pushcore", std::format("TEST ONLY grain median dump: neighbour {} level {} ({} x {} tiles) written (first run; up to 40 runs)", n, l, pnx, pny));
    }
    // P594g TEST ONLY (MEDSYN=1): overwrite Fm (N float2) with distinct values (rank - N/2) / 16 + (rank^2 mod 97 + c) / 4096 + offset (uneven), shuffled per component by a fixed LCG
    void gm2MedSyn(Gm2State& g, int n, int l, uint32_t N) {
        static int left = 6 * 40; static int no = 0; if (left <= 0) return; --left; const int r = no++;
        std::vector<float> v(size_t(N) * 2); uint64_t st = 0x9E3779B97F4A7C15ull ^ (uint64_t(r) << 20) ^ (uint64_t(n) << 8) ^ uint64_t(l);
        auto rnd = [&] { st = st * 6364136223846793005ull + 1442695040888963407ull; return uint32_t(st >> 33); };
        for (int c = 0; c < 2; ++c) { std::vector<float> a(N); const float off = float(int(rnd() % 64u) - 32) / 8.0f;
            for (uint32_t i = 0; i < N; ++i) a[i] = float(int(i) - int(N / 2)) / 16.0f + float((uint64_t(i) * i) % 97u + uint32_t(c)) / 4096.0f + off;   // strictly increasing, uneven spacing
            for (uint32_t i = N; i > 1; --i) std::swap(a[i - 1], a[rnd() % i]);
            for (uint32_t i = 0; i < N; ++i) v[size_t(i) * 2 + c] = a[i]; }
        D3D11_BOX bx{0, 0, 0, N * 8, 1, 1}; imm->UpdateSubresource(g.fm.b.Get(), 0, &bx, v.data(), 0, 0);
        if (r == 0) veyra::log::info("pushcore", std::format("TEST ONLY grain median KNOWN-ANSWER field (MEDSYN=1): Fm overwritten with {} distinct shuffled values per component before the median (first 40 runs; output invalid)", N));
    }
    void gm2Chain(Gm2State& g, ID3D11ShaderResourceView* const src[3], const unsigned oy[3], const unsigned ox[3], Gm2Tex* centre, const int (*seed)[2], int rf, Gm2Tex* fl[2]) {
        namespace gq = pushmpc::grainmerge;
        const uint32_t W = g.cw, H = g.ch; rf = std::clamp(rf, 1, kGm2RC);   // P560: W x H = the chain's size (the 512 crop unless FULL)
        const UINT nu = g.alignDbl ? 8 : 7;
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, ID3D11ShaderResourceView* p, ID3D11ShaderResourceView* su,
                       ID3D11UnorderedAccessView* ao, ID3D11UnorderedAccessView* po, UINT gx, UINT gy, UINT gz) {
            imm->UpdateSubresource(g.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, g.cbA.GetAddressOf());
            ID3D11ShaderResourceView* sv[4] = {a, b, p, su}; ID3D11UnorderedAccessView* uv[8] = {ao, g.bq.u.Get(), g.cl.u.Get(), g.be.u.Get(), g.fm.u.Get(), po, g.gmd.u.Get(), g.wd.u.Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, nu, uv, nullptr); imm->Dispatch(gx, gy, gz); ++gmPD; ++gmPU; gmPG += uint64_t(gx) * gy * gz;   // P545 counts
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, nu, nuu, nullptr);
        };
        auto dset = [&](gq::AlignConsts& c, double lam, int refine) {   // notes-p512 gpuchain dset(): the double PEND bits + the refine flag
            if (!g.alignDbl) return; const double p = 1e-3 + lam * 256.0; uint64_t u; std::memcpy(&u, &p, 8); c.pc0 = unsigned(u); c.pc1 = unsigned(u >> 32); c.pad0 = refine;
        };
        static const bool blOld = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_BLOCK_OLD"); return e && std::strcmp(e, "1") == 0; }();   // P562 TEST ONLY: the old GaBlock (A/B)
        auto bS = [&](int R) { return !g.alignDbl && !blOld && g.blS && R >= 1 && R <= 8; };   // P562 B1: group-shared block sums (bit-identical)
        static const bool pkOld = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_PICK_OLD"); return e && std::strcmp(e, "1") == 0; }();   // P564 TEST ONLY: the serial GaPick (A/B)
        auto pick = [&](const gq::AlignConsts& c, ID3D11ShaderResourceView* pc, uint32_t nx, uint32_t ny, int R) {   // P564 A2: parallel pick (bit-identical)
            // P565: GaPickP only on dispatches with few cells (4K L3/L2); serial GaPick fills the GPU above that (P564 profile: L1 32K cells 1.07x, L0 130K 2.5x slower parallel)
            constexpr uint64_t kPkMaxCells = 16384;
            const int nn = (2 * R + 1) * (2 * R + 1); const uint32_t L = (uint64_t(nx) * ny <= kPkMaxCells) ? (nn > 128 ? 64u : nn > 32 ? 16u : 0u) : 0u;
            ID3D11ComputeShader* cs = (!g.alignDbl && !pkOld && L) ? (L == 64 ? g.pkP64.Get() : g.pkP16.Get()) : nullptr;
            {   // P565 TEST ONLY: name the pick kernel once per (set, cells, R): the per-level choice is visible in the log
                static std::mutex mx; static std::set<std::tuple<int, uint32_t, uint32_t, int>> seen;
                const int set = g.alignDbl ? 2 : g.meter ? 1 : 0; std::lock_guard<std::mutex> lk(mx);
                if (seen.size() < 64 && seen.insert({set, nx, ny, R}).second)
                    veyra::log::info("pushcore", std::format("TEST ONLY grain pick ({}): {}x{} = {} cells, R {}: {}", set == 2 ? "double meter set" : set == 1 ? "float meter control set" : "float merge set",
                        nx, ny, uint64_t(nx) * ny, R, cs ? std::format("GaPickP {} lanes (<= {} cells)", L, kPkMaxCells) : g.alignDbl ? std::string("GaPick (double)") : pkOld ? std::string("GaPick serial (PUSHMPC_TEST_GRAIN_PICK_OLD=1)") : std::format("GaPick serial ({})", nn > 32 ? std::format("> {} cells", kPkMaxCells) : std::string("R <= 2"))));
            }
            if (!cs) { run(g.pk.Get(), c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, (nx + 7) / 8, (ny + 7) / 8, 1); return; }
            const uint32_t G = (nx * ny + (64 / L) - 1) / (64 / L);
            run(cs, c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, std::min<uint32_t>(G, 32768u), (G + 32767u) / 32768u, 1);
        };
        auto R32 = DXGI_FORMAT_R32_FLOAT, RG32 = DXGI_FORMAT_R32G32_FLOAT;
        auto codes = [&](int k, int sy, int sx) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false); c.SY = float(sy); c.SX = float(sx); c.OY = oy[k]; c.OX = ox[k];
            Gm2Tex& o = gm2Mk(g, W, H, R32); run(g.ci.Get(), c, nullptr, nullptr, nullptr, src[k], o.u.Get(), nullptr, (W + 7) / 8, (H + 7) / 8, 1); return o; };
        auto gauss = [&](const Gm2Tex& i) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(i.h, i.w, 1, 0, 1, 0, false); Gm2Tex& t = gm2Mk(g, i.w, i.h, R32); Gm2Tex& o = gm2Mk(g, i.w, i.h, R32);
            run(g.gh.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, t.u.Get(), nullptr, (i.w + 7) / 8, (i.h + 7) / 8, 1); run(g.gv.Get(), c, t.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, (i.w + 7) / 8, (i.h + 7) / 8, 1); return o; };
        auto bmean = [&](const Gm2Tex& i) -> Gm2Tex& { uint32_t w = i.w / 2, h = i.h / 2; gq::AlignConsts c = gq::MakeAlignConsts(h, w, 1, 0, 1, 0, false); Gm2Tex& o = gm2Mk(g, w, h, R32);
            run(g.bm.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, (w + 7) / 8, (h + 7) / 8, 1); return o; };
        gmPMark(3);   // P545 TEST ONLY profile marks (no-op unless on)
        if (!centre) centre = &codes(0, 0, 0);
        // the seeded inputs: GPU seed straight from Sd (t4, GA_SD_SEED) or the integers in the constants
        auto codesS = [&](int n) -> Gm2Tex& {
            if (seed) return codes(1 + n, seed[n][0], seed[n][1]);
            gq::AlignConsts c = gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false); c.OY = oy[1 + n]; c.OX = ox[1 + n]; Gm2Tex& o = gm2Mk(g, W, H, R32); ID3D11ShaderResourceView* s4 = g.sdS[n].Get();
            imm->CSSetShaderResources(4, 1, &s4); run(g.ci2.Get(), c, nullptr, nullptr, nullptr, src[1 + n], o.u.Get(), nullptr, (W + 7) / 8, (H + 7) / 8, 1);
            imm->CSSetShaderResources(4, 1, nul); return o; };
        // P609g TEST ONLY (FULLDUMP dump frame only): Call (k, bv, sv) per tile after each pick -> <prefix>.calls<n>.bin in the reference's --alignf layout
        // {int32 ny, nx, R; int32 k[T]; f32 bv[T]; f32 sv[T]} (blocking read-back: a test-only stall); the first record of a neighbour truncates its file
        bool cdFirst[2] = {true, true};
        auto callDump = [&](int n, uint32_t ny, uint32_t nx, int R) { if (g.callDump.empty()) return; const uint32_t T = ny * nx; std::vector<float> v(size_t(T) * 4);
            D3D11_BUFFER_DESC d{}; d.ByteWidth = T * 16; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ComPtr<ID3D11Buffer> st; bool ok = SUCCEEDED(d11->CreateBuffer(&d, nullptr, &st));
            if (ok) { D3D11_BOX bx{0, 0, 0, T * 16, 1, 1}; imm->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, g.cl.b.Get(), 0, &bx); D3D11_MAPPED_SUBRESOURCE m{};
                ok = SUCCEEDED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)); if (ok) { std::memcpy(v.data(), m.pData, size_t(T) * 16); imm->Unmap(st.Get(), 0); } }
            if (!ok) { veyra::log::warn("pushcore", "TEST ONLY grain pick dump (P609g): read-back failed"); return; }
            std::vector<int32_t> k(T); std::vector<float> bv(T), sv(T); for (uint32_t t = 0; t < T; ++t) { k[t] = int32_t(v[size_t(t) * 4]); bv[t] = v[size_t(t) * 4 + 1]; sv[t] = v[size_t(t) * 4 + 2]; }
            if (FILE* f = std::fopen((g.callDump + ".calls" + std::to_string(n) + ".bin").c_str(), cdFirst[n] ? "wb" : "ab")) { const int32_t h[3] = {int32_t(ny), int32_t(nx), R};
                std::fwrite(h, 4, 3, f); std::fwrite(k.data(), 4, T, f); std::fwrite(bv.data(), 4, T, f); std::fwrite(sv.data(), 4, T, f); std::fclose(f); cdFirst[n] = false; } };
        // P619g (R3a item 2): the FULL chain is cut into submits (imm->Flush) per dispatch group: centre pyramid, each neighbour pyramid, each level,
        // each refine iteration, the pix pass. Output unchanged (a Flush only hands the queued work to the GPU). PUSHMPC_TEST_GRAIN_MERGE_NOSPLIT=1 = one submit (A/B for R2).
        static const bool noSplit = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_NOSPLIT"); return e && std::strcmp(e, "1") == 0; }();
        auto split = [&] { if (g.full && !noSplit) { imm->Flush(); ++g.splits; } };
        // the centre pyramid (once), then per neighbour: seeded neighbour pyramid, align chain, refine, pix + seed
        Gm2Tex* lt[4]; lt[0] = &gauss(*centre); for (int l = 1; l < 4; ++l) lt[l] = &bmean(gauss(*lt[l - 1]));
        split();
        for (int n = 0; n < 2; ++n) {
            gmPMark(3);
            Gm2Tex* ln[4]; ln[0] = &gauss(codesS(n)); for (int l = 1; l < 4; ++l) ln[l] = &bmean(gauss(*ln[l - 1]));
            split();
            for (int l = 3; l >= 0; --l) {
                gmPMark(7 - l);
                const uint32_t lw = lt[l]->w, lh = lt[l]->h; const gq::AlignConsts c0 = gq::MakeAlignConsts(lh, lw, 4, 1.0, 0.98, 0, false);   // P560: per-axis (crop: 512 >> l both)
                const int nc = l == 3 ? 1 : 3; Gm2Tex* P[3] = {};
                if (l == 3) { P[0] = &gm2Mk(g, c0.NX, c0.NY, RG32); const float z[4] = {}; imm->ClearUnorderedAccessViewFloat(P[0]->u.Get(), z); ++gmPCp; }
                else {
                    gmPS(l, 0);
                    if (g.full) {   // P560 TEST ONLY stand-in: the median of a strided subsample (<= 1024 tiles, one group); P588g: MEDIAN=exact = the exact median of all N
                        gq::AlignConsts cs = c0; const uint32_t N = c0.PNY * c0.PNX; cs.pa1 = (N + 1023) / 1024;
                        if (!g.medLogged) veyra::log::info("pushcore", grainMergeMedExact() ? std::format("grain merge FULL: EXACT median at level {}: {} tiles (radix select, one group)", l, N)
                            : std::format("grain merge FULL: median STAND-IN at level {}: {} tiles, stride {}, {} samples", l, N, cs.pa1, (N + cs.pa1 - 1) / cs.pa1));
                        if (l == 0) g.medLogged = true;
                        if (grainMergeMedSyn()) gm2MedSyn(g, n, l, N);   // P594g TEST ONLY known-answer field
                        run(g.meS.Get(), cs, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, 1, 1, 1);
                        gm2MedDump(g, n, l, c0.PNY, c0.PNX); }
                    else run(g.me.Get(), c0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, 1, 1, 1);
                    gmPS(l, 1); for (int k = 0; k < 3; ++k) { P[k] = &gm2Mk(g, c0.NX, c0.NY, RG32); gq::AlignConsts cc = c0; cc.CI = k;
                        run(g.ca.Get(), cc, nullptr, nullptr, nullptr, nullptr, nullptr, P[k]->u.Get(), (c0.NX + 7) / 8, (c0.NY + 7) / 8, 1); }
                }
                for (int k = 0; k < nc; ++k) {   // search (gpuchain's): warp_bil by the candidate, block sums, pick
                    const int R = l == 3 ? kGm2RC : rf, nn = 2 * R + 1; gq::AlignConsts c = gq::MakeAlignConsts(lh, lw, R, l == 3 ? 0.0 : 1.0, 0.98, k, l == 0); dset(c, l == 3 ? 0.0 : 1.0, 0);
                    Gm2Tex& wn = gm2Mk(g, lw, lh, R32);
                    gmPS(l, 2); run(g.wb.Get(), c, nullptr, ln[l]->s.Get(), P[k]->s.Get(), nullptr, wn.u.Get(), nullptr, (lw + 7) / 8, (lh + 7) / 8, 1);
                    gmPS(l, 3); if (bS(R)) run(g.blS.Get(), c, lt[l]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (lw / 8 + 7) / 8, (lh / 8 + 7) / 8, 1);
                    else run(g.bl.Get(), c, lt[l]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (lw / 8 + 7) / 8, (lh / 8 + 7) / 8, UINT(nn * nn));
                    gmPS(l, 4); pick(c, P[k]->s.Get(), c.NX, c.NY, R); callDump(n, c.NY, c.NX, R);
                }
                const gq::AlignConsts cm = gq::MakeAlignConsts(lh, lw, 1, 0, 1, 0, false);
                gmPS(l, 5); run(g.md.Get(), cm, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, (cm.NX + 7) / 8, (cm.NY + 7) / 8, 1);
                split();
            }
            gmPMark(8);
            gq::AlignConsts cr = gq::MakeAlignConsts(H, W, 1, 0.0, 1.0, 0, true); dset(cr, 0.0, 1); const uint32_t NY = cr.NY, NX = cr.NX;
            Gm2Tex* Fc = &gm2Mk(g, NX, NY, RG32); { gq::AlignConsts c = cr; c.CI = 0; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fc->u.Get(), (NX + 7) / 8, (NY + 7) / 8, 1); }
            for (int it = 0; it < 2; ++it) {
                Gm2Tex& wn = gm2Mk(g, W, H, R32);
                run(g.wc.Get(), cr, nullptr, ln[0]->s.Get(), Fc->s.Get(), nullptr, wn.u.Get(), nullptr, (W + 7) / 8, (H + 7) / 8, 1);
                if (bS(1)) run(g.blS.Get(), cr, lt[0]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (W / 8 + 7) / 8, (H / 8 + 7) / 8, 1);
                else run(g.bl.Get(), cr, lt[0]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (W / 8 + 7) / 8, (H / 8 + 7) / 8, 9);
                pick(cr, Fc->s.Get(), NX, NY, 1); callDump(n, NY, NX, 1);
                Gm2Tex& Fn = gm2Mk(g, NX, NY, RG32); gq::AlignConsts c = cr; c.CI = 1; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fn.u.Get(), (NX + 7) / 8, (NY + 7) / 8, 1); Fc = &Fn;
                split();
            }
            gmPMark(9);
            fl[n] = &gm2Mk(g, W, H, RG32); gq::AlignConsts cp = cr;
            if (seed) { cp.SY = float(seed[n][0]); cp.SX = float(seed[n][1]); run(g.px.Get(), cp, nullptr, nullptr, Fc->s.Get(), nullptr, nullptr, fl[n]->u.Get(), (W + 7) / 8, (H + 7) / 8, 1); }
            else { ID3D11ShaderResourceView* s4 = g.sdS[n].Get(); imm->CSSetShaderResources(4, 1, &s4);
                run(g.px2.Get(), cp, nullptr, nullptr, Fc->s.Get(), nullptr, nullptr, fl[n]->u.Get(), (W + 7) / 8, (H + 7) / 8, 1); imm->CSSetShaderResources(4, 1, nul); }
            split();
        }
    }
    // P516 (step 3b part 2, TEST ONLY, PUSHMPC_TEST_GPU_METER_ALIGN=1): once per process, the first triplet whose staging reaches state 2: tile
    // kGmATile of it through the meter's CPU align (ref::fe::phasecorr + align, RC/RF = kMeterRC/kMeterRF, run here on the staging read with a
    // blocking Map: a test-only stall) and through gm2Chain on gmA (double kernels) from the DEFAULT copy (dsrv) with the CPU's integer seeds;
    // the flows (fy, fx per pixel, neighbour slot 0 then slot 2) compared bit for bit and logged; PUSHMPC_TEST_GPU_METER_ALIGN_DUMP=path writes
    // path.gpu / path.cpu / path.gpu4 (the negative control: the same chain with RF 4). The worker's own CPU meter is unchanged.
    // P517: PUSHMPC_TEST_GPU_METER_ALIGN_TILES = "all" (tiles 0..15) or a list of tile numbers (unset: tile 5, P516); _TRIPLETS = N (default 1):
    // the first N triplets whose staging reaches state 2. With TILES set, the dumps are per tile: path.s<shot>.p<triplet>.t<j>.<ext>.
    static constexpr int kGmATile = 5;
    static const std::vector<int>& gmATiles() { static const std::vector<int> v = [] { std::vector<int> r; const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TILES");
        if (!e || !*e) { r.push_back(kGmATile); return r; }
        if (std::string(e) == "all") { for (int j = 0; j < pushmpc::grainmeter::kGrid * pushmpc::grainmeter::kGrid; ++j) r.push_back(j); return r; }
        for (const char* p = e; *p;) { char* q = nullptr; const long v2 = std::strtol(p, &q, 10); if (q == p) { ++p; continue; }
            if (v2 >= 0 && v2 < pushmpc::grainmeter::kGrid * pushmpc::grainmeter::kGrid) r.push_back(int(v2)); p = q; }
        if (r.empty()) r.push_back(kGmATile); return r; }(); return v; }
    static bool gmATilesSet() { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TILES"); return e && *e; }
    static int gmATriplets() { static const int n = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TRIPLETS"); const int v = e ? std::atoi(e) : 1; return std::clamp(v, 1, 64); }(); return n; }
    int gmADone = 0; Gm2State gmF;   // gmF: the gate's negative control (the float align kernels on the same source; TEST ONLY)
    void gmADrive(GmStage& st) {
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
        const std::vector<int>& tiles = gmATiles(); std::vector<std::array<fe::Img, 3>> ims(tiles.size());
        for (size_t ti = 0; ti < tiles.size(); ++ti) for (int s = 0; s < gm::kSlots; ++s) {
            const int j = tiles[ti]; fe::Img& o = ims[ti][s]; o.H = o.W = gm::kTile; o.v.resize(size_t(gm::kTile) * gm::kTile);
            const size_t y0 = size_t(s) * 2048 + size_t(j / gm::kGrid) * gm::kTile, x0 = size_t(j % gm::kGrid) * gm::kTile * bpp;
            for (int y = 0; y < gm::kTile; ++y) { const uint8_t* p = static_cast<const uint8_t*>(m.pData) + (y0 + y) * m.RowPitch + x0; float* q = o.v.data() + size_t(y) * gm::kTile;
                for (int x = 0; x < gm::kTile; ++x) { if (nv) q[x] = float(uint32_t(p[x]) << 2); else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); q[x] = float(u >> 6); } } }
        }
        imm->Unmap(st.tex.Get(), 0);
        if (nv) { veyra::log::info("pushcore", "TEST ONLY GPU meter align: NV12 capture, the GA_NV12 set is not built yet, no gate"); return; }
        ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 7, oldSrv); imm->CSGetUnorderedAccessViews(0, 8, oldUav);
        D3D11_TEXTURE2D_DESC sd{}; sd.Width = C; sd.Height = C; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_R32G32_FLOAT; sd.SampleDesc = {1, 0};
        sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> rb; bool ok = SUCCEEDED(d11->CreateTexture2D(&sd, nullptr, &rb));
        std::shared_ptr<gm::TripFlows> feedFl; if (gpuMeterFlowsFeed() && tiles.size() == size_t(gm::kTiles)) feedFl = std::make_shared<gm::TripFlows>(gm::kTiles);   // P520
        for (size_t ti = 0; ti < tiles.size() && ok; ++ti) {
        const int j = tiles[ti]; const std::array<fe::Img, 3>& im = ims[ti];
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
            for (int k = 0; k < 3; ++k) {
                gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.OY = oy[k]; c.OX = ox[k]; Gm2Tex& o = gm2Mk(gmA, C, C, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(gmA.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(gmA.ci.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, src[k]}; ID3D11UnorderedAccessView* uv[1] = {o.u.Get()};
                  imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C + 7) / 8, (C + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C + 7) / 8) * ((C + 7) / 8);
                  imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
                gq::AlignConsts cq = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(gmA, C / 4, C / 4, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(gmA.cbA.Get(), 0, nullptr, &cq, 0, 0); imm->CSSetShader(gmA.qm.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[1] = {o.s.Get()}; ID3D11UnorderedAccessView* uv[1] = {m.u.Get()};
                  imm->CSSetShaderResources(0, 1, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C / 4 + 7) / 8, (C / 4 + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C / 4 + 7) / 8) * ((C / 4 + 7) / 8);
                  imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
                qm[k] = &m;
            }
            auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
                const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gmA.cbP.Get(), 0, nullptr, cb, 0, 0);
                imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); };
            for (int k = 0; k < 2; ++k) {   // as gm2Run: a = the centre means, b = the neighbour's (k = 0: slot 0, k = 1: slot 2)
                ID3D11ShaderResourceView* sv[4] = {qm[0]->s.Get(), qm[1 + k]->s.Get(), gmA.winS.Get(), gmA.twS.Get()};
                ID3D11UnorderedAccessView* uv[3] = {gmA.pcBU.Get(), gmA.pcMnU.Get(), gmA.sdU[k].Get()};
                imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                pc(gmA.pcMean.Get(), 0, 0, 0, 2, 1); pc(gmA.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
                pc(gmA.pcFft.Get(), 0, 0, 0, n, 2); pc(gmA.pcFft.Get(), 0, 1, 0, n, 2);
                pc(gmA.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
                pc(gmA.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gmA.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
                pc(gmA.pcArg.Get(), 0, 0, 0, 1, 1);
                imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr);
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
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 7, oldSrv); imm->CSSetUnorderedAccessViews(0, 8, oldUav, nullptr);
        for (auto* v : oldSrv) if (v) v->Release();
        for (auto* v : oldUav) if (v) v->Release();
    }
    // P520: a chain read-back (fy, fx per pixel, neighbour slot 0 then slot 2, C x C each) + the GPU seeds -> the worker's per-tile flows
    static void gmAFlowsOf(const std::vector<float>& v, const int sd[2][2], const double gp[2], pushmpc::grainmeter::TileFlows& o) {
        const size_t n = v.size() / 4;
        for (int k = 0; k < 2; ++k) { o.seed[k][0] = sd[k][0]; o.seed[k][1] = sd[k][1]; o.gap[k] = gp[k]; o.fl[k][0].resize(n); o.fl[k][1].resize(n);
            const float* p = v.data() + size_t(k) * 2 * n; for (size_t i = 0; i < n; ++i) { o.fl[k][0][i] = p[2 * i]; o.fl[k][1][i] = p[2 * i + 1]; } }
        o.ok = true;
    }
    // P520 (step 3c, TEST ONLY, PUSHMPC_TEST_GPU_METER_FLOWS=1 without _TILES): at a triplet's last copy, all 16 tiles through the GPU seed stage
    // + the null-seed chain on gmA (double), attached to the staging for the worker. No CPU reference here (the gate is gmADrive).
    // Pool order: one warm-up chain (zero seeds) fixes where the seed stage starts.
    // P532: no blocking read-back any more. The seeds and flows are copied into a never-wait ring (3 entries, tagged with shot + triplet + staging);
    // gmAFeedPoll maps them with DO_NOT_WAIT at later submits, a short thread unpacks them off the submit thread, and the flows are attached to their
    // staging when ready (the staging waits for them). A shot that ended before the map succeeded drops the triplet (logged).
    size_t gmAK0 = 0, gmFK0 = 0;   // P541: gmFK0 = the same pool mark for the float control set
    static int gmAFeedFloat() { static const int f = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOAT"); return !e ? 0 : std::strcmp(e, "1") == 0 ? 1 : std::strcmp(e, "alt") == 0 ? 2 : 0; }(); return f; }
    struct GmAFeedEnt { ComPtr<ID3D11Texture2D> fl; ComPtr<ID3D11Buffer> sd; int state = 0; /* 0 free, 1 recorded, 2 mapped (unpacking), 3 unpacked */
                        uint64_t shot = 0; int triplet = -1; int stage = -1; uint64_t rec = 0, mapAt = 0; int misses = 0; double recMs = 0, mapMs = 0; int nOk = 0;
                        std::shared_ptr<pushmpc::grainmeter::TripFlows> out; std::thread th; std::atomic<int> done{0};
                        ComPtr<ID3D11Query> qd, q0, q1; bool qOn = false, qFloat = false; uint64_t qShot = 0; int qTriplet = -1;   // P537 TEST ONLY: the feed chain's GPU time (timestamps, read never-wait)
                        std::vector<ComPtr<ID3D11Query>> pq; std::vector<int> pg; std::vector<std::array<uint64_t, 4>> pc; size_t pn = 0; int pTiles = 0;   // P545 TEST ONLY: per-pass marks
                        ~GmAFeedEnt() { if (th.joinable()) th.join(); } };
    static constexpr int kGmAFeedRing = 3;
    GmAFeedEnt gmAF[kGmAFeedRing];
    uint64_t gmAFDropped = 0;
    void gmAFeedFree(GmAFeedEnt& e) {
        if (e.th.joinable()) e.th.join();
        if (e.state >= 2 && e.fl) imm->Unmap(e.fl.Get(), 0);
        e.state = 0; e.stage = -1; e.triplet = -1; e.out.reset(); e.done.store(0); e.misses = 0;
    }
    void gmAFeedReset() { for (auto& e : gmAF) gmAFeedFree(e); }
    static int gmAFeedWrong() { static const int w = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS_WRONG"); return !e ? 0 : std::strcmp(e, "rf4") == 0 ? 1 : std::strcmp(e, "zero") == 0 ? 2 : 0; }(); return w; }
    static const std::vector<int>& gmAFeedDrop() { static const std::vector<int> r = [] { std::vector<int> r; const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS_DROP");
            for (const char* p = e ? e : ""; *p;) { char* q = nullptr; const long v2 = std::strtol(p, &q, 10); if (q == p) { ++p; continue; } r.push_back(int(v2)); p = q; } return r; }(); return r; }
    // P545 TEST ONLY: PUSHMPC_TEST_GPU_METER_PROFILE=1: timestamp marks at each pass group of the feed chain (inside the P537 disjoint pair) with
    // CPU counts (Dispatch calls, copies + clears, constant-buffer updates, thread groups); one line per group when read. _PROFILE_TILES=N: only the
    // first N tiles are recorded (the triplet then gets no GPU flows: the worker's CPU path). Unset: no marks, no change.
    static bool gmProfOn() { static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE")); return on; }
    static int gmProfTiles() { static const int n = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE_TILES"); const int v = e ? std::atoi(e) : 0; return v > 0 ? std::min(v, pushmpc::grainmeter::kTiles) : pushmpc::grainmeter::kTiles; }(); return n; }
    static constexpr const char* kGmPName[13] = {"seed-input (codes + quarter mean)", "phasecorr seed", "seed copy", "codes + pyramid", "search L3 (coarsest, R 8)", "search L2", "search L1",
                                                 "search L0 (full)", "refine (2 iterations)", "pix (flows out)", "flows copy to ring", "warm-up chain (first triplet)", "end"};
    // P548 TEST ONLY: PUSHMPC_TEST_GPU_METER_PROFILE_SPLIT=1 (with _PROFILE=1): a mark before each search kernel (me, ca, warp, block sums, pick, md) per level;
    // group 13 + level * 6 + kernel. Unset: the P545 marks only.
    static constexpr int kGmPN = 13 + 4 * 6;
    static bool gmProfSplit() { static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE_SPLIT")); return on; }
    void gmPS(int l, int k) { if (gmProfE && (gmProfSplit() || gm2PSplit)) gmPMark(13 + l * 6 + k); }
    bool gm2PSplit = false;   // P561 TEST ONLY: the =2 arm's split profile (PUSHMPC_TEST_GRAIN_MERGE_PROFILE=split) is recording
    static std::string gmPNm(int g) { static constexpr const char* kk[6] = {"me (1 group)", "ca (candidates)", "warp", "block sums", "pick", "md"};
        static constexpr const char* m2[8] = {"m2 crop copies + seed codes + quarter means", "m2 phasecorr seed (GPU)", "m2 warp (2 neighbours)", "m2 merge pass 0", "m2 merge pass 1", "m2 merge pass 2", "m2 merge pass 3", "m2 end"};
        return g < 13 ? std::string(kGmPName[g]) : g < kGmPN ? std::format("L{} {}", (g - 13) / 6, kk[(g - 13) % 6]) : std::string(m2[std::clamp(g - kGmPN, 0, 7)]); }
    GmAFeedEnt* gmProfE = nullptr; uint64_t gmPD = 0, gmPCp = 0, gmPU = 0, gmPG = 0;   // dispatches, copies + clears, cb updates, thread groups
    void gmPMark(int grp) {
        if (!gmProfE) return; GmAFeedEnt& e = *gmProfE;
        if (e.pn >= e.pq.size()) { D3D11_QUERY_DESC qt{D3D11_QUERY_TIMESTAMP, 0}; ComPtr<ID3D11Query> q; if (FAILED(d11->CreateQuery(&qt, &q))) { gmProfE = nullptr; e.pn = 0; return; }
            e.pq.push_back(q); e.pg.push_back(0); e.pc.push_back({}); }
        imm->End(e.pq[e.pn].Get()); e.pg[e.pn] = grp; e.pc[e.pn] = {gmPD, gmPCp, gmPU, gmPG}; ++e.pn;
    }
    void gmAFeed(GmStage& st) {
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
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 7, oldSrv); imm->CSGetUnorderedAccessViews(0, 8, oldUav);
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
            if (K0 == 0) { gmPMark(11); GmAFeedEnt* pe = std::exchange(gmProfE, nullptr);
                const int z[2][2] = {}; Gm2Tex* f0[2] = {}; G.next = 0; gm2Chain(G, src, oy, ox, nullptr, z, fe::kMeterRF, f0); K0 = G.next; gmProfE = pe; }
            gmPMark(0);
            const UINT n = C / 4; G.next = K0; Gm2Tex* qm[3] = {};
            for (int k = 0; k < 3; ++k) {   // as gmADrive (P518): codes at the tile origin -> GaQuarterMean
                gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.OY = oy[k]; c.OX = ox[k]; Gm2Tex& o = gm2Mk(G, C, C, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(G.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(G.ci.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, src[k]}; ID3D11UnorderedAccessView* uv[1] = {o.u.Get()};
                  imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C + 7) / 8, (C + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C + 7) / 8) * ((C + 7) / 8);
                  imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
                gq::AlignConsts cq = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(G, C / 4, C / 4, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(G.cbA.Get(), 0, nullptr, &cq, 0, 0); imm->CSSetShader(G.qm.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[1] = {o.s.Get()}; ID3D11UnorderedAccessView* uv[1] = {m.u.Get()};
                  imm->CSSetShaderResources(0, 1, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C / 4 + 7) / 8, (C / 4 + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C / 4 + 7) / 8) * ((C / 4 + 7) / 8);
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
                imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                pc(G.pcMean.Get(), 0, 0, 0, 2, 1); pc(G.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
                pc(G.pcFft.Get(), 0, 0, 0, n, 2); pc(G.pcFft.Get(), 0, 1, 0, n, 2);
                pc(G.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
                pc(G.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(G.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
                pc(G.pcArg.Get(), 0, 0, 0, 1, 1);
                imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr);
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
        if (prof) { gmPMark(12); gmProfE = nullptr; }
        if (qRec) { imm->End(e.q1.Get()); imm->End(e.qd.Get()); e.qOn = true; e.qShot = st.shot; e.qTriplet = st.triplet; e.qFloat = flt; }
        gmTsWatch = 5; gmTsRec = gmSubmits;   // P537 TEST ONLY: time this submit() call and the next 4
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 7, oldSrv); imm->CSSetUnorderedAccessViews(0, 8, oldUav, nullptr);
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
    void gmAFeedPoll(uint64_t gmShot) {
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
                            for (int gI = 0; gI < kGmPN; ++gI) if (nm[gI] && gI != 12)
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
                e.th.join(); imm->Unmap(e.fl.Get(), 0); e.state = 3;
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
    // s = this frame's ring count (centre = s - 1, neighbours s - 2 / s); called inside grainMergeRun after the =1 passes, before its state restore
    // P561 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_PROFILE = outer (a disjoint + timestamp pair around gm2Run's GPU work) | 1 (+ the pass-group marks:
    // seed, phasecorr, codes + pyramid, search L3..L0, refine, pix, warp, merge passes) | split (+ the P548 per-kernel marks per level). A ring of 4
    // entries read never-wait (DONOTFLUSH) at later calls; a busy entry = that frame is not recorded (counted). One log line per frame. Unset: nothing.
    static int gm2ProfMode() { static const int m = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_PROFILE"); if (!e || !*e) return 0;
        return std::strcmp(e, "outer") == 0 ? 1 : std::strcmp(e, "split") == 0 ? 3 : std::strcmp(e, "1") == 0 ? 2 : 0; }(); return m; }
    static constexpr int kGm2PRing = 4;
    GmAFeedEnt gm2PE[kGm2PRing]; uint64_t gm2PNext = 0, gm2PSkip = 0, gm2PDone = 0;
    void gm2ProfPoll(uint32_t FW, uint32_t FH) {
        for (auto& e : gm2PE) {
            if (!e.qOn) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            if (imm->GetData(e.qd.Get(), &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            uint64_t t0 = 0, t1 = 0; bool ok = imm->GetData(e.q0.Get(), &t0, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && imm->GetData(e.q1.Get(), &t1, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            std::vector<uint64_t> ts(e.pn); for (size_t i = 0; i < e.pn && ok; ++i) ok = imm->GetData(e.pq[i].Get(), &ts[i], 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            if (!ok) continue;
            e.qOn = false; ++gm2PDone;
            const double f = dj.Frequency ? 1000.0 / double(dj.Frequency) : 0.0;
            std::string ln = std::format("grain merge profile (P561): frame {} {}x{} mode {} disjoint {} | outer {:.4f} ms", e.qShot, FW, FH, gm2ProfMode(), dj.Disjoint ? 1 : 0, t1 >= t0 ? double(t1 - t0) * f : -1.0);
            double ms[kGmPN + 8] = {}; uint64_t dp[kGmPN + 8] = {}, tg[kGmPN + 8] = {}; int nm[kGmPN + 8] = {}; double tot = 0;
            for (size_t i = 0; i + 1 < e.pn; ++i) { const int g = std::clamp(e.pg[i], 0, kGmPN + 7); const double d = ts[i + 1] >= ts[i] ? double(ts[i + 1] - ts[i]) * f : 0.0;
                ms[g] += d; tot += d; ++nm[g]; dp[g] += e.pc[i + 1][0] - e.pc[i][0]; tg[g] += e.pc[i + 1][3] - e.pc[i][3]; }
            ln += std::format(" | marks {} sum {:.4f} ms", e.pn, tot);
            for (int g = 0; g < kGmPN + 8; ++g) if (nm[g]) ln += std::format(" | g{} {} = {:.4f} ms d {} tg {} n {}", g, gmPNm(g), ms[g], dp[g], tg[g], nm[g]);
            veyra::log::info("pushcore", ln);
        }
    }
    // P632g: gm2Run's preamble (crop origin knob, size check, FULL sizing, init, no-GPU-seed fallback), shared with gm2SeedOnly; false = gm2Run returns
    bool gm2Ready(uint32_t vw, uint32_t vh) {
        if (gm2.broken) return false;
        if (!gm2.init && !gm2.cxySet) { gm2.cxySet = true;   // P584g TEST ONLY: crop origin knob (even; must fit, else =1 as for a small picture)
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_CROP_XY")) { unsigned x = 0, y = 0; if (std::sscanf(e, "%u %u", &x, &y) == 2) { gm2.cx = x & ~1u; gm2.cy = y & ~1u;
                veyra::log::info("pushcore", std::format("TEST ONLY PUSHMPC_TEST_GRAIN_MERGE_CROP_XY (P584g): the =2 crop / seed tile at ({},{})", gm2.cx, gm2.cy)); } }
            // P753g (product path, or PUSHMPC_TEST_GRAIN_METER_C=1; CROP_XY unset): a picture >= 512 x 512 that the default seed tile does not fit
            // (e.g. 2048x858 scope) gets the seed tile moved inside it, so the frame-wide chain and meter (c) run; the default origin is kept where it fits
            else if ((grainMeterCTest() || grainMergeProduct()) && vw >= kGm2C && vh >= kGm2C && (vw < gm2.cx + kGm2C || vh < gm2.cy + kGm2C)) {
                gm2.cx = std::min(gm2.cx, vw - kGm2C) & ~1u; gm2.cy = std::min(gm2.cy, vh - kGm2C) & ~1u;
                veyra::log::info("pushcore", std::format("grain merge =2 (P753g): seed tile moved inside the {}x{} picture to ({},{})", vw, vh, gm2.cx, gm2.cy)); } }
        if (!grainMergeTileOnly() || vw < gm2.cx + kGm2C || vh < gm2.cy + kGm2C) {
            if (!gm2.logged) { gm2.logged = true; veyra::log::info("pushcore", std::format("grain merge =2: runs as =1 here ({}): the frame-wide tile grid is R7b-6",
                !grainMergeTileOnly() ? "PUSHMPC_TEST_GRAIN_MERGE_TILE=1 not set" : "picture smaller than the meter tile")); }
            return false;
        }
        if (!gm2.init && grainMergeFull()) { gm2.full = true; gm2.cw = vw; gm2.ch = vh; }   // P560 TEST ONLY: buffers sized once for the full picture
        if (!gm2.init && !gm2Init()) return false;
        if (gm2.full && !gm2.pcGpu && grainMergeProduct()) {   // the product never mixes a crop with the rest, and never waits for a CPU seed
            gm2 = Gm2State{}; gm2.broken = true; veyra::log::info("pushcore", "grain merge: no GPU phasecorr seed on this device: the merge runs without alignment"); return false; }
        if (gm2.full && !gm2.pcGpu) {   // P560: the CPU-seed ring fallback is not built: the crop arm runs (logged once)
            gm2.full = false; gm2.cw = gm2.ch = kGm2C; veyra::log::info("pushcore", "grain merge FULL: not run (no GPU phasecorr seed; the CPU-seed ring is not built), the crop arm runs"); }
        return true;
    }
    // P632g TEST ONLY (CUT=g): this centre's GPU phasecorr seeds of both neighbours on the tile, as gm2Run makes them (crops, unseeded codes, quarter
    // means, pcMean..pcArg -> sdB[0] (t-1), sdB[1] (t+1)); no read-back, no staging copy. Binds its own state (the caller re-binds its constants).
    bool gm2SeedOnly(uint64_t s, uint32_t vw, uint32_t vh) {
        namespace gq = pushmpc::grainmerge;
        if (!gm2Ready(vw, vh) || !gm2.pcGpu || gm2.broken || !gm2.pcSub) return false;
        const uint32_t C = kGm2C; const UINT nu = gm2.alignDbl ? 8 : 7, n = C / 4;
        const int ic = int((s - 1) % 3), ip = int((s - 2) % 3), in = int(s % 3);
        const D3D11_BOX box{gm2.cx, gm2.cy, 0, gm2.cx + C, gm2.cy + C, 1};
        imm->CopySubresourceRegion(gm2.crop[0].Get(), 0, 0, 0, 0, gmm.ring[ic].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[1].Get(), 0, 0, 0, 0, gmm.ring[ip].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[2].Get(), 0, 0, 0, 0, gmm.ring[in].Get(), 0, &box);
        gm2.next = 0;
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* su, ID3D11UnorderedAccessView* ao, UINT gx, UINT gy) {
            imm->UpdateSubresource(gm2.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbA.GetAddressOf());
            ID3D11ShaderResourceView* sv[4] = {a, nullptr, nullptr, su}; ID3D11UnorderedAccessView* uv[8] = {ao, gm2.bq.u.Get(), gm2.cl.u.Get(), gm2.be.u.Get(), gm2.fm.u.Get(), nullptr, gm2.gmd.u.Get(), gm2.wd.u.Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, nu, uv, nullptr); imm->Dispatch(gx, gy, 1);
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, nu, nuu, nullptr);
        };
        const auto R32 = DXGI_FORMAT_R32_FLOAT; Gm2Tex* qmt[3] = {}; Gm2Tex* raw[3] = {};
        ID3D11UnorderedAccessView* oldUav[8] = {}; imm->CSGetUnorderedAccessViews(0, nu, oldUav);   // the host's u0..u7 (the caller keeps only u0..u3)
        for (int k = 0; k < 3; ++k) {   // the pool order of gm2Run (gm2Mk hands out by call index): the 3 codes first, then the 3 quarter means
            gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.SY = 0.0f; c.SX = 0.0f;
            raw[k] = &gm2Mk(C, C, R32); run(gm2.ci.Get(), c, nullptr, gm2.cropV[k].Get(), raw[k]->u.Get(), (C + 7) / 8, (C + 7) / 8);
        }
        for (int k = 0; k < 3; ++k) {
            gq::AlignConsts c4 = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(C / 4, C / 4, R32);
            run(gm2.qm.Get(), c4, raw[k]->s.Get(), nullptr, m.u.Get(), (C / 4 + 7) / 8, (C / 4 + 7) / 8); qmt[k] = &m;
        }
        auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
            const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gm2.cbP.Get(), 0, nullptr, cb, 0, 0);
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); };
        for (int k = 0; k < 2; ++k) {
            ID3D11ShaderResourceView* sv[4] = {qmt[0]->s.Get(), qmt[1 + k]->s.Get(), gm2.winS.Get(), gm2.twS.Get()};
            ID3D11UnorderedAccessView* uv[3] = {gm2.pcBU.Get(), gm2.pcMnU.Get(), gm2.sdU[k].Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
            pc(gm2.pcMean.Get(), 0, 0, 0, 2, 1); pc(gm2.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
            pc(gm2.pcFft.Get(), 0, 0, 0, n, 2); pc(gm2.pcFft.Get(), 0, 1, 0, n, 2);
            pc(gm2.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
            pc(gm2.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gm2.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
            pc(gm2.pcArg.Get(), 0, 0, 0, 1, 1);
            { ID3D11UnorderedAccessView* u3 = gm2.sfU[k].Get(); imm->CSSetUnorderedAccessViews(3, 1, &u3, nullptr); pc(gm2.pcSub.Get(), 0, 0, 0, 1, 1); }   // P641g: sub-pixel seed
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
        }
        imm->CSSetUnorderedAccessViews(0, nu, oldUav, nullptr); for (auto* v : oldUav) if (v) v->Release();
        static bool sfLogged = false;   // P644g TEST ONLY: one blocking read-back of the float seed (and the integer seed), first call only
        static const bool sfAll = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_SEEDLOG"); return e && std::strcmp(e, "1") == 0; }();   // P647g TEST ONLY: =1 logs every call
        if (!sfLogged || sfAll) {
            sfLogged = true; D3D11_BUFFER_DESC sbd{}; sbd.ByteWidth = 16; sbd.Usage = D3D11_USAGE_STAGING; sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Buffer> st; float f[2][4] = {}; int q[2][2] = {}; bool rd = SUCCEEDED(d11->CreateBuffer(&sbd, nullptr, &st));
            for (int k = 0; rd && k < 2; ++k) {
                D3D11_MAPPED_SUBRESOURCE mp{};
                imm->CopyResource(st.Get(), gm2.sfB[k].Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &mp))) { rd = false; break; }
                std::memcpy(f[k], mp.pData, 16); imm->Unmap(st.Get(), 0);
                imm->CopyResource(st.Get(), gm2.sdB[k].Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &mp))) { rd = false; break; }
                std::memcpy(q[k], mp.pData, 8); imm->Unmap(st.Get(), 0);
            }
            veyra::log::info("pushcore", rd ? std::format("grain merge cut guard (P644g): centre {}: float seed (sy, sx) W0 ({:.3f}, {:.3f}) W1 ({:.3f}, {:.3f}); integer seed W0 ({}, {}) W1 ({}, {})",
                s - 1, f[0][0], f[0][1], f[1][0], f[1][1], q[0][0], q[0][1], q[1][0], q[1][1]) : std::string("grain merge cut guard (P644g): float seed read-back failed"));
        }
        return true;
    }
    // P712g TEST ONLY (R7a): meter (c) block table (PushCoreGrain.h kHlslMc). Own shaders, constants and textures (not the gm2 pool, so the pool's
    // call order is unchanged); a compile failure or no doubles logs once and turns only this off. Binds t0-t6, u0-u3, b0 (gm2Run restores them).
    struct McState { bool tried = false, ok = false; ComPtr<ID3D11ComputeShader> avg, gh, gv, hp, blk; ComPtr<ID3D11Buffer> cb, rec;
        ComPtr<ID3D11UnorderedAccessView> recU; Gm2Tex t[10]; uint32_t w = 0, h = 0; uint64_t runs = 0;
        // P723g TEST ONLY (R7b): staging ring for the table, mapped with DO_NOT_WAIT (oldest first; no free slot = a counted miss), host derivation
        ComPtr<ID3D11Buffer> ring[4]; bool busy[4] = {}; uint64_t rf[4] = {}; uint64_t miss = 0, got = 0; std::unique_ptr<pushmpc::grainmeter::McDerived> dv;
        // P728g TEST ONLY (R7b-2): per slot shot + triplet (-1 = the dump frame, not a centre: derived and logged, never fed); own worker (same meter() + Levels())
        uint64_t rs[4] = {}; int rt[4] = {}; uint64_t dShot = 0, lastShot = 0, dropped = 0, fed = 0, refused = 0; int dTrip = -1; Clock::time_point t0{};
        Clock::time_point rt0[4]{};   // P735g: per slot shot start (the shot clock's first frame with METER=1, else the first dispatch)
        std::unique_ptr<pushmpc::grainmeter::Worker> wk;
        // P790g TEST ONLY (C_TILES): the tile-local instance's own kernels and atlases (0 Gc R32_UINT, 1 FA / 2 FB R32G32 flows, 3 W0 / 4 W1 R32)
        ComPtr<ID3D11ComputeShader> wt, gct; Gm2Tex ta[5]; } mc, mcT;   // mc = frame-wide (c) on the remover's flows; mcT = P790g tile-local (c)
    bool mcNoDoublesLogged = false;   // P728g: once per session (McState is reset on a size change)
    bool mcTNv12Logged = false;   // P790g
    bool mcTDumped = false;   // P800g: the tile dump once per session (outside McState, which the close resets)
    // P728g TEST ONLY: deliver ring slots oldest first; block = false: DO_NOT_WAIT (a slot still drawing stops the walk), true: close-time blocking map
    int mcPoll(McState& mc, bool block) {   // P790g: the instance is a parameter (mc = frame-wide, mcT = tile-local); logic unchanged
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
                for (int i = 0; i < 6400; ++i) if (mc.dv->flat[i]) b.push_back({mc.dv->pb[i], mc.dv->fm[i], mc.dv->ge[i], mc.dv->lvl[i], int64_t(gm::kCentre[mc.rt[s]]), int64_t(i / 400)});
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
    bool mcInit(McState& mc, uint32_t W, uint32_t H) {
        namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
        if (!mc.tried || mc.w != W || mc.h != H) {
            mc = McState{}; mc.tried = true; mc.w = W; mc.h = H;
            D3D11_FEATURE_DATA_DOUBLES fdd{};
            if (FAILED(d11->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) || !fdd.DoublePrecisionFloatShaderOps) {
                if (!mcNoDoublesLogged) veyra::log::info("pushcore", "TEST ONLY meter (c): this GPU has no double-precision shader support, so meter (c) stays off and the grain levels keep coming from meter (a)");
                mcNoDoublesLogged = true; return false; }
            const D3D_SHADER_MACRO nvd[2] = {{"GM_NV12", "1"}, {nullptr, nullptr}};
            HRESULT hr = S_OK;
            auto comp = [&](const char* ep, ComPtr<ID3D11ComputeShader>& o) { std::string err;
                if (FAILED(hr = pushmpc::shaders::ComputeShader(d11.Get(), gq::kHlslMc, "PushCoreGrainMc", ep, o, &err, gmm.nv12 ? nvd : nullptr))) {
                    veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table: {} failed 0x{:08x} {}, off", ep, uint32_t(hr), err));
                    return false; }
                return true; };
            if (!comp("McAvg", mc.avg) || !comp("McGH", mc.gh) || !comp("McGV", mc.gv) || !comp("McHp", mc.hp) || !comp("McBlock", mc.blk)) return false;
            const bool tl = &mc == &mcT;   // P790g TEST ONLY: the tile-local instance's own kernels
            if (tl && (!comp("McWarpT", mc.wt) || !comp("McGcT", mc.gct))) return false;
            D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::McConsts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(d11->CreateBuffer(&bd, nullptr, &mc.cb))) return false;
            D3D11_BUFFER_DESC rb{}; rb.ByteWidth = 6400 * 11 * 8; rb.Usage = D3D11_USAGE_DEFAULT; rb.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            rb.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; rb.StructureByteStride = 8;
            if (FAILED(d11->CreateBuffer(&rb, nullptr, &mc.rec)) || FAILED(d11->CreateUnorderedAccessView(mc.rec.Get(), nullptr, &mc.recU))) return false;
            for (auto& r : mc.ring) { D3D11_BUFFER_DESC d{}; d.ByteWidth = 6400 * 11 * 8; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(d11->CreateBuffer(&d, nullptr, &r))) return false; }
            mc.dv = std::make_unique<gm::McDerived>();
            for (auto& x : mc.t) { D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R32_FLOAT; d.SampleDesc = {1, 0};
                d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                if (FAILED(d11->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(d11->CreateShaderResourceView(x.t.Get(), nullptr, &x.s)) || FAILED(d11->CreateUnorderedAccessView(x.t.Get(), nullptr, &x.u))) return false;
                x.w = W; x.h = H; }
            for (int i = 0; tl && i < 5; ++i) { Gm2Tex& x = mc.ta[i]; D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc = {1, 0};
                d.Format = i == 0 ? DXGI_FORMAT_R32_UINT : i < 3 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32_FLOAT;   // FA / FB: the feed flows' format (copied in)
                d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (i == 1 || i == 2 ? 0u : UINT(D3D11_BIND_UNORDERED_ACCESS));
                if (FAILED(d11->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(d11->CreateShaderResourceView(x.t.Get(), nullptr, &x.s))
                    || ((i == 0 || i > 2) && FAILED(d11->CreateUnorderedAccessView(x.t.Get(), nullptr, &x.u)))) return false;
                x.w = W; x.h = H; }
            mc.ok = true; veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table (P712g): on, {}x{}, 16 tiles x 400 blocks{}", W, H,
                tl ? "; P790g TILE-LOCAL atlas of 16 cells of 512 (meter (a)'s tiles, seeds and feed flows; warp clamped at each tile's edge)" : ""));
        }
        return mc.ok;
    }
    bool mcTilesReady() { return mcInit(mcT, 2048, 2048); }   // P790g TEST ONLY: the atlas = the capture stage's 4 x 4 cells of 512
    // P790g TEST ONLY: in gmAFeed after the 16-tile loop (the flow atlases filled): the centre slot as codes (McGcT), the two neighbours warped per
    // cell (McWarpT, slot 0 = t-1 with FA, slot 2 = t+1 with FB), then the (c) passes on the atlas into mcT's ring tagged with the staging's shot/triplet.
    // Dump: with PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP set, the triplet whose centre index equals DUMP_FRAME (prefix + ".tiles").
    void mcTileRun(GmStage& st) {
        namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
        constexpr uint32_t A = 2048; gq::McConsts c{}; c.W = A; c.H = A;
        ID3D11ShaderResourceView* const nul[7] = {}; ID3D11UnorderedAccessView* const nuu[5] = {};
        auto one = [&](ID3D11ComputeShader* cs, uint32_t row, ID3D11ShaderResourceView* fa, ID3D11UnorderedAccessView* u0, ID3D11UnorderedAccessView* u4) {
            c.pad0 = row; imm->UpdateSubresource(mcT.cb.Get(), 0, nullptr, &c, 0, 0);
            ID3D11ShaderResourceView* sv[4] = {st.dsrv.Get(), nullptr, nullptr, fa}; ID3D11UnorderedAccessView* uv[5] = {u0, nullptr, nullptr, nullptr, u4};
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, mcT.cb.GetAddressOf()); imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 5, uv, nullptr);
            imm->Dispatch(A / 8, A / 8, 1); imm->CSSetShaderResources(0, 7, nul); imm->CSSetUnorderedAccessViews(0, 5, nuu, nullptr); };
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
    void mcRun(McState& mc, ID3D11ShaderResourceView* g, ID3D11ShaderResourceView* w0, ID3D11ShaderResourceView* w1, ID3D11ShaderResourceView* f0, ID3D11ShaderResourceView* f1,
               uint32_t W, uint32_t H, const char* dump, uint64_t frame, uint64_t shot = 0, int trip = -1, uint64_t idx = 0, bool cells = false) {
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
        auto go = [&](ID3D11ComputeShader* cs, std::array<ID3D11ShaderResourceView*, 7> sv, std::array<ID3D11UnorderedAccessView*, 4> uv, UINT gx, UINT gy) {
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, mc.cb.GetAddressOf()); imm->CSSetShaderResources(0, 7, sv.data()); imm->CSSetUnorderedAccessViews(0, 4, uv.data(), nullptr);
            imm->Dispatch(gx, gy, 1); imm->CSSetShaderResources(0, 7, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr); };
        const UINT gx = (W + 7) / 8, gy = (H + 7) / 8;
        Gm2Tex& A = mc.t[0]; Gm2Tex& D0 = mc.t[1]; Gm2Tex& D1 = mc.t[2]; Gm2Tex& T = mc.t[3]; Gm2Tex& G15 = mc.t[4]; Gm2Tex& G20 = mc.t[5];
        Gm2Tex& Q = mc.t[6]; Gm2Tex& P0 = mc.t[7]; Gm2Tex& P1 = mc.t[8];
        taps(1.5);
        go(mc.avg.Get(), {g, w0, w1}, {A.u.Get(), D0.u.Get(), D1.u.Get()}, gx, gy);
        auto gauss = [&](Gm2Tex& in, Gm2Tex& out) { go(mc.gh.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, in.s.Get()}, {T.u.Get()}, gx, gy);
            go(mc.gv.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, T.s.Get()}, {out.u.Get()}, gx, gy); };
        gauss(A, G15);
        taps(2.0);
        gauss(A, G20);
        gauss(D0, Q); go(mc.hp.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, D0.s.Get(), Q.s.Get()}, {P0.u.Get()}, gx, gy);
        gauss(D1, Q); go(mc.hp.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, D1.s.Get(), Q.s.Get()}, {P1.u.Get()}, gx, gy);
        go(mc.blk.Get(), {g, P0.s.Get(), P1.s.Get(), f0, f1, G15.s.Get(), G20.s.Get()}, {nullptr, nullptr, nullptr, mc.recU.Get()}, 6400 / 64, 1);
        ++mc.runs;
        { int s = -1; for (int i = 0; i < 4 && s < 0; ++i) if (!mc.busy[i]) s = i;   // P723g: queue this frame's table; no free slot = a miss
          if (s < 0) ++mc.miss; else { imm->CopyResource(mc.ring[s].Get(), mc.rec.Get()); mc.busy[s] = true; mc.rf[s] = frame; mc.rs[s] = shot; mc.rt[s] = trip;
            mc.rt0[s] = grainMeterOn() && gmShotT0 != Clock::time_point{} ? gmShotT0 : mc.t0; } }
        if (!dump) return;
        // TEST ONLY blocking read-back: <prefix>.mc.bin = 6400 records x 11 doubles (gx1 gy1 gx2 gy2 sp se sl f0y f0x f1y f1x), tile-major (j, by, bx);
        // <prefix>.mcavg.f32 = Avg, <prefix>.mcp0.f32 = P0 (full frame, float32) for localising a G-BIT miss
        bool ok = true; const std::string pre = dump;
        auto wr = [&](const char* ext, const void* p, size_t n) { if (FILE* f = std::fopen((pre + ext).c_str(), "wb")) { ok = ok && std::fwrite(p, 1, n, f) == n; std::fclose(f); } else ok = false; };
        { D3D11_BUFFER_DESC d{}; d.ByteWidth = 6400 * 11 * 8; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ComPtr<ID3D11Buffer> st;
          D3D11_MAPPED_SUBRESOURCE m{};
          if (FAILED(d11->CreateBuffer(&d, nullptr, &st))) ok = false;
          else { imm->CopyResource(st.Get(), mc.rec.Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) ok = false; else { wr(".mc.bin", m.pData, 6400 * 11 * 8);
              // P723g: the same host derivation on the blocking read; <prefix>.mcd.bin = the McDerived struct bytes (em f64[6400], flat u8[6400], fm f32[6400],
              // pb ge lvl f64[6400] each, thr f64[16], nflat i32 + padding)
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
    void gm2Run(uint64_t s, uint32_t vw, uint32_t vh, int rf = kGm2RF) {
        namespace gq = pushmpc::grainmerge;
        if (!gm2Ready(vw, vh)) return;
        if (gm2.full && gm2.runs == 0) veyra::log::info("pushcore", std::format("grain merge FULL (P560): the =2 chain on the full frame {}x{}; seed = the GPU phasecorr of the tile ({},{}) {} (no wait) applied frame-wide; median = {}; output = the whole shown luma", vw, vh, gm2.cx, gm2.cy, kGm2C, grainMergeMedExact() ? "EXACT (MEDIAN=exact)" : "strided STAND-IN"));
        if (gm2.full && gm2.runs == 0 && grainMergeProduct()) veyra::log::info("pushcore", std::format("grain merge =2: PRODUCT path (P619g): the aligned FULL chain with the EXACT median on {} (crop arm and stand-in are TEST arms, TILE=1)", gmm.nv12 ? "NV12 (8-bit)" : "P010"));
        const bool full = gm2.full; const uint32_t FW = gm2.cw, FH = gm2.ch;   // P560: the merge's size (512 x 512 unless FULL)
        const uint32_t C = kGm2C; rf = std::clamp(rf, 1, kGm2RC); const UINT nu = gm2.alignDbl ? 8 : 7;
        // host / =1 state of every slot this arm binds (t0-t6, u0-u6 (u7 with the double kernels), b0, the shader)
        ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 7, oldSrv); imm->CSGetUnorderedAccessViews(0, nu, oldUav);
        const int ic = int((s - 1) % 3), ip = int((s - 2) % 3), in = int(s % 3);   // crop 0 = centre, 1 = t-1, 2 = t+1
        GmAFeedEnt* pe = nullptr;   // P561 TEST ONLY profile entry (null: not recording)
        if (const int pm = gm2ProfMode()) {
            gm2ProfPoll(FW, FH);
            GmAFeedEnt& e = gm2PE[gm2PNext % kGm2PRing];
            if (e.qOn) { if (++gm2PSkip <= 3) veyra::log::info("pushcore", std::format("grain merge profile: frame {} not recorded (ring entry busy)", s - 1)); }
            else {
                if (!e.qd) { D3D11_QUERY_DESC qdd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt{D3D11_QUERY_TIMESTAMP, 0};
                    if (FAILED(d11->CreateQuery(&qdd, &e.qd)) || FAILED(d11->CreateQuery(&qt, &e.q0)) || FAILED(d11->CreateQuery(&qt, &e.q1))) { e.qd.Reset(); e.q0.Reset(); e.q1.Reset(); } }
                if (e.qd) { pe = &e; imm->Begin(e.qd.Get()); imm->End(e.q0.Get()); e.pn = 0; gmPD = gmPCp = gmPU = gmPG = 0;
                    if (pm >= 2) { gmProfE = &e; gm2PSplit = pm == 3; } }
            }
            gmPMark(kGmPN + 0);
        }
        const D3D11_BOX box{gm2.cx, gm2.cy, 0, gm2.cx + C, gm2.cy + C, 1};
        imm->CopySubresourceRegion(gm2.crop[0].Get(), 0, 0, 0, 0, gmm.ring[ic].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[1].Get(), 0, 0, 0, 0, gmm.ring[ip].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[2].Get(), 0, 0, 0, 0, gmm.ring[in].Get(), 0, &box);
        gm2.next = 0;
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, ID3D11ShaderResourceView* p, ID3D11ShaderResourceView* su,
                       ID3D11UnorderedAccessView* ao, ID3D11UnorderedAccessView* po, UINT gx, UINT gy, UINT gz) {
            imm->UpdateSubresource(gm2.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbA.GetAddressOf());
            ID3D11ShaderResourceView* sv[4] = {a, b, p, su}; ID3D11UnorderedAccessView* uv[8] = {ao, gm2.bq.u.Get(), gm2.cl.u.Get(), gm2.be.u.Get(), gm2.fm.u.Get(), po, gm2.gmd.u.Get(), gm2.wd.u.Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, nu, uv, nullptr); imm->Dispatch(gx, gy, gz); ++gmPD; gmPG += uint64_t(gx) * gy * gz;   // P561 counts
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, nu, nuu, nullptr);
        };
        auto R32 = DXGI_FORMAT_R32_FLOAT;
        auto codes = [&](int k, int sy, int sx) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.SY = float(sy); c.SX = float(sx);
            Gm2Tex& o = gm2Mk(C, C, R32); run(gm2.ci.Get(), c, nullptr, nullptr, nullptr, gm2.cropV[k].Get(), o.u.Get(), nullptr, (C + 7) / 8, (C + 7) / 8, 1); return o; };
        // seed: 4x4 means of the centre and the unseeded neighbours, read back (waits), the reference phasecorr on the CPU
        Gm2Tex* raw[3] = {&codes(0, 0, 0), &codes(1, 0, 0), &codes(2, 0, 0)};
        std::vector<float> q[3]; Gm2Tex* qmt[3] = {};
        static const bool seedCheck = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_SEEDCHECK"); return e && std::strcmp(e, "1") == 0; }();
        const bool gpuSeed = gm2.pcGpu, cpuSeed = !gpuSeed || seedCheck;   // seedCheck (TEST ONLY): also the waiting CPU seed, compared with the GPU's
        for (int k = 0; k < 3; ++k) {
            gq::AlignConsts c = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(C / 4, C / 4, R32);
            run(gm2.qm.Get(), c, raw[k]->s.Get(), nullptr, nullptr, nullptr, m.u.Get(), nullptr, (C / 4 + 7) / 8, (C / 4 + 7) / 8, 1);   // run() unbinds the UAV after
            if (cpuSeed) imm->CopyResource(gm2.qs[k].Get(), m.t.Get());
            qmt[k] = &m;
        }
        int gseed[2][2] = {}; double ggap[2] = {}; bool gHave = false; uint64_t gFrame = 0;
        gmPMark(kGmPN + 1);   // P561 TEST ONLY (no-op unless profiling)
        if (gpuSeed) {
            const UINT n = C / 4;
            if (gm2.sdPending && !seedCheck) {   // the previous frame's seeds, lagged and without waiting (log only)
                bool ok = true; for (int k = 0; k < 2 && ok; ++k) { D3D11_MAPPED_SUBRESOURCE mp{};
                    if (FAILED(imm->Map(gm2.sdSt[k].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mp))) { ok = false; break; }
                    uint32_t u[4]; std::memcpy(u, mp.pData, 16); imm->Unmap(gm2.sdSt[k].Get(), 0); gseed[k][0] = int(u[0]); gseed[k][1] = int(u[1]); std::memcpy(&ggap[k], &u[2], 8); }
                if (ok) { gHave = true; gFrame = gm2.sdFrame; }
            }
            auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
                const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gm2.cbP.Get(), 0, nullptr, cb, 0, 0);
                imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); ++gmPD; gmPG += uint64_t(gx) * gy; };
            for (int k = 0; k < 2; ++k) {   // a = the centre means, b = the neighbour's (PcSeedFromMeans(q[0], q[1 + k]))
                ID3D11ShaderResourceView* sv[4] = {qmt[0]->s.Get(), qmt[1 + k]->s.Get(), gm2.winS.Get(), gm2.twS.Get()};
                ID3D11UnorderedAccessView* uv[3] = {gm2.pcBU.Get(), gm2.pcMnU.Get(), gm2.sdU[k].Get()};
                imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                pc(gm2.pcMean.Get(), 0, 0, 0, 2, 1); pc(gm2.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
                pc(gm2.pcFft.Get(), 0, 0, 0, n, 2); pc(gm2.pcFft.Get(), 0, 1, 0, n, 2);
                pc(gm2.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
                pc(gm2.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gm2.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
                pc(gm2.pcArg.Get(), 0, 0, 0, 1, 1);
                imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr);
                imm->CopyResource(gm2.sdSt[k].Get(), gm2.sdB[k].Get());
            }
            gm2.sdPending = true; gm2.sdFrame = s - 1;
            if (seedCheck) {   // TEST ONLY: wait for this frame's GPU seeds (the gate against the CPU seed below)
                bool ok = true; for (int k = 0; k < 2 && ok; ++k) { D3D11_MAPPED_SUBRESOURCE mp{};
                    if (FAILED(imm->Map(gm2.sdSt[k].Get(), 0, D3D11_MAP_READ, 0, &mp))) { ok = false; break; }
                    uint32_t u[4]; std::memcpy(u, mp.pData, 16); imm->Unmap(gm2.sdSt[k].Get(), 0); gseed[k][0] = int(u[0]); gseed[k][1] = int(u[1]); std::memcpy(&ggap[k], &u[2], 8); }
                gHave = ok; gFrame = s - 1;
            }
        }
        for (int k = 0; k < 3 && cpuSeed; ++k) {
            D3D11_MAPPED_SUBRESOURCE mp{};
            if (const HRESULT hr = imm->Map(gm2.qs[k].Get(), 0, D3D11_MAP_READ, 0, &mp); FAILED(hr)) {
                veyra::log::warn("pushcore", std::format("grain merge =2: means Map failed 0x{:08x}, chain arm off", uint32_t(hr))); gm2.broken = true; break; }
            q[k].resize(size_t(C / 4) * (C / 4));
            for (uint32_t y = 0; y < C / 4; ++y) std::memcpy(&q[k][size_t(y) * (C / 4)], static_cast<const uint8_t*>(mp.pData) + size_t(y) * mp.RowPitch, (C / 4) * 4);
            imm->Unmap(gm2.qs[k].Get(), 0);
        }
        if (!gm2.broken) {
            int seed[2][2] = {}; double gap[2] = {};
            if (cpuSeed) for (int n = 0; n < 2; ++n) gq::PcSeedFromMeans(q[0].data(), q[1 + n].data(), int(C / 4), int(C / 4), seed[n][0], seed[n][1], &gap[n]);
            if (gpuSeed && seedCheck && (gm2.runs < 8 || s - 1 == 4)) {
                const bool eq = gHave && gseed[0][0] == seed[0][0] && gseed[0][1] == seed[0][1] && gseed[1][0] == seed[1][0] && gseed[1][1] == seed[1][1];
                veyra::log::info("pushcore", std::format("grain merge =2 seed check: centre ring frame {} GPU t-1 {} {} t+1 {} {}, CPU t-1 {} {} t+1 {} {}: {}",
                    s - 1, gseed[0][0], gseed[0][1], gseed[1][0], gseed[1][1], seed[0][0], seed[0][1], seed[1][0], seed[1][1], eq ? "EQUAL" : "DIFFER"));
            }
            // P516: the chain (seeded codes, pyramids, levels, refine, pix) is gm2Chain; the =2 arm: its crops, origin 0, the centre codes made above
            Gm2Tex* fl[2] = {};
            ID3D11ShaderResourceView* const srcC[3] = {gm2.cropV[0].Get(), gm2.cropV[1].Get(), gm2.cropV[2].Get()};
            ID3D11ShaderResourceView* const srcF[3] = {gmm.ringV[ic].Get(), gmm.ringV[ip].Get(), gmm.ringV[in].Get()};   // P560 FULL: the ring frames, origin 0
            ID3D11ShaderResourceView* const* src = full ? srcF : srcC;
            { const unsigned o0[3] = {};
              static const char* cdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");   // P609g TEST ONLY: the dump frame's pick records (as the P598g dump's condition)
              gm2.callDump = (full && cdp && *cdp && s - 1 == gmm.dumpFrame) ? std::string(cdp) : std::string();
              const uint64_t sp0 = gm2.splits; gm2Chain(gm2, src, o0, o0, full ? nullptr : raw[0], gpuSeed ? nullptr : seed, rf, fl); gm2.callDump.clear();
              if (full && !gm2.splitLogged) { gm2.splitLogged = true; veyra::log::info("pushcore", std::format("grain merge FULL (P619g): the chain ran as {} submits (one per dispatch group){}", gm2.splits - sp0 + 1, gm2.splits == sp0 ? " (NOSPLIT=1: one submit)" : "")); } }
            // warp (gpuwarp's order) + the 4 merge passes with float Ws on the crop, into the crop out (centre crop first: chroma)
            double st2[6]; pm::grain::MergeStrength(gmm.sd, settings.grainStrength, gmm.sdPinned || !grainMeterOn(), st2);   // P551: same strength as the main merge
            gq::Consts mc = gq::MakeConsts(st2, FW, FH);
            if (mc.s2[3][3] != gm2.lastW) { gm2.lastW = mc.s2[3][3]; veyra::log::info("pushcore", std::format("grain merge =2 crop strength: level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
                gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5], mc.s2[0][3], mc.s2[1][3], mc.s2[2][3], mc.s2[3][3], mc.s2[4][3], mc.s2[5][3])); }
            mc.pad0 = gmm.epConsumed; mc.pad1 = (!gmm.sdPinned && grainMeterOn()) ? 1u : 0u;   // P530: the epoch gate on the crop too (as the main merge; t7 = cutS bound above)
            imm->UpdateSubresource(gm2.cbM.Get(), 0, nullptr, &mc, 0, 0);
            Gm2Tex* ws[2] = {&gm2Mk(FW, FH, R32), &gm2Mk(FW, FH, R32)};
            auto pass = [&](ID3D11ComputeShader* cs, ID3D11ShaderResourceView* const sv[7], ID3D11UnorderedAccessView* const uv[3]) {
                imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbM.GetAddressOf()); imm->CSSetShaderResources(0, 7, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                imm->Dispatch((FW + 7) / 8, (FH + 7) / 8, 1); ++gmPD; gmPG += uint64_t((FW + 7) / 8) * ((FH + 7) / 8); imm->CSSetShaderResources(0, 7, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr); };
            gmPMark(kGmPN + 2);
            for (int n = 0; n < 2; ++n) { ID3D11ShaderResourceView* sv[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, src[1 + n], fl[n]->s.Get()};
                ID3D11UnorderedAccessView* uv[3] = {nullptr, nullptr, ws[n]->u.Get()}; pass(gm2.warp.Get(), sv, uv); }
            if (grainMeterCTest()) {   // P712g TEST ONLY: meter (c) block table on the remover's flows (never gated on levels); dump on the FULLDUMP frame
                (void)mcPoll(this->mc, false);   // P728g: the ring poll every frame, separate from the dispatch
                // P728g: dispatch only on capture-triplet centres (ShotClock index kCentre; the merge runs before the capture in a submit, so the centre s - 1
                // has index gmClock.k - 1) or the dump frame; without PUSHMPC_TEST_GRAIN_METER the clock never runs: one shot from the stream start, index s - 1
                static const char* mdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");
                const bool clk = grainMeterOn(); const uint64_t shot = clk ? gmClock.shot : 1, idx = clk ? (gmClock.k ? gmClock.k - 1 : ~0ull) : s - 1;
                int trip = -1; for (int t = 0; t < pushmpc::grainmeter::kTriplets; ++t) if (idx == uint64_t(pushmpc::grainmeter::kCentre[t])) trip = t;
                if (trip >= 0 && shot == this->mc.dShot && trip == this->mc.dTrip) trip = -1;   // at most once per (shot, triplet) (a frozen clock never re-dispatches)
                const bool dumpNow = mdp && *mdp && s - 1 == gmm.dumpFrame;
                if (full && (trip >= 0 || dumpNow) && !mcTiles()) {   // P790g: C_TILES=1 dispatches the tile-local (c) from gmAFeed instead
                    if (trip >= 0) { this->mc.dShot = shot; this->mc.dTrip = trip; }   // this->: a local Consts named mc shadows the member here
                    mcRun(this->mc, src[0], ws[0]->s.Get(), ws[1]->s.Get(), fl[0]->s.Get(), fl[1]->s.Get(), FW, FH, dumpNow ? mdp : nullptr, s - 1, shot, trip, idx);
                }
            }
            Gm2Tex* tf[3] = {&gm2Mk(FW, FH, DXGI_FORMAT_R32G32B32A32_FLOAT), &gm2Mk(FW, FH, DXGI_FORMAT_R32G32B32A32_FLOAT), &gm2Mk(FW, FH, DXGI_FORMAT_R32G32B32A32_FLOAT)};
            if (!full) imm->CopyResource(gm2.outT.Get(), gm2.crop[0].Get());
            ID3D11ShaderResourceView* g = src[0]; ID3D11ShaderResourceView* w0 = ws[0]->s.Get(); ID3D11ShaderResourceView* w1 = ws[1]->s.Get();
            if (full && gmm.cutPend) {   // P620g: the cut statistic on the WARPED neighbours (thresholds unchanged), then the epoch + read-back on it; mf[3] reads it (t7)
                const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU3.Get(), z);
                ID3D11ShaderResourceView* sv[3] = {g, w0, w1}; ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()};
                imm->CSSetShader(gm2.cutW.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbM.GetAddressOf()); imm->CSSetShaderResources(0, 3, sv); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
                imm->Dispatch((FW + 15) / 16, (FH + 15) / 16, 1); ++gmPD;
                imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->Dispatch(1, 1, 1);   // P529 epoch on this statistic (cbM carries the same CN / CK)
                imm->CSSetShaderResources(0, 3, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
                cutCopy(s);
            }
            gmPMark(kGmPN + 3);
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, nullptr, nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[0]->u.Get(), nullptr, nullptr}; pass(gm2.mf[0].Get(), a, u); }
            gmPMark(kGmPN + 4);
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[0]->s.Get(), nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[1]->u.Get(), nullptr, nullptr}; pass(gm2.mf[1].Get(), a, u); }
            gmPMark(kGmPN + 5);
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[1]->s.Get(), nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[2]->u.Get(), nullptr, nullptr}; pass(gm2.mf[2].Get(), a, u); }
            gmPMark(kGmPN + 6);
            imm->CSSetShaderResources(7, 1, gmm.cutS.GetAddressOf());   // P527: the crop merge's last pass reads the frame's cut flag too
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[2]->s.Get(), tf[1]->s.Get()}; ID3D11UnorderedAccessView* u[3] = {nullptr, full ? gmm.shownU.Get() : gm2.outU.Get(), nullptr}; pass(gm2.mf[3].Get(), a, u); }   // P560 FULL: straight into the shown luma
            if (!gm2.broken && !full) imm->CopySubresourceRegion(gmm.shown.Get(), 0, gm2.cx, gm2.cy, 0, gm2.outT.Get(), 0, nullptr);
            ++gm2.runs;
            // P598g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP=prefix (FULL arm): the reference gate's per-stage dump of centre frame DUMP_FRAME (blocking
            // read-backs: a test-only stall, own textures, not the pool): .frames.f32 = GaCodesIn (seed 0) of t-1, centre, t+1 (the --mergeR order), .seeds.txt =
            // this frame's Sd buffers + cut flag + pad0/pad1, .fl.f32 = fl[0], fl[1] (RG32), .ws.f32 = ws[0], ws[1], .out.u16 = the shown luma, .ring.u16 = the raw centre luma
            static const char* fdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");
            if (full && !gm2.broken && fdp && *fdp && s - 1 == gmm.dumpFrame) {
                const std::string pre = fdp; bool okd = true; std::vector<uint8_t> v;
                auto rdT = [&](ID3D11Texture2D* t, uint32_t rowBytes, uint32_t rows) { D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0;
                    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; ComPtr<ID3D11Texture2D> st; if (FAILED(d11->CreateTexture2D(&d, nullptr, &st))) return false;
                    imm->CopyResource(st.Get(), t); D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
                    v.resize(size_t(rowBytes) * rows); for (uint32_t y = 0; y < rows; ++y) std::memcpy(v.data() + size_t(y) * rowBytes, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, rowBytes);
                    imm->Unmap(st.Get(), 0); return true; };
                auto rdB = [&](ID3D11Buffer* b, UINT bytes, void* dst) { D3D11_BUFFER_DESC d{}; d.ByteWidth = bytes; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    ComPtr<ID3D11Buffer> st; if (FAILED(d11->CreateBuffer(&d, nullptr, &st))) return false; D3D11_BOX bx{0, 0, 0, bytes, 1, 1};
                    imm->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, b, 0, &bx); D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
                    std::memcpy(dst, m.pData, bytes); imm->Unmap(st.Get(), 0); return true; };
                auto put = [&](const char* ext, bool app) { if (!okd) return; if (FILE* f = std::fopen((pre + ext).c_str(), app ? "ab" : "wb")) { std::fwrite(v.data(), 1, v.size(), f); std::fclose(f); } else okd = false; };
                for (int j = 0; j < 3 && okd; ++j) { const int k = j == 0 ? 1 : j == 1 ? 0 : 2;
                    D3D11_TEXTURE2D_DESC d{}; d.Width = FW; d.Height = FH; d.MipLevels = 1; d.ArraySize = 1; d.Format = R32; d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT;
                    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS; ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11UnorderedAccessView> u;
                    if (FAILED(d11->CreateTexture2D(&d, nullptr, &t)) || FAILED(d11->CreateUnorderedAccessView(t.Get(), nullptr, &u))) { okd = false; break; }
                    gq::AlignConsts c = gq::MakeAlignConsts(FH, FW, 1, 0, 1, 0, false); c.SY = 0.0f; c.SX = 0.0f; c.OY = 0; c.OX = 0;
                    run(gm2.ci.Get(), c, nullptr, nullptr, nullptr, src[k], u.Get(), nullptr, (FW + 7) / 8, (FH + 7) / 8, 1);
                    okd = rdT(t.Get(), FW * 4, FH); put(".frames.f32", j > 0); }
                for (int n = 0; n < 2 && okd; ++n) { okd = rdT(fl[n]->t.Get(), FW * 8, FH); put(".fl.f32", n > 0); }
                for (int n = 0; n < 2 && okd; ++n) { okd = rdT(ws[n]->t.Get(), FW * 4, FH); put(".ws.f32", n > 0); }
                if (okd) { okd = rdT(gmm.shown.Get(), FW * (gmm.nv12 ? 1 : 2), FH); put(".out.u16", false); }   // P655g: NV12 = 1 byte a sample (same names)
                if (okd) { okd = rdT(gmm.ring[ic].Get(), FW * (gmm.nv12 ? 1 : 2), FH); put(".ring.u16", false); }
                uint32_t sdv[2][4] = {}, cut[4] = {};
                for (int n = 0; n < 2 && okd; ++n) okd = rdB(gm2.sdB[n].Get(), 16, sdv[n]);
                if (okd) okd = rdB(gmm.cutB.Get(), 16, cut);
                if (okd) if (FILE* f = std::fopen((pre + ".seeds.txt").c_str(), "wb")) { double gp[2]; std::memcpy(&gp[0], &sdv[0][2], 8); std::memcpy(&gp[1], &sdv[1][2], 8);
                    std::fprintf(f, "frame %llu W %u H %u\nseed0 %d %d gap %.6f\nseed1 %d %d gap %.6f\ncut %u %u %u %u pad0 %u pad1 %u\nsD %.9g %.9g %.9g %.9g %.9g %.9g\n",
                        (unsigned long long)(s - 1), FW, FH, int(sdv[0][0]), int(sdv[0][1]), gp[0], int(sdv[1][0]), int(sdv[1][1]), gp[1], cut[0], cut[1], cut[2], cut[3], mc.pad0, mc.pad1,
                        mc.s2[0][3], mc.s2[1][3], mc.s2[2][3], mc.s2[3][3], mc.s2[4][3], mc.s2[5][3]); std::fclose(f); }
                veyra::log::info("pushcore", std::format("grain merge FULL reference dump (P598g) of centre frame {}: {}", s - 1, okd ? "written" : "FAILED"));
            }
            if (gpuSeed && (gm2.runs <= 3 || s - 1 == 4))
                veyra::log::info("pushcore", gHave ? std::format("grain merge =2: GPU seeds (read back late: centre ring frame {}) t-1 {} {} (gap {:.4f}), t+1 {} {} (gap {:.4f}), tile pasted at frame {}",
                    gFrame, gseed[0][0], gseed[0][1], ggap[0], gseed[1][0], gseed[1][1], ggap[1], s - 1) : std::format("grain merge =2: centre ring frame {}, GPU seeds not read back yet, tile pasted", s - 1));
            else if (gm2.runs <= 3 || s - 1 == 4)
                veyra::log::info("pushcore", std::format("grain merge =2: centre ring frame {} seeds t-1 {} {} (gap {:.4f}), t+1 {} {} (gap {:.4f}), tile pasted",
                    s - 1, seed[0][0], seed[0][1], gap[0], seed[1][0], seed[1][1], gap[1]));
        }
        if (pe) { gmPMark(kGmPN + 7); gmProfE = nullptr; gm2PSplit = false; imm->End(pe->q1.Get()); imm->End(pe->qd.Get()); pe->qOn = true; pe->qShot = s - 1; ++gm2PNext; }   // P561 TEST ONLY
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 7, oldSrv); imm->CSSetUnorderedAccessViews(0, nu, oldUav, nullptr);
        for (auto* v : oldSrv) if (v) v->Release();
        for (auto* v : oldUav) if (v) v->Release();
    }
