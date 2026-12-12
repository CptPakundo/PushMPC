// grain_merge.cpp: the grain stage's merge (grain.h): the ring, the GPU seed, align, median and warp, and the residual-weighted merge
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

void GrainStage::grainReset() {   // the stage as at open: at close, and when the setting goes off live
    gmResetStages();
    gmFormat = DXGI_FORMAT_UNKNOWN; gmW = gmH = 0; gmClock.Reset(); gmDedupe.Reset();
    gmm = GmmState{}; gm2 = Gm2State{}; grainWhy.clear();
}
void GrainStage::gmResetStages() {   // the worker first (it may read a mapped staging), then unmap and drop the textures
    for (auto& g : gmStage) if (g.tex && (g.state == 1 || g.state == 2))   // P541 TEST ONLY
        gmEndState(g.shot, g.triplet, std::format("released-at-teardown (staging state {}, feed entry {}, {} submit(s) after its last copy)", g.state, g.feedEnt, gmSubmits - g.lastCopy));
    gmWorker.reset();
    gmAFeedReset();   // P532: the feed ring (joins an unpack thread, unmaps)
    for (auto& g : gmStage) { g.feedEnt = -1; if (g.state == kStageMapped && g.tex) imm->Unmap(g.tex.Get(), 0); g.tex.Reset(); g.dtex.Reset(); g.dsrv.Reset(); g.state = 0; g.shot = 0; g.triplet = -1; g.lastCopy = 0; g.misses = 0; g.released.store(0); g.flows.reset(); }
}
bool GrainStage::grainOff(const char* what, HRESULT hr) {
    gmm.broken = true; grainWhy = pushmpc::shaders::Failed(what, hr);
    veyra::log::warn("pushcore", "grain removal off: " + grainWhy); return false;
}
bool GrainStage::grainShaders(bool nv) {
    if (gmm.broken || (gmm.csEp && gmm.nv12 == nv)) return !gmm.broken;
    const auto t = Clock::now(); HRESULT hr = S_OK;
    gmm = GmmState{}; gm2 = Gm2State{}; gmm.nv12 = nv;
    auto l = pushmpc::grainshaders::For(gmm, nv, grainMergeCutG());
    if (grainMergeMode() == 2) for (const auto& w : pushmpc::grainshaders::For(gm2, nv, d11Doubles(), grainArm(gm2))) l.push_back(w);
    if (const char* e = pushmpc::shaders::Create(d11.Get(), l, hr)) return grainOff(e, hr);
    veyra::log::info("pushcore", std::format("grain merge: {} shaders from the core's own bytecode in {:.1f} ms", l.size(), std::chrono::duration<double, std::milli>(Clock::now() - t).count()));
    return true;
}
// P423 (TEST ONLY): <dump>.slot / <dump>.orig = the 512x512 tile at (1184,554) of the SHOWN ingress slot after the merged copy
// and of the raw centre frame: luma 512 rows of 512 u16, then chroma 256 rows of 512 u16 (Cb,Cr pairs). DO_NOT_WAIT.
void GrainStage::gmSlotDump() {
    D3D11_MAPPED_SUBRESOURCE a{}, b{};
    HRESULT hr = imm->Map(gmm.slotStage.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &a);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
    if (FAILED(hr)) { gmm.slotState = kTileFailed; veyra::log::warn("pushcore", std::format("grain merge: slot tile Map failed 0x{:08x}", uint32_t(hr))); return; }
    if (FAILED(hr = imm->Map(gmm.origStage.Get(), 0, D3D11_MAP_READ, 0, &b))) { imm->Unmap(gmm.slotStage.Get(), 0); gmm.slotState = kTileFailed; return; }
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
void GrainStage::cutCopy(uint64_t s) {
    const int k = gmm.cutNext; gmm.cutNext = (k + 1) % 8;
    if (gmm.cutTag[k] >= 0) { ++gmm.cutDropped; veyra::log::info("pushcore", std::format("grain merge cut: centre {} not read back (ring full), {} dropped", gmm.cutTag[k], gmm.cutDropped)); }
    imm->CopyResource(gmm.cutSt[k].Get(), gmm.cutB.Get()); gmm.cutTag[k] = int64_t(s - 1); gmm.cutAt[k] = s; gmm.epHost[k] = gmm.cutPad; gmm.epEn[k] = gmm.cutEpEnP;
    gmm.cutPend = false;
}
void GrainStage::grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool shownUsed) {
    namespace gq = pushmpc::grainmerge;
    gmm.merged = false;
    if (gmm.broken || (sd.Format != DXGI_FORMAT_P010 && sd.Format != DXGI_FORMAT_NV12)) return;   // P566 (N7): NV12 too
    const uint32_t vw = std::min<uint32_t>(sd.Width, quick_->active() ? *quickW_ : config_->stream.width), vh = std::min<uint32_t>(sd.Height, quick_->active() ? *quickH_ : config_->stream.height);
    auto bad = [&](const char* what, HRESULT hr) { (void)grainOff(what, hr); };
    HRESULT hr = S_OK;
    if (!grainShaders(sd.Format == DXGI_FORMAT_NV12)) return;
    if (!gmm.init || gmm.w != sd.Width || gmm.h != sd.Height || gmm.fmt != sd.Format) {
        { const pushmpc::grainshaders::Ring keep = gmm; gmm = GmmState{}; static_cast<pushmpc::grainshaders::Ring&>(gmm) = keep; }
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
        if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_SD")) { double v[6]; if (std::sscanf(e, "%lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == kBands) { for (int b = 0; b < kBands; ++b) gmm.sd[b] = v[b]; gmm.sdPinned = true; } }
        if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP")) gmm.dump = e;
        if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP_FRAME")) gmm.dumpFrame = uint64_t(std::max(2, std::atoi(e)));   // P502 TEST ONLY (default 4)
        if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY")) { unsigned x = 0, y = 0; if (std::sscanf(e, "%u %u", &x, &y) == 2) { gmm.dx = x & ~1u; gmm.dy = y & ~1u; } }   // P556 TEST ONLY (even; the box must fit or nothing is dumped)
        {   // P527: the cut statistic's 3-uint buffer (+ the read-back ring)
            D3D11_BUFFER_DESC cd{}; cd.ByteWidth = 16; cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &gmm.cutB))) return bad("cut buffer", hr);
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32_UINT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = 4;
            D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R32_UINT; uv.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; uv.Buffer.FirstElement = 0; uv.Buffer.NumElements = 4;
            if (FAILED(hr = d11->CreateShaderResourceView(gmm.cutB.Get(), &sv, &gmm.cutS)) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU))) return bad("cut views", hr);
            uv.Buffer.NumElements = kCutWords; if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU3))) return bad("cut view 0..2", hr);   // P529
            { const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU.Get(), z); }   // P529: the epoch starts at 0 with the host count
            cd.Usage = D3D11_USAGE_STAGING; cd.BindFlags = 0; cd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            for (auto& st : gmm.cutSt) if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &st))) return bad("cut staging", hr);
        }
        D3D11_TEXTURE2D_DESC d{}; d.Width = sd.Width; d.Height = sd.Height; d.MipLevels = 1; d.ArraySize = 1; d.Format = gmm.fmt; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = lv; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
        for (int k = 0; k < kTriplet; ++k) {
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.ring[k]))) return bad("ring texture", hr);
            if (FAILED(hr = d11->CreateShaderResourceView(gmm.ring[k].Get(), &rv, &gmm.ringV[k]))) return bad("ring luma view", hr);
        }
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;   // P418: the shown centre frame (P010, luma written by the last pass)
        if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.shown))) return bad("shown texture", hr);
        { D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = lv; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
          if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.shown.Get(), &uv, &gmm.shownU))) return bad("shown luma UAV", hr); }
        d.Width = vw; d.Height = vh; d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        for (int k = 0; k < kTriplet; ++k) {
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
            for (int b = 0; b < kBands; ++b) gmm.sdLast[b] = gmm.sd[b];
            stLog = true;
        } else if (on && !std::equal(gmm.sd, gmm.sd + kBands, gmm.sdLast)) {   // P510: the 4th triplet refines the early (3-triplet) levels: a driver reads the final ones here
            for (int b = 0; b < kBands; ++b) gmm.sdLast[b] = gmm.sd[b];
            veyra::log::info("pushcore", std::format("grain merge: shot {} levels refined (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", gmClock.shot,
                gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
            stLog = true;
        }
    }
    {   // P525 TEST ONLY: one line per merge centre (shot, cuts, levels) for the cut gate; knob unset: nothing
        static const bool lvLog = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_LEVELS_LOG"); return e && *e == '1'; }();
        if (lvLog) veyra::log::info("pushcore", std::format("grain merge levels: centre {} shot {} k {} cutsSeen {} mergeCuts {} levels {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
            s - 1, gmClock.shot, gmClock.k, cutsSeen_->load(std::memory_order_relaxed), gmMergeCuts, gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
    }
    double st[6]; pm::grain::MergeStrength(gmm.sd, config_->settings.grainStrength, gmm.sdPinned || !grainMeterOn(), st);   // the merge's sD = GrainStrength x the meter level
    gq::Consts c = gq::MakeConsts(st, vw, vh);
    if (stLog) veyra::log::info("pushcore", std::format("grain merge strength: shot {} scale {:.17g} level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} | 3sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
        gmClock.shot, pm::grain::StrengthOf(config_->settings.grainStrength), gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5],
        c.s2[0][3], c.s2[1][3], c.s2[2][3], c.s2[3][3], c.s2[4][3], c.s2[5][3], c.s2[0][2], c.s2[1][2], c.s2[2][2], c.s2[3][2], c.s2[4][2], c.s2[5][2]));
    const bool epEn = !gmm.sdPinned && grainMeterOn();   // P529: the epoch gate only when the levels come from the meter (pinned: shot-independent, the clock never runs)
    c.pad0 = gmm.epConsumed; c.pad1 = epEn ? 1u : 0u;
    imm->UpdateSubresource(gmm.cb.Get(), 0, nullptr, &c, 0, 0);
    // the host's compute state is kept (the immediate context is the caller's)
    ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[8] = {}; ID3D11UnorderedAccessView* oldUav[4] = {};
    imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 8, oldSrv); imm->CSGetUnorderedAccessViews(0, 4, oldUav);
    imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());
    const UINT gx = Groups(vw), gy = Groups(vh);
    ID3D11ShaderResourceView* gt = gmm.ringV[(s - 1) % kTriplet].Get(); ID3D11ShaderResourceView* w0 = gmm.ringV[(s - 2) % kTriplet].Get(); ID3D11ShaderResourceView* w1 = gmm.ringV[s % kTriplet].Get();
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
        const bool defer = !grainMergeCutRaw() && grainMergeMode() == 2 && (shownUsed || !gmm.dump.empty()) && grainMergeFull() && !gm2.broken && (!gm2.init || gm2.full);   // not reached: the late fallback below
        // P632g TEST ONLY (CUT=g): the other centres read the neighbours at pixel + this centre's GPU phasecorr seed (P010, product mode, tile fits)
        const bool shift = !defer && grainMergeCutG() && gmm.csCutG && grainMergeMode() == 2 && gm2SeedOnly(s, vw, vh);
        if (grainMergeCutG() && !defer && !shift && ++gmm.cutGRaw <= kLogFirst) veyra::log::info("pushcore", std::format("grain merge cut guard (P632g): centre {}: CUT=g but no seed here (NV12 / small picture / no GPU seed / not mode 2): raw statistic ({} so far)", s - 1, gmm.cutGRaw));
        if (shift) imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());   // the seed stage bound its own constants
        const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU3.Get(), z);   // P529: elements 0..2 (the epoch stays)
        ID3D11ShaderResourceView* sv[3] = {gt, w0, w1}; ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()};
        ID3D11ShaderResourceView* nul[3] = {}; ID3D11UnorderedAccessView* nuu[4] = {};
        imm->CSSetShader(shift ? gmm.csCutG.Get() : gmm.csCut.Get(), nullptr, 0); imm->CSSetShaderResources(0, kCutSrvs, sv); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
        ID3D11ShaderResourceView* old89[2] = {};
        if (shift) { imm->CSGetShaderResources(8, 2, old89); ID3D11ShaderResourceView* ss[2] = {gm2.sfS[0].Get(), gm2.sfS[1].Get()}; imm->CSSetShaderResources(8, 2, ss); }
        imm->Dispatch(CutGroups(vw), CutGroups(vh), 1);
        if (shift) { imm->CSSetShaderResources(8, 2, old89); for (auto* v : old89) if (v) v->Release(); }
        if (!gmm.cutLogged) { gmm.cutLogged = true; veyra::log::info("pushcore", std::format("grain merge cut guard (P620g): statistic = {}", grainMergeCutRaw()
            ? "RAW neighbours everywhere (PUSHMPC_TEST_GRAIN_MERGE_CUT=raw)" : grainMergeCutG() ? "WARPED neighbours in the FULL chain; SEED-SHIFTED neighbours on the other centres (PUSHMPC_TEST_GRAIN_MERGE_CUT=g, P632g)"
            : "WARPED neighbours in the FULL chain (after the warp); raw neighbours on the other paths")); }
        if (!defer) { imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->Dispatch(1, 1, 1); }   // P529: the epoch (+1 on a trip vs w0)
        imm->CSSetShaderResources(0, kCutSrvs, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
        gmm.cutPend = defer; gmm.cutPad = c.pad0; gmm.cutEpEnP = epEn;
        if (!defer) cutCopy(s);
    }
    auto pass = [&](int e, ID3D11ShaderResourceView* ti, ID3D11ShaderResourceView* t2, ID3D11UnorderedAccessView* to, ID3D11UnorderedAccessView* o) {
        ID3D11ShaderResourceView* sv[5] = {gt, w0, w1, ti, t2}; ID3D11UnorderedAccessView* uv[2] = {to, o};
        ID3D11ShaderResourceView* nul[5] = {}; ID3D11UnorderedAccessView* nuu[2] = {};
        imm->CSSetShader(gmm.cs[e].Get(), nullptr, 0); imm->CSSetShaderResources(0, kMergeSrvs, sv); imm->CSSetUnorderedAccessViews(0, 2, uv, nullptr); imm->Dispatch(gx, gy, 1);
        imm->CSSetShaderResources(0, kMergeSrvs, nul); imm->CSSetUnorderedAccessViews(0, 2, nuu, nullptr);
    };
    // P558 (bit-exact savings): gmm.out (the first last pass) is read only by the dump, so it runs only with the dump knob; all levels 0 =
    // passthrough (P525 ceiling: merge == centre byte for byte), so the shown centre stays the raw copy; the shown picture unused (no hold:
    // FG + held frames / quick VSR / ...): no merge at all. The ring, the cut statistic and the epoch above always run (the meter's shot clock).
    const bool needOut = !gmm.dump.empty();
    const bool zero = std::all_of(st, st + 6, [](double v) { return v == 0.0; });
    const bool needShown = shownUsed || needOut;
    if (needOut || (needShown && !zero)) {
        pass(0, nullptr, nullptr, gmm.tfu[0].Get(), nullptr);              // T1
        pass(1, gmm.tfs[0].Get(), nullptr, gmm.tfu[1].Get(), nullptr);     // T2 = (g, r0, r1)
        pass(2, gmm.tfs[1].Get(), nullptr, gmm.tfu[2].Get(), nullptr);     // T3
    }
    imm->CSSetShaderResources(kCutFlagSlot, 1, gmm.cutS.GetAddressOf());          // P527: the cut flag for both last passes (and the =2 crop merge)
    if (needOut) pass(kLastPass, gmm.tfs[2].Get(), gmm.tfs[1].Get(), nullptr, gmm.outU.Get());   // merged luma (dump only)
    if (needShown) {
        // P418: the centre frame as it is (chroma, padding), then the same last pass into its luma: the picture its slot gets
        imm->CopySubresourceRegion(gmm.shown.Get(), 0, 0, 0, 0, gmm.ring[(s - 1) % kTriplet].Get(), 0, nullptr);
        if (!zero) pass(kLastPass, gmm.tfs[2].Get(), gmm.tfs[1].Get(), nullptr, gmm.shownU.Get());
        if (grainMergeMode() == 2 && gmm.nv12 && !gmm.m2Logged) { gmm.m2Logged = true; veyra::log::info("pushcore", "grain merge =2 on NV12 (8-bit, P655g): the chain runs with the GM_NV12 / GA_NV12 kernels on R8_UINT luma views; output = round(q / 4)"); }   // P655g (N10 + N13)
        if (grainMergeMode() == 2) gm2Run(s, vw, vh);   // the aligned chain, over the shown centre (the test arms: on the meter tile only)
    }
    if (gmm.cutPend) {   // P620g: the chain did not reach its post-warp statistic: the raw one (still in cutB) gets its epoch + read-back now
        ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()}; ID3D11UnorderedAccessView* nuu[4] = {};
        imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf()); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
        imm->Dispatch(1, 1, 1); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
        if (++gmm.cutLate <= kLogFirst) veyra::log::info("pushcore", std::format("grain merge cut guard (P620g): centre {}: the FULL chain did not run, raw statistic used ({} so far)", s - 1, gmm.cutLate));
        cutCopy(s);
    }
    {   // P558: one line when the work set changes (TEST ONLY knob path)
        const int ws = int(needOut) | int(needShown) << 1 | int(zero) << 2;
        if (ws != gmm.workLogged) { gmm.workLogged = ws; veyra::log::info("pushcore", std::format("grain merge work: dump pass {}, shown {}, levels {} (centre {})",
            needOut ? "on" : "off", needShown ? (zero ? "passthrough copy" : "merged") : "skipped (unused: no hold)", zero ? "all 0" : "on", s - 1)); }
    }
    gmm.merged = needShown && !gmm.broken;   // the chain's set-up failed on this centre: it goes out as it is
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
GrainStage::Gm2Tex& GrainStage::gm2Mk(Gm2State& g, uint32_t w, uint32_t h, DXGI_FORMAT f) {   // the same call order every frame -> the same textures
    if (g.next < g.pool.size()) return g.pool[g.next++];
    Gm2Tex& r = g.pool.emplace_back(); r.w = w; r.h = h; ++g.next;
    D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f; d.SampleDesc = {1, 0};
    d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(d11->CreateTexture2D(&d, nullptr, &r.t)) || FAILED(d11->CreateShaderResourceView(r.t.Get(), nullptr, &r.s)) || FAILED(d11->CreateUnorderedAccessView(r.t.Get(), nullptr, &r.u))) { g.broken = true; if (!g.meter) (void)grainOff("chain texture", d11->GetDeviceRemovedReason()); }
    return r;
}
bool GrainStage::gm2Init(Gm2State& g) {   // P515: the state is a parameter (gm2 = the =2 arm, float; gmA = the TEST ONLY meter align set, double)
    namespace gq = pushmpc::grainmerge;
    auto bad = [&](const char* what, HRESULT hr) { g.broken = true; if (!g.meter) return grainOff(what, hr);
        veyra::log::warn("pushcore", std::format("TEST ONLY GPU meter align: {} failed 0x{:08x}, the CPU meter align stays", what, uint32_t(hr))); return false; };
    HRESULT hr = S_OK;
    const bool dbl = d11Doubles(), nv = !g.meter && gmm.nv12;
    if (g.meter && !dbl) { veyra::log::info("pushcore", "TEST ONLY GPU meter align: no D3D11 (extended) doubles, the CPU meter align stays"); g.broken = true; return false; }
    if (g.meter) if (const char* e = pushmpc::shaders::Create(d11.Get(), pushmpc::grainshaders::For(g, false, true, grainArm(g)), hr)) return bad(e, hr);   // gm2's set exists since grainShaders()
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
    if (!mkb(g.bq, kGm2Offsets * T, g.alignDbl ? 8 : 4) || (g.alignDbl && !mkb(g.wd, C * C, 8)) || !mkb(g.cl, T, 16) || !mkb(g.be, T, 16) || !mkb(g.fm, T, 8) || !mkb(g.gmd, 1, 8)) return bad("align buffers", hr);
    if (!g.meter) {   // P515: the meter set = the align shaders, constants and buffers (its source is the capture); P518: + the phasecorr objects below
    D3D11_TEXTURE2D_DESC d{}; d.Width = C; d.Height = C; d.MipLevels = 1; d.ArraySize = 1; d.Format = nv ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010; d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;   // P655g: NV12 crops = the luma plane as R8_UINT
    for (int k = 0; k < kTriplet; ++k) if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.crop[k])) || FAILED(hr = d11->CreateShaderResourceView(g.crop[k].Get(), &rv, &g.cropV[k]))) return bad("crop", hr);
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    { D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
      if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.outT)) || FAILED(hr = d11->CreateUnorderedAccessView(g.outT.Get(), &uv, &g.outU))) return bad("crop out", hr); }
    d.Width = C / 4; d.Height = C / 4; d.Format = DXGI_FORMAT_R32_FLOAT; d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (int k = 0; k < kTriplet; ++k) if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.qs[k]))) return bad("means staging", hr);
    }   // !g.meter
    {   // R7b-5e-2b (P476): the GPU seed iff doubles + extended doubles (and not PUSHMPC_TEST_GRAIN_MERGE_CPUSEED=1)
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
            if (FAILED(hr = d11->CreateBuffer(&cbd, nullptr, &g.cbP))) return bad("phasecorr constants", hr);
            if (!mks(g.winB, &g.winS, nullptr, UINT(n), 16, wtab.data()) || !mks(g.twB, &g.twS, nullptr, UINT(2 * (n - 1)), 16, tw.data())
                || !mks(g.pcB, nullptr, &g.pcBU, UINT(kTriplet * n * n), 16, nullptr) || !mks(g.pcMn, nullptr, &g.pcMnU, 2, 8, nullptr)
                || !mks(g.sdB[0], &g.sdS[0], &g.sdU[0], 1, 16, nullptr) || !mks(g.sdB[1], &g.sdS[1], &g.sdU[1], 1, 16, nullptr)
                || (grainMergeCutG() && (!mks(g.sfB[0], &g.sfS[0], &g.sfU[0], 1, 16, nullptr) || !mks(g.sfB[1], &g.sfS[1], &g.sfU[1], 1, 16, nullptr)))) return bad("phasecorr buffers", hr);   // P644g: sfB only with CUT=g
            if (FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[0])) || FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[1]))) return bad("seed staging", hr);
            g.pcGpu = true;
        }
        if (g.meter) veyra::log::info("pushcore", std::format("TEST ONLY GPU meter align: the GPU seed objects are ready ({} set)", g.alignDbl ? "double" : "float control"));
        else veyra::log::info("pushcore", g.pcGpu ? std::string("grain merge =2: the seed is the GPU phasecorr (double), no CPU wait")
            : std::format("grain merge =2: the seed is the CPU phasecorr (waits on the means): {}", why));
    }
    g.init = true;
    if (g.meter) return true;
    veyra::log::info("pushcore", std::format("TEST ONLY PUSHMPC_TEST_GRAIN_MERGE=2: the chain arm (seed, GPU align, GPU warp, merge) on the tile ({},{}) {}; the rest of the centre frame as =1", g.cx, g.cy, C));
    return true;
}
// P516 (step 3b part 2): the align chain factored out of gm2Run, on any state: seeded neighbour codes -> centre / neighbour pyramids ->
// levels 3..0 -> 2 refine passes -> GaPix (+ seed) into fl[n] (C x C RG32, n = 0 / 1 = the neighbours src[1] / src[2]). src[k] + (oy[k], ox[k])
// = the source of crop k (0 = centre); only GaCodesIn reads the origin. seed: the integer seeds in the constants, or null = the =2 arm's GPU
// seed (Sd at t4, ci2 / px2). centre: the centre's unseeded codes if the caller has them (the =2 arm), else made here. The caller saves and
// restores the CS state and sets g.next. The =2 arm (gm2) runs the same code, the same calls and pool order as before P516.
// P588g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_MEDDUMP=path (FULL arm): the chain runs' Fm (the previous level's field) and Gm (the median candidate)
// per neighbour and level (the first 40 runs), appended as {u32 n, l, PNY, PNX; float2 Fm[PNY*PNX]; float2 Gm} after the median dispatch (blocking Map: a test-only stall)
void GrainStage::gm2MedDump(Gm2State& g, int n, int l, uint32_t pny, uint32_t pnx) {
    static const char* path = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_MEDDUMP"); static int left = kDumpLevels * kDumpRuns;   // the first 40 chain runs (both neighbours, levels 2..0)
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
void GrainStage::gm2MedSyn(Gm2State& g, int n, int l, uint32_t N) {
    static int left = kDumpLevels * kDumpRuns; static int no = 0; if (left <= 0) return; --left; const int r = no++;
    std::vector<float> v(size_t(N) * 2); uint64_t st = 0x9E3779B97F4A7C15ull ^ (uint64_t(r) << 20) ^ (uint64_t(n) << 8) ^ uint64_t(l);
    auto rnd = [&] { st = st * kLcgMul + kLcgAdd; return uint32_t(st >> 33); };
    for (int c = 0; c < 2; ++c) { std::vector<float> a(N); const float off = float(int(rnd() % 64u) - 32) / 8.0f;
        for (uint32_t i = 0; i < N; ++i) a[i] = float(int(i) - int(N / 2)) / 16.0f + float((uint64_t(i) * i) % kSpacings + uint32_t(c)) / 4096.0f + off;   // strictly increasing, uneven spacing
        for (uint32_t i = N; i > 1; --i) std::swap(a[i - 1], a[rnd() % i]);
        for (uint32_t i = 0; i < N; ++i) v[size_t(i) * 2 + c] = a[i]; }
    D3D11_BOX bx{0, 0, 0, N * 8, 1, 1}; imm->UpdateSubresource(g.fm.b.Get(), 0, &bx, v.data(), 0, 0);
    if (r == 0) veyra::log::info("pushcore", std::format("TEST ONLY grain median KNOWN-ANSWER field (MEDSYN=1): Fm overwritten with {} distinct shuffled values per component before the median (first 40 runs; output invalid)", N));
}
void GrainStage::gm2Chain(Gm2State& g, ID3D11ShaderResourceView* const src[3], const unsigned oy[3], const unsigned ox[3], Gm2Tex* centre, const int (*seed)[2], int rf, Gm2Tex* fl[2]) {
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
        if (!cs) { run(g.pk.Get(), c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, Groups(nx), Groups(ny), 1); return; }
        const uint32_t G = (nx * ny + (64 / L) - 1) / (64 / L);
        run(cs, c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, std::min<uint32_t>(G, 32768u), (G + 32767u) / 32768u, 1);
    };
    auto R32 = DXGI_FORMAT_R32_FLOAT, RG32 = DXGI_FORMAT_R32G32_FLOAT;
    auto codes = [&](int k, int sy, int sx) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false); c.SY = float(sy); c.SX = float(sx); c.OY = oy[k]; c.OX = ox[k];
        Gm2Tex& o = gm2Mk(g, W, H, R32); run(g.ci.Get(), c, nullptr, nullptr, nullptr, src[k], o.u.Get(), nullptr, Groups(W), Groups(H), 1); return o; };
    auto gauss = [&](const Gm2Tex& i) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(i.h, i.w, 1, 0, 1, 0, false); Gm2Tex& t = gm2Mk(g, i.w, i.h, R32); Gm2Tex& o = gm2Mk(g, i.w, i.h, R32);
        run(g.gh.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, t.u.Get(), nullptr, Groups(i.w), Groups(i.h), 1); run(g.gv.Get(), c, t.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, Groups(i.w), Groups(i.h), 1); return o; };
    auto bmean = [&](const Gm2Tex& i) -> Gm2Tex& { uint32_t w = i.w / 2, h = i.h / 2; gq::AlignConsts c = gq::MakeAlignConsts(h, w, 1, 0, 1, 0, false); Gm2Tex& o = gm2Mk(g, w, h, R32);
        run(g.bm.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, Groups(w), Groups(h), 1); return o; };
    gmPMark(kMarkPyramid);   // P545 TEST ONLY profile marks (no-op unless on)
    if (!centre) centre = &codes(0, 0, 0);
    // the seeded inputs: GPU seed straight from Sd (t4, GA_SD_SEED) or the integers in the constants
    auto codesS = [&](int n) -> Gm2Tex& {
        if (seed) return codes(1 + n, seed[n][0], seed[n][1]);
        gq::AlignConsts c = gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false); c.OY = oy[1 + n]; c.OX = ox[1 + n]; Gm2Tex& o = gm2Mk(g, W, H, R32); ID3D11ShaderResourceView* s4 = g.sdS[n].Get();
        imm->CSSetShaderResources(4, 1, &s4); run(g.ci2.Get(), c, nullptr, nullptr, nullptr, src[1 + n], o.u.Get(), nullptr, Groups(W), Groups(H), 1);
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
            std::fwrite(h, 4, kDumpHead, f); std::fwrite(k.data(), 4, T, f); std::fwrite(bv.data(), 4, T, f); std::fwrite(sv.data(), 4, T, f); std::fclose(f); cdFirst[n] = false; } };
    // P619g (R3a item 2): the FULL chain is cut into submits (imm->Flush) per dispatch group: centre pyramid, each neighbour pyramid, each level,
    // each refine iteration, the pix pass. Output unchanged (a Flush only hands the queued work to the GPU). PUSHMPC_TEST_GRAIN_MERGE_NOSPLIT=1 = one submit (A/B for R2).
    static const bool noSplit = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_NOSPLIT"); return e && std::strcmp(e, "1") == 0; }();
    auto split = [&] { if (g.full && !noSplit) { imm->Flush(); ++g.splits; } };
    // the centre pyramid (once), then per neighbour: seeded neighbour pyramid, align chain, refine, pix + seed
    Gm2Tex* lt[4]; lt[0] = &gauss(*centre); for (int l = 1; l < 4; ++l) lt[l] = &bmean(gauss(*lt[l - 1]));
    split();
    for (int n = 0; n < 2; ++n) {
        gmPMark(kMarkPyramid);
        Gm2Tex* ln[4]; ln[0] = &gauss(codesS(n)); for (int l = 1; l < 4; ++l) ln[l] = &bmean(gauss(*ln[l - 1]));
        split();
        for (int l = kCoarsest; l >= 0; --l) {
            gmPMark(kMarkFinest - l);
            const uint32_t lw = lt[l]->w, lh = lt[l]->h; const gq::AlignConsts c0 = gq::MakeAlignConsts(lh, lw, 4, 1.0, kStayBias, 0, false);   // P560: per-axis (crop: 512 >> l both)
            const int nc = l == kCoarsest ? 1 : 3; Gm2Tex* P[3] = {};
            if (l == kCoarsest) { P[0] = &gm2Mk(g, c0.NX, c0.NY, RG32); const float z[4] = {}; imm->ClearUnorderedAccessViewFloat(P[0]->u.Get(), z); ++gmPCp; }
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
                gmPS(l, 1); for (int k = 0; k < kTriplet; ++k) { P[k] = &gm2Mk(g, c0.NX, c0.NY, RG32); gq::AlignConsts cc = c0; cc.CI = k;
                    run(g.ca.Get(), cc, nullptr, nullptr, nullptr, nullptr, nullptr, P[k]->u.Get(), Groups(c0.NX), Groups(c0.NY), 1); }
            }
            for (int k = 0; k < nc; ++k) {   // search (gpuchain's): warp_bil by the candidate, block sums, pick
                const int R = l == kCoarsest ? kGm2RC : rf, nn = 2 * R + 1; gq::AlignConsts c = gq::MakeAlignConsts(lh, lw, R, l == kCoarsest ? 0.0 : 1.0, kStayBias, k, l == 0); dset(c, l == kCoarsest ? 0.0 : 1.0, 0);
                Gm2Tex& wn = gm2Mk(g, lw, lh, R32);
                gmPS(l, 2); run(g.wb.Get(), c, nullptr, ln[l]->s.Get(), P[k]->s.Get(), nullptr, wn.u.Get(), nullptr, Groups(lw), Groups(lh), 1);
                gmPS(l, kStepBlocks); if (bS(R)) run(g.blS.Get(), c, lt[l]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, Groups(lw / 8), Groups(lh / 8), 1);
                else run(g.bl.Get(), c, lt[l]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, Groups(lw / 8), Groups(lh / 8), UINT(nn * nn));
                gmPS(l, 4); pick(c, P[k]->s.Get(), c.NX, c.NY, R); callDump(n, c.NY, c.NX, R);
            }
            const gq::AlignConsts cm = gq::MakeAlignConsts(lh, lw, 1, 0, 1, 0, false);
            gmPS(l, kStepMedian); run(g.md.Get(), cm, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, Groups(cm.NX), Groups(cm.NY), 1);
            split();
        }
        gmPMark(8);
        gq::AlignConsts cr = gq::MakeAlignConsts(H, W, 1, 0.0, 1.0, 0, true); dset(cr, 0.0, 1); const uint32_t NY = cr.NY, NX = cr.NX;
        Gm2Tex* Fc = &gm2Mk(g, NX, NY, RG32); { gq::AlignConsts c = cr; c.CI = 0; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fc->u.Get(), Groups(NX), Groups(NY), 1); }
        for (int it = 0; it < 2; ++it) {
            Gm2Tex& wn = gm2Mk(g, W, H, R32);
            run(g.wc.Get(), cr, nullptr, ln[0]->s.Get(), Fc->s.Get(), nullptr, wn.u.Get(), nullptr, Groups(W), Groups(H), 1);
            if (bS(1)) run(g.blS.Get(), cr, lt[0]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, Groups(W / 8), Groups(H / 8), 1);
            else run(g.bl.Get(), cr, lt[0]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, Groups(W / 8), Groups(H / 8), kRefineOffsets);
            pick(cr, Fc->s.Get(), NX, NY, 1); callDump(n, NY, NX, 1);
            Gm2Tex& Fn = gm2Mk(g, NX, NY, RG32); gq::AlignConsts c = cr; c.CI = 1; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fn.u.Get(), Groups(NX), Groups(NY), 1); Fc = &Fn;
            split();
        }
        gmPMark(kMarkPix);
        fl[n] = &gm2Mk(g, W, H, RG32); gq::AlignConsts cp = cr;
        if (seed) { cp.SY = float(seed[n][0]); cp.SX = float(seed[n][1]); run(g.px.Get(), cp, nullptr, nullptr, Fc->s.Get(), nullptr, nullptr, fl[n]->u.Get(), Groups(W), Groups(H), 1); }
        else { ID3D11ShaderResourceView* s4 = g.sdS[n].Get(); imm->CSSetShaderResources(4, 1, &s4);
            run(g.px2.Get(), cp, nullptr, nullptr, Fc->s.Get(), nullptr, nullptr, fl[n]->u.Get(), Groups(W), Groups(H), 1); imm->CSSetShaderResources(4, 1, nul); }
        split();
    }
}
// s = this frame's ring count (centre = s - 1, neighbours s - 2 / s); called inside grainMergeRun after the =1 passes, before its state restore
// P561 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_PROFILE = outer (a disjoint + timestamp pair around gm2Run's GPU work) | 1 (+ the pass-group marks:
// seed, phasecorr, codes + pyramid, search L3..L0, refine, pix, warp, merge passes) | split (+ the P548 per-kernel marks per level). A ring of 4
// entries read never-wait (DONOTFLUSH) at later calls; a busy entry = that frame is not recorded (counted). One log line per frame. Unset: nothing.
int GrainStage::gm2ProfMode() { static const int m = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_PROFILE"); if (!e || !*e) return 0;
    return std::strcmp(e, "outer") == 0 ? 1 : std::strcmp(e, "split") == 0 ? 3 : std::strcmp(e, "1") == 0 ? 2 : 0; }(); return m; }
void GrainStage::gm2ProfPoll(uint32_t FW, uint32_t FH) {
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
        for (size_t i = 0; i + 1 < e.pn; ++i) { const int g = std::clamp(e.pg[i], 0, kGmPN + kMarkEnd); const double d = ts[i + 1] >= ts[i] ? double(ts[i + 1] - ts[i]) * f : 0.0;
            ms[g] += d; tot += d; ++nm[g]; dp[g] += e.pc[i + 1][0] - e.pc[i][0]; tg[g] += e.pc[i + 1][3] - e.pc[i][3]; }
        ln += std::format(" | marks {} sum {:.4f} ms", e.pn, tot);
        for (int g = 0; g < kGmPN + 8; ++g) if (nm[g]) ln += std::format(" | g{} {} = {:.4f} ms d {} tg {} n {}", g, gmPNm(g), ms[g], dp[g], tg[g], nm[g]);
        veyra::log::info("pushcore", ln);
    }
}
// P632g: gm2Run's preamble (crop origin knob, size check, FULL sizing, init, no-GPU-seed fallback), shared with gm2SeedOnly; false = gm2Run returns
bool GrainStage::gm2Ready(uint32_t vw, uint32_t vh) {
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
bool GrainStage::gm2SeedOnly(uint64_t s, uint32_t vw, uint32_t vh) {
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
    for (int k = 0; k < kTriplet; ++k) {   // the pool order of gm2Run (gm2Mk hands out by call index): the 3 codes first, then the 3 quarter means
        gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.SY = 0.0f; c.SX = 0.0f;
        raw[k] = &gm2Mk(C, C, R32); run(gm2.ci.Get(), c, nullptr, gm2.cropV[k].Get(), raw[k]->u.Get(), Groups(C), Groups(C));
    }
    for (int k = 0; k < kTriplet; ++k) {
        gq::AlignConsts c4 = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(C / 4, C / 4, R32);
        run(gm2.qm.Get(), c4, raw[k]->s.Get(), nullptr, m.u.Get(), Groups(C / 4), Groups(C / 4)); qmt[k] = &m;
    }
    auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
        const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gm2.cbP.Get(), 0, nullptr, cb, 0, 0);
        imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); };
    for (int k = 0; k < 2; ++k) {
        ID3D11ShaderResourceView* sv[4] = {qmt[0]->s.Get(), qmt[1 + k]->s.Get(), gm2.winS.Get(), gm2.twS.Get()};
        ID3D11UnorderedAccessView* uv[3] = {gm2.pcBU.Get(), gm2.pcMnU.Get(), gm2.sdU[k].Get()};
        imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kPassUavs, uv, nullptr);
        pc(gm2.pcMean.Get(), 0, 0, 0, 2, 1); pc(gm2.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
        pc(gm2.pcFft.Get(), 0, 0, 0, n, 2); pc(gm2.pcFft.Get(), 0, 1, 0, n, 2);
        pc(gm2.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
        pc(gm2.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gm2.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
        pc(gm2.pcArg.Get(), 0, 0, 0, 1, 1);
        { ID3D11UnorderedAccessView* u3 = gm2.sfU[k].Get(); imm->CSSetUnorderedAccessViews(kSubPixelSlot, 1, &u3, nullptr); pc(gm2.pcSub.Get(), 0, 0, 0, 1, 1); }   // P641g: sub-pixel seed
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
void GrainStage::gm2Run(uint64_t s, uint32_t vw, uint32_t vh, int rf) {
    namespace gq = pushmpc::grainmerge;
    if (!gm2Ready(vw, vh)) return;
    if (gm2.full && gm2.runs == 0) veyra::log::info("pushcore", std::format("grain merge FULL (P560): the =2 chain on the full frame {}x{}; seed = the GPU phasecorr of the tile ({},{}) {} (no wait) applied frame-wide; median = {}; output = the whole shown luma", vw, vh, gm2.cx, gm2.cy, kGm2C, grainMergeMedExact() ? "EXACT (MEDIAN=exact)" : "strided STAND-IN"));
    if (gm2.full && gm2.runs == 0 && grainMergeProduct()) veyra::log::info("pushcore", std::format("grain merge =2: PRODUCT path (P619g): the aligned FULL chain with the EXACT median on {} (crop arm and stand-in are TEST arms, TILE=1)", gmm.nv12 ? "NV12 (8-bit)" : "P010"));
    const bool full = gm2.full; const uint32_t FW = gm2.cw, FH = gm2.ch;   // P560: the merge's size (512 x 512 unless FULL)
    const uint32_t C = kGm2C; rf = std::clamp(rf, 1, kGm2RC); const UINT nu = gm2.alignDbl ? 8 : 7;
    // host / =1 state of every slot this arm binds (t0-t6, u0-u6 (u7 with the double kernels), b0, the shader)
    ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
    imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, kSrvSlots, oldSrv); imm->CSGetUnorderedAccessViews(0, nu, oldUav);
    const int ic = int((s - 1) % 3), ip = int((s - 2) % 3), in = int(s % 3);   // crop 0 = centre, 1 = t-1, 2 = t+1
    GmAFeedEnt* pe = nullptr;   // P561 TEST ONLY profile entry (null: not recording)
    if (const int pm = gm2ProfMode()) {
        gm2ProfPoll(FW, FH);
        GmAFeedEnt& e = gm2PE[gm2PNext % kGm2PRing];
        if (e.qOn) { if (++gm2PSkip <= kLogFirst) veyra::log::info("pushcore", std::format("grain merge profile: frame {} not recorded (ring entry busy)", s - 1)); }
        else {
            if (!e.qd) { D3D11_QUERY_DESC qdd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt{D3D11_QUERY_TIMESTAMP, 0};
                if (FAILED(d11->CreateQuery(&qdd, &e.qd)) || FAILED(d11->CreateQuery(&qt, &e.q0)) || FAILED(d11->CreateQuery(&qt, &e.q1))) { e.qd.Reset(); e.q0.Reset(); e.q1.Reset(); } }
            if (e.qd) { pe = &e; imm->Begin(e.qd.Get()); imm->End(e.q0.Get()); e.pn = 0; gmPD = gmPCp = gmPU = gmPG = 0;
                if (pm >= 2) { gmProfE = &e; gm2PSplit = pm == kProfSplit; } }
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
        Gm2Tex& o = gm2Mk(C, C, R32); run(gm2.ci.Get(), c, nullptr, nullptr, nullptr, gm2.cropV[k].Get(), o.u.Get(), nullptr, Groups(C), Groups(C), 1); return o; };
    // seed: 4x4 means of the centre and the unseeded neighbours, read back (waits), the reference phasecorr on the CPU
    Gm2Tex* raw[3] = {&codes(0, 0, 0), &codes(1, 0, 0), &codes(2, 0, 0)};
    std::vector<float> q[3]; Gm2Tex* qmt[3] = {};
    static const bool seedCheck = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_SEEDCHECK"); return e && std::strcmp(e, "1") == 0; }();
    const bool gpuSeed = gm2.pcGpu, cpuSeed = !gpuSeed || seedCheck;   // seedCheck (TEST ONLY): also the waiting CPU seed, compared with the GPU's
    for (int k = 0; k < kTriplet; ++k) {
        gq::AlignConsts c = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(C / 4, C / 4, R32);
        run(gm2.qm.Get(), c, raw[k]->s.Get(), nullptr, nullptr, nullptr, m.u.Get(), nullptr, Groups(C / 4), Groups(C / 4), 1);   // run() unbinds the UAV after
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
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kPassUavs, uv, nullptr);
            pc(gm2.pcMean.Get(), 0, 0, 0, 2, 1); pc(gm2.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
            pc(gm2.pcFft.Get(), 0, 0, 0, n, 2); pc(gm2.pcFft.Get(), 0, 1, 0, n, 2);
            pc(gm2.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
            pc(gm2.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gm2.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
            pc(gm2.pcArg.Get(), 0, 0, 0, 1, 1);
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, kPassUavs, nuu, nullptr);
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
    for (int k = 0; k < kTriplet && cpuSeed; ++k) {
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
        double st2[6]; pm::grain::MergeStrength(gmm.sd, config_->settings.grainStrength, gmm.sdPinned || !grainMeterOn(), st2);   // P551: same strength as the main merge
        gq::Consts mc = gq::MakeConsts(st2, FW, FH);
        if (mc.s2[3][3] != gm2.lastW) { gm2.lastW = mc.s2[3][3]; veyra::log::info("pushcore", std::format("grain merge =2 crop strength: level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
            gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5], mc.s2[0][3], mc.s2[1][3], mc.s2[2][3], mc.s2[3][3], mc.s2[4][3], mc.s2[5][3])); }
        mc.pad0 = gmm.epConsumed; mc.pad1 = (!gmm.sdPinned && grainMeterOn()) ? 1u : 0u;   // P530: the epoch gate on the crop too (as the main merge; t7 = cutS bound above)
        imm->UpdateSubresource(gm2.cbM.Get(), 0, nullptr, &mc, 0, 0);
        Gm2Tex* ws[2] = {&gm2Mk(FW, FH, R32), &gm2Mk(FW, FH, R32)};
        auto pass = [&](ID3D11ComputeShader* cs, ID3D11ShaderResourceView* const sv[7], ID3D11UnorderedAccessView* const uv[3]) {
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbM.GetAddressOf()); imm->CSSetShaderResources(0, kSrvSlots, sv); imm->CSSetUnorderedAccessViews(0, kPassUavs, uv, nullptr);
            imm->Dispatch(Groups(FW), Groups(FH), 1); ++gmPD; gmPG += uint64_t(Groups(FW)) * (Groups(FH)); imm->CSSetShaderResources(0, kSrvSlots, nul); imm->CSSetUnorderedAccessViews(0, kPassUavs, nuu, nullptr); };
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
            imm->CSSetShader(gm2.cutW.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbM.GetAddressOf()); imm->CSSetShaderResources(0, kCutSrvs, sv); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
            imm->Dispatch(CutGroups(FW), CutGroups(FH), 1); ++gmPD;
            imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->Dispatch(1, 1, 1);   // P529 epoch on this statistic (cbM carries the same CN / CK)
            imm->CSSetShaderResources(0, kCutSrvs, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
            cutCopy(s);
        }
        gmPMark(kGmPN + kMarkPass0);
        { ID3D11ShaderResourceView* a[7] = {g, w0, w1, nullptr, nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[0]->u.Get(), nullptr, nullptr}; pass(gm2.mf[0].Get(), a, u); }
        gmPMark(kGmPN + 4);
        { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[0]->s.Get(), nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[1]->u.Get(), nullptr, nullptr}; pass(gm2.mf[1].Get(), a, u); }
        gmPMark(kGmPN + kMarkPass2);
        { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[1]->s.Get(), nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[2]->u.Get(), nullptr, nullptr}; pass(gm2.mf[2].Get(), a, u); }
        gmPMark(kGmPN + kMarkPass3);
        imm->CSSetShaderResources(kCutFlagSlot, 1, gmm.cutS.GetAddressOf());   // P527: the crop merge's last pass reads the frame's cut flag too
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
            for (int j = 0; j < kTriplet && okd; ++j) { const int k = j == 0 ? 1 : j == 1 ? 0 : 2;
                D3D11_TEXTURE2D_DESC d{}; d.Width = FW; d.Height = FH; d.MipLevels = 1; d.ArraySize = 1; d.Format = R32; d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS; ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11UnorderedAccessView> u;
                if (FAILED(d11->CreateTexture2D(&d, nullptr, &t)) || FAILED(d11->CreateUnorderedAccessView(t.Get(), nullptr, &u))) { okd = false; break; }
                gq::AlignConsts c = gq::MakeAlignConsts(FH, FW, 1, 0, 1, 0, false); c.SY = 0.0f; c.SX = 0.0f; c.OY = 0; c.OX = 0;
                run(gm2.ci.Get(), c, nullptr, nullptr, nullptr, src[k], u.Get(), nullptr, Groups(FW), Groups(FH), 1);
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
        if (gpuSeed && (gm2.runs <= kLogFirst || s - 1 == 4))
            veyra::log::info("pushcore", gHave ? std::format("grain merge =2: GPU seeds (read back late: centre ring frame {}) t-1 {} {} (gap {:.4f}), t+1 {} {} (gap {:.4f}), tile pasted at frame {}",
                gFrame, gseed[0][0], gseed[0][1], ggap[0], gseed[1][0], gseed[1][1], ggap[1], s - 1) : std::format("grain merge =2: centre ring frame {}, GPU seeds not read back yet, tile pasted", s - 1));
        else if (gm2.runs <= kLogFirst || s - 1 == 4)
            veyra::log::info("pushcore", std::format("grain merge =2: centre ring frame {} seeds t-1 {} {} (gap {:.4f}), t+1 {} {} (gap {:.4f}), tile pasted",
                s - 1, seed[0][0], seed[0][1], gap[0], seed[1][0], seed[1][1], gap[1]));
    }
    if (pe) { gmPMark(kGmPN + kMarkEnd); gmProfE = nullptr; gm2PSplit = false; imm->End(pe->q1.Get()); imm->End(pe->qd.Get()); pe->qOn = true; pe->qShot = s - 1; ++gm2PNext; }   // P561 TEST ONLY
    imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, kSrvSlots, oldSrv); imm->CSSetUnorderedAccessViews(0, nu, oldUav, nullptr);
    for (auto* v : oldSrv) if (v) v->Release();
    for (auto* v : oldUav) if (v) v->Release();
}

}  // namespace pushmpc::core
